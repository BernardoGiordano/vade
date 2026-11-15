#include "lookup.h"

#include "analyze.h"
#include "sig.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* Words an alias needs beyond the entry's tools before a read may learn it. */
#define ALIAS_WORDS 3

/* Names longer than this are never compared for a typo. */
#define SUGGEST_LEN 64
#define SUGGEST_FAR (SUGGEST_LEN + 1)

enum query_kind {
    QUERY_PHRASE,  /* find empty directories, how do I rename a branch */
    QUERY_COMMAND, /* git merge topic, tar xzf a */
    QUERY_SHELL,   /* tar -xzf a, git:merge, git/rebase-onto */
};

static const char *const stopwords[] = {
    "a",  "an",   "and", "are", "can",  "do",   "does", "for", "from", "how",   "i",
    "in", "into", "is",  "it",  "me",   "my",   "of",   "on",  "or",   "the",   "this",
    "to", "up",   "use", "via", "what", "when", "with", "you", "your", "using",
};

int lookup_stopword(const char *word)
{
    for (size_t k = 0; k < ARRAY_LEN(stopwords); k++)
        if (strcmp(word, stopwords[k]) == 0)
            return 1;
    return 0;
}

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
        if (!lookup_stopword(w)) {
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

static int lists_coarse(const struct entry *e, const char *coarse)
{
    int same = 0;
    for (size_t m = 0; m < e->signatures.n && !same; m++) {
        char *c = entry_sig_coarse(e->signatures.v[m]);
        same = strcmp(c, coarse) == 0;
        free(c);
    }
    return same;
}

const struct view_item *lookup_coarse(const struct view *v, const char *coarse)
{
    for (size_t k = 0; k < v->n; k++)
        if (lists_coarse(v->v[k].e, coarse))
            return &v->v[k];
    return NULL;
}

static void add_hit(struct lookup *l, const struct view_item *it, int exact, int score,
                    const char *fine)
{
    for (size_t k = 0; k < l->n; k++) {
        if (l->v[k].item.e == it->e) {
            l->v[k].exact |= exact;
            return;
        }
    }
    struct hit h = {*it, exact, score, fine ? xstrdup(fine) : NULL};
    VEC_PUSH(l->v, l->n, l->cap, h);
}

static void drop_hits(struct lookup *l, size_t from)
{
    for (size_t k = from; k < l->n; k++)
        free(l->v[k].fine);
    l->n = from < l->n ? from : l->n;
}

/* Whether prose could hold a word: alphanumerics, inner hyphens, closing punctuation. */
static int word_plain(const char *w, size_t n)
{
    while (n && strchr("?!,.:", w[n - 1]))
        n--;
    if (n == 0 || !isalnum((unsigned char)w[0]))
        return 0;
    for (size_t k = 1; k < n; k++)
        if (!isalnum((unsigned char)w[k]) && !strchr("-_'", w[k]))
            return 0;
    return 1;
}

static int all_plain(const char *q)
{
    while (*q) {
        size_t n = strcspn(q, " \t\n");
        if (n && !word_plain(q, n))
            return 0;
        q += n;
        q += strspn(q, " \t\n");
    }
    return 1;
}

static int known_tool(const struct view *v, const char *tool)
{
    for (size_t k = 0; k < v->n; k++)
        if (strlist_has(&v->v[k].e->tools, tool))
            return 1;
    return 0;
}

/*
 * Plain words after a tool are a command only when the tool's grammar claims
 * them. git merge topic names a subcommand and tar xzf a spells flags an entry
 * lists, but find has no use for the words in find empty directories.
 */
static enum query_kind classify(const struct view *v, const char *q, const struct analysis *a,
                                const char *tool)
{
    if (!all_plain(q))
        return QUERY_SHELL;
    if (!tool)
        return QUERY_PHRASE;
    const struct invocation *first = &a->inv[0];
    int subcommand = strcmp(first->coarse, first->tool) != 0;
    int flags = strcmp(first->fine, first->coarse) != 0;
    return subcommand || (flags && lookup_sig(v, first->fine)) ? QUERY_COMMAND : QUERY_PHRASE;
}

static void tier_name(const struct view *v, const char *q, struct lookup *l)
{
    for (size_t k = 0; k < v->n; k++)
        if (strcmp(v->v[k].e->id, q) == 0)
            add_hit(l, &v->v[k], 1, 0, NULL);
        else if (strlist_has(&v->v[k].e->signatures, q))
            add_hit(l, &v->v[k], 1, 0, q);
}

/* Add every entry on coarse, and return how many there are. */
static size_t add_coarse(const struct view *v, const char *coarse, const char *fine,
                         struct lookup *l)
{
    size_t count = 0;
    for (size_t k = 0; k < v->n; k++) {
        if (lists_coarse(v->v[k].e, coarse)) {
            add_hit(l, &v->v[k], 0, 0, fine);
            count++;
        }
    }
    return count;
}

/* Keep the exact hits when there are any, because they answer the command outright. */
static void keep_exact(struct lookup *l)
{
    size_t kept = 0;
    for (size_t k = 0; k < l->n; k++)
        kept += l->v[k].exact;
    if (kept) {
        kept = 0;
        for (size_t k = 0; k < l->n; k++) {
            if (l->v[k].exact)
                l->v[kept++] = l->v[k];
            else
                free(l->v[k].fine);
        }
        l->n = kept;
        l->several = 0;
        free(l->near);
        l->near = NULL;
    }
}

/*
 * Match each invocation by its fine signature, then by its coarse one. A phrase
 * reaches here last, so its words are not flags and only the coarse step applies.
 */
static void tier_command(const struct view *v, const char *q, const struct analysis *a, int phrase,
                         struct lookup *l)
{
    struct strlist near = STRLIST_INIT;
    for (size_t k = 0; k < a->ninv; k++) {
        const struct invocation *inv = &a->inv[k];
        if (sig_trivial(inv->tool))
            continue;
        const struct view_item *it = phrase ? NULL : lookup_sig(v, inv->fine);
        if (it) {
            add_hit(l, it, 1, 0, inv->fine);
            continue;
        }
        size_t count = add_coarse(v, inv->coarse, phrase ? NULL : inv->fine, l);
        l->several |= count > 1;
        if (count && strcmp(phrase ? q : inv->fine, inv->coarse) != 0)
            strlist_add(&near, inv->coarse);
    }
    if (near.n) {
        struct buf parts = BUF_INIT;
        for (size_t m = 0; m < near.n; m++)
            buf_printf(&parts, "%s%s", m ? ", " : "", near.v[m]);
        l->near = buf_detach(&parts);
    }
    strlist_free(&near);
    keep_exact(l);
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

static size_t content_words(const char *s)
{
    struct strlist w = STRLIST_INIT;
    lookup_words(s, &w);
    size_t n = w.n;
    strlist_free(&w);
    return n;
}

/*
 * Whole-word containment either way; normalize() pads both with spaces. The
 * shorter side needs two content words, so one word answers only for itself.
 */
static int alias_hit(const char *a, const char *b)
{
    if (strcmp(a, b) == 0)
        return 1;
    const char *shorter = strlen(a) < strlen(b) ? a : b;
    const char *longer = shorter == a ? b : a;
    return strstr(longer, shorter) && content_words(shorter) >= 2;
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
            hit = alias_hit(na, nq);
            free(na);
        }
        if (hit)
            add_hit(l, &v->v[k], 0, 0, NULL);
    }
    l->several = l->n > 1;
    free(nq);
}

/* Append a section of body without its fence lines, since a fence's language is no word of it. */
static void put_section(const char *body, const char *name, struct buf *out)
{
    char *section = entry_section(body, name);
    for (const char *p = section ? section : ""; *p;) {
        size_t n = strcspn(p, "\n");
        if (strncmp(p + strspn(p, " \t"), "```", 3) != 0)
            buf_put(out, p, n);
        buf_putc(out, ' ');
        p += n + (p[n] == '\n');
    }
    buf_putc(out, ' ');
    free(section);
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
        static const char *const sections[] = {"Goal", "Commands", "Variations"};
        for (size_t k = 0; k < ARRAY_LEN(sections); k++)
            put_section(full.body, sections[k], &text);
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

/* A query earns an alias with enough words beyond the entry's own tools to mean one thing. */
static int earns_alias(const struct strlist *words, const struct entry *e)
{
    struct strlist tools = STRLIST_INIT;
    int beyond = 0;
    for (size_t k = 0; k < e->tools.n; k++)
        lookup_words(e->tools.v[k], &tools);
    for (size_t m = 0; m < words->n; m++)
        beyond += !strlist_has(&tools, words->v[m]);
    strlist_free(&tools);
    return beyond >= ALIAS_WORDS;
}

/*
 * Naming tool is no evidence while the query says more than that. The tool's
 * entries answer first. Other entries answer only when they stay silent and
 * tool_only is clear, because a command is about its tool and a phrase may not be.
 */
static void tier_text(const struct view *v, const char *q, const char *tool, int tool_only,
                      struct lookup *l)
{
    struct strlist qw = STRLIST_INIT, tw = STRLIST_INIT;
    lookup_words(q, &qw);
    if (tool)
        lookup_words(tool, &tw);
    int others = 0;
    for (size_t m = 0; m < qw.n; m++)
        others += !strlist_has(&tw, qw.v[m]);
    int need = ((others ? others : (int)qw.n) + 1) / 2, full = 0;
    for (int pass = tool ? 0 : 1; pass < (tool_only ? 1 : 2) && l->n == 0; pass++) {
        full = 0;
        for (size_t k = 0; k < v->n && qw.n; k++) {
            if (pass == 0 && !strlist_has(&v->v[k].e->tools, tool))
                continue;
            struct strlist ew = STRLIST_INIT;
            entry_words(&v->v[k], &ew);
            int score = 0, evidence = 0;
            for (size_t m = 0; m < qw.n; m++) {
                int found = 0;
                for (size_t j = 0; j < ew.n && !found; j++)
                    found = lookup_word_match(qw.v[m], ew.v[j]);
                score += found;
                evidence += found && (!others || !strlist_has(&tw, qw.v[m]));
            }
            strlist_free(&ew);
            if (evidence >= need && evidence > 0)
                add_hit(l, &v->v[k], 0, score, NULL);
            full += score == (int)qw.n;
        }
    }
    if (l->n > 1)
        qsort(l->v, l->n, sizeof *l->v, cmp_hit);

    /* One entry holds every word, so the others are not alternatives. */
    if (full == 1 && l->n > 0 && l->v[0].score == (int)qw.n) {
        drop_hits(l, 1);
        l->learn = earns_alias(&qw, l->v[0].item.e);
    }
    l->several = l->n > 1;
    strlist_free(&qw);
    strlist_free(&tw);
}

/* Edit distance with adjacent swaps, or SUGGEST_FAR past it. */
static int distance(const char *a, const char *b)
{
    size_t n = strlen(a), m = strlen(b);
    int d[SUGGEST_LEN + 1][SUGGEST_LEN + 1];
    if (n > SUGGEST_LEN || m > SUGGEST_LEN)
        return SUGGEST_FAR;
    for (size_t i = 0; i <= n; i++)
        d[i][0] = (int)i;
    for (size_t j = 0; j <= m; j++)
        d[0][j] = (int)j;
    for (size_t i = 1; i <= n; i++) {
        for (size_t j = 1; j <= m; j++) {
            int cost = a[i - 1] != b[j - 1];
            int best = d[i - 1][j - 1] + cost;
            if (d[i - 1][j] + 1 < best)
                best = d[i - 1][j] + 1;
            if (d[i][j - 1] + 1 < best)
                best = d[i][j - 1] + 1;
            if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1] &&
                d[i - 2][j - 2] + 1 < best)
                best = d[i - 2][j - 2] + 1;
            d[i][j] = best;
        }
    }
    return d[n][m];
}

/* How far a word may be from a name to read as a typo of it. */
static int typo_limit(const char *word)
{
    return strlen(word) <= 4 ? 1 : 2;
}

/* The closest of names to word within its typo limit, or NULL. */
static const char *closest(const char *word, const char *const *names, size_t n)
{
    const char *best = NULL;
    int far = typo_limit(word) + 1;
    for (size_t k = 0; k < n; k++) {
        int d = distance(word, names[k]);
        if (d > 0 && d < far) {
            far = d;
            best = names[k];
        }
    }
    return best;
}

static void run(const struct view *v, const char *s, struct lookup *out)
{
    struct analysis a;
    analyze(s, &a);
    const char *tool = a.ninv && known_tool(v, a.inv[0].tool) ? a.inv[0].tool : NULL;
    enum query_kind kind = classify(v, s, &a, tool);

    if (kind == QUERY_SHELL)
        tier_name(v, s, out);
    if (kind != QUERY_PHRASE && out->n == 0)
        tier_command(v, s, &a, 0, out);
    if (out->n) {
        out->tier = TIER_SIG;
    } else if (kind != QUERY_SHELL || !tool) {
        /* Flags on a tool the base knows name that command, so loose text would mislead. */
        tier_alias(v, s, out);
        if (out->n) {
            out->tier = TIER_ALIAS;
        } else {
            tier_text(v, s, tool, kind == QUERY_COMMAND, out);
            out->tier = out->n ? TIER_TEXT : TIER_NONE;
            if (kind == QUERY_SHELL) {
                out->learn = 0;
                out->near = out->n ? xstrdup("its words") : NULL;
            }
        }
        if (out->n == 0 && kind == QUERY_PHRASE) {
            tier_command(v, s, &a, 1, out);
            out->tier = out->n ? TIER_SIG : TIER_NONE;
        }
    }
    analysis_free(&a);
}

/*
 * A query one typo away from a match: its first word read as a tool the base
 * knows. The corrected query must find something itself.
 */
static void suggest(const struct view *v, const char *s, struct lookup *out)
{
    struct strlist names = STRLIST_INIT;
    size_t n = strcspn(s, " \t");
    char *word = xstrndup(s, n);
    if (!known_tool(v, word))
        for (size_t k = 0; k < v->n; k++)
            for (size_t m = 0; m < v->v[k].e->tools.n; m++)
                strlist_add(&names, v->v[k].e->tools.v[m]);
    const char *fix = closest(word, (const char *const *)names.v, names.n);
    if (fix) {
        struct buf q = BUF_INIT;
        struct lookup again;
        buf_printf(&q, "%s%s", fix, s + n);
        memset(&again, 0, sizeof again);
        run(v, q.ptr, &again);
        if (again.n) {
            out->suggest = buf_detach(&q);
            out->fix = xstrdup(fix);
        }
        lookup_free(&again);
        buf_free(&q);
    }
    free(word);
    strlist_free(&names);
}

/* How many of words the text holds. */
static int words_held(const struct strlist *words, const char *text)
{
    struct strlist tw = STRLIST_INIT;
    int held = 0;
    lookup_words(text, &tw);
    for (size_t m = 0; m < words->n; m++)
        for (size_t j = 0; j < tw.n; j++)
            if (lookup_word_match(words->v[m], tw.v[j])) {
                held++;
                break;
            }
    strlist_free(&tw);
    return held;
}

/* The signature of the variation that holds more of the query's words than Goal and Commands. */
static char *variation_fine(const struct view_item *it, const char *query)
{
    struct strlist words = STRLIST_INIT, commands = STRLIST_INIT, texts = STRLIST_INIT;
    struct buf base = BUF_INIT, err = BUF_INIT;
    struct entry full;
    char *fine = NULL;
    lookup_words(query, &words);
    if (kb_read_entry(it->kb, it->e->id, &full, &err) == 0) {
        static const char *const sections[] = {"Goal", "Commands"};
        for (size_t k = 0; k < ARRAY_LEN(sections); k++)
            put_section(full.body, sections[k], &base);
        entry_variations(full.body, &commands, &texts);
        int best = words_held(&words, base.ptr);
        size_t at = commands.n;
        for (size_t k = 0; k < commands.n; k++) {
            struct buf text = BUF_INIT;
            buf_printf(&text, "%s %s", commands.v[k], texts.v[k]);
            int held = words_held(&words, text.ptr);
            if (held > best) {
                best = held;
                at = k;
            }
            buf_free(&text);
        }
        if (at < commands.n) {
            struct analysis a;
            analyze(commands.v[at], &a);
            fine = a.ninv && !a.dropped ? xstrdup(a.inv[0].fine) : NULL;
            analysis_free(&a);
        }
        entry_free(&full);
    }
    strlist_free(&words);
    strlist_free(&commands);
    strlist_free(&texts);
    buf_free(&base);
    buf_free(&err);
    return fine;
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
    run(v, s, out);
    if (out->n == 0 && *s)
        suggest(v, s, out);
    for (size_t k = 0; k < out->n && (out->tier == TIER_ALIAS || out->tier == TIER_TEXT); k++)
        if (!out->v[k].fine)
            out->v[k].fine = variation_fine(&out->v[k].item, s);
    free(q);
}

void lookup_note(const struct lookup *l, const char *query, struct buf *out)
{
    if (l->n == 0)
        buf_printf(out, "No entry matches '%s'.%s%s%s\n", query, l->fix ? " Did you mean " : "",
                   l->fix ? l->fix : "", l->fix ? "?" : "");
    else if (l->near)
        buf_printf(out, "No entry covers '%s' exactly; %s on %s.\n", query,
                   l->n > 1 ? "these only match" : "this only matches", l->near);
}

void lookup_free(struct lookup *l)
{
    drop_hits(l, 0);
    free(l->v);
    free(l->near);
    free(l->suggest);
    free(l->fix);
    memset(l, 0, sizeof *l);
}
