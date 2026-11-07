#ifndef VADE_LOOKUP_H
#define VADE_LOOKUP_H

#include "kb.h"

/*
 * Lookup decides what a query is before it matches anything:
 *
 *   shell syntax or flags, an id, a signature    tar -xzf a, git/rebase-onto, git:merge
 *   plain words a tool's grammar claims          git merge topic, tar xzf a
 *   any other plain words                        find empty directories
 *
 * The first two try tier 1 and the last tries it only after tiers 2 and 3:
 *
 *   1  the query is a command, signature or id an entry lists     free
 *   2  the query and an alias contain one another                 one index scan
 *   3  the query's words appear in an entry's text                reads the entries
 *
 * Callers trust the result. They print every hit, or list the hits when
 * several is set, say lookup_note() when it has something to say, offer
 * suggest on a miss, and add the query to v[0]'s aliases when learn is set.
 */

enum tier {
    TIER_NONE,
    TIER_SIG,
    TIER_ALIAS,
    TIER_TEXT,
};

struct hit {
    struct view_item item;
    int exact;  /* the id, a signature or a command's fine signature matched */
    int score;  /* tier 3: query words the entry holds */
    char *fine; /* what the hit answers: the query's command, or the variation a phrase names */
};

struct lookup {
    struct hit *v;
    size_t n;
    size_t cap;
    enum tier tier;
    int several;   /* the hits are alternatives, so the reader picks one */
    int learn;     /* the query holds enough words to name v[0] from now on */
    char *near;    /* what the hits matched when they cover only part of the query */
    char *suggest; /* on a miss, a query one typo away that matches, or NULL */
    char *fix;     /* the word suggest puts right */
};

/* The entry listing sig, or NULL. */
const struct view_item *lookup_sig(const struct view *v, const char *sig);

/* The entry listing coarse, or a finer signature of it, or NULL. */
const struct view_item *lookup_coarse(const struct view *v, const char *coarse);

void lookup_query(const struct view *v, const char *query, struct lookup *out);
void lookup_free(struct lookup *l);

/* Append a line saying nothing matches query, or that the hits cover only part of it. */
void lookup_note(const struct lookup *l, const char *query, struct buf *out);

/* Whether a lowercase word carries no meaning in a query: a, how, the. */
int lookup_stopword(const char *word);

/* Lowercased content words of text, with stopwords dropped and plurals folded. */
void lookup_words(const char *text, struct strlist *out);

/* Whether two folded words match: equal, or one a prefix of the other at four or more bytes. */
int lookup_word_match(const char *a, const char *b);

#endif
