#include "data.h"

#include "card.h"

#include <sqlite3.h>
#include <stdlib.h>
#include <string.h>

/* A JSON text under construction. SQLite quotes each string; the keys are vade's own. */
struct json {
    sqlite3 *db;
    sqlite3_stmt *quote;
    struct buf *out;
    int comma; /* the next member or item follows another */
};

static int json_begin(struct json *j, struct buf *out, struct buf *err)
{
    memset(j, 0, sizeof *j);
    j->out = out;
    if (sqlite3_open(":memory:", &j->db) == SQLITE_OK &&
        sqlite3_prepare_v2(j->db, "SELECT json_quote(?1)", -1, &j->quote, NULL) == SQLITE_OK)
        return 0;
    buf_printf(err, "sqlite: %s", j->db ? sqlite3_errmsg(j->db) : "out of memory");
    sqlite3_finalize(j->quote);
    sqlite3_close(j->db);
    return -1;
}

/* Close the text with a newline. */
static void json_end(struct json *j)
{
    buf_putc(j->out, '\n');
    sqlite3_finalize(j->quote);
    sqlite3_close(j->db);
}

/* Start an item of an array, or a value of its own. */
static void item(struct json *j)
{
    if (j->comma)
        buf_putc(j->out, ',');
    j->comma = 1;
}

/* Start the member named k. Its value follows. */
static void key(struct json *j, const char *k)
{
    item(j);
    buf_printf(j->out, "\"%s\":", k);
}

static void start(struct json *j, char bracket)
{
    buf_putc(j->out, bracket);
    j->comma = 0;
}

static void stop(struct json *j, char bracket)
{
    buf_putc(j->out, bracket);
    j->comma = 1;
}

/* s as a JSON string, or null when s is NULL. */
static void string(struct json *j, const char *s)
{
    const char *quoted = NULL;
    if (s) {
        sqlite3_reset(j->quote);
        sqlite3_bind_text(j->quote, 1, s, -1, SQLITE_STATIC);
        if (sqlite3_step(j->quote) == SQLITE_ROW)
            quoted = (const char *)sqlite3_column_text(j->quote, 0);
    }
    buf_puts(j->out, quoted ? quoted : "null");
}

static void put_string(struct json *j, const char *k, const char *s)
{
    key(j, k);
    string(j, s);
}

static void put_bool(struct json *j, const char *k, int on)
{
    key(j, k);
    buf_puts(j->out, on ? "true" : "false");
}

static void put_number(struct json *j, const char *k, long long n)
{
    key(j, k);
    buf_printf(j->out, "%lld", n);
}

static void put_list(struct json *j, const char *k, const struct strlist *l)
{
    key(j, k);
    start(j, '[');
    for (size_t n = 0; n < l->n; n++) {
        item(j);
        string(j, l->v[n]);
    }
    stop(j, ']');
}

/* Open the object every read shows an entry as. The caller adds its keys and closes it. */
static void open_entry(struct json *j, const struct view_item *it)
{
    struct buf path = BUF_INIT;
    kb_entry_path(it->kb, it->e->id, &path);
    item(j);
    start(j, '{');
    put_string(j, "id", it->e->id);
    put_string(j, "scope", it->kb->scope);
    put_bool(j, "project", it->kb->project);
    put_string(j, "path", path.ptr);
    put_list(j, "tools", &it->e->tools);
    put_list(j, "aliases", &it->e->aliases);
    put_list(j, "signatures", &it->e->signatures);
    buf_free(&path);
}

/* The card that answers the query, or NULL when the entry cannot be read. */
static char *hit_card(const struct hit *h)
{
    struct entry e;
    struct buf md = BUF_INIT, ignored = BUF_INIT;
    if (kb_read_entry(h->item.kb, h->item.e->id, &e, &ignored) == 0) {
        card_render(&e, CARD_QUERY, h->fine, &md);
        entry_free(&e);
    }
    buf_free(&ignored);
    return md.len ? buf_detach(&md) : NULL;
}

int data_lookup(const struct lookup *l, const char *query, struct strlist *looked, struct buf *out,
                struct buf *err)
{
    static const char *const tiers[] = {
        [TIER_NONE] = "none",
        [TIER_SIG] = "signature",
        [TIER_ALIAS] = "alias",
        [TIER_TEXT] = "text",
    };
    struct json j;
    struct buf note = BUF_INIT;
    if (json_begin(&j, out, err) != 0)
        return -1;
    lookup_note(l, query, &note);
    if (note.len)
        note.ptr[--note.len] = '\0';

    start(&j, '{');
    put_string(&j, "query", query);
    put_string(&j, "tier", tiers[l->n ? l->tier : TIER_NONE]);
    put_bool(&j, "several", l->several);
    put_string(&j, "note", note.len ? note.ptr : NULL);
    put_string(&j, "suggest", l->n ? NULL : l->suggest);
    key(&j, "hits");
    start(&j, '[');
    for (size_t k = 0; k < l->n; k++) {
        char *card = l->several ? NULL : hit_card(&l->v[k]);
        open_entry(&j, &l->v[k].item);
        put_bool(&j, "exact", l->v[k].exact);
        put_string(&j, "fine", l->v[k].fine);
        put_string(&j, "card", card);
        stop(&j, '}');
        if (card)
            strlist_add(looked, l->v[k].item.e->id);
        free(card);
    }
    stop(&j, ']');
    stop(&j, '}');
    json_end(&j);
    buf_free(&note);
    return 0;
}

int data_list(const struct view *v, const long long *added, size_t limit, struct buf *out,
              struct buf *err)
{
    struct json j;
    size_t shown = limit && limit < v->n ? limit : v->n;
    if (json_begin(&j, out, err) != 0)
        return -1;
    start(&j, '{');
    key(&j, "entries");
    start(&j, '[');
    for (size_t k = 0; k < shown; k++) {
        open_entry(&j, &v->v[k]);
        if (added)
            put_number(&j, "added_ms", added[k]);
        stop(&j, '}');
    }
    stop(&j, ']');
    stop(&j, '}');
    json_end(&j);
    return 0;
}

int data_queue(const struct worth_list *rows, size_t limit, struct buf *out, struct buf *err)
{
    struct json j;
    size_t shown = limit && limit < rows->n ? limit : rows->n;
    if (json_begin(&j, out, err) != 0)
        return -1;
    start(&j, '{');
    put_number(&j, "total", (long long)rows->n);
    key(&j, "queue");
    start(&j, '[');
    for (size_t k = 0; k < shown; k++) {
        const struct worth_item *w = &rows->v[k];
        item(&j);
        start(&j, '{');
        put_string(&j, "signature", w->fine);
        put_string(&j, "tool", w->tool);
        put_string(&j, "example", w->example);
        put_number(&j, "count", w->count);
        put_number(&j, "last_ms", w->last_ms);
        put_number(&j, "failed", w->failed);
        put_string(&j, "reason", worth_reason(w->level));
        stop(&j, '}');
    }
    stop(&j, ']');
    stop(&j, '}');
    json_end(&j);
    return 0;
}

int data_digest(const struct view *v, const char *week, const struct digest_picks *picks,
                struct buf *out, struct buf *err)
{
    struct json j;
    struct digest_notes notes;
    if (json_begin(&j, out, err) != 0)
        return -1;
    digest_notes(v, picks, &notes);
    start(&j, '{');
    put_string(&j, "week", week);
    key(&j, "picks");
    start(&j, '[');
    for (size_t k = 0; k < notes.n; k++) {
        const struct digest_note *n = &notes.v[k];
        open_entry(&j, n->item);
        put_string(&j, "signature", n->pick->fine);
        put_string(&j, "example", n->pick->example);
        put_number(&j, "runs", n->pick->runs);
        put_string(&j, "flag", n->flag);
        put_string(&j, "why", n->why);
        put_string(&j, "goal", n->goal);
        stop(&j, '}');
    }
    stop(&j, ']');
    stop(&j, '}');
    json_end(&j);
    digest_notes_free(&notes);
    return 0;
}
