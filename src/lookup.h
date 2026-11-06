#ifndef VADE_LOOKUP_H
#define VADE_LOOKUP_H

#include "kb.h"

/*
 * Three-tier lookup, cheapest first:
 *
 *   1  the query is a command, signature or id an entry lists     free
 *   2  the query and an alias contain one another                 one index scan
 *   3  the query's words appear in an entry's text                reads the entries
 *
 * A tier-3 match that holds every query word in exactly one entry is
 * confident: the caller adds the query to that entry's aliases, so the same
 * phrasing matches at tier 2 next time.
 */

enum tier {
    TIER_NONE,
    TIER_SIG,
    TIER_ALIAS,
    TIER_TEXT,
};

struct hit {
    struct view_item item;
    int exact; /* tier 1: the fine signature or id matched, not only the coarse one */
    int score; /* tier 3: query words the entry holds */
};

struct lookup {
    struct hit *v;
    size_t n;
    size_t cap;
    enum tier tier;
    int words;     /* content words in the query */
    int confident; /* tier 3 */
};

/* The entry listing sig, or NULL. */
const struct view_item *lookup_sig(const struct view *v, const char *sig);

/* The entry listing coarse, or a finer signature of it, or NULL. */
const struct view_item *lookup_coarse(const struct view *v, const char *coarse);

void lookup_query(const struct view *v, const char *query, struct lookup *out);
void lookup_free(struct lookup *l);

/* Lowercased content words of text, with stopwords dropped and plurals folded. */
void lookup_words(const char *text, struct strlist *out);

/* Whether two folded words match: equal, or one a prefix of the other at four or more bytes. */
int lookup_word_match(const char *a, const char *b);

#endif
