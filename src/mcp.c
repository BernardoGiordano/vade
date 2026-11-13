#include "mcp.h"

#include "capture.h"
#include "card.h"
#include "cli.h"
#include "kb.h"
#include "logdb.h"
#include "lookup.h"

#include <stdlib.h>
#include <string.h>

#define LIST_TTL_MS 3600000

/* JSON-RPC and MCP error codes. */
#define PARSE_ERROR         -32700
#define INVALID_REQUEST     -32600
#define METHOD_NOT_FOUND    -32601
#define INVALID_PARAMS      -32602
#define INTERNAL_ERROR      -32603
#define UNSUPPORTED_VERSION -32022

static const char *const versions[] = {MCP_VERSION, MCP_LEGACY, "2025-06-18", "2025-03-26",
                                       "2024-11-05"};

static const char instructions[] =
    "vade is the user's handbook of shell operations, one entry per operation, written "
    "from commands they and their agents have run. Each entry gives what goes wrong, the "
    "goal, the commands and any flag whose effect surprises. Before running a command you are "
    "unsure of, look it up with vade_lookup: the entry records how this user does it and "
    "what failed before. vade_list shows what the handbook covers for a tool. The server "
    "is read-only.";

static const char tools_json[] =
    "[{\"name\":\"vade_lookup\",\"title\":\"Look up a vade entry\","
    "\"description\":\"Find the user's handbook entry for a shell command (git merge --no-ff "
    "main), a signature (git:merge:--no-ff), an entry id (git/merge-branch) or a phrase "
    "(merge two branches). Returns Markdown with the part of the entry the query asks about: "
    "the gotchas first, then the commands that fit it and what their flags do. Pass full to read "
    "every "
    "section. When several entries match it lists their ids; look one up by id to read it.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{\"query\":{\"type\":\"string\","
    "\"description\":\"A command line, signature, entry id or phrase\"},"
    "\"full\":{\"type\":\"boolean\",\"description\":\"Return the whole entry\"}},"
    "\"required\":[\"query\"],\"additionalProperties\":false},"
    "\"annotations\":{\"readOnlyHint\":true,\"destructiveHint\":false,"
    "\"idempotentHint\":true,\"openWorldHint\":false}},"
    "{\"name\":\"vade_list\",\"title\":\"List vade entries\","
    "\"description\":\"List the entries in the user's handbook with their aliases. Give a "
    "tool, such as git or tshark, to list only the entries that involve it.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{\"tool\":{\"type\":\"string\","
    "\"description\":\"A command name; omit it to list every entry\"}},"
    "\"additionalProperties\":false},"
    "\"annotations\":{\"readOnlyHint\":true,\"destructiveHint\":false,"
    "\"idempotentHint\":true,\"openWorldHint\":false}}]";

/* Columns of the message query. */
enum {
    M_ROOT,
    M_RPC,
    M_ID_TYPE,
    M_ID,
    M_METHOD_TYPE,
    M_METHOD,
    M_PARAMS_TYPE,
    M_VERSION_TYPE,
    M_VERSION,
    M_CAPS_TYPE,
    M_INIT_VERSION,
    M_NAME_TYPE,
    M_NAME,
    M_ARGS_TYPE,
    M_ARGS,
    M_CURSOR_TYPE,
    M_RESULT_TYPE,
    M_ERROR_TYPE,
};

static const char message_sql[] =
    "SELECT json_type(?1), json_extract(?1, '$.jsonrpc'),"
    " json_type(?1, '$.id'), json_quote(json_extract(?1, '$.id')),"
    " json_type(?1, '$.method'), json_extract(?1, '$.method'),"
    " json_type(?1, '$.params'),"
    " json_type(?1, '$.params._meta.\"io.modelcontextprotocol/protocolVersion\"'),"
    " json_extract(?1, '$.params._meta.\"io.modelcontextprotocol/protocolVersion\"'),"
    " json_type(?1, '$.params._meta.\"io.modelcontextprotocol/clientCapabilities\"'),"
    " json_extract(?1, '$.params.protocolVersion'),"
    " json_type(?1, '$.params.name'), json_extract(?1, '$.params.name'),"
    " json_type(?1, '$.params.arguments'), json_extract(?1, '$.params.arguments'),"
    " json_type(?1, '$.params.cursor'),"
    " json_type(?1, '$.result'), json_type(?1, '$.error')"
    " WHERE json_valid(?1)";

static const char result_sql[] =
    "SELECT json_object('jsonrpc', '2.0', 'id', json(?1), 'result', json(?2))";

static const char error_sql[] =
    "SELECT json_object('jsonrpc', '2.0', 'id', json(?1), 'error',"
    " CASE WHEN ?4 IS NULL THEN json_object('code', ?2, 'message', ?3)"
    " ELSE json_object('code', ?2, 'message', ?3, 'data', json(?4)) END)";

static const char initialize_sql[] =
    "SELECT json_object('protocolVersion', ?1,"
    " 'capabilities', json_object('tools', json_object('listChanged', json('false'))),"
    " 'serverInfo', json_object('name', 'vade', 'title', 'vade', 'version', ?2),"
    " 'instructions', ?3)";

static const char discover_sql[] =
    "SELECT json_object('resultType', 'complete', 'supportedVersions', json(?1),"
    " 'capabilities', json_object('tools', json_object('listChanged', json('false'))),"
    " 'instructions', ?3, 'ttlMs', ?4, 'cacheScope', 'private',"
    " '_meta', json_object('io.modelcontextprotocol/serverInfo',"
    "   json_object('name', 'vade', 'title', 'vade', 'version', ?2)))";

static const char list_sql[] = "SELECT json_object('tools', json(?1))";

static const char cached_sql[] =
    "SELECT json_set(?1, '$.resultType', 'complete', '$.ttlMs', ?2, '$.cacheScope', 'private')";

static const char complete_sql[] = "SELECT json_set(?1, '$.resultType', 'complete')";

static const char call_sql[] =
    "SELECT json_object('content', json_array(json_object('type', 'text', 'text', ?1)),"
    " 'isError', json(CASE WHEN ?2 THEN 'true' ELSE 'false' END))";

static const char arg_sql[] = "SELECT json_type(?1, ?2), json_extract(?1, ?2)";

/* One-shot statements ------------------------------------------------------ */

struct arg {
    const char *text; /* NULL binds SQL NULL */
    int is_int;
    long long num;
};

#define ARG_TEXT(s) {(s), 0, 0}
#define ARG_INT(n)  {NULL, 1, (n)}

/* The first column of sql as text, appended to out. */
static int sql_text(struct mcp *m, const char *sql, const struct arg *args, int n, struct buf *out)
{
    sqlite3_stmt *st = NULL;
    int rc = -1;
    if (sqlite3_prepare_v2(m->db, sql, -1, &st, NULL) == SQLITE_OK) {
        for (int k = 0; k < n; k++) {
            if (args[k].is_int)
                sqlite3_bind_int64(st, k + 1, args[k].num);
            else if (args[k].text)
                sqlite3_bind_text(st, k + 1, args[k].text, -1, SQLITE_STATIC);
        }
        if (sqlite3_step(st) == SQLITE_ROW && sqlite3_column_text(st, 0)) {
            buf_puts(out, (const char *)sqlite3_column_text(st, 0));
            rc = 0;
        }
    }
    sqlite3_finalize(st);
    return rc;
}

static void reply_error(struct mcp *m, const char *id, int code, const char *msg, const char *data,
                        struct buf *reply)
{
    const struct arg args[] = {ARG_TEXT(id ? id : "null"), ARG_INT(code), ARG_TEXT(msg),
                               ARG_TEXT(data)};
    buf_reset(reply);
    if (sql_text(m, error_sql, args, 4, reply) != 0)
        buf_reset(reply);
}

static void reply_result(struct mcp *m, const char *id, const char *result, struct buf *reply)
{
    const struct arg args[] = {ARG_TEXT(id), ARG_TEXT(result)};
    buf_reset(reply);
    if (sql_text(m, result_sql, args, 2, reply) != 0)
        reply_error(m, id, INTERNAL_ERROR, "Internal error", NULL, reply);
}

int mcp_open(struct mcp *m, const char *project, struct buf *err)
{
    memset(m, 0, sizeof *m);
    m->project = project;
    if (sqlite3_open(":memory:", &m->db) != SQLITE_OK) {
        buf_printf(err, "sqlite: %s", m->db ? sqlite3_errmsg(m->db) : "out of memory");
        mcp_close(m);
        return -1;
    }
    struct buf list = BUF_INIT;
    buf_puts(&list, "[]");
    for (size_t k = 0; k < ARRAY_LEN(versions); k++) {
        struct buf next = BUF_INIT;
        const struct arg args[] = {ARG_TEXT(list.ptr), ARG_TEXT(versions[k])};
        sql_text(m, "SELECT json_insert(?1, '$[#]', ?2)", args, 2, &next);
        buf_free(&list);
        list = next;
    }
    m->versions = buf_detach(&list);
    return 0;
}

void mcp_close(struct mcp *m)
{
    sqlite3_close(m->db);
    free(m->versions);
    memset(m, 0, sizeof *m);
}

/* Tools -------------------------------------------------------------------- */

/* Renders id's card, and, once it does, adds id to looked for record_lookups. */
static void append_card(const struct kb *kb, const char *id, enum card_kind kind, const char *fine,
                        struct buf *text, struct strlist *looked)
{
    struct entry e;
    struct buf err = BUF_INIT;
    if (text->len)
        buf_putc(text, '\n');
    if (kb_read_entry(kb, id, &e, &err) == 0) {
        card_render(&e, kind, fine, text);
        entry_free(&e);
        strlist_add(looked, id);
    } else {
        buf_printf(text, "%s: cannot read %s\n", id, err.ptr);
    }
    buf_free(&err);
}

/* Open the knowledge bases. Returns 1, with the reason in text, when there are none. */
static int open_kbs(const struct mcp *m, struct kbset *kbs, struct buf *text)
{
    struct buf e = BUF_INIT;
    int rc = kbset_open(kbs, m->project, &e);
    if (rc != 0)
        buf_printf(text, "vade: %s", e.ptr);
    else if (!kbs->has_global && !kbs->has_project)
        buf_puts(text, "There is no vade knowledge base yet; the user can start one with 'vade "
                       "init'.");
    buf_free(&e);
    if (rc == 0 && !kbs->has_global && !kbs->has_project) {
        kbset_free(kbs);
        rc = 1;
    }
    return rc;
}

/* Returns whether the text reports an error. Adds every id its text renders to looked. */
static int tool_lookup(const struct mcp *m, const char *query, int full, struct buf *text,
                       struct strlist *looked)
{
    struct kbset kbs;
    if (open_kbs(m, &kbs, text) != 0)
        return 1;
    struct view v;
    struct lookup l;
    kbset_view(&kbs, &v);
    lookup_query(&v, query, &l);
    lookup_note(&l, query, text);

    if (l.several) {
        buf_printf(text, "Several entries match '%s':\n", query);
        for (size_t k = 0; k < l.n; k++) {
            const struct entry *e = l.v[k].item.e;
            buf_printf(text, "  %s  %s\n", e->id, e->aliases.n ? e->aliases.v[0] : "");
        }
        buf_puts(text, "Look one up by its id to read it.");
    } else {
        for (size_t k = 0; k < l.n; k++)
            append_card(l.v[k].item.kb, l.v[k].item.e->id, full ? CARD_FULL : CARD_QUERY,
                        l.v[k].fine, text, looked);
    }
    lookup_free(&l);
    view_free(&v);
    kbset_free(&kbs);
    return 0;
}

static int tool_list(const struct mcp *m, const char *tool, struct buf *text)
{
    struct kbset kbs;
    if (open_kbs(m, &kbs, text) != 0)
        return 1;
    struct view all, v;
    struct buf lines = BUF_INIT;
    kbset_view(&kbs, &all);
    view_involving(&all, tool, &v);
    for (size_t k = 0; k < v.n; k++) {
        const struct entry *e = v.v[k].e;
        buf_printf(&lines, "  %s%s:", e->id, v.v[k].kb->project ? " (project)" : "");
        for (size_t a = 0; a < e->aliases.n; a++)
            buf_printf(&lines, "%s %s", a ? ";" : "", e->aliases.v[a]);
        buf_putc(&lines, '\n');
    }
    size_t count = v.n;
    if (count == 0 && tool)
        buf_printf(text, "No entry involves '%s'.", tool);
    else if (count == 0)
        buf_puts(text, "The knowledge base has no entries yet.");
    else if (tool)
        buf_printf(text, "%zu entr%s '%s':\n%s", count, count == 1 ? "y involves" : "ies involve",
                   tool, lines.ptr);
    else
        buf_printf(text, "%zu entr%s:\n%s", count, count == 1 ? "y" : "ies", lines.ptr);
    buf_free(&lines);
    view_free(&v);
    view_free(&all);
    kbset_free(&kbs);
    return 0;
}

/* A string argument: 1 when present, 0 when absent or null, -1 for another type. */
static int arg_string(struct mcp *m, const char *args, const char *path, char **out)
{
    sqlite3_stmt *st = NULL;
    int rc = -1;
    *out = NULL;
    if (sqlite3_prepare_v2(m->db, arg_sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, args, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 2, path, -1, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW) {
            const char *type = (const char *)sqlite3_column_text(st, 0);
            if (!type || strcmp(type, "null") == 0) {
                rc = 0;
            } else if (strcmp(type, "text") == 0) {
                *out = xstrdup((const char *)sqlite3_column_text(st, 1));
                rc = 1;
            }
        }
    }
    sqlite3_finalize(st);
    return rc;
}

/* A boolean argument: 1 when true, 0 when false, absent or null, -1 for another type. */
static int arg_bool(struct mcp *m, const char *args, const char *path)
{
    sqlite3_stmt *st = NULL;
    int rc = -1;
    if (sqlite3_prepare_v2(m->db, arg_sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, args, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 2, path, -1, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW) {
            const char *type = (const char *)sqlite3_column_text(st, 0);
            if (!type || strcmp(type, "null") == 0 || strcmp(type, "false") == 0)
                rc = 0;
            else if (strcmp(type, "true") == 0)
                rc = 1;
        }
    }
    sqlite3_finalize(st);
    return rc;
}

/* Run a tool. Returns -1 when name is no tool of ours. Adds any id it reads to looked. */
static int call_tool(struct mcp *m, const char *name, const char *args, struct buf *text,
                     int *is_error, struct strlist *looked)
{
    char *s = NULL;
    if (strcmp(name, "vade_lookup") == 0) {
        int rc = arg_string(m, args, "$.query", &s), full = arg_bool(m, args, "$.full");
        if (rc == 1 && s[strspn(s, " \t\r\n")] != '\0' && full >= 0) {
            *is_error = tool_lookup(m, s, full, text, looked);
        } else {
            buf_puts(text, "vade_lookup needs query, a non-empty string, and takes full, a "
                           "boolean.");
            *is_error = 1;
        }
    } else if (strcmp(name, "vade_list") == 0) {
        int rc = arg_string(m, args, "$.tool", &s);
        if (rc >= 0) {
            *is_error = tool_list(m, s && *s ? s : NULL, text);
        } else {
            buf_puts(text, "vade_list takes tool, a string, or no arguments.");
            *is_error = 1;
        }
    } else {
        return -1;
    }
    free(s);
    return 0;
}

/* Methods ------------------------------------------------------------------ */

static const char *col(sqlite3_stmt *st, int i)
{
    return (const char *)sqlite3_column_text(st, i);
}

static int is(const char *s, const char *want)
{
    return s && strcmp(s, want) == 0;
}

static int supported(const char *v)
{
    for (size_t k = 0; k < ARRAY_LEN(versions); k++)
        if (is(v, versions[k]))
            return 1;
    return 0;
}

/*
 * Count a lookup of every id in looked, apart from what the person opened, so
 * an agent's reads never move vade quiz. Reading still works if this cannot;
 * the error only gets logged.
 */
static void record_lookups(const struct strlist *looked)
{
    if (!looked->n)
        return;
    struct buf e = BUF_INIT;
    sqlite3 *db = NULL;
    int rc = capture_open(&db, &e);
    for (size_t k = 0; rc == 0 && k < looked->n; k++)
        rc = logdb_lookup_mark(db, looked->v[k], now_ms(), &e);
    if (rc != 0)
        log_error("vade", buf_str(&e));
    sqlite3_close(db);
    buf_free(&e);
}

static void tools_call(struct mcp *m, sqlite3_stmt *st, const char *id, int modern,
                       struct buf *reply)
{
    const char *args_type = col(st, M_ARGS_TYPE);
    if (!is(col(st, M_NAME_TYPE), "text")) {
        reply_error(m, id, INVALID_PARAMS, "tools/call needs params.name, a string", NULL, reply);
        return;
    }
    if (args_type && !is(args_type, "object") && !is(args_type, "null")) {
        reply_error(m, id, INVALID_PARAMS, "params.arguments must be an object", NULL, reply);
        return;
    }
    const char *name = col(st, M_NAME);
    struct buf text = BUF_INIT, result = BUF_INIT, msg = BUF_INIT;
    struct strlist looked = STRLIST_INIT;
    int is_error = 0;
    if (call_tool(m, name, is(args_type, "object") ? col(st, M_ARGS) : "{}", &text, &is_error,
                  &looked) != 0) {
        buf_printf(&msg, "Unknown tool: %s", name);
        reply_error(m, id, INVALID_PARAMS, msg.ptr, NULL, reply);
    } else {
        const struct arg args[] = {ARG_TEXT(text.ptr ? text.ptr : ""), ARG_INT(is_error)};
        struct buf plain = BUF_INIT;
        sql_text(m, call_sql, args, 2, &plain);
        const struct arg wrap[] = {ARG_TEXT(plain.ptr)};
        if (modern)
            sql_text(m, complete_sql, wrap, 1, &result);
        else
            buf_puts(&result, buf_str(&plain));
        buf_free(&plain);
        reply_result(m, id, result.ptr, reply);
        record_lookups(&looked);
    }
    strlist_free(&looked);
    buf_free(&text);
    buf_free(&result);
    buf_free(&msg);
}

static void dispatch(struct mcp *m, sqlite3_stmt *st, const char *id, int modern, struct buf *reply)
{
    const char *method = col(st, M_METHOD);
    struct buf result = BUF_INIT, msg = BUF_INIT;
    if (is(method, "initialize")) {
        const char *want = col(st, M_INIT_VERSION);
        const char *v = supported(want) && !is(want, MCP_VERSION) ? want : MCP_LEGACY;
        const struct arg args[] = {ARG_TEXT(v), ARG_TEXT(VADE_VERSION), ARG_TEXT(instructions)};
        sql_text(m, initialize_sql, args, 3, &result);
    } else if (is(method, "ping")) {
        buf_puts(&result, "{}");
    } else if (is(method, "server/discover")) {
        if (modern) {
            const struct arg args[] = {ARG_TEXT(m->versions), ARG_TEXT(VADE_VERSION),
                                       ARG_TEXT(instructions), ARG_INT(LIST_TTL_MS)};
            sql_text(m, discover_sql, args, 4, &result);
        } else {
            buf_puts(&msg, "server/discover needs _meta io.modelcontextprotocol/protocolVersion");
        }
    } else if (is(method, "tools/list")) {
        if (col(st, M_CURSOR_TYPE)) {
            buf_puts(&msg, "invalid cursor");
        } else {
            struct buf plain = BUF_INIT;
            const struct arg args[] = {ARG_TEXT(tools_json)};
            sql_text(m, list_sql, args, 1, &plain);
            const struct arg wrap[] = {ARG_TEXT(plain.ptr), ARG_INT(LIST_TTL_MS)};
            if (modern)
                sql_text(m, cached_sql, wrap, 2, &result);
            else
                buf_puts(&result, buf_str(&plain));
            buf_free(&plain);
        }
    } else if (is(method, "tools/call")) {
        tools_call(m, st, id, modern, reply);
    } else {
        buf_printf(&msg, "Method not found: %s", method);
        reply_error(m, id, METHOD_NOT_FOUND, msg.ptr, NULL, reply);
        buf_reset(&msg);
    }
    if (msg.len)
        reply_error(m, id, INVALID_PARAMS, msg.ptr, NULL, reply);
    else if (result.len)
        reply_result(m, id, result.ptr, reply);
    buf_free(&result);
    buf_free(&msg);
}

void mcp_handle(struct mcp *m, const char *msg, struct buf *reply)
{
    sqlite3_stmt *st = NULL;
    buf_reset(reply);
    if (sqlite3_prepare_v2(m->db, message_sql, -1, &st, NULL) != SQLITE_OK) {
        reply_error(m, NULL, INTERNAL_ERROR, "Internal error", NULL, reply);
        return;
    }
    sqlite3_bind_text(st, 1, msg, -1, SQLITE_STATIC);
    if (sqlite3_step(st) != SQLITE_ROW) {
        reply_error(m, NULL, PARSE_ERROR, "Parse error", NULL, reply);
        sqlite3_finalize(st);
        return;
    }

    const char *id_type = col(st, M_ID_TYPE);
    int has_id = id_type && !is(id_type, "null");
    int id_ok = is(id_type, "text") || is(id_type, "integer");
    const char *id = id_ok ? col(st, M_ID) : NULL;
    const char *vtype = col(st, M_VERSION_TYPE), *version = col(st, M_VERSION);
    int modern = is(version, MCP_VERSION);

    if (!is(col(st, M_ROOT), "object")) {
        reply_error(m, NULL, INVALID_REQUEST, "Invalid Request: batches are not supported", NULL,
                    reply);
    } else if (!col(st, M_METHOD_TYPE)) {
        /* A response to a request we never send, or no message at all. */
        if (!col(st, M_RESULT_TYPE) && !col(st, M_ERROR_TYPE))
            reply_error(m, id, INVALID_REQUEST, "Invalid Request: no method", NULL, reply);
    } else if (!has_id) {
        /* Notifications, such as notifications/initialized, get no reply. */
    } else if (!id_ok || !is(col(st, M_RPC), "2.0") || !is(col(st, M_METHOD_TYPE), "text")) {
        reply_error(m, id, INVALID_REQUEST, "Invalid Request", NULL, reply);
    } else if (col(st, M_PARAMS_TYPE) && !is(col(st, M_PARAMS_TYPE), "object")) {
        reply_error(m, id, INVALID_PARAMS, "params must be an object", NULL, reply);
    } else if (vtype && !supported(version)) {
        struct buf data = BUF_INIT;
        const struct arg args[] = {ARG_TEXT(m->versions), ARG_TEXT(version ? version : "")};
        sql_text(m, "SELECT json_object('supported', json(?1), 'requested', ?2)", args, 2, &data);
        reply_error(m, id, UNSUPPORTED_VERSION, "Unsupported protocol version", data.ptr, reply);
        buf_free(&data);
    } else if (modern && !is(col(st, M_CAPS_TYPE), "object")) {
        reply_error(m, id, INVALID_PARAMS,
                    "_meta needs io.modelcontextprotocol/clientCapabilities, an object", NULL,
                    reply);
    } else {
        dispatch(m, st, id, modern, reply);
    }
    sqlite3_finalize(st);
}

/* Serving ------------------------------------------------------------------ */

/* One line without its newline: 1, 0 at end of file, -1 on a read error, 2 when over limit. */
static int read_line(FILE *in, size_t limit, struct buf *line)
{
    int c, over = 0;
    buf_reset(line);
    buf_put(line, "", 0);
    while ((c = getc(in)) != EOF && c != '\n') {
        if (line->len < limit)
            buf_putc(line, (char)c);
        else
            over = 1;
    }
    if (c == EOF && (ferror(in) || (line->len == 0 && !over)))
        return ferror(in) ? -1 : 0;
    if (line->len && line->ptr[line->len - 1] == '\r')
        line->ptr[--line->len] = '\0';
    return over ? 2 : 1;
}

int mcp_serve(struct mcp *m, FILE *in, FILE *out)
{
    struct buf line = BUF_INIT, reply = BUF_INIT;
    int rc = 0;
    for (;;) {
        int got = read_line(in, MCP_MAX_MESSAGE, &line);
        if (got <= 0) {
            rc = got;
            break;
        }
        buf_reset(&reply);
        if (got == 2)
            reply_error(m, NULL, INVALID_REQUEST, "Invalid Request: message too large", NULL,
                        &reply);
        else if (line.ptr[strspn(line.ptr, " \t")] != '\0')
            mcp_handle(m, line.ptr, &reply);
        if (reply.len &&
            (fputs(reply.ptr, out) == EOF || fputc('\n', out) == EOF || fflush(out) != 0)) {
            rc = -1;
            break;
        }
    }
    buf_free(&line);
    buf_free(&reply);
    return rc;
}
