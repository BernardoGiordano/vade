#include "test.h"

#include "capture.h"
#include "doctor.h"
#include "harness.h"
#include "install.h"
#include "kb.h"
#include "logdb.h"

#include <stdlib.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#define DAY_MS 86400000LL
#define NOW_MS 1762437600000LL /* 2025-11-06 14:00 UTC */

/* A fresh home with an executable that stands in for this vade. */
struct fixture {
    char home[1024];
    char vade[1024];
    char claude[1024 + sizeof "/.claude"]; /* home and its suffix always fit */
};

static void fixture_begin(struct fixture *f)
{
    snprintf(f->home, sizeof f->home, "%s", test_home_begin());
    snprintf(f->vade, sizeof f->vade, "%s", test_file("bin/vade", "#!/bin/sh\n"));
    snprintf(f->claude, sizeof f->claude, "%s/claude", f->home);
    chmod(f->vade, 0755);
    setenv("CLAUDE_CONFIG_DIR", f->claude, 1);
}

/* The links after settings, all healthy: a base, a capture and a session end. */
static void healthy(void)
{
    struct buf e = BUF_INIT;
    sqlite3 *db = NULL;
    int stored = 0;
    char cmd[] = "git status", agent[] = "claude-code";
    struct capture c = {cmd, NULL, agent, NULL, NOW_MS, 1, 0};
    test_file("kb/index.tsv", KB_INDEX_HEADER "\n");
    CHECK_INT(capture_open(&db, &e), 0);
    CHECK_INT(capture_store(db, &c, &stored, &e), 0);
    sqlite3_close(db);
    test_file("authoring.log",
              "== 2025-11-06 13:00:00 session s1\n"
              "nothing to write: the session ran nothing new that needs an entry\n");
    buf_free(&e);
}

static char *run_env(const struct doctor_env *env, enum doctor_level *lv)
{
    FILE *out = test_tmpfile();
    struct term t;
    struct buf b = BUF_INIT;
    term_open(&t, out);
    *lv = doctor_run(env, &t);
    rewind(out);
    read_all(out, 1u << 20, &b);
    fclose(out);
    return buf_detach(&b);
}

static char *run(const struct fixture *f, enum doctor_level *lv)
{
    struct doctor_env env = {f->vade, f->home, NOW_MS, 0};
    setenv("CLAUDE_CONFIG_DIR", f->claude, 1);
    return run_env(&env, lv);
}

/* Write settings with @VADE@ replaced by the fixture's vade. */
static void settings(const struct fixture *f, const char *rel, const char *text)
{
    struct buf b = BUF_INIT;
    buf_replace(text, "@VADE@", f->vade, &b);
    test_file(rel, buf_str(&b));
    buf_free(&b);
}

/* Registers vade's MCP server in dir's own file, as 'vade setup' would. dir is
 * relative to the current CLAUDE_CONFIG_DIR, CODEX_HOME or OPENCODE_CONFIG_DIR
 * (or XDG_CONFIG_HOME's opencode), not always "claude", "codex" or "opencode". */
static void mcp_registered(const char *dir, const char *name)
{
    struct buf rel = BUF_INIT;
    if (strcmp(name, "claude-code") == 0) {
        buf_printf(&rel, "%s/.claude.json", dir);
        test_file(rel.ptr, "{\"mcpServers\": {\"vade\": {\"command\": \"vade\", \"args\": "
                           "[\"mcp\"]}}}");
    } else if (strcmp(name, "codex") == 0) {
        buf_printf(&rel, "%s/config.toml", dir);
        test_file(rel.ptr, "[mcp_servers.vade]\ncommand = \"vade\"\n");
    } else if (strcmp(name, "opencode") == 0) {
        buf_printf(&rel, "%s/opencode.json", dir);
        test_file(rel.ptr, "{\"mcp\": {\"vade\": {\"type\": \"local\"}}}");
    }
    buf_free(&rel);
}

/* One hook group of a settings file. matcher is JSON text, or NULL for none. */
struct hookspec {
    const char *event;
    const char *matcher;
    const char *command;
};

#define BASH      "\"Bash\""
#define VADE_HOOK "@VADE@ hook claude-code"

static void build(const struct hookspec *h, size_t n, struct buf *out)
{
    buf_puts(out, "{\"hooks\": {");
    for (size_t k = 0; k < n && h[k].event; k++) {
        buf_printf(out, "%s\"%s\": [{", k ? ", " : "", h[k].event);
        if (h[k].matcher)
            buf_printf(out, "\"matcher\": %s, ", h[k].matcher);
        buf_printf(out, "\"hooks\": [{\"type\": \"command\", \"command\": \"%s\"}]}]",
                   h[k].command);
    }
    buf_puts(out, "}}");
}

/* Settings at rel that run command on all three events, as vade setup prints them. */
static void all_three(const struct fixture *f, const char *rel, const char *command)
{
    const struct hookspec h[] = {
        {"PostToolUse", BASH, command},
        {"PostToolUseFailure", BASH, command},
        {"SessionEnd", NULL, command},
    };
    struct buf b = BUF_INIT;
    build(h, ARRAY_LEN(h), &b);
    settings(f, rel, b.ptr);
    buf_free(&b);
}

static void test_settings(void)
{
    static const struct {
        const char *raw; /* the file, or NULL to build it from hooks */
        struct hookspec hooks[3];
        enum doctor_level lv;
        const char *has[3];
    } cases[] = {
        {NULL,
         {{"PostToolUse", BASH, VADE_HOOK},
          {"PostToolUseFailure", BASH, VADE_HOOK},
          {"SessionEnd", NULL, VADE_HOOK}},
         DOCTOR_OK,
         {"ok    settings  ", "runs this vade on PostToolUse, PostToolUseFailure, SessionEnd"}},
        {NULL,
         {{"PostToolUse", "\"Bash|Edit\"", VADE_HOOK},
          {"PostToolUseFailure", "\"*\"", "VADE_HOME=/x " VADE_HOOK},
          {"SessionEnd", NULL, VADE_HOOK " --no-agent"}},
         DOCTOR_OK,
         {"runs this vade on PostToolUse, PostToolUseFailure, SessionEnd"}},
        {NULL,
         {{"PostToolUse", BASH, VADE_HOOK}},
         DOCTOR_WARN,
         {"runs this vade on PostToolUse\n", "no PostToolUseFailure hook runs vade",
          "no SessionEnd hook runs vade, so sessions end without writing entries"}},
        {NULL,
         {{"PostToolUseFailure", NULL, VADE_HOOK}, {"SessionEnd", NULL, VADE_HOOK}},
         DOCTOR_FAIL,
         {"no PostToolUse hook runs vade, so commands that succeed are not captured"}},
        {NULL,
         {{"PostToolUse", "\"Edit|Write\"", VADE_HOOK}},
         DOCTOR_FAIL,
         {"the PostToolUse hook that runs vade matches 'Edit|Write', not Bash",
          "no settings file runs vade hook claude-code"}},
        {NULL, {{"PostToolUse", "5", VADE_HOOK}}, DOCTOR_FAIL, {"matches '5', not Bash"}},
        {NULL, {{"PostToolUse", "\"(\"", VADE_HOOK}}, DOCTOR_FAIL, {"matches '(', not Bash"}},
        {NULL, {{"PostToolUse", "\"\"", VADE_HOOK}}, DOCTOR_WARN, {"on PostToolUse\n"}},
        {NULL, {{"PostToolUse", "null", VADE_HOOK}}, DOCTOR_WARN, {"on PostToolUse\n"}},
        {NULL,
         {{"PostToolUse", BASH, "/nonexistent/vade hook claude-code"}},
         DOCTOR_FAIL,
         {"PostToolUse runs /nonexistent/vade, which is not an executable file",
          "no settings file runs vade hook claude-code"}},
        {NULL,
         {{"PostToolUse", BASH, "/bin/sh hook claude-code"}},
         DOCTOR_WARN,
         {"PostToolUse runs ", ", not this vade ("}},
        {NULL,
         {{"PostToolUse", BASH, "$HOME/vade hook claude-code"}},
         DOCTOR_WARN,
         {"PostToolUse runs $HOME/vade, which vade doctor cannot resolve"}},
        {NULL,
         {{"PostToolUse", BASH, "rtk hook claude"}, {"Stop", NULL, VADE_HOOK}},
         DOCTOR_FAIL,
         {"has no vade hooks", "no settings file runs vade hook claude-code"}},
        {"{\"hooks\": {\"PostToolUse\": [{\"hooks\": [{\"type\": \"prompt\", "
         "\"command\": \"" VADE_HOOK "\"}]}]}}",
         {{NULL, NULL, NULL}},
         DOCTOR_FAIL,
         {"has no vade hooks"}},
        {"{}", {{NULL, NULL, NULL}}, DOCTOR_FAIL, {"has no vade hooks"}},

        /* Setup refuses these, and doctor says why in the same words. */
        {"{\"hooks\": [1, 2], \"other\": {\"PostToolUse\": 1}}",
         {{NULL, NULL, NULL}},
         DOCTOR_FAIL,
         {"has a hooks key that is not an object, so Claude Code cannot read its hooks"}},
        {"{\"hooks\": {\"PostToolUse\": \"x\", \"SessionEnd\": [3]}}",
         {{NULL, NULL, NULL}},
         DOCTOR_FAIL,
         {"has a hooks.PostToolUse key that is not an array, so Claude Code cannot read its "
          "hooks"}},
        {"[]", {{NULL, NULL, NULL}}, DOCTOR_FAIL, {"holds JSON but not an object"}},
        {"{\"disableAllHooks\": true}",
         {{NULL, NULL, NULL}},
         DOCTOR_FAIL,
         {"sets disableAllHooks, so Claude Code runs no hooks"}},
        {"{\"disableAllHooks\": false, \"hooks\": {\"PostToolUse\": [{\"hooks\": "
         "[{\"type\": \"command\", \"command\": \"" VADE_HOOK "\"}]}]}}",
         {{NULL, NULL, NULL}},
         DOCTOR_WARN,
         {"runs this vade on PostToolUse\n"}},
        {"{\n  \"hooks\": {\n    \"SessionEnd\": [{\"hooks\": [{\"command\": \"/x/v\n",
         {{NULL, NULL, NULL}},
         DOCTOR_FAIL,
         {"is not valid JSON at line 3, column 48, so Claude Code ignores all of it"}},
        {"{\"hooks\": {},}",
         {{NULL, NULL, NULL}},
         DOCTOR_FAIL,
         {"is not valid JSON, which allows no comments or trailing commas, so Claude Code ignores "
          "all of it"}},
        {"{\"a\": 1 \"b\": 2}", {{NULL, NULL, NULL}}, DOCTOR_FAIL, {"at line 1, column 9,"}},
        {"", {{NULL, NULL, NULL}}, DOCTOR_FAIL, {"is not valid JSON"}},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct fixture f;
        struct buf text = BUF_INIT;
        enum doctor_level lv;
        fixture_begin(&f);
        healthy();
        mcp_registered("claude", "claude-code");
        if (cases[k].raw)
            buf_puts(&text, cases[k].raw);
        else
            build(cases[k].hooks, ARRAY_LEN(cases[k].hooks), &text);
        settings(&f, "claude/settings.json", buf_str(&text));
        char *out = run(&f, &lv);
        if (lv != cases[k].lv)
            test_fail(__FILE__, __LINE__, "case %zu: level %d, want %d\n%s", k, lv, cases[k].lv,
                      out);
        for (size_t h = 0; h < 3 && cases[k].has[h]; h++)
            if (!strstr(out, cases[k].has[h]))
                test_fail(__FILE__, __LINE__, "case %zu: '%s' not in\n%s", k, cases[k].has[h], out);
        free(out);
        buf_free(&text);
        test_home_end();
    }
}

static void test_settings_files(void)
{
    struct fixture f;
    enum doctor_level lv;
    char *out;

    /* Project settings count, and a local file in the project can break them. */
    fixture_begin(&f);
    healthy();
    mcp_registered("claude", "claude-code");
    all_three(&f, ".claude/settings.json", VADE_HOOK);
    out = run(&f, &lv);
    CHECK_INT(lv, DOCTOR_OK);
    CHECK(strstr(out, "/.claude/settings.json runs this vade on PostToolUse") != NULL);
    free(out);
    settings(&f, ".claude/settings.local.json", "{\"disableAllHooks\": true}");
    out = run(&f, &lv);
    CHECK_INT(lv, DOCTOR_FAIL);
    CHECK(strstr(out, "settings.local.json sets disableAllHooks") != NULL);
    free(out);
    test_home_end();

    /* With the Claude Code directory at the working directory, its file is read once. */
    fixture_begin(&f);
    healthy();
    snprintf(f.claude, sizeof f.claude, "%s/.claude", f.home);
    mcp_registered(".claude", "claude-code");
    all_three(&f, ".claude/settings.json", VADE_HOOK);
    out = run(&f, &lv);
    CHECK_INT(lv, DOCTOR_OK);
    const char *first = strstr(out, "settings.json runs this vade");
    CHECK(first && !strstr(first + 1, "settings.json runs this vade"));
    free(out);
    test_home_end();

    /* No Claude Code here says nothing about it. */
    fixture_begin(&f);
    healthy();
    struct doctor_env env = {f.vade, NULL, NOW_MS, 0};
    out = run_env(&env, &lv);
    CHECK_INT(lv, DOCTOR_OK);
    CHECK(strstr(out, "settings  ") == NULL);
    free(out);

    /* A project file shows Claude Code is here, with no known home for the user's file. */
    const char *was = getenv("HOME");
    char *saved_home = was ? xstrdup(was) : NULL;
    test_file(".claude/settings.json", "{}");
    unsetenv("CLAUDE_CONFIG_DIR");
    unsetenv("HOME");
    env.cwd = f.home;
    out = run_env(&env, &lv);
    CHECK_INT(lv, DOCTOR_FAIL);
    CHECK(strstr(out, "setup claude-code' to add vade's hooks to ~/.claude/settings.json\n"));
    free(out);
    if (saved_home)
        setenv("HOME", saved_home, 1);
    free(saved_home);
    unlink(".claude/settings.json");

    /* A settings path that is a directory cannot be read. */
    test_file("claude/settings.json/x", "");
    out = run(&f, &lv);
    CHECK_INT(lv, DOCTOR_FAIL);
    CHECK(strstr(out, "claude/settings.json: ") != NULL);
    CHECK(strstr(out, "to add vade's hooks to ") && strstr(out, "/claude/settings.json\n"));
    free(out);
    test_home_end();
}

/* What vade setup claude-code --json prints passes, and a copy cut at the terminal's edge fails. */
static void test_settings_from_setup(void)
{
    struct fixture f;
    enum doctor_level lv;
    struct buf json = BUF_INIT, err = BUF_INIT, cut = BUF_INIT;
    fixture_begin(&f);
    healthy();
    mcp_registered("claude", "claude-code");
    CHECK_INT(install_json(harness_named("claude-code"), f.vade, &json, &err), 0);
    test_file("claude/settings.json", json.ptr);
    char *out = run(&f, &lv);
    CHECK_INT(lv, DOCTOR_OK);
    CHECK(strstr(out, "runs this vade on PostToolUse, PostToolUseFailure, SessionEnd") != NULL);
    free(out);

    for (const char *p = json.ptr; *p;) {
        size_t n = strcspn(p, "\n");
        buf_put(&cut, p, n < 40 ? n : 40);
        buf_putc(&cut, '\n');
        p += n + (p[n] == '\n');
    }
    test_file("claude/settings.json", cut.ptr);
    out = run(&f, &lv);
    CHECK_INT(lv, DOCTOR_FAIL);
    CHECK(strstr(out, "is not valid JSON at line 9, column 41, so Claude Code ignores") != NULL);
    free(out);
    buf_free(&json);
    buf_free(&err);
    buf_free(&cut);
    test_home_end();
}

static void test_captures(void)
{
    struct fixture f;
    enum doctor_level lv;
    struct buf e = BUF_INIT;
    sqlite3 *db = NULL;
    int stored = 0;
    fixture_begin(&f);
    all_three(&f, "claude/settings.json", VADE_HOOK);
    mcp_registered("claude", "claude-code");
    test_file("kb/index.tsv", KB_INDEX_HEADER "\n");

    char *out = run(&f, &lv);
    CHECK_INT(lv, DOCTOR_WARN);
    CHECK(strstr(out, "warn  captures  no ") && strstr(out, "/log.db yet, so vade has captured "));
    free(out);

    test_file("log.db", "not a database at all, just text that is long enough to read\n");
    out = run(&f, &lv);
    CHECK_INT(lv, DOCTOR_FAIL);
    CHECK(strstr(out, "fail  captures  ") != NULL);
    free(out);
    unlink("log.db");

    CHECK_INT(capture_open(&db, &e), 0);
    out = run(&f, &lv);
    CHECK(strstr(out, "/log.db holds no captures yet") != NULL);
    free(out);

    char cmd_a[] = "git status", agent_a[] = "claude-code", cmd_b[] = "ls -la", agent_b[] = "user";
    struct capture a = {cmd_a, NULL, agent_a, NULL, 1762437120000LL, 1, 0};
    struct capture b = {cmd_b, NULL, agent_b, NULL, 1762437180000LL, 1, 0};
    CHECK_INT(capture_store(db, &a, &stored, &e), 0);
    CHECK_INT(capture_store(db, &a, &stored, &e), 0);
    CHECK_INT(capture_store(db, &b, &stored, &e), 0);
    sqlite3_close(db);
    struct doctor_env env = {f.vade, f.home, NOW_MS, 1};
    out = run_env(&env, &lv);
    CHECK(strstr(out, "warn  captures  VADE_DISABLE is set here") != NULL);
    const char *user =
        strstr(out, "ok    captures  user: 1 command, the last on 2025-11-06 13:53\n");
    const char *agent =
        strstr(out, "ok    captures  claude-code: 2 commands, the last on 2025-11-06 13:52\n");
    CHECK(user && agent && user < agent);
    free(out);
    buf_free(&e);
    test_home_end();
}

/* A wrapped agent that never reached vade-sh, in a fixture home. */
static void test_wrap_captured_nothing(void)
{
    struct fixture f;
    enum doctor_level lv;
    struct buf e = BUF_INIT;
    sqlite3 *db = NULL;
    int stored = 0;
    fixture_begin(&f);
    all_three(&f, "claude/settings.json", VADE_HOOK);
    mcp_registered("claude", "claude-code");
    healthy();

    CHECK_INT(capture_open(&db, &e), 0);
    CHECK_INT(logdb_wrap_end(db, "aider", "w1", NOW_MS - DAY_MS, &e), 0);
    char *out = run(&f, &lv);
    CHECK_INT(lv, DOCTOR_WARN);
    CHECK(strstr(out, "warn  captures  vade wrap captured nothing from aider on 2025-11-05 14:00\n"
                      "                if it ran commands, it does not read $SHELL") != NULL);
    free(out);

    /* A capture in that session clears it, because the agent does read $SHELL. */
    char cmd[] = "jq .a", agent[] = "aider", session[] = "w1";
    struct capture c = {cmd, NULL, agent, session, NOW_MS - DAY_MS, 1, 0};
    CHECK_INT(capture_store(db, &c, &stored, &e), 0);
    out = run(&f, &lv);
    CHECK(strstr(out, "vade wrap captured nothing") == NULL);
    free(out);

    /* So does time: a wrap from over a week ago says nothing about today. */
    CHECK_INT(logdb_wrap_end(db, "goose", "w2", NOW_MS - 8 * DAY_MS, &e), 0);
    out = run(&f, &lv);
    CHECK(strstr(out, "goose") == NULL);
    free(out);

    /* A log no newer vade has written to has no such table, and that is no finding. */
    sqlite3_exec(db, "DROP TABLE wraps", NULL, NULL, NULL);
    out = run(&f, &lv);
    CHECK(lv != DOCTOR_FAIL);
    CHECK(strstr(out, "wraps") == NULL);
    free(out);

    sqlite3_close(db);
    buf_free(&e);
    test_home_end();
}

static void test_base_config(void)
{
    struct fixture f;
    enum doctor_level lv;
    fixture_begin(&f);
    all_three(&f, "claude/settings.json", VADE_HOOK);

    char *out = run(&f, &lv);
    CHECK_INT(lv, DOCTOR_FAIL);
    CHECK(strstr(out, "fail  base      no knowledge base, so session end has nowhere to write; "
                      "run 'vade init'\n") != NULL);
    CHECK(strstr(out, "ok    config    no model is set, so only an agent that resumes its session "
                      "writes entries\n") != NULL);
    free(out);

    test_file("kb/index.tsv", KB_INDEX_HEADER "\n");
    test_file("app/.vade/kb/index.tsv", KB_INDEX_HEADER "\n");
    test_file("config.toml", "model = \"exec:/bin/cat\"\n");
    struct buf app = BUF_INIT;
    buf_printf(&app, "%s/app", f.home);
    struct doctor_env env = {f.vade, app.ptr, NOW_MS, 0};
    out = run_env(&env, &lv);
    CHECK(strstr(out, "ok    base      app: 0 entries in ") != NULL);
    CHECK(strstr(out, "ok    base      global: 0 entries in ") != NULL);
    CHECK(strstr(out, "/kb, outside git, so vade commits none of it\n") != NULL);
    CHECK(strstr(out, "ok    config    model exec:/bin/cat drafts entries\n") != NULL);
    free(out);

    /* Where the global base sits says whether vade commits it: not in a larger repository, such
       as a vault's, and only in one of its own. */
    struct buf kb = BUF_INIT, e = BUF_INIT;
    buf_printf(&kb, "%s/kb", f.home);
    CHECK_INT(kb_git_init(f.home, &e), 0);
    out = run_env(&env, &lv);
    CHECK(strstr(out, "/kb, inside the repository at ") != NULL);
    CHECK(strstr(out, ", so vade commits none of it\n") != NULL);
    free(out);
    CHECK_INT(kb_git_init(kb.ptr, &e), 0);
    out = run_env(&env, &lv);
    CHECK(strstr(out, "/kb\n") != NULL);
    CHECK(strstr(out, "commits none of it") == NULL);
    free(out);
    char *path = xstrdup(getenv("PATH"));
    setenv("PATH", "/dev/null", 1);
    out = run_env(&env, &lv);
    CHECK(strstr(out, "warn  base      global: 0 entries in ") != NULL);
    CHECK(strstr(out, "/kb; git is not installed, so vade cannot commit it\n") != NULL);
    free(out);
    setenv("PATH", path, 1);
    free(path);
    buf_free(&kb);
    buf_free(&e);

    test_file("app/.vade/kb/index.tsv", KB_INDEX_HEADER "\nonly one column\n");
    test_file("config.toml", "modle = 1\n");
    out = run_env(&env, &lv);
    CHECK_INT(lv, DOCTOR_FAIL);
    CHECK(strstr(out, "fail  base      ") != NULL);
    CHECK(strstr(out, "fail  config    config.toml: ") != NULL);
    free(out);
    buf_free(&app);
    test_home_end();
}

static void test_session(void)
{
    static const struct {
        const char *log; /* NULL for no authoring.log */
        enum doctor_level lv;
        const char *has[4];
    } cases[] = {
        {NULL, DOCTOR_WARN, {"warn  session   no session has ended through a vade hook yet"}},
        {"", DOCTOR_WARN, {"/authoring.log records no session end yet\n"}},
        {"stray line\n", DOCTOR_WARN, {"/authoring.log records no session end yet\n"}},
        {"== 2025-11-06 09:00:00 session s1\nadded      old/one  /p\n"
         "== 2025-11-06 10:33:09 session s2\n"
         "asking claude for entries on 3 signatures\n"
         "added      git/x  /p\nenriched   git/y  /p\nadded      git/z  /p\n"
         "declined   -  cmp\n"
         "vade: redacted 1 secret-looking word in git/x\n"
         "\n"
         "no drafts: no model is configured in config.toml\n",
         DOCTOR_OK,
         {"ok    session   2025-11-06 10:33:09 session s2\n"
          "                asking claude for entries on 3 signatures\n"
          "                enriched 1, added 2, declined 1\n"
          "                vade: redacted 1 secret-looking word in git/x\n"
          "                no drafts: no model is configured in config.toml\n"}},
        {"== 2025-11-06 10:33:09 session s3\nasking claude for entries on 1 signature\n"
         "claude exited with status 1: boom",
         DOCTOR_WARN,
         {"warn  session   2025-11-06 10:33:09 session s3\n",
          "claude exited with status 1: boom\n"}},
        {"== 2025-11-06 10:33:09 session s4\nvade: cannot enter /gone: No such file\n",
         DOCTOR_WARN,
         {"vade: cannot enter /gone"}},
        {"== 2025-11-06 10:33:09 session s5\nvade: git:x is not in the log\n",
         DOCTOR_WARN,
         {"vade: git:x is not in the log"}},
        {"== 2025-11-06 10:33:09 session s6\n1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n",
         DOCTOR_OK,
         {"                8\n                and 2 more lines in ", "/authoring.log\n"}},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct fixture f;
        enum doctor_level lv;
        fixture_begin(&f);
        healthy();
        unlink("authoring.log");
        all_three(&f, "claude/settings.json", VADE_HOOK);
        mcp_registered("claude", "claude-code");
        if (cases[k].log)
            test_file("authoring.log", cases[k].log);
        char *out = run(&f, &lv);
        if (lv != cases[k].lv)
            test_fail(__FILE__, __LINE__, "case %zu: level %d, want %d\n%s", k, lv, cases[k].lv,
                      out);
        for (size_t h = 0; h < 4 && cases[k].has[h]; h++)
            if (!strstr(out, cases[k].has[h]))
                test_fail(__FILE__, __LINE__, "case %zu: '%s' not in\n%s", k, cases[k].has[h], out);
        CHECK(!strstr(out, "old/one"));
        free(out);
        test_home_end();
    }

    /* Only the end of a long log is read, and its last block still shows. */
    struct fixture f;
    enum doctor_level lv;
    struct buf log = BUF_INIT;
    fixture_begin(&f);
    healthy();
    all_three(&f, "claude/settings.json", VADE_HOOK);
    mcp_registered("claude", "claude-code");
    for (int k = 0; k < 3000; k++)
        buf_printf(&log, "== 2025-11-01 00:00:00 session old%d\nadded      a/b  /p\n", k);
    buf_puts(&log, "== 2025-11-06 10:00:00 session last\nadded      a/b  /p\n");
    test_file("authoring.log", log.ptr);
    char *out = run(&f, &lv);
    CHECK(strstr(out, "ok    session   2025-11-06 10:00:00 session last\n"
                      "                added 1\n") != NULL);
    free(out);

    /* An authoring.log that cannot be read fails. */
    unlink("authoring.log");
    test_file("authoring.log/x", "");
    out = run(&f, &lv);
    CHECK(strstr(out, "fail  session   ") != NULL);
    free(out);
    buf_free(&log);
    test_home_end();
}

static void test_errors(void)
{
    struct fixture f;
    enum doctor_level lv;
    struct buf log = BUF_INIT;
    fixture_begin(&f);
    healthy();
    all_three(&f, "claude/settings.json", VADE_HOOK);
    mcp_registered("claude", "claude-code");

    char *out = run(&f, &lv);
    CHECK_INT(lv, DOCTOR_OK);
    CHECK(strstr(out, "ok    errors    none recorded\n") != NULL);
    free(out);

    test_file("errors.log", "");
    out = run(&f, &lv);
    CHECK(strstr(out, "ok    errors    none in the last 7 days\n") != NULL);
    free(out);

    buf_printf(&log, "%lld vade hook: old\nnot a timestamp\n", NOW_MS - 10 * DAY_MS);
    test_file("errors.log", log.ptr);
    out = run(&f, &lv);
    CHECK_INT(lv, DOCTOR_OK);
    CHECK(strstr(out, "ok    errors    none in the last 7 days\n") != NULL);
    free(out);

    for (int k = 1; k <= 5; k++)
        buf_printf(&log, "%lld vade hook claude-code: e%d\n", NOW_MS - DAY_MS + k * 60000, k);
    test_file("errors.log", log.ptr);
    out = run(&f, &lv);
    CHECK_INT(lv, DOCTOR_WARN);
    CHECK(strstr(out, "warn  errors    5 in the last 7 days in ") != NULL);
    CHECK(strstr(out, "/errors.log; the latest:\n"
                      "                2025-11-05 14:03  vade hook claude-code: e3\n"
                      "                2025-11-05 14:04  vade hook claude-code: e4\n"
                      "                2025-11-05 14:05  vade hook claude-code: e5\n") != NULL);
    CHECK(!strstr(out, ": e2\n"));
    free(out);

    /* A long log is read from its end. */
    buf_reset(&log);
    for (int k = 0; k < 2000; k++)
        buf_printf(&log, "%lld vade-sh: error number %d\n", NOW_MS - DAY_MS, k);
    test_file("errors.log", log.ptr);
    out = run(&f, &lv);
    CHECK(strstr(out, ": error number 1999\n") != NULL);
    CHECK(!strstr(out, "2000 in the last 7 days"));
    free(out);

    unlink("errors.log");
    test_file("errors.log/x", "");
    out = run(&f, &lv);
    CHECK_INT(lv, DOCTOR_FAIL);
    CHECK(strstr(out, "fail  errors    ") != NULL);
    free(out);
    buf_free(&log);
    test_home_end();
}

static void test_no_home(void)
{
    struct fixture f;
    enum doctor_level lv;
    fixture_begin(&f);
    const char *was = getenv("HOME");
    char *home = was ? xstrdup(was) : NULL;
    unsetenv("HOME");
    unsetenv("VADE_HOME");
    unsetenv("CLAUDE_CONFIG_DIR");
    unsetenv("CODEX_HOME");
    struct doctor_env env = {f.vade, f.home, NOW_MS, 0};
    char *out = run_env(&env, &lv);
    CHECK_INT(lv, DOCTOR_FAIL);
    CHECK(strstr(out, "fail  captures  neither VADE_HOME nor HOME is set\n") != NULL);
    CHECK(strstr(out, "vade looks for Claude Code in ~/.claude\n") != NULL);
    CHECK(strstr(out, "vade looks for Codex in ~/.codex\n") != NULL);
    free(out);
    if (home)
        setenv("HOME", home, 1);
    free(home);
    test_home_end();
}

#define CODEX_HOOK "@VADE@ hook codex"
#define GROUP_CMD(matcher, cmd)                                                                    \
    "[{" matcher "\"hooks\": [{\"type\": \"command\", \"command\": \"" cmd "\"}]}]"
#define CODEX_POST  "\"PostToolUse\": " GROUP_CMD("\"matcher\": \"Bash\", ", CODEX_HOOK)
#define CODEX_END   "\"SessionEnd\": " GROUP_CMD("", CODEX_HOOK)
#define CODEX_HOOKS "{\"hooks\": {" CODEX_POST ", " CODEX_END "}}"
#define NO_FILE     ""

static void capture_as(const char *agent, long long ts_ms)
{
    struct buf e = BUF_INIT;
    sqlite3 *db = NULL;
    int stored = 0;
    char cmd[] = "git status", *who = xstrdup(agent);
    struct capture c = {cmd, NULL, who, NULL, ts_ms, 1, 0};
    CHECK_INT(capture_open(&db, &e), 0);
    CHECK_INT(capture_store(db, &c, &stored, &e), 0);
    sqlite3_close(db);
    free(who);
    buf_free(&e);
}

/* The links after settings, all healthy, with no capture yet. */
static void healthy_but_log(void)
{
    test_file("kb/index.tsv", KB_INDEX_HEADER "\n");
    test_file("authoring.log", "== 2025-11-06 13:00:00 session s1\nnothing to write\n");
}

/* Put text in a harness's home, or only make the home for NO_FILE. NULL leaves it not there. */
static void harness_file(const struct fixture *f, const char *dir, const char *file,
                         const char *text)
{
    struct buf rel = BUF_INIT;
    if (text) {
        buf_printf(&rel, "%s/%s", dir, *text ? file : ".keep");
        settings(f, rel.ptr, text);
        mcp_registered(dir, strcmp(dir, "claude") == 0 ? "claude-code" : dir);
    }
    buf_free(&rel);
}

/* Which harnesses are here, what their files say and who has captured decide the settings link. */
static void test_harnesses(void)
{
    static const struct {
        const char *claude, *codex; /* the harness's file; NULL when it is not on this machine */
        const char *agents[2];      /* who has captured */
        enum doctor_level lv;
        const char *has[3];
        const char *hasnt;
    } cases[] = {
        /* The review's fixture home: no harness of ours here, and other agents capture. */
        {NULL, NULL, {"codex", "pi"}, DOCTOR_OK, {"ok    captures  pi: 1 command"}, "settings"},
        {NULL, NULL, {"user"}, DOCTOR_OK, {"ok    captures  user: 1 command"}, "settings"},
        {NULL,
         NULL,
         {NULL},
         DOCTOR_FAIL,
         {"fail  settings  no agent vade can hook is on this machine, and nothing has been "
          "captured\n",
          "vade looks for Claude Code in ", "'vade wrap <agent>'\n"},
         "setup claude-code"},

        /* A found harness with no hooks fails only when nothing else captures. */
        {NULL,
         NO_FILE,
         {NULL},
         DOCTOR_FAIL,
         {"fail  settings  no settings file runs vade hook codex, so Codex's commands are not "
          "captured\n",
          "setup codex' to add vade's hooks to "},
         "setup claude-code"},
        {NULL,
         NO_FILE,
         {"pi"},
         DOCTOR_WARN,
         {"warn  settings  no settings file runs vade hook codex", "setup codex' to add vade's "},
         "fail  "},
        {NULL, NO_FILE, {"codex"}, DOCTOR_FAIL, {"fail  settings  no settings file"}, NULL},
        {NULL, NO_FILE, {"user"}, DOCTOR_FAIL, {"fail  settings  no settings file"}, NULL},
        {NO_FILE,
         NULL,
         {"pi"},
         DOCTOR_WARN,
         {"warn  settings  no settings file runs vade hook "
          "claude-code",
          "setup claude-code' to add vade's "
          "hooks to "},
         "fail  "},
        {NO_FILE,
         CODEX_HOOKS,
         {NULL},
         DOCTOR_WARN,
         {"warn  settings  no settings file runs vade hook claude-code",
          "hooks.json runs this vade on PostToolUse, SessionEnd\n"},
         "fail  "},
        {"{\"hooks\": {\"PostToolUse\": " GROUP_CMD("\"matcher\": \"Bash\", ", VADE_HOOK) "}}",
         NO_FILE,
         {NULL},
         DOCTOR_WARN,
         {"warn  settings  no settings file runs vade hook codex"},
         "fail  "},

        /* Broken config fails whoever else captures. */
        {"{\"disableAllHooks\": true}",
         NULL,
         {"pi"},
         DOCTOR_FAIL,
         {"fail  settings  ", "sets disableAllHooks, so Claude Code runs no hooks"},
         NULL},
        {NULL,
         "{\"hooks\": {},}",
         {"pi"},
         DOCTOR_FAIL,
         {"hooks.json is not valid JSON, which allows no comments or trailing commas, so Codex "
          "ignores "
          "all of it"},
         NULL},
        {NULL,
         "{\n  \"hooks\": {\n    \"SessionEnd\": [{\"hooks\": [{\"command\": \"/x/v\n",
         {"pi"},
         DOCTOR_FAIL,
         {"at line 3, column 48, so Codex ignores all of it"},
         NULL},
        {NULL, "[]", {"pi"}, DOCTOR_FAIL, {"hooks.json holds JSON but not an object"}, NULL},
        {NULL,
         "{\"hooks\": {\"PostToolUse\": " GROUP_CMD("\"matcher\": \"Bash\", ",
                                                    "/nonexistent/vade hook codex") "}}",
         {"pi"},
         DOCTOR_FAIL,
         {"PostToolUse runs /nonexistent/vade, which is not an executable file"},
         NULL},

        /* What the row says decides what counts. */
        {NULL,
         "{\"disableAllHooks\": true}",
         {"pi"},
         DOCTOR_WARN,
         {"hooks.json has no vade hooks"},
         "disableAllHooks"},
        {NULL,
         "{\"hooks\": {\"PostToolUse\": " GROUP_CMD("\"matcher\": \"Bash\", ", VADE_HOOK) "}}",
         {"pi"},
         DOCTOR_WARN,
         {"hooks.json has no vade hooks"},
         "runs this vade"},
        {NULL,
         "{\"hooks\": {\"PostToolUse\": " GROUP_CMD("\"matcher\": \"Edit\", ", CODEX_HOOK) "}}",
         {"pi"},
         DOCTOR_WARN,
         {"the PostToolUse hook that runs vade matches 'Edit', not Bash"},
         NULL},
        {NULL,
         "{\"hooks\": {" CODEX_END "}}",
         {NULL},
         DOCTOR_FAIL,
         {"fail  settings  no PostToolUse hook runs vade, so commands are not captured\n"},
         "PostToolUseFailure"},
        {NULL,
         "{\"hooks\": {" CODEX_END "}}",
         {"pi"},
         DOCTOR_WARN,
         {"warn  settings  no PostToolUse hook runs vade"},
         "fail  "},
        {NULL,
         "{\"hooks\": {" CODEX_POST "}}",
         {"codex"},
         DOCTOR_WARN,
         {"no SessionEnd hook runs vade, so sessions end without writing entries"},
         "PostToolUseFailure"},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct fixture f;
        enum doctor_level lv;
        fixture_begin(&f);
        healthy_but_log();
        harness_file(&f, "claude", "settings.json", cases[k].claude);
        harness_file(&f, "codex", "hooks.json", cases[k].codex);
        for (size_t a = 0; a < 2 && cases[k].agents[a]; a++)
            capture_as(cases[k].agents[a], NOW_MS);
        char *out = run(&f, &lv);
        if (lv != cases[k].lv)
            test_fail(__FILE__, __LINE__, "case %zu: level %d, want %d\n%s", k, lv, cases[k].lv,
                      out);
        for (size_t h = 0; h < 3 && cases[k].has[h]; h++)
            if (!strstr(out, cases[k].has[h]))
                test_fail(__FILE__, __LINE__, "case %zu: '%s' not in\n%s", k, cases[k].has[h], out);
        if (cases[k].hasnt && strstr(out, cases[k].hasnt))
            test_fail(__FILE__, __LINE__, "case %zu: '%s' in\n%s", k, cases[k].hasnt, out);
        free(out);
        test_home_end();
    }
}

/* A capture newer than the hook file shows Codex runs that hook. Anything else may be untrusted. */
static void test_codex_trust(void)
{
    static const struct {
        long long capture_after_s; /* from the file's last change; 0 for no capture */
        const char *agent;
        enum doctor_level lv;
        const char *has;
    } cases[] = {
        {0, NULL, DOCTOR_WARN, "warn  settings  Codex skips new or changed hooks until you trust"},
        {-60, "codex", DOCTOR_WARN, "no Codex command has reached vade since "},
        {0, "codex", DOCTOR_WARN, "no Codex command has reached vade since "},
        {60, "pi", DOCTOR_WARN, "no Codex command has reached vade since "},
        {60, "codex", DOCTOR_OK, "ok    settings  a Codex command reached vade after "},
    };
    const time_t changed = (time_t)(NOW_MS / 1000) - 3600;
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct fixture f;
        enum doctor_level lv;
        fixture_begin(&f);
        healthy_but_log();
        test_file("config.toml", "model = \"exec:/bin/cat\"\n");
        settings(&f, "codex/hooks.json", CODEX_HOOKS);
        mcp_registered("codex", "codex");
        struct timeval when[2] = {{changed, 0}, {changed, 0}};
        CHECK_INT(utimes("codex/hooks.json", when), 0);
        if (cases[k].agent)
            capture_as(cases[k].agent, ((long long)changed + cases[k].capture_after_s) * 1000);
        char *out = run(&f, &lv);
        if (lv != cases[k].lv)
            test_fail(__FILE__, __LINE__, "case %zu: level %d, want %d\n%s", k, lv, cases[k].lv,
                      out);
        if (!strstr(out, cases[k].has))
            test_fail(__FILE__, __LINE__, "case %zu: '%s' not in\n%s", k, cases[k].has, out);
        if (lv == DOCTOR_WARN)
            CHECK(strstr(out, "run /hooks in Codex to trust them; vade doctor cannot read that "
                              "trust itself\n") != NULL);
        free(out);
        test_home_end();
    }

    /* Changing the file, as a moved vade does, asks for trust again. */
    struct fixture f;
    enum doctor_level lv;
    fixture_begin(&f);
    healthy_but_log();
    test_file("config.toml", "model = \"exec:/bin/cat\"\n");
    settings(&f, "codex/hooks.json", CODEX_HOOKS);
    mcp_registered("codex", "codex");
    struct timeval when[2] = {{changed, 0}, {changed, 0}};
    CHECK_INT(utimes("codex/hooks.json", when), 0);
    capture_as("codex", ((long long)changed + 60) * 1000);
    char *out = run(&f, &lv);
    CHECK_INT(lv, DOCTOR_OK);
    free(out);
    when[0].tv_sec = when[1].tv_sec = changed + 120;
    CHECK_INT(utimes("codex/hooks.json", when), 0);
    out = run(&f, &lv);
    CHECK_INT(lv, DOCTOR_WARN);
    CHECK(strstr(out, "Codex skips new or changed hooks") != NULL);
    free(out);
    test_home_end();
}

/* Each hooked harness says what writes its entries, and which promises keep it from resuming. */
static void test_resume(void)
{
    static const char claude_hooks[] =
        "{\"hooks\": {\"SessionEnd\": " GROUP_CMD("", VADE_HOOK) "}}";
    static const struct {
        const char *rel, *hooks;
        const char *config;
        const char *has;
    } cases[] = {
        {"claude/settings.json", claude_hooks, "",
         "ok    resume    Claude Code can resume a session with no tools, hooks or MCP, and saves "
         "nothing\n"},
        {"claude/settings.json", claude_hooks, "resume = false\n",
         "warn  resume    config.toml sets resume = false, and no model is set, so Claude Code's "
         "sessions write no entries\n"},
        {"claude/settings.json", claude_hooks, "resume = false\nmodel = \"exec:/bin/cat\"\n",
         "ok    resume    config.toml sets resume = false, so the model alone drafts Claude "
         "Code's entries\n"},
        {"codex/hooks.json", CODEX_HOOKS, "",
         "warn  resume    a resumed Codex session could still run tools and start MCP servers, "
         "and no model is set, so Codex's sessions write no entries\n"},
        {"codex/hooks.json", CODEX_HOOKS, "model = \"exec:/bin/cat\"\n",
         "ok    resume    a resumed Codex session could still run tools and start MCP servers, so "
         "the model alone drafts Codex's entries\n"},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct fixture f;
        enum doctor_level lv;
        fixture_begin(&f);
        healthy();
        settings(&f, cases[k].rel, cases[k].hooks);
        test_file("config.toml", cases[k].config);
        char *out = run(&f, &lv);
        if (!strstr(out, cases[k].has))
            test_fail(__FILE__, __LINE__, "case %zu: '%s' not in\n%s", k, cases[k].has, out);
        free(out);
        test_home_end();
    }

    /* A harness that is only on the machine has hooks to fix first, and a broken config says so. */
    struct fixture f;
    enum doctor_level lv;
    fixture_begin(&f);
    healthy();
    test_file("codex/.keep", "");
    all_three(&f, "claude/settings.json", VADE_HOOK);
    char *out = run(&f, &lv);
    CHECK(strstr(out, "resume    Claude Code can resume") != NULL);
    CHECK(strstr(out, "resume    a resumed Codex") == NULL);
    free(out);
    test_file("config.toml", "bogus = 1\n");
    out = run(&f, &lv);
    CHECK(strstr(out, "fail  config") != NULL);
    CHECK(strstr(out, "resume    ") == NULL);
    free(out);
    test_home_end();
}

/* The row says where to look: its variable, then its home under $HOME, then the project. */
static void test_harness_homes(void)
{
    struct fixture f;
    enum doctor_level lv;
    fixture_begin(&f);
    healthy_but_log();
    const char *was = getenv("HOME");
    char *saved = was ? xstrdup(was) : NULL;
    const struct harness *codex = harness_named("codex"), *claude = harness_named("claude-code");
    struct doctor_env env = {f.vade, f.home, NOW_MS, 0};
    CHECK_INT(doctor_harness(&env, codex), DOCTOR_ABSENT);
    CHECK_INT(doctor_harness(&env, claude), DOCTOR_ABSENT);

    /* $CODEX_HOME names the home. */
    test_file("moved/.keep", "");
    struct buf moved = BUF_INIT;
    buf_printf(&moved, "%s/moved", f.home);
    setenv("CODEX_HOME", moved.ptr, 1);
    CHECK_INT(doctor_harness(&env, codex), DOCTOR_UNHOOKED);
    settings(&f, "moved/hooks.json", CODEX_HOOKS);
    CHECK_INT(doctor_harness(&env, codex), DOCTOR_HOOKED);
    char *out = run_env(&env, &lv);
    CHECK(strstr(out, "/moved/hooks.json runs this vade on PostToolUse, SessionEnd\n") != NULL);
    free(out);

    /* Without it, the home is ~/.codex, and the same file under the project is read once. */
    unsetenv("CODEX_HOME");
    setenv("HOME", f.home, 1);
    CHECK_INT(doctor_harness(&env, codex), DOCTOR_ABSENT);
    settings(&f, ".codex/hooks.json", CODEX_HOOKS);
    CHECK_INT(doctor_harness(&env, codex), DOCTOR_HOOKED);
    out = run_env(&env, &lv);
    const char *first = strstr(out, ".codex/hooks.json runs this vade");
    CHECK(first && !strstr(first + 1, ".codex/hooks.json runs this vade"));
    free(out);
    if (saved)
        setenv("HOME", saved, 1);
    else
        unsetenv("HOME");
    free(saved);

    /* A project's file shows Codex is here, whatever the home holds. */
    setenv("CODEX_HOME", "no-such-home", 1);
    out = run_env(&env, &lv);
    CHECK(strstr(out, ".codex/hooks.json runs this vade on PostToolUse, SessionEnd\n") != NULL);
    free(out);
    CHECK_INT(doctor_harness(&env, codex), DOCTOR_HOOKED);
    buf_free(&moved);
    test_home_end();
}

/* A file of vade's own: doctor reads it through the row, whatever its text says. */
static void test_own_file(void)
{
    const struct harness *pi = harness_named("pi");
    struct fixture f;
    enum doctor_level lv;
    struct buf err = BUF_INIT, older = BUF_INIT;
    fixture_begin(&f);
    healthy_but_log();
    capture_as("pi", NOW_MS);
    struct doctor_env env = {f.vade, f.home, NOW_MS, 0};

    /* A home with no plugin names the setup that writes it. */
    test_file("pi/.keep", "");
    CHECK_INT(doctor_harness(&env, pi), DOCTOR_UNHOOKED);
    char *out = run(&f, &lv);
    CHECK(strstr(out, "no settings file runs vade hook pi, so pi's commands are not captured"));
    CHECK(strstr(out, "setup pi' to add vade's hooks to ") && strstr(out, "extensions/vade.ts\n"));
    free(out);

    /* What setup writes runs this vade on both events. */
    sqlite3 *db = NULL;
    sqlite3_open(":memory:", &db);
    struct install_plan plan;
    CHECK_INT(install_plan_hooks(db, pi, NULL, f.vade, &plan, &err), 0);
    sqlite3_close(db);
    test_file("pi/extensions/vade.ts", plan.text);
    CHECK_INT(doctor_harness(&env, pi), DOCTOR_HOOKED);
    out = run(&f, &lv);
    CHECK_INT(lv, DOCTOR_OK);
    CHECK(strstr(out, "extensions/vade.ts runs this vade on tool_result, session_shutdown\n"));
    free(out);

    /* Older text warns, because new payloads may not reach vade. */
    buf_printf(&older, "%s// older\n", plan.text);
    test_file("pi/extensions/vade.ts", older.ptr);
    out = run(&f, &lv);
    CHECK_INT(lv, DOCTOR_WARN);
    CHECK(strstr(out, "extensions/vade.ts is not the text this vade writes; run '") != NULL);
    free(out);

    /* A file vade did not write is no hook. */
    test_file("pi/extensions/vade.ts", "export default function () {}\n");
    CHECK_INT(doctor_harness(&env, pi), DOCTOR_UNHOOKED);
    out = run(&f, &lv);
    CHECK(strstr(out, "extensions/vade.ts has no vade hooks") != NULL);
    free(out);

    install_plan_free(&plan);
    buf_free(&err);
    buf_free(&older);
    test_home_end();
}

/* OpenCode's plugin reads the same way, from a home that XDG_CONFIG_HOME moves. */
static void test_opencode_home(void)
{
    const struct harness *opencode = harness_named("opencode");
    struct fixture f;
    enum doctor_level lv;
    struct buf err = BUF_INIT, xdg = BUF_INIT;
    fixture_begin(&f);
    healthy_but_log();
    capture_as("opencode", NOW_MS);
    struct doctor_env env = {f.vade, f.home, NOW_MS, 0};
    buf_printf(&xdg, "%s/xdg", f.home);
    unsetenv("OPENCODE_CONFIG_DIR");
    setenv("XDG_CONFIG_HOME", xdg.ptr, 1);
    CHECK_INT(doctor_harness(&env, opencode), DOCTOR_ABSENT);

    test_file("xdg/opencode/.keep", "");
    CHECK_INT(doctor_harness(&env, opencode), DOCTOR_UNHOOKED);
    char *out = run(&f, &lv);
    CHECK(strstr(out, "no settings file runs vade hook opencode, so OpenCode's commands are not"));
    CHECK(strstr(out, "setup opencode' to add vade's hooks to ") &&
          strstr(out, "/xdg/opencode/plugins/vade.ts\n"));
    free(out);

    sqlite3 *db = NULL;
    sqlite3_open(":memory:", &db);
    struct install_plan plan;
    CHECK_INT(install_plan_hooks(db, opencode, NULL, f.vade, &plan, &err), 0);
    sqlite3_close(db);
    test_file("xdg/opencode/plugins/vade.ts", plan.text);
    test_file("config.toml", "model = \"exec:/bin/cat\"\n");
    mcp_registered("xdg/opencode", "opencode");
    CHECK_INT(doctor_harness(&env, opencode), DOCTOR_HOOKED);
    out = run(&f, &lv);
    CHECK_INT(lv, DOCTOR_OK);
    CHECK(strstr(out, "/xdg/opencode/plugins/vade.ts runs this vade on tool.execute.after, "
                      "dispose\n"));
    free(out);

    unsetenv("XDG_CONFIG_HOME");
    install_plan_free(&plan);
    buf_free(&err);
    buf_free(&xdg);
    test_home_end();
}

/* vade setup checks only the harness it set up, where a hook it lacks always fails. */
static void test_settings_alone(void)
{
    struct fixture f;
    fixture_begin(&f);
    healthy_but_log();
    capture_as("pi", NOW_MS);
    settings(&f, "codex/hooks.json", CODEX_HOOKS);
    struct doctor_env env = {f.vade, f.home, NOW_MS, 0};
    enum doctor_level lv = doctor_settings(&env, harness_named("claude-code"), NULL);
    CHECK_INT(lv, DOCTOR_FAIL);
    test_home_end();
}

/* doctor_settings for one harness, as a string. */
static char *settings_alone(const struct fixture *f, const char *name, enum doctor_level *lv)
{
    FILE *out = test_tmpfile();
    struct term t;
    struct buf b = BUF_INIT;
    struct doctor_env env = {f->vade, f->home, NOW_MS, 0};
    term_open(&t, out);
    *lv = doctor_settings(&env, harness_named(name), &t);
    rewind(out);
    read_all(out, 1u << 20, &b);
    fclose(out);
    return buf_detach(&b);
}

/* A reader says what vade's server in its MCP file runs, and nothing when it has none. */
static void test_reader(void)
{
    static const struct {
        const char *text; /* Cursor's mcp.json, with @VADE@ for this vade; NULL for no .cursor */
        enum doctor_level lv;
        const char *say; /* the mcp line, with @PATH@ for the file; NULL for none */
        int hint;        /* it says to run vade setup cursor */
    } cases[] = {
        {NULL, DOCTOR_OK, NULL, 0},
        {"{\"mcpServers\": {\"other\": {\"command\": \"x\"}}}", DOCTOR_OK, NULL, 0},
        {"{\"mcpServers\": {\"vade\": {\"command\": \"@VADE@\", \"args\": [\"mcp\"]}}}", DOCTOR_OK,
         "ok    mcp       Cursor runs this vade's MCP server, as @PATH@ says\n", 0},
        {"{\"mcpServers\": {\"vade\": {\"command\": \"/bin/sh\", \"args\": [\"mcp\"]}}}",
         DOCTOR_WARN,
         "warn  mcp       vade's server in @PATH@ runs /bin/sh, not this vade (@VADE@)\n", 1},
        {"{\"mcpServers\": {\"vade\": {\"command\": \"/gone/vade\", \"args\": [\"mcp\"]}}}",
         DOCTOR_FAIL,
         "fail  mcp       vade's server in @PATH@ runs /gone/vade, which is not an executable "
         "file\n",
         1},
        {"{\"mcpServers\": {\"vade\": {\"command\": \"@VADE@\"}}}", DOCTOR_FAIL,
         "fail  mcp       vade's server in @PATH@ does not run vade mcp, so Cursor cannot read the "
         "knowledge base\n",
         1},
        {"{\"mcpServers\": {\"vade\": {}}}", DOCTOR_FAIL,
         "fail  mcp       vade's server in @PATH@ names no command, so Cursor cannot start it\n",
         1},
        {"{\"mcpServers\": {\"vade\": {\"command\": \"${userHome}/vade\", \"args\": [\"mcp\"]}}}",
         DOCTOR_WARN,
         "warn  mcp       vade's server in @PATH@ runs ${userHome}/vade, which vade doctor cannot "
         "resolve\n",
         0},
        {"{\n  // mine\n  \"mcpServers\": {\"vade\": {}}\n}", DOCTOR_WARN,
         "warn  mcp       @PATH@ is not valid JSON, which allows no comments or trailing commas, "
         "so "
         "vade doctor cannot read vade's server there\n",
         0},
        {"{\n  // mine\n}", DOCTOR_OK, NULL, 0},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct fixture f;
        struct buf path = BUF_INIT, text = BUF_INIT, both = BUF_INIT, want = BUF_INIT;
        enum doctor_level lv;
        fixture_begin(&f);
        healthy();
        buf_printf(&path, "%s/home/.cursor/mcp.json", f.home);
        if (cases[k].text) {
            buf_replace(cases[k].text, "@VADE@", f.vade, &text);
            test_file("home/.cursor/mcp.json", text.ptr);
        }
        char *out = run(&f, &lv);
        CHECK_INT(lv, cases[k].lv);
        if (cases[k].say) {
            buf_replace(cases[k].say, "@PATH@", path.ptr, &both);
            buf_replace(both.ptr, "@VADE@", f.vade, &want);
            CHECK(strstr(out, want.ptr) != NULL);
        }
        CHECK(!cases[k].say == !strstr(out, " mcp "));
        CHECK(!strstr(out, "run 'vade setup cursor' to point it at this vade") == !cases[k].hint);
        CHECK(strstr(out, "Cursor can resume") == NULL);
        free(out);
        buf_free(&path);
        buf_free(&text);
        buf_free(&both);
        buf_free(&want);
        test_home_end();
    }
}

/* Right after setup, a reader whose file holds no server fails, and so does one doctor cannot read.
 */
static void test_reader_from_setup(void)
{
    struct fixture f;
    enum doctor_level lv;
    fixture_begin(&f);
    healthy();

    char *out = settings_alone(&f, "cursor", &lv);
    CHECK_INT(lv, DOCTOR_FAIL);
    CHECK(strstr(out, "/home/.cursor/mcp.json, so Cursor never reads the knowledge base\n") !=
          NULL);
    CHECK(strstr(out, "there is no ") != NULL);
    free(out);

    test_file("home/.cursor/mcp.json", "{\"mcpServers\": {}}");
    out = settings_alone(&f, "cursor", &lv);
    CHECK_INT(lv, DOCTOR_FAIL);
    CHECK(strstr(out, "/mcp.json holds no server called vade, so Cursor never reads the "
                      "knowledge base\n") != NULL);
    free(out);

    test_file("home/.cursor/mcp.json", "{\n  // mine\n}");
    out = settings_alone(&f, "cursor", &lv);
    CHECK_INT(lv, DOCTOR_WARN);
    CHECK(strstr(out, "so vade doctor cannot read vade's server there\n") != NULL);
    free(out);

    /* A directory where the file should be cannot be read at all. */
    unlink("home/.cursor/mcp.json");
    mkdir("home/.cursor/mcp.json", 0700);
    out = run(&f, &lv);
    CHECK_INT(lv, DOCTOR_FAIL);
    CHECK(strstr(out, "fail  mcp       ") != NULL);
    free(out);

    char *saved = xstrdup(getenv("HOME"));
    unsetenv("HOME");
    out = settings_alone(&f, "cursor", &lv);
    CHECK_INT(lv, DOCTOR_FAIL);
    CHECK_STR(out, "fail  mcp       HOME is not set, so Cursor's mcp.json cannot be found\n");
    free(out);
    setenv("HOME", saved, 1);
    free(saved);
    test_home_end();
}

/* A reader set up is no harness that captures, so with nothing captured the chain still fails. */
static void test_reader_captures_nothing(void)
{
    struct fixture f;
    enum doctor_level lv;
    fixture_begin(&f);
    settings(&f, "home/.cursor/mcp.json",
             "{\"mcpServers\": {\"vade\": {\"command\": \"@VADE@\", \"args\": [\"mcp\"]}}}");
    struct doctor_env env = {f.vade, f.home, NOW_MS, 0};
    CHECK_INT(doctor_harness(&env, harness_named("cursor")), DOCTOR_HOOKED);
    CHECK_INT(doctor_harness(&env, harness_named("claude-desktop")), DOCTOR_ABSENT);
    char *out = run(&f, &lv);
    CHECK_INT(lv, DOCTOR_FAIL);
    CHECK(strstr(out, "no agent vade can hook is on this machine") != NULL);
    CHECK(strstr(out, "vade looks for Cursor") == NULL);
    CHECK(strstr(out, "vade looks for Codex") != NULL);
    free(out);
    test_file("home/.cursor/mcp.json", "{}");
    CHECK_INT(doctor_harness(&env, harness_named("cursor")), DOCTOR_UNHOOKED);
    test_home_end();
}

void suite_doctor(void)
{
    RUN(test_settings);
    RUN(test_settings_files);
    RUN(test_settings_from_setup);
    RUN(test_harnesses);
    RUN(test_codex_trust);
    RUN(test_harness_homes);
    RUN(test_own_file);
    RUN(test_opencode_home);
    RUN(test_settings_alone);
    RUN(test_reader);
    RUN(test_reader_from_setup);
    RUN(test_reader_captures_nothing);
    RUN(test_captures);
    RUN(test_wrap_captured_nothing);
    RUN(test_base_config);
    RUN(test_resume);
    RUN(test_session);
    RUN(test_errors);
    RUN(test_no_home);
}
