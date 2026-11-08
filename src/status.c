#include "status.h"

#include "config.h"
#include "digest.h"
#include "harness.h"
#include "kb.h"
#include "logdb.h"
#include "quiz.h"
#include "worth.h"

#include <stdint.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The width of a part's name: capture, digest. */
#define PART_WIDTH  7
#define EXAMPLE_MAX 48

struct status {
    enum doctor_level chain;        /* doctor's verdict on the whole chain */
    int any_harness;                /* some harness is on this machine */
    const struct harness *unhooked; /* one without vade's hooks, first one vade setup serves */
    struct buf setup, setup_what;   /* that command for it, and what it does */
    long long captured, yours, last_ms;
    int has_model;

    struct kbset kbs;
    struct view v;
    struct buf kb_error;

    struct worth_list queue;
    struct digest_picks picks;
    char week[DIGEST_WEEK_SIZE];
    int digest_ready, digest_shown;
    size_t due;
    struct buf log_error; /* why the queue, the digest and the quiz could not be read */
};

static void format_time(long long ms, char *out, size_t cap)
{
    time_t t = (time_t)(ms / 1000);
    struct tm tm;
    if (!localtime_r(&t, &tm) || strftime(out, cap, "%Y-%m-%d %H:%M", &tm) == 0)
        snprintf(out, cap, "?");
}

static void count_agent(const char *agent, long long count, long long last_ms, void *ud)
{
    struct status *s = ud;
    s->captured += count;
    if (strcmp(agent, LOGDB_AGENT_USER) == 0)
        s->yours += count;
    if (last_ms > s->last_ms)
        s->last_ms = last_ms;
}

/* log.db read-only when it exists, else an empty log in memory, so every reader works alike. */
static sqlite3 *open_log(struct buf *err)
{
    struct buf path = BUF_INIT;
    sqlite3 *db = NULL;
    if (vade_home(&path) == 0) {
        buf_puts(&path, "/log.db");
        if (access(path.ptr, F_OK) == 0 && logdb_open_readonly(path.ptr, &db, err) != 0)
            db = NULL;
    }
    if (!db && logdb_open(":memory:", &db, err) != 0)
        db = NULL;
    buf_free(&path);
    return db;
}

/* The queue, the digest and the quiz, as their own commands would find them. */
static int read_log(sqlite3 *db, struct status *s, long long now, struct buf *err)
{
    struct quiz q = {NULL, 0, 0};
    struct buf md = BUF_INIT;
    digest_week(now, s->week, sizeof s->week);
    int rc = logdb_agents(db, count_agent, s, err);
    if (rc == 0)
        rc = worth_queue(db, &s->kbs, &s->queue, err);
    if (rc == 0)
        rc = digest_peek(db, &s->v, now, s->week, &s->picks, err);
    if (rc == 0)
        rc = logdb_digest_shown(db, s->week, &s->digest_shown, err);
    if (rc == 0)
        rc = quiz_build(db, &s->v, now, SIZE_MAX, &q, err);
    if (rc == 0) {
        digest_render(&s->v, s->week, &s->picks, &md);
        s->digest_ready = md.len > 0 && !s->digest_shown;
        s->due = q.n;
    }
    quiz_free(&q);
    buf_free(&md);
    return rc;
}

static void gather(const struct doctor_env *env, struct status *s)
{
    struct config cfg;
    struct buf e = BUF_INIT;
    memset(s, 0, sizeof *s);
    s->chain = doctor_run(env, NULL);
    for (size_t k = 0; harness_at(k); k++) {
        const struct harness *h = harness_at(k);
        enum doctor_presence p = doctor_harness(env, h);
        s->any_harness |= p != DOCTOR_ABSENT;
        if (p == DOCTOR_UNHOOKED && (!s->unhooked || (h->setup && !s->unhooked->setup)))
            s->unhooked = h;
    }
    if (s->unhooked && s->unhooked->setup) {
        buf_printf(&s->setup, "vade %s", s->unhooked->setup);
        buf_printf(&s->setup_what, "captures the commands %s runs", s->unhooked->label);
    }
    if (config_load(&cfg, &e) == 0)
        s->has_model = cfg.model != NULL;
    config_free(&cfg);
    buf_reset(&e);

    /* A base that cannot be read leaves the set empty, and kb_error says why. */
    kbset_open(&s->kbs, env->cwd, &s->kb_error);
    kbset_view(&s->kbs, &s->v);

    sqlite3 *db = open_log(&s->log_error);
    if (db && read_log(db, s, env->now_ms, &e) != 0)
        buf_puts(&s->log_error, e.ptr);
    sqlite3_close(db);
    buf_free(&e);
}

static void status_free(struct status *s)
{
    buf_free(&s->setup);
    buf_free(&s->setup_what);
    view_free(&s->v);
    kbset_free(&s->kbs);
    buf_free(&s->kb_error);
    worth_list_free(&s->queue);
    digest_picks_free(&s->picks);
    buf_free(&s->log_error);
}

static const char *plural(long long n, const char *one, const char *many)
{
    return n == 1 ? one : many;
}

static void capture_line(const struct status *s, struct term *out)
{
    static const enum term_tone tones[] = {TONE_GOOD, TONE_WARN, TONE_BAD};
    static const char *const verdicts[] = {"", "; vade doctor warns",
                                           "; vade doctor finds a failure"};
    char when[32];
    if (s->captured == 0) {
        term_status(out, tones[s->chain == DOCTOR_FAIL ? DOCTOR_FAIL : DOCTOR_WARN], PART_WIDTH,
                    "capture", "nothing captured yet%s", verdicts[s->chain]);
        return;
    }
    format_time(s->last_ms, when, sizeof when);
    term_status(out, tones[s->chain], PART_WIDTH, "capture",
                "%lld command%s, %lld of them yours, the last on %s%s", s->captured,
                plural(s->captured, "", "s"), s->yours, when, verdicts[s->chain]);
}

static void base_line(const struct status *s, struct term *out)
{
    size_t project = 0;
    for (size_t k = 0; k < s->v.n; k++)
        project += s->v.v[k].kb->project;
    if (s->kb_error.len)
        term_status(out, TONE_BAD, PART_WIDTH, "base", "%s", s->kb_error.ptr);
    else if (!s->kbs.has_global && !s->kbs.has_project)
        term_status(out, TONE_WARN, PART_WIDTH, "base", "no knowledge base yet");
    else if (s->v.n == 0)
        term_status(out, TONE_PLAIN, PART_WIDTH, "base", "no entries yet");
    else if (project)
        term_status(out, TONE_PLAIN, PART_WIDTH, "base", "%zu entr%s, %zu of them in project %s",
                    s->v.n, plural((long long)s->v.n, "y", "ies"), project, s->kbs.project.scope);
    else
        term_status(out, TONE_PLAIN, PART_WIDTH, "base", "%zu entr%s", s->v.n,
                    plural((long long)s->v.n, "y", "ies"));
}

static void log_lines(const struct status *s, struct term *out)
{
    if (s->log_error.len) {
        term_status(out, TONE_BAD, PART_WIDTH, "queue", "log.db: %s", s->log_error.ptr);
        return;
    }
    if (s->queue.n) {
        struct buf ex = BUF_INIT;
        one_line(s->queue.v[0].example, EXAMPLE_MAX, &ex);
        term_status(out, TONE_PLAIN, PART_WIDTH, "queue", "%zu to write, the first %s", s->queue.n,
                    ex.ptr);
        buf_free(&ex);
    } else {
        term_status(out, TONE_PLAIN, PART_WIDTH, "queue", "nothing to write");
    }

    if (s->digest_ready)
        term_status(out, TONE_GOOD, PART_WIDTH, "digest", "%s is ready", s->week);
    else if (s->digest_shown)
        term_status(out, TONE_PLAIN, PART_WIDTH, "digest", "%s was shown", s->week);
    else
        term_status(out, TONE_PLAIN, PART_WIDTH, "digest", "nothing for %s yet", s->week);

    if (s->due)
        term_status(out, TONE_WARN, PART_WIDTH, "quiz", "%zu entr%s due", s->due,
                    plural((long long)s->due, "y", "ies"));
    else
        term_status(out, TONE_PLAIN, PART_WIDTH, "quiz", "nothing due");
}

/* The one command that moves things on, or NULL when nothing is waiting. */
static const char *next_step(const struct status *s, const char **what)
{
    if (!s->kbs.has_global && !s->kbs.has_project && !s->kb_error.len) {
        *what = "starts a knowledge base";
        return "vade init";
    }
    if (s->captured == 0 && s->setup.len) {
        *what = s->setup_what.ptr;
        return s->setup.ptr;
    }
    if (s->chain == DOCTOR_FAIL) {
        *what = "says which link of the capture chain fails";
        return "vade doctor";
    }
    if (s->digest_ready) {
        *what = "this week's picks";
        return "vade digest";
    }
    if (s->due) {
        *what = "questions on the entries that are due";
        return "vade quiz";
    }
    if (s->queue.n && s->has_model) {
        *what = "drafts an entry for the top of the queue";
        return "vade write";
    }
    if (s->queue.n) {
        *what = "the whole queue";
        return "vade new";
    }
    return NULL;
}

/* Nothing captured and nowhere to write: the commands that start vade on this machine. */
static void start_screen(const struct status *s, struct term *out)
{
    struct term_table tb;
    struct buf what = BUF_INIT;
    int rows = 2;
    term_table_init(&tb, 2);
    tb.indent = 2;
    term_table_add(&tb, (const char *const[]){"vade init", "start a knowledge base"});
    if (s->setup.len) {
        buf_printf(&what, "capture the commands %s runs", s->unhooked->label);
        term_table_add(&tb, (const char *const[]){s->setup.ptr, what.ptr});
    } else if (s->unhooked) {
        buf_printf(&what, "say how to capture the commands %s runs", s->unhooked->label);
        term_table_add(&tb, (const char *const[]){"vade doctor", what.ptr});
    } else if (!s->any_harness) {
        term_table_add(&tb,
                       (const char *const[]){"vade shell-init zsh|bash",
                                             "print the snippet that logs the commands you type"});
    } else {
        rows = 1;
    }
    term_line(out, "vade has nothing yet. %s:",
              rows == 1 ? "One command starts it" : "Two commands start it");
    term_table_print(out, &tb);
    term_table_free(&tb);
    buf_free(&what);
}

void status_print(const struct doctor_env *env, struct term *out)
{
    struct status s;
    const char *what = NULL;
    gather(env, &s);
    if (!s.kbs.has_global && !s.kbs.has_project && !s.kb_error.len && s.captured == 0) {
        start_screen(&s, out);
    } else {
        capture_line(&s, out);
        base_line(&s, out);
        log_lines(&s, out);
        const char *next = next_step(&s, &what);
        if (next)
            term_hint(out, next, what);
    }
    term_hint(out, "vade help", "lists every command");
    status_free(&s);
}
