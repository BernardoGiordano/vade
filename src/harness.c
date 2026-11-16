#include "harness.h"

#include "install.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

static const struct harness harnesses[] = {
    {
        .name = "claude-code",
        .label = "Claude Code",
        .agent = "claude-code",
        .event = "$.hook_event_name",
        .after = "PostToolUse",
        .failed = "PostToolUseFailure",
        .end = "SessionEnd",
        .tool = "$.tool_name",
        .shell_tool = "Bash",
        .command = "$.tool_input.command",
        .cwd = "$.cwd",
        .session = "$.session_id",

        /* A background command has not finished, and an interrupted one has no code. */
        .exit_rule = HARNESS_EXIT_EVENT_TEXT,
        .exit_from = "$.error",
        .exit_prefix = "Exit code ",
        .no_exit = {"$.tool_input.run_in_background", "$.tool_response.interrupted",
                    "$.is_interrupt"},

        .resume = {"-p", HARNESS_WORD_PROMPT, "--resume", HARNESS_WORD_SESSION, "--fork-session",
                   "--no-session-persistence", "--tools", "", "--strict-mcp-config", "--settings",
                   "{\"disableAllHooks\":true}"},
        .promises = HARNESS_PROMISES,

        .home_env = "CLAUDE_CONFIG_DIR",
        .home = ".claude",
        .hooks_file = "settings.json",
        .project_files = {".claude/settings.json", ".claude/settings.local.json"},
        .disable_key = "$.disableAllHooks",

        .install = HARNESS_MERGE_JSON,
        .binary = "claude",
        .mcp_scope = "user",

        /* .claude.json sits beside .claude itself, never inside it. */
        .mcp_file = ".claude.json",
        .mcp_home = "",
        .mcp_json_path = "$.mcpServers.vade",
    },
    {
        .name = "codex",
        .label = "Codex",
        .agent = "codex",
        .event = "$.hook_event_name",
        .after = "PostToolUse",
        .end = "SessionEnd",
        .tool = "$.tool_name",
        .shell_tool = "Bash",
        .command = "$.tool_input.command",
        .cwd = "$.cwd",
        .session = "$.session_id",

        /* PostToolUse fires on nonzero exits too, and the payload names no exit code. */
        .exit_rule = HARNESS_EXIT_NONE,

        /*
         * Tools such as web_search stay, and config.toml's MCP servers start, even with
         * mcp_servers={}. --ignore-user-config stops them, but a session on a provider
         * named in that file then cannot resume.
         */
        .resume = {"exec", "resume", "--ephemeral", "--disable", "hooks", "--disable", "shell_tool",
                   "--skip-git-repo-check", HARNESS_WORD_SESSION, HARNESS_WORD_PROMPT},
        .promises = HARNESS_NO_HOOKS | HARNESS_NO_SAVE,

        .home_env = "CODEX_HOME",
        .home = ".codex",
        .hooks_file = "hooks.json",
        .project_files = {".codex/hooks.json"},
        .trust = "/hooks",

        .install = HARNESS_MERGE_JSON,
        .binary = "codex",

        /* codex mcp add writes a [mcp_servers.<name>] table into this same file. */
        .mcp_file = "config.toml",
    },
    {
        .name = "pi",
        .label = "pi",
        .agent = "pi",
        .event = "$.type",
        .after = "tool_result",
        .end = "session_shutdown",
        .tool = "$.toolName",
        .shell_tool = "bash",
        .command = "$.input.command",

        /* These two come from the plugin, because pi's events lack them. */
        .cwd = "$.cwd",
        .session = "$.session_id",

        /* A timeout or an abort also sets the flag, and its text has no code. */
        .exit_rule = HARNESS_EXIT_FLAG_TEXT,
        .exit_flag = "$.isError",
        .exit_from = "$.content[0].text",
        .exit_prefix = "Command exited with code ",

        /*
         * --no-session starts with an empty conversation, so the fork goes to a scratch
         * directory instead. pi has no MCP of its own, and --no-extensions stops any added.
         */
        .resume = {"-p", "--fork", HARNESS_WORD_SESSION, "--session-dir", HARNESS_WORD_SCRATCH,
                   "--no-tools", "--no-extensions", HARNESS_WORD_PROMPT},
        .promises = HARNESS_PROMISES,

        .home_env = "PI_CODING_AGENT_DIR",
        .home = ".pi/agent",
        .hooks_file = "extensions/vade.ts",

        .install = HARNESS_OWN_FILE,
        .plugin = install_pi_extension,
        .binary = "pi",
        .skill_file = "skills/vade/SKILL.md",
        .skill = install_pi_skill,
    },
    {
        .name = "opencode",
        .label = "OpenCode",
        .agent = "opencode",
        .event = "$.type",
        .after = "tool.execute.after",

        /* The plugin sends this for each session that ran commands, as OpenCode lets it go. */
        .end = "dispose",
        .tool = "$.tool",
        .shell_tool = "bash",
        .command = "$.args.command",
        .session = "$.sessionID",

        /* This comes from the plugin, because OpenCode's hook lacks it. */
        .cwd = "$.cwd",

        /* A timeout or an abort leaves it null. */
        .exit_rule = HARNESS_EXIT_FIELD,
        .exit_from = "$.metadata.exit",

        /* --pure stops plugins alone, and no flag stops the rest. The fork is a new session. */
        .resume = {"run", "--pure", "-s", HARNESS_WORD_SESSION, "--fork", HARNESS_WORD_PROMPT},
        .promises = HARNESS_NO_HOOKS,

        .home_env = "OPENCODE_CONFIG_DIR",
        .home = ".config/opencode",
        .xdg_name = "opencode",
        .hooks_file = "plugins/vade.ts",

        .install = HARNESS_OWN_FILE,
        .plugin = install_opencode_plugin,
        .binary = "opencode",
        .mcp_replaces = 1,
        .mcp_file = "opencode.json",
        .mcp_json_path = "$.mcp.vade",
    },

    /* Readers. Each file, key and entry shape comes from the agent's own docs. */
    {
        .name = "claude-desktop",
        .label = "Claude Desktop",
#ifdef __APPLE__
        .home = "Library/Application Support/Claude",
#else
        .home = ".config/Claude",
        .xdg_name = "Claude",
#endif
        .mcp_file = "claude_desktop_config.json",
        .mcp_json_path = "$.mcpServers.vade",
        .mcp_restart = 1,
    },
    {
        .name = "cursor",
        .label = "Cursor",
        .home = ".cursor",
        .mcp_file = "mcp.json",
        .mcp_json_path = "$.mcpServers.vade",

        /* Its docs list type as required for a stdio server, though their examples omit it. */
        .mcp_type = "stdio",
    },
};

const struct harness *harness_at(size_t k)
{
    return k < ARRAY_LEN(harnesses) ? &harnesses[k] : NULL;
}

const struct harness *harness_named(const char *name)
{
    for (size_t k = 0; k < ARRAY_LEN(harnesses); k++)
        if (strcmp(name, harnesses[k].name) == 0)
            return &harnesses[k];
    return NULL;
}

int harness_captures(const struct harness *h)
{
    return h->hooks_file != NULL;
}

const struct harness *harness_hooked(const char *name)
{
    const struct harness *h = harness_named(name);
    return h && harness_captures(h) ? h : NULL;
}

static int resolve_home(const struct harness *h, const char *suffix, struct buf *out)
{
    const char *dir = h->home_env ? getenv(h->home_env) : NULL, *home = getenv("HOME");
    const char *xdg = h->xdg_name ? getenv("XDG_CONFIG_HOME") : NULL;
    if (dir && *dir)
        buf_puts(out, dir);
    else if (xdg && *xdg)
        buf_printf(out, "%s/%s", xdg, h->xdg_name);
    else if (home && *home && *suffix)
        buf_printf(out, "%s/%s", home, suffix);
    else if (home && *home)
        buf_puts(out, home);
    else
        return -1;
    return 0;
}

int harness_home(const struct harness *h, struct buf *out)
{
    return resolve_home(h, h->home, out);
}

int harness_mcp_home(const struct harness *h, struct buf *out)
{
    return resolve_home(h, h->mcp_home ? h->mcp_home : h->home, out);
}

void harness_home_unset(const struct harness *h, struct buf *out)
{
    if (h->home_env)
        buf_printf(out, "neither %s nor HOME is set", h->home_env);
    else
        buf_puts(out, "HOME is not set");
}

void harness_action_free(struct harness_action *a)
{
    capture_free(&a->capture);
    free(a->session_id);
    free(a->cwd);
    memset(a, 0, sizeof *a);
}

/* The mapping -------------------------------------------------------------- */

/* The JSON type and value at path ?2 of the payload ?1. No row when ?1 is not JSON. */
static const char field_sql[] =
    "SELECT json_type(?1, ?2), json_extract(?1, ?2) WHERE json_valid(?1)";

/* The capture contract, from the row's sources and the exit code worked out from them. */
static const char contract_sql[] =
    "SELECT json_object('command', json_extract(?1, ?2), 'cwd', json_extract(?1, ?3),"
    " 'session_id', json_extract(?1, ?4), 'agent', ?5, 'exit_code', ?6)";

static const char *col(sqlite3_stmt *st, int i)
{
    return (const char *)sqlite3_column_text(st, i);
}

static int is(const char *s, const char *want)
{
    return s && want && strcmp(s, want) == 0;
}

/* The recipe --------------------------------------------------------------- */

int harness_resumes(const struct harness *h)
{
    return (h->promises & HARNESS_PROMISES) == HARNESS_PROMISES;
}

void harness_unkept(const struct harness *h, struct buf *out)
{
    static const struct {
        enum harness_promise promise;
        const char *can;
    } words[] = {
        {HARNESS_NO_TOOLS, "run tools"},
        {HARNESS_NO_HOOKS, "run hooks"},
        {HARNESS_NO_MCP, "start MCP servers"},
        {HARNESS_NO_SAVE, "save a session"},
    };
    size_t left = 0;
    for (size_t k = 0; k < ARRAY_LEN(words); k++)
        left += !(h->promises & words[k].promise);
    for (size_t k = 0; k < ARRAY_LEN(words); k++) {
        if (h->promises & words[k].promise)
            continue;
        left--;
        buf_printf(out, "%s%s", words[k].can, left > 1 ? ", " : left == 1 ? " and " : "");
    }
}

void harness_resume_argv(const struct harness *h, const char *binary, const char *prompt,
                         const char *session, const char *scratch, const char **argv)
{
    size_t n = 0;
    argv[n++] = binary;
    for (size_t k = 0; k < HARNESS_RESUME_WORDS && h->resume[k]; k++) {
        const char *word = h->resume[k];
        argv[n++] = is(word, HARNESS_WORD_PROMPT)    ? prompt
                    : is(word, HARNESS_WORD_SESSION) ? session
                    : is(word, HARNESS_WORD_SCRATCH) ? scratch
                                                     : word;
    }
    argv[n] = NULL;
}

/* Move st onto the value at path and return its text, or NULL when there is none. */
static const char *field(sqlite3_stmt *st, const char *path)
{
    sqlite3_reset(st);
    sqlite3_bind_text(st, 2, path, -1, SQLITE_STATIC);
    return sqlite3_step(st) == SQLITE_ROW ? col(st, 1) : NULL;
}

int harness_exit_text(const char *text, const char *prefix, int *code)
{
    size_t n = strlen(prefix);
    if (!text || strncmp(text, prefix, n) != 0)
        return -1;
    const char *p = text + n;
    if (!isdigit((unsigned char)*p))
        return -1;
    char *end;
    errno = 0;
    long v = strtol(p, &end, 10);
    if (errno != 0 || v > INT_MAX || (*end && *end != '\n' && *end != '\r'))
        return -1;
    *code = (int)v;
    return 0;
}

int harness_valid_session(const char *id)
{
    size_t n = strspn(id, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-");
    return n > 0 && n <= 128 && !id[n] && id[0] != '-';
}

/* The last line of text that holds anything. */
static const char *last_line(const char *text)
{
    size_t n = strlen(text);
    while (n && text[n - 1] == '\n')
        n--;
    while (n && text[n - 1] != '\n')
        n--;
    return text + n;
}

/* Whether the payload gives the captured command's exit code, under the row's rule. */
static int exit_code(sqlite3_stmt *st, const struct harness *h, int failed, int *code)
{
    for (size_t k = 0; k < HARNESS_NO_EXIT && h->no_exit[k]; k++) {
        field(st, h->no_exit[k]);
        if (sqlite3_column_int(st, 1))
            return 0;
    }
    switch (h->exit_rule) {
    case HARNESS_EXIT_EVENT_TEXT:
        if (!failed)
            return 1;
        field(st, h->exit_from);
        return is(col(st, 0), "text") && harness_exit_text(col(st, 1), h->exit_prefix, code) == 0;
    case HARNESS_EXIT_FLAG_TEXT:
        field(st, h->exit_flag);
        if (is(col(st, 0), "false"))
            return 1;
        if (!is(col(st, 0), "true"))
            return 0;
        field(st, h->exit_from);
        return is(col(st, 0), "text") &&
               harness_exit_text(last_line(col(st, 1)), h->exit_prefix, code) == 0;
    case HARNESS_EXIT_FIELD: {
        field(st, h->exit_from);
        sqlite3_int64 v = sqlite3_column_int64(st, 1);
        if (!is(col(st, 0), "integer") || v < 0 || v > INT_MAX)
            return 0;
        *code = (int)v;
        return 1;
    }
    case HARNESS_EXIT_NONE:
        break;
    }
    return 0;
}

static int map_capture(sqlite3 *db, sqlite3_stmt *fields, const struct harness *h,
                       const char *payload, int failed, struct capture *c, struct buf *err)
{
    int code = 0, has_exit = exit_code(fields, h, failed, &code);
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, contract_sql, -1, &st, NULL) != SQLITE_OK) {
        buf_printf(err, "%s: %s", h->name, sqlite3_errmsg(db));
        return -1;
    }
    sqlite3_bind_text(st, 1, payload, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, h->command, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 3, h->cwd, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 4, h->session, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 5, h->agent, -1, SQLITE_STATIC);
    if (has_exit)
        sqlite3_bind_int(st, 6, code);
    int rc = -1;
    if (sqlite3_step(st) == SQLITE_ROW)
        rc = capture_parse_json(db, col(st, 0), c, err);
    else
        buf_printf(err, "%s: %s", h->name, sqlite3_errmsg(db));
    sqlite3_finalize(st);
    return rc;
}

static int map_session_end(sqlite3_stmt *fields, const struct harness *h, struct harness_action *a,
                           struct buf *err)
{
    const char *id = field(fields, h->session);
    if (!is(col(fields, 0), "text") || !harness_valid_session(id)) {
        buf_printf(err, "%s: %s carries no usable session_id", h->name, h->end);
        return -1;
    }
    a->session_id = xstrdup(id);
    const char *cwd = field(fields, h->cwd);
    a->cwd = is(col(fields, 0), "text") ? xstrdup(cwd) : NULL;
    a->kind = HARNESS_SESSION_END;
    return 0;
}

static int map_event(sqlite3 *db, sqlite3_stmt *fields, const struct harness *h,
                     const char *payload, struct harness_action *a, struct buf *err)
{
    const char *event = field(fields, h->event);
    if (!event) {
        buf_printf(err, "%s: the payload has no %s", h->name, h->event + strlen("$."));
        return -1;
    }
    int end = is(event, h->end), after = is(event, h->after), failed = is(event, h->failed);
    if (end)
        return map_session_end(fields, h, a, err);
    if (!(after || failed) || !is(field(fields, h->tool), h->shell_tool))
        return 0;
    int rc = map_capture(db, fields, h, payload, failed, &a->capture, err);
    a->kind = rc == 0 ? HARNESS_CAPTURE : HARNESS_IGNORE;
    return rc;
}

int harness_map(sqlite3 *db, const struct harness *h, const char *payload, struct harness_action *a,
                struct buf *err)
{
    sqlite3_stmt *st = NULL;
    memset(a, 0, sizeof *a);
    if (sqlite3_prepare_v2(db, field_sql, -1, &st, NULL) != SQLITE_OK) {
        buf_printf(err, "%s: %s", h->name, sqlite3_errmsg(db));
        return -1;
    }
    sqlite3_bind_text(st, 1, payload, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, "$", -1, SQLITE_STATIC);
    int rc = -1;
    if (sqlite3_step(st) != SQLITE_ROW)
        buf_printf(err, "%s: the payload is not valid JSON", h->name);
    else if (!is(col(st, 0), "object"))
        buf_printf(err, "%s: the payload must be a JSON object", h->name);
    else
        rc = map_event(db, st, h, payload, a, err);
    sqlite3_finalize(st);
    if (rc != 0)
        harness_action_free(a);
    return rc;
}
