#ifndef VADE_LOGDB_H
#define VADE_LOGDB_H

#include "analyze.h"
#include "util.h"

#include <sqlite3.h>

/*
 * log.db: raw captures and the invocations derived from them. Append-only and
 * disposable; nothing in it is committed anywhere.
 */

#define LOGDB_SCHEMA_VERSION 1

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

/* Open or create the log at path, migrating the schema. ":memory:" works. */
int logdb_open(const char *path, sqlite3 **out, struct buf *err);

int logdb_insert(sqlite3 *db, const struct log_row *row, const struct analysis *a, struct buf *err);

/* Signatures the knowledge base documents; the queue leaves them out. Replaces the previous set. */
int logdb_documented(sqlite3 *db, const struct strlist *sigs, struct buf *err);

/*
 * Visit undocumented signatures most-used first, then most recent, counting
 * only captures from session when it is not NULL. fn returns nonzero to stop.
 */
typedef int (*queue_fn)(const struct queue_item *item, void *ud);
int logdb_queue(sqlite3 *db, const char *session, queue_fn fn, void *ud, struct buf *err);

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

#endif
