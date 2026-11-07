#ifndef VADE_LOGDB_H
#define VADE_LOGDB_H

#include "analyze.h"
#include "util.h"

#include <sqlite3.h>

/*
 * log.db: raw captures and the invocations derived from them, plus when each
 * entry was last opened, which entries each week's digest picked, and what
 * authoring learned about queued signatures. Disposable; nothing in it is
 * committed anywhere.
 */

/* The agent name of commands typed at the user's own shell. */
#define LOGDB_AGENT_USER "user"

struct log_row {
    long long ts_ms;
    const char *agent;
    const char *session_id; /* may be NULL */
    const char *cwd;        /* may be NULL */
    const char *command;    /* redacted */
    int has_exit;
    int exit_code;
};

struct queue_item {
    const char *fine;
    const char *coarse;
    const char *tool;
    long long count;
    long long last_ms;
    const char *example;
};

/* Open or create the log at path. ":memory:" works. */
int logdb_open(const char *path, sqlite3 **out, struct buf *err);

int logdb_insert(sqlite3 *db, const struct log_row *row, const struct analysis *a, struct buf *err);

/* Signatures the knowledge base documents; the queue leaves them out. Replaces the previous set. */
int logdb_documented(sqlite3 *db, const struct strlist *sigs, struct buf *err);

/*
 * Visit undocumented signatures most-used first, then most recent, counting
 * only captures from session when it is not NULL. Declined signatures stay
 * out, and ones whose drafts failed come last. fn returns nonzero to stop.
 */
typedef int (*queue_fn)(const struct queue_item *item, void *ud);
int logdb_queue(sqlite3 *db, const char *session, queue_fn fn, void *ud, struct buf *err);

/* Record that an author judged sig not worth an entry. */
int logdb_decline(sqlite3 *db, const char *sig, long long ts_ms, struct buf *err);

/* Record that a draft for sig came back unusable. */
int logdb_draft_failed(sqlite3 *db, const char *sig, struct buf *err);

struct use {
    char *text;
    long long count;
};

/* What the log knows about one signature: the drafter's evidence. */
struct sig_context {
    char *fine;
    char *coarse;
    char *tool;
    long long count;      /* invocations */
    long long failed;     /* invocations in captures that exited nonzero */
    struct use *examples; /* distinct invocations, most used first */
    size_t nexamples;
    size_t capexamples;
    struct use *siblings; /* other flag combinations of the same coarse signature */
    size_t nsiblings;
    size_t capsiblings;
    struct strlist before; /* commands run just before recent uses */
    struct strlist after;  /* and just after */
    struct strlist dirs;   /* basenames of the working directories */
};

void sig_context_free(struct sig_context *c);
void sig_context_add_use(struct use **v, size_t *n, size_t *cap, const char *text, long long count);

/* Fill c for fine. Returns 1, with c empty, when the log has never seen it. */
int logdb_context(sqlite3 *db, const char *fine, struct sig_context *c, struct buf *err);

/* What agents did with one signature in a span of time. */
struct agent_use {
    const char *fine;
    const char *tool;
    long long count;
    long long last_ms;
    const char *example;
    int yours; /* the user ran it too, at any time, and it did not fail */
};

/* Visit signatures agents ran since since_ms, most-used first. fn returns nonzero to stop. */
typedef int (*agent_use_fn)(const struct agent_use *use, void *ud);
int logdb_agent_uses(sqlite3 *db, long long since_ms, agent_use_fn fn, void *ud, struct buf *err);

struct digest_pick {
    char *id;
    char *fine;
    char *example;
    long long runs;
};

struct digest_picks {
    struct digest_pick *v;
    size_t n;
    size_t cap;
};

void digest_picks_add(struct digest_picks *p, const char *id, const char *fine, const char *example,
                      long long runs);
void digest_picks_free(struct digest_picks *p);

/* The picks pinned to week, in order. Leaves p empty when the week has none yet. */
int logdb_digest_load(sqlite3 *db, const char *week, struct digest_picks *p, struct buf *err);
int logdb_digest_store(sqlite3 *db, const char *week, const struct digest_picks *p,
                       struct buf *err);

/* Every entry id any week's digest has picked. */
int logdb_digest_seen(sqlite3 *db, struct strlist *ids, struct buf *err);

/* Mark week's digest as shown. *claimed is 1 only for the first caller. */
int logdb_digest_claim(sqlite3 *db, const char *week, long long ts_ms, int *claimed,
                       struct buf *err);

/* Record that the user read entry id at ts_ms. */
int logdb_open_mark(sqlite3 *db, const char *id, long long ts_ms, struct buf *err);

/* When the user last read entry id. Returns 1 when they never have. */
int logdb_open_last(sqlite3 *db, const char *id, long long *ts_ms, struct buf *err);

#endif
