#ifndef VADE_LEX_H
#define VADE_LEX_H

#include <stddef.h>

/*
 * Shell tokenizer. It splits a command string into words and operators the
 * way a POSIX shell would, without expanding anything. Every token keeps its
 * byte span so callers can rewrite the source in place.
 */

enum tok_kind {
    TOK_WORD,    /* text is the word with quoting removed; expansions kept verbatim */
    TOK_SEP,     /* ; & && || | |& ;; newline ( ) */
    TOK_REDIR,   /* redirection operator, with any fd prefix; the next word is its target */
    TOK_HEREDOC, /* here-document body, including its final newline */
    TOK_COMMENT,
};

struct tok {
    enum tok_kind kind;
    size_t start; /* byte span [start, end) in the source */
    size_t end;
    char *text;
    unsigned char quoted;  /* part of the word was quoted or escaped */
    unsigned char expands; /* the word contains a $ or ` expansion */
};

struct lexed {
    struct tok *toks;
    size_t len;
    size_t cap;
    int incomplete; /* the source ended inside a quote, substitution or heredoc */
};

void lex(const char *src, size_t n, struct lexed *out);
void lex_free(struct lexed *lx);

#endif
