#include "test.h"

#include "harness.h"

#include <stdlib.h>

static sqlite3 *memdb(void)
{
    sqlite3 *db = NULL;
    sqlite3_open(":memory:", &db);
    return db;
}

#define BASH(event, extra)                                                                         \
    "{\"session_id\": \"abc-1\", \"cwd\": \"/src/app\", \"hook_event_name\": \"" event "\","       \
    " \"tool_name\": \"Bash\", \"tool_input\": {\"command\": \"make -j4 test\"" extra "}"

/*
 * Shapes a captured run did not show, derived from Codex's docs and the schema in
 * Codex 0.166. test_codex_captured holds what a real run sent.
 */
#define CODEX_COMMON "\"session_id\": \"abc-1\", \"transcript_path\": null, \"cwd\": \"/src/app\""
#define CODEX_TOOL(event, tool, input, rest)                                                       \
    "{" CODEX_COMMON ", \"hook_event_name\": \"" event "\", \"model\": \"some-model\","            \
    " \"turn_id\": \"t1\", \"permission_mode\": \"default\", \"tool_name\": \"" tool "\","         \
    " \"tool_use_id\": \"c1\", \"tool_input\": " input rest "}"
#define CODEX_BASH(response)                                                                       \
    CODEX_TOOL("PostToolUse", "Bash", "{\"command\": \"make -j4 test\"}",                          \
               ", \"tool_response\": " response)

/* A reader names where its agent keeps MCP servers, and nothing a hook would need. */
static void check_reader(const struct harness *h)
{
    CHECK(harness_hooked(h->name) == NULL);
    CHECK(h->home && h->mcp_file && h->mcp_json_path);
    CHECK(strncmp(h->mcp_json_path, "$.", 2) == 0 && strchr(h->mcp_json_path + 2, '.'));
    CHECK(!h->agent && !h->event && !h->binary && !h->skill_file && !h->plugin);
    CHECK(!h->resume[0] && !h->promises && !h->project_files[0]);
}

static void test_table(void)
{
    size_t rows = 0, readers = 0;
    for (; harness_at(rows); rows++) {
        const struct harness *h = harness_at(rows);
        CHECK(harness_named(h->name) == h);
        CHECK(h->label != NULL);
        if (!harness_captures(h)) {
            check_reader(h);
            readers++;
            continue;
        }
        CHECK(harness_hooked(h->name) == h);
        CHECK(h->agent && h->event && h->after && h->end && h->tool && h->shell_tool);
        CHECK(h->command && h->cwd && h->session);
        CHECK(h->home_env && h->home && h->hooks_file);
        if (h->exit_rule == HARNESS_EXIT_EVENT_TEXT)
            CHECK(h->failed && h->exit_from && h->exit_prefix);
        if (h->exit_rule == HARNESS_EXIT_FLAG_TEXT)
            CHECK(h->exit_flag && h->exit_from && h->exit_prefix);
        if (h->exit_rule == HARNESS_EXIT_FIELD)
            CHECK(h->exit_from != NULL);

        /* A row can be set up: its hooks have a home, and it has a read path. */
        if (h->install == HARNESS_OWN_FILE)
            CHECK(h->plugin != NULL);
        CHECK(h->binary != NULL);
        CHECK(!h->skill_file == !h->skill);
        CHECK(!h->mcp_replaces || !h->skill_file);

        /* A plugin sends the events its row maps. */
        if (h->plugin)
            CHECK(strstr(h->plugin, h->after) && strstr(h->plugin, h->end));
    }
    CHECK(rows >= 4);
    CHECK(readers >= 1);
    CHECK(harness_named("zed") == NULL);
    CHECK(harness_hooked("zed") == NULL);

    /* vade hook reads these words itself, so no row may take one. */
    CHECK(harness_named("shell") == NULL);
    CHECK(harness_named("wrap") == NULL);
    CHECK(harness_named("contract") == NULL);
    CHECK(harness_named("") == NULL);
}

/* Each row's recipe word for word, and which promises keep it from running. */
static void test_resume_recipes(void)
{
    static const struct {
        const char *name;
        int resumes;
        const char *unkept;
        const char *argv[HARNESS_RESUME_ARGV];
    } cases[] = {
        {"claude-code",
         1,
         "",
         {"bin", "-p", "ask", "--resume", "s1", "--fork-session", "--no-session-persistence",
          "--tools", "", "--strict-mcp-config", "--settings", "{\"disableAllHooks\":true}"}},
        {"codex",
         0,
         "run tools and start MCP servers",
         {"bin", "exec", "resume", "--ephemeral", "--disable", "hooks", "--disable", "shell_tool",
          "--skip-git-repo-check", "s1", "ask"}},
        {"pi",
         1,
         "",
         {"bin", "-p", "--fork", "s1", "--session-dir", "/scratch", "--no-tools", "--no-extensions",
          "ask"}},
        {"opencode",
         0,
         "run tools, start MCP servers and save a session",
         {"bin", "run", "--pure", "-s", "s1", "--fork", "ask"}},
    };
    size_t rows = 0;
    for (size_t k = 0; harness_at(k); k++)
        rows += harness_captures(harness_at(k));
    CHECK_INT((int)rows, (int)ARRAY_LEN(cases));

    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        const struct harness *h = harness_named(cases[k].name);
        const char *argv[HARNESS_RESUME_ARGV];
        struct buf unkept = BUF_INIT;
        CHECK_INT(harness_resumes(h), cases[k].resumes);
        harness_unkept(h, &unkept);
        CHECK_STR(buf_str(&unkept), cases[k].unkept);
        buf_free(&unkept);

        harness_resume_argv(h, "bin", "ask", "s1", "/scratch", argv);
        for (size_t w = 0; w < HARNESS_RESUME_ARGV; w++) {
            if (!cases[k].argv[w] || !argv[w]) {
                CHECK(cases[k].argv[w] == argv[w]);
                break;
            }
            CHECK_STR(argv[w], cases[k].argv[w]);
        }
    }

    /* A recipe that fills every word still leaves room for the binary and the NULL. */
    struct harness full;
    memset(&full, 0, sizeof full);
    for (size_t k = 0; k < HARNESS_RESUME_WORDS; k++)
        full.resume[k] = HARNESS_WORD_PROMPT;
    const char *argv[HARNESS_RESUME_ARGV];
    harness_resume_argv(&full, "bin", "ask", "s1", "/scratch", argv);
    CHECK_STR(argv[0], "bin");
    CHECK_STR(argv[HARNESS_RESUME_WORDS], "ask");
    CHECK(argv[HARNESS_RESUME_WORDS + 1] == NULL);
}

static void test_home(void)
{
    const struct harness *codex = harness_named("codex"), *opencode = harness_named("opencode");
    char *saved_home = getenv("HOME") ? xstrdup(getenv("HOME")) : NULL;
    char *saved_dir = getenv("CODEX_HOME") ? xstrdup(getenv("CODEX_HOME")) : NULL;
    struct buf b = BUF_INIT;

    setenv("HOME", "/h", 1);
    setenv("CODEX_HOME", "/moved", 1);
    CHECK_INT(harness_home(codex, &b), 0);
    CHECK_STR(b.ptr, "/moved");

    buf_reset(&b);
    setenv("CODEX_HOME", "", 1);
    CHECK_INT(harness_home(codex, &b), 0);
    CHECK_STR(b.ptr, "/h/.codex");

    /* Only a row that names a directory there follows XDG_CONFIG_HOME. */
    buf_reset(&b);
    setenv("XDG_CONFIG_HOME", "/xdg", 1);
    CHECK_INT(harness_home(codex, &b), 0);
    CHECK_STR(b.ptr, "/h/.codex");
    buf_reset(&b);
    CHECK_INT(harness_home(opencode, &b), 0);
    CHECK_STR(b.ptr, "/xdg/opencode");

    /* Its own variable comes first, and an empty one counts as unset. */
    buf_reset(&b);
    setenv("OPENCODE_CONFIG_DIR", "/moved", 1);
    CHECK_INT(harness_home(opencode, &b), 0);
    CHECK_STR(b.ptr, "/moved");
    buf_reset(&b);
    setenv("OPENCODE_CONFIG_DIR", "", 1);
    setenv("XDG_CONFIG_HOME", "", 1);
    CHECK_INT(harness_home(opencode, &b), 0);
    CHECK_STR(b.ptr, "/h/.config/opencode");
    unsetenv("OPENCODE_CONFIG_DIR");
    unsetenv("XDG_CONFIG_HOME");

    /* A reader has no variable of its own, so only HOME, and XDG_CONFIG_HOME on Linux, move it. */
    const struct harness *cursor = harness_named("cursor"),
                         *desktop = harness_named("claude-desktop");
    buf_reset(&b);
    CHECK_INT(harness_home(cursor, &b), 0);
    CHECK_STR(b.ptr, "/h/.cursor");
    buf_reset(&b);
    setenv("XDG_CONFIG_HOME", "/xdg", 1);
    CHECK_INT(harness_mcp_home(desktop, &b), 0);
#ifdef __APPLE__
    CHECK_STR(b.ptr, "/h/Library/Application Support/Claude");
#else
    CHECK_STR(b.ptr, "/xdg/Claude");
#endif
    unsetenv("XDG_CONFIG_HOME");

    buf_reset(&b);
    unsetenv("CODEX_HOME");
    unsetenv("HOME");
    CHECK_INT(harness_home(codex, &b), -1);
    CHECK_INT(harness_home(opencode, &b), -1);
    CHECK_INT(harness_home(cursor, &b), -1);
    harness_home_unset(codex, &b);
    CHECK_STR(b.ptr, "neither CODEX_HOME nor HOME is set");
    buf_reset(&b);
    harness_home_unset(cursor, &b);
    CHECK_STR(b.ptr, "HOME is not set");

    if (saved_home)
        setenv("HOME", saved_home, 1);
    if (saved_dir)
        setenv("CODEX_HOME", saved_dir, 1);
    free(saved_home);
    free(saved_dir);
    buf_free(&b);
}

static void test_payloads(void)
{
    static const struct {
        const char *harness;
        const char *payload;
        enum harness_kind kind;
        int has_exit;
        int exit_code;
    } cases[] = {
        {"claude-code",
         BASH("PostToolUse",
              "") ", \"tool_response\": {\"stdout\": \"ok\", \"interrupted\": false}}",
         HARNESS_CAPTURE, 1, 0},
        {"claude-code", BASH("PostToolUse", "") "}", HARNESS_CAPTURE, 1, 0},
        {"claude-code", BASH("PostToolUse", ", \"run_in_background\": true") "}", HARNESS_CAPTURE,
         0, 0},
        {"claude-code", BASH("PostToolUse", "") ", \"tool_response\": {\"interrupted\": true}}",
         HARNESS_CAPTURE, 0, 0},
        {"claude-code",
         BASH("PostToolUseFailure", "") ", \"error\": \"Exit code 2\\nmake: *** [test] Error 1\"}",
         HARNESS_CAPTURE, 1, 2},
        {"claude-code",
         BASH("PostToolUseFailure", "") ", \"error\": \"Command timed out after 2m 0s\"}",
         HARNESS_CAPTURE, 0, 0},
        {"claude-code",
         BASH("PostToolUseFailure", "") ", \"error\": \"Exit code 130\", \"is_interrupt\": true}",
         HARNESS_CAPTURE, 0, 0},
        {"claude-code", BASH("PostToolUseFailure", "") ", \"error\": 7}", HARNESS_CAPTURE, 0, 0},
        {"claude-code",
         "{\"hook_event_name\": \"PostToolUse\", \"tool_name\": \"Write\","
         " \"tool_input\": {\"file_path\": \"/x\"}}",
         HARNESS_IGNORE, 0, 0},
        {"claude-code", "{\"hook_event_name\": \"Stop\", \"session_id\": \"abc-1\"}",
         HARNESS_IGNORE, 0, 0},

        /* PostToolUse fires on a success and a failure alike, so neither records a code. */
        {"codex", CODEX_BASH("\"ok\""), HARNESS_CAPTURE, 0, 0},
        {"codex", CODEX_BASH("\"make: *** [test] Error 2\""), HARNESS_CAPTURE, 0, 0},
        {"codex", CODEX_BASH("{\"stdout\": \"\", \"stderr\": \"boom\"}"), HARNESS_CAPTURE, 0, 0},
        {"codex", CODEX_BASH("null"), HARNESS_CAPTURE, 0, 0},

        /* Claude Code's failure event and error text mean nothing to this row. */
        {"codex",
         CODEX_TOOL("PostToolUseFailure", "Bash", "{\"command\": \"make -j4 test\"}",
                    ", \"error\": \"Exit code 2\""),
         HARNESS_IGNORE, 0, 0},
        {"codex", CODEX_TOOL("PostToolUse", "apply_patch", "{\"command\": \"patch\"}", ""),
         HARNESS_IGNORE, 0, 0},
        {"codex", "{" CODEX_COMMON ", \"hook_event_name\": \"Stop\"}", HARNESS_IGNORE, 0, 0},
    };
    sqlite3 *db = memdb();
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        const struct harness *h = harness_named(cases[k].harness);
        struct harness_action a;
        struct buf err = BUF_INIT;
        CHECK_INT(harness_map(db, h, cases[k].payload, &a, &err), 0);
        CHECK_INT(a.kind, cases[k].kind);
        if (a.kind == HARNESS_CAPTURE) {
            CHECK_STR(a.capture.command, "make -j4 test");
            CHECK_STR(a.capture.cwd, "/src/app");
            CHECK_STR(a.capture.agent, h->agent);
            CHECK_STR(a.capture.session_id, "abc-1");
            CHECK_INT(a.capture.has_exit, cases[k].has_exit);
            CHECK_INT(a.capture.exit_code, cases[k].exit_code);
        }
        harness_action_free(&a);
        buf_free(&err);
    }
    sqlite3_close(db);
}

/*
 * What Codex 0.166 sent through a hook during one codex exec run, with its paths and
 * ids replaced. tool_response is the command's output alone, so exit 3 reads as empty.
 */
#define CAPTURED_COMMON                                                                            \
    "{\"session_id\": \"01a1bbf0-0000-7000-8000-000000000000\","                                   \
    " \"turn_id\": \"01a1bbf0-0000-7000-8000-000000000001\","                                      \
    " \"transcript_path\": \"/home/u/.codex/sessions/2026/11/08/rollout.jsonl\","                  \
    " \"cwd\": \"/home/u/work\", "
#define CAPTURED_POST(command, response)                                                           \
    CAPTURED_COMMON "\"hook_event_name\": \"PostToolUse\", \"model\": \"gpt-6.1-sol\","            \
                    " \"permission_mode\": \"bypassPermissions\", \"tool_name\": \"Bash\","        \
                    " \"tool_input\": {\"command\": \"" command "\"},"                             \
                    " \"tool_response\": \"" response "\", \"tool_use_id\": \"exec-1\"}"

static void test_codex_captured(void)
{
    static const struct {
        const char *payload, *command;
    } cases[] = {
        {CAPTURED_POST("openssl rand -hex 4", "57ec9eaa\\n"), "openssl rand -hex 4"},
        {CAPTURED_POST("sh -c 'exit 3'", ""), "sh -c 'exit 3'"},
        {CAPTURED_POST("tar -tf /nonexistent-vade-probe.tar",
                       "tar: /nonexistent-vade-probe.tar: m: No such file or directory\\n"),
         "tar -tf /nonexistent-vade-probe.tar"},
    };
    const struct harness *h = harness_named("codex");
    sqlite3 *db = memdb();
    struct harness_action a;
    struct buf err = BUF_INIT;
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        CHECK_INT(harness_map(db, h, cases[k].payload, &a, &err), 0);
        CHECK_INT(a.kind, HARNESS_CAPTURE);
        CHECK_STR(a.capture.command, cases[k].command);
        CHECK_STR(a.capture.cwd, "/home/u/work");
        CHECK_STR(a.capture.session_id, "01a1bbf0-0000-7000-8000-000000000000");
        CHECK_STR(a.capture.agent, "codex");
        CHECK_INT(a.capture.has_exit, 0);
        harness_action_free(&a);
    }

    CHECK_INT(harness_map(db, h,
                          "{\"session_id\": \"01a1bbf0-0000-7000-8000-000000000000\","
                          " \"transcript_path\": \"/home/u/.codex/sessions/rollout.jsonl\","
                          " \"cwd\": \"/home/u/work\", \"hook_event_name\": \"SessionEnd\","
                          " \"reason\": \"other\"}",
                          &a, &err),
              0);
    CHECK_INT(a.kind, HARNESS_SESSION_END);
    CHECK_STR(a.session_id, "01a1bbf0-0000-7000-8000-000000000000");
    CHECK_STR(a.cwd, "/home/u/work");
    harness_action_free(&a);
    buf_free(&err);
    sqlite3_close(db);
}

/* What pi 0.74.2 sent through the plugin vade writes, with only its directory changed. */
#define PI_FIELDS "\"cwd\":\"/home/u/work\",\"session_id\":\"01a1bbfd-9db7-7b64-8237-c6784803bcf7\""
#define PI_RESULT(call, command, text, rest)                                                       \
    "{\"type\":\"tool_result\",\"toolName\":\"bash\",\"toolCallId\":\"" call "\","                 \
    "\"input\":{\"command\":\"" command "\"},"                                                     \
    "\"content\":[{\"type\":\"text\",\"text\":\"" text "\"}]," rest "," PI_FIELDS "}"

static void test_pi_captured(void)
{
    static const struct {
        const char *payload, *command;
        int has_exit, code;
    } cases[] = {
        {PI_RESULT("call_0", "printf 'ok\\\\n'", "ok\\n", "\"isError\":false"), "printf 'ok\\n'", 1,
         0},
        {PI_RESULT("call_1", "sh -c 'echo no; exit 3'", "no\\n\\n\\nCommand exited with code 3",
                   "\"details\":{},\"isError\":true"),
         "sh -c 'echo no; exit 3'", 1, 3},

        /* Shapes the run did not show: a timeout has no code, and output may look like one. */
        {PI_RESULT("call_2", "sleep 9", "Command timed out after 1 seconds", "\"isError\":true"),
         "sleep 9", 0, 0},
        {PI_RESULT("call_3", "cat log", "Command exited with code 9\\nmore\\n",
                   "\"isError\":false"),
         "cat log", 1, 0},
        {PI_RESULT("call_4", "cat log", "Command exited with code 9\\nmore\\n", "\"isError\":true"),
         "cat log", 0, 0},
        {PI_RESULT("call_5", "false", "\\nCommand exited with code 1\\n\\n", "\"isError\":true"),
         "false", 1, 1},

        /* A pi that stops sending the flag leaves the code unknown. */
        {PI_RESULT("call_6", "ls", "a\\n", "\"details\":{}"), "ls", 0, 0},
        {PI_RESULT("call_7", "ls", "a\\n", "\"isError\":null"), "ls", 0, 0},
    };
    const struct harness *h = harness_named("pi");
    sqlite3 *db = memdb();
    struct harness_action a;
    struct buf err = BUF_INIT;
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        CHECK_INT(harness_map(db, h, cases[k].payload, &a, &err), 0);
        CHECK_INT(a.kind, HARNESS_CAPTURE);
        CHECK_STR(a.capture.command, cases[k].command);
        CHECK_STR(a.capture.cwd, "/home/u/work");
        CHECK_STR(a.capture.session_id, "01a1bbfd-9db7-7b64-8237-c6784803bcf7");
        CHECK_STR(a.capture.agent, "pi");
        if (a.capture.has_exit != cases[k].has_exit || a.capture.exit_code != cases[k].code)
            test_fail(__FILE__, __LINE__, "case %zu: exit %d %d, want %d %d", k, a.capture.has_exit,
                      a.capture.exit_code, cases[k].has_exit, cases[k].code);
        harness_action_free(&a);
    }

    /* Another tool is ignored, and session_shutdown ends the session. */
    CHECK_INT(harness_map(db, h, "{\"type\":\"tool_result\",\"toolName\":\"read\"," PI_FIELDS "}",
                          &a, &err),
              0);
    CHECK_INT(a.kind, HARNESS_IGNORE);
    harness_action_free(&a);
    CHECK_INT(harness_map(db, h,
                          "{\"type\":\"session_shutdown\",\"reason\":\"quit\"," PI_FIELDS "}", &a,
                          &err),
              0);
    CHECK_INT(a.kind, HARNESS_SESSION_END);
    CHECK_STR(a.session_id, "01a1bbfd-9db7-7b64-8237-c6784803bcf7");
    CHECK_STR(a.cwd, "/home/u/work");
    harness_action_free(&a);
    buf_free(&err);
    sqlite3_close(db);
}

/*
 * What OpenCode 1.19.5 sent through the plugin vade writes, with only its directory changed.
 * The plugin leaves out the command's output, and adds cwd from the workdir argument.
 */
#define OPENCODE_ID "ses_e43e551f0ffe6gRVqKsRrjud4B"
#define OPENCODE_AFTER(call, args, metadata, cwd)                                                  \
    "{\"type\":\"tool.execute.after\",\"tool\":\"bash\",\"sessionID\":\"" OPENCODE_ID "\","        \
    "\"callID\":\"" call "\",\"args\":{" args "}," metadata "\"cwd\":\"" cwd "\"}"

static void test_opencode_captured(void)
{
    static const struct {
        const char *payload, *command, *cwd;
        int has_exit, code;
    } cases[] = {
        {OPENCODE_AFTER("call_0", "\"command\":\"printf 'ok\\\\n'\",\"description\":\"print ok\"",
                        "\"metadata\":{\"exit\":0},", "/home/u/work"),
         "printf 'ok\\n'", "/home/u/work", 1, 0},
        {OPENCODE_AFTER("call_1",
                        "\"command\":\"sh -c 'echo no; exit 3'\",\"description\":\"exit three\"",
                        "\"metadata\":{\"exit\":3},", "/home/u/work"),
         "sh -c 'echo no; exit 3'", "/home/u/work", 1, 3},
        {OPENCODE_AFTER("call_2",
                        "\"command\":\"sleep 5\",\"description\":\"time out\",\"timeout\":300",
                        "\"metadata\":{\"exit\":null},", "/home/u/work"),
         "sleep 5", "/home/u/work", 0, 0},
        {OPENCODE_AFTER("call_3",
                        "\"command\":\"pwd\",\"description\":\"there\",\"workdir\":\"sub\"",
                        "\"metadata\":{\"exit\":0},", "/home/u/work/sub"),
         "pwd", "/home/u/work/sub", 1, 0},
        {OPENCODE_AFTER("call_4", "\"command\":\"/nonexistent\",\"description\":\"missing\"",
                        "\"metadata\":{\"exit\":127},", "/home/u/work"),
         "/nonexistent", "/home/u/work", 1, 127},

        /* Shapes the run did not show leave the code unknown. */
        {OPENCODE_AFTER("call_5", "\"command\":\"ls\"", "", "/w"), "ls", "/w", 0, 0},
        {OPENCODE_AFTER("call_6", "\"command\":\"ls\"", "\"metadata\":{},", "/w"), "ls", "/w", 0,
         0},
        {OPENCODE_AFTER("call_7", "\"command\":\"ls\"", "\"metadata\":{\"exit\":\"3\"},", "/w"),
         "ls", "/w", 0, 0},
        {OPENCODE_AFTER("call_8", "\"command\":\"ls\"", "\"metadata\":{\"exit\":1.5},", "/w"), "ls",
         "/w", 0, 0},
        {OPENCODE_AFTER("call_9", "\"command\":\"ls\"", "\"metadata\":{\"exit\":-1},", "/w"), "ls",
         "/w", 0, 0},
        {OPENCODE_AFTER("call_a", "\"command\":\"ls\"", "\"metadata\":{\"exit\":99999999999},",
                        "/w"),
         "ls", "/w", 0, 0},
        {OPENCODE_AFTER("call_b", "\"command\":\"ls\"", "\"metadata\":{\"exit\":true},", "/w"),
         "ls", "/w", 0, 0},
    };
    const struct harness *h = harness_named("opencode");
    sqlite3 *db = memdb();
    struct harness_action a;
    struct buf err = BUF_INIT;
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        CHECK_INT(harness_map(db, h, cases[k].payload, &a, &err), 0);
        CHECK_INT(a.kind, HARNESS_CAPTURE);
        CHECK_STR(a.capture.command, cases[k].command);
        CHECK_STR(a.capture.cwd, cases[k].cwd);
        CHECK_STR(a.capture.session_id, OPENCODE_ID);
        CHECK_STR(a.capture.agent, "opencode");
        if (a.capture.has_exit != cases[k].has_exit || a.capture.exit_code != cases[k].code)
            test_fail(__FILE__, __LINE__, "case %zu: exit %d %d, want %d %d", k, a.capture.has_exit,
                      a.capture.exit_code, cases[k].has_exit, cases[k].code);
        harness_action_free(&a);
    }

    /* Another tool is ignored, and neither idle nor delete ends a session. */
    static const char *const ignored[] = {
        "{\"type\":\"tool.execute.after\",\"tool\":\"read\",\"sessionID\":\"" OPENCODE_ID "\","
        "\"callID\":\"call_5\",\"args\":{\"filePath\":\"note.txt\"},\"cwd\":\"/home/u/work\"}",
        "{\"type\":\"session.idle\",\"sessionID\":\"" OPENCODE_ID "\",\"cwd\":\"/home/u/work\"}",
        "{\"type\":\"session.deleted\",\"sessionID\":\"" OPENCODE_ID "\",\"cwd\":\"/home/u/work\"}",
    };
    for (size_t k = 0; k < ARRAY_LEN(ignored); k++) {
        CHECK_INT(harness_map(db, h, ignored[k], &a, &err), 0);
        CHECK_INT(a.kind, HARNESS_IGNORE);
        harness_action_free(&a);
    }

    /* The plugin's dispose ends the session. */
    CHECK_INT(harness_map(db, h,
                          "{\"type\":\"dispose\",\"sessionID\":\"" OPENCODE_ID "\","
                          "\"cwd\":\"/home/u/work\"}",
                          &a, &err),
              0);
    CHECK_INT(a.kind, HARNESS_SESSION_END);
    CHECK_STR(a.session_id, OPENCODE_ID);
    CHECK_STR(a.cwd, "/home/u/work");
    harness_action_free(&a);
    buf_free(&err);
    sqlite3_close(db);
}

static void test_session_end(void)
{
    static const struct {
        const char *harness;
        const char *payload;
        const char *session, *cwd;
    } cases[] = {
        {"claude-code",
         "{\"session_id\": \"9f1c-22\", \"cwd\": \"/src/app\","
         " \"hook_event_name\": \"SessionEnd\", \"reason\": \"other\"}",
         "9f1c-22", "/src/app"},
        {"claude-code", "{\"session_id\": \"s\", \"hook_event_name\": \"SessionEnd\"}", "s", NULL},
        {"claude-code", "{\"session_id\": \"s\", \"cwd\": 3, \"hook_event_name\": \"SessionEnd\"}",
         "s", NULL},
        {"codex",
         "{\"session_id\": \"019a-22\", \"transcript_path\": null, \"cwd\": \"/src/app\","
         " \"hook_event_name\": \"SessionEnd\", \"reason\": \"other\"}",
         "019a-22", "/src/app"},
    };
    sqlite3 *db = memdb();
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct harness_action a;
        struct buf err = BUF_INIT;
        CHECK_INT(harness_map(db, harness_named(cases[k].harness), cases[k].payload, &a, &err), 0);
        CHECK_INT(a.kind, HARNESS_SESSION_END);
        CHECK_STR(a.session_id, cases[k].session);
        CHECK_STR(a.cwd, cases[k].cwd);
        harness_action_free(&a);
        buf_free(&err);
    }
    sqlite3_close(db);
}

static void test_errors(void)
{
    static const struct {
        const char *harness;
        const char *payload, *err;
    } cases[] = {
        {"claude-code", "not json", "claude-code: the payload is not valid JSON"},
        {"claude-code", "[1]", "claude-code: the payload must be a JSON object"},
        {"claude-code", "{\"tool_name\": \"Bash\"}",
         "claude-code: the payload has no hook_event_name"},
        {"claude-code", "{\"hook_event_name\": \"SessionEnd\"}",
         "claude-code: SessionEnd carries no usable session_id"},
        {"claude-code", "{\"hook_event_name\": \"SessionEnd\", \"session_id\": \"--resume\"}",
         "claude-code: SessionEnd carries no usable session_id"},
        {"claude-code", "{\"hook_event_name\": \"SessionEnd\", \"session_id\": 4}",
         "claude-code: SessionEnd carries no usable session_id"},
        {"claude-code",
         "{\"hook_event_name\": \"PostToolUse\", \"tool_name\": \"Bash\", \"tool_input\": {}}",
         "capture: command must be a string"},
        {"claude-code",
         "{\"hook_event_name\": \"PostToolUse\", \"tool_name\": \"Bash\","
         " \"tool_input\": {\"command\": \"ls\"}, \"cwd\": 3}",
         "capture: cwd must be a string"},
        {"codex", "not json", "codex: the payload is not valid JSON"},
        {"codex", "[1]", "codex: the payload must be a JSON object"},
        {"codex", "{\"tool_name\": \"Bash\"}", "codex: the payload has no hook_event_name"},
        {"codex", "{\"hook_event_name\": \"SessionEnd\", \"session_id\": \"-x\"}",
         "codex: SessionEnd carries no usable session_id"},
        {"codex", "{\"hook_event_name\": \"PostToolUse\", \"tool_name\": \"Bash\"}",
         "capture: command must be a string"},
        {"opencode", "{\"tool\": \"bash\"}", "opencode: the payload has no type"},
        {"opencode", "{\"type\": \"dispose\"}", "opencode: dispose carries no usable session_id"},
        {"opencode", "{\"type\": \"dispose\", \"sessionID\": \"a b\"}",
         "opencode: dispose carries no usable session_id"},
        {"opencode", "{\"type\": \"tool.execute.after\", \"tool\": \"bash\", \"args\": {}}",
         "capture: command must be a string"},
    };
    sqlite3 *db = memdb();
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct harness_action a;
        struct buf err = BUF_INIT;
        CHECK_INT(harness_map(db, harness_named(cases[k].harness), cases[k].payload, &a, &err), -1);
        CHECK_STR(err.ptr, cases[k].err);
        CHECK(a.session_id == NULL && a.capture.command == NULL);
        buf_free(&err);
    }
    sqlite3_close(db);
}

/* The row alone decides the mapping, so a payload of another shape needs only another row. */
static void test_row_decides(void)
{
    static const struct harness row = {
        .name = "plugin",
        .agent = "plugin-agent",
        .event = "$.type",
        .after = "tool.execute.after",
        .end = "session.deleted",
        .tool = "$.tool",
        .shell_tool = "bash",
        .command = "$.args.command",
        .cwd = "$.directory",
        .session = "$.sessionID",
    };
    sqlite3 *db = memdb();
    struct harness_action a;
    struct buf err = BUF_INIT;

    CHECK_INT(harness_map(db, &row,
                          "{\"type\": \"tool.execute.after\", \"tool\": \"bash\","
                          " \"args\": {\"command\": \"ls -a\"}, \"directory\": \"/w\","
                          " \"sessionID\": \"p1\"}",
                          &a, &err),
              0);
    CHECK_INT(a.kind, HARNESS_CAPTURE);
    CHECK_STR(a.capture.command, "ls -a");
    CHECK_STR(a.capture.cwd, "/w");
    CHECK_STR(a.capture.session_id, "p1");
    CHECK_STR(a.capture.agent, "plugin-agent");
    CHECK_INT(a.capture.has_exit, 0);
    harness_action_free(&a);

    CHECK_INT(harness_map(db, &row,
                          "{\"type\": \"tool.execute.after\", \"tool\": \"Bash\","
                          " \"args\": {\"command\": \"ls -a\"}}",
                          &a, &err),
              0);
    CHECK_INT(a.kind, HARNESS_IGNORE);
    harness_action_free(&a);

    CHECK_INT(
        harness_map(db, &row, "{\"type\": \"session.deleted\", \"sessionID\": \"p1\"}", &a, &err),
        0);
    CHECK_INT(a.kind, HARNESS_SESSION_END);
    CHECK_STR(a.session_id, "p1");
    harness_action_free(&a);

    CHECK_INT(harness_map(db, &row, "{\"hook_event_name\": \"PostToolUse\"}", &a, &err), -1);
    CHECK_STR(err.ptr, "plugin: the payload has no type");
    buf_free(&err);
    sqlite3_close(db);
}

static void test_exit_text(void)
{
    static const struct {
        const char *in, *prefix;
        int rc, code;
    } cases[] = {
        {"Exit code 1", "Exit code ", 0, 1},
        {"Exit code 127\ncommand not found", "Exit code ", 0, 127},
        {"Exit code 0\r\n", "Exit code ", 0, 0},
        {"Exit code -1", "Exit code ", -1, 0},
        {"Exit code 3x", "Exit code ", -1, 0},
        {"Exit code ", "Exit code ", -1, 0},
        {"Exit code 99999999999", "Exit code ", -1, 0},
        {"exit code 1", "Exit code ", -1, 0},
        {"Command timed out", "Exit code ", -1, 0},
        {NULL, "Exit code ", -1, 0},
        {"exited with 4", "exited with ", 0, 4},
        {"Exit code 4", "exited with ", -1, 0},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        int code = 0;
        CHECK_INT(harness_exit_text(cases[k].in, cases[k].prefix, &code), cases[k].rc);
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
        CHECK_INT(harness_valid_session(cases[k].id), cases[k].ok);
}

void suite_harness(void)
{
    RUN(test_table);
    RUN(test_resume_recipes);
    RUN(test_home);
    RUN(test_payloads);
    RUN(test_codex_captured);
    RUN(test_pi_captured);
    RUN(test_opencode_captured);
    RUN(test_session_end);
    RUN(test_errors);
    RUN(test_row_decides);
    RUN(test_exit_text);
    RUN(test_valid_session);
}
