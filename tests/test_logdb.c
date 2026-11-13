#include "test.h"

#include "logdb.h"

#include <stdlib.h>

struct seen {
    struct buf rows;
    int stop_after;
    int calls;
};

static int record_failed(const struct queue_item *it, void *ud)
{
    struct seen *s = ud;
    buf_printf(&s->rows, "%s %lld\n", it->fine, it->failed);
    return 0;
}

static int record(const struct queue_item *it, void *ud)
{
    struct seen *s = ud;
    buf_printf(&s->rows, "%s %s %s %lld %lld [%s]\n", it->fine, it->coarse, it->tool, it->count,
               it->last_ms, it->example);
    return ++s->calls == s->stop_after;
}

static void insert_as(sqlite3 *db, long long ts, const char *cmd, const char *session,
                      const char *cwd, int exit_code)
{
    struct analysis a;
    struct buf err = BUF_INIT;
    analyze(cmd, &a);
    struct log_row row = {ts, "test", session, cwd, a.redacted, 1, exit_code};
    CHECK_INT(logdb_insert(db, &row, &a, &err), 0);
    CHECK_STR(buf_str(&err), "");
    analysis_free(&a);
    buf_free(&err);
}

static void insert(sqlite3 *db, long long ts, const char *cmd)
{
    insert_as(db, ts, cmd, NULL, "/tmp", 0);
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

static void test_queue_rows(void)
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
    CHECK_INT(logdb_queue(db, NULL, record, &s, &err), 0);
    CHECK_STR(buf_str(&s.rows), "git:merge:--no-ff git:merge git 2 3000 [git merge --no-ff b]\n"
                                "git:status git:status git 2 3000 [git status]\n"
                                "ls::-a,-l ls ls 2 5000 [ls -la /x]\n");
    CHECK_INT(count(db, "SELECT COUNT(*) FROM captures"), 5);
    CHECK_INT(count(db, "SELECT COUNT(*) FROM invocations"), 6);
    CHECK_INT(count(db, "SELECT exit_code FROM captures WHERE id = 1"), 0);

    buf_free(&s.rows);
    struct seen one = {BUF_INIT, 1, 0};
    CHECK_INT(logdb_queue(db, NULL, record, &one, &err), 0);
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
    CHECK_INT(logdb_queue(db, NULL, record, &s, &err), -1);
    struct sig_context c;
    CHECK_INT(logdb_context(db, "git:status", &c, &err), -1);
    struct strlist none = STRLIST_INIT;
    sqlite3_exec(db, "DROP TABLE temp.documented", NULL, NULL, NULL);
    CHECK_INT(logdb_documented(db, &none, &err), -1);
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
    insert(db, 1000, "git status");
    sqlite3_close(db);
    CHECK_INT(logdb_open(path.ptr, &db, &err), 0);
    CHECK_INT(count(db, "SELECT COUNT(*) FROM captures"), 1);
    sqlite3_close(db);

    buf_free(&path);
    buf_free(&err);
    test_home_end();
}

static void test_documented_and_session(void)
{
    sqlite3 *db;
    struct buf err = BUF_INIT;
    CHECK_INT(logdb_open(":memory:", &db, &err), 0);
    insert_as(db, 1000, "git status", "s1", "/tmp", 0);
    insert_as(db, 2000, "git merge --no-ff a", "s1", "/tmp", 0);
    insert_as(db, 3000, "git push", "s2", "/tmp", 0);

    struct strlist sigs = STRLIST_INIT;
    strlist_push(&sigs, "git:status");
    strlist_push(&sigs, "git:status");
    CHECK_INT(logdb_documented(db, &sigs, &err), 0);
    struct seen s = {BUF_INIT, 0, 0};
    CHECK_INT(logdb_queue(db, NULL, record, &s, &err), 0);
    CHECK_STR(buf_str(&s.rows), "git:merge:--no-ff git:merge git 1 2000 [git merge --no-ff a]\n"
                                "git:push git:push git 1 3000 [git push]\n");
    buf_reset(&s.rows);
    CHECK_INT(logdb_queue(db, "s1", record, &s, &err), 0);
    CHECK_STR(buf_str(&s.rows), "git:merge:--no-ff git:merge git 1 2000 [git merge --no-ff a]\n");

    /* A new set replaces the old one. */
    strlist_free(&sigs);
    CHECK_INT(logdb_documented(db, &sigs, &err), 0);
    buf_reset(&s.rows);
    CHECK_INT(logdb_queue(db, "s1", record, &s, &err), 0);
    CHECK(strstr(buf_str(&s.rows), "git:status") != NULL);
    buf_free(&s.rows);
    sqlite3_close(db);
    buf_free(&err);
}

static void test_context(void)
{
    sqlite3 *db;
    struct buf err = BUF_INIT;
    struct sig_context c;
    CHECK_INT(logdb_open(":memory:", &db, &err), 0);
    insert_as(db, 1000, "git switch feature", "s1", "/src/app", 0);
    insert_as(db, 2000, "git merge --no-ff main", "s1", "/src/app", 1);
    insert_as(db, 3000, "git push", "s1", "/src/app", 0);
    insert_as(db, 4000, "git merge --no-ff main", "s2", "/src/api/", 0);
    insert_as(db, 5000, "git merge --squash topic", "s2", NULL, 0);
    insert_as(db, 999000, "git merge --no-ff other", "s2", "/", 0);
    insert_as(db, 999500, "make", "other-session", "/x", 0);

    CHECK_INT(logdb_context(db, "git:merge:--no-ff", &c, &err), 0);
    CHECK_STR(c.fine, "git:merge:--no-ff");
    CHECK_STR(c.coarse, "git:merge");
    CHECK_STR(c.tool, "git");
    CHECK_INT(c.count, 3);
    CHECK_INT(c.failed, 1);
    CHECK_INT(c.nexamples, 2);
    CHECK_STR(c.examples[0].text, "git merge --no-ff main");
    CHECK_INT(c.examples[0].count, 2);
    CHECK_INT(c.nsiblings, 2);
    CHECK_STR(c.siblings[0].text, "git:merge:--no-ff");
    CHECK_STR(c.siblings[1].text, "git:merge:--squash");

    /* Neighbours come from the same session, within ten minutes. */
    CHECK_INT(c.before.n, 1);
    CHECK_STR(c.before.v[0], "git switch feature");
    CHECK_INT(c.after.n, 2);
    CHECK_STR(c.after.v[0], "git merge --squash topic");
    CHECK_STR(c.after.v[1], "git push");
    CHECK_INT(c.dirs.n, 3);
    CHECK_STR(c.dirs.v[0], "/");
    CHECK_STR(c.dirs.v[1], "api");
    CHECK_STR(c.dirs.v[2], "app");
    sig_context_free(&c);

    CHECK_INT(logdb_context(db, "never:seen", &c, &err), 1);
    CHECK(c.fine == NULL);
    sqlite3_close(db);
    buf_free(&err);
}

static void test_opened(void)
{
    sqlite3 *db;
    struct buf err = BUF_INIT;
    long long ts = -1;
    CHECK_INT(logdb_open(":memory:", &db, &err), 0);
    CHECK_INT(logdb_open_last(db, "git/x", &ts, &err), 1);
    CHECK_INT(ts, -1);
    CHECK_INT(logdb_open_mark(db, "git/x", 500, &err), 0);
    CHECK_INT(logdb_open_last(db, "git/x", &ts, &err), 0);
    CHECK_INT(ts, 500);
    CHECK_INT(logdb_open_mark(db, "git/x", 900, &err), 0);
    CHECK_INT(logdb_open_mark(db, "git/x", 700, &err), 0);
    CHECK_INT(logdb_open_last(db, "git/x", &ts, &err), 0);
    CHECK_INT(ts, 900);
    sqlite3_close(db);
    buf_free(&err);
}

static void test_lookups(void)
{
    sqlite3 *db;
    struct buf err = BUF_INIT;
    long long n = -1, ts = -1;
    CHECK_INT(logdb_open(":memory:", &db, &err), 0);
    CHECK_INT(logdb_lookup_last(db, "git/x", &n, &ts, &err), 1);
    CHECK_INT(n, -1);
    CHECK_INT(logdb_lookup_mark(db, "git/x", 900, &err), 0);
    CHECK_INT(logdb_lookup_mark(db, "git/x", 700, &err), 0);
    CHECK_INT(logdb_lookup_last(db, "git/x", &n, &ts, &err), 0);
    CHECK_INT(n, 2);
    CHECK_INT(ts, 900);
    CHECK_INT(logdb_open_last(db, "git/x", &ts, &err), 1);
    sqlite3_close(db);
    buf_free(&err);
}

static int record_use(const struct queue_item *u, void *ud)
{
    struct buf *b = ud;
    buf_printf(b, "%s %s %s %lld %lld [%s]\n", u->fine, u->coarse, u->tool, u->count, u->last_ms,
               u->example);
    return 0;
}

static int stop_use(const struct queue_item *u, void *ud)
{
    (void)u;
    (*(int *)ud)++;
    return 1;
}

static void insert_agent(sqlite3 *db, long long ts, const char *agent, const char *cmd, int code)
{
    struct analysis a;
    struct buf err = BUF_INIT;
    analyze(cmd, &a);
    struct log_row row = {ts, agent, NULL, NULL, a.redacted, 1, code};
    CHECK_INT(logdb_insert(db, &row, &a, &err), 0);
    analysis_free(&a);
    buf_free(&err);
}

static void test_agent_uses(void)
{
    sqlite3 *db;
    struct buf err = BUF_INIT, rows = BUF_INIT;
    CHECK_INT(logdb_open(":memory:", &db, &err), 0);
    insert_agent(db, 50, "claude-code", "git merge --no-ff old", 0); /* before the window */
    insert_agent(db, 100, "claude-code", "git merge --no-ff a", 0);
    insert_agent(db, 200, "claude-code", "git merge --no-ff b", 0);
    insert_agent(db, 250, "claude-code", "git merge --no-ff broken", 1); /* it failed */
    insert_agent(db, 300, "shim", "jq -r .x", 0);
    insert_agent(db, 400, "claude-code", "rg -l foo", 2);   /* it only ever failed */
    insert_agent(db, 600, LOGDB_AGENT_USER, "make -j4", 0); /* no agent ran this */
    CHECK_INT(logdb_agent_uses(db, 100, record_use, &rows, &err), 0);
    CHECK_STR(rows.ptr, "git:merge:--no-ff git:merge git 2 200 [git merge --no-ff b]\n"
                        "jq::-r jq jq 1 300 [jq -r .x]\n");
    int calls = 0;
    CHECK_INT(logdb_agent_uses(db, 0, stop_use, &calls, &err), 0);
    CHECK_INT(calls, 1);
    sqlite3_close(db);
    buf_free(&err);
    buf_free(&rows);
}

static void test_digest_storage(void)
{
    sqlite3 *db;
    struct buf err = BUF_INIT;
    struct digest_picks in = {NULL, 0, 0}, out = {NULL, 0, 0};
    struct strlist seen = STRLIST_INIT;
    int claimed = -1;
    int shown = -1;
    CHECK_INT(logdb_open(":memory:", &db, &err), 0);
    CHECK_INT(logdb_digest_load(db, "2026-W45", &out, &err), 0);
    CHECK_INT(out.n, 0);
    CHECK_INT(logdb_digest_claim(db, "2026-W45", 1, &claimed, &err), 0);
    CHECK_INT(claimed, 0);
    CHECK_INT(logdb_digest_shown(db, "2026-W45", &shown, &err), 0);
    CHECK_INT(shown, 0);

    digest_picks_add(&in, "git/a", "git:a:--x", "git a --x", 5);
    digest_picks_add(&in, "git/b", "git:b", "git b", 2);
    CHECK_INT(logdb_digest_store(db, "2026-W45", &in, &err), 0);
    CHECK_INT(logdb_digest_store(db, "2026-W45", &in, &err), 0);
    CHECK_INT(logdb_digest_load(db, "2026-W45", &out, &err), 0);
    CHECK_INT(out.n, 2);
    CHECK_STR(out.v[0].id, "git/a");
    CHECK_STR(out.v[0].fine, "git:a:--x");
    CHECK_STR(out.v[0].example, "git a --x");
    CHECK_INT(out.v[0].runs, 5);
    CHECK_STR(out.v[1].id, "git/b");

    CHECK_INT(logdb_digest_shown(db, "2026-W45", &shown, &err), 0);
    CHECK_INT(shown, 0);
    CHECK_INT(logdb_digest_claim(db, "2026-W45", 9, &claimed, &err), 0);
    CHECK_INT(claimed, 1);
    CHECK_INT(logdb_digest_shown(db, "2026-W45", &shown, &err), 0);
    CHECK_INT(shown, 1);
    CHECK_INT(logdb_digest_claim(db, "2026-W45", 9, &claimed, &err), 0);
    CHECK_INT(claimed, 0);

    CHECK_INT(logdb_digest_seen(db, &seen, &err), 0);
    CHECK_INT(seen.n, 2);
    CHECK(strlist_has(&seen, "git/a") && strlist_has(&seen, "git/b"));

    sqlite3_exec(db, "DROP TABLE digest_picks; DROP TABLE digests", NULL, NULL, NULL);
    CHECK_INT(logdb_digest_shown(db, "2026-W45", &shown, &err), -1);
    CHECK(strstr(err.ptr, "prepare digest shown") != NULL);

    digest_picks_free(&in);
    digest_picks_free(&out);
    strlist_free(&seen);
    sqlite3_close(db);
    buf_free(&err);
}

static void test_seen_and_readonly(void)
{
    const char *home = test_home_begin();
    sqlite3 *db = NULL;
    struct buf err = BUF_INIT, path = BUF_INIT;
    struct strlist sigs = STRLIST_INIT;
    struct seen s = {BUF_INIT, 0, 0};
    buf_printf(&path, "%s/log.db", home);
    CHECK_INT(logdb_open(path.ptr, &db, &err), 0);
    insert(db, 100, "jq .a");
    insert(db, 101, "rsync -a x y");
    CHECK_INT(logdb_seen(db, "jq", &err), 1);
    CHECK_INT(logdb_seen(db, "jq::-r", &err), 0);
    sqlite3_close(db);

    /* A read-only log still ranks the queue, and refuses every change. */
    CHECK_INT(logdb_open_readonly(path.ptr, &db, &err), 0);
    strlist_push(&sigs, "jq");
    CHECK_INT(logdb_documented(db, &sigs, &err), 0);
    CHECK_INT(logdb_queue(db, NULL, record, &s, &err), 0);
    CHECK(strncmp(s.rows.ptr, "rsync::-a ", 10) == 0 && strstr(s.rows.ptr, "\njq") == NULL);
    CHECK_INT(logdb_decline(db, "rsync::-a", 1, &err), -1);
    sqlite3_close(db);

    CHECK_INT(logdb_open(":memory:", &db, &err), 0);
    sqlite3_exec(db, "DROP TABLE invocations", NULL, NULL, NULL);
    buf_reset(&err);
    CHECK_INT(logdb_seen(db, "jq", &err), -1);
    CHECK(strstr(err.ptr, "prepare seen") != NULL);
    sqlite3_close(db);
    strlist_free(&sigs);
    buf_free(&s.rows);
    buf_free(&err);
    buf_free(&path);
    test_home_end();
}

static void record_wrap(const char *agent, long long ended_ms, int captured, void *ud)
{
    buf_printf(ud, "%s %lld %d\n", agent, ended_ms, captured);
}

static void test_wraps(void)
{
    sqlite3 *db;
    struct buf err = BUF_INIT, rows = BUF_INIT;
    CHECK_INT(logdb_open(":memory:", &db, &err), 0);
    CHECK_INT(logdb_session_seen(db, "w2", &err), 0);
    CHECK_INT(logdb_wrap_end(db, "aider", "w1", 100, &err), 0);
    CHECK_INT(logdb_wrap_end(db, "goose", "w2", 200, &err), 0);
    insert_as(db, 150, "jq .a", "w2", "/tmp", 0);
    CHECK_INT(logdb_session_seen(db, "w2", &err), 1);
    CHECK_INT(logdb_wraps(db, record_wrap, &rows, &err), 0);
    CHECK_STR(rows.ptr, "goose 200 1\naider 100 0\n");

    /* An agent's next wrap replaces its last. */
    buf_reset(&rows);
    CHECK_INT(logdb_wrap_end(db, "goose", "w3", 300, &err), 0);
    CHECK_INT(logdb_wraps(db, record_wrap, &rows, &err), 0);
    CHECK_STR(rows.ptr, "goose 300 0\naider 100 0\n");
    CHECK_STR(buf_str(&err), "");

    /* A log from before the table reads as an error the caller can let pass. */
    sqlite3_exec(db, "DROP TABLE wraps", NULL, NULL, NULL);
    CHECK_INT(logdb_wraps(db, record_wrap, &rows, &err), -1);
    CHECK(strstr(err.ptr, "prepare wraps") != NULL);
    buf_reset(&err);
    CHECK_INT(logdb_wrap_end(db, "goose", "w4", 400, &err), -1);
    CHECK(strstr(err.ptr, "prepare wrap") != NULL);
    buf_reset(&err);
    sqlite3_exec(db, "DROP TABLE invocations; DROP TABLE captures", NULL, NULL, NULL);
    CHECK_INT(logdb_session_seen(db, "w2", &err), -1);
    CHECK(strstr(err.ptr, "prepare session") != NULL);
    sqlite3_close(db);
    buf_free(&rows);
    buf_free(&err);
}

static void record_user_sig(const char *coarse, const char *fine, void *ud)
{
    buf_printf(ud, "%s %s\n", coarse, fine);
}

static void test_user_sigs(void)
{
    sqlite3 *db;
    struct buf err = BUF_INIT, rows = BUF_INIT;
    CHECK_INT(logdb_open(":memory:", &db, &err), 0);
    insert_agent(db, 1, LOGDB_AGENT_USER, "jq -r .a", 0);
    insert_agent(db, 2, LOGDB_AGENT_USER, "jq -r .b", 0);
    insert_agent(db, 3, LOGDB_AGENT_USER, "tar -xzf a", 2); /* failing proves nothing */
    insert_agent(db, 4, "claude-code", "rg -l x", 0);       /* an agent's run is not yours */
    CHECK_INT(logdb_user_sigs(db, record_user_sig, &rows, &err), 0);
    CHECK_STR(rows.ptr, "jq jq::-r\n");
    sqlite3_exec(db, "DROP TABLE invocations", NULL, NULL, NULL);
    CHECK_INT(logdb_user_sigs(db, record_user_sig, &rows, &err), -1);
    CHECK(strstr(err.ptr, "prepare user signatures") != NULL);
    sqlite3_close(db);
    buf_free(&err);
    buf_free(&rows);
}

static void test_queue_marks(void)
{
    sqlite3 *db = NULL;
    struct buf err = BUF_INIT;
    struct seen s = {BUF_INIT, 0, 0};
    CHECK_INT(logdb_open(":memory:", &db, &err), 0);
    insert(db, 100, "jq .a");
    insert(db, 101, "jq .b");
    insert(db, 102, "rsync -a x y");
    insert(db, 103, "cp a b");

    /* Failed drafts stay queued, and their count reaches the visitor. */
    CHECK_INT(logdb_draft_failed(db, "jq", &err), 0);
    CHECK_INT(logdb_draft_failed(db, "jq", &err), 0);
    CHECK_INT(logdb_queue(db, NULL, record_failed, &s, &err), 0);
    CHECK_STR(s.rows.ptr, "cp 0\njq 2\nrsync::-a 0\n");
    buf_reset(&s.rows);

    /* A declined signature leaves the queue, and failures do not bring it back. */
    CHECK_INT(logdb_decline(db, "cp", 500, &err), 0);
    CHECK_INT(logdb_decline(db, "jq", 500, &err), 0);
    CHECK_INT(logdb_decline(db, "cp", 600, &err), 0);
    CHECK_INT(logdb_draft_failed(db, "cp", &err), 0);
    CHECK_INT(logdb_queue(db, NULL, record, &s, &err), 0);
    CHECK(strstr(s.rows.ptr, "rsync::-a") != NULL);
    CHECK(strstr(s.rows.ptr, "cp cp") == NULL && strstr(s.rows.ptr, "jq jq") == NULL);

    sqlite3_exec(db, "DROP TABLE queue_marks", NULL, NULL, NULL);
    CHECK_INT(logdb_decline(db, "cp", 1, &err), -1);
    CHECK(strstr(err.ptr, "prepare decline") != NULL);
    buf_reset(&err);
    CHECK_INT(logdb_draft_failed(db, "cp", &err), -1);
    CHECK(strstr(err.ptr, "prepare draft failure") != NULL);
    sqlite3_close(db);
    buf_free(&s.rows);
    buf_free(&err);
}

static char *swap_secret(const char *text, int command, void *ud)
{
    struct buf b = BUF_INIT;
    (void)command;
    (void)ud;
    if (!strstr(text, "hunter2"))
        return NULL;
    buf_replace(text, "hunter2", "<redacted>", &b);
    return buf_detach(&b);
}

/* Whether the file at path holds s anywhere, as raw bytes. */
static int file_holds(const char *path, const char *s)
{
    struct buf b = BUF_INIT;
    size_t n = strlen(s);
    int found = 0;
    if (read_file(path, 1u << 24, &b) == 0)
        for (size_t k = 0; !found && k + n <= b.len; k++)
            found = memcmp(b.ptr + k, s, n) == 0;
    buf_free(&b);
    return found;
}

/* A value rewritten out of the log is gone from its files on disk too. */
static void test_rewrite(void)
{
    const char *home = test_home_begin();
    struct buf path = BUF_INIT, wal = BUF_INIT, err = BUF_INIT;
    struct digest_picks in = {NULL, 0, 0};
    sqlite3 *db = NULL;
    long long changed = -1;
    buf_printf(&path, "%s/log.db", home);
    buf_printf(&wal, "%s/log.db-wal", home);
    CHECK_INT(logdb_open(path.ptr, &db, &err), 0);
    insert(db, 1, "echo hunter2");
    insert(db, 2, "ls -la");
    insert_as(db, 3, "make", "s-hunter2", "/src/hunter2-api", 0);
    CHECK_INT(logdb_wrap_end(db, "hunter2-agent", "s-hunter2", 4, &err), 0);
    digest_picks_add(&in, "echo/x", "echo", "echo hunter2", 1);
    CHECK_INT(logdb_digest_store(db, "2026-W45", &in, &err), 0);
    CHECK(file_holds(path.ptr, "hunter2") || file_holds(wal.ptr, "hunter2"));

    CHECK_INT(logdb_rewrite(db, swap_secret, NULL, &changed, &err), 0);
    CHECK_INT(changed, 7);
    CHECK_INT(count(db, "SELECT count(*) FROM captures WHERE command = 'echo <redacted>'"), 1);
    CHECK_INT(count(db, "SELECT count(*) FROM captures WHERE cwd = '/src/<redacted>-api'"
                        " AND session_id = 's-<redacted>'"),
              1);
    CHECK_INT(count(db, "SELECT count(*) FROM wraps WHERE agent = '<redacted>-agent'"
                        " AND session_id = 's-<redacted>'"),
              1);
    CHECK_INT(count(db, "SELECT count(*) FROM invocations WHERE argv = 'echo <redacted>'"), 1);
    CHECK_INT(count(db, "SELECT count(*) FROM digest_picks WHERE example = 'echo <redacted>'"), 1);
    CHECK_INT(count(db, "SELECT count(*) FROM captures WHERE command = 'ls -la'"), 1);
    CHECK(!file_holds(path.ptr, "hunter2"));
    CHECK(!file_holds(wal.ptr, "hunter2"));
    CHECK_INT(logdb_rewrite(db, swap_secret, NULL, &changed, &err), 0);
    CHECK_INT(changed, 0);

    /* A reader still on the old pages lets the rewrite commit, but keeps them on disk until a
       later run, which clears them though it has nothing left to rewrite. */
    insert(db, 6, "echo hunter2");
    sqlite3 *reader = NULL;
    CHECK_INT(sqlite3_open(path.ptr, &reader), SQLITE_OK);
    CHECK_INT(sqlite3_exec(reader, "BEGIN; SELECT count(*) FROM captures", NULL, NULL, NULL),
              SQLITE_OK);
    sqlite3_busy_timeout(db, 0);
    CHECK_INT(logdb_rewrite(db, swap_secret, NULL, &changed, &err), 1);
    CHECK_INT(changed, 2);
    CHECK(err.len > 0);
    CHECK_INT(count(db, "SELECT count(*) FROM captures WHERE command = 'echo hunter2'"), 0);
    sqlite3_exec(reader, "COMMIT", NULL, NULL, NULL);
    sqlite3_close(reader);
    buf_reset(&err);
    CHECK_INT(logdb_rewrite(db, swap_secret, NULL, &changed, &err), 0);
    CHECK_INT(changed, 0);
    CHECK(!file_holds(path.ptr, "hunter2"));
    CHECK(!file_holds(wal.ptr, "hunter2"));
    sqlite3_busy_timeout(db, 5000);

    /* A text column redact does not know could keep a value, so the log is refused whole. */
    insert(db, 5, "echo hunter2");
    sqlite3_exec(db, "ALTER TABLE quiz ADD COLUMN note TEXT", NULL, NULL, NULL);
    CHECK_INT(logdb_rewrite(db, swap_secret, NULL, &changed, &err), -1);
    CHECK_STR(buf_str(&err), "quiz.note holds text this vade cannot redact; nothing was rewritten");
    CHECK_INT(count(db, "SELECT count(*) FROM captures WHERE command = 'echo hunter2'"), 1);
    sqlite3_exec(db, "ALTER TABLE quiz DROP COLUMN note", NULL, NULL, NULL);
    buf_reset(&err);

    sqlite3_exec(db, "DROP TABLE digest_picks", NULL, NULL, NULL);
    CHECK_INT(logdb_rewrite(db, swap_secret, NULL, &changed, &err), -1);
    CHECK(strstr(buf_str(&err), "prepare rewrite") != NULL);
    sqlite3_close(db);
    digest_picks_free(&in);
    buf_free(&path);
    buf_free(&wal);
    buf_free(&err);
    test_home_end();
}

void suite_logdb(void)
{
    RUN(test_rewrite);
    RUN(test_documented_and_session);
    RUN(test_queue_marks);
    RUN(test_context);
    RUN(test_queue_rows);
    RUN(test_null_fields);
    RUN(test_error_paths);
    RUN(test_schema_version);
    RUN(test_opened);
    RUN(test_lookups);
    RUN(test_agent_uses);
    RUN(test_user_sigs);
    RUN(test_digest_storage);
    RUN(test_seen_and_readonly);
    RUN(test_wraps);
}
