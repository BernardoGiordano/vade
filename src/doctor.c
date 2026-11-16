#include "doctor.h"

#include "author.h"
#include "config.h"
#include "harness.h"
#include "install.h"
#include "kb.h"
#include "logdb.h"

#include <errno.h>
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
#define WRAP_DAYS    7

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

/* What one harness's files show. */
struct look {
    int found;              /* its home or a project file exists */
    int on[INSTALL_EVENTS]; /* the events a vade hook covers */
    struct buf user;        /* its file in its home, as a person would write it */
    struct buf hooked;      /* the file with a vade hook that changed last */
    time_t changed;         /* and when */
};

static void look_free(struct look *lk)
{
    buf_free(&lk->user);
    buf_free(&lk->hooked);
}

/* Report the vade hooks in one file, and mark what they cover. */
static void settings_hooks(struct report *r, const struct harness *harness, const char *path,
                           const struct install_hooks *hs, const char *vade, struct look *lk)
{
    struct stat st;
    struct buf ours = BUF_INIT;
    int marked = 0;
    for (size_t k = 0; k < hs->n; k++) {
        const struct install_hook *h = &hs->v[k];
        const char *ev = install_event_name(harness, h->event);
        if (!h->on_shell) {
            say(r, DOCTOR_WARN, "settings", "%s: the %s hook that runs vade matches '%s', not %s",
                path, ev, h->matcher, harness->shell_tool);
            continue;
        }
        switch (h->runs) {
        case INSTALL_RUNS_THIS:
            marked = lk->on[h->event] = 1;
            buf_printf(&ours, "%s%s", ours.len ? ", " : "", ev);
            break;
        case INSTALL_RUNS_OTHER:
            marked = lk->on[h->event] = 1;
            say(r, DOCTOR_WARN, "settings", "%s: %s runs %s, not this vade (%s)", path, ev,
                h->resolved, vade);
            break;
        case INSTALL_RUNS_MISSING:
            say(r, DOCTOR_FAIL, "settings", "%s: %s runs %s, which is not an executable file", path,
                ev, h->program);
            break;
        case INSTALL_RUNS_UNKNOWN:
            marked = lk->on[h->event] = 1;
            say(r, DOCTOR_WARN, "settings", "%s: %s runs %s, which vade doctor cannot resolve",
                path, ev, h->program);
            break;
        }
    }
    if (ours.len)
        say(r, DOCTOR_OK, "settings", "%s runs this vade on %s", path, ours.ptr);
    else if (!hs->n)
        say(r, DOCTOR_OK, "settings", "%s has no vade hooks", path);
    if (hs->stale)
        say(r, DOCTOR_WARN, "settings", "%s is not the text this vade writes; run '%s setup %s'",
            path, vade, harness->name);
    if (marked && stat(path, &st) == 0 && st.st_mtime >= lk->changed) {
        lk->changed = st.st_mtime;
        buf_reset(&lk->hooked);
        buf_puts(&lk->hooked, path);
    }
    buf_free(&ours);
}

/* Check one file. One that does not exist says nothing. */
static void settings_file(struct report *r, sqlite3 *db, const struct harness *h, const char *path,
                          const char *vade, struct look *lk)
{
    struct buf text = BUF_INIT, why = BUF_INIT;
    if (read_file(path, SETTINGS_MAX, &text) != 0) {
        if (errno != ENOENT && errno != ENOTDIR)
            say(r, DOCTOR_FAIL, "settings", "%s: %s", path, strerror(errno));
        buf_free(&text);
        return;
    }

    struct install_hooks hs;
    int rc = install_read(db, h, buf_str(&text), vade, &hs, &why);
    if (rc < 0)
        say(r, DOCTOR_FAIL, "settings", "%s: %s", path, why.ptr);
    else if (rc == 1)
        say(r, DOCTOR_FAIL, "settings", "%s %s, so %s ignores all of it", path, why.ptr, h->label);
    else if (rc == 2)
        say(r, DOCTOR_FAIL, "settings", "%s %s, so %s cannot read its hooks", path, why.ptr,
            h->label);
    else if (hs.disabled)
        say(r, DOCTOR_FAIL, "settings", "%s sets %s, so %s runs no hooks", path,
            h->disable_key + strlen("$."), h->label);
    else
        settings_hooks(r, h, path, &hs, vade, lk);
    if (rc == 0)
        install_hooks_free(&hs);
    buf_free(&text);
    buf_free(&why);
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

/* Say which hooks a harness lacks, and how to add them. */
static void missing_hooks(struct report *r, const struct doctor_env *env, const struct harness *h,
                          const struct look *lk, enum doctor_level missing)
{
    if (!lk->on[INSTALL_AFTER] && !lk->on[INSTALL_FAILED] && !lk->on[INSTALL_END]) {
        say(r, missing, "settings",
            "no settings file runs vade hook %s, so %s's commands are not captured", h->name,
            h->label);
        more(r, "run '%s setup %s' to add vade's hooks to %s", env->vade, h->name, lk->user.ptr);
        return;
    }
    if (!lk->on[INSTALL_AFTER])
        say(r, missing, "settings", "no %s hook runs vade, so %s are not captured", h->after,
            h->failed ? "commands that succeed" : "commands");
    if (h->failed && !lk->on[INSTALL_FAILED])
        say(r, DOCTOR_WARN, "settings",
            "no %s hook runs vade, so commands that fail are not captured", h->failed);
    if (h->end && !lk->on[INSTALL_END])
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
    missing_hooks(r, env, h, &lk, missing);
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
        if (harness_at(k) == self || !harness_captures(harness_at(k)))
            continue;
        read_settings(&quiet, db, env, harness_at(k), &lk);
        found = lk.on[INSTALL_AFTER] || lk.on[INSTALL_FAILED];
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
        if (harness_captures(h))
            more(r, "vade looks for %s in %s", h->label, home.ptr);
        buf_free(&home);
    }
    more(r, "run 'vade shell-init zsh|bash' to log what you type, or start an agent with "
            "'vade wrap <agent>'");
}

static sqlite3 *json_db(void)
{
    sqlite3 *db = NULL;
    if (sqlite3_open(":memory:", &db) == SQLITE_OK)
        return db;
    sqlite3_close(db);
    return NULL;
}

/* A reader is on this machine when its home is, and set up when its MCP file holds vade's server.
 */
static enum doctor_presence reader_presence(sqlite3 *db, const struct doctor_env *env,
                                            const struct harness *h)
{
    struct buf home = BUF_INIT, path = BUF_INIT, text = BUF_INIT, e = BUF_INIT;
    struct install_server sv;
    struct stat st;
    enum doctor_presence p = DOCTOR_ABSENT;
    memset(&sv, 0, sizeof sv);
    if (harness_mcp_home(h, &home) == 0 && stat(home.ptr, &st) == 0 && S_ISDIR(st.st_mode))
        p = DOCTOR_UNHOOKED;
    if (p && install_mcp_path(h, &path, &e) == 0 && read_file(path.ptr, SETTINGS_MAX, &text) == 0 &&
        install_server_read(db, h, text.ptr, env->vade, &sv, &e) == 0 && sv.found)
        p = DOCTOR_HOOKED;
    install_server_free(&sv);
    buf_free(&home);
    buf_free(&path);
    buf_free(&text);
    buf_free(&e);
    return p;
}

static enum doctor_presence presence(sqlite3 *db, const struct doctor_env *env,
                                     const struct harness *h)
{
    if (!harness_captures(h))
        return reader_presence(db, env, h);
    struct report quiet = {NULL, DOCTOR_OK};
    struct look lk;
    read_settings(&quiet, db, env, h, &lk);
    enum doctor_presence p = !lk.found ? DOCTOR_ABSENT
                             : lk.on[INSTALL_AFTER] || lk.on[INSTALL_FAILED] || lk.on[INSTALL_END]
                                 ? DOCTOR_HOOKED
                                 : DOCTOR_UNHOOKED;
    look_free(&lk);
    return p;
}

/* Whether a hooked harness also reads the knowledge base over MCP. */
static void check_mcp(struct report *r, sqlite3 *db, const struct harness *h)
{
    if (!h->binary || h->skill_file || !h->mcp_file)
        return;
    struct buf e = BUF_INIT;
    enum install_mcp_status status;
    if (install_mcp_status(db, h, &status, &e) != 0)
        say(r, DOCTOR_WARN, "mcp",
            "%s, so vade doctor cannot tell whether %s has registered "
            "vade's MCP server",
            e.ptr, h->label);
    else if (status == INSTALL_MCP_REGISTERED)
        say(r, DOCTOR_OK, "mcp", "vade's MCP server is registered with %s", h->label);
    else {
        say(r, DOCTOR_FAIL, "mcp",
            "vade's MCP server is not registered with %s, so %s never "
            "reads the knowledge base",
            h->label, h->label);
        more(r, "run 'vade setup %s' to register it", h->name);
    }
    buf_free(&e);
}

/* What vade's server in a reader's MCP file runs. */
static void server_lines(struct report *r, const struct harness *h, const char *path,
                         const struct install_server *sv, const char *vade)
{
    if (!sv->program) {
        say(r, DOCTOR_FAIL, "mcp", "vade's server in %s names no command, so %s cannot start it",
            path, h->label);
    } else if (sv->runs == INSTALL_RUNS_MISSING) {
        say(r, DOCTOR_FAIL, "mcp", "vade's server in %s runs %s, which is not an executable file",
            path, sv->program);
    } else if (!sv->serves) {
        say(r, DOCTOR_FAIL, "mcp",
            "vade's server in %s does not run vade mcp, so %s cannot read the knowledge base", path,
            h->label);
    } else if (sv->runs == INSTALL_RUNS_OTHER) {
        say(r, DOCTOR_WARN, "mcp", "vade's server in %s runs %s, not this vade (%s)", path,
            sv->resolved, vade);
    } else if (sv->runs == INSTALL_RUNS_UNKNOWN) {
        say(r, DOCTOR_WARN, "mcp", "vade's server in %s runs %s, which vade doctor cannot resolve",
            path, sv->program);
        return;
    } else {
        say(r, DOCTOR_OK, "mcp", "%s runs this vade's MCP server, as %s says", h->label, path);
        return;
    }
    more(r, "run 'vade setup %s' to point it at this vade", h->name);
}

/*
 * Whether a reader runs this vade's MCP server. One whose file holds no server
 * called vade says nothing, unless setup has just added it, when that fails.
 */
static void reader_lines(struct report *r, sqlite3 *db, const struct doctor_env *env,
                         const struct harness *h, int added)
{
    struct buf path = BUF_INIT, text = BUF_INIT, why = BUF_INIT;
    struct install_server sv;
    memset(&sv, 0, sizeof sv);
    if (install_mcp_path(h, &path, &why) != 0) {
        if (added)
            say(r, DOCTOR_FAIL, "mcp", "%s", why.ptr);
    } else if (read_file(path.ptr, SETTINGS_MAX, &text) != 0) {
        if (errno != ENOENT && errno != ENOTDIR)
            say(r, DOCTOR_FAIL, "mcp", "%s: %s", path.ptr, strerror(errno));
        else if (added)
            say(r, DOCTOR_FAIL, "mcp", "there is no %s, so %s never reads the knowledge base",
                path.ptr, h->label);
    } else {
        int rc = install_server_read(db, h, text.ptr, env->vade, &sv, &why);

        /* The agent may read more than JSON, so a file vade cannot parse may still hold vade. */
        if (rc < 0)
            say(r, DOCTOR_FAIL, "mcp", "%s: %s", path.ptr, why.ptr);
        else if (rc > 0 && (added || strstr(text.ptr, "\"vade\"")))
            say(r, DOCTOR_WARN, "mcp", "%s %s, so vade doctor cannot read vade's server there",
                path.ptr, why.ptr);
        else if (rc == 0 && sv.found)
            server_lines(r, h, path.ptr, &sv, env->vade);
        else if (rc == 0 && added)
            say(r, DOCTOR_FAIL, "mcp",
                "%s holds no server called vade, so %s never reads the knowledge base", path.ptr,
                h->label);
    }
    install_server_free(&sv);
    buf_free(&path);
    buf_free(&text);
    buf_free(&why);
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
        if (!harness_captures(h)) {
            reader_lines(r, db, env, h, 0);
            continue;
        }
        if (presence(db, env, h) == DOCTOR_ABSENT)
            continue;
        found = 1;
        harness_lines(r, db, env, h, captures_elsewhere(db, env, h) ? DOCTOR_WARN : DOCTOR_FAIL);
        if (presence(db, env, h) == DOCTOR_HOOKED)
            check_mcp(r, db, h);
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

struct wraps {
    struct report *r;
    long long since;
};

/* A recent vade wrap that left no capture. The agent's next run replaces it. */
static void wrap_line(const char *agent, long long ended_ms, int captured, void *ud)
{
    struct wraps *wraps = ud;
    char when[32];
    if (captured || ended_ms < wraps->since)
        return;
    format_time(ended_ms, when, sizeof when);
    say(wraps->r, DOCTOR_WARN, "captures", "vade wrap captured nothing from %s on %s", agent, when);
    more(wraps->r, "if it ran commands, it does not read $SHELL, so vade wrap cannot see them");
}

static void check_captures(struct report *r, const char *home, int disabled, long long now)
{
    struct buf path = BUF_INIT, e = BUF_INIT;
    sqlite3 *db = NULL;
    struct agents a = {r, 0};
    struct wraps wraps = {r, now - WRAP_DAYS * 86400000LL};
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

    /* A log no newer vade has written to has no wraps table, which reads as none. */
    if (db)
        logdb_wraps(db, wrap_line, &wraps, &e);
    sqlite3_close(db);
    buf_free(&path);
    buf_free(&e);
}

/* Knowledge base and config ------------------------------------------------ */

/* A base's entries and, for the global base, whether vade commits it where it sits. */
static void base_line(struct report *r, const struct kb *kb)
{
    struct buf where = BUF_INIT, top = BUF_INIT, e = BUF_INIT;
    enum kb_repo repo = KB_REPO_OWN;
    enum doctor_level lv = DOCTOR_OK;
    if (!kb->project && kb_repo(kb->root, &repo, &top, &e) != 0) {
        lv = DOCTOR_WARN;
        buf_printf(&where, "; %s, so vade cannot commit it", e.ptr);
    } else if (repo == KB_REPO_OUTER) {
        buf_printf(&where, ", inside the repository at %s, so vade commits none of it", top.ptr);
    } else if (repo == KB_REPO_NONE) {
        buf_puts(&where, ", outside git, so vade commits none of it");
    }
    say(r, lv, "base", "%s: %zu entr%s in %s%s", kb->scope, kb->n, kb->n == 1 ? "y" : "ies",
        kb->root, buf_str(&where));
    buf_free(&where);
    buf_free(&top);
    buf_free(&e);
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

/* Resume ------------------------------------------------------------------- */

/* What writes a harness's entries when a session ends, and which promise keeps it from resuming. */
static void resume_line(struct report *r, const struct harness *h, const struct config *cfg)
{
    if (cfg->resume && harness_resumes(h)) {
        say(r, DOCTOR_OK, "resume",
            "%s can resume a session with no tools, hooks or MCP, and saves nothing", h->label);
        return;
    }
    struct buf why = BUF_INIT;
    if (harness_resumes(h)) {
        buf_puts(&why, "config.toml sets resume = false");
    } else {
        buf_printf(&why, "a resumed %s session could still ", h->label);
        harness_unkept(h, &why);
    }
    if (cfg->model) {
        say(r, DOCTOR_OK, "resume", "%s, so the model alone drafts %s's entries", why.ptr,
            h->label);
    } else {
        say(r, DOCTOR_WARN, "resume", "%s, and no model is set, so %s's sessions write no entries",
            why.ptr, h->label);
        more(r, "set model in config.toml to draft them");
    }
    buf_free(&why);
}

/* A config.toml that cannot be read says nothing here; the config link reports it. */
static void check_resume(struct report *r, const struct doctor_env *env)
{
    struct config cfg;
    struct buf e = BUF_INIT;
    sqlite3 *db = json_db();
    int readable = config_load(&cfg, &e) == 0;
    for (size_t k = 0; db && readable && harness_at(k); k++)
        if (harness_captures(harness_at(k)) && presence(db, env, harness_at(k)) == DOCTOR_HOOKED)
            resume_line(r, harness_at(k), &cfg);
    config_free(&cfg);
    sqlite3_close(db);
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
    if (db && !harness_captures(h))
        reader_lines(&r, db, env, h, 1);
    else if (db)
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
        check_captures(&r, home.ptr, env->disabled, env->now_ms);
        check_base(&r, env->cwd);
        check_config(&r);
        check_resume(&r, env);
        check_session(&r, home.ptr);
        check_errors(&r, home.ptr, env->now_ms);
    }
    buf_free(&home);
    return r.worst;
}
