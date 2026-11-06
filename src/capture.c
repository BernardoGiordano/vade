#include "capture.h"

#include "analyze.h"
#include "logdb.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char json_sql[] = "SELECT json_type(?1),"
                               " json_type(?1, '$.command'), json_extract(?1, '$.command'),"
                               " json_type(?1, '$.cwd'), json_extract(?1, '$.cwd'),"
                               " json_type(?1, '$.agent'), json_extract(?1, '$.agent'),"
                               " json_type(?1, '$.session_id'), json_extract(?1, '$.session_id'),"
                               " json_type(?1, '$.exit_code'), json_extract(?1, '$.exit_code'),"
                               " json_type(?1, '$.timestamp'), json_extract(?1, '$.timestamp')"
                               " WHERE json_valid(?1)";

void capture_free(struct capture *c)
{
    free(c->command);
    free(c->cwd);
    free(c->agent);
    free(c->session_id);
    memset(c, 0, sizeof *c);
}

/* JSON type of result column i, with "absent" for a missing key. */
static const char *json_type_at(sqlite3_stmt *st, int i)
{
    const unsigned char *t = sqlite3_column_text(st, i);
    return t ? (const char *)t : "absent";
}

static int is_missing(const char *type)
{
    return strcmp(type, "absent") == 0 || strcmp(type, "null") == 0;
}

static int optional_text(sqlite3_stmt *st, int i, const char *name, char **out, struct buf *err)
{
    const char *type = json_type_at(st, i);
    if (is_missing(type))
        return 0;
    if (strcmp(type, "text") != 0) {
        buf_printf(err, "capture: %s must be a string", name);
        return -1;
    }
    *out = xstrdup((const char *)sqlite3_column_text(st, i + 1));
    return 0;
}

static int parse_fields(sqlite3_stmt *st, struct capture *c, struct buf *err)
{
    if (strcmp(json_type_at(st, 0), "object") != 0) {
        buf_puts(err, "capture: input must be a JSON object");
        return -1;
    }
    if (strcmp(json_type_at(st, 1), "text") != 0) {
        buf_puts(err, "capture: command must be a string");
        return -1;
    }
    c->command = xstrdup((const char *)sqlite3_column_text(st, 2));
    if (optional_text(st, 3, "cwd", &c->cwd, err) != 0 ||
        optional_text(st, 5, "agent", &c->agent, err) != 0 ||
        optional_text(st, 7, "session_id", &c->session_id, err) != 0)
        return -1;

    const char *type = json_type_at(st, 9);
    if (strcmp(type, "integer") == 0) {
        sqlite3_int64 v = sqlite3_column_int64(st, 10);
        if (v < INT_MIN || v > INT_MAX) {
            buf_puts(err, "capture: exit_code is out of range");
            return -1;
        }
        c->has_exit = 1;
        c->exit_code = (int)v;
    } else if (!is_missing(type)) {
        buf_puts(err, "capture: exit_code must be an integer");
        return -1;
    }

    type = json_type_at(st, 11);
    if (strcmp(type, "integer") == 0 || strcmp(type, "real") == 0) {
        double secs = sqlite3_column_double(st, 12);
        if (secs < 0 || secs > 1e11) {
            buf_puts(err, "capture: timestamp is out of range");
            return -1;
        }
        c->ts_ms = (long long)(secs * 1000.0);
    } else if (is_missing(type)) {
        c->ts_ms = now_ms();
    } else {
        buf_puts(err, "capture: timestamp must be a number of seconds");
        return -1;
    }

    if (!c->agent)
        c->agent = xstrdup("unknown");
    return 0;
}

int capture_parse_json(sqlite3 *db, const char *json, struct capture *c, struct buf *err)
{
    sqlite3_stmt *st = NULL;
    memset(c, 0, sizeof *c);
    if (sqlite3_prepare_v2(db, json_sql, -1, &st, NULL) != SQLITE_OK) {
        buf_printf(err, "capture: %s", sqlite3_errmsg(db));
        return -1;
    }
    sqlite3_bind_text(st, 1, json, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    if (rc == SQLITE_DONE) {
        buf_puts(err, "capture: input is not valid JSON");
    } else if (rc != SQLITE_ROW) {
        buf_printf(err, "capture: %s", sqlite3_errmsg(db));
    }
    if (rc != SQLITE_ROW || parse_fields(st, c, err) != 0) {
        sqlite3_finalize(st);
        capture_free(c);
        return -1;
    }
    sqlite3_finalize(st);
    return 0;
}

int capture_store(sqlite3 *db, const struct capture *c, int *stored, struct buf *err)
{
    struct analysis a;
    *stored = 0;
    analyze(c->command, &a);
    if (a.dropped || !a.redacted || !a.redacted[0]) {
        analysis_free(&a);
        return 0;
    }
    struct log_row row = {
        c->ts_ms,      c->agent ? c->agent : "unknown",
        c->session_id, c->cwd,
        a.redacted,    c->has_exit,
        c->exit_code,
    };
    int rc = logdb_insert(db, &row, &a, err);
    analysis_free(&a);
    if (rc == 0)
        *stored = 1;
    return rc;
}

int capture_db_path(struct buf *path, struct buf *err)
{
    struct buf home = BUF_INIT;
    if (vade_home(&home) != 0) {
        buf_puts(err, "neither VADE_HOME nor HOME is set");
        return -1;
    }
    if (mkdir_p(home.ptr, 0700) != 0) {
        buf_printf(err, "create %s: %s", home.ptr, strerror(errno));
        buf_free(&home);
        return -1;
    }
    buf_printf(path, "%s/log.db", home.ptr);
    buf_free(&home);
    return 0;
}

int capture_open(sqlite3 **db, struct buf *err)
{
    struct buf path = BUF_INIT;
    *db = NULL;
    if (capture_db_path(&path, err) != 0)
        return -1;

    /* SQLite gives the WAL and shm files the database file's mode. */
    int fd = open(path.ptr, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) {
        buf_printf(err, "open %s: %s", path.ptr, strerror(errno));
        buf_free(&path);
        return -1;
    }
    close(fd);
    int rc = logdb_open(path.ptr, db, err);
    buf_free(&path);
    return rc;
}
