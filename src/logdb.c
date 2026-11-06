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
        migrate(db, err) != 0 ||
        exec(db, "CREATE TEMP TABLE documented (sig TEXT PRIMARY KEY) WITHOUT ROWID", err) != 0) {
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

int logdb_documented(sqlite3 *db, const struct strlist *sigs, struct buf *err)
{
    sqlite3_stmt *st = NULL;
    if (exec(db, "DELETE FROM temp.documented", err) != 0)
        return -1;
    if (sqlite3_prepare_v2(db, "INSERT OR IGNORE INTO temp.documented VALUES (?)", -1, &st, NULL) !=
        SQLITE_OK)
        return fail(db, err, "prepare documented");
    for (size_t k = 0; k < sigs->n; k++) {
        sqlite3_reset(st);
        sqlite3_bind_text(st, 1, sigs->v[k], -1, SQLITE_STATIC);
        if (sqlite3_step(st) != SQLITE_DONE) {
            sqlite3_finalize(st);
            return fail(db, err, "record documented");
        }
    }
    sqlite3_finalize(st);
    return 0;
}

int logdb_queue(sqlite3 *db, const char *session, queue_fn fn, void *ud, struct buf *err)
{
    static const char sql[] =
        "SELECT i.fine, MIN(i.coarse), MIN(i.tool), COUNT(*) AS n, MAX(c.ts) AS last,"
        "  (SELECT i2.argv FROM invocations i2 JOIN captures c2 ON c2.id = i2.capture_id"
        "    WHERE i2.fine = i.fine ORDER BY c2.ts DESC, c2.id DESC LIMIT 1)"
        " FROM invocations i JOIN captures c ON c.id = i.capture_id"
        " WHERE i.fine NOT IN (SELECT sig FROM temp.documented)"
        "   AND (?1 IS NULL OR c.session_id = ?1)"
        " GROUP BY i.fine"
        " ORDER BY n DESC, last DESC, i.fine";
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK)
        return fail(db, err, "prepare queue");
    bind_text(st, 1, session);
    int rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        struct queue_item it = {
            (const char *)sqlite3_column_text(st, 0),
            (const char *)sqlite3_column_text(st, 1),
            (const char *)sqlite3_column_text(st, 2),
            sqlite3_column_int64(st, 3),
            sqlite3_column_int64(st, 4),
            (const char *)sqlite3_column_text(st, 5),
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

void sig_context_add_use(struct use **v, size_t *n, size_t *cap, const char *text, long long count)
{
    struct use u = {xstrdup(text), count};
    VEC_PUSH(*v, *n, *cap, u);
}

void sig_context_free(struct sig_context *c)
{
    free(c->fine);
    free(c->coarse);
    free(c->tool);
    for (size_t k = 0; k < c->nexamples; k++)
        free(c->examples[k].text);
    for (size_t k = 0; k < c->nsiblings; k++)
        free(c->siblings[k].text);
    free(c->examples);
    free(c->siblings);
    strlist_free(&c->before);
    strlist_free(&c->after);
    strlist_free(&c->dirs);
    memset(c, 0, sizeof *c);
}

/* Run sql with ?1 bound to fine and hand each row to fn. */
typedef void (*row_fn)(sqlite3_stmt *st, struct sig_context *c);

static int each_row(sqlite3 *db, const char *sql, const char *arg, row_fn fn, struct sig_context *c,
                    struct buf *err)
{
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK)
        return fail(db, err, "prepare context");
    sqlite3_bind_text(st, 1, arg, -1, SQLITE_STATIC);
    int rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW)
        fn(st, c);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? 0 : fail(db, err, "read context");
}

static const char *col(sqlite3_stmt *st, int i)
{
    const unsigned char *t = sqlite3_column_text(st, i);
    return t ? (const char *)t : NULL;
}

static void row_summary(sqlite3_stmt *st, struct sig_context *c)
{
    c->count = sqlite3_column_int64(st, 0);
    if (c->count > 0) {
        c->coarse = xstrdup(col(st, 1));
        c->tool = xstrdup(col(st, 2));
        c->failed = sqlite3_column_int64(st, 3);
    }
}

static void row_example(sqlite3_stmt *st, struct sig_context *c)
{
    sig_context_add_use(&c->examples, &c->nexamples, &c->capexamples, col(st, 0),
                        sqlite3_column_int64(st, 1));
}

static void row_sibling(sqlite3_stmt *st, struct sig_context *c)
{
    sig_context_add_use(&c->siblings, &c->nsiblings, &c->capsiblings, col(st, 0),
                        sqlite3_column_int64(st, 1));
}

static void row_near(sqlite3_stmt *st, struct sig_context *c)
{
    if (col(st, 0))
        strlist_add(&c->before, col(st, 0));
    if (col(st, 1))
        strlist_add(&c->after, col(st, 1));
}

static void row_dir(sqlite3_stmt *st, struct sig_context *c)
{
    char *d = xstrdup(col(st, 0));
    size_t n = strlen(d);
    while (n > 1 && d[n - 1] == '/')
        d[--n] = '\0';
    const char *slash = strrchr(d, '/');
    const char *base = slash && slash[1] ? slash + 1 : d;
    if (*base)
        strlist_add(&c->dirs, base);
    free(d);
}

int logdb_context(sqlite3 *db, const char *fine, struct sig_context *c, struct buf *err)
{
    static const char summary[] =
        "SELECT COUNT(*), MIN(i.coarse), MIN(i.tool), SUM(COALESCE(c.exit_code, 0) != 0)"
        " FROM invocations i JOIN captures c ON c.id = i.capture_id WHERE i.fine = ?1";
    static const char examples[] = "SELECT argv, COUNT(*) AS n FROM invocations WHERE fine = ?1"
                                   " GROUP BY argv ORDER BY n DESC, MAX(capture_id) DESC LIMIT 8";
    static const char siblings[] =
        "SELECT fine, COUNT(*) AS n FROM invocations"
        " WHERE coarse = ?1 AND fine != coarse GROUP BY fine ORDER BY n DESC, fine LIMIT 8";

    /* The capture just before and just after each recent use, from the same agent session. */
    static const char near[] =
        "WITH hits AS (SELECT DISTINCT c.id, c.ts, c.agent, c.session_id FROM captures c"
        "  JOIN invocations i ON i.capture_id = c.id WHERE i.fine = ?1"
        "  ORDER BY c.ts DESC, c.id DESC LIMIT 3)"
        " SELECT (SELECT p.command FROM captures p WHERE p.agent = h.agent"
        "    AND p.session_id IS h.session_id AND (p.ts, p.id) < (h.ts, h.id)"
        "    AND p.ts >= h.ts - 600000 ORDER BY p.ts DESC, p.id DESC LIMIT 1),"
        "  (SELECT n.command FROM captures n WHERE n.agent = h.agent"
        "    AND n.session_id IS h.session_id AND (n.ts, n.id) > (h.ts, h.id)"
        "    AND n.ts <= h.ts + 600000 ORDER BY n.ts, n.id LIMIT 1)"
        " FROM hits h ORDER BY h.ts DESC, h.id DESC";
    static const char dirs[] =
        "SELECT c.cwd FROM invocations i JOIN captures c ON c.id = i.capture_id"
        " WHERE i.fine = ?1 AND c.cwd IS NOT NULL"
        " GROUP BY c.cwd ORDER BY COUNT(*) DESC, c.cwd LIMIT 3";

    memset(c, 0, sizeof *c);
    if (each_row(db, summary, fine, row_summary, c, err) != 0)
        return -1;
    if (c->count == 0)
        return 1;
    c->fine = xstrdup(fine);
    if (each_row(db, examples, fine, row_example, c, err) != 0 ||
        each_row(db, siblings, c->coarse, row_sibling, c, err) != 0 ||
        each_row(db, near, fine, row_near, c, err) != 0 ||
        each_row(db, dirs, fine, row_dir, c, err) != 0) {
        sig_context_free(c);
        return -1;
    }
    return 0;
}
