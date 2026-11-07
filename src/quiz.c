#include "quiz.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#define DAY_MS 86400000LL

struct due {
    const struct view_item *item;
    long long due_ms;
};

/* Days between a look at an entry and its next question. answered is 0 when it never was. */
static long long gap_days(int answered, int streak)
{
    if (!answered)
        return QUIZ_FIRST_DAYS;
    if (streak <= 0)
        return QUIZ_MISSED_DAYS;
    long long days = QUIZ_FIRST_DAYS;
    for (int k = 0; k < streak && days < QUIZ_MAX_DAYS; k++)
        days *= 2;
    return days < QUIZ_MAX_DAYS ? days : QUIZ_MAX_DAYS;
}

/* Local midnight of a YYYY-MM-DD date, or 0 when it is missing or malformed. */
static long long date_ms(const char *date)
{
    int y, m, d;
    if (!date || sscanf(date, "%d-%d-%d", &y, &m, &d) != 3)
        return 0;
    struct tm tm;
    memset(&tm, 0, sizeof tm);
    tm.tm_year = y - 1900;
    tm.tm_mon = m - 1;
    tm.tm_mday = d;
    tm.tm_isdst = -1;
    time_t t = mktime(&tm);
    return t == (time_t)-1 ? 0 : (long long)t * 1000;
}

static int by_due(const void *pa, const void *pb)
{
    const struct due *a = pa, *b = pb;
    if (a->due_ms != b->due_ms)
        return a->due_ms < b->due_ms ? -1 : 1;
    return strcmp(a->item->e->id, b->item->e->id);
}

/* When the entry it names falls due: a gap after it was last read or answered on, or verified. */
static int due_at(sqlite3 *db, const struct view_item *it, long long now_ms, long long *due_ms,
                  struct buf *err)
{
    long long last = 0, answered_ms = 0;
    int streak = 0;
    int opened = logdb_open_last(db, it->e->id, &last, err);
    if (opened < 0)
        return -1;
    if (opened > 0) {
        struct entry e;
        struct buf ignored = BUF_INIT;
        if (kb_read_entry(it->kb, it->e->id, &e, &ignored) == 0) {
            last = date_ms(e.verified);
            entry_free(&e);
        } else {
            last = now_ms;
        }
        buf_free(&ignored);
    }
    int never = logdb_quiz_last(db, it->e->id, &answered_ms, &streak, err);
    if (never < 0)
        return -1;
    if (!never && answered_ms > last)
        last = answered_ms;
    *due_ms = last + gap_days(!never, streak) * DAY_MS;
    return 0;
}

/* Ask about the flag the entry explains first, or else how to reach its goal. */
static int card_fill(const struct entry *e, struct quiz_card *card)
{
    struct flag_note note;
    struct buf q = BUF_INIT;
    if (entry_flag_note(e->body, NULL, &note) == 0) {
        buf_printf(&q, "What does `%s` do here?", note.flag);
        card->command = entry_command(e->body, note.flag);
        card->answer = xstrdup(note.why);
        flag_note_free(&note);
    } else {
        char *goal = entry_section(e->body, "Goal");
        char *commands = entry_section(e->body, "Commands");
        if (goal && commands) {
            char *brief = entry_sentences(goal, 2);
            buf_printf(&q, "How would you do this? %s", brief);
            free(brief);
            card->answer = commands;
            commands = NULL;
        }
        free(goal);
        free(commands);
    }
    if (!q.len) {
        buf_free(&q);
        return 0;
    }
    card->id = xstrdup(e->id);
    card->question = buf_detach(&q);
    return 1;
}

int quiz_build(sqlite3 *db, const struct view *v, long long now_ms, size_t limit, struct quiz *out,
               struct buf *err)
{
    struct due *dues = NULL;
    size_t ndues = 0, capdues = 0;
    int rc = 0;
    memset(out, 0, sizeof *out);
    for (size_t k = 0; k < v->n && rc == 0; k++) {
        long long due = 0;
        rc = due_at(db, &v->v[k], now_ms, &due, err);
        if (rc == 0 && due <= now_ms) {
            struct due d = {&v->v[k], due};
            VEC_PUSH(dues, ndues, capdues, d);
        } else if (rc == 0 && (!out->next_ms || due < out->next_ms)) {
            out->next_ms = due;
        }
    }
    if (rc == 0 && ndues > 1)
        qsort(dues, ndues, sizeof *dues, by_due);
    for (size_t k = 0; rc == 0 && k < ndues && out->n < limit; k++) {
        struct entry e;
        struct buf ignored = BUF_INIT;
        if (kb_read_entry(dues[k].item->kb, dues[k].item->e->id, &e, &ignored) == 0) {
            struct quiz_card card;
            memset(&card, 0, sizeof card);
            if (card_fill(&e, &card))
                VEC_PUSH(out->v, out->n, out->cap, card);
            entry_free(&e);
        }
        buf_free(&ignored);
    }
    free(dues);
    if (rc != 0)
        quiz_free(out);
    return rc;
}

void quiz_free(struct quiz *q)
{
    for (size_t k = 0; k < q->n; k++) {
        free(q->v[k].id);
        free(q->v[k].command);
        free(q->v[k].question);
        free(q->v[k].answer);
    }
    free(q->v);
    memset(q, 0, sizeof *q);
}

int quiz_grade(sqlite3 *db, const char *id, int knew, long long ts_ms, long long *next_ms,
               struct buf *err)
{
    long long last = 0;
    int streak = 0;
    if (logdb_quiz_answer(db, id, knew, ts_ms, err) != 0 ||
        logdb_quiz_last(db, id, &last, &streak, err) != 0)
        return -1;
    *next_ms = last + gap_days(1, streak) * DAY_MS;
    return 0;
}
