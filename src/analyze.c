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
    size_t herestring; /* token index of a <<< word, or 0 */
    int piped;         /* stdin comes from the segment before, through a pipe */
};

struct pass {
    const char *src;
    struct lexed lx;
    struct seg *segs;
    size_t nsegs;
    size_t capsegs;
    char **logical;         /* per token: redacted text, or NULL when unchanged */
    char **render;          /* per token: replacement for the raw span, or NULL to keep it */
    struct strlist defined; /* functions the script defines, which no invocation names */
};

/* Reserved words that open or close a compound command around a simple one. */
static const char *const skip_words[] = {"!",  "do",   "done",  "elif",  "else", "esac", "fi",
                                         "if", "then", "until", "while", "{",    "}"};

/* Reserved words whose header up to the next separator is not a command. */
static const char *const skip_headers[] = {"case", "for", "select"};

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

static int ends_with(const char *s, const char *suffix)
{
    size_t n = strlen(s), m = strlen(suffix);
    return n >= m && strcmp(s + n - m, suffix) == 0;
}

/* Whether token i opens the () of a function definition whose name is cur's one word. */
static int defines(const struct pass *p, const struct seg *cur, size_t i)
{
    const struct tok *t = &p->lx.toks[i];
    return cur->n == 1 && cur->nassign == 0 && !p->lx.toks[cur->w[0]].quoted &&
           strcmp(t->text, "(") == 0 && i + 1 < p->lx.len && p->lx.toks[i + 1].kind == TOK_SEP &&
           strcmp(p->lx.toks[i + 1].text, ")") == 0;
}

static void parse(struct pass *p)
{
    struct seg cur = {0};
    int skip = 0, name = 0;
    for (size_t i = 0; i < p->lx.len; i++) {
        const struct tok *t = &p->lx.toks[i];
        if (t->kind == TOK_SEP) {
            if (defines(p, &cur, i)) {
                strlist_add(&p->defined, p->lx.toks[cur.w[0]].text);
                cur.n = 0;
            }
            seg_finish(p, &cur);
            cur.piped = strcmp(t->text, "|") == 0 || strcmp(t->text, "|&") == 0;
            skip = name = 0;
            continue;
        }
        if (t->kind == TOK_REDIR) {
            if (i + 1 < p->lx.len && p->lx.toks[i + 1].kind == TOK_WORD) {
                if (ends_with(t->text, "<<<"))
                    cur.herestring = i + 1;
                i++;
            }
            continue;
        }
        if (t->kind != TOK_WORD || skip)
            continue;
        if (name) {
            strlist_add(&p->defined, t->text);
            name = 0;
            continue;
        }
        if (cur.n == cur.nassign) {
            if (!t->quoted && strcmp(t->text, "function") == 0) {
                name = 1;
                continue;
            }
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

/* Redact the tokens ti[0..n) as the words of one command. */
static void redact_run(struct pass *p, const size_t *ti, size_t n, unsigned char *done)
{
    const char **w = xreallocarray(NULL, n, sizeof *w);
    char **out = xreallocarray(NULL, n, sizeof *out);
    for (size_t k = 0; k < n; k++)
        w[k] = p->lx.toks[ti[k]].text;
    redact_command(w, n, out);
    for (size_t k = 0; k < n; k++) {
        set_word(p, ti[k], out[k]);
        done[ti[k]] = 1;
    }
    free(w);
    free(out);
}

/* The words of s's argv. */
static const char **seg_argv(const struct pass *p, const struct seg *s)
{
    size_t n = s->n - s->nassign;
    const char **w = xreallocarray(NULL, n ? n : 1, sizeof *w);
    for (size_t k = 0; k < n; k++)
        w[k] = p->lx.toks[s->w[s->nassign + k]].text;
    return w;
}

/* What a segment feeds a command that reads a secret on stdin: echo's words, a here-string. */
static void redact_stdin(struct pass *p, unsigned char *done)
{
    for (size_t k = 0; k < p->nsegs; k++) {
        const struct seg *s = &p->segs[k];
        const char **w = seg_argv(p, s);
        if (redact_reads_secret(w, s->n - s->nassign)) {
            if (s->herestring) {
                /* A here-string is what echo would write. */
                const char *echo[] = {"echo", p->lx.toks[s->herestring].text};
                char *out[2];
                redact_piped(echo, 2, out);
                set_word(p, s->herestring, out[1]);
                done[s->herestring] = 1;
            }
            if (s->piped && k > 0) {
                const struct seg *from = &p->segs[k - 1];
                size_t n = from->n - from->nassign;
                const char **fw = seg_argv(p, from);
                char **out = xreallocarray(NULL, n ? n : 1, sizeof *out);
                redact_piped(fw, n, out);
                for (size_t m = 0; m < n; m++)
                    if (out[m])
                        set_word(p, from->w[from->nassign + m], out[m]);
                free(fw);
                free(out);
            }
        }
        free(w);
    }
}

static void redact_words(struct pass *p)
{
    unsigned char *done = xcalloc(p->lx.len, 1);
    for (size_t k = 0; k < p->nsegs; k++) {
        const struct seg *s = &p->segs[k];
        for (size_t m = 0; m < s->nassign; m++)
            redact_run(p, &s->w[m], 1, done);
        if (s->n > s->nassign)
            redact_run(p, s->w + s->nassign, s->n - s->nassign, done);
    }
    redact_stdin(p, done);

    /* Redirection targets and heredoc delimiters belong to no simple command. */
    for (size_t ti = 0; ti < p->lx.len; ti++)
        if (p->lx.toks[ti].kind == TOK_WORD && !done[ti])
            redact_run(p, &ti, 1, done);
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

    /*
     * A tool named by an expansion such as $EDITOR is unknown until run time,
     * and a function the script defines is no program.
     */
    if (sg.tool[0] == '\0' || p->lx.toks[s->w[from]].expands ||
        strlist_has(&p->defined, p->lx.toks[s->w[from]].text)) {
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
    strlist_free(&p.defined);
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
