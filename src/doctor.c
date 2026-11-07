#include "doctor.h"

#include "author.h"
#include "config.h"
#include "kb.h"
#include "lex.h"
#include "logdb.h"

#include <ctype.h>
#include <errno.h>
#include <regex.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define SETTINGS_MAX (16u << 20)
#define TAIL_MAX     (64u << 10)
#define SHOW_MAX     160
#define NOTES_MAX    8
#define ERRORS_SHOWN 3
#define ERROR_DAYS   7

/* Report ------------------------------------------------------------------- */

struct report {
    struct term *out;
    enum doctor_level worst;
};

static const char *const level_names[] = {"ok", "warn", "fail"};
static const enum term_tone level_tones[] = {TONE_GOOD, TONE_WARN, TONE_BAD};

/* Columns of a finding: its level, then the link it is about. */
#define LEVEL_WIDTH 4
#define LINK_WIDTH  8

static void say(struct report *r, enum doctor_level lv, const char *link, const char *fmt, ...)
    VADE_PRINTF(4, 5);
static void more(struct report *r, const char *fmt, ...) VADE_PRINTF(2, 3);

static void say(struct report *r, enum doctor_level lv, const char *link, const char *fmt, ...)
{
    va_list ap;
    struct buf msg = BUF_INIT;
    if (lv > r->worst)
        r->worst = lv;
    if (!r->out)
        return;
    va_start(ap, fmt);
    buf_vprintf(&msg, fmt, ap);
    va_end(ap);
    term_status(r->out, level_tones[lv], LEVEL_WIDTH, level_names[lv], "%-*s  %s", LINK_WIDTH, link,
                buf_str(&msg));
    buf_free(&msg);
}

/* A line under the one said last. */
static void more(struct report *r, const char *fmt, ...)
{
    va_list ap;
    struct buf msg = BUF_INIT;
    if (!r->out)
        return;
    va_start(ap, fmt);
    buf_vprintf(&msg, fmt, ap);
    va_end(ap);
    term_detail(r->out, LEVEL_WIDTH + LINK_WIDTH + 4, "%s", buf_str(&msg));
    buf_free(&msg);
}

static void format_time(long long ms, char *out, size_t cap)
{
    time_t t = (time_t)(ms / 1000);
    struct tm tm;
    if (!localtime_r(&t, &tm) || strftime(out, cap, "%Y-%m-%d %H:%M", &tm) == 0)
        snprintf(out, cap, "?");
}

static int same_file(const char *a, const char *b)
{
    struct stat sa, sb;
    return stat(a, &sa) == 0 && stat(b, &sb) == 0 && sa.st_dev == sb.st_dev &&
           sa.st_ino == sb.st_ino;
}

/* The end of the file at path, from the first line that starts inside its last cap bytes. */
static int read_tail(const char *path, size_t cap, struct buf *out)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    struct stat st;
    int cut = fstat(fileno(f), &st) == 0 && st.st_size > (off_t)cap &&
              fseeko(f, -(off_t)cap, SEEK_END) == 0;
    int rc = read_all(f, 2 * (size_t)cap, out);
    int saved = rc != 0 && ferror(f) ? errno : EFBIG;
    fclose(f);
    if (rc != 0) {
        errno = saved;
        return -1;
    }
    if (cut && out->len) {
        const char *nl = strchr(buf_str(out), '\n');
        size_t drop = nl ? (size_t)(nl - out->ptr) + 1 : out->len;
        memmove(out->ptr, out->ptr + drop, out->len - drop + 1);
        out->len -= drop;
    }
    return 0;
}

/* Settings ----------------------------------------------------------------- */

const char *const doctor_events[DOCTOR_EVENTS] = {"PostToolUse", "PostToolUseFailure",
                                                  "SessionEnd"};

/* Every hook, with its event, its group's matcher and its path. */
static const char hooks_sql[] =
    "SELECT e.key, json_type(?1, g.fullkey || '.matcher'),"
    " json_extract(?1, g.fullkey || '.matcher'), json_extract(?1, h.fullkey || '.type'),"
    " json_type(?1, h.fullkey || '.command'), json_extract(?1, h.fullkey || '.command'),"
    " h.fullkey"
    " FROM json_each(?1, '$.hooks') AS e, json_each(?1, e.fullkey) AS g,"
    " json_each(?1, g.fullkey || '.hooks') AS h";

/* json_type is evaluated only on valid text, which never gives NULL. */
static const char shape_sql[] = "SELECT CASE WHEN json_valid(?1) THEN json_type(?1) END,"
                                " CASE WHEN json_valid(?1) THEN json_type(?1, '$.disableAllHooks')"
                                " END";

static const char *col(sqlite3_stmt *st, int i)
{
    return (const char *)sqlite3_column_text(st, i);
}

static int event_index(const char *name)
{
    for (int k = 0; k < DOCTOR_EVENTS; k++)
        if (name && strcmp(name, doctor_events[k]) == 0)
            return k;
    return -1;
}

static int is_assignment(const char *w)
{
    size_t n = strspn(w, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_");
    return n > 0 && w[n] == '=' && !isdigit((unsigned char)w[0]);
}

/*
 * The program that a "<vade> hook claude-code" command runs, past any leading
 * assignments, and where it sits in cmd. Returns -1 when cmd is some other command.
 */
static int vade_hook_program(const char *cmd, struct doctor_hook *h, int *expands)
{
    struct lexed lx;
    const struct tok *w[3];
    size_t n = 0;
    lex(cmd, strlen(cmd), &lx);
    for (size_t k = 0; k < lx.len && n < 3 && lx.toks[k].kind == TOK_WORD; k++)
        if (n > 0 || !is_assignment(lx.toks[k].text))
            w[n++] = &lx.toks[k];
    int rc = n == 3 && strcmp(w[1]->text, "hook") == 0 && strcmp(w[2]->text, "claude-code") == 0
                 ? 0
                 : -1;
    if (rc == 0) {
        h->program = xstrdup(w[0]->text);
        h->start = w[0]->start;
        h->end = w[0]->end;
        *expands = w[0]->expands;
    }
    lex_free(&lx);
    return rc;
}

static enum doctor_runs program_runs(const char *prog, int expands, const char *vade,
                                     struct buf *path)
{
    if (expands) {
        buf_puts(path, prog);
        return DOCTOR_RUNS_UNKNOWN;
    }
    self_path(prog, path);
    if (access(path->ptr, X_OK) != 0)
        return DOCTOR_RUNS_MISSING;
    return same_file(path->ptr, vade) ? DOCTOR_RUNS_THIS : DOCTOR_RUNS_OTHER;
}

/* A group's matcher selects the Bash tool. type is the matcher's JSON type, NULL when absent. */
static int matches_bash(const char *type, const char *m)
{
    if (!type || strcmp(type, "null") == 0)
        return 1;
    if (strcmp(type, "text") != 0)
        return 0;
    if (!*m || strcmp(m, "*") == 0)
        return 1;
    struct buf re = BUF_INIT;
    regex_t rx;
    int hit = 0;
    buf_printf(&re, "^(%s)$", m);
    if (regcomp(&rx, re.ptr, REG_EXTENDED | REG_NOSUB) == 0) {
        hit = regexec(&rx, "Bash", 0, NULL, 0) == 0;
        regfree(&rx);
    }
    buf_free(&re);
    return hit;
}

void doctor_hooks_free(struct doctor_hooks *hs)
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

int doctor_hooks_read(sqlite3 *db, const char *settings, const char *vade, struct doctor_hooks *hs,
                      struct buf *err)
{
    memset(hs, 0, sizeof *hs);
    sqlite3_stmt *st = NULL;
    int rc = sqlite3_prepare_v2(db, hooks_sql, -1, &st, NULL);
    if (rc == SQLITE_OK)
        sqlite3_bind_text(st, 1, settings, -1, SQLITE_STATIC);
    while (rc == SQLITE_OK && (rc = sqlite3_step(st)) == SQLITE_ROW) {
        rc = SQLITE_OK;
        const char *type = col(st, 3), *ctype = col(st, 4), *cmd = col(st, 5);
        struct doctor_hook h;
        int ev = event_index(col(st, 0)), expands = 0;
        memset(&h, 0, sizeof h);
        if (!type)
            continue;
        if (ev < 0 || strcmp(type, "command") != 0 || !ctype || strcmp(ctype, "text") != 0 ||
            vade_hook_program(cmd, &h, &expands) != 0) {
            hs->others++;
            continue;
        }
        struct buf path = BUF_INIT;
        h.event = (enum doctor_event)ev;
        h.bash = ev == DOCTOR_END || matches_bash(col(st, 1), col(st, 2));
        h.at = xstrdup(col(st, 6));
        h.command = xstrdup(cmd);
        h.matcher = xstrdup(col(st, 2) ? col(st, 2) : col(st, 1) ? col(st, 1) : "");
        h.runs = program_runs(h.program, expands, vade, &path);
        h.resolved = buf_detach(&path);
        VEC_PUSH(hs->v, hs->n, hs->cap, h);
    }
    if (rc != SQLITE_DONE) {
        buf_printf(err, "sqlite: %s", sqlite3_errmsg(db));
        doctor_hooks_free(hs);
    }
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? 0 : -1;
}

int doctor_json_error(sqlite3 *db, const char *text, long long *line, long long *column)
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

/* Report the vade hooks in one settings file, marking the events they cover in on. */
static void settings_hooks(struct report *r, sqlite3 *db, const char *path, const char *text,
                           const char *vade, int on[DOCTOR_EVENTS])
{
    struct doctor_hooks hs;
    struct buf ours = BUF_INIT, e = BUF_INIT;
    if (doctor_hooks_read(db, text, vade, &hs, &e) != 0) {
        say(r, DOCTOR_FAIL, "settings", "%s: %s", path, e.ptr);
        buf_free(&e);
        return;
    }
    for (size_t k = 0; k < hs.n; k++) {
        const struct doctor_hook *h = &hs.v[k];
        const char *ev = doctor_events[h->event];
        if (!h->bash) {
            say(r, DOCTOR_WARN, "settings", "%s: the %s hook that runs vade matches '%s', not Bash",
                path, ev, h->matcher);
            continue;
        }
        switch (h->runs) {
        case DOCTOR_RUNS_THIS:
            on[h->event] = 1;
            buf_printf(&ours, "%s%s", ours.len ? ", " : "", ev);
            break;
        case DOCTOR_RUNS_OTHER:
            on[h->event] = 1;
            say(r, DOCTOR_WARN, "settings", "%s: %s runs %s, not this vade (%s)", path, ev,
                h->resolved, vade);
            break;
        case DOCTOR_RUNS_MISSING:
            say(r, DOCTOR_FAIL, "settings", "%s: %s runs %s, which is not an executable file", path,
                ev, h->program);
            break;
        case DOCTOR_RUNS_UNKNOWN:
            on[h->event] = 1;
            say(r, DOCTOR_WARN, "settings", "%s: %s runs %s, which vade doctor cannot resolve",
                path, ev, h->program);
            break;
        }
    }
    if (ours.len)
        say(r, DOCTOR_OK, "settings", "%s runs this vade on %s", path, ours.ptr);
    else if (!hs.n)
        say(r, DOCTOR_OK, "settings", "%s has no vade hooks", path);
    doctor_hooks_free(&hs);
    buf_free(&ours);
}

/* Check one settings file. One that does not exist says nothing. */
static void settings_file(struct report *r, sqlite3 *db, const char *path, const char *vade,
                          int on[DOCTOR_EVENTS])
{
    struct buf text = BUF_INIT;
    if (read_file(path, SETTINGS_MAX, &text) != 0) {
        if (errno != ENOENT && errno != ENOTDIR)
            say(r, DOCTOR_FAIL, "settings", "%s: %s", path, strerror(errno));
        buf_free(&text);
        return;
    }

    sqlite3_stmt *st = NULL;
    char *type = NULL, *disable = NULL;
    if (sqlite3_prepare_v2(db, shape_sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, buf_str(&text), -1, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW) {
            type = col(st, 0) ? xstrdup(col(st, 0)) : NULL;
            disable = col(st, 1) ? xstrdup(col(st, 1)) : NULL;
        }
    }
    sqlite3_finalize(st);

    long long line, column;
    if (!type && doctor_json_error(db, buf_str(&text), &line, &column) == 0)
        say(r, DOCTOR_FAIL, "settings",
            "%s is not valid JSON at line %lld, column %lld, so Claude Code ignores all of it",
            path, line, column);
    else if (!type)
        say(r, DOCTOR_FAIL, "settings",
            "%s is not valid JSON, so Claude Code ignores all of it; JSON allows no comments or "
            "trailing commas",
            path);
    else if (strcmp(type, "object") != 0)
        say(r, DOCTOR_FAIL, "settings", "%s holds JSON but not an object", path);
    else if (disable && strcmp(disable, "true") == 0)
        say(r, DOCTOR_FAIL, "settings", "%s sets disableAllHooks, so Claude Code runs no hooks",
            path);
    else
        settings_hooks(r, db, path, text.ptr, vade, on);
    free(type);
    free(disable);
    buf_free(&text);
}

static void check_settings(struct report *r, sqlite3 *db, const struct doctor_env *env)
{
    struct buf user = BUF_INIT, path = BUF_INIT;
    int on[DOCTOR_EVENTS] = {0};
    if (env->claude_dir) {
        buf_printf(&user, "%s/settings.json", env->claude_dir);
        settings_file(r, db, user.ptr, env->vade, on);
    }
    static const char *const project[] = {".claude/settings.json", ".claude/settings.local.json"};
    for (size_t k = 0; env->cwd && k < ARRAY_LEN(project); k++) {
        buf_reset(&path);
        buf_printf(&path, "%s/%s", env->cwd, project[k]);
        if (!user.len || !same_file(path.ptr, user.ptr))
            settings_file(r, db, path.ptr, env->vade, on);
    }

    if (!on[DOCTOR_POST] && !on[DOCTOR_FAILURE] && !on[DOCTOR_END]) {
        say(r, DOCTOR_FAIL, "settings",
            "no settings file runs vade hook claude-code, so Claude Code's commands are not "
            "captured");
        more(r, "run '%s setup claude-code' to add vade's hooks to %s", env->vade,
             user.len ? user.ptr : "~/.claude/settings.json");
    } else {
        if (!on[DOCTOR_POST])
            say(r, DOCTOR_FAIL, "settings",
                "no PostToolUse hook runs vade, so commands that succeed are not captured");
        if (!on[DOCTOR_FAILURE])
            say(r, DOCTOR_WARN, "settings",
                "no PostToolUseFailure hook runs vade, so commands that fail are not captured");
        if (!on[DOCTOR_END])
            say(r, DOCTOR_WARN, "settings",
                "no SessionEnd hook runs vade, so sessions end without writing entries");
    }
    buf_free(&user);
    buf_free(&path);
}

/* Captures ----------------------------------------------------------------- */

struct agents {
    struct report *r;
    int n;
};

static void agent_line(const char *agent, long long count, long long last_ms, void *ud)
{
    struct agents *a = ud;
    char when[32];
    format_time(last_ms, when, sizeof when);
    say(a->r, DOCTOR_OK, "captures", "%s: %lld command%s, the last on %s", agent, count,
        count == 1 ? "" : "s", when);
    a->n++;
}

static void check_captures(struct report *r, const char *home, int disabled)
{
    struct buf path = BUF_INIT, e = BUF_INIT;
    sqlite3 *db = NULL;
    struct agents a = {r, 0};
    buf_printf(&path, "%s/log.db", home);
    if (disabled)
        say(r, DOCTOR_WARN, "captures",
            "VADE_DISABLE is set here, so vade hook and vade-sh capture nothing where it is set");
    if (access(path.ptr, F_OK) != 0)
        say(r, DOCTOR_WARN, "captures", "no %s yet, so vade has captured nothing", path.ptr);
    else if (logdb_open_readonly(path.ptr, &db, &e) != 0 ||
             logdb_agents(db, agent_line, &a, &e) != 0)
        say(r, DOCTOR_FAIL, "captures", "%s: %s", path.ptr, e.ptr);
    else if (a.n == 0)
        say(r, DOCTOR_WARN, "captures", "%s holds no captures yet", path.ptr);
    sqlite3_close(db);
    buf_free(&path);
    buf_free(&e);
}

/* Knowledge base and config ------------------------------------------------ */

static void base_line(struct report *r, const struct kb *kb)
{
    say(r, DOCTOR_OK, "base", "%s: %zu entr%s in %s", kb->scope, kb->n, kb->n == 1 ? "y" : "ies",
        kb->root);
}

static void check_base(struct report *r, const char *cwd)
{
    struct kbset kbs;
    struct buf e = BUF_INIT;
    if (kbset_open(&kbs, cwd, &e) != 0) {
        say(r, DOCTOR_FAIL, "base", "%s", e.ptr);
    } else {
        if (kbs.has_project)
            base_line(r, &kbs.project);
        if (kbs.has_global)
            base_line(r, &kbs.global);
        if (!kbs.has_global && !kbs.has_project)
            say(r, DOCTOR_FAIL, "base",
                "no knowledge base, so session end has nowhere to write; run 'vade init'");
        kbset_free(&kbs);
    }
    buf_free(&e);
}

static void check_config(struct report *r)
{
    struct config cfg;
    struct buf e = BUF_INIT;
    if (config_load(&cfg, &e) != 0)
        say(r, DOCTOR_FAIL, "config", "config.toml: %s", e.ptr);
    else if (cfg.model)
        say(r, DOCTOR_OK, "config", "model %s drafts entries", cfg.model);
    else
        say(r, DOCTOR_OK, "config",
            "no model is set, so only the session-end Claude Code run "
            "writes entries");
    config_free(&cfg);
    buf_free(&e);
}

/* Session end -------------------------------------------------------------- */

/* The outcome named by the first n bytes of line, as author.c logs it, or -1. */
static int outcome_of(const char *line, size_t n, const char *const *names, int count)
{
    for (int k = 0; k < count; k++)
        if (strlen(names[k]) == n && strncmp(line, names[k], n) == 0)
            return k;
    return -1;
}

/* A line that reports something going wrong rather than what was written. */
static int is_problem(const char *line)
{
    return (strncmp(line, "vade:", 5) == 0 && strncmp(line, "vade: redacted ", 15) != 0) ||
           strstr(line, " exited with status ") != NULL;
}

static void check_session(struct report *r, const char *home)
{
    const char *names[AUTHOR_ALIASED + 2];
    long long counts[ARRAY_LEN(names)] = {0};
    int nnames = 0;
    for (int o = AUTHOR_KNOWN; o <= AUTHOR_ALIASED; o++)
        names[nnames++] = author_outcome_name((enum author_outcome)o);
    names[nnames++] = "declined";

    struct buf path = BUF_INIT, text = BUF_INIT, line = BUF_INIT;
    struct strlist notes = STRLIST_INIT;
    buf_printf(&path, "%s/authoring.log", home);
    if (read_tail(path.ptr, TAIL_MAX, &text) != 0) {
        if (errno == ENOENT)
            say(r, DOCTOR_WARN, "session", "no session has ended through the SessionEnd hook yet");
        else
            say(r, DOCTOR_FAIL, "session", "%s: %s", path.ptr, strerror(errno));
        goto done;
    }
    if (!text.len) {
        say(r, DOCTOR_WARN, "session", "%s records no session end yet", path.ptr);
        goto done;
    }

    const char *block = NULL;
    for (const char *p = text.ptr; *p; p += strcspn(p, "\n") + (p[strcspn(p, "\n")] == '\n'))
        if (strncmp(p, "== ", 3) == 0)
            block = p;
    if (!block) {
        say(r, DOCTOR_WARN, "session", "%s records no session end yet", path.ptr);
        goto done;
    }

    enum doctor_level lv = DOCTOR_OK;
    size_t head = strcspn(block, "\n"), counts_at = 0;
    int counted = 0;
    for (const char *p = block + head + (block[head] == '\n'); *p;) {
        size_t n = strcspn(p, "\n");
        int o = outcome_of(p, strcspn(p, " \n"), names, nnames);
        buf_reset(&line);
        buf_put(&line, p, n);
        if (o >= 0) {
            if (!counted++) {
                counts_at = notes.n;
                strlist_push(&notes, "");
            }
            counts[o]++;
        } else if (n) {
            struct buf cut = BUF_INIT;
            one_line(line.ptr, SHOW_MAX, &cut);
            strlist_push(&notes, cut.ptr);
            buf_free(&cut);
            if (is_problem(line.ptr))
                lv = DOCTOR_WARN;
        }
        p += n + (p[n] == '\n');
    }
    if (counted) {
        struct buf sum = BUF_INIT;
        for (int k = 0; k < nnames; k++)
            if (counts[k])
                buf_printf(&sum, "%s%s %lld", sum.len ? ", " : "", names[k], counts[k]);
        free(notes.v[counts_at]);
        notes.v[counts_at] = buf_detach(&sum);
    }

    say(r, lv, "session", "%.*s", (int)(head - 3), block + 3);
    for (size_t k = 0; k < notes.n && k < NOTES_MAX; k++)
        more(r, "%s", notes.v[k]);
    if (notes.n > NOTES_MAX)
        more(r, "and %zu more lines in %s", notes.n - NOTES_MAX, path.ptr);
done:
    strlist_free(&notes);
    buf_free(&path);
    buf_free(&text);
    buf_free(&line);
}

/* Errors ------------------------------------------------------------------- */

static void check_errors(struct report *r, const char *home, long long now)
{
    struct buf path = BUF_INIT, text = BUF_INIT;
    const char *shown[ERRORS_SHOWN];
    long long when[ERRORS_SHOWN];
    long long since = now - ERROR_DAYS * 86400000LL;
    int recent = 0;
    buf_printf(&path, "%s/errors.log", home);
    if (read_tail(path.ptr, TAIL_MAX, &text) != 0) {
        if (errno == ENOENT)
            say(r, DOCTOR_OK, "errors", "none recorded");
        else
            say(r, DOCTOR_FAIL, "errors", "%s: %s", path.ptr, strerror(errno));
        goto done;
    }

    /* Each line reads "<ms> <who>: <message>". */
    for (char *p = text.ptr; p && *p;) {
        size_t n = strcspn(p, "\n");
        char *end;
        long long ms = strtoll(p, &end, 10);
        int last = p[n] == '\0';
        p[n] = '\0';
        if (end != p && *end == ' ' && ms >= since) {
            shown[recent % ERRORS_SHOWN] = end + 1;
            when[recent % ERRORS_SHOWN] = ms;
            recent++;
        }
        p += n + !last;
    }
    if (recent == 0) {
        say(r, DOCTOR_OK, "errors", "none in the last %d days", ERROR_DAYS);
        goto done;
    }
    say(r, DOCTOR_WARN, "errors", "%d in the last %d days in %s; the latest:", recent, ERROR_DAYS,
        path.ptr);
    for (int k = recent > ERRORS_SHOWN ? recent - ERRORS_SHOWN : 0; k < recent; k++) {
        char at[32];
        struct buf cut = BUF_INIT;
        format_time(when[k % ERRORS_SHOWN], at, sizeof at);
        one_line(shown[k % ERRORS_SHOWN], SHOW_MAX, &cut);
        more(r, "%s  %s", at, cut.ptr);
        buf_free(&cut);
    }
done:
    buf_free(&path);
    buf_free(&text);
}

/* Entry -------------------------------------------------------------------- */

enum doctor_level doctor_settings(const struct doctor_env *env, struct term *out)
{
    struct report r = {out, DOCTOR_OK};
    sqlite3 *db = NULL;
    if (sqlite3_open(":memory:", &db) == SQLITE_OK)
        check_settings(&r, db, env);
    else
        say(&r, DOCTOR_FAIL, "settings", "cannot open SQLite to read JSON");
    sqlite3_close(db);
    return r.worst;
}

enum doctor_level doctor_run(const struct doctor_env *env, struct term *out)
{
    struct report r = {out, doctor_settings(env, out)};
    struct buf home = BUF_INIT;
    if (vade_home(&home) != 0) {
        say(&r, DOCTOR_FAIL, "captures", "neither VADE_HOME nor HOME is set");
    } else {
        check_captures(&r, home.ptr, env->disabled);
        check_base(&r, env->cwd);
        check_config(&r);
        check_session(&r, home.ptr);
        check_errors(&r, home.ptr, env->now_ms);
    }
    buf_free(&home);
    return r.worst;
}
