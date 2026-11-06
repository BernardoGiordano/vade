#include "lex.h"

#include "util.h"

#include <stdlib.h>
#include <string.h>

struct heredoc {
    char *delim;
    int strip_tabs;
};

struct lexer {
    const char *s;
    size_t n;
    size_t i;
    struct lexed *out;
    struct heredoc *hd; /* here-documents whose bodies start after the next newline */
    size_t nhd;
    size_t caphd;
};

static const struct {
    const char *op;
    enum tok_kind kind;
} ops[] = {
    /* Longest operators first so prefixes never shadow them. */
    {"<<<", TOK_REDIR}, {"<<-", TOK_REDIR}, {"&>>", TOK_REDIR}, {";;&", TOK_SEP},
    {"&&", TOK_SEP},    {"||", TOK_SEP},    {";;", TOK_SEP},    {";&", TOK_SEP},
    {"|&", TOK_SEP},    {"<<", TOK_REDIR},  {">>", TOK_REDIR},  {"<&", TOK_REDIR},
    {">&", TOK_REDIR},  {"<>", TOK_REDIR},  {">|", TOK_REDIR},  {"&>", TOK_REDIR},
    {";", TOK_SEP},     {"&", TOK_SEP},     {"|", TOK_SEP},     {"(", TOK_SEP},
    {")", TOK_SEP},     {"\n", TOK_SEP},    {"<", TOK_REDIR},   {">", TOK_REDIR},
};

static int is_blank(char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

static int is_meta(char c)
{
    return is_blank(c) || strchr(";&|()<>\n", c) != NULL;
}

static void push(struct lexer *lx, enum tok_kind kind, size_t start, size_t end, char *text)
{
    struct tok t = {kind, start, end, text, 0, 0};
    VEC_PUSH(lx->out->toks, lx->out->len, lx->out->cap, t);
}

static size_t match_op(const struct lexer *lx, size_t i, enum tok_kind *kind)
{
    for (size_t k = 0; k < ARRAY_LEN(ops); k++) {
        size_t len = strlen(ops[k].op);
        if (i + len <= lx->n && memcmp(lx->s + i, ops[k].op, len) == 0) {
            *kind = ops[k].kind;
            return len;
        }
    }
    return 0;
}

/* Skip a '...' or "..." region starting at i, returning the index after it. */
static size_t skip_quoted(const struct lexer *lx, size_t i)
{
    char q = lx->s[i++];
    while (i < lx->n && lx->s[i] != q) {
        if (q == '"' && lx->s[i] == '\\' && i + 1 < lx->n)
            i++;
        i++;
    }
    return i < lx->n ? i + 1 : lx->n;
}

/* Copy a balanced open/close region starting at s[i] == open, verbatim. */
static size_t copy_balanced(struct lexer *lx, size_t i, char open, char close, struct buf *b)
{
    int depth = 0;
    while (i < lx->n) {
        char c = lx->s[i];
        if (c == '\\' && i + 1 < lx->n) {
            buf_put(b, lx->s + i, 2);
            i += 2;
            continue;
        }
        if (c == '\'' || c == '"') {
            size_t j = skip_quoted(lx, i);
            buf_put(b, lx->s + i, j - i);
            i = j;
            continue;
        }
        buf_putc(b, c);
        i++;
        if (c == open) {
            depth++;
        } else if (c == close && --depth == 0) {
            return i;
        }
    }
    lx->out->incomplete = 1;
    return i;
}

static size_t copy_backtick(struct lexer *lx, size_t i, struct buf *b)
{
    buf_putc(b, '`');
    for (i++; i < lx->n; i++) {
        char c = lx->s[i];
        if (c == '\\' && i + 1 < lx->n) {
            buf_put(b, lx->s + i, 2);
            i++;
            continue;
        }
        buf_putc(b, c);
        if (c == '`')
            return i + 1;
    }
    lx->out->incomplete = 1;
    return i;
}

/* Body of a "..." string; i is just past the opening quote. */
static size_t lex_dquote(struct lexer *lx, size_t i, struct buf *b, unsigned char *expands)
{
    while (i < lx->n) {
        char c = lx->s[i];
        if (c == '"')
            return i + 1;
        if (c == '\\' && i + 1 < lx->n) {
            char d = lx->s[i + 1];
            if (d != '\n') {
                if (!strchr("$`\"\\", d))
                    buf_putc(b, '\\');
                buf_putc(b, d);
            }
            i += 2;
            continue;
        }
        if (c == '$' && i + 1 < lx->n && (lx->s[i + 1] == '(' || lx->s[i + 1] == '{')) {
            *expands = 1;
            buf_putc(b, '$');
            i = copy_balanced(lx, i + 1, lx->s[i + 1], lx->s[i + 1] == '(' ? ')' : '}', b);
            continue;
        }
        if (c == '`') {
            *expands = 1;
            i = copy_backtick(lx, i, b);
            continue;
        }
        if (c == '$')
            *expands = 1;
        buf_putc(b, c);
        i++;
    }
    lx->out->incomplete = 1;
    return i;
}

/* Body of a $'...' string; i is just past the opening quote. */
static size_t lex_ansi(struct lexer *lx, size_t i, struct buf *b)
{
    static const char from[] = "ntr\\'\"ae", to[] = "\n\t\r\\'\"\a\033";
    while (i < lx->n) {
        char c = lx->s[i];
        if (c == '\'')
            return i + 1;
        if (c == '\\' && i + 1 < lx->n) {
            const char *e = strchr(from, lx->s[i + 1]);
            if (e && *e) {
                buf_putc(b, to[e - from]);
            } else {
                buf_put(b, lx->s + i, 2);
            }
            i += 2;
            continue;
        }
        buf_putc(b, c);
        i++;
    }
    lx->out->incomplete = 1;
    return i;
}

static void lex_word(struct lexer *lx)
{
    const char *s = lx->s;
    size_t n = lx->n, start = lx->i, i = lx->i;
    struct buf b = BUF_INIT;
    unsigned char quoted = 0, expands = 0;

    while (i < n) {
        char c = s[i];
        if (i == start && (c == '<' || c == '>') && i + 1 < n && s[i + 1] == '(') {
            /* Process substitution: <(cmd) or >(cmd). */
            expands = 1;
            buf_putc(&b, c);
            i = copy_balanced(lx, i + 1, '(', ')', &b);
            continue;
        }
        if (is_meta(c))
            break;
        if (c == '\\') {
            if (i + 1 < n && s[i + 1] != '\n') {
                buf_putc(&b, s[i + 1]);
                quoted = 1;
            }
            i += 2;
            continue;
        }
        if (c == '\'') {
            size_t j = skip_quoted(lx, i);
            size_t close = j > i + 1 && s[j - 1] == '\'' ? j - 1 : j;
            buf_put(&b, s + i + 1, close - i - 1);
            if (close == j)
                lx->out->incomplete = 1;
            quoted = 1;
            i = j;
            continue;
        }
        if (c == '"') {
            quoted = 1;
            i = lex_dquote(lx, i + 1, &b, &expands);
            continue;
        }
        if (c == '$' && i + 1 < n && s[i + 1] == '\'') {
            quoted = 1;
            i = lex_ansi(lx, i + 2, &b);
            continue;
        }
        if (c == '$' && i + 1 < n && s[i + 1] == '"') {
            quoted = 1;
            i = lex_dquote(lx, i + 2, &b, &expands);
            continue;
        }
        if (c == '$' && i + 1 < n && (s[i + 1] == '(' || s[i + 1] == '{')) {
            expands = 1;
            buf_putc(&b, '$');
            i = copy_balanced(lx, i + 1, s[i + 1], s[i + 1] == '(' ? ')' : '}', &b);
            continue;
        }
        if (c == '`') {
            expands = 1;
            i = copy_backtick(lx, i, &b);
            continue;
        }
        if (c == '$')
            expands = 1;
        buf_putc(&b, c);
        i++;
    }
    if (i > n)
        i = n;
    lx->i = i;
    push(lx, TOK_WORD, start, i, buf_detach(&b));
    lx->out->toks[lx->out->len - 1].quoted = quoted;
    lx->out->toks[lx->out->len - 1].expands = expands;
}

/* After << or <<-, read the delimiter word and queue the body for the next newline. */
static void lex_heredoc_delim(struct lexer *lx, int strip_tabs)
{
    while (lx->i < lx->n && is_blank(lx->s[lx->i]))
        lx->i++;
    if (lx->i >= lx->n || is_meta(lx->s[lx->i]))
        return;
    lex_word(lx);
    struct heredoc h = {xstrdup(lx->out->toks[lx->out->len - 1].text), strip_tabs};
    VEC_PUSH(lx->hd, lx->nhd, lx->caphd, h);
}

static void lex_heredoc_bodies(struct lexer *lx)
{
    for (size_t k = 0; k < lx->nhd; k++) {
        const struct heredoc *h = &lx->hd[k];
        size_t dlen = strlen(h->delim), body = lx->i, body_end = lx->n;
        int found = 0;
        while (lx->i < lx->n) {
            size_t line = lx->i, eol = line;
            while (eol < lx->n && lx->s[eol] != '\n')
                eol++;
            size_t text = line;
            while (h->strip_tabs && text < eol && lx->s[text] == '\t')
                text++;
            lx->i = eol < lx->n ? eol + 1 : lx->n;
            if (eol - text == dlen && memcmp(lx->s + text, h->delim, dlen) == 0) {
                body_end = line;
                found = 1;
                break;
            }
        }
        if (!found)
            lx->out->incomplete = 1;
        if (body_end > body)
            push(lx, TOK_HEREDOC, body, body_end, xstrndup(lx->s + body, body_end - body));
        free(h->delim);
    }
    lx->nhd = 0;
}

void lex(const char *src, size_t n, struct lexed *out)
{
    memset(out, 0, sizeof *out);
    struct lexer lx = {src, n, 0, out, NULL, 0, 0};

    while (lx.i < n) {
        size_t i = lx.i;
        char c = src[i];
        if (is_blank(c)) {
            lx.i++;
            continue;
        }
        if (c == '\\' && i + 1 < n && src[i + 1] == '\n') {
            lx.i += 2;
            continue;
        }
        if (c == '#') {
            size_t j = i;
            while (j < n && src[j] != '\n')
                j++;
            push(&lx, TOK_COMMENT, i, j, xstrndup(src + i, j - i));
            lx.i = j;
            continue;
        }
        if ((c == '<' || c == '>') && i + 1 < n && src[i + 1] == '(') {
            lex_word(&lx);
            continue;
        }

        /* An fd number glued to a redirection, as in 2>&1, belongs to the operator. */
        size_t op = i;
        while (op < n && src[op] >= '0' && src[op] <= '9')
            op++;
        if (op == i || op >= n || (src[op] != '<' && src[op] != '>'))
            op = i;

        enum tok_kind kind;
        size_t len = match_op(&lx, op, &kind);
        if (len == 0) {
            lex_word(&lx);
            continue;
        }
        size_t end = op + len;
        push(&lx, kind, i, end, xstrndup(src + i, end - i));
        lx.i = end;
        if (kind == TOK_SEP && src[op] == '\n') {
            lex_heredoc_bodies(&lx);
        } else if (kind == TOK_REDIR && src[op] == '<' && len >= 2 && src[op + 1] == '<' &&
                   (len == 2 || src[op + 2] == '-')) {
            lex_heredoc_delim(&lx, len == 3);
        }
    }
    if (lx.nhd) {
        out->incomplete = 1;
        for (size_t k = 0; k < lx.nhd; k++)
            free(lx.hd[k].delim);
    }
    free(lx.hd);
}

void lex_free(struct lexed *lx)
{
    for (size_t i = 0; i < lx->len; i++)
        free(lx->toks[i].text);
    free(lx->toks);
    memset(lx, 0, sizeof *lx);
}
