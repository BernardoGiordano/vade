#include "logdb.h"

#include <stdlib.h>
#include <string.h>

#if SQLITE_VERSION_NUMBER < 3037000
#error "vade needs SQLite 3.37 or newer for STRICT tables"
#endif

static const char schema_v1[] =
    "CREATE TABLE IF NOT EXISTS captures ("
    "  id         INTEGER PRIMARY KEY,"
    "  ts         INTEGER NOT NULL," /* Unix milliseconds */
    "  agent      TEXT    NOT NULL,"
    "  session_id TEXT,"
    "  cwd        TEXT,"
    "  exit_code  INTEGER,"         /* NULL when the capture path cannot see it */
    "  command    TEXT    NOT NULL" /* redacted */
    ") STRICT;"
    "CREATE TABLE IF NOT EXISTS invocations ("
    "  capture_id INTEGER NOT NULL REFERENCES captures(id) ON DELETE CASCADE,"
    "  seq        INTEGER NOT NULL,"
    "  tool       TEXT    NOT NULL,"
    "  coarse     TEXT    NOT NULL,"
    "  fine       TEXT    NOT NULL,"
    "  argv       TEXT    NOT NULL," /* the simple command, redacted */
    "  PRIMARY KEY (capture_id, seq)"
    ") STRICT, WITHOUT ROWID;"
    "CREATE INDEX IF NOT EXISTS captures_ts ON captures(ts);"
    "CREATE INDEX IF NOT EXISTS invocations_fine ON invocations(fine);"
    "CREATE INDEX IF NOT EXISTS invocations_coarse ON invocations(coarse);";

static int fail(sqlite3 *db, struct buf *err, const char *what)
{
    buf_printf(err, "%s: %s", what, db ? sqlite3_errmsg(db) : "no database");
    return -1;
}

static int exec(sqlite3 *db, const char *sql, struct buf *err)
{
    char *msg = NULL;
    if (sqlite3_exec(db, sql, NULL, NULL, &msg) == SQLITE_OK)
        return 0;
    buf_printf(err, "sqlite: %s", msg ? msg : sqlite3_errmsg(db));
    sqlite3_free(msg);
    return -1;
}

static int user_version(sqlite3 *db, int *version, struct buf *err)
{
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, "PRAGMA user_version", -1, &st, NULL) != SQLITE_OK)
        return fail(db, err, "read schema version");
    int rc = sqlite3_step(st);
    *version = rc == SQLITE_ROW ? sqlite3_column_int(st, 0) : 0;
    sqlite3_finalize(st);
    return rc == SQLITE_ROW ? 0 : fail(db, err, "read schema version");
}

static int migrate(sqlite3 *db, struct buf *err)
{
    int version;
    if (user_version(db, &version, err) != 0)
        return -1;
    if (version == LOGDB_SCHEMA_VERSION)
        return 0;
    if (version > LOGDB_SCHEMA_VERSION) {
        buf_printf(err, "log.db has schema %d; this vade understands up to %d", version,
                   LOGDB_SCHEMA_VERSION);
        return -1;
    }

    /* Re-check under the write lock: another process may have migrated meanwhile. */
    if (exec(db, "BEGIN IMMEDIATE", err) != 0)
        return -1;
    if (user_version(db, &version, err) != 0)
        goto rollback;
    if (version == 0) {
        if (exec(db, schema_v1, err) != 0 || exec(db, "PRAGMA user_version = 1", err) != 0)
            goto rollback;
    }
    return exec(db, "COMMIT", err);

rollback:
    sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
    return -1;
}

int logdb_open(const char *path, sqlite3 **out, struct buf *err)
{
    sqlite3 *db = NULL;
    *out = NULL;
    if (sqlite3_libversion_number() < 3037000) {
        buf_printf(err, "SQLite %s is too old; vade needs 3.37 or newer", sqlite3_libversion());
        return -1;
    }
    int rc = sqlite3_open_v2(path, &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL);
    if (rc != SQLITE_OK) {
        buf_printf(err, "open %s: %s", path, db ? sqlite3_errmsg(db) : sqlite3_errstr(rc));
        sqlite3_close(db);
        return -1;
    }
    sqlite3_busy_timeout(db, 5000);
    if (exec(db,
             "PRAGMA journal_mode = WAL; PRAGMA synchronous = NORMAL; "
             "PRAGMA foreign_keys = ON;",
             err) != 0 ||
        migrate(db, err) != 0) {
        sqlite3_close(db);
        return -1;
    }
    *out = db;
    return 0;
}

static void bind_text(sqlite3_stmt *st, int i, const char *s)
{
    if (s) {
        sqlite3_bind_text(st, i, s, -1, SQLITE_STATIC);
    } else {
        sqlite3_bind_null(st, i);
    }
}

int logdb_insert(sqlite3 *db, const struct log_row *row, const struct analysis *a, struct buf *err)
{
    sqlite3_stmt *cap = NULL, *inv = NULL;
    if (exec(db, "BEGIN IMMEDIATE", err) != 0)
        return -1;
    if (sqlite3_prepare_v2(db,
                           "INSERT INTO captures (ts, agent, session_id, cwd, exit_code, command)"
                           " VALUES (?, ?, ?, ?, ?, ?)",
                           -1, &cap, NULL) != SQLITE_OK ||
        sqlite3_prepare_v2(db,
                           "INSERT INTO invocations (capture_id, seq, tool, coarse, fine, argv)"
                           " VALUES (?, ?, ?, ?, ?, ?)",
                           -1, &inv, NULL) != SQLITE_OK) {
        fail(db, err, "prepare insert");
        goto rollback;
    }

    sqlite3_bind_int64(cap, 1, row->ts_ms);
    bind_text(cap, 2, row->agent);
    bind_text(cap, 3, row->session_id);
    bind_text(cap, 4, row->cwd);
    if (row->has_exit) {
        sqlite3_bind_int(cap, 5, row->exit_code);
    } else {
        sqlite3_bind_null(cap, 5);
    }
    bind_text(cap, 6, row->command);
    if (sqlite3_step(cap) != SQLITE_DONE) {
        fail(db, err, "insert capture");
        goto rollback;
    }

    sqlite3_int64 id = sqlite3_last_insert_rowid(db);
    for (size_t k = 0; k < a->ninv; k++) {
        sqlite3_reset(inv);
        sqlite3_bind_int64(inv, 1, id);
        sqlite3_bind_int64(inv, 2, (sqlite3_int64)k);
        bind_text(inv, 3, a->inv[k].tool);
        bind_text(inv, 4, a->inv[k].coarse);
        bind_text(inv, 5, a->inv[k].fine);
        bind_text(inv, 6, a->inv[k].text);
        if (sqlite3_step(inv) != SQLITE_DONE) {
            fail(db, err, "insert invocation");
            goto rollback;
        }
    }
    sqlite3_finalize(cap);
    sqlite3_finalize(inv);
    return exec(db, "COMMIT", err);

rollback:
    sqlite3_finalize(cap);
    sqlite3_finalize(inv);
    sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
    return -1;
}

int logdb_queue(sqlite3 *db, queue_fn fn, void *ud, struct buf *err)
{
    static const char sql[] =
        "SELECT i.fine, MIN(i.tool), COUNT(*) AS n, MAX(c.ts) AS last,"
        "  (SELECT i2.argv FROM invocations i2 JOIN captures c2 ON c2.id = i2.capture_id"
        "    WHERE i2.fine = i.fine ORDER BY c2.ts DESC, c2.id DESC LIMIT 1)"
        " FROM invocations i JOIN captures c ON c.id = i.capture_id"
        " GROUP BY i.fine"
        " ORDER BY n DESC, last DESC, i.fine";
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK)
        return fail(db, err, "prepare queue");
    int rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        struct queue_item it = {
            (const char *)sqlite3_column_text(st, 0),
            (const char *)sqlite3_column_text(st, 1),
            sqlite3_column_int64(st, 2),
            sqlite3_column_int64(st, 3),
            (const char *)sqlite3_column_text(st, 4),
        };
        if (fn(&it, ud)) {
            rc = SQLITE_DONE;
            break;
        }
    }
    if (rc != SQLITE_DONE) {
        fail(db, err, "read queue");
        sqlite3_finalize(st);
        return -1;
    }
    sqlite3_finalize(st);
    return 0;
}
