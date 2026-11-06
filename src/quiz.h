#ifndef VADE_QUIZ_H
#define VADE_QUIZ_H

#include "kb.h"
#include "logdb.h"

/*
 * Questions on entries going stale. An entry is due when it has gone 30 days
 * since the user last read it or, if they never have, since it was verified.
 * The oldest come first.
 */

#define QUIZ_COUNT      3
#define QUIZ_STALE_DAYS 30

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
};

/* Up to limit cards. An entry with nothing to ask about is passed over. */
int quiz_build(sqlite3 *db, const struct view *v, long long now_ms, size_t limit, struct quiz *out,
               struct buf *err);
void quiz_free(struct quiz *q);

#endif
