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
    "Add these hooks to ~/.claude/settings.json, or to a project's .claude/settings.json,\n"
    "next to any hooks already there:\n"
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

int hook_claude_setup(sqlite3 *db, const char *vade, int json, struct buf *out, struct buf *err)
{
    struct buf path = BUF_INIT, cmd = BUF_INIT, hooks = BUF_INIT, step = BUF_INIT;
    shell_quote(vade, &path);
    buf_printf(&cmd, "%s hook claude-code", path.ptr);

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
