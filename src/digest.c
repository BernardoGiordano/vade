#include "digest.h"

#include "lookup.h"
#include "worth.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#define DAY_MS      86400000LL
#define EXAMPLE_MAX 160

struct candidate {
    const struct view_item *item;
    struct worth_item use; /* its strings belong to the list of uses */
};

struct candidates {
    struct candidate *v;
    size_t n;
    size_t cap;
};

void digest_week(long long now_ms, char *week, size_t cap)
{
    time_t t = (time_t)(now_ms / 1000);
    struct tm tm;
    if (!localtime_r(&t, &tm) || strftime(week, cap, "%G-W%V", &tm) == 0)
        snprintf(week, cap, "?");
}

/*
 * Uses arrive best first, so the first signature to reach an entry is the one
 * the digest shows. Later ones only add to its runs.
 */
static void consider(const struct view *v, const struct strlist *seen, const struct worth_item *use,
                     struct candidates *c)
{
    const struct view_item *it = lookup_sig(v, use->fine);
    if (!it || strlist_has(seen, it->e->id))
        return;
    for (size_t k = 0; k < c->n; k++) {
        if (c->v[k].item == it) {
            c->v[k].use.count += use->count;
            if (use->last_ms > c->v[k].use.last_ms)
                c->v[k].use.last_ms = use->last_ms;
            return;
        }
    }
    struct candidate cand = {it, *use};
    VEC_PUSH(c->v, c->n, c->cap, cand);
}

static int by_worth(const void *pa, const void *pb)
{
    const struct candidate *a = pa, *b = pb;
    return worth_compare(&a->use, &b->use);
}

/* Choose the week's picks from the last seven days. */
static int choose(sqlite3 *db, const struct view *v, long long now_ms, struct digest_picks *picks,
                  struct buf *err)
{
    struct strlist seen = STRLIST_INIT;
    struct worth_list uses = {NULL, 0, 0};
    struct candidates c = {NULL, 0, 0};
    int rc = logdb_digest_seen(db, &seen, err);
    if (rc == 0)
        rc = worth_digest(db, now_ms - DIGEST_WINDOW_DAYS * DAY_MS, &uses, err);
    for (size_t k = 0; rc == 0 && k < uses.n; k++)
        consider(v, &seen, &uses.v[k], &c);
    if (rc == 0 && c.n) {
        qsort(c.v, c.n, sizeof *c.v, by_worth);
        for (size_t k = 0; k < c.n && k < DIGEST_PICKS; k++)
            digest_picks_add(picks, c.v[k].item->e->id, c.v[k].use.fine, c.v[k].use.example,
                             c.v[k].use.count);
    }
    free(c.v);
    worth_list_free(&uses);
    strlist_free(&seen);
    return rc;
}

int digest_get(sqlite3 *db, const struct view *v, long long now_ms, const char *week,
               struct digest_picks *picks, struct buf *err)
{
    if (logdb_digest_load(db, week, picks, err) != 0)
        return -1;
    if (picks->n)
        return 0;
    int rc = choose(db, v, now_ms, picks, err);
    if (rc == 0 && picks->n)
        rc = logdb_digest_store(db, week, picks, err);
    return rc;
}

int digest_peek(sqlite3 *db, const struct view *v, long long now_ms, const char *week,
                struct digest_picks *picks, struct buf *err)
{
    if (logdb_digest_load(db, week, picks, err) != 0)
        return -1;
    return picks->n ? 0 : choose(db, v, now_ms, picks, err);
}

/* One pick's section. Returns 0 when its entry can no longer be read. */
static int render_pick(const struct view *v, const struct digest_pick *p, struct buf *out)
{
    const struct view_item *it = NULL;
    for (size_t k = 0; k < v->n && !it; k++)
        if (strcmp(v->v[k].e->id, p->id) == 0)
            it = &v->v[k];
    struct entry e;
    struct buf ignored = BUF_INIT, example = BUF_INIT;
    memset(&e, 0, sizeof e);
    int rc = it && kb_read_entry(it->kb, p->id, &e, &ignored) == 0;
    buf_free(&ignored);
    if (!rc)
        return 0;

    struct flag_note note;
    one_line(p->example, EXAMPLE_MAX, &example);
    buf_printf(out, "\n## %s\n\n- Command: `%s`, run %lld time%s\n", p->id, buf_str(&example),
               p->runs, p->runs == 1 ? "" : "s");
    if (entry_flag_note(e.body, p->fine, &note) == 0) {
        buf_printf(out, "- Flag: `%s`\n- Why: %s\n", note.flag, note.why);
        flag_note_free(&note);
    } else {
        char *goal = entry_section(e.body, "Goal");
        char *brief = goal ? entry_sentences(goal, 2) : NULL;
        if (brief)
            buf_printf(out, "- Goal: %s\n", brief);
        free(goal);
        free(brief);
    }
    buf_free(&example);
    entry_free(&e);
    return 1;
}

void digest_render(const struct view *v, const char *week, const struct digest_picks *picks,
                   struct buf *out)
{
    static const char *const counts[] = {"", "One operation", "Two operations", "Three operations"};
    _Static_assert(ARRAY_LEN(counts) == DIGEST_PICKS + 1, "a count for every number of picks");
    struct buf sections = BUF_INIT;
    size_t shown = 0;

    /* A stored week is read back with no limit, so the bound is kept here. */
    for (size_t k = 0; k < picks->n && shown < DIGEST_PICKS; k++)
        shown += (size_t)render_pick(v, &picks->v[k], &sections);
    if (shown > 0) {
        buf_printf(out,
                   "# vade digest %s\n\n"
                   "%s agents ran lately that vade has not seen you run.\n"
                   "`vade --full <id>` prints the whole entry.\n",
                   week, counts[shown]);
        buf_puts(out, sections.ptr);
    }
    buf_free(&sections);
}
