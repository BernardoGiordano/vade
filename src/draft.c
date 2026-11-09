#include "draft.h"

#include "proc.h"

#include <sqlite3.h>
#include <stdlib.h>
#include <string.h>

static model_complete_fn complete_exec, complete_api;

static struct {
    model_complete_fn *complete;
    void *ctx;
} intercept;

void model_intercept(model_complete_fn *complete, void *ctx)
{
    intercept.complete = complete;
    intercept.ctx = complete ? ctx : NULL;
}

int model_init(struct model *m, const struct config *c, struct buf *err)
{
    memset(m, 0, sizeof *m);
    if (!c->model || !*c->model)
        return 1;
    const char *colon = strchr(c->model, ':');
    const char *rest = colon ? colon + 1 : "";
    size_t n = colon ? (size_t)(colon - c->model) : 0;
    if (n == 4 && strncmp(c->model, "exec", 4) == 0) {
        m->kind = MODEL_EXEC;
    } else if (n == 9 && strncmp(c->model, "anthropic", 9) == 0) {
        m->kind = MODEL_ANTHROPIC;
        m->url = xstrdup(c->model_url ? c->model_url : ANTHROPIC_URL);
        m->key_env = xstrdup(c->model_key_env ? c->model_key_env : "ANTHROPIC_API_KEY");
    } else if (n == 6 && strncmp(c->model, "openai", 6) == 0) {
        m->kind = MODEL_OPENAI;
        m->url = xstrdup(c->model_url ? c->model_url : OPENAI_URL);
        m->key_env = xstrdup(c->model_key_env ? c->model_key_env : "OPENAI_API_KEY");
    } else {
        buf_printf(err, "model '%s' must start with anthropic:, openai: or exec:", c->model);
        return -1;
    }
    if (!*rest) {
        buf_printf(err, "model '%s' names no model or command after the colon", c->model);
        model_free(m);
        return -1;
    }
    m->spec = xstrdup(c->model);
    m->name = xstrdup(rest);
    m->curl = xstrdup(c->curl);
    m->max_tokens = c->model_max_tokens;
    m->timeout = c->model_timeout > 3600 ? 3600 : (int)c->model_timeout;
    m->complete = m->kind == MODEL_EXEC ? complete_exec : complete_api;
    if (intercept.complete) {
        m->complete = intercept.complete;
        m->ctx = intercept.ctx;
    }
    return 0;
}

void model_free(struct model *m)
{
    free(m->spec);
    free(m->name);
    free(m->url);
    free(m->key_env);
    free(m->curl);
    memset(m, 0, sizeof *m);
}

static void trim_end(struct buf *b)
{
    while (b->len && strchr(" \t\r\n", b->ptr[b->len - 1]))
        b->ptr[--b->len] = '\0';
}

/* The exec: adapter. */
static int complete_exec(const struct model *m, const char *system, const char *user,
                         struct buf *reply, struct buf *err)
{
    struct buf input = BUF_INIT, perr = BUF_INIT;
    const char *argv[] = {"/bin/sh", "-c", m->name, NULL};
    buf_printf(&input, "%s\n\n%s", system, user);
    struct proc p = {argv, input.ptr, input.len, m->timeout};
    int status;
    int rc = proc_run(&p, reply, &perr, &status, err);
    if (rc == 0 && status != 0) {
        trim_end(&perr);
        buf_printf(err, "model command exited with status %d%s%s", status, perr.len ? ": " : "",
                   perr.ptr);
        rc = -1;
    }
    buf_free(&input);
    buf_free(&perr);
    return rc;
}

void model_curl_option(struct buf *out, const char *name, const char *value)
{
    buf_printf(out, "%s = \"", name);
    for (const char *s = value; *s; s++) {
        switch (*s) {
        case '\\':
            buf_puts(out, "\\\\");
            break;
        case '"':
            buf_puts(out, "\\\"");
            break;
        case '\n':
            buf_puts(out, "\\n");
            break;
        case '\r':
            buf_puts(out, "\\r");
            break;
        case '\t':
            buf_puts(out, "\\t");
            break;
        default:
            buf_putc(out, *s);
        }
    }
    buf_puts(out, "\"\n");
}

static int sql_text(sqlite3 *db, const char *sql, const char *const *args, size_t nargs,
                    char **cols, int ncols, struct buf *err)
{
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK) {
        buf_printf(err, "sqlite: %s", sqlite3_errmsg(db));
        return -1;
    }
    for (size_t k = 0; k < nargs; k++)
        sqlite3_bind_text(st, (int)k + 1, args[k], -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    for (int k = 0; k < ncols; k++) {
        const unsigned char *t = rc == SQLITE_ROW ? sqlite3_column_text(st, k) : NULL;
        cols[k] = t ? xstrdup((const char *)t) : NULL;
    }
    sqlite3_finalize(st);
    return rc == SQLITE_ROW || rc == SQLITE_DONE ? 0 : -1;
}

static const char anthropic_body[] =
    "SELECT json_object('model', ?1, 'max_tokens', CAST(?2 AS INTEGER), 'system', ?3,"
    " 'messages', json_array(json_object('role', 'user', 'content', ?4)))";
static const char openai_body[] =
    "SELECT json_object('model', ?1, 'messages', json_array("
    " json_object('role', 'system', 'content', ?3), json_object('role', 'user', 'content', ?4)))";

/* Error message, stop reason and text of a reply body; all NULL when it is not JSON. */
static const char anthropic_reply[] =
    "SELECT json_extract(?1, '$.error.message'), json_extract(?1, '$.stop_reason'),"
    " (SELECT group_concat(json_extract(value, '$.text'), '') FROM json_each(?1, '$.content')"
    "   WHERE json_extract(value, '$.type') = 'text')"
    " WHERE json_valid(?1)";
static const char openai_reply[] =
    "SELECT json_extract(?1, '$.error.message'), json_extract(?1, '$.choices[0].finish_reason'),"
    " json_extract(?1, '$.choices[0].message.content')"
    " WHERE json_valid(?1)";

static int run_curl(const struct model *m, const char *config, struct buf *body, int *http,
                    struct buf *err)
{
    struct buf perr = BUF_INIT;
    const char *argv[] = {m->curl, "-sS", "-K", "-", NULL};
    struct proc p = {argv, config, strlen(config), m->timeout + 10};
    int status;
    int rc = proc_run(&p, body, &perr, &status, err);
    if (rc == 0 && status != 0) {
        trim_end(&perr);
        if (status == 127)
            buf_printf(err, "cannot run %s; install curl or set curl in config.toml", m->curl);
        else
            buf_printf(err, "%s exited with status %d: %s", m->curl, status, perr.ptr);
        rc = -1;
    }
    buf_free(&perr);
    if (rc != 0)
        return -1;

    /* write-out appends the HTTP status as the last line. */
    char *nl = strrchr(body->ptr, '\n');
    *http = nl ? atoi(nl + 1) : 0;
    if (!nl || *http < 100) {
        buf_puts(err, "curl reply carries no HTTP status");
        return -1;
    }
    body->len = (size_t)(nl - body->ptr);
    *nl = '\0';
    return 0;
}

/* The anthropic: and openai: adapter, which differ only in the JSON they send and read. */
static int complete_api(const struct model *m, const char *system, const char *user,
                        struct buf *reply, struct buf *err)
{
    const char *key = m->key_env ? getenv(m->key_env) : NULL;
    if (m->kind == MODEL_ANTHROPIC && (!key || !*key)) {
        buf_printf(err, "%s is not set; it holds the API key for %s", m->key_env, m->spec);
        return -1;
    }

    sqlite3 *db = NULL;
    if (sqlite3_open(":memory:", &db) != SQLITE_OK) {
        buf_puts(err, "cannot open an in-memory database");
        sqlite3_close(db);
        return -1;
    }
    struct buf config = BUF_INIT, header = BUF_INIT, body = BUF_INIT, max = BUF_INIT;
    char *json = NULL, *cols[3] = {NULL, NULL, NULL};
    int http = 0, rc;
    int anthropic = m->kind == MODEL_ANTHROPIC;
    buf_printf(&max, "%lld", m->max_tokens);
    const char *args[] = {m->name, max.ptr, system, user};
    rc = sql_text(db, anthropic ? anthropic_body : openai_body, args, 4, &json, 1, err);
    if (rc == 0 && !json) {
        buf_puts(err, "cannot encode the request");
        rc = -1;
    }

    if (rc == 0) {
        model_curl_option(&config, "url", m->url);
        model_curl_option(&config, "request", "POST");
        model_curl_option(&config, "header", "content-type: application/json");
        if (anthropic) {
            model_curl_option(&config, "header", "anthropic-version: " ANTHROPIC_VERSION);
            buf_printf(&header, "x-api-key: %s", key);
        } else if (key && *key) {
            buf_printf(&header, "authorization: Bearer %s", key);
        }
        if (header.len)
            model_curl_option(&config, "header", header.ptr);
        model_curl_option(&config, "data-binary", json);
        buf_printf(&config, "max-time = %d\n", m->timeout);
        model_curl_option(&config, "write-out", "\n%{http_code}");
        rc = run_curl(m, config.ptr, &body, &http, err);
    }
    if (rc == 0) {
        const char *rargs[] = {body.ptr};
        rc = sql_text(db, anthropic ? anthropic_reply : openai_reply, rargs, 1, cols, 3, err);
    }
    if (rc == 0) {
        const char *msg = cols[0], *stop = cols[1], *text = cols[2];
        if (http < 200 || http > 299) {
            buf_printf(err, "%s returned HTTP %d: %.200s", m->url, http, msg ? msg : body.ptr);
            rc = -1;
        } else if (stop && (strcmp(stop, "max_tokens") == 0 || strcmp(stop, "length") == 0)) {
            buf_puts(err, "the reply was cut off; raise model_max_tokens in config.toml");
            rc = -1;
        } else if (stop && strcmp(stop, "refusal") == 0) {
            buf_puts(err, "the model declined to draft this entry");
            rc = -1;
        } else if (!text || !*text) {
            buf_printf(err, "%s returned no text", m->url);
            rc = -1;
        } else {
            buf_puts(reply, text);
        }
    }

    /* The config held the key: clear it before it goes back to the allocator. */
    if (config.ptr)
        memset(config.ptr, 0, config.len);
    if (header.ptr)
        memset(header.ptr, 0, header.len);
    buf_free(&config);
    buf_free(&header);
    buf_free(&body);
    buf_free(&max);
    free(json);
    for (int k = 0; k < 3; k++)
        free(cols[k]);
    sqlite3_close(db);
    return rc;
}

int model_complete(const struct model *m, const char *system, const char *user, struct buf *reply,
                   struct buf *err)
{
    return m->complete(m, system, user, reply, err);
}
