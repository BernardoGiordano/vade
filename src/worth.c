#include "worth.h"

#include "entry.h"
#include "sig.h"

#include <stdlib.h>
#include <string.h>

/* What the user ran without failing. Each list is sorted once it is loaded. */
struct familiar {
    struct strlist commands; /* coarse signatures */
    struct strlist flags;    /* "coarse flag" */
};

static int by_text(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static int sorted_has(const struct strlist *l, const char *s)
{
    return l->n && bsearch(&s, l->v, l->n, sizeof *l->v, by_text) != NULL;
}

static void note_user_sig(const char *coarse, const char *fine, void *ud)
{
    struct familiar *f = ud;
    struct strlist flags = STRLIST_INIT;
    struct buf key = BUF_INIT;
    strlist_push(&f->commands, coarse);
    sig_flags(fine, &flags);
    for (size_t k = 0; k < flags.n; k++) {
        buf_reset(&key);
        buf_printf(&key, "%s %s", coarse, flags.v[k]);
        strlist_push(&f->flags, key.ptr);
    }
    strlist_free(&flags);
    buf_free(&key);
}

static int familiar_load(sqlite3 *db, struct familiar *f, struct buf *err)
{
    if (logdb_user_sigs(db, note_user_sig, f, err) != 0)
        return -1;
    if (f->commands.n)
        qsort(f->commands.v, f->commands.n, sizeof *f->commands.v, by_text);
    if (f->flags.n)
        qsort(f->flags.v, f->flags.n, sizeof *f->flags.v, by_text);
    return 0;
}

static void familiar_free(struct familiar *f)
{
    strlist_free(&f->commands);
    strlist_free(&f->flags);
}

static enum worth_level level_of(const struct familiar *f, const char *coarse, const char *fine)
{
    if (!sorted_has(&f->commands, coarse))
        return WORTH_NEW;
    struct strlist flags = STRLIST_INIT;
    struct buf key = BUF_INIT;
    enum worth_level level = WORTH_KNOWN;
    sig_flags(fine, &flags);
    for (size_t k = 0; level == WORTH_KNOWN && k < flags.n; k++) {
        buf_reset(&key);
        buf_printf(&key, "%s %s", coarse, flags.v[k]);
        if (!sorted_has(&f->flags, key.ptr))
            level = WORTH_NEW_FLAGS;
    }
    strlist_free(&flags);
    buf_free(&key);
    return level;
}

/* A program run by path with no flags belongs to one project and has nothing to teach. */
static int local_program(const struct queue_item *it)
{
    if (strchr(it->fine, ':') || !it->example)
        return 0;
    return memchr(it->example, '/', strcspn(it->example, " \t\n")) != NULL;
}

struct gather {
    const struct familiar *known;
    int keep_known;
    struct worth_list *out;
};

static int gather(const struct queue_item *it, void *ud)
{
    struct gather *g = ud;

    /* Entries live in a directory per tool, so a tool that cannot name one gets none. */
    if (!entry_valid_tool(it->tool) || sig_everyday(it->coarse, it->fine) || local_program(it))
        return 0;
    enum worth_level level = level_of(g->known, it->coarse, it->fine);
    if (level == WORTH_KNOWN && !g->keep_known)
        return 0;
    struct worth_item item = {
        xstrdup(it->fine),
        xstrdup(it->tool),
        xstrdup(it->example ? it->example : ""),
        it->count,
        it->last_ms,
        it->failed,
        level,
    };
    VEC_PUSH(g->out->v, g->out->n, g->out->cap, item);
    return 0;
}

int worth_compare(const struct worth_item *a, const struct worth_item *b)
{
    if (a->failed != b->failed)
        return a->failed < b->failed ? -1 : 1;
    if (a->level != b->level)
        return a->level > b->level ? -1 : 1;
    if (a->count != b->count)
        return a->count > b->count ? -1 : 1;
    if (a->last_ms != b->last_ms)
        return a->last_ms > b->last_ms ? -1 : 1;
    return strcmp(a->fine, b->fine);
}

static int by_worth(const void *a, const void *b)
{
    return worth_compare(a, b);
}

static void rank(struct worth_list *l)
{
    if (l->n)
        qsort(l->v, l->n, sizeof *l->v, by_worth);
}

void worth_list_free(struct worth_list *l)
{
    for (size_t k = 0; k < l->n; k++) {
        free(l->v[k].fine);
        free(l->v[k].tool);
        free(l->v[k].example);
    }
    free(l->v);
    memset(l, 0, sizeof *l);
}

const char *worth_reason(enum worth_level level)
{
    static const char *const reasons[] = {"you run it", "new flags", "new command"};
    return reasons[level];
}

void worth_sigs(const struct worth_list *l, struct strlist *out)
{
    for (size_t k = 0; k < l->n; k++)
        strlist_push(out, l->v[k].fine);
}

/* Tell the log which signatures the visible knowledge bases document, so its queue skips them. */
static int documented(sqlite3 *db, const struct kbset *kbs, struct buf *err)
{
    struct view v;
    struct strlist sigs = STRLIST_INIT;
    kbset_view(kbs, &v);
    for (size_t k = 0; k < v.n; k++)
        for (size_t m = 0; m < v.v[k].e->signatures.n; m++)
            strlist_add(&sigs, v.v[k].e->signatures.v[m]);
    view_free(&v);
    int rc = logdb_documented(db, &sigs, err);
    strlist_free(&sigs);
    return rc;
}

static int undocumented(sqlite3 *db, const struct kbset *kbs, const char *session, int keep_known,
                        struct worth_list *out, struct buf *err)
{
    struct familiar known = {STRLIST_INIT, STRLIST_INIT};
    struct gather g = {&known, keep_known, out};
    memset(out, 0, sizeof *out);
    int rc = documented(db, kbs, err);
    if (rc == 0)
        rc = familiar_load(db, &known, err);
    if (rc == 0)
        rc = logdb_queue(db, session, gather, &g, err);
    familiar_free(&known);
    rank(out);
    return rc;
}

int worth_queue(sqlite3 *db, const struct kbset *kbs, struct worth_list *out, struct buf *err)
{
    return undocumented(db, kbs, NULL, 1, out, err);
}

int worth_session(sqlite3 *db, const struct kbset *kbs, const char *session, struct worth_list *out,
                  struct buf *err)
{
    return undocumented(db, kbs, session, 0, out, err);
}

int worth_digest(sqlite3 *db, long long since_ms, struct worth_list *out, struct buf *err)
{
    struct familiar known = {STRLIST_INIT, STRLIST_INIT};
    struct gather g = {&known, 0, out};
    memset(out, 0, sizeof *out);
    int rc = familiar_load(db, &known, err);
    if (rc == 0)
        rc = logdb_agent_uses(db, since_ms, gather, &g, err);
    familiar_free(&known);
    rank(out);
    return rc;
}
