#include "lookup.h"

#include "analyze.h"
#include "sig.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static const char *const stopwords[] = {
    "a",  "an",   "and", "are", "can",  "do",   "does", "for", "from", "how",   "i",
    "in", "into", "is",  "it",  "me",   "my",   "of",   "on",  "or",   "the",   "this",
    "to", "up",   "use", "via", "what", "when", "with", "you", "your", "using",
};

static int ends(const char *w, size_t n, const char *suffix)
{
    size_t m = strlen(suffix);
    return n > m && memcmp(w + n - m, suffix, m) == 0;
}

static void fold(char *w)
{
    size_t n = strlen(w);
    if (n > 5 && ends(w, n, "ing")) {
        n -= 3;
    } else if (n > 4 && ends(w, n, "ies")) {
        n -= 3;
        w[n++] = 'y';
    } else if (n > 4 && (ends(w, n, "ches") || ends(w, n, "shes") || ends(w, n, "sses") ||
                         ends(w, n, "xes"))) {
        n -= 2;
    } else if (n > 3 && w[n - 1] == 's' && w[n - 2] != 's') {
        n -= 1;
    } else if (n > 4 && ends(w, n, "ed")) {
        n -= 2;
    }
    w[n] = '\0';
}

void lookup_words(const char *text, struct strlist *out)
{
    const char *p = text;
    while (*p) {
        while (*p && !isalnum((unsigned char)*p))
            p++;
        const char *s = p;
        while (*p && isalnum((unsigned char)*p))
            p++;
        if (p == s)
            continue;
        char *w = xstrndup(s, (size_t)(p - s));
        for (char *c = w; *c; c++)
            *c = (char)tolower((unsigned char)*c);
        int stop = 0;
        for (size_t k = 0; k < ARRAY_LEN(stopwords) && !stop; k++)
            stop = strcmp(w, stopwords[k]) == 0;
        if (!stop) {
            fold(w);
            strlist_add(out, w);
        }
        free(w);
    }
}

int lookup_word_match(const char *a, const char *b)
{
    size_t na = strlen(a), nb = strlen(b), n = na < nb ? na : nb;
    if (na == nb)
        return strcmp(a, b) == 0;
    return n >= 4 && strncmp(a, b, n) == 0;
}

const struct view_item *lookup_sig(const struct view *v, const char *sig)
{
    for (size_t k = 0; k < v->n; k++)
        if (strlist_has(&v->v[k].e->signatures, sig))
            return &v->v[k];
    return NULL;
}

const struct view_item *lookup_coarse(const struct view *v, const char *coarse)
{
    for (size_t k = 0; k < v->n; k++) {
        const struct strlist *sigs = &v->v[k].e->signatures;
        for (size_t m = 0; m < sigs->n; m++) {
            char *c = entry_sig_coarse(sigs->v[m]);
            int same = strcmp(c, coarse) == 0;
            free(c);
            if (same)
                return &v->v[k];
        }
    }
    return NULL;
}

static void add_hit(struct lookup *l, const struct view_item *it, int exact, int score)
{
    for (size_t k = 0; k < l->n; k++) {
        if (l->v[k].item.e == it->e) {
            l->v[k].exact |= exact;
            return;
        }
    }
    struct hit h = {*it, exact, score};
    VEC_PUSH(l->v, l->n, l->cap, h);
}

static void tier_sig(const struct view *v, const char *q, struct lookup *l)
{
    for (size_t k = 0; k < v->n; k++)
        if (strcmp(v->v[k].e->id, q) == 0 || strlist_has(&v->v[k].e->signatures, q))
            add_hit(l, &v->v[k], 1, 0);

    struct analysis a;
    analyze(q, &a);
    for (size_t k = 0; k < a.ninv; k++) {
        if (sig_trivial(a.inv[k].tool))
            continue;
        const struct view_item *it = lookup_sig(v, a.inv[k].fine);
        if (it)
            add_hit(l, it, 1, 0);
        else if ((it = lookup_coarse(v, a.inv[k].coarse)) != NULL)
            add_hit(l, it, 0, 0);
    }
    analysis_free(&a);
}

/* Lowercase words separated by single spaces, with a space at each end. */
static char *normalize(const char *s)
{
    struct buf b = BUF_INIT;
    int gap = 1;
    buf_putc(&b, ' ');
    for (; *s; s++) {
        if (isalnum((unsigned char)*s)) {
            if (gap && b.len > 1)
                buf_putc(&b, ' ');
            buf_putc(&b, (char)tolower((unsigned char)*s));
            gap = 0;
        } else {
            gap = 1;
        }
    }
    buf_putc(&b, ' ');
    return buf_detach(&b);
}

/* Whole-word containment either way; normalize() pads both with spaces. */
static int contains_either(const char *a, const char *b)
{
    return strlen(a) > 2 && strlen(b) > 2 && (strstr(a, b) || strstr(b, a));
}

static void tier_alias(const struct view *v, const char *q, struct lookup *l)
{
    char *nq = normalize(q);
    for (size_t k = 0; k < v->n && strlen(nq) > 2; k++) {
        const struct entry *e = v->v[k].e;
        const char *slash = strchr(e->id, '/');
        char *slug = normalize(slash ? slash + 1 : e->id);
        int hit = strcmp(slug, nq) == 0;
        free(slug);
        for (size_t m = 0; m < e->aliases.n && !hit; m++) {
            char *na = normalize(e->aliases.v[m]);
            hit = contains_either(na, nq);
            free(na);
        }
        if (hit)
            add_hit(l, &v->v[k], 0, 0);
    }
    free(nq);
}

static void entry_words(const struct view_item *it, struct strlist *out)
{
    struct buf text = BUF_INIT, err = BUF_INIT;
    struct entry full;
    buf_printf(&text, "%s ", it->e->id);
    for (size_t k = 0; k < it->e->tools.n; k++)
        buf_printf(&text, "%s ", it->e->tools.v[k]);
    for (size_t k = 0; k < it->e->aliases.n; k++)
        buf_printf(&text, "%s ", it->e->aliases.v[k]);
    if (kb_read_entry(it->kb, it->e->id, &full, &err) == 0) {
        char *goal = entry_section(full.body, "Goal");
        char *cmds = entry_section(full.body, "Commands");
        buf_printf(&text, "%s %s", goal ? goal : "", cmds ? cmds : "");
        free(goal);
        free(cmds);
        entry_free(&full);
    }
    lookup_words(text.ptr, out);
    buf_free(&text);
    buf_free(&err);
}

static int cmp_hit(const void *a, const void *b)
{
    const struct hit *x = a, *y = b;
    if (x->score != y->score)
        return y->score - x->score;
    return strcmp(x->item.e->id, y->item.e->id);
}

static void tier_text(const struct view *v, const char *q, struct lookup *l)
{
    struct strlist qw = STRLIST_INIT;
    lookup_words(q, &qw);
    l->words = (int)qw.n;
    int need = ((int)qw.n + 1) / 2, full = 0;
    for (size_t k = 0; k < v->n && qw.n; k++) {
        struct strlist ew = STRLIST_INIT;
        entry_words(&v->v[k], &ew);
        int score = 0;
        for (size_t m = 0; m < qw.n; m++) {
            int found = 0;
            for (size_t j = 0; j < ew.n && !found; j++)
                found = lookup_word_match(qw.v[m], ew.v[j]);
            score += found;
        }
        strlist_free(&ew);
        if (score >= need && score > 0)
            add_hit(l, &v->v[k], 0, score);
        full += score == (int)qw.n;
    }
    if (l->n > 1)
        qsort(l->v, l->n, sizeof *l->v, cmp_hit);
    l->confident = full == 1 && l->n > 0 && l->v[0].score == (int)qw.n;
    strlist_free(&qw);
}

void lookup_query(const struct view *v, const char *query, struct lookup *out)
{
    memset(out, 0, sizeof *out);
    char *q = xstrdup(query);
    size_t n = strlen(q);
    while (n && isspace((unsigned char)q[n - 1]))
        q[--n] = '\0';
    const char *s = q;
    while (isspace((unsigned char)*s))
        s++;

    tier_sig(v, s, out);
    if (out->n) {
        out->tier = TIER_SIG;
    } else {
        tier_alias(v, s, out);
        if (out->n) {
            out->tier = TIER_ALIAS;
        } else {
            tier_text(v, s, out);
            out->tier = out->n ? TIER_TEXT : TIER_NONE;
        }
    }
    free(q);
}

void lookup_free(struct lookup *l)
{
    free(l->v);
    memset(l, 0, sizeof *l);
}
