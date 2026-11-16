#include "test.h"

#include "harness.h"
#include "install.h"

#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static sqlite3 *memdb(void)
{
    sqlite3 *db = NULL;
    sqlite3_open(":memory:", &db);
    return db;
}

static void test_shell_init(void)
{
    struct buf out = BUF_INIT;
    CHECK_INT(install_shell_init("zsh", "/usr/local/bin/vade", &out), 0);
    CHECK(strstr(out.ptr, "add-zsh-hook preexec _vade_preexec") != NULL);
    CHECK(strstr(out.ptr, "/usr/local/bin/vade hook shell --exit-code $rc") != NULL);
    CHECK(strstr(out.ptr, "@VADE@") == NULL);
    buf_reset(&out);

    CHECK_INT(install_shell_init("bash", "/opt/my tools/vade", &out), 0);
    CHECK(strstr(out.ptr, "PROMPT_COMMAND=\"__vade_prompt") != NULL);
    CHECK(strstr(out.ptr, "'/opt/my tools/vade' hook shell") != NULL);
    buf_reset(&out);

    CHECK_INT(install_shell_init("fish", "vade", &out), -1);
    CHECK_INT(out.len, 0);
    buf_free(&out);
}

static void test_steps(void)
{
    sqlite3 *db = memdb();
    const struct harness *claude = harness_named("claude-code");
    struct buf out = BUF_INIT, err = BUF_INIT;
    struct buf json_only = BUF_INIT;
    CHECK_INT(install_steps(claude, "/opt/it's/vade", &out, &err), 0);

    /* The command sits alone on its line, so a copy cut at the edge no longer parses. */
    CHECK(strstr(out.ptr,
                 "\n            \"command\": \"'/opt/it'\\\\''s/vade' hook claude-code\"\n") !=
          NULL);
    CHECK(strstr(out.ptr, "claude mcp add --scope user vade -- '/opt/it'\\''s/vade' mcp") != NULL);
    CHECK(strstr(out.ptr, "'/opt/it'\\''s/vade' setup claude-code --json > vade-hooks.json") !=
          NULL);
    CHECK(strstr(out.ptr, "  '/opt/it'\\''s/vade' doctor\n") != NULL);

    /* --json prints the same block and nothing else. */
    CHECK_INT(install_json(claude, "/opt/it's/vade", &json_only, &err), 0);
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

static void test_merge(void)
{
    static const struct {
        const char *settings; /* NULL for no file */
        enum install_step step[INSTALL_EVENTS];
        size_t others;
        const char *has[2]; /* in the merged text */
    } cases[] = {
        {NULL, {INSTALL_ADD, INSTALL_ADD, INSTALL_ADD}, 0, {NULL}},
        {"{\"hooks\": {\"PostToolUse\": " GROUP(
             ON_BASH,
             "@VADE@ hook claude-code") ","
                                        " \"PostToolUseFailure\": " GROUP(
                                            "", "vade hook claude-code") ","
                                                                         " \"SessionEnd\": " GROUP(
                                                                             "",
                                                                             "@VADE@ hook "
                                                                             "claude-code") "}}",
         {INSTALL_KEEP, INSTALL_KEEP, INSTALL_KEEP},
         0,
         {NULL}},

        /* A stale program is replaced, and what surrounds it stays. */
        {"{\"hooks\": {\"PostToolUse\": " GROUP(
             ON_BASH,
             "VADE_HOME=/x /nonexistent/vade hook "
             "claude-code") ","
                            " \"SessionEnd\": " GROUP("", "@OLD@ hook claude-code --no-agent") "}}",
         {INSTALL_UPDATE, INSTALL_ADD, INSTALL_UPDATE},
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
         {INSTALL_ADD, INSTALL_KEEP, INSTALL_ADD},
         2,
         {"\"matcher\": \"Edit\"", "\"prompt\": \"done?\""}},

        /* A matcher is a regular expression, but one with bounds matches nothing, since nested
           bounds can take regcomp seconds and gigabytes. */
        {"{\"hooks\": {\"PostToolUse\": " GROUP(
             "\"matcher\": \"Edit|Bash\", ",
             "@VADE@ hook claude-code") ","
                                        " \"PostToolUseFailure\": " GROUP(
                                            "\"matcher\": \"((B{1,99}){1,99}){1,99}ash\", ",
                                            "@VADE@ hook claude-code") ","
                                                                       " \"SessionEnd\": " GROUP(
                                                                           "", "@VADE@ hook "
                                                                               "claude-code") "}}",
         {INSTALL_KEEP, INSTALL_ADD, INSTALL_KEEP},
         0,
         {"\"matcher\": \"((B{1,99}){1,99}){1,99}ash\""}},

        /* Other keys keep their order, escapes and empty values. */
        {"{\"model\": \"opus\", \"env\": {\"Q\": \"a\\\"b\\\\\"}, \"permissions\": {\"allow\": "
         "[], \"deny\": {}}}",
         {INSTALL_ADD, INSTALL_ADD, INSTALL_ADD},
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

    const struct harness *claude = harness_named("claude-code");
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
        struct install_plan plan, again;
        buf_reset(&step);
        buf_reset(&text);
        if (cases[k].settings) {
            buf_replace(cases[k].settings, "@VADE@", vade.ptr, &step);
            buf_replace(step.ptr, "@OLD@", old.ptr, &text);
        }
        CHECK_INT(install_plan_hooks(db, claude, cases[k].settings ? text.ptr : NULL, vade.ptr,
                                     &plan, &err),
                  0);
        for (int ev = 0; ev < INSTALL_EVENTS; ev++)
            if (plan.step[ev] != cases[k].step[ev])
                test_fail(__FILE__, __LINE__, "case %zu, %s: step %d, want %d", k,
                          install_event_name(claude, (enum install_event)ev), plan.step[ev],
                          cases[k].step[ev]);
        CHECK_INT(plan.others, cases[k].others);
        for (size_t h = 0; h < ARRAY_LEN(cases[k].has) && cases[k].has[h]; h++) {
            buf_reset(&want);
            buf_replace(cases[k].has[h], "@VADE@", vade.ptr, &want);
            if (!plan.text || !strstr(plan.text, want.ptr))
                test_fail(__FILE__, __LINE__, "case %zu: no '%s' in\n%s", k, want.ptr,
                          plan.text ? plan.text : "(null)");
        }

        /* What setup writes, setup keeps. */
        int keep = cases[k].step[0] == INSTALL_KEEP && cases[k].step[1] == INSTALL_KEEP &&
                   cases[k].step[2] == INSTALL_KEEP;
        CHECK(keep ? !plan.text : plan.text != NULL);
        if (plan.text) {
            CHECK_INT(install_plan_hooks(db, claude, plan.text, vade.ptr, &again, &err), 0);
            CHECK(!again.text);
            CHECK_INT(again.others, cases[k].others);
            install_plan_free(&again);
        }
        install_plan_free(&plan);
    }

    /* A file of its own holds exactly what --json prints. */
    struct install_plan plan;
    CHECK_INT(install_plan_hooks(db, claude, NULL, vade.ptr, &plan, &err), 0);
    CHECK_INT(install_json(claude, vade.ptr, &json, &err), 0);
    CHECK_STR(plan.text, json.ptr);
    CHECK_STR(plan.runs[0], NULL);
    install_plan_free(&plan);

    /* A stale hook names the program it ran, and a kept one the program it runs. */
    buf_reset(&text);
    buf_replace("{\"hooks\": {\"SessionEnd\": " GROUP(
                    "", "@OLD@ hook claude-code") ","
                                                  " \"PostToolUse\": " GROUP(
                                                      ON_BASH, "vade hook claude-code") "}}",
                "@OLD@", old.ptr, &text);
    CHECK_INT(install_plan_hooks(db, claude, text.ptr, vade.ptr, &plan, &err), 0);
    CHECK_INT(plan.step[INSTALL_END], INSTALL_UPDATE);
    CHECK_STR(plan.runs[INSTALL_END], old.ptr);
    CHECK_INT(plan.step[INSTALL_AFTER], INSTALL_KEEP);
    CHECK_STR(plan.runs[INSTALL_AFTER], "vade");
    install_plan_free(&plan);

    for (size_t k = 0; k < ARRAY_LEN(bad); k++) {
        buf_reset(&err);
        CHECK_INT(install_plan_hooks(db, claude, bad[k].settings, vade.ptr, &plan, &err), -1);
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

/* An executable that stands in for vade, at its absolute path. */
static void stand_in(const char *rel, struct buf *out)
{
    const char *file = test_file(rel, "#!/bin/sh\n");
    chmod(file, 0755);
    self_path(file, out);
}

/* A row with no failed event merges two hooks, under its own tool's name. */
static void test_merge_codex(void)
{
    const struct harness *codex = harness_named("codex");
    test_home_begin();
    struct buf vade = BUF_INIT, err = BUF_INIT, want = BUF_INIT;
    sqlite3 *db = memdb();
    stand_in("bin/vade", &vade);

    struct install_plan plan, again;
    CHECK_INT(install_plan_hooks(db, codex, NULL, vade.ptr, &plan, &err), 0);
    CHECK_INT(plan.step[INSTALL_AFTER], INSTALL_ADD);
    CHECK_INT(plan.step[INSTALL_FAILED], INSTALL_NONE);
    CHECK_INT(plan.step[INSTALL_END], INSTALL_ADD);
    buf_printf(&want, "\"command\": \"%s hook codex\"", vade.ptr);
    CHECK(plan.text && strstr(plan.text, want.ptr) != NULL);
    CHECK(plan.text && strstr(plan.text, "\"matcher\": \"Bash\"") != NULL);
    CHECK(plan.text && strstr(plan.text, "PostToolUseFailure") == NULL);

    /* What setup writes, doctor's read finds, and setup keeps. */
    struct install_hooks hs;
    CHECK_INT(install_read(db, codex, plan.text, vade.ptr, &hs, &err), 0);
    CHECK_INT(hs.n, 2);
    CHECK_INT(hs.v[0].runs, INSTALL_RUNS_THIS);
    install_hooks_free(&hs);
    CHECK_INT(install_plan_hooks(db, codex, plan.text, vade.ptr, &again, &err), 0);
    CHECK(!again.text);
    CHECK_INT(again.step[INSTALL_AFTER], INSTALL_KEEP);
    install_plan_free(&again);
    install_plan_free(&plan);

    /* A failed event another row has is no concern of this one. */
    CHECK_INT(install_plan_hooks(db, codex, "{\"hooks\": {\"PostToolUseFailure\": {}}}", vade.ptr,
                                 &plan, &err),
              0);
    CHECK_INT(plan.others, 0);
    install_plan_free(&plan);

    sqlite3_close(db);
    buf_free(&vade);
    buf_free(&err);
    buf_free(&want);
    test_home_end();
}

/* What setup and doctor both call unreadable. */
static void test_read_shapes(void)
{
    static const struct {
        const char *text;
        int rc;
        const char *why;
        int disabled;
    } cases[] = {
        {"{}", 0, "", 0},
        {"{\"disableAllHooks\": true}", 0, "", 1},
        {"{\"disableAllHooks\": false}", 0, "", 0},
        {"[1]", 2, "holds JSON but not an object", 0},
        {"{\"hooks\": []}", 2, "has a hooks key that is not an object", 0},
        {"{\"hooks\": {\"PostToolUse\": 1}}", 2, "has a hooks.PostToolUse key that is not an array",
         0},
        {"{\"a\": 1,}", 1, "is not valid JSON, which allows no comments or trailing commas", 0},
    };
    sqlite3 *db = memdb();
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct install_hooks hs;
        struct buf why = BUF_INIT;
        CHECK_INT(
            install_read(db, harness_named("claude-code"), cases[k].text, "/bin/sh", &hs, &why),
            cases[k].rc);
        CHECK_STR(buf_str(&why), cases[k].why);
        CHECK_INT(hs.disabled, cases[k].disabled);
        install_hooks_free(&hs);
        buf_free(&why);
    }
    sqlite3_close(db);
}

/* pi's file is vade's alone: its text decides, and a file of someone else's stays. */
static void test_own_file(void)
{
    const struct harness *pi = harness_named("pi");
    test_home_begin();
    struct buf vade = BUF_INIT, other = BUF_INIT, err = BUF_INIT, want = BUF_INIT, text = BUF_INIT;
    sqlite3 *db = memdb();
    stand_in("bin/vade", &vade);
    stand_in("bin/other", &other);

    struct install_plan plan, again;
    CHECK_INT(install_plan_hooks(db, pi, NULL, vade.ptr, &plan, &err), 0);
    CHECK_INT(plan.step[INSTALL_AFTER], INSTALL_ADD);
    CHECK_INT(plan.step[INSTALL_FAILED], INSTALL_NONE);
    CHECK_INT(plan.step[INSTALL_END], INSTALL_ADD);
    buf_printf(&want, "\nconst vade = \"%s\";\n", vade.ptr);
    CHECK(plan.text && strstr(plan.text, want.ptr) != NULL);
    CHECK(plan.text && strstr(plan.text, "@VADE@") == NULL);
    char *written = plan.text ? xstrdup(plan.text) : xstrdup("");
    install_plan_free(&plan);

    /* What setup writes, doctor's read finds on every event, and setup keeps. */
    struct install_hooks hs;
    CHECK_INT(install_read(db, pi, written, vade.ptr, &hs, &err), 0);
    CHECK_INT(hs.n, 2);
    CHECK_INT(hs.others, 0);
    CHECK_INT(hs.stale, 0);
    CHECK_INT(hs.v[0].event, INSTALL_AFTER);
    CHECK_INT(hs.v[1].event, INSTALL_END);
    CHECK_INT(hs.v[0].runs, INSTALL_RUNS_THIS);
    CHECK_INT(hs.v[0].on_shell, 1);
    CHECK_STR(hs.v[0].program, vade.ptr);
    install_hooks_free(&hs);
    CHECK_INT(install_plan_hooks(db, pi, written, vade.ptr, &again, &err), 0);
    CHECK(!again.text);
    CHECK_INT(again.step[INSTALL_END], INSTALL_KEEP);
    CHECK_STR(again.runs[INSTALL_END], vade.ptr);
    install_plan_free(&again);

    /* A file from another vade points at this one. */
    CHECK_INT(install_read(db, pi, written, other.ptr, &hs, &err), 0);
    CHECK_INT(hs.v[0].runs, INSTALL_RUNS_OTHER);
    install_hooks_free(&hs);
    CHECK_INT(install_plan_hooks(db, pi, written, other.ptr, &again, &err), 0);
    CHECK_INT(again.step[INSTALL_AFTER], INSTALL_UPDATE);
    CHECK_STR(again.runs[INSTALL_AFTER], vade.ptr);
    CHECK(again.text && strstr(again.text, other.ptr) != NULL);
    install_plan_free(&again);

    /* A copy with older text is stale, and setup rewrites it. */
    buf_printf(&text, "%s// an older line\n", written);
    CHECK_INT(install_read(db, pi, text.ptr, vade.ptr, &hs, &err), 0);
    CHECK_INT(hs.stale, 1);
    install_hooks_free(&hs);
    CHECK_INT(install_plan_hooks(db, pi, text.ptr, vade.ptr, &again, &err), 0);
    CHECK_INT(again.step[INSTALL_AFTER], INSTALL_UPDATE);
    CHECK_STR(again.text, written);
    install_plan_free(&again);

    /* A file vade did not write counts as another hook, and setup refuses it. */
    static const char *const foreign[] = {
        "export default function () {}\n",
        "// written by vade setup pi, once\nexport default function () {}\n",
        "// written by vade setup pi, once\nconst vade = 7;\n",
        "// written by vade setup pi, once\nconst vade = \"open;\n",
    };
    for (size_t k = 0; k < ARRAY_LEN(foreign); k++) {
        CHECK_INT(install_read(db, pi, foreign[k], vade.ptr, &hs, &err), 0);
        CHECK_INT(hs.n, 0);
        CHECK_INT(hs.others, 1);
        install_hooks_free(&hs);
        buf_reset(&err);
        CHECK_INT(install_plan_hooks(db, pi, foreign[k], vade.ptr, &again, &err), -1);
        CHECK_STR(err.ptr, "was not written by vade");
        buf_reset(&err);
    }

    /* The plugin's path survives a character that JSON must escape. */
    CHECK_INT(install_plan_hooks(db, pi, NULL, "/opt/a \"b\"/vade", &again, &err), 0);
    CHECK(again.text && strstr(again.text, "const vade = \"/opt/a \\\"b\\\"/vade\";\n") != NULL);
    CHECK_INT(install_read(db, pi, again.text, "/bin/sh", &hs, &err), 0);
    CHECK_STR(hs.v[0].program, "/opt/a \"b\"/vade");
    CHECK_INT(hs.v[0].runs, INSTALL_RUNS_MISSING);
    CHECK_INT(hs.stale, 0);
    install_hooks_free(&hs);
    install_plan_free(&again);

    free(written);
    sqlite3_close(db);
    buf_free(&vade);
    buf_free(&other);
    buf_free(&err);
    buf_free(&want);
    buf_free(&text);
    test_home_end();
}

/* A row names its way of reading in the question, the plan and the steps. */
static void test_plan_open(void)
{
    const char *home = test_home_begin();
    struct buf dir = BUF_INIT, err = BUF_INIT, ask = BUF_INIT, steps = BUF_INIT, path = BUF_INIT;
    struct install_plan plan;

    /* pi reads through a skill, and has nothing to run. */
    buf_printf(&dir, "%s/pi", home);
    setenv("PI_CODING_AGENT_DIR", dir.ptr, 1);
    CHECK_INT(install_plan_open(harness_named("pi"), "/opt/my vade", &plan, &err), 0);
    CHECK(!plan.binary && plan.skill_text != NULL);
    CHECK_INT(plan.skill_step, INSTALL_ADD);
    buf_printf(&path, "%s/skills/vade/SKILL.md", dir.ptr);
    CHECK_STR(plan.skill_path, path.ptr);
    CHECK(strstr(plan.skill_text, "'/opt/my vade' -- git merge --no-ff main\n") != NULL);
    CHECK(strstr(plan.skill_text, "@VADE@") == NULL);
    install_plan_ask(&plan, &ask);
    CHECK(strstr(ask.ptr, "/extensions/vade.ts and ") != NULL);
    CHECK(strstr(ask.ptr, "/skills/vade/SKILL.md?") != NULL);
    CHECK(strstr(ask.ptr, "run") == NULL);
    install_plan_free(&plan);

    CHECK_INT(install_steps(harness_named("pi"), "/opt/my vade", &steps, &err), 0);
    CHECK(strstr(steps.ptr, "~/.pi/agent/extensions/vade.ts:\n") != NULL);
    CHECK(strstr(steps.ptr, "~/.pi/agent/skills/vade/SKILL.md:\n") != NULL);
    CHECK(strstr(steps.ptr, "const vade = \"/opt/my vade\";\n") != NULL);
    CHECK(strstr(steps.ptr, "name: vade\n") != NULL);
    CHECK(strstr(steps.ptr, "resumes it in a headless pi run") != NULL);
    CHECK(strstr(steps.ptr, "Set resume = false in config.toml to skip the pi run.") != NULL);
    buf_reset(&err);
    buf_reset(&steps);
    CHECK_INT(install_json(harness_named("pi"), "/opt/my vade", &steps, &err), -1);
    CHECK_STR(err.ptr,
              "pi keeps vade's hooks in a file of their own, so there is no JSON to merge");
    buf_reset(&err);
    buf_reset(&steps);

    /* A skill of someone else's stays. */
    test_file("pi/skills/vade/SKILL.md", "---\nname: vade\n---\nmine\n");
    CHECK_INT(install_plan_open(harness_named("pi"), "/opt/my vade", &plan, &err), -1);
    CHECK(strstr(err.ptr, "/skills/vade/SKILL.md was not written by vade, so setup leaves it") !=
          NULL);
    buf_reset(&err);
    unsetenv("PI_CODING_AGENT_DIR");

    /* Codex registers with no scope, and asks to trust its hooks. */
    buf_reset(&dir);
    buf_reset(&ask);
    buf_printf(&dir, "%s/cx", home);
    setenv("CODEX_HOME", dir.ptr, 1);
    CHECK_INT(install_plan_open(harness_named("codex"), "/opt/my vade", &plan, &err), 0);
    CHECK_STR(plan.binary, "codex");
    CHECK_STR(plan.remove, "codex mcp remove vade");
    CHECK_STR(plan.add, "codex mcp add vade -- '/opt/my vade' mcp");
    CHECK(!plan.skill_path);
    install_plan_ask(&plan, &ask);
    CHECK(strstr(ask.ptr, "/cx/hooks.json and run codex?") != NULL);
    install_plan_free(&plan);
    CHECK_INT(install_steps(harness_named("codex"), "/opt/my vade", &steps, &err), 0);
    CHECK(strstr(steps.ptr, "~/.codex/hooks.json, or a project's .codex/hooks.json") != NULL);
    CHECK(strstr(steps.ptr, "run /hooks in Codex") != NULL);
    CHECK(strstr(steps.ptr, "  codex mcp add vade -- '/opt/my vade' mcp\n") != NULL);
    CHECK(strstr(steps.ptr, "hook drafts entries for what it left undocumented") != NULL);
    CHECK(strstr(steps.ptr, "resume = false") == NULL);

    /* config.toml's key for a row's program replaces it there too. */
    test_file("config.toml", "codex = \"/opt/codex\"\n");
    CHECK_INT(install_plan_open(harness_named("codex"), "/opt/my vade", &plan, &err), 0);
    CHECK_STR(plan.binary, "/opt/codex");
    CHECK_STR(plan.add, "/opt/codex mcp add vade -- '/opt/my vade' mcp");
    install_plan_free(&plan);
    unlink("config.toml");
    unsetenv("CODEX_HOME");

    /* OpenCode keeps a plugin of its own and reads over MCP, with nothing to remove. */
    const struct harness *opencode = harness_named("opencode");
    buf_reset(&dir);
    buf_reset(&ask);
    buf_reset(&steps);
    buf_printf(&dir, "%s/oc", home);
    setenv("OPENCODE_CONFIG_DIR", dir.ptr, 1);
    CHECK_INT(install_plan_open(opencode, "/opt/my vade", &plan, &err), 0);
    CHECK_STR(plan.binary, "opencode");
    CHECK(!plan.remove);
    CHECK_STR(plan.add, "opencode mcp add vade -- '/opt/my vade' mcp");
    CHECK(!plan.skill_path);
    CHECK(plan.text && strstr(plan.text, "const vade = \"/opt/my vade\";\n") != NULL);
    CHECK_INT(plan.step[INSTALL_AFTER], INSTALL_ADD);
    CHECK_INT(plan.step[INSTALL_FAILED], INSTALL_NONE);
    CHECK_INT(plan.step[INSTALL_END], INSTALL_ADD);
    install_plan_ask(&plan, &ask);
    CHECK(strstr(ask.ptr, "/oc/plugins/vade.ts and run opencode?") != NULL);
    install_plan_free(&plan);
    CHECK_INT(install_steps(opencode, "/opt/my vade", &steps, &err), 0);
    CHECK(strstr(steps.ptr, "~/.config/opencode/plugins/vade.ts:\n") != NULL);
    CHECK(strstr(steps.ptr, "  opencode mcp add vade -- '/opt/my vade' mcp\n") != NULL);
    CHECK(strstr(steps.ptr, "mcp remove") == NULL);
    CHECK(strstr(steps.ptr, "SKILL.md") == NULL);
    CHECK(strstr(steps.ptr, "dispose hook drafts entries for what it left undocumented") != NULL);
    buf_reset(&err);
    buf_reset(&steps);
    CHECK_INT(install_json(opencode, "/opt/my vade", &steps, &err), -1);
    CHECK_STR(err.ptr,
              "OpenCode keeps vade's hooks in a file of their own, so there is no JSON to merge");

    /* A file changed while the user read the plan is left alone, and so is one created then. */
    const struct harness *claude = harness_named("claude-code");
    static const char *const before[] = {"{}", NULL};
    for (size_t k = 0; k < ARRAY_LEN(before); k++) {
        struct term t;
        buf_reset(&dir);
        buf_reset(&err);
        buf_printf(&dir, "%s/cc%zu", home, k);
        setenv("CLAUDE_CONFIG_DIR", dir.ptr, 1);
        buf_reset(&path);
        buf_printf(&path, "%s/settings.json", dir.ptr);
        if (before[k])
            test_file(path.ptr + strlen(home) + 1, before[k]);
        CHECK_INT(install_plan_open(claude, "/opt/my vade", &plan, &err), 0);
        test_file(path.ptr + strlen(home) + 1, "{\"model\": \"opus\"}");
        FILE *f = test_tmpfile();
        term_open(&t, f);
        CHECK_INT(install_write(&plan, &t, &t), -1);
        fflush(f);
        rewind(f);
        buf_reset(&steps);
        read_all(f, 1u << 16, &steps);
        fclose(f);
        CHECK(strstr(steps.ptr, "/settings.json changed since setup read it, so setup leaves it "
                                "alone; run 'vade setup claude-code' again") != NULL);
        char *kept = test_slurp(path.ptr);
        CHECK_STR(kept, "{\"model\": \"opus\"}");
        free(kept);
        install_plan_free(&plan);
    }
    unsetenv("CLAUDE_CONFIG_DIR");

    buf_free(&dir);
    buf_free(&err);
    buf_free(&ask);
    buf_free(&steps);
    buf_free(&path);
    test_home_end();
}

/* install_mcp_status reads each row's own file: JSON for Claude Code and
 * OpenCode, at the path each really keeps it, and a TOML table for Codex. */
static void test_mcp_status(void)
{
    static const struct {
        const char *name;
        const char *rel;  /* the file, relative to the fixture home */
        const char *none; /* its text with no vade server */
        const char *has;  /* its text with one */
        const char *bad;  /* text that cannot be parsed */
    } cases[] = {
        {"claude-code", "cc/.claude.json", "{\"mcpServers\": {\"other\": {\"command\": \"x\"}}}",
         "{\"mcpServers\": {\"vade\": {\"command\": \"vade\", \"args\": [\"mcp\"]}}}", "{not json"},
        {"opencode", "oc/opencode.json", "{\"mcp\": {\"other\": {\"type\": \"remote\"}}}",
         "{\"mcp\": {\"vade\": {\"type\": \"local\"}}}", "{not json"},
        {"codex", "cx/config.toml", "[mcp_servers.other]\ncommand = \"x\"\n",
         "[mcp_servers.other]\ncommand = \"x\"\n[mcp_servers.vade]\ncommand = \"vade\"\n",
         NULL}, /* Codex's table check reads any text, never failing to parse */
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        const char *home = test_home_begin();
        sqlite3 *db = memdb();
        struct buf err = BUF_INIT, dir = BUF_INIT;
        enum install_mcp_status status;
        const struct harness *h = harness_named(cases[k].name);
        buf_printf(&dir, "%s/%.*s", home, (int)(strrchr(cases[k].rel, '/') - cases[k].rel),
                   cases[k].rel);
        setenv(h->home_env, dir.ptr, 1);

        CHECK_INT(install_mcp_status(db, h, &status, &err), 0);
        CHECK_INT(status, INSTALL_MCP_MISSING);

        test_file(cases[k].rel, cases[k].none);
        CHECK_INT(install_mcp_status(db, h, &status, &err), 0);
        CHECK_INT(status, INSTALL_MCP_MISSING);

        test_file(cases[k].rel, cases[k].has);
        CHECK_INT(install_mcp_status(db, h, &status, &err), 0);
        CHECK_INT(status, INSTALL_MCP_REGISTERED);

        if (cases[k].bad) {
            test_file(cases[k].rel, cases[k].bad);
            CHECK_INT(install_mcp_status(db, h, &status, &err), -1);
            CHECK(strstr(err.ptr, "is not valid JSON") != NULL);
        }

        unsetenv(h->home_env);
        sqlite3_close(db);
        buf_free(&dir);
        buf_free(&err);
        test_home_end();
    }
}

/* Claude Code's .claude.json sits beside its .claude home, not inside it, unless
 * CLAUDE_CONFIG_DIR says otherwise. */
static void test_mcp_status_claude_home(void)
{
    const char *home = test_home_begin();
    char *saved_home = xstrdup(getenv("HOME"));
    setenv("HOME", home, 1);
    sqlite3 *db = memdb();
    struct buf err = BUF_INIT;
    enum install_mcp_status status;
    const struct harness *claude = harness_named("claude-code");

    unsetenv("CLAUDE_CONFIG_DIR");
    test_file(".claude/settings.json", "{}");
    test_file(".claude.json", "{\"mcpServers\": {\"vade\": {\"command\": \"vade\"}}}");
    CHECK_INT(install_mcp_status(db, claude, &status, &err), 0);
    CHECK_INT(status, INSTALL_MCP_REGISTERED);

    setenv("HOME", saved_home, 1);
    free(saved_home);
    sqlite3_close(db);
    buf_free(&err);
    test_home_end();
}

/* What install_plan_show says of a plan. */
static char *shown(const struct install_plan *plan)
{
    FILE *f = test_tmpfile();
    struct term t;
    struct buf b = BUF_INIT;
    term_open(&t, f);
    install_plan_show(plan, &t, &t);
    rewind(f);
    read_all(f, 1u << 16, &b);
    fclose(f);
    return buf_detach(&b);
}

#define SERVERS(entry) "{\"mcpServers\": {\"other\": {}, \"vade\": " entry "}, \"x\": 1}"

/* vade's server in a reader's MCP file, and what setup plans for it. */
static void test_server_plan(void)
{
    static const struct {
        const char *text; /* the file, with @VADE@ for this vade; NULL for none */
        enum install_step step;
        const char *show; /* the plan, with @PATH@ for the file */
        const char *err;  /* why setup refuses, after the file's path */
    } cases[] = {
        {NULL, INSTALL_ADD, "add     MCP server vade, in @PATH@\n", NULL},
        {"{\"mcpServers\": {\"other\": {}}, \"x\": 1}", INSTALL_ADD,
         "add     MCP server vade, in @PATH@\n", NULL},
        {SERVERS("{\"command\": \"@VADE@\", \"args\": [\"mcp\", \"--project\", \"/p\"]}"),
         INSTALL_KEEP, "keep    MCP server vade in @PATH@, which runs @VADE@\n", NULL},
        {SERVERS("{\"command\": \"${userHome}/bin/vade\", \"args\": [\"mcp\"]}"), INSTALL_KEEP,
         "keep    MCP server vade in @PATH@, which runs ${userHome}/bin/vade\n", NULL},
        {SERVERS("{\"command\": \"/gone/vade\", \"args\": [\"mcp\"]}"), INSTALL_UPDATE,
         "update  MCP server vade in @PATH@, from /gone/vade to this vade\n", NULL},
        {SERVERS("{\"command\": \"@VADE@\", \"args\": [\"serve\"]}"), INSTALL_UPDATE,
         "update  MCP server vade in @PATH@, whose arguments do not start with mcp\n", NULL},
        {SERVERS("\"vade\""), INSTALL_UPDATE,
         "update  MCP server vade in @PATH@, which names no command\n", NULL},
        {"[]", INSTALL_NONE, NULL, " holds JSON but not an object, so setup leaves it alone"},
        {"{\"mcpServers\": []}", INSTALL_NONE, NULL,
         " has a mcpServers key that is not an object, so setup leaves it alone"},
        {"{\"mcpServers\": {},}", INSTALL_NONE, NULL,
         " is not valid JSON, which allows no comments or trailing commas, so setup leaves it"},
        {"{\"mcpServers\": {}, \"x\" 1}", INSTALL_NONE, NULL,
         " is not valid JSON at line 1, column 24, so setup leaves it alone"},
    };
    const char *home = test_home_begin();
    const struct harness *cursor = harness_named("cursor");
    struct buf vade = BUF_INIT, path = BUF_INIT;
    const char *file = test_file("bin/vade", "#!/bin/sh\n");
    chmod(file, 0755);
    self_path(file, &vade);
    buf_printf(&path, "%s/home/.cursor/mcp.json", home);

    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct buf text = BUF_INIT, want = BUF_INIT, both = BUF_INIT, err = BUF_INIT,
                   ask = BUF_INIT;
        struct install_plan plan;
        unlink(path.ptr);
        if (cases[k].text) {
            buf_replace(cases[k].text, "@VADE@", vade.ptr, &text);
            test_file("home/.cursor/mcp.json", text.ptr);
        }
        int rc = install_plan_open(cursor, vade.ptr, &plan, &err);
        if (cases[k].err) {
            CHECK_INT(rc, -1);
            buf_printf(&want, "%s%s", path.ptr, cases[k].err);
            CHECK(strncmp(err.ptr, want.ptr, want.len) == 0);
        } else {
            CHECK_INT(rc, 0);
            CHECK_INT(plan.mcp_step, cases[k].step);
            CHECK(!plan.path && !plan.binary && !plan.skill_path);
            CHECK_STR(plan.mcp_path, path.ptr);
            buf_replace(cases[k].show, "@PATH@", path.ptr, &both);
            buf_replace(both.ptr, "@VADE@", vade.ptr, &want);
            char *got = shown(&plan);
            CHECK_STR(got, want.ptr);
            free(got);

            /* A change keeps the rest of the file, and asks first; a kept server asks nothing. */
            install_plan_ask(&plan, &ask);
            if (cases[k].step == INSTALL_KEEP) {
                CHECK(plan.mcp_text == NULL);
                CHECK_STR(buf_str(&ask), "");
            } else {
                buf_reset(&want);
                buf_printf(&want, "      \"type\": \"stdio\",\n      \"command\": \"%s\",\n",
                           vade.ptr);
                CHECK(plan.mcp_text && strstr(plan.mcp_text, want.ptr) != NULL);
                CHECK(!cases[k].text || strstr(plan.mcp_text, "\"other\": {},\n") != NULL);
                CHECK(!cases[k].text || strstr(plan.mcp_text, "\"x\": 1\n") != NULL);
                CHECK(strstr(plan.mcp_text, "serve") == NULL);
                buf_reset(&want);
                buf_printf(&want, "Write %s?", path.ptr);
                CHECK_STR(ask.ptr, want.ptr);
            }
            install_plan_free(&plan);
        }
        buf_free(&text);
        buf_free(&want);
        buf_free(&both);
        buf_free(&err);
        buf_free(&ask);
    }

    /* A file that cannot be read stays as it is. */
    struct install_plan plan;
    struct buf err = BUF_INIT;
    unlink(path.ptr);
    mkdir(path.ptr, 0700);
    CHECK_INT(install_plan_open(cursor, vade.ptr, &plan, &err), -1);
    CHECK(strncmp(err.ptr, path.ptr, path.len) == 0 && strstr(err.ptr, ": ") != NULL);
    rmdir(path.ptr);
    buf_reset(&err);

    /* No HOME, no file to find. */
    char *saved = xstrdup(getenv("HOME"));
    unsetenv("HOME");
    CHECK_INT(install_plan_open(cursor, vade.ptr, &plan, &err), -1);
    CHECK_STR(err.ptr, "HOME is not set, so Cursor's mcp.json cannot be found");
    buf_reset(&err);
    CHECK_INT(install_plan_open(harness_named("codex"), vade.ptr, &plan, &err), 0);
    install_plan_free(&plan);
    unsetenv("CODEX_HOME");
    CHECK_INT(install_plan_open(harness_named("codex"), vade.ptr, &plan, &err), -1);
    CHECK_STR(err.ptr, "neither CODEX_HOME nor HOME is set, so Codex's settings cannot be found");
    setenv("HOME", saved, 1);
    free(saved);

    buf_free(&vade);
    buf_free(&path);
    buf_free(&err);
    test_home_end();
}

/* Setup writes a reader's file only as it read it, and keeps the old one beside it. */
static void test_server_register(void)
{
    const char *home = test_home_begin();
    const struct harness *cursor = harness_named("cursor");
    struct buf path = BUF_INIT, err = BUF_INIT, said = BUF_INIT;
    struct install_plan plan;
    struct term t;
    FILE *f = test_tmpfile();
    term_open(&t, f);
    buf_printf(&path, "%s/home/.cursor/mcp.json", home);

    test_file("home/.cursor/mcp.json", "{}");
    CHECK_INT(install_plan_open(cursor, "/opt/vade", &plan, &err), 0);
    test_file("home/.cursor/mcp.json", "{\"theme\": 1}");
    CHECK_INT(install_register(&plan, &t, &t), -1);
    install_plan_free(&plan);

    CHECK_INT(install_plan_open(cursor, "/opt/vade", &plan, &err), 0);
    CHECK_INT(install_write(&plan, &t, &t), 0);
    CHECK_INT(install_register(&plan, &t, &t), 0);
    install_plan_free(&plan);
    char *got = test_slurp("home/.cursor/mcp.json.vade-backup");
    CHECK_STR(got, "{\"theme\": 1}");
    free(got);

    /* A kept server writes nothing. */
    CHECK_INT(install_plan_open(cursor, "/opt/vade", &plan, &err), 0);
    CHECK_INT(install_register(&plan, &t, &t), 0);
    install_plan_free(&plan);

    rewind(f);
    read_all(f, 1u << 16, &said);
    fclose(f);
    CHECK(strstr(said.ptr, "/mcp.json changed since setup read it, so setup leaves it alone; run "
                           "'vade setup cursor' again\n") != NULL);
    CHECK(strstr(said.ptr, "/mcp.json, keeping the old file as ") != NULL);
    buf_free(&path);
    buf_free(&err);
    buf_free(&said);
    test_home_end();
}

/* The server alone, and the steps by hand, for a reader and for a client with no row. */
static void test_server_steps(void)
{
    test_home_begin();
    struct buf out = BUF_INIT, err = BUF_INIT;
    CHECK_INT(install_json(NULL, "/opt/it's/vade", &out, &err), 0);
    CHECK_STR(out.ptr, "{\n  \"mcpServers\": {\n    \"vade\": {\n      \"command\": "
                       "\"/opt/it's/vade\",\n      \"args\": [\n        \"mcp\"\n      ]\n    }\n"
                       "  }\n}\n");
    buf_reset(&out);
    CHECK_INT(install_json(harness_named("claude-desktop"), "/opt/vade", &out, &err), 0);
    CHECK(strstr(out.ptr, "\"type\"") == NULL);
    buf_reset(&out);

    CHECK_INT(install_steps(NULL, "/opt/vade", &out, &err), 0);
    CHECK(strstr(out.ptr, "To let an MCP client vade has no row for read the knowledge base") !=
          NULL);
    CHECK(strstr(out.ptr, "      \"command\": \"/opt/vade\",\n") != NULL);
    CHECK(strstr(out.ptr, "  \"args\": [\"mcp\", \"--project\", \"/path/to/project\"]\n") != NULL);
    buf_reset(&out);

    CHECK_INT(install_steps(harness_named("cursor"), "/opt/my vade", &out, &err), 0);
    CHECK(strstr(out.ptr, "vade setup cursor adds this server itself. To add it by hand, put it "
                          "next to\nany servers already in ~/.cursor/mcp.json:\n") != NULL);
    CHECK(strstr(out.ptr, "\"type\": \"stdio\"") != NULL);
    CHECK(strstr(out.ptr, "  '/opt/my vade' setup cursor --json > vade-mcp.json\n") != NULL);
    CHECK(strstr(out.ptr, "quit and reopen") == NULL);
    CHECK(strstr(out.ptr, "  '/opt/my vade' doctor\n") != NULL);
    CHECK(strstr(out.ptr, "This lets Cursor read the knowledge base. vade has no hooks for it "
                          "yet,\nso it captures none of the commands Cursor runs.\n") != NULL);
    buf_free(&out);
    buf_free(&err);
    test_home_end();
}

void suite_install(void)
{
    RUN(test_shell_init);
    RUN(test_steps);
    RUN(test_merge);
    RUN(test_merge_codex);
    RUN(test_read_shapes);
    RUN(test_own_file);
    RUN(test_plan_open);
    RUN(test_mcp_status);
    RUN(test_mcp_status_claude_home);
    RUN(test_server_plan);
    RUN(test_server_register);
    RUN(test_server_steps);
}
