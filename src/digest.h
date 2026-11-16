#ifndef VADE_DIGEST_H
#define VADE_DIGEST_H

#include "kb.h"
#include "logdb.h"

/*
 * The weekly digest: of what worth.h finds in the last seven days, up to three
 * operations that have an entry, each with the flag that carries the meaning
 * and two sentences of why.
 *
 * The first digest of an ISO week pins its picks in log.db, so the week reads
 * the same however often it is asked for. An entry is picked only once.
 */

#define DIGEST_PICKS       3
#define DIGEST_WINDOW_DAYS 7
#define DIGEST_WEEK_SIZE   16

/* The ISO 8601 week of now_ms in local time, as in 2026-W45. */
void digest_week(long long now_ms, char *week, size_t cap);

/* The picks pinned to week, choosing and pinning them when the week has none yet. */
int digest_get(sqlite3 *db, const struct view *v, long long now_ms, const char *week,
               struct digest_picks *picks, struct buf *err);

/* The picks digest_get would return, leaving log.db as it is. */
int digest_peek(sqlite3 *db, const struct view *v, long long now_ms, const char *week,
                struct digest_picks *picks, struct buf *err);

/* What the digest says of one pick. */
struct digest_note {
    const struct digest_pick *pick;
    const struct view_item *item;
    char *flag; /* the flag that carries the meaning, or NULL when the entry names none */
    char *why;  /* what the entry says of it */
    char *goal; /* the first two sentences of the entry's goal, or NULL */
};

struct digest_notes {
    struct digest_note *v;
    size_t n;
    size_t cap;
};

/* What a digest shows: up to DIGEST_PICKS picks, in order, leaving out any whose entry is gone.
   The notes point into v and picks. */
void digest_notes(const struct view *v, const struct digest_picks *picks, struct digest_notes *out);
void digest_notes_free(struct digest_notes *n);

/* The digest as Markdown, empty when it shows no pick. */
void digest_render(const struct view *v, const char *week, const struct digest_picks *picks,
                   struct buf *out);

#endif
