#include "test.h"

#include "hook.h"
#include "kb.h"

#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static sqlite3 *memdb(void)
{
    sqlite3 *db = NULL;
    sqlite3_open(":memory:", &db);
    return db;
}

#define BASH(event, extra)                                                                         \
    "{\"session_id\": \"abc-1\", \"cwd\": \"/src/app\", \"hook_event_name\": \"" event "\","       \
    " \"tool_name\": \"Bash\", \"tool_input\": {\"command\": \"make -j4 test\"" extra "}"

static void test_claude_payloads(void)
{
    static const struct {
        const char *payload;
        enum hook_kind kind;
        int has_exit;
        int exit_code;
    } cases[] = {
        {BASH("PostToolUse",
              "") ", \"tool_response\": {\"stdout\": \"ok\", \"interrupted\": false}}",
         HOOK_CAPTURE, 1, 0},
        {BASH("PostToolUse", "") "}", HOOK_CAPTURE, 1, 0},
        {BASH("PostToolUse", ", \"run_in_background\": true") "}", HOOK_CAPTURE, 0, 0},
        {BASH("PostToolUse", "") ", \"tool_response\": {\"interrupted\": true}}", HOOK_CAPTURE, 0,
         0},
        {BASH("PostToolUseFailure", "") ", \"error\": \"Exit code 2\\nmake: *** [test] Error 1\"}",
         HOOK_CAPTURE, 1, 2},
        {BASH("PostToolUseFailure", "") ", \"error\": \"Command timed out after 2m 0s\"}",
         HOOK_CAPTURE, 0, 0},
        {BASH("PostToolUseFailure", "") ", \"error\": \"Exit code 130\", \"is_interrupt\": true}",
         HOOK_CAPTURE, 0, 0},
        {BASH("PostToolUseFailure", "") ", \"error\": 7}", HOOK_CAPTURE, 0, 0},
        {"{\"hook_event_name\": \"PostToolUse\", \"tool_name\": \"Write\","
         " \"tool_input\": {\"file_path\": \"/x\"}}",
         HOOK_IGNORE, 0, 0},
        {"{\"hook_event_name\": \"Stop\", \"session_id\": \"abc-1\"}", HOOK_IGNORE, 0, 0},
    };
    sqlite3 *db = memdb();
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct hook_action a;
        struct buf err = BUF_INIT;
        CHECK_INT(hook_claude_code(db, cases[k].payload, &a, &err), 0);
        CHECK_INT(a.kind, cases[k].kind);
        if (a.kind == HOOK_CAPTURE) {
            CHECK_STR(a.capture.command, "make -j4 test");
            CHECK_STR(a.capture.cwd, "/src/app");
            CHECK_STR(a.capture.agent, "claude-code");
            CHECK_STR(a.capture.session_id, "abc-1");
            CHECK_INT(a.capture.has_exit, cases[k].has_exit);
            CHECK_INT(a.capture.exit_code, cases[k].exit_code);
        }
        hook_action_free(&a);
        buf_free(&err);
    }
    sqlite3_close(db);
}

static void test_claude_session_end(void)
{
    sqlite3 *db = memdb();
    struct hook_action a;
    struct buf err = BUF_INIT;
    CHECK_INT(hook_claude_code(db,
                               "{\"session_id\": \"9f1c-22\", \"cwd\": \"/src/app\","
                               " \"hook_event_name\": \"SessionEnd\", \"reason\": \"other\"}",
                               &a, &err),
              0);
    CHECK_INT(a.kind, HOOK_SESSION_END);
    CHECK_STR(a.session_id, "9f1c-22");
    CHECK_STR(a.cwd, "/src/app");
    hook_action_free(&a);

    CHECK_INT(hook_claude_code(db, "{\"session_id\": \"s\", \"hook_event_name\": \"SessionEnd\"}",
                               &a, &err),
              0);
    CHECK(a.cwd == NULL);
    hook_action_free(&a);
    buf_free(&err);
    sqlite3_close(db);
}

static void test_claude_errors(void)
{
    static const struct {
        const char *payload, *err;
    } cases[] = {
        {"not json", "claude-code: the payload is not valid JSON"},
        {"[1]", "claude-code: the payload must be a JSON object"},
        {"{\"tool_name\": \"Bash\"}", "claude-code: the payload has no hook_event_name"},
        {"{\"hook_event_name\": \"SessionEnd\"}",
         "claude-code: SessionEnd carries no usable session_id"},
        {"{\"hook_event_name\": \"SessionEnd\", \"session_id\": \"--resume\"}",
         "claude-code: SessionEnd carries no usable session_id"},
        {"{\"hook_event_name\": \"SessionEnd\", \"session_id\": 4}",
         "claude-code: SessionEnd carries no usable session_id"},
        {"{\"hook_event_name\": \"PostToolUse\", \"tool_name\": \"Bash\", \"tool_input\": {}}",
         "capture: command must be a string"},
        {"{\"hook_event_name\": \"PostToolUse\", \"tool_name\": \"Bash\","
         " \"tool_input\": {\"command\": \"ls\"}, \"cwd\": 3}",
         "capture: cwd must be a string"},
    };
    sqlite3 *db = memdb();
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct hook_action a;
        struct buf err = BUF_INIT;
        CHECK_INT(hook_claude_code(db, cases[k].payload, &a, &err), -1);
        CHECK_STR(err.ptr, cases[k].err);
        CHECK(a.session_id == NULL && a.capture.command == NULL);
        buf_free(&err);
    }
    sqlite3_close(db);
}

static void test_exit_code(void)
{
    static const struct {
        const char *in;
        int rc, code;
    } cases[] = {
        {"Exit code 1", 0, 1},
        {"Exit code 127\ncommand not found", 0, 127},
        {"Exit code 0\r\n", 0, 0},
        {"Exit code -1", -1, 0},
        {"Exit code 3x", -1, 0},
        {"Exit code ", -1, 0},
        {"Exit code 99999999999", -1, 0},
        {"exit code 1", -1, 0},
        {"Command timed out", -1, 0},
        {NULL, -1, 0},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        int code = 0;
        CHECK_INT(hook_exit_code(cases[k].in, &code), cases[k].rc);
        CHECK_INT(code, cases[k].code);
    }
}

static void test_valid_session(void)
{
    static const struct {
        const char *id;
        int ok;
    } cases[] = {
        {"0b1c6f3e-9a2d-4f1e-8c3b-2d4e5f6a7b8c", 1},
        {"session_1.2", 1},
        {"", 0},
        {"-x", 0},
        {"a b", 0},
        {"a;rm", 0},
        {"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
         "a"
         "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
         0},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++)
        CHECK_INT(hook_valid_session(cases[k].id), cases[k].ok);
}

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

static void test_shell_init(void)
{
    struct buf out = BUF_INIT;
    CHECK_INT(hook_shell_init("zsh", "/usr/local/bin/vade", &out), 0);
    CHECK(strstr(out.ptr, "add-zsh-hook preexec _vade_preexec") != NULL);
    CHECK(strstr(out.ptr, "/usr/local/bin/vade hook shell --exit-code $rc") != NULL);
    CHECK(strstr(out.ptr, "@VADE@") == NULL);
    buf_reset(&out);

    CHECK_INT(hook_shell_init("bash", "/opt/my tools/vade", &out), 0);
    CHECK(strstr(out.ptr, "PROMPT_COMMAND=\"__vade_prompt") != NULL);
    CHECK(strstr(out.ptr, "'/opt/my tools/vade' hook shell") != NULL);
    buf_reset(&out);

    CHECK_INT(hook_shell_init("fish", "vade", &out), -1);
    CHECK_INT(out.len, 0);
    buf_free(&out);
}

static void test_claude_setup(void)
{
    sqlite3 *db = memdb();
    struct buf out = BUF_INIT, err = BUF_INIT;
    struct buf json_only = BUF_INIT;
    CHECK_INT(hook_claude_setup(db, "/opt/it's/vade", 0, &out, &err), 0);

    /* The command sits alone on its line, so a copy cut at the edge no longer parses. */
    CHECK(strstr(out.ptr,
                 "\n            \"command\": \"'/opt/it'\\\\''s/vade' hook claude-code\"\n") !=
          NULL);
    CHECK(strstr(out.ptr, "claude mcp add --scope user vade -- '/opt/it'\\''s/vade' mcp") != NULL);
    CHECK(strstr(out.ptr, "'/opt/it'\\''s/vade' setup claude-code --json > vade-hooks.json") !=
          NULL);
    CHECK(strstr(out.ptr, "  '/opt/it'\\''s/vade' doctor\n") != NULL);

    /* --json prints the same block and nothing else. */
    CHECK_INT(hook_claude_setup(db, "/opt/it's/vade", 1, &json_only, &err), 0);
    CHECK(strncmp(json_only.ptr, "{\n  \"hooks\": {\n", 15) == 0);
    CHECK(strstr(out.ptr, json_only.ptr) != NULL);
    buf_free(&json_only);

    /* The block between the first "{" line and the "}" line is valid JSON. */
    const char *open = strstr(out.ptr, "\n{\n"), *close = strstr(out.ptr, "\n}\n");
    CHECK(open && close && close > open);
    if (open && close) {
        char *json = xstrndup(open + 1, (size_t)(close + 2 - (open + 1)));
        sqlite3_stmt *st = NULL;
        sqlite3_prepare_v2(db,
                           "SELECT json_valid(?1),"
                           " json_extract(?1, '$.hooks.PostToolUseFailure[0].matcher'),"
                           " json_type(?1, '$.hooks.SessionEnd[0].matcher')",
                           -1, &st, NULL);
        sqlite3_bind_text(st, 1, json, -1, SQLITE_STATIC);
        CHECK_INT(sqlite3_step(st), SQLITE_ROW);
        CHECK_INT(sqlite3_column_int(st, 0), 1);
        CHECK_STR((const char *)sqlite3_column_text(st, 1), "Bash");
        CHECK(sqlite3_column_type(st, 2) == SQLITE_NULL);
        sqlite3_finalize(st);
        free(json);
    }
    buf_free(&out);
    buf_free(&err);
    sqlite3_close(db);
}

#define GROUP(matcher, command)                                                                    \
    "[{" matcher "\"hooks\": [{\"type\": \"command\", \"command\": \"" command "\"}]}]"
#define ON_BASH "\"matcher\": \"Bash\", "

static void test_claude_merge(void)
{
    static const struct {
        const char *settings; /* NULL for no file */
        enum hook_step step[DOCTOR_EVENTS];
        size_t others;
        const char *has[2]; /* in the merged text */
    } cases[] = {
        {NULL, {HOOK_ADD, HOOK_ADD, HOOK_ADD}, 0, {NULL}},
        {"{\"hooks\": {\"PostToolUse\": " GROUP(
             ON_BASH,
             "@VADE@ hook claude-code") ","
                                        " \"PostToolUseFailure\": " GROUP(
                                            "", "vade hook claude-code") ","
                                                                         " \"SessionEnd\": " GROUP(
                                                                             "",
                                                                             "@VADE@ hook "
                                                                             "claude-code") "}}",
         {HOOK_KEEP, HOOK_KEEP, HOOK_KEEP},
         0,
         {NULL}},

        /* A stale program is replaced, and what surrounds it stays. */
        {"{\"hooks\": {\"PostToolUse\": " GROUP(
             ON_BASH,
             "VADE_HOME=/x /nonexistent/vade hook "
             "claude-code") ","
                            " \"SessionEnd\": " GROUP("", "@OLD@ hook claude-code --no-agent") "}}",
         {HOOK_UPDATE, HOOK_ADD, HOOK_UPDATE},
         0,
         {"\"command\": \"VADE_HOME=/x @VADE@ hook claude-code\"",
          "\"command\": \"@VADE@ hook claude-code --no-agent\""}},

        /* A program only a shell resolves is kept; a hook that misses Bash does not count. */
        {"{\"hooks\": {\"PostToolUse\": [{\"matcher\": \"Edit\", \"hooks\": [{\"type\": "
         "\"command\", \"command\": \"@VADE@ hook claude-code\"}, {\"type\": \"command\", "
         "\"command\": \"prettier\"}]}],"
         " \"PostToolUseFailure\": " GROUP(
             "\"matcher\": \"*\", ",
             "$HOME/vade hook claude-code") ","
                                            " \"Stop\": [{\"hooks\": [{\"type\": \"prompt\", "
                                            "\"prompt\": \"done?\"}]}]}}",
         {HOOK_ADD, HOOK_KEEP, HOOK_ADD},
         2,
         {"\"matcher\": \"Edit\"", "\"prompt\": \"done?\""}},

        /* Other keys keep their order, escapes and empty values. */
        {"{\"model\": \"opus\", \"env\": {\"Q\": \"a\\\"b\\\\\"}, \"permissions\": {\"allow\": "
         "[], \"deny\": {}}}",
         {HOOK_ADD, HOOK_ADD, HOOK_ADD},
         0,
         {"{\n  \"model\": \"opus\",\n  \"env\": {\n    \"Q\": \"a\\\"b\\\\\"\n  },\n"
          "  \"permissions\": {\n    \"allow\": [],\n    \"deny\": {}\n  },\n  \"hooks\": {\n"}},
    };
    static const struct {
        const char *settings;
        const char *err;
    } bad[] = {
        {"", "is not valid JSON at line 1, column 1"},
        {"{\n  \"a\": tru\n}", "is not valid JSON at line 2, column 8"},
        {"{\"a\": 1,}", "is not valid JSON, which allows no comments or trailing commas"},
        {"[1]", "holds JSON but not an object"},
        {"{\"hooks\": []}", "has a hooks key that is not an object"},
        {"{\"hooks\": {\"SessionEnd\": {}}}", "has a hooks.SessionEnd key that is not an array"},
    };

    test_home_begin();
    struct buf vade = BUF_INIT, old = BUF_INIT, json = BUF_INIT, err = BUF_INIT;
    struct buf text = BUF_INIT, want = BUF_INIT, step = BUF_INIT, path = BUF_INIT;
    char *saved = getenv("PATH") ? xstrdup(getenv("PATH")) : NULL;
    sqlite3 *db = memdb();
    const char *file = test_file("bin/vade", "#!/bin/sh\n");
    chmod(file, 0755);
    self_path(file, &vade);
    file = test_file("bin/old", "#!/bin/sh\n");
    chmod(file, 0755);
    self_path(file, &old);

    /* A bare vade finds this one. */
    buf_printf(&path, "%.*s:/usr/bin:/bin", (int)(strrchr(vade.ptr, '/') - vade.ptr), vade.ptr);
    setenv("PATH", path.ptr, 1);

    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct hook_plan plan, again;
        buf_reset(&step);
        buf_reset(&text);
        if (cases[k].settings) {
            buf_replace(cases[k].settings, "@VADE@", vade.ptr, &step);
            buf_replace(step.ptr, "@OLD@", old.ptr, &text);
        }
        CHECK_INT(hook_claude_merge(db, cases[k].settings ? text.ptr : NULL, vade.ptr, &plan, &err),
                  0);
        for (int ev = 0; ev < DOCTOR_EVENTS; ev++)
            if (plan.step[ev] != cases[k].step[ev])
                test_fail(__FILE__, __LINE__, "case %zu, %s: step %d, want %d", k,
                          doctor_events[ev], plan.step[ev], cases[k].step[ev]);
        CHECK_INT(plan.others, cases[k].others);
        for (size_t h = 0; h < ARRAY_LEN(cases[k].has) && cases[k].has[h]; h++) {
            buf_reset(&want);
            buf_replace(cases[k].has[h], "@VADE@", vade.ptr, &want);
            if (!plan.text || !strstr(plan.text, want.ptr))
                test_fail(__FILE__, __LINE__, "case %zu: no '%s' in\n%s", k, want.ptr,
                          plan.text ? plan.text : "(null)");
        }

        /* What setup writes, setup keeps. */
        int keep = cases[k].step[0] == HOOK_KEEP && cases[k].step[1] == HOOK_KEEP &&
                   cases[k].step[2] == HOOK_KEEP;
        CHECK(keep ? !plan.text : plan.text != NULL);
        if (plan.text) {
            CHECK_INT(hook_claude_merge(db, plan.text, vade.ptr, &again, &err), 0);
            CHECK(!again.text);
            CHECK_INT(again.others, cases[k].others);
            hook_plan_free(&again);
        }
        hook_plan_free(&plan);
    }

    /* A file of its own holds exactly what --json prints. */
    struct hook_plan plan;
    CHECK_INT(hook_claude_merge(db, NULL, vade.ptr, &plan, &err), 0);
    CHECK_INT(hook_claude_setup(db, vade.ptr, 1, &json, &err), 0);
    CHECK_STR(plan.text, json.ptr);
    CHECK_STR(plan.runs[0], NULL);
    hook_plan_free(&plan);

    /* A stale hook names the program it ran, and a kept one the program it runs. */
    buf_reset(&text);
    buf_replace("{\"hooks\": {\"SessionEnd\": " GROUP(
                    "", "@OLD@ hook claude-code") ","
                                                  " \"PostToolUse\": " GROUP(
                                                      ON_BASH, "vade hook claude-code") "}}",
                "@OLD@", old.ptr, &text);
    CHECK_INT(hook_claude_merge(db, text.ptr, vade.ptr, &plan, &err), 0);
    CHECK_INT(plan.step[DOCTOR_END], HOOK_UPDATE);
    CHECK_STR(plan.runs[DOCTOR_END], old.ptr);
    CHECK_INT(plan.step[DOCTOR_POST], HOOK_KEEP);
    CHECK_STR(plan.runs[DOCTOR_POST], "vade");
    hook_plan_free(&plan);

    for (size_t k = 0; k < ARRAY_LEN(bad); k++) {
        buf_reset(&err);
        CHECK_INT(hook_claude_merge(db, bad[k].settings, vade.ptr, &plan, &err), -1);
        CHECK_STR(err.ptr, bad[k].err);
        CHECK(!plan.text);
    }

    if (saved)
        setenv("PATH", saved, 1);
    else
        unsetenv("PATH");
    free(saved);
    sqlite3_close(db);
    buf_free(&vade);
    buf_free(&old);
    buf_free(&json);
    buf_free(&err);
    buf_free(&text);
    buf_free(&want);
    buf_free(&step);
    buf_free(&path);
    test_home_end();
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
    *rc = hook_session_end(session, getenv("VADE_HOME"), agent, log);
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

    FILE *f = fopen("session.log", "w");
    CHECK_INT(hook_session_end("s3", "/nonexistent/dir", 0, f), -1);
    fclose(f);
    log = test_slurp("session.log");
    CHECK(strstr(log, "cannot enter /nonexistent/dir") != NULL);
    free(log);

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
    rc = hook_session_end("s1", project.ptr, 1, f);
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
    rc = hook_session_end("s1", project.ptr, 1, f);
    fclose(f);
    CHECK_INT(rc, 0);
    CHECK_INT(chdir(home), 0);
    CHECK(access("app/.vade/kb/tar/create-archive.md", F_OK) == 0);
    buf_free(&project);
    test_home_end();
}

void suite_hook(void)
{
    RUN(test_claude_payloads);
    RUN(test_claude_session_end);
    RUN(test_claude_errors);
    RUN(test_exit_code);
    RUN(test_valid_session);
    RUN(test_shell_capture);
    RUN(test_shell_init);
    RUN(test_claude_setup);
    RUN(test_claude_merge);
    RUN(test_agent_prompt);
    RUN(test_session_end);
    RUN(test_session_end_bounds_bad_drafts);
    RUN(test_session_end_agent_decides);
    RUN(test_session_end_project);
}
