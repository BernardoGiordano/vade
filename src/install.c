#include "install.h"

#include "config.h"
#include "harness.h"
#include "lex.h"
#include "proc.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <regex.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define FILE_MAX      (16u << 20)
#define STATUS_WORD   6
#define MCP_TIMEOUT_S 60

/* The binary, mcp and its verb, --scope and a scope, vade, then -- vade's path mcp for add,
   and the NULL after them. */
#define MCP_ARGV_MAX (3 + 2 + 1 + 3 + 1)

/* A matcher is a tool name or a few joined by |. One longer than this is no tool's. */
#define MATCHER_MAX 256

/* A file of vade's own says so, and a plugin names vade on this line. */
#define OWN_MARK    "written by vade setup"
#define OWN_PROGRAM "\nconst vade = "

static const char *col(sqlite3_stmt *st, int i)
{
    return (const char *)sqlite3_column_text(st, i);
}

/* Text ---------------------------------------------------------------------- */

/*
 * zsh hands preexec the line as typed; precmd sends it with its exit status.
 * A line that starts with a space is left out, as HIST_IGNORE_SPACE would.
 */
static const char zsh_init[] =
    "# vade: log the commands typed at this shell. Load with: eval \"$(vade shell-init zsh)\"\n"
    "if [[ -z ${_vade_shell_init-} ]]; then\n"
    "  typeset -g _vade_shell_init=1 _vade_cmd= _vade_cwd=\n"
    "  _vade_preexec() {\n"
    "    [[ $1 == ' '* ]] && return\n"
    "    _vade_cmd=$1\n"
    "    _vade_cwd=$PWD\n"
    "  }\n"
    "  _vade_precmd() {\n"
    "    local rc=$?\n"
    "    if [[ -n $_vade_cmd ]]; then\n"
    "      @VADE@ hook shell --exit-code $rc --cwd \"$_vade_cwd\" <<<\"$_vade_cmd\" 2>/dev/null\n"
    "      _vade_cmd=\n"
    "    fi\n"
    "    return $rc\n"
    "  }\n"
    "  autoload -Uz add-zsh-hook\n"
    "  add-zsh-hook preexec _vade_preexec\n"
    "  precmd_functions=(_vade_precmd $precmd_functions)\n"
    "fi\n";

/*
 * bash has no preexec, so PROMPT_COMMAND reads the newest history entry and
 * sends it when its number changed. The working directory is the one shown
 * at the previous prompt, where the command started.
 */
static const char bash_init[] =
    "# vade: log the commands typed at this shell. Load with: eval \"$(vade shell-init bash)\"\n"
    "if [[ -z ${_vade_shell_init-} ]]; then\n"
    "  _vade_shell_init=1\n"
    "  _vade_re='^[[:space:]]*([0-9]+)[*]?[[:space:]]+(.*)$'\n"
    "  _vade_hist=$(HISTTIMEFORMAT= builtin history 1)\n"
    "  [[ $_vade_hist =~ $_vade_re ]] && _vade_hist=${BASH_REMATCH[1]}\n"
    "  _vade_cwd=$PWD\n"
    "  __vade_prompt() {\n"
    "    local rc=$? entry\n"
    "    entry=$(HISTTIMEFORMAT= builtin history 1)\n"
    "    if [[ $entry =~ $_vade_re && ${BASH_REMATCH[1]} != \"$_vade_hist\" ]]; then\n"
    "      _vade_hist=${BASH_REMATCH[1]}\n"
    "      @VADE@ hook shell --exit-code \"$rc\" --cwd \"$_vade_cwd\" <<<\"${BASH_REMATCH[2]}\" "
    "2>/dev/null\n"
    "    fi\n"
    "    _vade_cwd=$PWD\n"
    "    return $rc\n"
    "  }\n"
    "  PROMPT_COMMAND=\"__vade_prompt${PROMPT_COMMAND:+;$PROMPT_COMMAND}\"\n"
    "fi\n";

/*
 * pi loads this file and passes each event on as it stands, with the two fields
 * the event lacks. The row in harness.c maps the rest, so tests can see it.
 */
const char install_pi_extension[] =
    "// vade: written by vade setup pi, which rewrites this file.\n"
    "import { spawn } from \"node:child_process\";\n"
    "import type { ExtensionAPI } from \"@earendil-works/pi-coding-agent\";\n"
    "\n"
    "const vade = @VADE@;\n"
    "\n"
    "// vade hook exits at once, and a vade that cannot run never disturbs pi.\n"
    "function send(event: object, ctx: { cwd: string; sessionManager: { getSessionId(): string } "
    "}) {\n"
    "  return new Promise<void>((done) => {\n"
    "    const hook = spawn(vade, [\"hook\", \"pi\"], { stdio: [\"pipe\", \"ignore\", \"ignore\"] "
    "});\n"
    "    hook.on(\"error\", () => done());\n"
    "    hook.on(\"close\", () => done());\n"
    "    hook.stdin.on(\"error\", () => {});\n"
    "    hook.stdin.end(\n"
    "      JSON.stringify({ ...event, cwd: ctx.cwd, session_id: ctx.sessionManager.getSessionId() "
    "}),\n"
    "    );\n"
    "  });\n"
    "}\n"
    "\n"
    "export default function (pi: ExtensionAPI) {\n"
    "  pi.on(\"tool_result\", async (event, ctx) => {\n"
    "    if (event.toolName === \"bash\") await send(event, ctx);\n"
    "  });\n"
    "\n"
    "  // A reload keeps the session going.\n"
    "  pi.on(\"session_shutdown\", async (event, ctx) => {\n"
    "    if (event.reason !== \"reload\") await send(event, ctx);\n"
    "  });\n"
    "}\n";

const char install_pi_skill[] =
    "---\n"
    "name: vade\n"
    "description: The user's own handbook of shell operations, one entry per operation, with the "
    "commands that fit, what their flags do and what goes wrong. Use it before running a command "
    "the user may have run before, or when asked how they do something in a shell.\n"
    "---\n"
    "\n"
    "<!-- vade: written by vade setup pi, which rewrites this file. -->\n"
    "\n"
    "# vade\n"
    "\n"
    "Look something up by a shell command, a signature, an entry id or a phrase:\n"
    "\n"
    "```bash\n"
    "@VADE@ -- git merge --no-ff main\n"
    "@VADE@ -- git:merge:--no-ff\n"
    "@VADE@ -- git/merge-branch\n"
    "@VADE@ -- merge two branches\n"
    "```\n"
    "\n"
    "It prints the part of the entry the query asks about: the commands that fit, what their\n"
    "flags do and the gotchas. When several entries match it lists their ids, so look one up by\n"
    "id to read it. To read every section of an entry:\n"
    "\n"
    "```bash\n"
    "@VADE@ --full git/merge-branch\n"
    "```\n"
    "\n"
    "To list the entries, all of them or those that involve one tool:\n"
    "\n"
    "```bash\n"
    "@VADE@ list\n"
    "@VADE@ list git\n"
    "```\n"
    "\n"
    "These commands only read. vade logs the commands you run by itself, so there is nothing to\n"
    "record.\n";

/*
 * OpenCode loads this file and passes on what the row in harness.c maps, leaving out the
 * command's output. It names no session end: session.idle fires after each prompt, and
 * session.deleted only when a person deletes a session. The plugin's dispose hook fires when
 * OpenCode exits, so that ends the sessions that ran commands in this process.
 */
const char install_opencode_plugin[] =
    "// vade: written by vade setup opencode, which rewrites this file.\n"
    "import { spawn } from \"node:child_process\";\n"
    "import { resolve } from \"node:path\";\n"
    "import type { PluginModule } from \"@opencode-ai/plugin\";\n"
    "\n"
    "const vade = @VADE@;\n"
    "\n"
    "// vade hook exits at once, and a vade that cannot run never disturbs OpenCode.\n"
    "function send(payload: object) {\n"
    "  return new Promise<void>((done) => {\n"
    "    const hook = spawn(vade, [\"hook\", \"opencode\"], { stdio: [\"pipe\", \"ignore\", "
    "\"ignore\"] });\n"
    "    hook.on(\"error\", () => done());\n"
    "    hook.on(\"close\", () => done());\n"
    "    hook.stdin.on(\"error\", () => {});\n"
    "    hook.stdin.end(JSON.stringify(payload));\n"
    "  });\n"
    "}\n"
    "\n"
    "export default {\n"
    "  id: \"vade\",\n"
    "  server: async ({ directory }) => {\n"
    "    const sessions = new Set<string>();\n"
    "    return {\n"
    "      \"tool.execute.after\": async (input, output) => {\n"
    "        if (input.tool !== \"bash\") return;\n"
    "        sessions.add(input.sessionID);\n"
    "        await send({\n"
    "          type: \"tool.execute.after\",\n"
    "          ...input,\n"
    "          metadata: { exit: output.metadata?.exit },\n"
    "          cwd: resolve(directory, input.args.workdir ?? \"\"),\n"
    "        });\n"
    "      },\n"
    "\n"
    "      dispose: async () => {\n"
    "        const ended = [...sessions];\n"
    "        sessions.clear();\n"
    "        await Promise.all(\n"
    "          ended.map((sessionID) => send({ type: \"dispose\", sessionID, cwd: directory })),\n"
    "        );\n"
    "      },\n"
    "    };\n"
    "  },\n"
    "} satisfies PluginModule;\n";

int install_shell_init(const char *shell, const char *vade, struct buf *out)
{
    const char *text = strcmp(shell, "zsh") == 0    ? zsh_init
                       : strcmp(shell, "bash") == 0 ? bash_init
                                                    : NULL;
    if (!text)
        return -1;
    struct buf q = BUF_INIT;
    shell_quote(vade, &q);
    buf_replace(text, "@VADE@", q.ptr, out);
    buf_free(&q);
    return 0;
}

void install_shell_digest(const char *vade, struct buf *out)
{
    struct buf q = BUF_INIT;
    shell_quote(vade, &q);
    buf_printf(out, "if [ -t 1 ]; then %s digest --once 2>/dev/null; fi\n", q.ptr);
    buf_free(&q);
}

/* Reading hooks ------------------------------------------------------------- */

const char *install_event_name(const struct harness *h, enum install_event ev)
{
    return ev == INSTALL_AFTER ? h->after : ev == INSTALL_FAILED ? h->failed : h->end;
}

static int event_index(const struct harness *h, const char *name)
{
    for (int k = 0; k < INSTALL_EVENTS; k++) {
        const char *ev = install_event_name(h, (enum install_event)k);
        if (name && ev && strcmp(name, ev) == 0)
            return k;
    }
    return -1;
}

/* Every hook, with its event, its group's matcher and its path. */
static const char hooks_sql[] =
    "SELECT e.key, json_type(?1, g.fullkey || '.matcher'),"
    " json_extract(?1, g.fullkey || '.matcher'), json_extract(?1, h.fullkey || '.type'),"
    " json_type(?1, h.fullkey || '.command'), json_extract(?1, h.fullkey || '.command'),"
    " h.fullkey"
    " FROM json_each(?1, '$.hooks') AS e, json_each(?1, e.fullkey) AS g,"
    " json_each(?1, g.fullkey || '.hooks') AS h";

/* The types of the settings and of the object at ?2. No row when the text is not JSON. */
static const char shape_sql[] = "SELECT json_type(?1), json_type(?1, ?2) WHERE json_valid(?1)";

static const char type_sql[] = "SELECT json_type(?1, ?2)";

static int is_assignment(const char *w)
{
    size_t n = strspn(w, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_");
    return n > 0 && w[n] == '=' && !isdigit((unsigned char)w[0]);
}

/*
 * The program that a "<vade> hook <harness>" command runs, past any leading
 * assignments, and where it sits in cmd. Returns -1 when cmd is some other command.
 */
static int vade_hook_program(const char *cmd, const char *harness, struct install_hook *h,
                             int *expands)
{
    struct lexed lx;
    const struct tok *w[3];
    size_t n = 0;
    lex(cmd, strlen(cmd), &lx);
    for (size_t k = 0; k < lx.len && n < 3 && lx.toks[k].kind == TOK_WORD; k++)
        if (n > 0 || !is_assignment(lx.toks[k].text))
            w[n++] = &lx.toks[k];
    int rc = n == 3 && strcmp(w[1]->text, "hook") == 0 && strcmp(w[2]->text, harness) == 0 ? 0 : -1;
    if (rc == 0) {
        h->program = xstrdup(w[0]->text);
        h->start = w[0]->start;
        h->end = w[0]->end;
        *expands = w[0]->expands;
    }
    lex_free(&lx);
    return rc;
}

static enum install_runs program_runs(const char *prog, int expands, const char *vade,
                                      struct buf *path)
{
    if (expands) {
        buf_puts(path, prog);
        return INSTALL_RUNS_UNKNOWN;
    }
    self_path(prog, path);
    if (access(path->ptr, X_OK) != 0)
        return INSTALL_RUNS_MISSING;
    return same_file(path->ptr, vade) ? INSTALL_RUNS_THIS : INSTALL_RUNS_OTHER;
}

/* A group's matcher selects the tool. type is the matcher's JSON type, NULL when absent. */
static int matches_tool(const char *type, const char *m, const char *tool)
{
    if (!type || strcmp(type, "null") == 0)
        return 1;
    if (strcmp(type, "text") != 0)
        return 0;
    if (!*m || strcmp(m, "*") == 0)
        return 1;

    /* The file may come with a cloned repository. Nested bounds such as ((a{1,99}){1,99}){1,99}
       take regcomp seconds and gigabytes, and no tool name needs a bound. */
    if (strlen(m) > MATCHER_MAX || strchr(m, '{'))
        return 0;
    struct buf re = BUF_INIT;
    regex_t rx;
    int hit = 0;
    buf_printf(&re, "^(%s)$", m);
    if (regcomp(&rx, re.ptr, REG_EXTENDED | REG_NOSUB) == 0) {
        hit = regexec(&rx, tool, 0, NULL, 0) == 0;
        regfree(&rx);
    }
    buf_free(&re);
    return hit;
}

void install_hooks_free(struct install_hooks *hs)
{
    for (size_t k = 0; k < hs->n; k++) {
        free(hs->v[k].at);
        free(hs->v[k].command);
        free(hs->v[k].matcher);
        free(hs->v[k].program);
        free(hs->v[k].resolved);
    }
    free(hs->v);
    memset(hs, 0, sizeof *hs);
}

/* Line and column of the first syntax error in text. Returns -1 when it cannot be placed. */
static int json_error(sqlite3 *db, const char *text, long long *line, long long *column)
{
    sqlite3_stmt *st = NULL;
    long long pos = 0; /* characters from 1; 0 when SQLite cannot say */
    if (sqlite3_prepare_v2(db, "SELECT json_error_position(?1)", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, text, -1, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW)
            pos = sqlite3_column_int64(st, 0);
    }
    sqlite3_finalize(st);

    /*
     * SQLite lets a string run across lines, and JSON does not. A line cut short
     * as it was copied leaves its string open at the newline, so that is the error.
     */
    const unsigned char *s = (const unsigned char *)text, *open = NULL;
    int in = 0;
    for (const unsigned char *p = s; *p && !open; p++) {
        if (in && *p == '\\' && p[1])
            p++;
        else if (*p == '"')
            in = !in;
        else if (in && *p < 0x20)
            open = p;
    }

    *line = 1;
    *column = 1;
    long long at = 1;
    for (const unsigned char *p = s; *p; p++) {
        if ((*p & 0xC0) == 0x80)
            continue;
        if (p == open || at == pos)
            return 0;
        if (*p == '\n') {
            ++*line;
            *column = 1;
        } else {
            ++*column;
        }
        at++;
    }
    return at == pos ? 0 : -1;
}

/*
 * Text the harness cannot read: 1 when it is not JSON, and 2 when it is not an
 * object or the key at path is there and not an object. why says how.
 */
static int json_shape(sqlite3 *db, const char *text, const char *path, struct buf *why)
{
    sqlite3_stmt *st = NULL;
    char *type = NULL, *hooks = NULL;
    int found = 0;
    if (sqlite3_prepare_v2(db, shape_sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, text, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 2, path, -1, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW) {
            found = 1;
            type = xstrdup(col(st, 0));
            hooks = col(st, 1) ? xstrdup(col(st, 1)) : NULL;
        }
    }
    sqlite3_finalize(st);

    long long line, column;
    int rc = found ? 2 : 1;
    if (!found && json_error(db, text, &line, &column) == 0)
        buf_printf(why, "is not valid JSON at line %lld, column %lld", line, column);
    else if (!found)
        buf_puts(why, "is not valid JSON, which allows no comments or trailing commas");
    else if (strcmp(type, "object") != 0)
        buf_puts(why, "holds JSON but not an object");
    else if (hooks && strcmp(hooks, "object") != 0)
        buf_printf(why, "has a %s key that is not an object", path + strlen("$."));
    else
        rc = 0;
    free(type);
    free(hooks);
    return rc;
}

/* Each event of the row is an array, or absent. */
static int json_events(sqlite3 *db, const struct harness *h, const char *text, struct buf *why)
{
    sqlite3_stmt *st = NULL;
    struct buf at = BUF_INIT;
    int rc = sqlite3_prepare_v2(db, type_sql, -1, &st, NULL) == SQLITE_OK ? 0 : -1;
    for (int ev = 0; rc == 0 && ev < INSTALL_EVENTS; ev++) {
        const char *name = install_event_name(h, (enum install_event)ev);
        if (!name)
            continue;
        buf_reset(&at);
        buf_printf(&at, "$.hooks.%s", name);
        sqlite3_reset(st);
        sqlite3_bind_text(st, 1, text, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 2, at.ptr, -1, SQLITE_STATIC);
        if (sqlite3_step(st) != SQLITE_ROW) {
            rc = -1;
        } else if (col(st, 0) && strcmp(col(st, 0), "array") != 0) {
            buf_printf(why, "has a hooks.%s key that is not an array", name);
            rc = 2;
        }
    }
    if (rc < 0)
        buf_printf(why, "sqlite: %s", sqlite3_errmsg(db));
    sqlite3_finalize(st);
    buf_free(&at);
    return rc;
}

/* The row's off switch is on. */
static int json_disabled(sqlite3 *db, const struct harness *h, const char *text)
{
    sqlite3_stmt *st = NULL;
    int on = 0;
    if (h->disable_key && sqlite3_prepare_v2(db, type_sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, text, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 2, h->disable_key, -1, SQLITE_STATIC);
        on = sqlite3_step(st) == SQLITE_ROW && col(st, 0) && strcmp(col(st, 0), "true") == 0;
    }
    sqlite3_finalize(st);
    return on;
}

static int read_merged(sqlite3 *db, const struct harness *harness, const char *text,
                       const char *vade, struct install_hooks *hs, struct buf *why)
{
    int shape = json_shape(db, text, "$.hooks", why);
    if (shape == 0)
        shape = json_events(db, harness, text, why);
    if (shape != 0)
        return shape;
    hs->disabled = json_disabled(db, harness, text);

    sqlite3_stmt *st = NULL;
    int rc = sqlite3_prepare_v2(db, hooks_sql, -1, &st, NULL);
    if (rc == SQLITE_OK)
        sqlite3_bind_text(st, 1, text, -1, SQLITE_STATIC);
    while (rc == SQLITE_OK && (rc = sqlite3_step(st)) == SQLITE_ROW) {
        rc = SQLITE_OK;
        const char *type = col(st, 3), *ctype = col(st, 4), *cmd = col(st, 5);
        struct install_hook h;
        int ev = event_index(harness, col(st, 0)), expands = 0;
        memset(&h, 0, sizeof h);
        if (!type)
            continue;
        if (ev < 0 || strcmp(type, "command") != 0 || !ctype || strcmp(ctype, "text") != 0 ||
            vade_hook_program(cmd, harness->name, &h, &expands) != 0) {
            hs->others++;
            continue;
        }
        struct buf path = BUF_INIT;
        h.event = (enum install_event)ev;
        h.on_shell = ev == INSTALL_END || matches_tool(col(st, 1), col(st, 2), harness->shell_tool);
        h.at = xstrdup(col(st, 6));
        h.command = xstrdup(cmd);
        h.matcher = xstrdup(col(st, 2) ? col(st, 2) : col(st, 1) ? col(st, 1) : "");
        h.runs = program_runs(h.program, expands, vade, &path);
        h.resolved = buf_detach(&path);
        VEC_PUSH(hs->v, hs->n, hs->cap, h);
    }
    if (rc != SQLITE_DONE)
        buf_printf(why, "sqlite: %s", sqlite3_errmsg(db));
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? 0 : -1;
}

/* The program a plugin names on its own line, or NULL when vade did not write the text. */
static char *owned_program(sqlite3 *db, const char *text)
{
    const char *at = strstr(text, OWN_MARK) ? strstr(text, OWN_PROGRAM) : NULL;
    if (!at)
        return NULL;
    at += strlen(OWN_PROGRAM);
    size_t n = strcspn(at, "\n");
    n -= n && at[n - 1] == ';';

    sqlite3_stmt *st = NULL;
    char *program = NULL;
    if (sqlite3_prepare_v2(db,
                           "SELECT CASE WHEN json_valid(?1) AND json_type(?1) = 'text'"
                           " THEN json_extract(?1, '$') END",
                           -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, at, (int)n, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW && col(st, 0))
            program = xstrdup(col(st, 0));
    }
    sqlite3_finalize(st);
    return program;
}

/* The plugin that row h keeps in its file, naming the program at path program. */
static int owned_text(sqlite3 *db, const struct harness *h, const char *program, struct buf *out,
                      struct buf *err)
{
    sqlite3_stmt *st = NULL;
    int rc = -1;
    if (sqlite3_prepare_v2(db, "SELECT json_quote(?1)", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, program, -1, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW) {
            buf_replace(h->plugin, "@VADE@", col(st, 0), out);
            rc = 0;
        }
    }
    if (rc != 0)
        buf_printf(err, "sqlite: %s", sqlite3_errmsg(db));
    sqlite3_finalize(st);
    return rc;
}

/* A plugin of vade's own hooks every event of its row, through the program it names. */
static int read_owned(sqlite3 *db, const struct harness *h, const char *text, const char *vade,
                      struct install_hooks *hs, struct buf *why)
{
    char *program = owned_program(db, text);
    struct buf want = BUF_INIT;
    if (!program) {
        hs->others = 1;
        return 0;
    }
    int rc = owned_text(db, h, program, &want, why);
    hs->stale = rc == 0 && strcmp(text, want.ptr) != 0;
    for (int ev = 0; rc == 0 && ev < INSTALL_EVENTS; ev++) {
        if (!install_event_name(h, (enum install_event)ev))
            continue;
        struct install_hook hook;
        struct buf path = BUF_INIT;
        memset(&hook, 0, sizeof hook);
        hook.event = (enum install_event)ev;
        hook.on_shell = 1;
        hook.at = xstrdup("");
        hook.command = xstrdup("");
        hook.matcher = xstrdup("");
        hook.program = xstrdup(program);
        hook.runs = program_runs(program, 0, vade, &path);
        hook.resolved = buf_detach(&path);
        VEC_PUSH(hs->v, hs->n, hs->cap, hook);
    }
    free(program);
    buf_free(&want);
    return rc;
}

int install_read(sqlite3 *db, const struct harness *h, const char *text, const char *vade,
                 struct install_hooks *hs, struct buf *why)
{
    memset(hs, 0, sizeof *hs);
    int rc = h->install == HARNESS_OWN_FILE ? read_owned(db, h, text, vade, hs, why)
                                            : read_merged(db, h, text, vade, hs, why);
    if (rc != 0)
        install_hooks_free(hs);
    return rc;
}

/* Planning hooks ------------------------------------------------------------ */

static const char merge_set_sql[] = "SELECT json_set(?1, ?2, ?3)";

/* Append a group running ?3 to the event array at ?2, which may not exist yet. ?4 is the tool. */
#define MERGE_HOOKS "'hooks', json_array(json_object('type', 'command', 'command', ?3))"
#define MERGE_APPEND(group)                                                                        \
    "SELECT CASE WHEN json_type(?1, ?2) IS NULL THEN json_set(?1, ?2, json_array(" group "))"      \
    " ELSE json_insert(?1, ?2 || '[#]', " group ") END"

static const char merge_add_tool_sql[] =
    MERGE_APPEND("json_object('matcher', ?4, " MERGE_HOOKS ")");
static const char merge_add_end_sql[] = MERGE_APPEND("json_object(" MERGE_HOOKS ")");

/* Run sql on doc, a, b and tool, and replace doc with what it gives. */
static int merge_apply(sqlite3 *db, const char *sql, struct buf *doc, const char *a, const char *b,
                       const char *tool, struct buf *err)
{
    sqlite3_stmt *st = NULL;
    int rc = -1;
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, doc->ptr, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, a, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 3, b, -1, SQLITE_STATIC);
        if (tool)
            sqlite3_bind_text(st, 4, tool, -1, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW && col(st, 0)) {
            buf_reset(doc);
            buf_puts(doc, col(st, 0));
            rc = 0;
        }
    }
    if (rc != 0)
        buf_printf(err, "sqlite: %s", sqlite3_errmsg(db));
    sqlite3_finalize(st);
    return rc;
}

static void indent(struct buf *out, int depth)
{
    buf_putc(out, '\n');
    for (int k = 0; k < depth; k++)
        buf_puts(out, "  ");
}

/*
 * JSON laid out as Claude Code writes its settings. Each level indents two
 * spaces, and an empty {} or [] stays on one line.
 */
static void json_layout(const char *s, struct buf *out)
{
    int depth = 0;
    for (const char *p = s; *p; p++) {
        switch (*p) {
        case '"':
            buf_putc(out, *p);
            for (p++; *p && *p != '"'; p++) {
                if (*p == '\\' && p[1])
                    buf_putc(out, *p++);
                buf_putc(out, *p);
            }
            if (*p)
                buf_putc(out, *p);
            else
                p--;
            break;
        case '{':
        case '[':
            buf_putc(out, *p);
            if (p[1] == (*p == '{' ? '}' : ']'))
                buf_putc(out, *++p);
            else
                indent(out, ++depth);
            break;
        case '}':
        case ']':
            indent(out, --depth);
            buf_putc(out, *p);
            break;
        case ',':
            buf_putc(out, ',');
            indent(out, depth);
            break;
        case ':':
            buf_puts(out, ": ");
            break;
        case ' ':
        case '\t':
        case '\n':
        case '\r':
            break;
        default:
            buf_putc(out, *p);
        }
    }
    buf_putc(out, '\n');
}

void install_plan_free(struct install_plan *plan)
{
    for (int ev = 0; ev < INSTALL_EVENTS; ev++)
        free(plan->runs[ev]);
    free(plan->vade);
    free(plan->text);
    free(plan->path);
    free(plan->old);
    free(plan->skill_path);
    free(plan->skill_text);
    free(plan->binary);
    free(plan->remove);
    free(plan->add);
    free(plan->note);
    install_server_free(&plan->server);
    free(plan->mcp_path);
    free(plan->mcp_old);
    free(plan->mcp_text);
    memset(plan, 0, sizeof *plan);
}

static int plan_merged(sqlite3 *db, const struct harness *h, const char *current, const char *vade,
                       struct install_plan *plan, struct buf *err)
{
    struct install_hooks hs;
    struct buf doc = BUF_INIT, cmd = BUF_INIT, quoted = BUF_INIT, at = BUF_INIT;
    buf_puts(&doc, current ? current : "{}");
    if (install_read(db, h, doc.ptr, vade, &hs, err) != 0) {
        buf_free(&doc);
        return -1;
    }
    plan->others = hs.others;
    shell_quote(vade, &quoted);

    int rc = 0, changed = 0;
    for (enum install_event ev = INSTALL_AFTER; rc == 0 && ev < INSTALL_EVENTS; ev++) {
        const char *name = install_event_name(h, ev);
        if (!name)
            continue;
        const struct install_hook *keep = NULL;
        for (size_t k = 0; k < hs.n && !keep; k++)
            if (hs.v[k].event == ev && hs.v[k].on_shell &&
                (hs.v[k].runs == INSTALL_RUNS_THIS || hs.v[k].runs == INSTALL_RUNS_UNKNOWN))
                keep = &hs.v[k];
        if (keep) {
            plan->step[ev] = INSTALL_KEEP;
            plan->runs[ev] = xstrdup(keep->program);
            continue;
        }

        /* Point every hook on the shell tool that runs some other program at this vade. */
        plan->step[ev] = INSTALL_ADD;
        for (size_t k = 0; rc == 0 && k < hs.n; k++) {
            const struct install_hook *hook = &hs.v[k];
            if (hook->event != ev || !hook->on_shell)
                continue;
            buf_reset(&cmd);
            buf_reset(&at);
            buf_put(&cmd, hook->command, hook->start);
            buf_puts(&cmd, quoted.ptr);
            buf_puts(&cmd, hook->command + hook->end);
            buf_printf(&at, "%s.command", hook->at);
            rc = merge_apply(db, merge_set_sql, &doc, at.ptr, cmd.ptr, NULL, err);
            if (plan->step[ev] == INSTALL_ADD) {
                plan->step[ev] = INSTALL_UPDATE;
                plan->runs[ev] = xstrdup(hook->resolved);
            }
        }
        if (rc == 0 && plan->step[ev] == INSTALL_ADD) {
            buf_reset(&cmd);
            buf_reset(&at);
            buf_printf(&cmd, "%s hook %s", quoted.ptr, h->name);
            buf_printf(&at, "$.hooks.%s", name);
            rc = ev == INSTALL_END
                     ? merge_apply(db, merge_add_end_sql, &doc, at.ptr, cmd.ptr, NULL, err)
                     : merge_apply(db, merge_add_tool_sql, &doc, at.ptr, cmd.ptr, h->shell_tool,
                                   err);
        }
        changed = 1;
    }
    if (rc == 0 && changed) {
        struct buf text = BUF_INIT;
        json_layout(doc.ptr, &text);
        plan->text = buf_detach(&text);
    }
    install_hooks_free(&hs);
    buf_free(&doc);
    buf_free(&cmd);
    buf_free(&quoted);
    buf_free(&at);
    return rc;
}

static int plan_owned(sqlite3 *db, const struct harness *h, const char *current, const char *vade,
                      struct install_plan *plan, struct buf *err)
{
    struct install_hooks hs;
    struct buf text = BUF_INIT;
    memset(&hs, 0, sizeof hs);
    if (current && install_read(db, h, current, vade, &hs, err) != 0)
        return -1;
    if (hs.others) {
        buf_puts(err, "was not written by vade");
        install_hooks_free(&hs);
        return -1;
    }
    int changed = !current;
    for (int ev = 0; !current && ev < INSTALL_EVENTS; ev++)
        if (install_event_name(h, (enum install_event)ev))
            plan->step[ev] = INSTALL_ADD;
    for (size_t k = 0; k < hs.n; k++) {
        const struct install_hook *hook = &hs.v[k];
        int keep = hook->runs == INSTALL_RUNS_THIS && !hs.stale;
        plan->step[hook->event] = keep ? INSTALL_KEEP : INSTALL_UPDATE;
        plan->runs[hook->event] = xstrdup(keep ? hook->program : hook->resolved);
        changed |= !keep;
    }
    int rc = changed ? owned_text(db, h, vade, &text, err) : 0;
    if (rc == 0 && changed)
        plan->text = buf_detach(&text);
    buf_free(&text);
    install_hooks_free(&hs);
    return rc;
}

int install_plan_hooks(sqlite3 *db, const struct harness *h, const char *current, const char *vade,
                       struct install_plan *plan, struct buf *err)
{
    memset(plan, 0, sizeof *plan);
    plan->h = h;
    int rc = h->install == HARNESS_OWN_FILE ? plan_owned(db, h, current, vade, plan, err)
                                            : plan_merged(db, h, current, vade, plan, err);
    if (rc != 0)
        install_plan_free(plan);
    return rc;
}

/* Planning the read path ----------------------------------------------------- */

static void skill_text(const struct harness *h, const char *vade, struct buf *out)
{
    struct buf q = BUF_INIT;
    shell_quote(vade, &q);
    buf_replace(h->skill, "@VADE@", q.ptr, out);
    buf_free(&q);
}

static int plan_skill(const struct harness *h, const char *vade, struct install_plan *plan,
                      struct buf *err)
{
    struct buf path = BUF_INIT, have = BUF_INIT, want = BUF_INIT;
    int rc = 0;
    harness_home(h, &path);
    buf_printf(&path, "/%s", h->skill_file);
    skill_text(h, vade, &want);
    if (read_file(path.ptr, FILE_MAX, &have) != 0) {
        if (errno == ENOENT) {
            plan->skill_step = INSTALL_ADD;
        } else {
            buf_printf(err, "%s: %s", path.ptr, strerror(errno));
            rc = -1;
        }
    } else if (!strstr(buf_str(&have), OWN_MARK)) {
        buf_printf(err, "%s was not written by vade, so setup leaves it alone", path.ptr);
        rc = -1;
    } else {
        plan->skill_step = strcmp(have.ptr, want.ptr) == 0 ? INSTALL_KEEP : INSTALL_UPDATE;
    }
    if (rc == 0 && plan->skill_step != INSTALL_KEEP)
        plan->skill_text = xstrdup(want.ptr);
    plan->skill_path = buf_detach(&path);
    buf_free(&path);
    buf_free(&have);
    buf_free(&want);
    return rc;
}

/* A row's scope, as words for its mcp commands. */
static void mcp_lines(const struct harness *h, const char *binary, const char *vade,
                      struct buf *remove, struct buf *add)
{
    struct buf scope = BUF_INIT;
    if (h->mcp_scope)
        buf_printf(&scope, "--scope %s ", h->mcp_scope);
    shell_quote(binary, remove);
    buf_printf(remove, " mcp remove %svade", buf_str(&scope));
    shell_quote(binary, add);
    buf_printf(add, " mcp add %svade -- ", buf_str(&scope));
    shell_quote(vade, add);
    buf_puts(add, " mcp");
    buf_free(&scope);
}

static void plan_mcp(const struct harness *h, const char *vade, struct install_plan *plan)
{
    struct buf remove = BUF_INIT, add = BUF_INIT, e = BUF_INIT, note = BUF_INIT;
    struct config cfg;
    if (config_load(&cfg, &e) != 0) {
        buf_printf(&note, "config.toml: %s; running %s from PATH", e.ptr, h->binary);
        plan->note = buf_detach(&note);
    }
    const char *binary = config_binary(&cfg, h->binary);
    mcp_lines(h, binary, vade, &remove, &add);
    plan->binary = xstrdup(binary);
    plan->remove = h->mcp_replaces ? NULL : buf_detach(&remove);
    plan->add = buf_detach(&add);
    config_free(&cfg);
    buf_free(&remove);
    buf_free(&add);
    buf_free(&e);
    buf_free(&note);
}

/* Merging an MCP server ------------------------------------------------------ */

/* ?1 with vade's entry at ?2 running this vade, ?4. ?3 is the entry's type, or NULL for none. */
static const char server_set_sql[] =
    "SELECT json_set(?1, ?2, CASE WHEN ?3 IS NULL"
    " THEN json_object('command', ?4, 'args', json_array('mcp'))"
    " ELSE json_object('type', ?3, 'command', ?4, 'args', json_array('mcp')) END)";

/* vade's entry at ?2 in ?1: its type, its command's type and value, and its first argument. */
static const char server_sql[] =
    "SELECT json_type(?1, ?2), json_type(?1, ?2 || '.command'), json_extract(?1, ?2 || '.command'),"
    " json_extract(?1, ?2 || '.args[0]')";

#define SERVER_PATH "$.mcpServers.vade"

int install_merges_mcp(const struct harness *h)
{
    return !h->skill_file && !h->binary && h->mcp_file && h->mcp_json_path;
}

int install_mcp_path(const struct harness *h, struct buf *out, struct buf *err)
{
    struct buf home = BUF_INIT;
    int rc = harness_mcp_home(h, &home);
    if (rc == 0) {
        buf_printf(out, "%s/%s", home.ptr, h->mcp_file);
    } else {
        harness_home_unset(h, err);
        buf_printf(err, ", so %s's %s cannot be found", h->label, h->mcp_file);
    }
    buf_free(&home);
    return rc;
}

void install_server_free(struct install_server *s)
{
    free(s->program);
    free(s->resolved);
    memset(s, 0, sizeof *s);
}

int install_server_read(sqlite3 *db, const struct harness *h, const char *text, const char *vade,
                        struct install_server *s, struct buf *why)
{
    const char *at = h->mcp_json_path;
    struct buf servers = BUF_INIT;
    sqlite3_stmt *st = NULL;
    memset(s, 0, sizeof *s);
    s->runs = INSTALL_RUNS_MISSING;
    buf_put(&servers, at, (size_t)(strrchr(at, '.') - at));
    int rc = json_shape(db, text, servers.ptr, why);
    buf_free(&servers);
    if (rc != 0)
        return rc;
    rc = -1;
    if (sqlite3_prepare_v2(db, server_sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, text, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 2, at, -1, SQLITE_STATIC);
        rc = sqlite3_step(st) == SQLITE_ROW ? 0 : -1;
    }
    if (rc != 0) {
        buf_printf(why, "sqlite: %s", sqlite3_errmsg(db));
    } else {
        s->found = col(st, 0) != NULL;
        s->serves = col(st, 3) && strcmp(col(st, 3), "mcp") == 0;
        if (col(st, 1) && strcmp(col(st, 1), "text") == 0) {
            struct buf path = BUF_INIT;
            const char *cmd = col(st, 2);

            /* An agent may expand a variable or ~ in the command, as a shell would. */
            s->program = xstrdup(cmd);
            s->runs = program_runs(cmd, strchr(cmd, '$') || cmd[0] == '~', vade, &path);
            s->resolved = buf_detach(&path);
        }
    }
    sqlite3_finalize(st);
    return rc;
}

/* doc with vade's entry at path set to run this vade, laid out. type is its type, or NULL. */
static int server_set(sqlite3 *db, const char *doc, const char *path, const char *type,
                      const char *vade, struct buf *out, struct buf *err)
{
    sqlite3_stmt *st = NULL;
    int rc = -1;
    if (sqlite3_prepare_v2(db, server_set_sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, doc, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 2, path, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 3, type, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 4, vade, -1, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW && col(st, 0)) {
            json_layout(col(st, 0), out);
            rc = 0;
        }
    }
    if (rc != 0)
        buf_printf(err, "sqlite: %s", sqlite3_errmsg(db));
    sqlite3_finalize(st);
    return rc;
}

/*
 * Keep an entry that runs this vade's mcp, or one whose program only the agent
 * can resolve. Any other entry called vade is replaced, and the rest of the file stays.
 */
static int plan_server(sqlite3 *db, const struct harness *h, const char *vade,
                       struct install_plan *plan, struct buf *err)
{
    struct buf path = BUF_INIT, text = BUF_INIT, why = BUF_INIT, doc = BUF_INIT;
    const struct install_server *sv = &plan->server;
    int rc = install_mcp_path(h, &path, err), have = 0;
    if (rc == 0) {
        have = read_file(path.ptr, FILE_MAX, &text) == 0;
        if (!have && errno != ENOENT) {
            buf_printf(err, "%s: %s", path.ptr, strerror(errno));
            rc = -1;
        } else if (install_server_read(db, h, have ? text.ptr : "{}", vade, &plan->server, &why) !=
                   0) {
            buf_printf(err, "%s %s, so setup leaves it alone", path.ptr, why.ptr);
            rc = -1;
        }
    }
    if (rc == 0) {
        int keep =
            (sv->runs == INSTALL_RUNS_THIS || sv->runs == INSTALL_RUNS_UNKNOWN) && sv->serves;
        plan->mcp_step = !sv->found ? INSTALL_ADD : keep ? INSTALL_KEEP : INSTALL_UPDATE;
        if (plan->mcp_step != INSTALL_KEEP)
            rc = server_set(db, have ? text.ptr : "{}", h->mcp_json_path, h->mcp_type, vade, &doc,
                            err);
    }
    if (rc == 0) {
        plan->mcp_text = doc.len ? buf_detach(&doc) : NULL;
        plan->mcp_old = have ? buf_detach(&text) : NULL;
        plan->mcp_path = buf_detach(&path);
    }
    buf_free(&path);
    buf_free(&text);
    buf_free(&why);
    buf_free(&doc);
    return rc;
}

/* Plan the hooks file of h, and remember what it holds. */
static int plan_hooks_file(sqlite3 *db, const struct harness *h, const char *vade,
                           struct install_plan *plan, struct buf *err)
{
    struct buf path = BUF_INIT, text = BUF_INIT, e = BUF_INIT;
    int rc = -1, have = 0;
    if (harness_home(h, &path) != 0) {
        harness_home_unset(h, err);
        buf_printf(err, ", so %s's settings cannot be found", h->label);
        goto done;
    }
    buf_printf(&path, "/%s", h->hooks_file);
    have = read_file(path.ptr, FILE_MAX, &text) == 0;
    if (!have && errno != ENOENT) {
        buf_printf(err, "%s: %s", path.ptr, strerror(errno));
        goto done;
    }
    if (install_plan_hooks(db, h, have ? buf_str(&text) : NULL, vade, plan, &e) != 0) {
        buf_printf(err, "%s %s, so setup leaves it alone", path.ptr, e.ptr);
        goto done;
    }
    plan->path = buf_detach(&path);
    plan->old = have ? buf_detach(&text) : NULL;
    rc = 0;
done:
    buf_free(&path);
    buf_free(&text);
    buf_free(&e);
    return rc;
}

int install_plan_open(const struct harness *h, const char *vade, struct install_plan *plan,
                      struct buf *err)
{
    sqlite3 *db = NULL;
    int rc = -1;
    memset(plan, 0, sizeof *plan);
    if (sqlite3_open(":memory:", &db) != SQLITE_OK)
        buf_puts(err, "cannot open SQLite to read JSON");
    else
        rc = harness_captures(h) ? plan_hooks_file(db, h, vade, plan, err) : 0;
    if (rc == 0) {
        plan->h = h;
        plan->vade = xstrdup(vade);
        if (h->skill_file)
            rc = plan_skill(h, vade, plan, err);
        else if (h->binary)
            plan_mcp(h, vade, plan);
        else
            rc = plan_server(db, h, vade, plan, err);
    }
    if (rc != 0)
        install_plan_free(plan);
    sqlite3_close(db);
    return rc;
}

static void show_server(const struct install_plan *plan, struct term *out)
{
    const struct install_server *sv = &plan->server;
    const char *path = plan->mcp_path;
    if (plan->mcp_step == INSTALL_ADD)
        term_status(out, TONE_GOOD, STATUS_WORD, "add", "MCP server vade, in %s", path);
    else if (plan->mcp_step == INSTALL_UPDATE && !sv->program)
        term_status(out, TONE_GOOD, STATUS_WORD, "update",
                    "MCP server vade in %s, which names no command", path);
    else if (plan->mcp_step == INSTALL_UPDATE && sv->runs == INSTALL_RUNS_THIS)
        term_status(out, TONE_GOOD, STATUS_WORD, "update",
                    "MCP server vade in %s, whose arguments do not start with mcp", path);
    else if (plan->mcp_step == INSTALL_UPDATE)
        term_status(out, TONE_GOOD, STATUS_WORD, "update",
                    "MCP server vade in %s, from %s to this vade", path, sv->resolved);
    else if (plan->mcp_step == INSTALL_KEEP)
        term_status(out, TONE_PLAIN, STATUS_WORD, "keep", "MCP server vade in %s, which runs %s",
                    path, sv->program);
}

void install_plan_show(const struct install_plan *plan, struct term *out, struct term *err)
{
    const struct harness *h = plan->h;
    if (plan->note)
        term_say(err, "%s", plan->note);
    for (enum install_event ev = INSTALL_AFTER; ev < INSTALL_EVENTS; ev++) {
        const char *name = install_event_name(h, ev);
        if (plan->step[ev] == INSTALL_ADD && ev == INSTALL_END)
            term_status(out, TONE_GOOD, STATUS_WORD, "add", "%s hook", name);
        else if (plan->step[ev] == INSTALL_ADD)
            term_status(out, TONE_GOOD, STATUS_WORD, "add", "%s hook, for %s", name, h->shell_tool);
        else if (plan->step[ev] == INSTALL_UPDATE)
            term_status(out, TONE_GOOD, STATUS_WORD, "update", "%s hook, from %s to this vade",
                        name, plan->runs[ev]);
        else if (plan->step[ev] == INSTALL_KEEP)
            term_status(out, TONE_PLAIN, STATUS_WORD, "keep", "%s hook, which runs %s", name,
                        plan->runs[ev]);
    }
    if (plan->others)
        term_status(out, TONE_PLAIN, STATUS_WORD, "keep", "%zu other hook%s", plan->others,
                    plan->others == 1 ? "" : "s");
    if (plan->skill_step == INSTALL_ADD)
        term_status(out, TONE_GOOD, STATUS_WORD, "add", "skill vade, at %s", plan->skill_path);
    else if (plan->skill_step == INSTALL_UPDATE)
        term_status(out, TONE_GOOD, STATUS_WORD, "update", "skill vade, at %s", plan->skill_path);
    else if (plan->skill_step == INSTALL_KEEP)
        term_status(out, TONE_PLAIN, STATUS_WORD, "keep", "skill vade, at %s", plan->skill_path);
    if (plan->remove)
        term_status(out, TONE_PLAIN, STATUS_WORD, "run", "%s", plan->remove);
    if (plan->binary)
        term_status(out, TONE_PLAIN, STATUS_WORD, "run", "%s", plan->add);
    show_server(plan, out);
}

void install_plan_ask(const struct install_plan *plan, struct buf *out)
{
    if (plan->text)
        buf_printf(out, "Write %s", plan->path);
    if (plan->skill_text)
        buf_printf(out, "%s %s", out->len ? " and" : "Write", plan->skill_path);
    if (plan->binary)
        buf_printf(out, "%s %s", out->len ? " and run" : "Run", plan->h->binary);
    if (plan->mcp_text)
        buf_printf(out, "%s %s", out->len ? " and" : "Write", plan->mcp_path);
    if (out->len)
        buf_putc(out, '?');
}

/* Writing -------------------------------------------------------------------- */

/*
 * Replace the file at path with text, keeping its permissions, and a symlink as
 * one. keep, when set, is the old text to save beside it. A new file and its
 * directory are private.
 */
static int write_text(const char *path, int exists, const char *keep, const char *text,
                      struct term *out, struct term *err)
{
    struct buf saved = BUF_INIT, dir = BUF_INIT;
    struct stat st;
    char real[PATH_MAX];
    const char *target = path;
    mode_t mode = 0600;
    int rc = 0;
    if (exists) {
        if (stat(path, &st) == 0)
            mode = st.st_mode & 0777;

        /* A file kept in a dotfiles repository is often a symlink, which stays. */
        if (realpath(path, real))
            target = real;
    } else {
        path_dir(path, &dir);
        if (mkdir_p(dir.ptr, 0700) != 0) {
            term_say(err, "%s: %s", dir.ptr, strerror(errno));
            rc = -1;
        }
    }
    if (rc == 0 && keep) {
        buf_printf(&saved, "%s.vade-backup", path);
        rc = write_file_mode(saved.ptr, keep, strlen(keep), mode);
        if (rc != 0)
            term_say(err, "%s: %s", saved.ptr, strerror(errno));
    }
    if (rc == 0 && write_file_mode(target, text, strlen(text), mode) != 0) {
        term_say(err, "%s: %s", path, strerror(errno));
        rc = -1;
    }
    if (rc == 0 && keep)
        term_status(out, TONE_GOOD, STATUS_WORD, "wrote", "%s, keeping the old file as %s", path,
                    saved.ptr);
    else if (rc == 0)
        term_status(out, TONE_GOOD, STATUS_WORD, "wrote", "%s", path);
    buf_free(&saved);
    buf_free(&dir);
    return rc;
}

/*
 * Write text to path, unless the file no longer holds old, the text setup read
 * from it; the program may have written it while the user read the plan. A shared
 * file keeps old beside it.
 */
static int write_planned(const struct install_plan *plan, const char *path, const char *old,
                         const char *text, int shared, struct term *out, struct term *err)
{
    struct buf now = BUF_INIT;
    int have = read_file(path, FILE_MAX, &now) == 0;
    int gone = !have && errno == ENOENT;
    int same = old ? have && strcmp(now.ptr, old) == 0 : gone;
    buf_free(&now);
    if (!same) {
        term_say(
            err,
            "%s changed since setup read it, so setup leaves it alone; run 'vade setup %s' again",
            path, plan->h->name);
        return -1;
    }
    return write_text(path, old != NULL, shared ? old : NULL, text, out, err);
}

int install_write(const struct install_plan *plan, struct term *out, struct term *err)
{
    if (!plan->text)
        return 0;
    return write_planned(plan, plan->path, plan->old, plan->text,
                         plan->h->install == HARNESS_MERGE_JSON, out, err);
}

/* The argv of a row's mcp command. */
static void mcp_argv(const struct install_plan *plan, const char *verb, const char **argv)
{
    size_t n = 0;
    argv[n++] = plan->binary;
    argv[n++] = "mcp";
    argv[n++] = verb;
    if (plan->h->mcp_scope) {
        argv[n++] = "--scope";
        argv[n++] = plan->h->mcp_scope;
    }
    argv[n++] = "vade";
    if (strcmp(verb, "add") == 0) {
        argv[n++] = "--";
        argv[n++] = plan->vade;
        argv[n++] = "mcp";
    }
    argv[n] = NULL;
}

/* Register this vade's MCP server, replacing any server named vade there. */
static int register_mcp(const struct install_plan *plan, struct term *out, struct term *err)
{
    const struct harness *h = plan->h;
    const char *remove_argv[MCP_ARGV_MAX], *add_argv[MCP_ARGV_MAX];
    mcp_argv(plan, "remove", remove_argv);
    mcp_argv(plan, "add", add_argv);
    struct proc p = {remove_argv, NULL, 0, MCP_TIMEOUT_S};
    struct buf o = BUF_INIT, eo = BUF_INIT, e = BUF_INIT, why = BUF_INIT;
    int status = 0;

    /* A first run has no server to remove, so only a missing binary stops here. */
    int rc = h->mcp_replaces ? 0 : proc_run(&p, &o, &eo, &status, &e);
    if (rc == 0 && status != 127) {
        buf_reset(&o);
        buf_reset(&eo);
        p.argv = add_argv;
        rc = proc_run(&p, &o, &eo, &status, &e);
    }
    if (rc != 0) {
        buf_puts(&why, e.ptr);
    } else if (status == 127) {
        buf_printf(&why, "cannot run %s", plan->binary);
    } else if (status != 0) {
        struct buf *said = eo.len ? &eo : &o;
        struct buf line = BUF_INIT;
        while (said->len && isspace((unsigned char)said->ptr[said->len - 1]))
            said->ptr[--said->len] = '\0';
        one_line(buf_str(said), 200, &line);
        buf_printf(&why, "%s mcp add exited with status %d: %s", h->binary, status, line.ptr);
        buf_free(&line);
    }
    rc = why.len ? -1 : 0;
    if (rc != 0)
        term_say(err, "%s, so vade's MCP server is not registered; run '%s' yourself", why.ptr,
                 plan->add);
    else if (h->mcp_scope)
        term_status(out, TONE_GOOD, STATUS_WORD, "added", "MCP server vade, at %s scope",
                    h->mcp_scope);
    else
        term_status(out, TONE_GOOD, STATUS_WORD, "added", "MCP server vade");
    buf_free(&o);
    buf_free(&eo);
    buf_free(&e);
    buf_free(&why);
    return rc;
}

int install_register(const struct install_plan *plan, struct term *out, struct term *err)
{
    if (plan->binary)
        return register_mcp(plan, out, err);
    if (plan->mcp_path)
        return plan->mcp_text
                   ? write_planned(plan, plan->mcp_path, plan->mcp_old, plan->mcp_text, 1, out, err)
                   : 0;
    if (!plan->skill_text)
        return 0;
    return write_text(plan->skill_path, plan->skill_step == INSTALL_UPDATE, NULL, plan->skill_text,
                      out, err);
}

/* Checking registration ------------------------------------------------------ */

/* Whether text, read from a TOML file, has a "[mcp_servers.vade]" table header. */
static int toml_has_vade_table(const char *text)
{
    static const char want[] = "[mcp_servers.vade]";
    for (const char *p = text; *p;) {
        size_t n = strcspn(p, "\n");
        size_t s = strspn(p, " \t"), e = n;
        while (e > s && (p[e - 1] == ' ' || p[e - 1] == '\t' || p[e - 1] == '\r'))
            e--;
        if (e - s == strlen(want) && strncmp(p + s, want, e - s) == 0)
            return 1;
        p += n + (p[n] == '\n');
    }
    return 0;
}

int install_mcp_status(sqlite3 *db, const struct harness *h, enum install_mcp_status *status,
                       struct buf *err)
{
    struct buf home = BUF_INIT, path = BUF_INIT, text = BUF_INIT;
    sqlite3_stmt *st = NULL;
    int rc = -1;
    if (harness_mcp_home(h, &home) != 0) {
        harness_home_unset(h, err);
        buf_printf(err, ", so %s's %s cannot be found", h->label, h->mcp_file);
        goto done;
    }
    buf_printf(&path, "%s/%s", home.ptr, h->mcp_file);
    if (read_file(path.ptr, FILE_MAX, &text) != 0) {
        if (errno != ENOENT) {
            buf_printf(err, "%s: %s", path.ptr, strerror(errno));
            goto done;
        }
        *status = INSTALL_MCP_MISSING;
        rc = 0;
        goto done;
    }
    if (!h->mcp_json_path) {
        *status = toml_has_vade_table(text.ptr) ? INSTALL_MCP_REGISTERED : INSTALL_MCP_MISSING;
        rc = 0;
        goto done;
    }
    if (sqlite3_prepare_v2(db, "SELECT json_type(?1, ?2) WHERE json_valid(?1)", -1, &st, NULL) !=
        SQLITE_OK) {
        buf_puts(err, "cannot open SQLite to read JSON");
        goto done;
    }
    sqlite3_bind_text(st, 1, text.ptr, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, h->mcp_json_path, -1, SQLITE_STATIC);
    if (sqlite3_step(st) != SQLITE_ROW) {
        buf_printf(err, "%s is not valid JSON", path.ptr);
        goto done;
    }
    *status = sqlite3_column_text(st, 0) ? INSTALL_MCP_REGISTERED : INSTALL_MCP_MISSING;
    rc = 0;
done:
    sqlite3_finalize(st);
    buf_free(&home);
    buf_free(&path);
    buf_free(&text);
    return rc;
}

/* Printing the steps --------------------------------------------------------- */

static void steps_explain(const struct harness *h, struct buf *out)
{
    if (h->failed)
        buf_printf(out, "The %s and %s hooks log every %s command.", h->after, h->failed,
                   h->shell_tool);
    else
        buf_printf(out, "The %s hook logs every %s command.", h->after, h->shell_tool);
    if (harness_resumes(h))
        buf_printf(out,
                   " When a session ends, the\n"
                   "%s hook resumes it in a headless %s run that writes entries\n"
                   "for what it left undocumented, then drafts the rest with the configured "
                   "model.\n"
                   "Set resume = false in config.toml to skip the %s run.\n",
                   h->end, h->label, h->label);
    else
        buf_printf(out,
                   " When a session ends, the\n"
                   "%s hook drafts entries for what it left undocumented with the configured "
                   "model.\n",
                   h->end);
}

static void steps_merged(const struct harness *h, const char *hooks, const char *quoted,
                         const char *vade, struct buf *out)
{
    struct buf remove = BUF_INIT, add = BUF_INIT;
    mcp_lines(h, h->binary, vade, &remove, &add);
    buf_printf(out,
               "vade setup %s adds these hooks itself. To add them by hand, put them in\n"
               "~/%s/%s",
               h->name, h->home, h->hooks_file);
    if (h->project_files[0])
        buf_printf(out, ", or a project's %s", h->project_files[0]);
    buf_printf(out, ", next to any hooks\nalready there:\n\n%s\n", hooks);
    buf_printf(out,
               "A terminal can cut long lines as you copy them. To merge from a file instead:\n\n"
               "  %s setup %s --json > vade-hooks.json\n\n",
               quoted, h->name);
    if (h->trust)
        buf_printf(out, "%s skips a new or changed hook until you trust it, so run %s in %s.\n\n",
                   h->label, h->trust, h->label);
    buf_printf(out,
               "Then let %s read the knowledge base:\n\n"
               "  %s\n\n"
               "and check that %s can parse the file and that its hooks run this vade:\n\n"
               "  %s doctor\n\n",
               h->label, add.ptr, h->label, quoted);
    steps_explain(h, out);
    buf_free(&remove);
    buf_free(&add);
}

static void steps_owned(const struct harness *h, const char *plugin, const char *quoted,
                        const char *vade, struct buf *out)
{
    buf_printf(out,
               "vade setup %s writes this file itself. To add it by hand, save it as\n"
               "~/%s/%s:\n\n%s\n",
               h->name, h->home, h->hooks_file, plugin);
    if (h->skill_file) {
        struct buf skill = BUF_INIT;
        skill_text(h, vade, &skill);
        buf_printf(out,
                   "Then let %s read the knowledge base, by saving this as\n"
                   "~/%s/%s:\n\n%s\n",
                   h->label, h->home, h->skill_file, skill.ptr);
        buf_free(&skill);
    } else {
        struct buf remove = BUF_INIT, add = BUF_INIT;
        mcp_lines(h, h->binary, vade, &remove, &add);
        buf_printf(out, "Then let %s read the knowledge base:\n\n  %s\n\n", h->label, add.ptr);
        buf_free(&remove);
        buf_free(&add);
    }
    buf_printf(out, "and check that its hooks run this vade:\n\n  %s doctor\n\n", quoted);
    steps_explain(h, out);
}

static void steps_reader(const struct harness *h, const char *server, const char *quoted,
                         struct buf *out)
{
    buf_printf(out,
               "vade setup %s adds this server itself. To add it by hand, put it next to\n"
               "any servers already in ~/%s/%s:\n\n%s\n",
               h->name, h->home, h->mcp_file, server);
    buf_printf(out,
               "A terminal can cut long lines as you copy them. To merge from a file instead:\n\n"
               "  %s setup %s --json > vade-mcp.json\n\n",
               quoted, h->name);
    if (h->mcp_restart)
        buf_printf(out, "%s reads its servers only as it starts, so quit and reopen it.\n",
                   h->label);
    buf_printf(out,
               "Then check that %s runs this vade:\n\n"
               "  %s doctor\n\n"
               "This lets %s read the knowledge base. vade has no hooks for it yet,\n"
               "so it captures none of the commands %s runs.\n",
               h->label, quoted, h->label, h->label);
}

/* The steps for an MCP client with no row. */
static void steps_any(const char *server, struct buf *out)
{
    buf_printf(out,
               "To let an MCP client vade has no row for read the knowledge base, add this\n"
               "server to its configuration, next to any servers already there:\n\n%s\n"
               "Most clients keep their servers under mcpServers. Check the client's docs for\n"
               "its file and key.\n\n"
               "vade mcp serves the global base, and the project base of the directory the\n"
               "client starts it in. For a client that starts servers elsewhere, name the\n"
               "project:\n\n"
               "  \"args\": [\"mcp\", \"--project\", \"/path/to/project\"]\n\n"
               "vade setup <agent> sets these agents up itself:",
               server);
    for (size_t k = 0; harness_at(k); k++)
        buf_printf(out, "%s %s", k ? "," : "", harness_at(k)->name);
    buf_puts(out, ".\n");
}

int install_steps(const struct harness *h, const char *vade, struct buf *out, struct buf *err)
{
    struct install_plan plan;
    struct buf quoted = BUF_INIT, json = BUF_INIT;
    if (!h || !harness_captures(h)) {
        int rc = install_json(h, vade, &json, err);
        shell_quote(vade, &quoted);
        if (rc == 0 && h)
            steps_reader(h, json.ptr, quoted.ptr, out);
        else if (rc == 0)
            steps_any(json.ptr, out);
        buf_free(&quoted);
        buf_free(&json);
        return rc;
    }
    sqlite3 *db = NULL;
    if (sqlite3_open(":memory:", &db) != SQLITE_OK) {
        buf_puts(err, "cannot open SQLite to read JSON");
        sqlite3_close(db);
        return -1;
    }
    int rc = install_plan_hooks(db, h, NULL, vade, &plan, err);
    sqlite3_close(db);
    if (rc != 0)
        return rc;
    shell_quote(vade, &quoted);
    if (h->install == HARNESS_OWN_FILE)
        steps_owned(h, plan.text, quoted.ptr, vade, out);
    else
        steps_merged(h, plan.text, quoted.ptr, vade, out);
    install_plan_free(&plan);
    buf_free(&quoted);
    return 0;
}

int install_json(const struct harness *h, const char *vade, struct buf *out, struct buf *err)
{
    if (h && harness_captures(h) && h->install != HARNESS_MERGE_JSON) {
        buf_printf(err,
                   "%s keeps vade's hooks in a file of their own, so there is no JSON to merge",
                   h->label);
        return -1;
    }
    struct install_plan plan;
    sqlite3 *db = NULL;
    if (sqlite3_open(":memory:", &db) != SQLITE_OK) {
        buf_puts(err, "cannot open SQLite to read JSON");
        sqlite3_close(db);
        return -1;
    }
    int rc;
    if (!h)
        rc = server_set(db, "{}", SERVER_PATH, NULL, vade, out, err);
    else if (!harness_captures(h))
        rc = server_set(db, "{}", h->mcp_json_path, h->mcp_type, vade, out, err);
    else if ((rc = install_plan_hooks(db, h, NULL, vade, &plan, err)) == 0) {
        buf_puts(out, plan.text);
        install_plan_free(&plan);
    }
    sqlite3_close(db);
    return rc;
}
