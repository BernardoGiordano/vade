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

/* The digest as Markdown. Leaves out picks whose entry is gone; empty when none remain. */
void digest_render(const struct view *v, const char *week, const struct digest_picks *picks,
                   struct buf *out);

#endif
