#ifndef VADE_CAPTURE_H
#define VADE_CAPTURE_H

#include "util.h"

#include <sqlite3.h>

/*
 * The adapter contract. Every capture path, hook or shim, ends up here, so
 * redaction and signature derivation happen in exactly one place.
 *
 *   {"command": "git merge --no-ff main", "cwd": "/src/app", "exit_code": 0,
 *    "timestamp": 1762437120.5, "agent": "claude-code", "session_id": "abc"}
 *
 * Only command is required. timestamp is Unix seconds and defaults to now.
 */

#define CAPTURE_MAX_INPUT (1u << 20)

struct capture {
    char *command;
    char *cwd;
    char *agent;
    char *session_id;
    long long ts_ms;
    int has_exit;
    int exit_code;
};

void capture_free(struct capture *c);

/* Parse a capture object. db only provides SQLite's JSON functions. */
int capture_parse_json(sqlite3 *db, const char *json, struct capture *c, struct buf *err);

/* Redact, sign and append to the log. *stored is 0 when the command was dropped or empty. */
int capture_store(sqlite3 *db, const struct capture *c, int *stored, struct buf *err);

/* Path of the log database, creating its directory. */
int capture_db_path(struct buf *path, struct buf *err);

/* Open the log, creating it with owner-only permissions on first use. */
int capture_open(sqlite3 **db, struct buf *err);

#endif
