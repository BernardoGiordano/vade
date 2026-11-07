#include "analyze.h"

#include "lex.h"
#include "redact.h"
#include "sig.h"
#include "util.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define MAX_DEPTH  4
#define MAX_UNWRAP 16

/* A simple command: token indices of its assignments, then of its argv. */
struct seg {
    size_t *w;
    size_t n;
    size_t cap;
    size_t nassign;
};

struct pass {
    const char *src;
    struct lexed lx;
    struct seg *segs;
    size_t nsegs;
    size_t capsegs;
    char **logical; /* per token: redacted text, or NULL when unchanged */
    char **render;  /* per token: replacement for the raw span, or NULL to keep it */
};

/* Reserved words that open or close a compound command around a simple one. */
static const char *const skip_words[] = {"!",  "do",   "done",  "elif",  "else", "esac", "fi",
                                         "if", "then", "until", "while", "{",    "}"};

/* Reserved words whose header up to the next separator is not a command. */
static const char *const skip_headers[] = {"case", "for", "function", "select"};

static char *analyze_rec(const char *src, int depth, struct analysis *out);
static void invocations(struct pass *p, const struct seg *s, size_t from, size_t to, int depth,
                        struct analysis *out);

static int in_list(const char *const *list, size_t n, const char *w)
{
    for (size_t k = 0; k < n; k++)
        if (strcmp(list[k], w) == 0)
            return 1;
    return 0;
}

/* NAME=value, with NAME unquoted in the source even when the value is quoted. */
static int raw_assignment(const struct pass *p, const struct tok *t)
{
    const char *s = p->src + t->start;
    size_t n = t->end - t->start, i = 0;
    if (n == 0 || !(isalpha((unsigned char)s[0]) || s[0] == '_'))
        return 0;
    while (i < n && (isalnum((unsigned char)s[i]) || s[i] == '_'))
        i++;
    if (i < n && s[i] == '+')
        i++;
    return i < n && s[i] == '=';
}

static void seg_finish(struct pass *p, struct seg *cur)
{
    if (cur->n) {
        VEC_PUSH(p->segs, p->nsegs, p->capsegs, *cur);
    } else {
        free(cur->w);
    }
    memset(cur, 0, sizeof *cur);
}

static void parse(struct pass *p)
{
    struct seg cur = {0};
    int skip = 0;
    for (size_t i = 0; i < p->lx.len; i++) {
        const struct tok *t = &p->lx.toks[i];
        if (t->kind == TOK_SEP) {
            seg_finish(p, &cur);
            skip = 0;
            continue;
        }
        if (t->kind == TOK_REDIR) {
            if (i + 1 < p->lx.len && p->lx.toks[i + 1].kind == TOK_WORD)
                i++;
            continue;
        }
        if (t->kind != TOK_WORD || skip)
            continue;
        if (cur.n == cur.nassign) {
            if (raw_assignment(p, t)) {
                VEC_PUSH(cur.w, cur.n, cur.cap, i);
                cur.nassign++;
                continue;
            }
            if (!t->quoted && in_list(skip_words, ARRAY_LEN(skip_words), t->text))
                continue;
            if (!t->quoted && in_list(skip_headers, ARRAY_LEN(skip_headers), t->text)) {
                skip = 1;
                continue;
            }
        }
        VEC_PUSH(cur.w, cur.n, cur.cap, i);
    }
    seg_finish(p, &cur);
}

/* Replace token ti's redaction with logical, taking ownership of it. */
static void set_word(struct pass *p, size_t ti, char *logical)
{
    free(p->logical[ti]);
    free(p->render[ti]);
    p->logical[ti] = logical;
    p->render[ti] = logical ? redact_quote(logical) : NULL;
}

static const char *word(const struct pass *p, size_t ti)
{
    return p->logical[ti] ? p->logical[ti] : p->lx.toks[ti].text;
}

static void redact_words(struct pass *p)
{
    unsigned char *done = xcalloc(p->lx.len, 1);
    for (size_t k = 0; k < p->nsegs; k++) {
        const struct seg *s = &p->segs[k];
        const char *prev = NULL, *stool = NULL;
        for (size_t m = 0; m < s->n; m++) {
            size_t ti = s->w[m];
            const char *text = p->lx.toks[ti].text;
            int arg = m >= s->nassign;
            struct redact_ctx ctx = {arg ? prev : NULL, stool};
            set_word(p, ti, redact_word(text, &ctx));
            done[ti] = 1;
            if (arg) {
                prev = text;
                if (redact_secret_tool(sig_basename(text)))
                    stool = sig_basename(text);
            }
        }
    }

    /* Redirection targets and heredoc delimiters belong to no simple command. */
    struct redact_ctx none = {NULL, NULL};
    for (size_t ti = 0; ti < p->lx.len; ti++)
        if (p->lx.toks[ti].kind == TOK_WORD && !done[ti])
            set_word(p, ti, redact_word(p->lx.toks[ti].text, &none));
    free(done);
}

static void append_word(const struct pass *p, struct buf *b, size_t ti)
{
    const struct tok *t = &p->lx.toks[ti];
    if (b->len)
        buf_putc(b, ' ');
    if (p->render[ti]) {
        buf_puts(b, p->render[ti]);
    } else {
        buf_put(b, p->src + t->start, t->end - t->start);
    }
}

/* Record s->w[from..to) as an invocation, with the segment's assignments in front. */
static void emit(const struct pass *p, const struct seg *s, size_t from, size_t to,
                 struct analysis *out)
{
    size_t argc = to - from;
    const char **argv = xreallocarray(NULL, argc, sizeof *argv);
    for (size_t k = 0; k < argc; k++)
        argv[k] = word(p, s->w[from + k]);

    struct sig sg;
    sig_derive(argv, argc, &sg);
    free(argv);
    if (redact_denied(sg.tool, sg.coarse))
        out->dropped = 1;

    /* A tool named by an expansion such as $EDITOR is unknown until run time. */
    if (sg.tool[0] == '\0' || p->lx.toks[s->w[from]].expands) {
        sig_free(&sg);
        return;
    }

    struct buf text = BUF_INIT;
    for (size_t k = 0; k < s->nassign; k++)
        append_word(p, &text, s->w[k]);
    for (size_t k = from; k < to; k++)
        append_word(p, &text, s->w[k]);
    struct invocation inv = {sg.tool, sg.coarse, sg.fine, buf_detach(&text)};
    VEC_PUSH(out->inv, out->ninv, out->capinv, inv);
}

/* Analyze the script held in s->w[from..to), joined by spaces as a shell would. */
static void nested(struct pass *p, const struct seg *s, size_t from, size_t to, int depth,
                   struct analysis *out)
{
    if (depth + 1 >= MAX_DEPTH)
        return;
    if (to - from == 1) {
        size_t ti = s->w[from];
        const char *orig = p->lx.toks[ti].text;
        char *inner = analyze_rec(orig, depth + 1, out);
        if (strcmp(inner, orig) == 0) {
            free(inner);
            set_word(p, ti, NULL);
        } else {
            set_word(p, ti, inner);
        }
        return;
    }
    struct buf joined = BUF_INIT;
    for (size_t k = from; k < to; k++) {
        if (k > from)
            buf_putc(&joined, ' ');
        buf_puts(&joined, p->lx.toks[s->w[k]].text);
    }
    free(analyze_rec(buf_str(&joined), depth + 1, out));
    buf_free(&joined);
}

/* Analyze the commands the tool in argv runs from its options, as in find -exec. */
static void embedded(struct pass *p, const struct seg *s, const char *const *argv, size_t base,
                     size_t argc, int depth, struct analysis *out)
{
    size_t *spans = NULL, n = 0, cap = 0, start, end;
    if (depth + 1 >= MAX_DEPTH)
        return;

    /* An inner script rewrites its words, so argv is read in full before the first one runs. */
    for (size_t at = 1; sig_embedded(argv, argc, at, &start, &end); at = end + 1) {
        VEC_PUSH(spans, n, cap, base + start);
        VEC_PUSH(spans, n, cap, base + end);
    }
    for (size_t k = 0; k + 1 < n; k += 2)
        invocations(p, s, spans[k], spans[k + 1], depth + 1, out);
    free(spans);
}

/* Move the invocation added last to position at. */
static void list_first(struct analysis *out, size_t at)
{
    if (out->ninv <= at + 1)
        return;
    struct invocation last = out->inv[out->ninv - 1];
    memmove(out->inv + at + 1, out->inv + at, (out->ninv - 1 - at) * sizeof last);
    out->inv[at] = last;
}

static void invocations(struct pass *p, const struct seg *s, size_t from, size_t to, int depth,
                        struct analysis *out)
{
    size_t argc = to - from;
    if (argc == 0)
        return;
    const char **argv = xreallocarray(NULL, argc, sizeof *argv);
    for (size_t k = 0; k < argc; k++)
        argv[k] = word(p, s->w[from + k]);

    size_t k = 0;
    for (int guard = 0; k < argc && guard < MAX_UNWRAP; guard++) {
        struct unwrap u;
        sig_unwrap(argv + k, argc - k, &u);
        if (u.self_end) {
            /* Inner scripts go first so the tool's own text carries their redaction. */
            size_t at = out->ninv;
            embedded(p, s, argv + k, from + k, u.self_end, depth, out);
            emit(p, s, from + k, from + k + u.self_end, out);
            list_first(out, at);
        }
        if (u.next == 0 || k + u.next >= argc)
            break;
        if (u.script) {
            nested(p, s, from + k + u.next, from + k + u.script_end, depth, out);
            break;
        }
        k += u.next;
    }
    free(argv);
}

static char *render(const struct pass *p)
{
    struct buf b = BUF_INIT;
    size_t pos = 0;
    for (size_t ti = 0; ti < p->lx.len; ti++) {
        const struct tok *t = &p->lx.toks[ti];
        buf_put(&b, p->src + pos, t->start - pos);
        if (t->kind == TOK_HEREDOC) {
            buf_puts(&b, REDACTED "\n");
        } else if (p->render[ti]) {
            buf_puts(&b, p->render[ti]);
        } else if (t->kind != TOK_COMMENT) {
            buf_put(&b, p->src + t->start, t->end - t->start);
        }
        pos = t->end;
    }
    buf_puts(&b, p->src + pos);
    while (b.len && strchr(" \t\r\n", b.ptr[b.len - 1]))
        b.ptr[--b.len] = '\0';
    return buf_detach(&b);
}

static char *analyze_rec(const char *src, int depth, struct analysis *out)
{
    struct pass p;
    memset(&p, 0, sizeof p);
    p.src = src;
    lex(src, strlen(src), &p.lx);
    p.logical = xcalloc(p.lx.len, sizeof *p.logical);
    p.render = xcalloc(p.lx.len, sizeof *p.render);

    parse(&p);
    redact_words(&p);
    for (size_t k = 0; k < p.nsegs; k++)
        invocations(&p, &p.segs[k], p.segs[k].nassign, p.segs[k].n, depth, out);
    char *result = render(&p);

    for (size_t k = 0; k < p.nsegs; k++)
        free(p.segs[k].w);
    for (size_t ti = 0; ti < p.lx.len; ti++) {
        free(p.logical[ti]);
        free(p.render[ti]);
    }
    free(p.segs);
    free(p.logical);
    free(p.render);
    lex_free(&p.lx);
    return result;
}

static void free_invocations(struct analysis *a)
{
    for (size_t k = 0; k < a->ninv; k++) {
        free(a->inv[k].tool);
        free(a->inv[k].coarse);
        free(a->inv[k].fine);
        free(a->inv[k].text);
    }
    free(a->inv);
    a->inv = NULL;
    a->ninv = a->capinv = 0;
}

void analyze(const char *cmd, struct analysis *out)
{
    memset(out, 0, sizeof *out);
    out->redacted = analyze_rec(cmd, 0, out);
    if (out->dropped) {
        free(out->redacted);
        out->redacted = NULL;
        free_invocations(out);
    }
}

void analysis_free(struct analysis *a)
{
    free(a->redacted);
    free_invocations(a);
    memset(a, 0, sizeof *a);
}
