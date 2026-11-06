#include "digest.h"

#include "lookup.h"
#include "sig.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#define DAY_MS      86400000LL
#define EXAMPLE_MAX 160

struct candidate {
    const struct view_item *item;
    char *fine;
    char *example;
    long long runs;
    long long last_ms;
};

struct selection {
    const struct view *view;
    const struct strlist *seen;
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
 * Rows arrive most-used first, so the first signature to reach an entry is
 * the one the digest shows. Later ones only add to its runs.
 */
static int consider(const struct agent_use *use, void *ud)
{
    struct selection *s = ud;
    if (use->yours || sig_trivial(use->tool))
        return 0;
    const struct view_item *it = lookup_sig(s->view, use->fine);
    if (!it || strlist_has(s->seen, it->e->id))
        return 0;
    for (size_t k = 0; k < s->n; k++) {
        if (s->v[k].item == it) {
            s->v[k].runs += use->count;
            if (use->last_ms > s->v[k].last_ms)
                s->v[k].last_ms = use->last_ms;
            return 0;
        }
    }
    struct candidate c = {it, xstrdup(use->fine), xstrdup(use->example ? use->example : ""),
                          use->count, use->last_ms};
    VEC_PUSH(s->v, s->n, s->cap, c);
    return 0;
}

static int by_use(const void *pa, const void *pb)
{
    const struct candidate *a = pa, *b = pb;
    if (a->runs != b->runs)
        return a->runs > b->runs ? -1 : 1;
    if (a->last_ms != b->last_ms)
        return a->last_ms > b->last_ms ? -1 : 1;
    return strcmp(a->item->e->id, b->item->e->id);
}

int digest_get(sqlite3 *db, const struct view *v, long long now_ms, const char *week,
               struct digest_picks *picks, struct buf *err)
{
    if (logdb_digest_load(db, week, picks, err) != 0)
        return -1;
    if (picks->n)
        return 0;

    struct strlist seen = STRLIST_INIT;
    struct selection s = {v, &seen, NULL, 0, 0};
    int rc = logdb_digest_seen(db, &seen, err);
    if (rc == 0)
        rc = logdb_agent_uses(db, now_ms - DIGEST_WINDOW_DAYS * DAY_MS, consider, &s, err);
    if (rc == 0 && s.n) {
        qsort(s.v, s.n, sizeof *s.v, by_use);
        for (size_t k = 0; k < s.n && k < DIGEST_PICKS; k++)
            digest_picks_add(picks, s.v[k].item->e->id, s.v[k].fine, s.v[k].example, s.v[k].runs);
        rc = logdb_digest_store(db, week, picks, err);
    }
    for (size_t k = 0; k < s.n; k++) {
        free(s.v[k].fine);
        free(s.v[k].example);
    }
    free(s.v);
    strlist_free(&seen);
    return rc;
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
    struct buf sections = BUF_INIT;
    size_t shown = 0;
    for (size_t k = 0; k < picks->n; k++)
        shown += (size_t)render_pick(v, &picks->v[k], &sections);
    if (shown > 0) {
        buf_printf(out,
                   "# vade digest %s\n\n"
                   "%s agents ran lately that you have not run yourself.\n"
                   "`vade <id>` prints the whole entry.\n",
                   week, counts[shown]);
        buf_puts(out, sections.ptr);
    }
    buf_free(&sections);
}
