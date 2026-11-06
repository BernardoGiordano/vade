#include "hook.h"

#include "author.h"
#include "cli.h"
#include "config.h"
#include "entry.h"
#include "kb.h"
#include "logdb.h"
#include "proc.h"
#include "sig.h"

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
    c->agent = xstrdup("user");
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

/* Copy text to out with every @NAME@ replaced by value. */
static void fill(const char *text, const char *name, const char *value, struct buf *out)
{
    size_t n = strlen(name);
    for (const char *p = text; *p;) {
        const char *at = strstr(p, name);
        if (!at) {
            buf_puts(out, p);
            break;
        }
        buf_put(out, p, (size_t)(at - p));
        buf_puts(out, value);
        p = at + n;
    }
}

int hook_shell_init(const char *shell, const char *vade, struct buf *out)
{
    const char *text = strcmp(shell, "zsh") == 0    ? zsh_init
                       : strcmp(shell, "bash") == 0 ? bash_init
                                                    : NULL;
    if (!text)
        return -1;
    struct buf q = BUF_INIT;
    shell_quote(vade, &q);
    fill(text, "@VADE@", q.ptr, out);
    buf_free(&q);
    return 0;
}

/* Claude Code setup -------------------------------------------------------- */

static const char claude_setup[] =
    "Add these hooks to ~/.claude/settings.json, or to a project's .claude/settings.json,\n"
    "next to any hooks already there:\n"
    "\n"
    "{\n"
    "  \"hooks\": {\n"
    "    \"PostToolUse\": [\n"
    "      {\"matcher\": \"Bash\", \"hooks\": [{\"type\": \"command\", \"command\": @CMD@}]}\n"
    "    ],\n"
    "    \"PostToolUseFailure\": [\n"
    "      {\"matcher\": \"Bash\", \"hooks\": [{\"type\": \"command\", \"command\": @CMD@}]}\n"
    "    ],\n"
    "    \"SessionEnd\": [\n"
    "      {\"hooks\": [{\"type\": \"command\", \"command\": @CMD@}]}\n"
    "    ]\n"
    "  }\n"
    "}\n"
    "\n"
    "Then let Claude Code read the knowledge base:\n"
    "\n"
    "  claude mcp add --scope user vade -- @VADE@ mcp\n"
    "\n"
    "The PostToolUse hooks log every Bash command. When a session ends, the\n"
    "SessionEnd hook resumes it in a headless Claude Code run that writes entries\n"
    "for what it left undocumented, then runs vade write --session for the rest.\n"
    "Add --no-agent to that hook's command to skip the Claude Code run.\n";

int hook_claude_setup(sqlite3 *db, const char *vade, struct buf *out, struct buf *err)
{
    struct buf path = BUF_INIT, cmd = BUF_INIT, step = BUF_INIT;
    shell_quote(vade, &path);
    buf_printf(&cmd, "%s hook claude-code", path.ptr);

    sqlite3_stmt *st = NULL;
    int rc = -1;
    if (sqlite3_prepare_v2(db, "SELECT json_quote(?1)", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, cmd.ptr, -1, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW) {
            fill(claude_setup, "@CMD@", col(st, 0), &step);
            fill(step.ptr, "@VADE@", path.ptr, out);
            rc = 0;
        }
    }
    if (rc != 0)
        buf_printf(err, "sqlite: %s", sqlite3_errmsg(db));
    sqlite3_finalize(st);
    buf_free(&path);
    buf_free(&cmd);
    buf_free(&step);
    return rc;
}

/* Session-end authoring ---------------------------------------------------- */

static const char agent_intro[] =
    "vade keeps my handbook of shell operations, one Markdown entry per operation,\n"
    "so I can run each one again without help. This session ran these operations,\n"
    "and the handbook has no entry for them yet:\n"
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
    "<host> or <branch>. If nothing is worth an entry, reply with only: NONE\n";

/* s on one line, cut to at most max bytes without splitting a UTF-8 character. */
static void one_line(const char *s, size_t max, struct buf *out)
{
    size_t n = strlen(s);
    if (n > max) {
        n = max;
        while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80)
            n--;
    }
    for (size_t k = 0; k < n; k++)
        buf_putc(out, strchr("\n\r\t", s[k]) ? ' ' : s[k]);
    if (n < strlen(s))
        buf_puts(out, "...");
}

void hook_agent_prompt(const struct strlist *sigs, const struct strlist *examples, struct buf *out)
{
    buf_puts(out, agent_intro);
    for (size_t k = 0; k < sigs->n; k++) {
        buf_printf(out, "  %s    ", sigs->v[k]);
        one_line(k < examples->n ? examples->v[k] : "", EXAMPLE_MAX, out);
        buf_putc(out, '\n');
    }
    buf_puts(out, agent_request);
}

struct queue {
    struct strlist sigs;
    struct strlist examples;
};

static int collect(const struct queue_item *it, void *ud)
{
    struct queue *q = ud;
    if (!sig_trivial(it->tool)) {
        strlist_push(&q->sigs, it->fine);
        strlist_push(&q->examples, it->example ? it->example : "");
    }
    return 0;
}

/* Undocumented signatures the session produced, most used first. Returns 1 with no base. */
static int session_queue(const char *session, const char *cwd, struct queue *q, struct buf *err)
{
    struct kbset kbs;
    sqlite3 *db = NULL;
    if (kbset_open(&kbs, cwd, err) != 0)
        return -1;
    int rc = kbs.has_global ? 0 : 1;
    if (rc == 0 && (capture_open(&db, err) != 0 || author_documented(db, &kbs, err) != 0 ||
                    logdb_queue(db, session, collect, q, err) != 0))
        rc = -1;
    sqlite3_close(db);
    kbset_free(&kbs);
    return rc;
}

static int run_vade(FILE *in, FILE *log, const char *const *args)
{
    int argc = 0;
    while (args[argc])
        argc++;
    char **argv = xreallocarray(NULL, (size_t)argc + 1, sizeof *argv);
    for (int k = 0; k < argc; k++)
        argv[k] = xstrdup(args[k]);
    argv[argc] = NULL;
    int rc = cli_main(argc, argv, in, log, log);
    for (int k = 0; k < argc; k++)
        free(argv[k]);
    free(argv);
    return rc;
}

/* The end of text, scrubbed of secret-looking words: it comes from a model and goes to disk. */
static void log_tail(FILE *log, const char *what, const struct buf *text)
{
    struct buf clean = BUF_INIT;
    entry_scrub(buf_str(text), &clean);
    size_t n = clean.len;
    while (n && isspace((unsigned char)clean.ptr[n - 1]))
        n--;
    size_t from = n > LOG_TAIL_MAX ? n - LOG_TAIL_MAX : 0;
    fprintf(log, "%s: %.*s\n", what, (int)(n - from), clean.ptr + from);
    buf_free(&clean);
}

/* Resume the session headless, without tools, hooks or MCP, and store the entries it writes. */
static void agent_entries(const struct config *cfg, const char *session, const struct queue *q,
                          FILE *log)
{
    struct buf prompt = BUF_INIT, out = BUF_INIT, errout = BUF_INIT, e = BUF_INIT;
    struct strlist sigs = STRLIST_INIT, examples = STRLIST_INIT;
    for (size_t k = 0; k < q->sigs.n && k < AGENT_MAX_SIGS; k++) {
        strlist_push(&sigs, q->sigs.v[k]);
        strlist_push(&examples, q->examples.v[k]);
    }
    hook_agent_prompt(&sigs, &examples, &prompt);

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

    fprintf(log, "asking %s for entries on %zu signature%s\n", cfg->claude, sigs.n,
            sigs.n == 1 ? "" : "s");
    if (rc != 0) {
        fprintf(log, "vade: %s\n", e.ptr);
    } else if (status != 0) {
        buf_printf(&e, "%s exited with status %d", cfg->claude, status);
        log_tail(log, e.ptr, &errout);
    } else {
        struct strlist parts = STRLIST_INIT;
        entry_split(out.ptr, &parts);
        if (parts.n == 0)
            log_tail(log, "no entries", &out);
        for (size_t k = 0; k < parts.n; k++) {
            FILE *in = fmemopen(parts.v[k], strlen(parts.v[k]), "r");
            if (!in) {
                fprintf(log, "vade: fmemopen: %s\n", strerror(errno));
                break;
            }
            static const char *const add[] = {"vade", "add", NULL};
            run_vade(in, log, add);
            fclose(in);
        }
        strlist_free(&parts);
    }
    strlist_free(&sigs);
    strlist_free(&examples);
    buf_free(&prompt);
    buf_free(&out);
    buf_free(&errout);
    buf_free(&e);
}

int hook_session_end(const char *session, const char *cwd, int agent, FILE *log)
{
    char when[32];
    time_t now = time(NULL);
    struct tm tm;
    if (!localtime_r(&now, &tm) || strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &tm) == 0)
        snprintf(when, sizeof when, "?");
    fprintf(log, "== %s session %s\n", when, session);
    if (cwd && *cwd && chdir(cwd) != 0)
        fprintf(log, "vade: cannot enter %s: %s\n", cwd, strerror(errno));

    struct queue q = {STRLIST_INIT, STRLIST_INIT};
    struct config cfg;
    struct buf e = BUF_INIT;
    int rc = config_load(&cfg, &e);
    if (rc == 0)
        rc = session_queue(session, cwd, &q, &e);
    if (rc < 0)
        fprintf(log, "vade: %s\n", e.ptr);
    else if (rc > 0)
        fputs("vade: no knowledge base yet; run 'vade init' to start one\n", log);
    else if (q.sigs.n == 0)
        fputs("nothing to write: the session left no undocumented operations\n", log);

    if (rc == 0 && q.sigs.n > 0) {
        if (agent)
            agent_entries(&cfg, session, &q, log);
        if (cfg.model) {
            const char *const args[] = {"vade", "write", "--session", session, NULL};
            rc = run_vade(stdin, log, args) == 0 ? 0 : -1;
        } else {
            fputs("vade write skipped: no model is configured in config.toml\n", log);
        }
    }
    fflush(log);
    config_free(&cfg);
    strlist_free(&q.sigs);
    strlist_free(&q.examples);
    buf_free(&e);
    return rc < 0 ? -1 : 0;
}
