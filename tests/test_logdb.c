#include "test.h"

#include "logdb.h"

#include <stdlib.h>

struct seen {
    struct buf rows;
    int stop_after;
    int calls;
};

static int record(const struct queue_item *it, void *ud)
{
    struct seen *s = ud;
    buf_printf(&s->rows, "%s %s %lld %lld [%s]\n", it->fine, it->tool, it->count, it->last_ms,
               it->example);
    return ++s->calls == s->stop_after;
}

static void insert(sqlite3 *db, long long ts, const char *cmd)
{
    struct analysis a;
    struct buf err = BUF_INIT;
    analyze(cmd, &a);
    struct log_row row = {ts, "test", NULL, "/tmp", a.redacted, 1, 0};
    CHECK_INT(logdb_insert(db, &row, &a, &err), 0);
    CHECK_STR(buf_str(&err), "");
    analysis_free(&a);
    buf_free(&err);
}

static long long count(sqlite3 *db, const char *sql)
{
    sqlite3_stmt *st;
    long long n = -1;
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW)
        n = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    return n;
}

static void test_queue_order(void)
{
    sqlite3 *db;
    struct buf err = BUF_INIT;
    CHECK_INT(logdb_open(":memory:", &db, &err), 0);

    insert(db, 1000, "git status");
    insert(db, 2000, "git merge --no-ff a");
    insert(db, 3000, "git merge --no-ff b && git status");
    insert(db, 4000, "ls -la");
    insert(db, 5000, "ls -la /x");

    struct seen s = {BUF_INIT, 0, 0};
    CHECK_INT(logdb_queue(db, record, &s, &err), 0);
    CHECK_STR(buf_str(&s.rows), "ls::-la ls 2 5000 [ls -la /x]\n"
                                "git:merge:--no-ff git 2 3000 [git merge --no-ff b]\n"
                                "git:status git 2 3000 [git status]\n");
    CHECK_INT(count(db, "SELECT COUNT(*) FROM captures"), 5);
    CHECK_INT(count(db, "SELECT COUNT(*) FROM invocations"), 6);
    CHECK_INT(count(db, "SELECT exit_code FROM captures WHERE id = 1"), 0);

    buf_free(&s.rows);
    struct seen one = {BUF_INIT, 1, 0};
    CHECK_INT(logdb_queue(db, record, &one, &err), 0);
    CHECK_INT(one.calls, 1);
    buf_free(&one.rows);
    sqlite3_close(db);
    buf_free(&err);
}

static void test_null_fields(void)
{
    sqlite3 *db;
    struct buf err = BUF_INIT;
    struct analysis a;
    CHECK_INT(logdb_open(":memory:", &db, &err), 0);
    analyze("make", &a);
    struct log_row row = {1, "shim", NULL, NULL, a.redacted, 0, 0};
    CHECK_INT(logdb_insert(db, &row, &a, &err), 0);
    CHECK_INT(count(db, "SELECT COUNT(*) FROM captures WHERE exit_code IS NULL AND cwd IS NULL"),
              1);
    analysis_free(&a);
    sqlite3_close(db);
    buf_free(&err);
}

static void test_error_paths(void)
{
    sqlite3 *db;
    struct buf err = BUF_INIT;
    struct analysis a;

    CHECK_INT(logdb_open("/dev/null/nope/log.db", &db, &err), -1);
    CHECK(db == NULL);
    CHECK(err.len > 0);

    /* A failed invocation insert rolls the capture back too. */
    buf_reset(&err);
    CHECK_INT(logdb_open(":memory:", &db, &err), 0);
    sqlite3_exec(db, "DROP TABLE invocations", NULL, NULL, NULL);
    analyze("git status", &a);
    struct log_row row = {1, "t", NULL, NULL, a.redacted, 0, 0};
    CHECK_INT(logdb_insert(db, &row, &a, &err), -1);
    CHECK_INT(count(db, "SELECT COUNT(*) FROM captures"), 0);

    buf_reset(&err);
    struct seen s = {BUF_INIT, 0, 0};
    CHECK_INT(logdb_queue(db, record, &s, &err), -1);
    buf_free(&s.rows);

    buf_reset(&err);
    sqlite3_exec(db, "DROP TABLE captures", NULL, NULL, NULL);
    CHECK_INT(logdb_insert(db, &row, &a, &err), -1);

    /* BEGIN IMMEDIATE fails inside an open transaction. */
    buf_reset(&err);
    sqlite3_exec(db, "BEGIN", NULL, NULL, NULL);
    CHECK_INT(logdb_insert(db, &row, &a, &err), -1);
    analysis_free(&a);
    sqlite3_close(db);
    buf_free(&err);
}

static void test_schema_version(void)
{
    const char *home = test_home_begin();
    struct buf path = BUF_INIT, err = BUF_INIT;
    sqlite3 *db;
    buf_printf(&path, "%s/log.db", home);

    CHECK_INT(logdb_open(path.ptr, &db, &err), 0);
    sqlite3_close(db);
    CHECK_INT(logdb_open(path.ptr, &db, &err), 0);
    CHECK_INT(count(db, "PRAGMA user_version"), LOGDB_SCHEMA_VERSION);
    sqlite3_exec(db, "PRAGMA user_version = 99", NULL, NULL, NULL);
    sqlite3_close(db);

    CHECK_INT(logdb_open(path.ptr, &db, &err), -1);
    CHECK(strstr(buf_str(&err), "schema 99") != NULL);

    buf_free(&path);
    buf_free(&err);
    test_home_end();
}

void suite_logdb(void)
{
    RUN(test_queue_order);
    RUN(test_null_fields);
    RUN(test_error_paths);
    RUN(test_schema_version);
}
