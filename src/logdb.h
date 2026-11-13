#ifndef VADE_LOGDB_H
#define VADE_LOGDB_H

#include "analyze.h"
#include "util.h"

#include <sqlite3.h>

/*
 * log.db: raw captures and the invocations derived from them, plus when each
 * entry was last opened and last answered in the quiz, how often agents looked
 * each one up, which entries each week's digest picked, what authoring learned
 * about queued signatures, and each agent's last vade wrap. Disposable; nothing
 * in it is committed anywhere.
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
    long long failed; /* drafts that came back unusable */
};

/* Open or create the log at path. ":memory:" works. */
int logdb_open(const char *path, sqlite3 **out, struct buf *err);

/*
 * Open an existing log for reading only. It creates nothing on disk and changes
 * no schema; the queue's scratch table is temporary, so worth.h can rank from it.
 */
int logdb_open_readonly(const char *path, sqlite3 **out, struct buf *err);

int logdb_insert(sqlite3 *db, const struct log_row *row, const struct analysis *a, struct buf *err);

/* Signatures the knowledge base documents; the queue leaves them out. Replaces the previous set. */
int logdb_documented(sqlite3 *db, const struct strlist *sigs, struct buf *err);

/*
 * Visit undocumented signatures in signature order, counting only captures from
 * session when it is not NULL. Declined signatures stay out. worth.h ranks them.
 * fn returns nonzero to stop.
 */
typedef int (*queue_fn)(const struct queue_item *item, void *ud);
int logdb_queue(sqlite3 *db, const char *session, queue_fn fn, void *ud, struct buf *err);

/* Record that an author judged sig not worth an entry. */
int logdb_decline(sqlite3 *db, const char *sig, long long ts_ms, struct buf *err);

/* Whether any capture ran a command signed fine. Returns 1 or 0, or -1 on error. */
int logdb_seen(sqlite3 *db, const char *fine, struct buf *err);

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

/*
 * Visit signatures agents ran without failing since since_ms, in signature
 * order. Each example is an agent's latest run that did not fail.
 */
int logdb_agent_uses(sqlite3 *db, long long since_ms, queue_fn fn, void *ud, struct buf *err);

/* Visit each agent with captures, latest first: how many it logged, and when it last did. */
typedef void (*agent_fn)(const char *agent, long long count, long long last_ms, void *ud);
int logdb_agents(sqlite3 *db, agent_fn fn, void *ud, struct buf *err);

/* Record that agent's vade wrap under session ended at ts_ms. It replaces the agent's last. */
int logdb_wrap_end(sqlite3 *db, const char *agent, const char *session, long long ts_ms,
                   struct buf *err);

/* Whether any capture carries this session id. Returns 1 or 0, or -1 on error. */
int logdb_session_seen(sqlite3 *db, const char *session, struct buf *err);

/* Visit each agent's last vade wrap, latest first, and whether it left any capture. */
typedef void (*wrap_fn)(const char *agent, long long ended_ms, int captured, void *ud);
int logdb_wraps(sqlite3 *db, wrap_fn fn, void *ud, struct buf *err);

/* Visit each signature the user ran without failing, at any time. */
typedef void (*user_sig_fn)(const char *coarse, const char *fine, void *ud);
int logdb_user_sigs(sqlite3 *db, user_sig_fn fn, void *ud, struct buf *err);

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

/*
 * Rewrite every stored text that can hold a value: commands, the invocations
 * derived from them, the digest's examples, and the agent, session and
 * directory each capture names. fn returns the new text, or NULL to keep it;
 * command says whether the text is a command line. The old text is
 * overwritten on disk, not left in free pages or the WAL. *changed counts the
 * fields rewritten. A log with a text column this vade does not know is
 * refused whole. Returns 0, -1 with nothing rewritten, or 1 when the rewrite
 * is committed but the old pages could not be cleared yet, with err saying why;
 * running it again clears them.
 */
typedef char *(*logdb_rewrite_fn)(const char *text, int command, void *ud);
int logdb_rewrite(sqlite3 *db, logdb_rewrite_fn fn, void *ud, long long *changed, struct buf *err);

/* Whether week's digest has been shown. *shown stays 0 when the week has none yet. */
int logdb_digest_shown(sqlite3 *db, const char *week, int *shown, struct buf *err);

/* Record that the user read entry id at ts_ms. */
int logdb_open_mark(sqlite3 *db, const char *id, long long ts_ms, struct buf *err);

/* When the user last read entry id. Returns 1 when they never have. */
int logdb_open_last(sqlite3 *db, const char *id, long long *ts_ms, struct buf *err);

/* Record that an agent looked entry id up over vade mcp at ts_ms. The quiz never reads this. */
int logdb_lookup_mark(sqlite3 *db, const char *id, long long ts_ms, struct buf *err);

/* How many times agents looked entry id up, and when last. Returns 1 when they never have. */
int logdb_lookup_last(sqlite3 *db, const char *id, long long *n, long long *ts_ms, struct buf *err);

/* Record whether the user knew the answer to entry id's question. A yes extends its streak. */
int logdb_quiz_answer(sqlite3 *db, const char *id, int knew, long long ts_ms, struct buf *err);

/*
 * When the user last answered on entry id, and how many yes answers in a row
 * end there. Returns 1 when they never have.
 */
int logdb_quiz_last(sqlite3 *db, const char *id, long long *ts_ms, int *streak, struct buf *err);

#endif
