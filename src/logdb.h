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
    const char *tool;
    long long count;
    long long last_ms;
    const char *example;
};

/* Open or create the log at path, migrating the schema. ":memory:" works. */
int logdb_open(const char *path, sqlite3 **out, struct buf *err);

int logdb_insert(sqlite3 *db, const struct log_row *row, const struct analysis *a, struct buf *err);

/* Visit signatures most-used first, then most recent. fn returns nonzero to stop. */
typedef int (*queue_fn)(const struct queue_item *item, void *ud);
int logdb_queue(sqlite3 *db, queue_fn fn, void *ud, struct buf *err);

#endif
