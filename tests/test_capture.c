#include "test.h"

#include "capture.h"

#include <stdlib.h>
#include <sys/stat.h>

static sqlite3 *memdb(void)
{
    sqlite3 *db = NULL;
    sqlite3_open(":memory:", &db);
    return db;
}

static void test_parse_full(void)
{
    sqlite3 *db = memdb();
    struct capture c;
    struct buf err = BUF_INIT;
    CHECK_INT(capture_parse_json(db,
                                 "{\"command\": \"git merge --no-ff main\", \"cwd\": \"/src\","
                                 " \"exit_code\": 1, \"timestamp\": 1762437120.5,"
                                 " \"agent\": \"claude-code\", \"session_id\": \"s1\"}",
                                 &c, &err),
              0);
    CHECK_STR(c.command, "git merge --no-ff main");
    CHECK_STR(c.cwd, "/src");
    CHECK_STR(c.agent, "claude-code");
    CHECK_STR(c.session_id, "s1");
    CHECK_INT(c.has_exit, 1);
    CHECK_INT(c.exit_code, 1);
    CHECK_INT(c.ts_ms, 1762437120500LL);
    capture_free(&c);
    CHECK(c.command == NULL);

    long long before = now_ms();
    CHECK_INT(
        capture_parse_json(db, "{\"command\": \"ls\", \"cwd\": null, \"timestamp\": 7}", &c, &err),
        0);
    CHECK_STR(c.agent, "unknown");
    CHECK(c.cwd == NULL);
    CHECK_INT(c.has_exit, 0);
    CHECK_INT(c.ts_ms, 7000);
    capture_free(&c);

    CHECK_INT(capture_parse_json(db, "{\"command\": \"ls\"}", &c, &err), 0);
    CHECK(c.ts_ms >= before);
    capture_free(&c);
    buf_free(&err);
    sqlite3_close(db);
}

static void test_parse_errors(void)
{
    static const struct {
        const char *json, *err;
    } cases[] = {
        {"not json", "capture: input is not valid JSON"},
        {"", "capture: input is not valid JSON"},
        {"[1]", "capture: input must be a JSON object"},
        {"{}", "capture: command must be a string"},
        {"{\"command\": 3}", "capture: command must be a string"},
        {"{\"command\": \"ls\", \"cwd\": 1}", "capture: cwd must be a string"},
        {"{\"command\": \"ls\", \"agent\": []}", "capture: agent must be a string"},
        {"{\"command\": \"ls\", \"exit_code\": \"0\"}", "capture: exit_code must be an integer"},
        {"{\"command\": \"ls\", \"exit_code\": 99999999999}", "capture: exit_code is out of range"},
        {"{\"command\": \"ls\", \"timestamp\": \"now\"}",
         "capture: timestamp must be a number of seconds"},
        {"{\"command\": \"ls\", \"timestamp\": -1}", "capture: timestamp is out of range"},
    };
    sqlite3 *db = memdb();
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct capture c;
        struct buf err = BUF_INIT;
        CHECK_INT(capture_parse_json(db, cases[k].json, &c, &err), -1);
        CHECK_STR(buf_str(&err), cases[k].err);
        CHECK(c.command == NULL);
        buf_free(&err);
    }
    sqlite3_close(db);
}

static void test_store(void)
{
    test_home_begin();
    sqlite3 *db;
    struct buf err = BUF_INIT;
    int stored = -1;
    CHECK_INT(capture_open(&db, &err), 0);

    struct capture c = {xstrdup("make test"), NULL, xstrdup("t"), NULL, 1, 0, 0};
    CHECK_INT(capture_store(db, &c, &stored, &err), 0);
    CHECK_INT(stored, 1);
    capture_free(&c);

    struct capture denied = {xstrdup("pass show x"), NULL, NULL, NULL, 2, 0, 0};
    CHECK_INT(capture_store(db, &denied, &stored, &err), 0);
    CHECK_INT(stored, 0);
    capture_free(&denied);

    struct capture blank = {xstrdup("  # nothing"), NULL, NULL, NULL, 3, 0, 0};
    CHECK_INT(capture_store(db, &blank, &stored, &err), 0);
    CHECK_INT(stored, 0);
    capture_free(&blank);

    sqlite3_exec(db, "DROP TABLE invocations", NULL, NULL, NULL);
    struct capture broken = {xstrdup("ls"), NULL, NULL, NULL, 4, 0, 0};
    CHECK_INT(capture_store(db, &broken, &stored, &err), -1);
    CHECK_INT(stored, 0);
    capture_free(&broken);

    sqlite3_close(db);
    buf_free(&err);
    test_home_end();
}

static void test_open_permissions(void)
{
    const char *home = test_home_begin();
    struct buf path = BUF_INIT, err = BUF_INIT;
    struct stat st;
    sqlite3 *db;

    buf_printf(&path, "%s/nested/vade", home);
    setenv("VADE_HOME", path.ptr, 1);
    CHECK_INT(capture_open(&db, &err), 0);
    sqlite3_close(db);
    CHECK(stat(path.ptr, &st) == 0 && (st.st_mode & 0777) == 0700);
    buf_puts(&path, "/log.db");
    CHECK(stat(path.ptr, &st) == 0 && (st.st_mode & 0777) == 0600);

    setenv("VADE_HOME", "/dev/null/vade", 1);
    CHECK_INT(capture_open(&db, &err), -1);
    CHECK(db == NULL);

    buf_reset(&err);
    setenv("VADE_HOME", home, 1);
    chmod(home, 0500);
    CHECK_INT(capture_open(&db, &err), -1);
    chmod(home, 0700);

    char *saved = getenv("HOME") ? xstrdup(getenv("HOME")) : NULL;
    unsetenv("VADE_HOME");
    unsetenv("HOME");
    buf_reset(&err);
    CHECK_INT(capture_open(&db, &err), -1);
    CHECK_STR(buf_str(&err), "neither VADE_HOME nor HOME is set");
    if (saved)
        setenv("HOME", saved, 1);
    free(saved);

    buf_free(&path);
    buf_free(&err);
    test_home_end();
}

void suite_capture(void)
{
    RUN(test_parse_full);
    RUN(test_parse_errors);
    RUN(test_store);
    RUN(test_open_permissions);
}
