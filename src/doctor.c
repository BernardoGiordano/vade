#include "doctor.h"

#include "author.h"
#include "config.h"
#include "harness.h"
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

/* json_type is evaluated only on valid text, which never gives NULL. ?2 is the off switch. */
static const char shape_sql[] = "SELECT CASE WHEN json_valid(?1) THEN json_type(?1) END,"
                                " CASE WHEN json_valid(?1) THEN json_type(?1, ?2) END";

static const char *col(sqlite3_stmt *st, int i)
{
    return (const char *)sqlite3_column_text(st, i);
}

/* What a row calls one of the events vade hooks, or NULL when it has no such event. */
static const char *event_name(const struct harness *h, enum doctor_event ev)
{
    return ev == DOCTOR_POST ? h->after : ev == DOCTOR_FAILURE ? h->failed : h->end;
}

static int event_index(const struct harness *h, const char *name)
{
    for (int k = 0; k < DOCTOR_EVENTS; k++) {
        const char *ev = event_name(h, (enum doctor_event)k);
        if (name && ev && strcmp(name, ev) == 0)
            return k;
    }
    return -1;
}

static int is_assignment(const char *w)
{
    size_t n = strspn(w, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_");
    return n > 0 && w[n] == '=' && !isdigit((unsigned char)w[0]);
}

/*
 * The program that a "<vade> hook <harness>" command runs, past any leading
 * assignments, and where it sits in cmd. Returns -1 when cmd is some other command.
 */
static int vade_hook_program(const char *cmd, const char *harness, struct doctor_hook *h,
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

/* A group's matcher selects the tool. type is the matcher's JSON type, NULL when absent. */
static int matches_tool(const char *type, const char *m, const char *tool)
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
        hit = regexec(&rx, tool, 0, NULL, 0) == 0;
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

int doctor_hooks_read(sqlite3 *db, const struct harness *harness, const char *settings,
                      const char *vade, struct doctor_hooks *hs, struct buf *err)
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
        h.event = (enum doctor_event)ev;
        h.bash = ev == DOCTOR_END || matches_tool(col(st, 1), col(st, 2), harness->shell_tool);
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

/* What one harness's files show. */
struct look {
    int found;             /* its home or a project file exists */
    int on[DOCTOR_EVENTS]; /* the events a vade hook covers */
    struct buf user;       /* its file in its home, as a person would write it */
    struct buf hooked;     /* the file with a vade hook that changed last */
    time_t changed;        /* and when */
};

static void look_free(struct look *lk)
{
    buf_free(&lk->user);
    buf_free(&lk->hooked);
}

/* Report the vade hooks in one file, and mark what they cover. */
static void settings_hooks(struct report *r, sqlite3 *db, const struct harness *harness,
                           const char *path, const char *text, const char *vade, struct look *lk)
{
    struct doctor_hooks hs;
    struct stat st;
    struct buf ours = BUF_INIT, e = BUF_INIT;
    if (doctor_hooks_read(db, harness, text, vade, &hs, &e) != 0) {
        say(r, DOCTOR_FAIL, "settings", "%s: %s", path, e.ptr);
        buf_free(&e);
        return;
    }
    int marked = 0;
    for (size_t k = 0; k < hs.n; k++) {
        const struct doctor_hook *h = &hs.v[k];
        const char *ev = event_name(harness, h->event);
        if (!h->bash) {
            say(r, DOCTOR_WARN, "settings", "%s: the %s hook that runs vade matches '%s', not %s",
                path, ev, h->matcher, harness->shell_tool);
            continue;
        }
        switch (h->runs) {
        case DOCTOR_RUNS_THIS:
            marked = lk->on[h->event] = 1;
            buf_printf(&ours, "%s%s", ours.len ? ", " : "", ev);
            break;
        case DOCTOR_RUNS_OTHER:
            marked = lk->on[h->event] = 1;
            say(r, DOCTOR_WARN, "settings", "%s: %s runs %s, not this vade (%s)", path, ev,
                h->resolved, vade);
            break;
        case DOCTOR_RUNS_MISSING:
            say(r, DOCTOR_FAIL, "settings", "%s: %s runs %s, which is not an executable file", path,
                ev, h->program);
            break;
        case DOCTOR_RUNS_UNKNOWN:
            marked = lk->on[h->event] = 1;
            say(r, DOCTOR_WARN, "settings", "%s: %s runs %s, which vade doctor cannot resolve",
                path, ev, h->program);
            break;
        }
    }
    if (ours.len)
        say(r, DOCTOR_OK, "settings", "%s runs this vade on %s", path, ours.ptr);
    else if (!hs.n)
        say(r, DOCTOR_OK, "settings", "%s has no vade hooks", path);
    if (marked && stat(path, &st) == 0 && st.st_mtime >= lk->changed) {
        lk->changed = st.st_mtime;
        buf_reset(&lk->hooked);
        buf_puts(&lk->hooked, path);
    }
    doctor_hooks_free(&hs);
    buf_free(&ours);
}

/* Check one file. One that does not exist says nothing. */
static void settings_file(struct report *r, sqlite3 *db, const struct harness *h, const char *path,
                          const char *vade, struct look *lk)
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
        sqlite3_bind_text(st, 2, h->disable_key, -1, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW) {
            type = col(st, 0) ? xstrdup(col(st, 0)) : NULL;
            disable = col(st, 1) ? xstrdup(col(st, 1)) : NULL;
        }
    }
    sqlite3_finalize(st);

    long long line, column;
    if (!type && doctor_json_error(db, buf_str(&text), &line, &column) == 0)
        say(r, DOCTOR_FAIL, "settings",
            "%s is not valid JSON at line %lld, column %lld, so %s ignores all of it", path, line,
            column, h->label);
    else if (!type)
        say(r, DOCTOR_FAIL, "settings",
            "%s is not valid JSON, so %s ignores all of it; JSON allows no comments or "
            "trailing commas",
            path, h->label);
    else if (strcmp(type, "object") != 0)
        say(r, DOCTOR_FAIL, "settings", "%s holds JSON but not an object", path);
    else if (disable && strcmp(disable, "true") == 0)
        say(r, DOCTOR_FAIL, "settings", "%s sets %s, so %s runs no hooks", path,
            h->disable_key + strlen("$."), h->label);
    else
        settings_hooks(r, db, h, path, text.ptr, vade, lk);
    free(type);
    free(disable);
    buf_free(&text);
}

/* Read the files the row names, reporting each to r. A home that is not there is no finding. */
static void read_settings(struct report *r, sqlite3 *db, const struct doctor_env *env,
                          const struct harness *h, struct look *lk)
{
    struct buf home = BUF_INIT, path = BUF_INIT;
    struct stat st;
    memset(lk, 0, sizeof *lk);
    int known = harness_home(h, &home) == 0;
    if (known) {
        lk->found = stat(home.ptr, &st) == 0 && S_ISDIR(st.st_mode);
        buf_printf(&lk->user, "%s/%s", home.ptr, h->hooks_file);
        settings_file(r, db, h, lk->user.ptr, env->vade, lk);
    } else {
        buf_printf(&lk->user, "~/%s/%s", h->home, h->hooks_file);
    }
    for (size_t k = 0; env->cwd && k < HARNESS_PROJECT_FILES && h->project_files[k]; k++) {
        buf_reset(&path);
        buf_printf(&path, "%s/%s", env->cwd, h->project_files[k]);
        if (known && same_file(path.ptr, lk->user.ptr))
            continue;
        lk->found |= access(path.ptr, F_OK) == 0;
        settings_file(r, db, h, path.ptr, env->vade, lk);
    }
    buf_free(&home);
    buf_free(&path);
}

/* What the log shows of one harness and of the others. */
struct log_seen {
    const char *self;
    long long self_last_ms;
    long long others; /* captures from other agents, not counting the person's own shell */
    long long total;
};

static void note_agent(const char *agent, long long count, long long last_ms, void *ud)
{
    struct log_seen *seen = ud;
    seen->total += count;
    if (strcmp(agent, seen->self) == 0)
        seen->self_last_ms = last_ms;
    else if (strcmp(agent, LOGDB_AGENT_USER) != 0)
        seen->others += count;
}

/* A log that is missing or unreadable reads as empty; the captures link reports it. */
static void log_read(const char *self, struct log_seen *seen)
{
    struct buf path = BUF_INIT, e = BUF_INIT;
    sqlite3 *db = NULL;
    memset(seen, 0, sizeof *seen);
    seen->self = self;
    if (vade_home(&path) == 0) {
        buf_puts(&path, "/log.db");
        if (access(path.ptr, F_OK) == 0 && logdb_open_readonly(path.ptr, &db, &e) == 0)
            logdb_agents(db, note_agent, seen, &e);
    }
    sqlite3_close(db);
    buf_free(&path);
    buf_free(&e);
}

/* The hooks to add by hand to a harness vade setup does not serve, one key a line. */
static void hooks_by_hand(struct report *r, sqlite3 *db, const struct doctor_env *env,
                          const struct harness *h, const struct look *lk)
{
    const char *events[DOCTOR_EVENTS], *matchers[DOCTOR_EVENTS];
    size_t n = 0;
    for (int ev = 0; ev < DOCTOR_EVENTS; ev++) {
        if (event_name(h, (enum doctor_event)ev)) {
            events[n] = event_name(h, (enum doctor_event)ev);
            matchers[n++] = ev == DOCTOR_END ? NULL : h->shell_tool;
        }
    }

    struct buf cmd = BUF_INIT;
    sqlite3_stmt *st = NULL;
    shell_quote(env->vade, &cmd);
    buf_printf(&cmd, " hook %s", h->name);
    more(r, "add vade's hooks to %s by hand:", lk->user.ptr);
    if (sqlite3_prepare_v2(db, "SELECT json_quote(?1)", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, cmd.ptr, -1, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW) {
            more(r, "{\"hooks\": {");
            for (size_t k = 0; k < n; k++) {
                struct buf match = BUF_INIT;
                if (matchers[k])
                    buf_printf(&match, "\"matcher\": \"%s\", ", matchers[k]);
                more(r, "  \"%s\": [{%s\"hooks\": [{\"type\": \"command\", \"command\": %s}]}]%s",
                     events[k], buf_str(&match), col(st, 0), k + 1 < n ? "," : "");
                buf_free(&match);
            }
            more(r, "}}");
        }
    }
    sqlite3_finalize(st);
    buf_free(&cmd);
}

/* Say which hooks a harness lacks, and how to add them. */
static void missing_hooks(struct report *r, sqlite3 *db, const struct doctor_env *env,
                          const struct harness *h, const struct look *lk, enum doctor_level missing)
{
    if (!lk->on[DOCTOR_POST] && !lk->on[DOCTOR_FAILURE] && !lk->on[DOCTOR_END]) {
        say(r, missing, "settings",
            "no settings file runs vade hook %s, so %s's commands are not captured", h->name,
            h->label);
        if (h->setup)
            more(r, "run '%s %s' to add vade's hooks to %s", env->vade, h->setup, lk->user.ptr);
        else
            hooks_by_hand(r, db, env, h, lk);
        return;
    }
    if (!lk->on[DOCTOR_POST])
        say(r, missing, "settings", "no %s hook runs vade, so %s are not captured", h->after,
            h->failed ? "commands that succeed" : "commands");
    if (h->failed && !lk->on[DOCTOR_FAILURE])
        say(r, DOCTOR_WARN, "settings",
            "no %s hook runs vade, so commands that fail are not captured", h->failed);
    if (h->end && !lk->on[DOCTOR_END])
        say(r, DOCTOR_WARN, "settings",
            "no %s hook runs vade, so sessions end without writing entries", h->end);
}

/*
 * A harness may skip a new or changed hook until a person trusts it, and keep
 * that to itself. A capture from a later second than the file's last change, which
 * is all the time a file keeps, shows the hook ran as it stands.
 */
static void trust_line(struct report *r, const struct harness *h, const struct look *lk)
{
    if (!h->trust || !lk->changed)
        return;
    struct log_seen seen;
    log_read(h->agent, &seen);
    if (seen.self_last_ms / 1000 > (long long)lk->changed) {
        say(r, DOCTOR_OK, "settings",
            "a %s command reached vade after %s last changed, so %s trusts its hook", h->label,
            lk->hooked.ptr, h->label);
        return;
    }
    say(r, DOCTOR_WARN, "settings",
        "%s skips new or changed hooks until you trust them, and no %s command has reached vade "
        "since %s last changed",
        h->label, h->label, lk->hooked.ptr);
    more(r, "run %s in %s to trust them; vade doctor cannot read that trust itself", h->trust,
         h->label);
}

static void harness_lines(struct report *r, sqlite3 *db, const struct doctor_env *env,
                          const struct harness *h, enum doctor_level missing)
{
    struct look lk;
    read_settings(r, db, env, h, &lk);
    missing_hooks(r, db, env, h, &lk, missing);
    trust_line(r, h, &lk);
    look_free(&lk);
}

/* Some other harness has a hook on a command event, or some other agent's commands are logged. */
static int captures_elsewhere(sqlite3 *db, const struct doctor_env *env, const struct harness *self)
{
    struct log_seen seen;
    log_read(self->agent, &seen);
    int found = seen.others > 0;
    for (size_t k = 0; !found && harness_at(k); k++) {
        struct report quiet = {NULL, DOCTOR_OK};
        struct look lk;
        if (harness_at(k) == self)
            continue;
        read_settings(&quiet, db, env, harness_at(k), &lk);
        found = lk.on[DOCTOR_POST] || lk.on[DOCTOR_FAILURE];
        look_free(&lk);
    }
    return found;
}

/* No harness here and nothing captured, so nothing can reach the log. */
static void nothing_captures(struct report *r)
{
    struct log_seen seen;
    log_read("", &seen);
    if (seen.total)
        return;
    say(r, DOCTOR_FAIL, "settings",
        "no agent vade can hook is on this machine, and nothing has been captured");
    for (size_t k = 0; harness_at(k); k++) {
        const struct harness *h = harness_at(k);
        struct buf home = BUF_INIT;
        if (harness_home(h, &home) != 0)
            buf_printf(&home, "~/%s", h->home);
        more(r, "vade looks for %s in %s", h->label, home.ptr);
        buf_free(&home);
    }
    more(r, "run 'vade shell-init zsh|bash' to log what you type, or point an agent's shell at "
            "vade-sh");
}

static sqlite3 *json_db(void)
{
    sqlite3 *db = NULL;
    if (sqlite3_open(":memory:", &db) == SQLITE_OK)
        return db;
    sqlite3_close(db);
    return NULL;
}

static enum doctor_presence presence(sqlite3 *db, const struct doctor_env *env,
                                     const struct harness *h)
{
    struct report quiet = {NULL, DOCTOR_OK};
    struct look lk;
    read_settings(&quiet, db, env, h, &lk);
    enum doctor_presence p = !lk.found ? DOCTOR_ABSENT
                             : lk.on[DOCTOR_POST] || lk.on[DOCTOR_FAILURE] || lk.on[DOCTOR_END]
                                 ? DOCTOR_HOOKED
                                 : DOCTOR_UNHOOKED;
    look_free(&lk);
    return p;
}

static void check_settings(struct report *r, const struct doctor_env *env)
{
    sqlite3 *db = json_db();
    if (!db) {
        say(r, DOCTOR_FAIL, "settings", "cannot open SQLite to read JSON");
        return;
    }
    int found = 0;
    for (size_t k = 0; harness_at(k); k++) {
        const struct harness *h = harness_at(k);
        if (presence(db, env, h) == DOCTOR_ABSENT)
            continue;
        found = 1;
        harness_lines(r, db, env, h, captures_elsewhere(db, env, h) ? DOCTOR_WARN : DOCTOR_FAIL);
    }
    if (!found)
        nothing_captures(r);
    sqlite3_close(db);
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
            "no model is set, so only an agent that resumes its session writes entries");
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
            say(r, DOCTOR_WARN, "session", "no session has ended through a vade hook yet");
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

enum doctor_level doctor_settings(const struct doctor_env *env, const struct harness *h,
                                  struct term *out)
{
    struct report r = {out, DOCTOR_OK};
    sqlite3 *db = json_db();
    if (db)
        harness_lines(&r, db, env, h, DOCTOR_FAIL);
    else
        say(&r, DOCTOR_FAIL, "settings", "cannot open SQLite to read JSON");
    sqlite3_close(db);
    return r.worst;
}

enum doctor_presence doctor_harness(const struct doctor_env *env, const struct harness *h)
{
    sqlite3 *db = json_db();
    enum doctor_presence p = db ? presence(db, env, h) : DOCTOR_ABSENT;
    sqlite3_close(db);
    return p;
}

enum doctor_level doctor_run(const struct doctor_env *env, struct term *out)
{
    struct report r = {out, DOCTOR_OK};
    check_settings(&r, env);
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
