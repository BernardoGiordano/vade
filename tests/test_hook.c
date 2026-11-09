#include "test.h"

#include "harness.h"
#include "hook.h"
#include "kb.h"

#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static void test_shell_capture(void)
{
    static const struct {
        const char *in, *want;
    } cases[] = {
        {"git status\n", "git status"},
        {"git status\r\n", "git status"},
        {"printf '%s\\n' 'a\nb'\n", "printf '%s\\n' 'a\nb'"},
        {"ls", "ls"},
        {"", ""},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct capture c;
        hook_shell_capture(cases[k].in, k ? NULL : "/home", &c);
        CHECK_STR(c.command, cases[k].want);
        CHECK_STR(c.agent, "user");
        CHECK_STR(c.cwd, k ? NULL : "/home");
        CHECK(c.ts_ms > 0);
        capture_free(&c);
    }
}

static sqlite3 *memdb(void)
{
    sqlite3 *db = NULL;
    sqlite3_open(":memory:", &db);
    return db;
}

/* What an integration with no row sends, already shaped like the capture contract. */
static void test_contract(void)
{
    sqlite3 *db = memdb();
    struct harness_action a;
    struct buf err = BUF_INIT;

    /* A payload with no event is a capture, which is what vade capture takes. */
    CHECK_INT(hook_contract_parse(db,
                                  "{\"command\": \"rg --files -g '*.c'\", \"cwd\": \"/src\","
                                  " \"exit_code\": 0, \"agent\": \"goose\","
                                  " \"session_id\": \"g1\", \"timestamp\": 1762437120}",
                                  &a, &err),
              0);
    CHECK_INT(a.kind, HARNESS_CAPTURE);
    CHECK_STR(a.capture.command, "rg --files -g '*.c'");
    CHECK_STR(a.capture.cwd, "/src");
    CHECK_STR(a.capture.agent, "goose");
    CHECK_STR(a.capture.session_id, "g1");
    CHECK_INT(a.capture.has_exit, 1);
    CHECK_INT(a.capture.exit_code, 0);
    CHECK_INT(a.capture.ts_ms, 1762437120000LL);
    harness_action_free(&a);

    /* The event that names a capture, and a null one, say the same thing. */
    CHECK_INT(hook_contract_parse(db, "{\"event\": \"command\", \"command\": \"ls -1\"}", &a, &err),
              0);
    CHECK_INT(a.kind, HARNESS_CAPTURE);
    CHECK_STR(a.capture.agent, "unknown");
    harness_action_free(&a);
    CHECK_INT(hook_contract_parse(db, "{\"event\": null, \"command\": \"ls -1\"}", &a, &err), 0);
    CHECK_INT(a.kind, HARNESS_CAPTURE);
    harness_action_free(&a);

    /* A session end carries the session to author and the directory to author it in. */
    CHECK_INT(hook_contract_parse(
                  db, "{\"event\": \"session_end\", \"session_id\": \"g1\", \"cwd\": \"/src\"}", &a,
                  &err),
              0);
    CHECK_INT(a.kind, HARNESS_SESSION_END);
    CHECK_STR(a.session_id, "g1");
    CHECK_STR(a.cwd, "/src");
    CHECK(a.capture.command == NULL);
    harness_action_free(&a);

    CHECK_INT(
        hook_contract_parse(db, "{\"event\": \"session_end\", \"session_id\": \"g1\"}", &a, &err),
        0);
    CHECK_INT(a.kind, HARNESS_SESSION_END);
    CHECK_STR(a.cwd, NULL);
    harness_action_free(&a);

    static const struct {
        const char *json, *err;
    } bad[] = {
        {"{\"event\": \"session_end\"}", "contract: session_end carries no usable session_id"},
        {"{\"event\": \"session_end\", \"session_id\": 7}",
         "contract: session_end carries no usable session_id"},
        {"{\"event\": \"session_end\", \"session_id\": \"../x\"}",
         "contract: session_end carries no usable session_id"},
        {"{\"event\": \"tool.start\", \"command\": \"ls\"}",
         "contract: unknown event 'tool.start'"},
        {"{\"event\": 7, \"command\": \"ls\"}", "contract: event must be a string"},
        {"{\"event\": \"command\"}", "capture: command must be a string"},
        {"not json", "capture: input is not valid JSON"},
        {"[1]", "capture: input must be a JSON object"},
    };
    for (size_t k = 0; k < ARRAY_LEN(bad); k++) {
        buf_reset(&err);
        CHECK_INT(hook_contract_parse(db, bad[k].json, &a, &err), -1);
        CHECK_STR(buf_str(&err), bad[k].err);
        CHECK_INT(a.kind, HARNESS_IGNORE);
        CHECK(a.session_id == NULL && a.capture.command == NULL);
    }
    buf_free(&err);
    sqlite3_close(db);
}

static void test_agent_prompt(void)
{
    struct strlist sigs = STRLIST_INIT, examples = STRLIST_INIT;
    struct buf out = BUF_INIT, long_cmd = BUF_INIT;
    strlist_push(&sigs, "git:rebase:--autosquash,-i");
    strlist_push(&examples, "git rebase -i --autosquash main");
    strlist_push(&sigs, "tshark::-Y,-r");
    buf_puts(&long_cmd, "tshark -r cap.pcap -Y 'line\none' ");
    for (int i = 0; i < 100; i++)
        buf_puts(&long_cmd, "\xc3\xa9");
    strlist_push(&examples, long_cmd.ptr);
    strlist_push(&sigs, "jq");

    hook_agent_prompt(&sigs, &examples, "- git/rebase: squash fixups\n", 1, &out);
    CHECK(strstr(out.ptr, "  git:rebase:--autosquash,-i    git rebase -i --autosquash main\n") !=
          NULL);
    CHECK(strstr(out.ptr, "already has these entries") != NULL);
    CHECK(strstr(out.ptr, "- git/rebase: squash fixups\n") != NULL);
    CHECK(strstr(out.ptr, "frontmatter alone") != NULL);
    CHECK(strstr(out.ptr, "scope: project") != NULL);
    CHECK(strstr(out.ptr, "-Y 'line one' ") != NULL);
    CHECK(strstr(out.ptr, "\xc3\xa9...\n") != NULL);
    CHECK(strstr(out.ptr, "  jq    \n") != NULL);
    CHECK(strstr(out.ptr, "reply with only: NONE") != NULL);
    strlist_free(&sigs);
    strlist_free(&examples);
    buf_free(&out);
    buf_free(&long_cmd);
}

/* Session-end authoring ------------------------------------------------------ */

static const char agent_reply[] = "Here are the entries.\n"
                                  "```markdown\n"
                                  "---\n"
                                  "id: make/parallel-test\n"
                                  "tools: [make]\n"
                                  "aliases: [run tests in parallel]\n"
                                  "signatures: [\"make::-j\"]\n"
                                  "---\n"
                                  "## Goal\nRun the test target on four cores.\n\n"
                                  "## Commands\nmake -j4 test\n\n"
                                  "## Why these flags\n`-j4` runs four jobs.\n\n"
                                  "## Gotchas\nOutput interleaves.\n"
                                  "---\n"
                                  "id: rsync/mirror-tree\n"
                                  "tools: [rsync]\n"
                                  "signatures: [\"rsync::-a,--delete\"]\n"
                                  "---\n"
                                  "## Goal\nMirror a tree.\n"
                                  "```\n";

static void capture_into_log(const char *command, const char *session)
{
    sqlite3 *db = NULL;
    struct buf err = BUF_INIT;
    struct capture c;
    int stored = 0;
    memset(&c, 0, sizeof c);
    c.command = xstrdup(command);
    c.agent = xstrdup("claude-code");
    c.session_id = xstrdup(session);
    c.ts_ms = now_ms();
    CHECK_INT(capture_open(&db, &err), 0);
    CHECK_INT(capture_store(db, &c, &stored, &err), 0);
    sqlite3_close(db);
    capture_free(&c);
    buf_free(&err);
}

/* Run hook_session_end with its log in a file and return the log. */
static char *session_end(const char *session, int agent, int *rc)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/session.log", getenv("VADE_HOME"));
    FILE *log = fopen(path, "w");
    *rc = hook_session_end(session, getenv("VADE_HOME"),
                           agent ? harness_named("claude-code") : NULL, log);
    fclose(log);
    return test_slurp(path);
}

/* Session end runs the queue through author_write, so a model that answers wrongly stops it too. */
static void test_session_end_bounds_bad_drafts(void)
{
    const char *home = test_home_begin();
    struct buf cfg = BUF_INIT, kbroot = BUF_INIT, err = BUF_INIT;
    int rc;
    buf_printf(&kbroot, "%s/kb", home);
    test_file("kb/index.tsv", KB_INDEX_HEADER "\n");
    CHECK_INT(kb_git_init(kbroot.ptr, &err), 0);
    chmod(test_file("model", "#!/bin/sh\ncat > /dev/null\necho called >> \"$VADE_HOME/calls\"\n"
                             "echo NONE\n"),
          0755);
    buf_printf(&cfg, "model = \"exec:'%s/model'\"\n", home);
    test_file("config.toml", cfg.ptr);
    capture_into_log("jq .a", "s1");
    capture_into_log("rsync -a x y", "s1");
    capture_into_log("tshark -r c", "s1");
    capture_into_log("ffmpeg -i a b", "s1");
    capture_into_log("openssl rand 8", "s1");

    char *log = session_end("s1", 0, &rc);
    CHECK_INT(rc, -1);
    CHECK(strstr(log, "vade: drafting 1 of 5  ") != NULL);
    CHECK(strstr(log, "vade: stopped after 3 bad drafts in a row") != NULL);
    free(log);
    char *calls = test_slurp("calls");
    CHECK_STR(calls, "called\ncalled\ncalled\n");
    free(calls);
    buf_free(&cfg);
    buf_free(&kbroot);
    buf_free(&err);
    test_home_end();
}

static void test_session_end(void)
{
    const char *home = test_home_begin();
    struct buf cfg = BUF_INIT, kbroot = BUF_INIT, err = BUF_INIT;
    int rc;

    char *log = session_end("s1", 1, &rc);
    CHECK_INT(rc, 0);
    CHECK(strstr(log, "== ") != NULL && strstr(log, " session s1\n") != NULL);
    CHECK(strstr(log, "no knowledge base yet") != NULL);
    free(log);

    buf_printf(&kbroot, "%s/kb", home);
    test_file("kb/index.tsv", KB_INDEX_HEADER "\n");
    CHECK_INT(kb_git_init(kbroot.ptr, &err), 0);
    log = session_end("s1", 1, &rc);
    CHECK(strstr(log, "nothing to write") != NULL);
    free(log);

    /* The fake claude records its arguments and replies with two entries, one broken. */
    test_file("reply", agent_reply);
    test_file("model", "#!/bin/sh\ncat > /dev/null\ncat \"$VADE_HOME/model.reply\"\n");
    test_file("model.reply", "NO VARIATION\n");
    chmod(test_file("claude", "#!/bin/sh\n"
                              "printf '%s\\n' \"$@\" > \"$VADE_HOME/claude.argv\"\n"
                              "echo \"disable=$VADE_DISABLE\" >> \"$VADE_HOME/claude.argv\"\n"
                              "cat \"$VADE_HOME/reply\"\n"),
          0755);
    buf_printf(&cfg, "claude = \"%s/claude\"\n", home);
    test_file("config.toml", cfg.ptr);

    capture_into_log("make -j4 test", "s1");
    capture_into_log("rsync -a --delete src/ dst/", "s1");
    capture_into_log("cd /tmp", "s1");
    capture_into_log("git status", "s1");
    capture_into_log("dig +short a", "other");

    log = session_end("s1", 1, &rc);
    CHECK_INT(rc, 0);
    CHECK(strstr(log, "asking ") != NULL && strstr(log, "on 2 signatures") != NULL);
    CHECK(strstr(log, "added      make/parallel-test") != NULL);
    CHECK(strstr(log, "vade: rejected a draft: ") != NULL);
    CHECK(strstr(log, "no drafts: no model is configured") != NULL);
    free(log);
    CHECK(access("kb/make/parallel-test.md", F_OK) == 0);
    char *argv = test_slurp("claude.argv");
    CHECK(argv && strstr(argv, "-p\n") && strstr(argv, "--resume\ns1\n--fork-session\n"));
    CHECK(argv && strstr(argv, "--tools\n\n--strict-mcp-config\n"));
    CHECK(argv && strstr(argv, "{\"disableAllHooks\":true}\n"));
    CHECK(argv && strstr(argv, "rsync::--delete,-a    rsync -a") && !strstr(argv, "dig +short"));
    CHECK(argv && !strstr(argv, "git status"));
    CHECK(argv && strstr(argv, "disable=1\n"));
    CHECK(getenv("VADE_DISABLE") == NULL);
    free(argv);

    /* Without the agent, vade write drafts what is left with the configured model. */
    buf_reset(&cfg);
    buf_printf(&cfg, "claude = \"%s/claude\"\nmodel = \"exec:'%s/model'\"\n", home, home);
    test_file("config.toml", cfg.ptr);
    unlink("claude.argv");
    test_file("model.reply", "---\nid: rsync/mirror-tree\ntools: [rsync]\n---\n"
                             "## Goal\nMirror a tree.\n\n## Commands\nrsync -a --delete <a> <b>\n\n"
                             "## Why these flags\n`--delete` removes extras.\n\n"
                             "## Gotchas\nA missing slash nests the tree.\n");
    chmod("model", 0755);
    log = session_end("s1", 0, &rc);
    CHECK_INT(rc, 0);
    CHECK(strstr(log, "created    rsync/mirror-tree") != NULL);
    CHECK(strstr(log, "asking") == NULL);
    free(log);
    CHECK(access("claude.argv", F_OK) != 0);

    /* A failing claude is reported, and vade write still runs. */
    capture_into_log("tar -xzf a.tgz", "s2");
    setenv("VADE_DISABLE", "0", 1);
    test_file("claude", "#!/bin/sh\necho 'No conversation found; token "
                        "ghp_abcdefghijklmnopqrstuvwxyz0123456789' >&2\nexit 1\n");
    test_file("model.reply", "garbage\n");
    log = session_end("s2", 1, &rc);
    CHECK_INT(rc, -1);
    CHECK(strstr(log, "exited with status 1: No conversation found") != NULL);
    CHECK(strstr(log, "ghp_abcdef") == NULL);
    CHECK(strstr(log, "vade: tar:") != NULL);
    CHECK_STR(getenv("VADE_DISABLE"), "0");
    unsetenv("VADE_DISABLE");
    free(log);

    /* NONE adds nothing; a missing binary is reported. */
    test_file("claude", "#!/bin/sh\necho NONE\n");
    test_file("model.reply", "NO VARIATION\n");
    capture_into_log("curl -sSf https://example.com", "s3");
    buf_reset(&cfg);
    buf_printf(&cfg, "claude = \"%s/claude\"\n", home);
    test_file("config.toml", cfg.ptr);
    log = session_end("s3", 1, &rc);
    CHECK(strstr(log, "no entries: NONE") != NULL);
    CHECK(strstr(log, "declined   -                             curl::-S,-f,-s") != NULL);
    free(log);

    /* A session of everyday commands costs no resume and no draft. */
    unlink("claude.argv");
    capture_into_log("git status", "everyday");
    capture_into_log("ls -la", "everyday");
    log = session_end("everyday", 1, &rc);
    CHECK_INT(rc, 0);
    CHECK(strstr(log, "nothing to write") != NULL);
    free(log);
    CHECK(access("claude.argv", F_OK) != 0);

    /* The agent declined it, so the next session that runs it costs no resume. */
    unlink("claude.argv");
    capture_into_log("curl -sSf https://example.org", "s4");
    log = session_end("s4", 1, &rc);
    CHECK_INT(rc, 0);
    CHECK(strstr(log, "nothing to write") != NULL);
    CHECK(strstr(log, "asking") == NULL);
    free(log);

    capture_into_log("dig +short b", "s5");
    test_file("config.toml", "claude = \"/nonexistent/claude\"\n");
    log = session_end("s5", 1, &rc);
    CHECK(strstr(log, "/nonexistent/claude exited with status 127") != NULL);
    free(log);

    test_file("config.toml", "bogus = 1\n");
    log = session_end("s3", 1, &rc);
    CHECK_INT(rc, -1);
    CHECK(strstr(log, "unknown key 'bogus'") != NULL);
    free(log);

    /* cwd comes from the payload. One that cannot be entered, or is no absolute path, stops
       the session end before anything is read, and the log keeps its commands. */
    test_file("config.toml", "");
    static const struct {
        const char *cwd, *why;
    } dirs[] = {
        {"/nonexistent/dir", "vade: cannot enter /nonexistent/dir: "},
        {"relative/dir", "vade: cannot enter relative/dir: not an absolute path\n"},
    };
    for (size_t k = 0; k < ARRAY_LEN(dirs); k++) {
        FILE *f = fopen("session.log", "w");
        CHECK_INT(hook_session_end("s3", dirs[k].cwd, NULL, f), -1);
        fclose(f);
        log = test_slurp("session.log");
        CHECK(strstr(log, dirs[k].why) != NULL);
        CHECK(strstr(log, "nothing to write") == NULL);
        free(log);
    }

    buf_free(&cfg);
    buf_free(&kbroot);
    buf_free(&err);
    test_home_end();
}

static const char model_script[] = "#!/bin/sh\n"
                                   "cat > \"$VADE_HOME/prompt\"\n"
                                   "echo called >> \"$VADE_HOME/model.calls\"\n"
                                   "cat \"$VADE_HOME/model.reply\"\n";

static void session_config(const char *home, const char *claude_reply)
{
    struct buf cfg = BUF_INIT;
    test_file("reply", claude_reply);
    chmod(test_file("claude", "#!/bin/sh\n"
                              "printf '%s\\n' \"$@\" > \"$VADE_HOME/claude.argv\"\n"
                              "cat \"$VADE_HOME/reply\"\n"),
          0755);
    chmod(test_file("model", model_script), 0755);
    buf_printf(&cfg, "claude = \"%s/claude\"\nmodel = \"exec:'%s/model'\"\n", home, home);
    test_file("config.toml", cfg.ptr);
    buf_free(&cfg);
}

static void test_session_end_agent_decides(void)
{
    const char *home = test_home_begin();
    int rc;
    test_file("kb/index.tsv", KB_INDEX_HEADER "\n");
    session_config(home, "NONE\n");
    test_file("model.reply", "---\nid: pv/copy\ntools: [pv]\n---\n## Goal\nG\n## Commands\nC\n"
                             "## Why these flags\nW\n## Gotchas\nX\n");

    /* The model does not override an agent that declined. */
    capture_into_log("pv a", "s1");
    char *log = session_end("s1", 1, &rc);
    CHECK_INT(rc, 0);
    CHECK(strstr(log, "declined   -                             pv") != NULL);
    CHECK(strstr(log, "created") == NULL);
    free(log);
    CHECK(access("model.calls", F_OK) != 0);
    CHECK(access("kb/pv/copy.md", F_OK) != 0);

    /* A reply vade cannot read is no decision, so the model still drafts. */
    session_config(home, "I could not find that conversation.\n");
    capture_into_log("socat a b", "s2");
    test_file("model.reply",
              "---\nid: socat/relay\ntools: [socat]\n---\n## Goal\nG\n## Commands\nC\n"
              "## Why these flags\nW\n## Gotchas\nX\n");
    log = session_end("s2", 1, &rc);
    CHECK_INT(rc, 0);
    CHECK(strstr(log, "no entries: I could not") != NULL);
    CHECK(strstr(log, "declined") == NULL);
    CHECK(strstr(log, "created    socat/relay") != NULL);
    free(log);

    /* A bad reply from the model reaches the log scrubbed. */
    session_config(home, "I could not find that conversation.\n");
    capture_into_log("dig a", "s3");
    test_file("model.reply", "token ghp_abcdefghijklmnopqrstuvwxyz0123456789\n");
    log = session_end("s3", 1, &rc);
    CHECK_INT(rc, -1);
    CHECK(strstr(log, "the model's reply is not an entry") != NULL);
    CHECK(strstr(log, "ghp_abcdef") == NULL);
    free(log);

    /* The agent sees what exists and may add a signature to it without new prose. */
    session_config(home, "---\nid: socat/relay\nsignatures: [\"socat::-u\"]\n---\n");
    capture_into_log("socat -u a b", "s4");
    log = session_end("s4", 1, &rc);
    CHECK_INT(rc, 0);
    CHECK(strstr(log, "noted      socat/relay") != NULL);
    free(log);
    char *argv = test_slurp("claude.argv");
    CHECK(argv && strstr(argv, "already has these entries") && strstr(argv, "- socat/relay:"));
    CHECK(argv && strstr(argv, "frontmatter alone"));
    CHECK(argv && !strstr(argv, "its own handbook"));
    free(argv);
    test_home_end();
}

/*
 * The fake binary records its arguments, and what is in its scratch directory when
 * the recipe names one, and leaves a file there as a harness's fork would.
 */
static const char fake_agent[] = "#!/bin/sh\n"
                                 "printf '%s\\n' \"$@\" > \"$VADE_HOME/agent.argv\"\n"
                                 "while [ $# -gt 1 ]; do\n"
                                 "  if [ \"$1\" = --session-dir ]; then\n"
                                 "    printf '%s' \"$2\" > \"$VADE_HOME/scratch\"\n"
                                 "    mkdir \"$2/deep\" && echo fork > \"$2/deep/fork.jsonl\"\n"
                                 "  fi\n"
                                 "  shift\n"
                                 "done\n"
                                 "echo NONE\n";

static const char pv_entry[] = "---\nid: pv/copy\ntools: [pv]\n---\n## Goal\nG\n## Commands\nC\n"
                               "## Why these flags\nW\n## Gotchas\nX\n";

/* One session end under row name, with a fake of its binary and a model that drafts. */
static char *recipe_end(const char *home, const char *name, const char *extra, int *rc)
{
    const struct harness *h = harness_named(name);
    struct buf cfg = BUF_INIT, bin = BUF_INIT;
    char path[1024];
    buf_printf(&bin, "bin/%s", h->binary);
    chmod(test_file(bin.ptr, fake_agent), 0755);
    chmod(test_file("model", model_script), 0755);
    test_file("model.reply", pv_entry);
    buf_printf(&cfg, "%s = \"%s/%s\"\nmodel = \"exec:'%s/model'\"\n%s", h->binary, home, bin.ptr,
               home, extra);
    test_file("config.toml", cfg.ptr);
    capture_into_log("pv a", "s1");
    snprintf(path, sizeof path, "%s/session.log", home);
    FILE *log = fopen(path, "w");
    *rc = hook_session_end("s1", home, h, log);
    fclose(log);
    buf_free(&cfg);
    buf_free(&bin);
    return test_slurp(path);
}

/* A recipe runs only when its promises all hold, and the model takes over otherwise. */
static void test_session_end_recipes(void)
{
    static const struct {
        const char *name;
        int runs;
        const char *words;
    } cases[] = {
        {"claude-code", 1, "--resume\ns1\n--fork-session\n"},
        {"pi", 1, "--fork\ns1\n--session-dir\n"},
        {"codex", 0, NULL},
        {"opencode", 0, NULL},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        const char *home = test_home_begin();
        int rc;
        test_file("kb/index.tsv", KB_INDEX_HEADER "\n");
        char *log = recipe_end(home, cases[k].name, "", &rc);
        CHECK_INT(rc, 0);
        CHECK_INT(access("agent.argv", F_OK) == 0, cases[k].runs);
        CHECK_INT(strstr(log, "asking ") != NULL, cases[k].runs);
        CHECK_INT(strstr(log, "created    pv/copy") != NULL, !cases[k].runs);
        free(log);
        if (cases[k].runs) {
            char *argv = test_slurp("agent.argv");
            CHECK(argv && strstr(argv, cases[k].words) != NULL);
            free(argv);
        }
        test_home_end();
    }

    /* The directory that pi forks into does not outlive the run. */
    const char *home = test_home_begin();
    int rc;
    test_file("kb/index.tsv", KB_INDEX_HEADER "\n");
    char *log = recipe_end(home, "pi", "", &rc);
    free(log);
    char *scratch = test_slurp("scratch");
    CHECK(scratch && strstr(scratch, "/vade-resume-") != NULL);
    CHECK(scratch && access(scratch, F_OK) != 0);
    free(scratch);
    test_home_end();

    /* config.toml turns the run off for any row, and the model drafts. */
    home = test_home_begin();
    test_file("kb/index.tsv", KB_INDEX_HEADER "\n");
    log = recipe_end(home, "pi", "resume = false\n", &rc);
    CHECK_INT(rc, 0);
    CHECK(access("agent.argv", F_OK) != 0);
    CHECK(strstr(log, "created    pv/copy") != NULL);
    free(log);
    test_home_end();

    /* A scratch directory that cannot be made is reported, and the model still drafts. */
    const char *was = getenv("TMPDIR");
    char *saved = was ? xstrdup(was) : NULL;
    home = test_home_begin();
    test_file("kb/index.tsv", KB_INDEX_HEADER "\n");
    setenv("TMPDIR", "/nonexistent/tmp", 1);
    log = recipe_end(home, "pi", "", &rc);
    if (saved)
        setenv("TMPDIR", saved, 1);
    else
        unsetenv("TMPDIR");
    CHECK(strstr(log, "vade: /nonexistent/tmp/vade-resume-") != NULL);
    CHECK(strstr(log, "created    pv/copy") != NULL);
    CHECK(access("agent.argv", F_OK) != 0);
    free(log);
    free(saved);
    test_home_end();
}

static void test_session_end_project(void)
{
    const char *home = test_home_begin();
    struct buf project = BUF_INIT, err = BUF_INIT, kbroot = BUF_INIT;
    int rc;
    test_file("kb/index.tsv", KB_INDEX_HEADER "\n");
    test_file("app/.vade/kb/index.tsv", KB_INDEX_HEADER "\n");
    buf_printf(&kbroot, "%s/kb", home);
    CHECK_INT(kb_git_init(kbroot.ptr, &err), 0);
    buf_printf(&project, "%s/app", home);
    session_config(home, "---\nid: deploy.sh/prod\ntools: [deploy.sh]\nscope: project\n"
                         "signatures: [\"deploy.sh::--prod\"]\n---\n## Goal\nG\n## Commands\nC\n"
                         "## Why these flags\nW\n## Gotchas\nX\n"
                         "---\nid: tar/create-archive\ntools: [tar]\nscope: global\n"
                         "signatures: [\"tar::-c,-f\"]\n---\n## Goal\nG\n## Commands\nC\n"
                         "## Why these flags\nW\n## Gotchas\nX\n");
    test_file("model.reply", "garbage\n");
    capture_into_log("./deploy.sh --prod", "s1");
    capture_into_log("tar -cf a.tar a", "s1");

    char path[1024];
    snprintf(path, sizeof path, "%s/session.log", home);
    FILE *f = fopen(path, "w");
    rc = hook_session_end("s1", project.ptr, harness_named("claude-code"), f);
    fclose(f);
    CHECK_INT(rc, 0);
    CHECK_INT(chdir(home), 0);

    /* Each draft goes where its scope says, and project review holds the commit. */
    CHECK(access("app/.vade/kb/deploy.sh/prod.md", F_OK) == 0);
    CHECK(access("kb/deploy.sh/prod.md", F_OK) != 0);
    CHECK(access("kb/tar/create-archive.md", F_OK) == 0);
    char *text = test_slurp("app/.vade/kb/deploy.sh/prod.md");
    CHECK(text && strstr(text, "scope: app\n") != NULL);
    free(text);
    char *argv = test_slurp("claude.argv");
    CHECK(argv && strstr(argv, "its own handbook") != NULL);
    free(argv);

    /* A project with no global base still authors. */
    test_home_end();
    buf_free(&project);
    buf_free(&kbroot);
    buf_free(&err);

    home = test_home_begin();
    test_file("app/.vade/kb/index.tsv", KB_INDEX_HEADER "\n");
    buf_printf(&project, "%s/app", home);
    session_config(home, "---\nid: tar/create-archive\ntools: [tar]\nscope: global\n"
                         "signatures: [\"tar::-c,-f\"]\n---\n## Goal\nG\n## Commands\nC\n"
                         "## Why these flags\nW\n## Gotchas\nX\n");
    test_file("model.reply", "garbage\n");
    capture_into_log("tar -cf a.tar a", "s1");
    snprintf(path, sizeof path, "%s/session.log", home);
    f = fopen(path, "w");
    rc = hook_session_end("s1", project.ptr, harness_named("claude-code"), f);
    fclose(f);
    CHECK_INT(rc, 0);
    CHECK_INT(chdir(home), 0);
    CHECK(access("app/.vade/kb/tar/create-archive.md", F_OK) == 0);
    buf_free(&project);
    test_home_end();
}

void suite_hook(void)
{
    RUN(test_shell_capture);
    RUN(test_contract);
    RUN(test_agent_prompt);
    RUN(test_session_end);
    RUN(test_session_end_bounds_bad_drafts);
    RUN(test_session_end_agent_decides);
    RUN(test_session_end_recipes);
    RUN(test_session_end_project);
}
