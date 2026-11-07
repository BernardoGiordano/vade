#include "hook.h"

#include "author.h"
#include "config.h"
#include "draft.h"
#include "entry.h"
#include "kb.h"
#include "logdb.h"
#include "proc.h"
#include "worth.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define AGENT_MAX_SIGS 20
#define EXAMPLE_MAX    160
#define LOG_TAIL_MAX   400

void hook_action_free(struct hook_action *a)
{
    capture_free(&a->capture);
    free(a->session_id);
    free(a->cwd);
    memset(a, 0, sizeof *a);
}

/* Claude Code payloads ----------------------------------------------------- */

static const char payload_sql[] =
    "SELECT json_type(?1), json_extract(?1, '$.hook_event_name'),"
    " json_extract(?1, '$.tool_name'),"
    " json_type(?1, '$.session_id'), json_extract(?1, '$.session_id'),"
    " json_type(?1, '$.cwd'), json_extract(?1, '$.cwd'),"
    " json_extract(?1, '$.tool_input.run_in_background'),"
    " json_extract(?1, '$.tool_response.interrupted'),"
    " json_extract(?1, '$.is_interrupt'),"
    " json_type(?1, '$.error'), json_extract(?1, '$.error')"
    " WHERE json_valid(?1)";

/* The capture contract, from the payload and the exit code worked out from it. */
static const char contract_sql[] =
    "SELECT json_object('command', json_extract(?1, '$.tool_input.command'),"
    " 'cwd', json_extract(?1, '$.cwd'), 'session_id', json_extract(?1, '$.session_id'),"
    " 'agent', 'claude-code', 'exit_code', ?2)";

static const char *col(sqlite3_stmt *st, int i)
{
    return (const char *)sqlite3_column_text(st, i);
}

static int is(const char *s, const char *want)
{
    return s && strcmp(s, want) == 0;
}

int hook_exit_code(const char *error, int *code)
{
    static const char prefix[] = "Exit code ";
    if (!error || strncmp(error, prefix, sizeof prefix - 1) != 0)
        return -1;
    const char *p = error + sizeof prefix - 1;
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

int hook_valid_session(const char *id)
{
    size_t n = strspn(id, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-");
    return n > 0 && n <= 128 && !id[n] && id[0] != '-';
}

/* Map one Bash tool event onto the capture contract. failure is PostToolUseFailure. */
static int bash_capture(sqlite3 *db, sqlite3_stmt *ev, const char *payload, int failure,
                        struct capture *c, struct buf *err)
{
    /*
     * PostToolUse fires only when the command succeeded. A background command
     * has not finished yet, and an interrupted one has no exit code.
     */
    int has_exit = 0, code = 0;
    if (!failure)
        has_exit = !sqlite3_column_int(ev, 7) && !sqlite3_column_int(ev, 8);
    else if (!sqlite3_column_int(ev, 9) && is(col(ev, 10), "text"))
        has_exit = hook_exit_code(col(ev, 11), &code) == 0;

    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, contract_sql, -1, &st, NULL) != SQLITE_OK) {
        buf_printf(err, "claude-code: %s", sqlite3_errmsg(db));
        return -1;
    }
    sqlite3_bind_text(st, 1, payload, -1, SQLITE_STATIC);
    if (has_exit)
        sqlite3_bind_int(st, 2, code);
    int rc = -1;
    if (sqlite3_step(st) == SQLITE_ROW)
        rc = capture_parse_json(db, col(st, 0), c, err);
    else
        buf_printf(err, "claude-code: %s", sqlite3_errmsg(db));
    sqlite3_finalize(st);
    return rc;
}

int hook_claude_code(sqlite3 *db, const char *payload, struct hook_action *a, struct buf *err)
{
    sqlite3_stmt *st = NULL;
    memset(a, 0, sizeof *a);
    if (sqlite3_prepare_v2(db, payload_sql, -1, &st, NULL) != SQLITE_OK) {
        buf_printf(err, "claude-code: %s", sqlite3_errmsg(db));
        return -1;
    }
    sqlite3_bind_text(st, 1, payload, -1, SQLITE_STATIC);
    int rc = -1;
    if (sqlite3_step(st) != SQLITE_ROW) {
        buf_puts(err, "claude-code: the payload is not valid JSON");
        goto done;
    }
    if (!is(col(st, 0), "object")) {
        buf_puts(err, "claude-code: the payload must be a JSON object");
        goto done;
    }
    const char *event = col(st, 1);
    if (is(event, "SessionEnd")) {
        if (!is(col(st, 3), "text") || !hook_valid_session(col(st, 4))) {
            buf_puts(err, "claude-code: SessionEnd carries no usable session_id");
            goto done;
        }
        a->kind = HOOK_SESSION_END;
        a->session_id = xstrdup(col(st, 4));
        a->cwd = is(col(st, 5), "text") ? xstrdup(col(st, 6)) : NULL;
        rc = 0;
    } else if ((is(event, "PostToolUse") || is(event, "PostToolUseFailure")) &&
               is(col(st, 2), "Bash")) {
        rc = bash_capture(db, st, payload, is(event, "PostToolUseFailure"), &a->capture, err);
        a->kind = rc == 0 ? HOOK_CAPTURE : HOOK_IGNORE;
    } else if (event) {
        rc = 0;
    } else {
        buf_puts(err, "claude-code: the payload has no hook_event_name");
    }
done:
    sqlite3_finalize(st);
    if (rc != 0)
        hook_action_free(a);
    return rc;
}

/* Shells ------------------------------------------------------------------- */

void hook_shell_capture(const char *line, const char *cwd, struct capture *c)
{
    size_t n = strlen(line);
    if (n && line[n - 1] == '\n')
        n--;
    if (n && line[n - 1] == '\r')
        n--;
    memset(c, 0, sizeof *c);
    c->command = xstrndup(line, n);
    c->cwd = cwd ? xstrdup(cwd) : NULL;
    c->agent = xstrdup(LOGDB_AGENT_USER);
    c->ts_ms = now_ms();
}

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

int hook_shell_init(const char *shell, const char *vade, struct buf *out)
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

void hook_shell_digest(const char *vade, struct buf *out)
{
    struct buf q = BUF_INIT;
    shell_quote(vade, &q);
    buf_printf(out, "if [ -t 1 ]; then %s digest --once 2>/dev/null; fi\n", q.ptr);
    buf_free(&q);
}

/* Claude Code setup -------------------------------------------------------- */

/* One key a line, so the command sits alone on its line and a cut copy fails to parse. */
static const char claude_hooks[] = "{\n"
                                   "  \"hooks\": {\n"
                                   "    \"PostToolUse\": [\n"
                                   "      {\n"
                                   "        \"matcher\": \"Bash\",\n"
                                   "        \"hooks\": [\n"
                                   "          {\n"
                                   "            \"type\": \"command\",\n"
                                   "            \"command\": @CMD@\n"
                                   "          }\n"
                                   "        ]\n"
                                   "      }\n"
                                   "    ],\n"
                                   "    \"PostToolUseFailure\": [\n"
                                   "      {\n"
                                   "        \"matcher\": \"Bash\",\n"
                                   "        \"hooks\": [\n"
                                   "          {\n"
                                   "            \"type\": \"command\",\n"
                                   "            \"command\": @CMD@\n"
                                   "          }\n"
                                   "        ]\n"
                                   "      }\n"
                                   "    ],\n"
                                   "    \"SessionEnd\": [\n"
                                   "      {\n"
                                   "        \"hooks\": [\n"
                                   "          {\n"
                                   "            \"type\": \"command\",\n"
                                   "            \"command\": @CMD@\n"
                                   "          }\n"
                                   "        ]\n"
                                   "      }\n"
                                   "    ]\n"
                                   "  }\n"
                                   "}\n";

static const char claude_setup[] =
    "vade setup claude-code adds these hooks itself. To add them by hand, put them in\n"
    "~/.claude/settings.json, or a project's .claude/settings.json, next to any hooks\n"
    "already there:\n"
    "\n"
    "@HOOKS@"
    "\n"
    "A terminal can cut long lines as you copy them. To merge from a file instead:\n"
    "\n"
    "  @VADE@ setup claude-code --json > vade-hooks.json\n"
    "\n"
    "Then let Claude Code read the knowledge base:\n"
    "\n"
    "  claude mcp add --scope user vade -- @VADE@ mcp\n"
    "\n"
    "and check that Claude Code can parse the file and that its hooks run this vade:\n"
    "\n"
    "  @VADE@ doctor\n"
    "\n"
    "The PostToolUse hooks log every Bash command. When a session ends, the\n"
    "SessionEnd hook resumes it in a headless Claude Code run that writes entries\n"
    "for what it left undocumented, then drafts the rest with the configured model.\n"
    "Add --no-agent to that hook's command to skip the Claude Code run.\n";

/* The command each of vade's hooks runs. */
static void hook_command(const char *vade, struct buf *out)
{
    shell_quote(vade, out);
    buf_puts(out, " hook claude-code");
}

int hook_claude_setup(sqlite3 *db, const char *vade, int json, struct buf *out, struct buf *err)
{
    struct buf path = BUF_INIT, cmd = BUF_INIT, hooks = BUF_INIT, step = BUF_INIT;
    shell_quote(vade, &path);
    hook_command(vade, &cmd);

    sqlite3_stmt *st = NULL;
    int rc = -1;
    if (sqlite3_prepare_v2(db, "SELECT json_quote(?1)", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, cmd.ptr, -1, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW) {
            buf_replace(claude_hooks, "@CMD@", col(st, 0), json ? out : &hooks);
            if (!json) {
                buf_replace(claude_setup, "@HOOKS@", hooks.ptr, &step);
                buf_replace(step.ptr, "@VADE@", path.ptr, out);
            }
            rc = 0;
        }
    }
    if (rc != 0)
        buf_printf(err, "sqlite: %s", sqlite3_errmsg(db));
    sqlite3_finalize(st);
    buf_free(&path);
    buf_free(&cmd);
    buf_free(&hooks);
    buf_free(&step);
    return rc;
}

/* Merging into settings.json ------------------------------------------------ */

/* The types of the settings and of their hooks. No row when the text is not JSON. */
static const char merge_shape_sql[] =
    "SELECT json_type(?1), json_type(?1, '$.hooks') WHERE json_valid(?1)";

static const char merge_type_sql[] = "SELECT json_type(?1, ?2)";

static const char merge_set_sql[] = "SELECT json_set(?1, ?2, ?3)";

/* Append a group running ?3 to the event array at ?2, which may not exist yet. */
#define MERGE_HOOKS "'hooks', json_array(json_object('type', 'command', 'command', ?3))"
#define MERGE_APPEND(group)                                                                        \
    "SELECT CASE WHEN json_type(?1, ?2) IS NULL THEN json_set(?1, ?2, json_array(" group "))"      \
    " ELSE json_insert(?1, ?2 || '[#]', " group ") END"

static const char merge_add_tool_sql[] =
    MERGE_APPEND("json_object('matcher', 'Bash', " MERGE_HOOKS ")");
static const char merge_add_end_sql[] = MERGE_APPEND("json_object(" MERGE_HOOKS ")");

/* Run sql on doc, a and b, and replace doc with what it gives. */
static int merge_apply(sqlite3 *db, const char *sql, struct buf *doc, const char *a, const char *b,
                       struct buf *err)
{
    sqlite3_stmt *st = NULL;
    int rc = -1;
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, doc->ptr, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, a, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 3, b, -1, SQLITE_STATIC);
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

/* Settings that Claude Code cannot read, said the way doctor says it. */
static int merge_shape(sqlite3 *db, const char *text, struct buf *err)
{
    sqlite3_stmt *st = NULL;
    char *type = NULL, *hooks = NULL;
    int found = 0;
    if (sqlite3_prepare_v2(db, merge_shape_sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, text, -1, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW) {
            found = 1;
            type = xstrdup(col(st, 0));
            hooks = col(st, 1) ? xstrdup(col(st, 1)) : NULL;
        }
    }
    sqlite3_finalize(st);

    long long line, column;
    int rc = -1;
    if (!found && doctor_json_error(db, text, &line, &column) == 0)
        buf_printf(err, "is not valid JSON at line %lld, column %lld", line, column);
    else if (!found)
        buf_puts(err, "is not valid JSON, which allows no comments or trailing commas");
    else if (strcmp(type, "object") != 0)
        buf_puts(err, "holds JSON but not an object");
    else if (hooks && strcmp(hooks, "object") != 0)
        buf_puts(err, "has a hooks key that is not an object");
    else
        rc = 0;
    free(type);
    free(hooks);
    return rc;
}

/* Each event vade hooks is an array, or absent. */
static int merge_events(sqlite3 *db, const char *text, struct buf *err)
{
    sqlite3_stmt *st = NULL;
    struct buf at = BUF_INIT;
    int rc = sqlite3_prepare_v2(db, merge_type_sql, -1, &st, NULL) == SQLITE_OK ? 0 : -1;
    for (int ev = 0; rc == 0 && ev < DOCTOR_EVENTS; ev++) {
        buf_reset(&at);
        buf_printf(&at, "$.hooks.%s", doctor_events[ev]);
        sqlite3_reset(st);
        sqlite3_bind_text(st, 1, text, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 2, at.ptr, -1, SQLITE_STATIC);
        if (sqlite3_step(st) != SQLITE_ROW) {
            rc = -1;
        } else if (col(st, 0) && strcmp(col(st, 0), "array") != 0) {
            buf_printf(err, "has a hooks.%s key that is not an array", doctor_events[ev]);
            rc = 1;
        }
    }
    if (rc < 0)
        buf_printf(err, "sqlite: %s", sqlite3_errmsg(db));
    sqlite3_finalize(st);
    buf_free(&at);
    return rc == 0 ? 0 : -1;
}

void hook_plan_free(struct hook_plan *plan)
{
    for (int ev = 0; ev < DOCTOR_EVENTS; ev++)
        free(plan->runs[ev]);
    free(plan->text);
    memset(plan, 0, sizeof *plan);
}

int hook_claude_merge(sqlite3 *db, const char *settings, const char *vade, struct hook_plan *plan,
                      struct buf *err)
{
    struct doctor_hooks hs;
    struct buf doc = BUF_INIT, cmd = BUF_INIT, quoted = BUF_INIT, at = BUF_INIT;
    memset(plan, 0, sizeof *plan);
    buf_puts(&doc, settings ? settings : "{}");
    if (merge_shape(db, doc.ptr, err) != 0 || merge_events(db, doc.ptr, err) != 0 ||
        doctor_hooks_read(db, doc.ptr, vade, &hs, err) != 0) {
        buf_free(&doc);
        return -1;
    }
    plan->others = hs.others;
    shell_quote(vade, &quoted);

    int rc = 0, changed = 0;
    for (enum doctor_event ev = DOCTOR_POST; rc == 0 && ev < DOCTOR_EVENTS; ev++) {
        const struct doctor_hook *keep = NULL;
        for (size_t k = 0; k < hs.n && !keep; k++)
            if (hs.v[k].event == ev && hs.v[k].bash &&
                (hs.v[k].runs == DOCTOR_RUNS_THIS || hs.v[k].runs == DOCTOR_RUNS_UNKNOWN))
                keep = &hs.v[k];
        if (keep) {
            plan->step[ev] = HOOK_KEEP;
            plan->runs[ev] = xstrdup(keep->program);
            continue;
        }

        /* Point every Bash hook that runs some other program at this vade. */
        plan->step[ev] = HOOK_ADD;
        for (size_t k = 0; rc == 0 && k < hs.n; k++) {
            const struct doctor_hook *h = &hs.v[k];
            if (h->event != ev || !h->bash)
                continue;
            buf_reset(&cmd);
            buf_reset(&at);
            buf_put(&cmd, h->command, h->start);
            buf_puts(&cmd, quoted.ptr);
            buf_puts(&cmd, h->command + h->end);
            buf_printf(&at, "%s.command", h->at);
            rc = merge_apply(db, merge_set_sql, &doc, at.ptr, cmd.ptr, err);
            if (plan->step[ev] == HOOK_ADD) {
                plan->step[ev] = HOOK_UPDATE;
                plan->runs[ev] = xstrdup(h->resolved);
            }
        }
        if (rc == 0 && plan->step[ev] == HOOK_ADD) {
            buf_reset(&cmd);
            buf_reset(&at);
            hook_command(vade, &cmd);
            buf_printf(&at, "$.hooks.%s", doctor_events[ev]);
            rc = merge_apply(db, ev == DOCTOR_END ? merge_add_end_sql : merge_add_tool_sql, &doc,
                             at.ptr, cmd.ptr, err);
        }
        changed = 1;
    }
    if (rc == 0 && changed) {
        struct buf text = BUF_INIT;
        json_layout(doc.ptr, &text);
        plan->text = buf_detach(&text);
    }
    if (rc != 0)
        hook_plan_free(plan);
    doctor_hooks_free(&hs);
    buf_free(&doc);
    buf_free(&cmd);
    buf_free(&quoted);
    buf_free(&at);
    return rc;
}

/* Session-end authoring ---------------------------------------------------- */

static const char agent_intro[] =
    "vade keeps my handbook of shell operations, one Markdown entry per operation,\n"
    "so I can run each one again without help. This session ran these operations,\n"
    "and the handbook has no entry for them yet:\n"
    "\n";

static const char agent_existing[] =
    "\n"
    "The handbook already has these entries for the same tools. A draft that shares\n"
    "a command with one of them joins it as a variation, so name operations by what\n"
    "they do and never reuse one of these ids for something new:\n"
    "\n";

static const char agent_request[] =
    "\n"
    "For each operation worth knowing later, write an entry from what this\n"
    "conversation shows: what I was trying to achieve, why these flags, which\n"
    "approach failed first and what went wrong. Skip operations that are trivial\n"
    "or one-off. Do not run any tools.\n"
    "\n"
    "Reply with the entries alone, back to back, each in exactly this format:\n"
    "\n"
    "---\n"
    "id: <tool>/<slug>\n"
    "tools: [<primary tool>, <other tools involved>]\n"
    "aliases: [<three to six short phrases someone would type to find this>]\n"
    "signatures: [<the signatures above that this entry covers>]\n"
    "---\n"
    "## Goal\n"
    "<one or two sentences on what the operation achieves>\n"
    "\n"
    "## Commands\n"
    "<the command line, generalized with placeholders>\n"
    "\n"
    "## Why these flags\n"
    "<a short paragraph for each flag that carries meaning>\n"
    "\n"
    "## Gotchas\n"
    "<one to three things that go wrong, and how to recover>\n"
    "\n"
    "The slug is two to four lowercase words joined by hyphens and names the\n"
    "operation, not its flags. Quote a signature that contains a comma, as in\n"
    "\"tshark::-Y,-r\". Never include secrets: write placeholders such as <token>,\n"
    "<host> or <branch>. Copy each signature exactly as it appears above. If nothing\n"
    "is worth an entry, reply with only: NONE\n";

static const char agent_note[] =
    "\n"
    "When an existing entry already teaches an operation above, reply for it with the\n"
    "frontmatter alone, and vade records the signature on that entry:\n"
    "\n"
    "---\n"
    "id: <the existing id>\n"
    "signatures: [<the signatures above that it covers>]\n"
    "---\n";

void hook_agent_prompt(const struct strlist *sigs, const struct strlist *examples,
                       const char *existing, int project, struct buf *out)
{
    buf_puts(out, agent_intro);
    for (size_t k = 0; k < sigs->n; k++) {
        buf_printf(out, "  %s    ", sigs->v[k]);
        one_line(k < examples->n ? examples->v[k] : "", EXAMPLE_MAX, out);
        buf_putc(out, '\n');
    }
    if (*existing) {
        buf_puts(out, agent_existing);
        buf_puts(out, existing);
    }
    buf_puts(out, agent_request);
    if (*existing)
        buf_puts(out, agent_note);
    if (project)
        buf_printf(out, "\n%s", author_scope_note);
}

/* The end of text, scrubbed of secret-looking words: it comes from a model and goes to disk. */
static void log_tail(struct term *log, const char *what, const struct buf *text)
{
    struct buf clean = BUF_INIT;
    entry_scrub(buf_str(text), &clean);
    size_t n = clean.len;
    while (n && isspace((unsigned char)clean.ptr[n - 1]))
        n--;
    size_t from = n > LOG_TAIL_MAX ? n - LOG_TAIL_MAX : 0;
    term_line(log, "%s: %.*s", what, (int)(n - from), clean.ptr + from);
    buf_free(&clean);
}

/* Resume the session headless, without tools, hooks or MCP, and take the entries it writes. */
static void agent_entries(struct author *a, sqlite3 *db, const struct config *cfg,
                          const char *session, const struct worth_list *q, struct term *log)
{
    struct buf prompt = BUF_INIT, out = BUF_INIT, errout = BUF_INIT, e = BUF_INIT;
    struct buf existing = BUF_INIT;
    struct strlist sigs = STRLIST_INIT, examples = STRLIST_INIT, tools = STRLIST_INIT;
    struct view v;
    for (size_t k = 0; k < q->n; k++) {
        strlist_add(&tools, q->v[k].tool);
        if (k < AGENT_MAX_SIGS) {
            strlist_push(&sigs, q->v[k].fine);
            strlist_push(&examples, q->v[k].example);
        }
    }
    kbset_view(a->kbs, &v);
    author_list_entries(&v, &tools, &existing);
    view_free(&v);
    hook_agent_prompt(&sigs, &examples, buf_str(&existing), a->kbs->has_project, &prompt);

    const char *argv[] = {cfg->claude,
                          "-p",
                          prompt.ptr,
                          "--resume",
                          session,
                          "--fork-session",
                          "--no-session-persistence",
                          "--tools",
                          "",
                          "--strict-mcp-config",
                          "--settings",
                          "{\"disableAllHooks\":true}",
                          NULL};
    struct proc p = {argv, NULL, 0, HOOK_AGENT_TIMEOUT};
    int status = 0;

    /* Should the run's own hooks fire anyway, they must not capture or author again. */
    const char *was = getenv("VADE_DISABLE");
    char *saved = was ? xstrdup(was) : NULL;
    setenv("VADE_DISABLE", "1", 1);
    int rc = proc_run(&p, &out, &errout, &status, &e);
    if (saved)
        setenv("VADE_DISABLE", saved, 1);
    else
        unsetenv("VADE_DISABLE");
    free(saved);

    term_line(log, "asking %s for entries on %zu signature%s", cfg->claude, sigs.n,
              sigs.n == 1 ? "" : "s");
    if (rc != 0) {
        term_say(log, "%s", e.ptr);
    } else if (status != 0) {
        buf_printf(&e, "%s exited with status %d", cfg->claude, status);
        log_tail(log, e.ptr, &errout);
    } else if (author_reply(a, db, buf_str(&out), &sigs, log) == 0) {
        log_tail(log, "no entries", &out);
    }
    strlist_free(&sigs);
    strlist_free(&examples);
    strlist_free(&tools);
    buf_free(&existing);
    buf_free(&prompt);
    buf_free(&out);
    buf_free(&errout);
    buf_free(&e);
}

/* Draft what the session still leaves undocumented with the configured model. */
static int model_entries(struct author *a, sqlite3 *db, const char *session, struct term *log)
{
    struct worth_list q = {NULL, 0, 0};
    struct strlist sigs = STRLIST_INIT;
    struct buf e = BUF_INIT;
    int rc = worth_session(db, a->kbs, session, &q, &e);
    if (rc != 0) {
        term_say(log, "%s", e.ptr);
    } else {
        worth_sigs(&q, &sigs);
        rc = author_write(a, db, &sigs, 0, log, log);
    }
    worth_list_free(&q);
    strlist_free(&sigs);
    buf_free(&e);
    return rc;
}

int hook_session_end(const char *session, const char *cwd, int agent, FILE *f)
{
    struct term t, *log = &t;
    char when[32], today[16];
    term_open(&t, f);
    time_t now = time(NULL);
    struct tm tm;
    int dated = localtime_r(&now, &tm) != NULL;
    if (!dated || strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &tm) == 0)
        snprintf(when, sizeof when, "?");
    if (!dated || strftime(today, sizeof today, "%Y-%m-%d", &tm) == 0)
        snprintf(today, sizeof today, "1970-01-01");
    term_line(log, "== %s session %s", when, session);
    if (cwd && *cwd && chdir(cwd) != 0)
        term_say(log, "cannot enter %s: %s", cwd, strerror(errno));

    struct worth_list q = {NULL, 0, 0};
    struct config cfg;
    struct kbset kbs;
    struct model model;
    sqlite3 *db = NULL;
    struct buf e = BUF_INIT;
    int opened = 0, has_model = 0;
    memset(&kbs, 0, sizeof kbs);
    memset(&model, 0, sizeof model);
    int rc = config_load(&cfg, &e);
    if (rc == 0) {
        rc = kbset_open(&kbs, cwd, &e);
        opened = rc == 0;
    }
    if (rc == 0 && !kbs.has_global && !kbs.has_project) {
        term_say(log, "no knowledge base yet; run 'vade init' to start one");
        rc = 1;
    }
    if (rc == 0 && (capture_open(&db, &e) != 0 || worth_session(db, &kbs, session, &q, &e) != 0))
        rc = -1;
    if (rc < 0)
        term_say(log, "%s", e.ptr);
    else if (rc == 0 && q.n == 0)
        term_line(log, "nothing to write: the session ran nothing new that needs an entry");

    if (rc == 0 && q.n > 0) {
        struct author a = {
            .kbs = &kbs,
            .target = kbs.has_global ? &kbs.global : &kbs.project,
            .today = today,
            .review_global = cfg.review,
            .review_project = cfg.project_review,
            .route = 1,
        };
        if (agent)
            agent_entries(&a, db, &cfg, session, &q, log);
        buf_reset(&e);
        int m = model_init(&model, &cfg, &e);
        has_model = m == 0;
        if (has_model) {
            a.model = &model;
            rc = model_entries(&a, db, session, log);
        } else if (m > 0) {
            term_line(log, "no drafts: no model is configured in config.toml");
        } else {
            term_say(log, "config.toml: %s", e.ptr);
            rc = -1;
        }
    }
    fflush(f);
    if (has_model)
        model_free(&model);
    sqlite3_close(db);
    if (opened)
        kbset_free(&kbs);
    config_free(&cfg);
    worth_list_free(&q);
    buf_free(&e);
    return rc < 0 ? -1 : 0;
}
