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

/* Fill n for p. Returns 0 when its entry can no longer be read. */
static int note_pick(const struct view *v, const struct digest_pick *p, struct digest_note *n)
{
    const struct view_item *it = view_get(v, p->id);
    struct entry e;
    struct buf ignored = BUF_INIT;
    memset(&e, 0, sizeof e);
    int rc = it && kb_read_entry(it->kb, p->id, &e, &ignored) == 0;
    buf_free(&ignored);
    if (!rc)
        return 0;

    struct flag_note note;
    char *goal = entry_section(e.body, "Goal");
    memset(n, 0, sizeof *n);
    n->pick = p;
    n->item = it;
    n->goal = goal ? entry_sentences(goal, 2) : NULL;
    if (entry_flag_note(e.body, p->fine, &note) == 0) {
        n->flag = note.flag;
        n->why = note.why;
    }
    free(goal);
    entry_free(&e);
    return 1;
}

void digest_notes(const struct view *v, const struct digest_picks *picks, struct digest_notes *out)
{
    memset(out, 0, sizeof *out);

    /* A stored week is read back with no limit, so the bound is kept here. */
    for (size_t k = 0; k < picks->n && out->n < DIGEST_PICKS; k++) {
        struct digest_note n;
        if (note_pick(v, &picks->v[k], &n))
            VEC_PUSH(out->v, out->n, out->cap, n);
    }
}

void digest_notes_free(struct digest_notes *n)
{
    for (size_t k = 0; k < n->n; k++) {
        free(n->v[k].flag);
        free(n->v[k].why);
        free(n->v[k].goal);
    }
    free(n->v);
    memset(n, 0, sizeof *n);
}

void digest_render(const struct view *v, const char *week, const struct digest_picks *picks,
                   struct buf *out)
{
    static const char *const counts[] = {"", "One operation", "Two operations", "Three operations"};
    _Static_assert(ARRAY_LEN(counts) == DIGEST_PICKS + 1, "a count for every number of picks");
    struct digest_notes notes;
    digest_notes(v, picks, &notes);
    if (notes.n > 0)
        buf_printf(out,
                   "# vade digest %s\n\n"
                   "%s agents ran lately that vade has not seen you run.\n"
                   "`vade --full <id>` prints the whole entry.\n",
                   week, counts[notes.n]);
    for (size_t k = 0; k < notes.n; k++) {
        const struct digest_note *n = &notes.v[k];
        struct buf example = BUF_INIT;
        one_line(n->pick->example, EXAMPLE_MAX, &example);
        buf_printf(out, "\n## %s\n\n- Command: `%s`, run %lld time%s\n", n->pick->id,
                   buf_str(&example), n->pick->runs, n->pick->runs == 1 ? "" : "s");
        if (n->flag)
            buf_printf(out, "- Flag: `%s`\n- Why: %s\n", n->flag, n->why);
        else if (n->goal)
            buf_printf(out, "- Goal: %s\n", n->goal);
        buf_free(&example);
    }
    digest_notes_free(&notes);
}
