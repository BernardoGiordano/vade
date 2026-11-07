#ifndef VADE_QUIZ_H
#define VADE_QUIZ_H

#include "kb.h"
#include "logdb.h"

/*
 * Questions on entries, on a schedule the user's answers set. An entry falls
 * due a gap after the user last saw it, by reading it or answering on it, or,
 * if they never have, after it was verified:
 *
 *   never answered     7 days
 *   last answer no     3 days
 *   k yes in a row     7 days doubled k times, up to 180
 *
 * The most overdue come first.
 */

#define QUIZ_COUNT       3
#define QUIZ_FIRST_DAYS  7
#define QUIZ_MISSED_DAYS 3
#define QUIZ_MAX_DAYS    180

struct quiz_card {
    char *id;
    char *command; /* the command the question is about; NULL when it is about the whole entry */
    char *question;
    char *answer;
};

struct quiz {
    struct quiz_card *v;
    size_t n;
    size_t cap;
    long long next_ms; /* when the next entry not yet due falls due; 0 when none waits */
};

/* Up to limit cards. An entry with nothing to ask about is passed over. */
int quiz_build(sqlite3 *db, const struct view *v, long long now_ms, size_t limit, struct quiz *out,
               struct buf *err);
void quiz_free(struct quiz *q);

/* Record whether the user knew the answer on entry id at ts_ms. *next_ms gets when it falls due. */
int quiz_grade(sqlite3 *db, const char *id, int knew, long long ts_ms, long long *next_ms,
               struct buf *err);

#endif
