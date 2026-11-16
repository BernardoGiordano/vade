#ifndef VADE_DATA_H
#define VADE_DATA_H

#include "digest.h"
#include "kb.h"
#include "lookup.h"
#include "worth.h"

/*
 * What a read returns, as JSON for a script: one object on one line. It is the
 * third reader of lookup_query, the entry list, the write queue and the digest,
 * beside the card a person reads and the card an agent reads over MCP.
 *
 * An entry is the same object wherever it appears:
 *
 *   {"id": "git/merge-branch", "scope": "global", "project": false,
 *    "path": "/home/me/.vade/kb/git/merge-branch.md", "tools": ["git"],
 *    "aliases": ["merge two branches"], "signatures": ["git:merge"]}
 *
 * A read adds its own keys to it. Times are milliseconds since the epoch, and a
 * value a read does not have is null. Strings are quoted by SQLite's JSON
 * functions.
 */

/*
 * {"query", "tier": "signature" | "alias" | "text" | "none", "several",
 *  "note", "suggest", "hits": [entry + {"exact", "fine", "card"}]}
 *
 * note is what lookup_note says, and suggest the query to try on a miss. card
 * is the Markdown of the part that answers the query, or null when several is
 * set and the reader has to pick. Every id whose card it renders joins looked.
 */
int data_lookup(const struct lookup *l, const char *query, struct strlist *looked, struct buf *out,
                struct buf *err);

/*
 * {"entries": [entry]}, the first limit of v, or all when limit is 0. With
 * added, each entry also says when it entered its base, as "added_ms".
 */
int data_list(const struct view *v, const long long *added, size_t limit, struct buf *out,
              struct buf *err);

/*
 * {"total", "queue": [{"signature", "tool", "example", "count", "last_ms",
 *  "failed", "reason"}]}, the first limit rows, or all when limit is 0. total
 * counts the whole queue, and reason is worth_reason's.
 */
int data_queue(const struct worth_list *rows, size_t limit, struct buf *out, struct buf *err);

/*
 * {"week", "picks": [entry + {"signature", "example", "runs", "flag", "why",
 *  "goal"}]}, the picks digest_notes shows.
 */
int data_digest(const struct view *v, const char *week, const struct digest_picks *picks,
                struct buf *out, struct buf *err);

#endif
