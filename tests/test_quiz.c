#include "test.h"

#include "quiz.h"

#include <stdlib.h>
#include <time.h>

#define DAY_MS 86400000LL

static long long now(void)
{
    return (long long)time(NULL) * 1000;
}

/* YYYY-MM-DD days ago, in local time. */
static void date_ago(int days, char *out, size_t cap)
{
    time_t t = time(NULL) - (time_t)days * 86400;
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(out, cap, "%Y-%m-%d", &tm);
}

static void add_entry(const char *id, int age_days, const char *why, const char *goal,
                      const char *commands)
{
    struct buf rel = BUF_INIT, text = BUF_INIT;
    char date[16];
    date_ago(age_days, date, sizeof date);
    buf_printf(&rel, "kb/%s.md", id);
    buf_printf(&text, "---\nid: %s\ntools: [t]\nsignatures: [t]\nverified: %s\n---\n", id, date);
    if (goal)
        buf_printf(&text, "## Goal\n%s\n\n", goal);
    if (commands)
        buf_printf(&text, "## Commands\n%s\n\n", commands);
    buf_printf(&text, "## Why these flags\n%s\n", why);
    test_file(rel.ptr, text.ptr);
    buf_free(&rel);
    buf_free(&text);
}

struct env {
    struct kbset kbs;
    struct view view;
    sqlite3 *db;
};

static void env_open(struct env *e)
{
    struct buf err = BUF_INIT, warn = BUF_INIT, root = BUF_INIT;
    buf_printf(&root, "%s/kb", getenv("VADE_HOME"));
    CHECK_INT(mkdir_p(root.ptr, 0755), 0);
    CHECK_INT(kbset_open(&e->kbs, NULL, &err), 0);
    CHECK_INT(kb_reindex(&e->kbs.global, &warn, &err), 0);
    kbset_view(&e->kbs, &e->view);
    CHECK_INT(logdb_open(":memory:", &e->db, &err), 0);
    buf_free(&err);
    buf_free(&warn);
    buf_free(&root);
}

static void env_close(struct env *e)
{
    sqlite3_close(e->db);
    view_free(&e->view);
    kbset_free(&e->kbs);
    test_home_end();
}

static void test_due(void)
{
    struct env e;
    struct buf err = BUF_INIT;
    struct quiz q;
    test_home_begin();
    add_entry("t/fresh", 3, "`-a` does a.", "G", "t -a");
    add_entry("t/old", 100, "`-b` does b.", "G", "t -b");
    add_entry("t/older", 200, "`-c` does c.", "G", "t -c");
    add_entry("t/read-lately", 300, "`-d` does d.", "G", "t -d");
    add_entry("t/read-long-ago", 2, "`-e` does e.", "G", "t -e");
    add_entry("t/nothing-to-ask", 400, "No flags.", NULL, NULL);
    env_open(&e);

    /* Reading resets an entry's age, whichever way that moves it. */
    CHECK_INT(logdb_open_mark(e.db, "t/read-lately", now() - DAY_MS, &err), 0);
    CHECK_INT(logdb_open_mark(e.db, "t/read-long-ago", now() - 150 * DAY_MS, &err), 0);

    CHECK_INT(quiz_build(e.db, &e.view, now(), 10, &q, &err), 0);
    CHECK_INT(q.n, 3);
    CHECK_STR(q.v[0].id, "t/older");
    CHECK_STR(q.v[0].command, "t -c");
    CHECK_STR(q.v[0].question, "What does `-c` do here?");
    CHECK_STR(q.v[0].answer, "`-c` does c.");
    CHECK_STR(q.v[1].id, "t/read-long-ago");
    CHECK_STR(q.v[2].id, "t/old");
    quiz_free(&q);

    CHECK_INT(quiz_build(e.db, &e.view, now(), 1, &q, &err), 0);
    CHECK_INT(q.n, 1);
    CHECK_STR(q.v[0].id, "t/older");
    quiz_free(&q);

    buf_free(&err);
    env_close(&e);
}

static void test_card_without_flag(void)
{
    struct env e;
    struct buf err = BUF_INIT;
    struct quiz q;
    test_home_begin();
    add_entry("t/plain", 60, "None carries meaning.", "Reach it. Then more. And more.",
              "t one\nt two");
    env_open(&e);
    CHECK_INT(quiz_build(e.db, &e.view, now(), 3, &q, &err), 0);
    CHECK_INT(q.n, 1);
    CHECK(q.v[0].command == NULL);
    CHECK_STR(q.v[0].question, "How would you do this? Reach it. Then more.");
    CHECK_STR(q.v[0].answer, "t one\nt two");
    quiz_free(&q);
    buf_free(&err);
    env_close(&e);
}

static void test_odd_entries(void)
{
    struct env e;
    struct buf err = BUF_INIT, path = BUF_INIT;
    struct quiz q;
    const char *home = test_home_begin();
    test_file("kb/t/no-date.md", "---\nid: t/no-date\ntools: [t]\nsignatures: [t]\n---\n"
                                 "## Why these flags\n`-x` does x.\n");
    add_entry("t/gone", 90, "`-y` does y.", "G", "t -y");
    env_open(&e);

    /* An index line whose file has gone is passed over. */
    buf_printf(&path, "%s/kb/t/gone.md", home);
    CHECK_INT(remove(path.ptr), 0);
    CHECK_INT(quiz_build(e.db, &e.view, now(), 3, &q, &err), 0);
    CHECK_INT(q.n, 1);
    CHECK_STR(q.v[0].id, "t/no-date");
    CHECK_STR(q.v[0].command, NULL);
    quiz_free(&q);

    CHECK_INT(logdb_open_mark(e.db, "t/no-date", now(), &err), 0);
    CHECK_INT(quiz_build(e.db, &e.view, now(), 3, &q, &err), 0);
    CHECK_INT(q.n, 0);
    quiz_free(&q);

    /* The log failing is an error, not an empty quiz. */
    sqlite3_exec(e.db, "DROP TABLE opened", NULL, NULL, NULL);
    CHECK_INT(quiz_build(e.db, &e.view, now(), 3, &q, &err), -1);
    CHECK(strstr(buf_str(&err), "opened") != NULL);
    buf_free(&err);
    buf_free(&path);
    env_close(&e);
}

/* How many cards quiz_build makes at now_ms, and when the next entry falls due. */
static size_t due_at(struct env *e, long long now_ms, long long *next_ms)
{
    struct quiz q;
    struct buf err = BUF_INIT;
    CHECK_INT(quiz_build(e->db, &e->view, now_ms, 10, &q, &err), 0);
    size_t n = q.n;
    *next_ms = q.next_ms;
    quiz_free(&q);
    buf_free(&err);
    return n;
}

static void test_schedule(void)
{
    static const struct {
        int knew;
        int days; /* until it falls due again */
    } answers[] = {
        {1, 14}, {1, 28}, {0, 3}, {1, 14}, {1, 28}, {1, 56}, {1, 112}, {1, 180}, {1, 180},
    };
    struct env e;
    struct buf err = BUF_INIT;
    long long next = 0, t = now() - DAY_MS;
    test_home_begin();
    add_entry("t/a", 0, "`-a` does a.", "G", "t -a");
    env_open(&e);

    /* A week after the user read it, an entry falls due. */
    CHECK_INT(logdb_open_mark(e.db, "t/a", t, &err), 0);
    CHECK_INT(due_at(&e, now(), &next), 0);
    CHECK(next == t + 7 * DAY_MS);
    CHECK_INT(due_at(&e, t + 7 * DAY_MS, &next), 1);
    CHECK(next == 0);

    /* Each answer sets the next gap, from the moment of the answer. */
    t += 7 * DAY_MS;
    for (size_t k = 0; k < ARRAY_LEN(answers); k++) {
        long long gap = answers[k].days * DAY_MS;
        CHECK_INT(quiz_grade(e.db, "t/a", answers[k].knew, t, &next, &err), 0);
        if (next != t + gap)
            test_fail(__FILE__, __LINE__, "answer %zu: due in %lld days", k, (next - t) / DAY_MS);
        CHECK_INT(due_at(&e, t + gap - 1, &next), 0);
        CHECK(next == t + gap);
        CHECK_INT(due_at(&e, t + gap, &next), 1);
        t += gap;
    }

    /* Reading the entry starts its gap again. */
    CHECK_INT(quiz_grade(e.db, "t/a", 0, t, &next, &err), 0);
    CHECK_INT(logdb_open_mark(e.db, "t/a", t + 2 * DAY_MS, &err), 0);
    CHECK_INT(due_at(&e, t + 3 * DAY_MS, &next), 0);
    CHECK(next == t + 5 * DAY_MS);

    /* The log failing is an error. */
    sqlite3_exec(e.db, "DROP TABLE quiz", NULL, NULL, NULL);
    CHECK_INT(quiz_grade(e.db, "t/a", 1, t, &next, &err), -1);
    CHECK(strstr(buf_str(&err), "quiz") != NULL);
    buf_reset(&err);
    struct quiz q;
    CHECK_INT(quiz_build(e.db, &e.view, t, 3, &q, &err), -1);
    CHECK(strstr(buf_str(&err), "quiz") != NULL);
    buf_free(&err);
    env_close(&e);
}

void suite_quiz(void)
{
    RUN(test_due);
    RUN(test_card_without_flag);
    RUN(test_odd_entries);
    RUN(test_schedule);
}
