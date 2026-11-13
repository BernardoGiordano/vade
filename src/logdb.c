#include "logdb.h"

#include <stdlib.h>
#include <string.h>

#if SQLITE_VERSION_NUMBER < 3037000
#error "vade needs SQLite 3.37 or newer for STRICT tables"
#endif

static const char schema[] =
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
    "CREATE INDEX IF NOT EXISTS invocations_coarse ON invocations(coarse);"
    "CREATE TABLE IF NOT EXISTS opened ("
    "  id TEXT    PRIMARY KEY,"
    "  ts INTEGER NOT NULL" /* Unix milliseconds */
    ") STRICT, WITHOUT ROWID;"
    "CREATE TABLE IF NOT EXISTS lookups ("
    "  id TEXT    PRIMARY KEY,"
    "  n  INTEGER NOT NULL,"
    "  ts INTEGER NOT NULL" /* Unix milliseconds of the last one */
    ") STRICT, WITHOUT ROWID;"
    "CREATE TABLE IF NOT EXISTS quiz ("
    "  id     TEXT    PRIMARY KEY,"
    "  ts     INTEGER NOT NULL," /* Unix milliseconds of the last answer */
    "  streak INTEGER NOT NULL"  /* yes answers in a row; 0 after a no */
    ") STRICT, WITHOUT ROWID;"
    "CREATE TABLE IF NOT EXISTS digests ("
    "  week  TEXT PRIMARY KEY," /* ISO 8601, as in 2026-W45 */
    "  shown INTEGER"           /* Unix milliseconds; NULL until first shown */
    ") STRICT, WITHOUT ROWID;"
    "CREATE TABLE IF NOT EXISTS digest_picks ("
    "  week    TEXT    NOT NULL REFERENCES digests(week) ON DELETE CASCADE,"
    "  pos     INTEGER NOT NULL,"
    "  id      TEXT    NOT NULL,"
    "  fine    TEXT    NOT NULL,"
    "  runs    INTEGER NOT NULL,"
    "  example TEXT    NOT NULL," /* redacted */
    "  PRIMARY KEY (week, pos)"
    ") STRICT, WITHOUT ROWID;"
    "CREATE TABLE IF NOT EXISTS queue_marks ("
    "  sig      TEXT    PRIMARY KEY,"
    "  declined INTEGER,"                   /* Unix milliseconds; NULL while it stays queued */
    "  failed   INTEGER NOT NULL DEFAULT 0" /* drafts that came back unusable */
    ") STRICT, WITHOUT ROWID;"
    "CREATE TABLE IF NOT EXISTS wraps ("
    "  agent      TEXT    PRIMARY KEY,"
    "  session_id TEXT    NOT NULL,"
    "  ended      INTEGER NOT NULL" /* Unix milliseconds */
    ") STRICT, WITHOUT ROWID;";

/*
 * Every TEXT column of the schema, and what vade redact does with it. A command is rewritten
 * under today's rules and the values; plain text under the values alone. A signature, an
 * entry id and a week keep no value, so they stay. logdb_rewrite refuses a log with a TEXT
 * column missing here.
 */
enum stored { STORED_COMMAND, STORED_PLAIN, STORED_KEPT };

static const struct {
    const char *table;
    const char *column;
    enum stored kind;
    const char *select; /* two key columns, then the text */
    const char *update; /* ?1 and ?2 the key, ?3 the text */
} stored[] = {
    {"captures", "agent", STORED_PLAIN, "SELECT id, 0, agent FROM captures",
     "UPDATE captures SET agent = ?3 WHERE id = ?1"},
    {"captures", "session_id", STORED_PLAIN, "SELECT id, 0, session_id FROM captures",
     "UPDATE captures SET session_id = ?3 WHERE id = ?1"},
    {"captures", "cwd", STORED_PLAIN, "SELECT id, 0, cwd FROM captures",
     "UPDATE captures SET cwd = ?3 WHERE id = ?1"},
    {"captures", "command", STORED_COMMAND, "SELECT id, 0, command FROM captures",
     "UPDATE captures SET command = ?3 WHERE id = ?1"},
    {"invocations", "tool", STORED_KEPT, NULL, NULL},
    {"invocations", "coarse", STORED_KEPT, NULL, NULL},
    {"invocations", "fine", STORED_KEPT, NULL, NULL},
    {"invocations", "argv", STORED_COMMAND, "SELECT capture_id, seq, argv FROM invocations",
     "UPDATE invocations SET argv = ?3 WHERE capture_id = ?1 AND seq = ?2"},
    {"opened", "id", STORED_KEPT, NULL, NULL},
    {"lookups", "id", STORED_KEPT, NULL, NULL},
    {"quiz", "id", STORED_KEPT, NULL, NULL},
    {"digests", "week", STORED_KEPT, NULL, NULL},
    {"digest_picks", "week", STORED_KEPT, NULL, NULL},
    {"digest_picks", "id", STORED_KEPT, NULL, NULL},
    {"digest_picks", "fine", STORED_KEPT, NULL, NULL},
    {"digest_picks", "example", STORED_COMMAND, "SELECT week, pos, example FROM digest_picks",
     "UPDATE digest_picks SET example = ?3 WHERE week = ?1 AND pos = ?2"},
    {"queue_marks", "sig", STORED_KEPT, NULL, NULL},
    {"wraps", "agent", STORED_PLAIN, "SELECT agent, 0, agent FROM wraps",
     "UPDATE wraps SET agent = ?3 WHERE agent = ?1"},
    {"wraps", "session_id", STORED_PLAIN, "SELECT agent, 0, session_id FROM wraps",
     "UPDATE wraps SET session_id = ?3 WHERE agent = ?1"},
};

/* What the queue leaves out, filled by logdb_documented. Temporary, so a read-only log has it too.
 */
static const char documented_sql[] =
    "CREATE TEMP TABLE documented (sig TEXT PRIMARY KEY) WITHOUT ROWID";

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
        exec(db, schema, err) != 0 || exec(db, documented_sql, err) != 0) {
        sqlite3_close(db);
        return -1;
    }
    *out = db;
    return 0;
}

int logdb_open_readonly(const char *path, sqlite3 **out, struct buf *err)
{
    sqlite3 *db = NULL;
    *out = NULL;
    int rc = sqlite3_open_v2(path, &db, SQLITE_OPEN_READONLY, NULL);
    if (rc != SQLITE_OK) {
        buf_printf(err, "open %s: %s", path, db ? sqlite3_errmsg(db) : sqlite3_errstr(rc));
        sqlite3_close(db);
        return -1;
    }
    sqlite3_busy_timeout(db, 5000);
    if (exec(db, documented_sql, err) != 0) {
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
        "SELECT i.fine, MIN(i.coarse), MIN(i.tool), COUNT(*), MAX(c.ts),"
        "  (SELECT i2.argv FROM invocations i2 JOIN captures c2 ON c2.id = i2.capture_id"
        "    WHERE i2.fine = i.fine ORDER BY c2.ts DESC, c2.id DESC LIMIT 1),"
        "  COALESCE(MAX(m.failed), 0)"
        " FROM invocations i JOIN captures c ON c.id = i.capture_id"
        " LEFT JOIN queue_marks m ON m.sig = i.fine"
        " WHERE i.fine NOT IN (SELECT sig FROM temp.documented)"
        "   AND m.declined IS NULL"
        "   AND (?1 IS NULL OR c.session_id = ?1)"
        " GROUP BY i.fine"
        " ORDER BY i.fine";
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
            sqlite3_column_int64(st, 6),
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

int logdb_decline(sqlite3 *db, const char *sig, long long ts_ms, struct buf *err)
{
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db,
                           "INSERT INTO queue_marks (sig, declined) VALUES (?1, ?2)"
                           " ON CONFLICT (sig) DO UPDATE SET declined = ?2",
                           -1, &st, NULL) != SQLITE_OK)
        return fail(db, err, "prepare decline");
    sqlite3_bind_text(st, 1, sig, -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 2, ts_ms);
    int rc = sqlite3_step(st) == SQLITE_DONE ? 0 : fail(db, err, "record decline");
    sqlite3_finalize(st);
    return rc;
}

int logdb_seen(sqlite3 *db, const char *fine, struct buf *err)
{
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, "SELECT 1 FROM invocations WHERE fine = ?1 LIMIT 1", -1, &st,
                           NULL) != SQLITE_OK)
        return fail(db, err, "prepare seen");
    sqlite3_bind_text(st, 1, fine, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_ROW && rc != SQLITE_DONE)
        return fail(db, err, "read seen");
    return rc == SQLITE_ROW;
}

int logdb_draft_failed(sqlite3 *db, const char *sig, struct buf *err)
{
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db,
                           "INSERT INTO queue_marks (sig, failed) VALUES (?1, 1)"
                           " ON CONFLICT (sig) DO UPDATE SET failed = failed + 1",
                           -1, &st, NULL) != SQLITE_OK)
        return fail(db, err, "prepare draft failure");
    sqlite3_bind_text(st, 1, sig, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st) == SQLITE_DONE ? 0 : fail(db, err, "record draft failure");
    sqlite3_finalize(st);
    return rc;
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
    if (each_row(db, summary, fine, row_summary, c, err) != 0) {
        sig_context_free(c);
        return -1;
    }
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

int logdb_agent_uses(sqlite3 *db, long long since_ms, queue_fn fn, void *ud, struct buf *err)
{
    static const char sql[] =
        "SELECT i.fine, MIN(i.coarse), MIN(i.tool), COUNT(*), MAX(c.ts),"
        "  (SELECT i2.argv FROM invocations i2 JOIN captures c2 ON c2.id = i2.capture_id"
        "    WHERE i2.fine = i.fine AND c2.agent != ?2 AND COALESCE(c2.exit_code, 0) = 0"
        "    ORDER BY c2.ts DESC, c2.id DESC LIMIT 1)"
        " FROM invocations i JOIN captures c ON c.id = i.capture_id"
        " WHERE c.ts >= ?1 AND c.agent != ?2 AND COALESCE(c.exit_code, 0) = 0"
        " GROUP BY i.fine"
        " ORDER BY i.fine";
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK)
        return fail(db, err, "prepare agent uses");
    sqlite3_bind_int64(st, 1, since_ms);
    bind_text(st, 2, LOGDB_AGENT_USER);
    int rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        struct queue_item u = {
            col(st, 0),
            col(st, 1),
            col(st, 2),
            sqlite3_column_int64(st, 3),
            sqlite3_column_int64(st, 4),
            col(st, 5),
            0,
        };
        if (fn(&u, ud)) {
            rc = SQLITE_DONE;
            break;
        }
    }
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? 0 : fail(db, err, "read agent uses");
}

int logdb_user_sigs(sqlite3 *db, user_sig_fn fn, void *ud, struct buf *err)
{
    static const char sql[] = "SELECT DISTINCT i.coarse, i.fine"
                              " FROM invocations i JOIN captures c ON c.id = i.capture_id"
                              " WHERE c.agent = ?1 AND COALESCE(c.exit_code, 0) = 0";
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK)
        return fail(db, err, "prepare user signatures");
    bind_text(st, 1, LOGDB_AGENT_USER);
    int rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW)
        fn(col(st, 0), col(st, 1), ud);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? 0 : fail(db, err, "read user signatures");
}

int logdb_agents(sqlite3 *db, agent_fn fn, void *ud, struct buf *err)
{
    static const char sql[] = "SELECT agent, count(*), max(ts) FROM captures"
                              " GROUP BY agent ORDER BY max(ts) DESC, agent";
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK)
        return fail(db, err, "prepare agents");
    int rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW)
        fn(col(st, 0), sqlite3_column_int64(st, 1), sqlite3_column_int64(st, 2), ud);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? 0 : fail(db, err, "read agents");
}

int logdb_wrap_end(sqlite3 *db, const char *agent, const char *session, long long ts_ms,
                   struct buf *err)
{
    static const char sql[] = "INSERT INTO wraps (agent, session_id, ended) VALUES (?1, ?2, ?3)"
                              " ON CONFLICT (agent) DO UPDATE SET"
                              " session_id = excluded.session_id, ended = excluded.ended";
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK)
        return fail(db, err, "prepare wrap");
    bind_text(st, 1, agent);
    bind_text(st, 2, session);
    sqlite3_bind_int64(st, 3, ts_ms);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? 0 : fail(db, err, "record wrap");
}

int logdb_session_seen(sqlite3 *db, const char *session, struct buf *err)
{
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, "SELECT 1 FROM captures WHERE session_id = ?1 LIMIT 1", -1, &st,
                           NULL) != SQLITE_OK)
        return fail(db, err, "prepare session");
    bind_text(st, 1, session);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_ROW && rc != SQLITE_DONE)
        return fail(db, err, "read session");
    return rc == SQLITE_ROW;
}

int logdb_wraps(sqlite3 *db, wrap_fn fn, void *ud, struct buf *err)
{
    static const char sql[] = "SELECT w.agent, w.ended,"
                              " EXISTS (SELECT 1 FROM captures c WHERE c.session_id = w.session_id)"
                              " FROM wraps w ORDER BY w.ended DESC, w.agent";
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK)
        return fail(db, err, "prepare wraps");
    int rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW)
        fn(col(st, 0), sqlite3_column_int64(st, 1), sqlite3_column_int(st, 2), ud);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? 0 : fail(db, err, "read wraps");
}

void digest_picks_add(struct digest_picks *p, const char *id, const char *fine, const char *example,
                      long long runs)
{
    struct digest_pick pick = {xstrdup(id), xstrdup(fine), xstrdup(example), runs};
    VEC_PUSH(p->v, p->n, p->cap, pick);
}

void digest_picks_free(struct digest_picks *p)
{
    for (size_t k = 0; k < p->n; k++) {
        free(p->v[k].id);
        free(p->v[k].fine);
        free(p->v[k].example);
    }
    free(p->v);
    memset(p, 0, sizeof *p);
}

int logdb_digest_load(sqlite3 *db, const char *week, struct digest_picks *p, struct buf *err)
{
    static const char sql[] = "SELECT id, fine, example, runs FROM digest_picks"
                              " WHERE week = ?1 ORDER BY pos";
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK)
        return fail(db, err, "prepare digest");
    bind_text(st, 1, week);
    int rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW)
        digest_picks_add(p, col(st, 0), col(st, 1), col(st, 2), sqlite3_column_int64(st, 3));
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? 0 : fail(db, err, "read digest");
}

int logdb_digest_store(sqlite3 *db, const char *week, const struct digest_picks *p, struct buf *err)
{
    sqlite3_stmt *wk = NULL, *ins = NULL;
    if (exec(db, "BEGIN IMMEDIATE", err) != 0)
        return -1;
    if (sqlite3_prepare_v2(db, "INSERT OR IGNORE INTO digests (week) VALUES (?1)", -1, &wk, NULL) !=
            SQLITE_OK ||
        sqlite3_prepare_v2(db,
                           "INSERT OR IGNORE INTO digest_picks (week, pos, id, fine, runs, example)"
                           " VALUES (?1, ?2, ?3, ?4, ?5, ?6)",
                           -1, &ins, NULL) != SQLITE_OK) {
        fail(db, err, "prepare digest");
        goto rollback;
    }
    bind_text(wk, 1, week);
    if (sqlite3_step(wk) != SQLITE_DONE) {
        fail(db, err, "store digest");
        goto rollback;
    }
    for (size_t k = 0; k < p->n; k++) {
        sqlite3_reset(ins);
        bind_text(ins, 1, week);
        sqlite3_bind_int64(ins, 2, (sqlite3_int64)k);
        bind_text(ins, 3, p->v[k].id);
        bind_text(ins, 4, p->v[k].fine);
        sqlite3_bind_int64(ins, 5, p->v[k].runs);
        bind_text(ins, 6, p->v[k].example);
        if (sqlite3_step(ins) != SQLITE_DONE) {
            fail(db, err, "store digest");
            goto rollback;
        }
    }
    sqlite3_finalize(wk);
    sqlite3_finalize(ins);
    return exec(db, "COMMIT", err);

rollback:
    sqlite3_finalize(wk);
    sqlite3_finalize(ins);
    sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
    return -1;
}

int logdb_digest_seen(sqlite3 *db, struct strlist *ids, struct buf *err)
{
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, "SELECT DISTINCT id FROM digest_picks", -1, &st, NULL) != SQLITE_OK)
        return fail(db, err, "prepare digest history");
    int rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW)
        strlist_push(ids, col(st, 0));
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? 0 : fail(db, err, "read digest history");
}

int logdb_digest_claim(sqlite3 *db, const char *week, long long ts_ms, int *claimed,
                       struct buf *err)
{
    sqlite3_stmt *st = NULL;
    *claimed = 0;
    if (sqlite3_prepare_v2(db, "UPDATE digests SET shown = ?2 WHERE week = ?1 AND shown IS NULL",
                           -1, &st, NULL) != SQLITE_OK)
        return fail(db, err, "prepare digest claim");
    bind_text(st, 1, week);
    sqlite3_bind_int64(st, 2, ts_ms);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE)
        return fail(db, err, "claim digest");
    *claimed = sqlite3_changes(db) > 0;
    return 0;
}

int logdb_digest_shown(sqlite3 *db, const char *week, int *shown, struct buf *err)
{
    sqlite3_stmt *st = NULL;
    *shown = 0;
    if (sqlite3_prepare_v2(db, "SELECT shown IS NOT NULL FROM digests WHERE week = ?1", -1, &st,
                           NULL) != SQLITE_OK)
        return fail(db, err, "prepare digest shown");
    bind_text(st, 1, week);
    int rc = sqlite3_step(st);
    if (rc == SQLITE_ROW)
        *shown = sqlite3_column_int(st, 0);
    sqlite3_finalize(st);
    return rc == SQLITE_ROW || rc == SQLITE_DONE ? 0 : fail(db, err, "read digest shown");
}

int logdb_open_mark(sqlite3 *db, const char *id, long long ts_ms, struct buf *err)
{
    static const char sql[] = "INSERT INTO opened (id, ts) VALUES (?1, ?2)"
                              " ON CONFLICT (id) DO UPDATE SET ts = MAX(ts, excluded.ts)";
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK)
        return fail(db, err, "prepare opened");
    bind_text(st, 1, id);
    sqlite3_bind_int64(st, 2, ts_ms);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? 0 : fail(db, err, "record opened");
}

int logdb_open_last(sqlite3 *db, const char *id, long long *ts_ms, struct buf *err)
{
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, "SELECT ts FROM opened WHERE id = ?1", -1, &st, NULL) != SQLITE_OK)
        return fail(db, err, "prepare opened");
    bind_text(st, 1, id);
    int rc = sqlite3_step(st);
    if (rc == SQLITE_ROW)
        *ts_ms = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    if (rc != SQLITE_ROW && rc != SQLITE_DONE)
        return fail(db, err, "read opened");
    return rc == SQLITE_ROW ? 0 : 1;
}

int logdb_lookup_mark(sqlite3 *db, const char *id, long long ts_ms, struct buf *err)
{
    static const char sql[] =
        "INSERT INTO lookups (id, n, ts) VALUES (?1, 1, ?2)"
        " ON CONFLICT (id) DO UPDATE SET n = n + 1, ts = MAX(ts, excluded.ts)";
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK)
        return fail(db, err, "prepare lookups");
    bind_text(st, 1, id);
    sqlite3_bind_int64(st, 2, ts_ms);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? 0 : fail(db, err, "record lookup");
}

int logdb_lookup_last(sqlite3 *db, const char *id, long long *n, long long *ts_ms, struct buf *err)
{
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, "SELECT n, ts FROM lookups WHERE id = ?1", -1, &st, NULL) !=
        SQLITE_OK)
        return fail(db, err, "prepare lookups");
    bind_text(st, 1, id);
    int rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
        *n = sqlite3_column_int64(st, 0);
        *ts_ms = sqlite3_column_int64(st, 1);
    }
    sqlite3_finalize(st);
    if (rc != SQLITE_ROW && rc != SQLITE_DONE)
        return fail(db, err, "read lookups");
    return rc == SQLITE_ROW ? 0 : 1;
}

int logdb_quiz_answer(sqlite3 *db, const char *id, int knew, long long ts_ms, struct buf *err)
{
    static const char sql[] = "INSERT INTO quiz (id, ts, streak) VALUES (?1, ?2, ?3)"
                              " ON CONFLICT (id) DO UPDATE SET ts = excluded.ts,"
                              " streak = CASE WHEN ?3 THEN streak + 1 ELSE 0 END";
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK)
        return fail(db, err, "prepare quiz answer");
    bind_text(st, 1, id);
    sqlite3_bind_int64(st, 2, ts_ms);
    sqlite3_bind_int(st, 3, knew != 0);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? 0 : fail(db, err, "record quiz answer");
}

int logdb_quiz_last(sqlite3 *db, const char *id, long long *ts_ms, int *streak, struct buf *err)
{
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, "SELECT ts, streak FROM quiz WHERE id = ?1", -1, &st, NULL) !=
        SQLITE_OK)
        return fail(db, err, "prepare quiz");
    bind_text(st, 1, id);
    int rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
        *ts_ms = sqlite3_column_int64(st, 0);
        *streak = sqlite3_column_int(st, 1);
    }
    sqlite3_finalize(st);
    if (rc != SQLITE_ROW && rc != SQLITE_DONE)
        return fail(db, err, "read quiz");
    return rc == SQLITE_ROW ? 0 : 1;
}

/* Rewriting what is stored ------------------------------------------------ */

struct rewrite {
    sqlite3_value *a;
    sqlite3_value *b;
    char *text;
};

static int rewrite_table(sqlite3 *db, size_t t, logdb_rewrite_fn fn, void *ud, long long *changed,
                         struct buf *err)
{
    sqlite3_stmt *sel = NULL, *upd = NULL;
    struct rewrite *v = NULL;
    size_t n = 0, cap = 0;
    int rc = -1, step = SQLITE_DONE;
    if (sqlite3_prepare_v2(db, stored[t].select, -1, &sel, NULL) != SQLITE_OK ||
        sqlite3_prepare_v2(db, stored[t].update, -1, &upd, NULL) != SQLITE_OK) {
        fail(db, err, "prepare rewrite");
        goto done;
    }

    /* Read everything first, so no update runs under the open read. */
    while ((step = sqlite3_step(sel)) == SQLITE_ROW) {
        const char *text = (const char *)sqlite3_column_text(sel, 2);
        char *next = text ? fn(text, stored[t].kind == STORED_COMMAND, ud) : NULL;
        if (!next)
            continue;
        struct rewrite r = {sqlite3_value_dup(sqlite3_column_value(sel, 0)),
                            sqlite3_value_dup(sqlite3_column_value(sel, 1)), next};
        if (!r.a || !r.b)
            die_oom();
        VEC_PUSH(v, n, cap, r);
    }
    if (step != SQLITE_DONE) {
        fail(db, err, "read stored text");
        goto done;
    }
    for (size_t k = 0; k < n; k++) {
        sqlite3_reset(upd);
        sqlite3_bind_value(upd, 1, v[k].a);
        sqlite3_bind_value(upd, 2, v[k].b);
        sqlite3_bind_text(upd, 3, v[k].text, -1, SQLITE_STATIC);
        if (sqlite3_step(upd) != SQLITE_DONE) {
            fail(db, err, "rewrite stored text");
            goto done;
        }
    }
    *changed += (long long)n;
    rc = 0;
done:
    for (size_t k = 0; k < n; k++) {
        sqlite3_value_free(v[k].a);
        sqlite3_value_free(v[k].b);
        free(v[k].text);
    }
    free(v);
    sqlite3_finalize(sel);
    sqlite3_finalize(upd);
    return rc;
}

/* Whether every TEXT column of the log has a row in stored, so redact can leave none behind. */
static int stored_covers(sqlite3 *db, struct buf *err)
{
    static const char sql[] = "SELECT m.name, p.name FROM sqlite_schema AS m,"
                              " pragma_table_info(m.name) AS p"
                              " WHERE m.type = 'table' AND m.name NOT LIKE 'sqlite\\_%' ESCAPE '\\'"
                              " AND p.type = 'TEXT'";
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK)
        return fail(db, err, "prepare schema check");
    int rc = 0, step = SQLITE_DONE;
    while (rc == 0 && (step = sqlite3_step(st)) == SQLITE_ROW) {
        const char *table = col(st, 0), *column = col(st, 1);
        size_t k = 0;
        while (k < ARRAY_LEN(stored) &&
               (strcmp(stored[k].table, table) != 0 || strcmp(stored[k].column, column) != 0))
            k++;
        if (k == ARRAY_LEN(stored)) {
            buf_printf(err, "%s.%s holds text this vade cannot redact; nothing was rewritten",
                       table, column);
            rc = -1;
        }
    }
    if (rc == 0 && step != SQLITE_DONE)
        rc = fail(db, err, "read the schema");
    sqlite3_finalize(st);
    return rc;
}

int logdb_rewrite(sqlite3 *db, logdb_rewrite_fn fn, void *ud, long long *changed, struct buf *err)
{
    *changed = 0;
    if (exec(db, "PRAGMA secure_delete = ON; BEGIN IMMEDIATE", err) != 0)
        return -1;
    if (stored_covers(db, err) != 0) {
        sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
        return -1;
    }
    for (size_t t = 0; t < ARRAY_LEN(stored); t++) {
        if (stored[t].kind == STORED_KEPT)
            continue;
        if (rewrite_table(db, t, fn, ud, changed, err) != 0) {
            sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
            return -1;
        }
    }
    if (exec(db, "COMMIT", err) != 0) {
        sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
        return -1;
    }

    /* VACUUM writes the file anew, and the checkpoint empties the WAL that held the old pages.
       It runs even with nothing changed, since an earlier run may have stopped short of it. */
    if (exec(db, "VACUUM", err) != 0)
        return 1;
    if (sqlite3_wal_checkpoint_v2(db, NULL, SQLITE_CHECKPOINT_TRUNCATE, NULL, NULL) != SQLITE_OK) {
        fail(db, err, "checkpoint");
        return 1;
    }
    return 0;
}
