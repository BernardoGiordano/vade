#include "term.h"

#include "proc.h"

#include <ctype.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#define C_RESET "\033[0m"
#define C_BOLD  "\033[1m"
#define C_DIM   "\033[2m"
#define C_HEAD  "\033[1;34m"
#define C_CODE  "\033[36m"

/* Narrower than this, wrapping and cutting do more harm than good. */
#define TERM_MIN_WIDTH 20

/* Prose reads worse past this, however wide the terminal is. */
#define TERM_TEXT_WIDTH 80

static const char *const tone_colors[] = {"", "\033[32m", "\033[33m", "\033[31m"};

void term_open(struct term *t, FILE *f)
{
    memset(t, 0, sizeof *t);
    t->f = f;
    int fd = fileno(f);
    t->tty = fd >= 0 && isatty(fd);
    if (!t->tty)
        return;
    const char *nc = getenv("NO_COLOR"), *term = getenv("TERM");
    t->color = !(nc && *nc) && !(term && strcmp(term, "dumb") == 0);
    struct winsize ws;
    if (ioctl(fd, TIOCGWINSZ, &ws) == 0) {
        t->width = ws.ws_col;
        t->height = ws.ws_row;
    }
    const char *cols = getenv("COLUMNS");
    if (!t->width && cols)
        t->width = atoi(cols);
    const char *home = getenv("HOME");
    t->home = home && home[0] == '/' && home[1] ? home : NULL;
}

/* Text ------------------------------------------------------------------- */

/* Columns s takes on screen: UTF-8 characters, not counting ANSI escapes. */
static int visible(const char *s, size_t n)
{
    int w = 0;
    for (size_t k = 0; k < n; k++) {
        if (s[k] == '\033' && k + 1 < n && s[k + 1] == '[') {
            while (k < n && s[k] != 'm')
                k++;
            continue;
        }
        w += ((unsigned char)s[k] & 0xC0) != 0x80;
    }
    return w;
}

static size_t home_len(const struct term *t)
{
    size_t n = t->tty && t->home ? strlen(t->home) : 0;
    while (n > 1 && t->home[n - 1] == '/')
        n--;
    return n > 1 ? n : 0;
}

/* Append s with $HOME at the start of a path shown as ~. */
static void put_text(const struct term *t, const char *s, struct buf *out)
{
    size_t hn = home_len(t);
    for (const char *p = s; *p;) {
        int start = p == s || strchr(" \t('\"=", p[-1]);
        if (hn && start && strncmp(p, t->home, hn) == 0 && strchr("/ \t)'\",;:", p[hn])) {
            buf_putc(out, '~');
            p += hn;
        } else {
            buf_putc(out, *p++);
        }
    }
}

static void put_styled(const struct term *t, const char *style, const char *s, struct buf *out)
{
    if (t->color && *style)
        buf_puts(out, style);
    put_text(t, s, out);
    if (t->color && *style)
        buf_puts(out, C_RESET);
}

/* Drop trailing whitespace, then end with one newline, and write. */
static void finish(struct term *t, struct buf *line)
{
    while (line->len && strchr(" \t\r\n", line->ptr[line->len - 1]))
        line->ptr[--line->len] = '\0';
    buf_putc(line, '\n');
    fputs(line->ptr, t->f);
    buf_free(line);
}

void term_say(struct term *t, const char *fmt, ...)
{
    struct buf msg = BUF_INIT, line = BUF_INIT;
    va_list ap;
    va_start(ap, fmt);
    buf_vprintf(&msg, fmt, ap);
    va_end(ap);
    put_styled(t, C_BOLD, "vade:", &line);
    buf_putc(&line, ' ');
    put_text(t, buf_str(&msg), &line);
    finish(t, &line);
    buf_free(&msg);
}

void term_line(struct term *t, const char *fmt, ...)
{
    struct buf msg = BUF_INIT, line = BUF_INIT;
    va_list ap;
    va_start(ap, fmt);
    buf_vprintf(&msg, fmt, ap);
    va_end(ap);
    put_text(t, buf_str(&msg), &line);
    finish(t, &line);
    buf_free(&msg);
}

void term_status(struct term *t, enum term_tone tone, int width, const char *word, const char *fmt,
                 ...)
{
    struct buf msg = BUF_INIT, line = BUF_INIT;
    va_list ap;
    va_start(ap, fmt);
    buf_vprintf(&msg, fmt, ap);
    va_end(ap);
    put_styled(t, tone_colors[tone], word, &line);
    for (int k = visible(word, strlen(word)); k < width; k++)
        buf_putc(&line, ' ');
    buf_puts(&line, "  ");
    put_text(t, buf_str(&msg), &line);
    finish(t, &line);
    buf_free(&msg);
}

void term_detail(struct term *t, int indent, const char *fmt, ...)
{
    struct buf msg = BUF_INIT, line = BUF_INIT;
    va_list ap;
    va_start(ap, fmt);
    buf_vprintf(&msg, fmt, ap);
    va_end(ap);
    for (int k = 0; k < indent; k++)
        buf_putc(&line, ' ');
    put_styled(t, C_DIM, buf_str(&msg), &line);
    finish(t, &line);
    buf_free(&msg);
}

void term_hint(struct term *t, const char *command, const char *what)
{
    if (!t->tty)
        return;
    struct buf line = BUF_INIT;
    buf_puts(&line, "  ");
    put_styled(t, C_CODE, command, &line);
    buf_puts(&line, "  ");
    put_styled(t, C_DIM, what, &line);
    finish(t, &line);
}

void term_raw(struct term *t, const char *text)
{
    fputs(text, t->f);
}

void term_ask(struct term *t, const char *prompt)
{
    struct buf line = BUF_INIT;
    put_styled(t, C_DIM, prompt, &line);
    fputs(buf_str(&line), t->f);
    fflush(t->f);
    buf_free(&line);
}

int term_pick(struct term *t, FILE *in, size_t n)
{
    char prompt[64], line[64];
    snprintf(prompt, sizeof prompt, "Pick one [1-%zu]: ", n);
    term_ask(t, prompt);
    if (!fgets(line, sizeof line, in)) {
        fputc('\n', t->f);
        return -1;
    }
    char *end;
    long k = strtol(line, &end, 10);
    end += strspn(end, " \t\r\n");
    return end == line || *end || k < 1 || (size_t)k > n ? -1 : (int)(k - 1);
}

int term_key(struct term *t, FILE *in, const char *prompt, const char *keys)
{
    char line[64];
    term_ask(t, prompt);
    /* A terminal echoes the answer and its newline; a file or a pipe does not. */
    int got = fgets(line, sizeof line, in) != NULL;
    if (!got || !isatty(fileno(in)))
        fputc('\n', t->f);
    if (!got)
        return 0;
    const char *w = line + strspn(line, " \t");
    int key = tolower((unsigned char)*w);
    return key && strchr(keys, key) ? key : 0;
}

int term_confirm(struct term *t, FILE *in, const char *question)
{
    struct buf prompt = BUF_INIT;
    char line[64];
    buf_printf(&prompt, "%s [y/N] ", question);
    term_ask(t, prompt.ptr);
    buf_free(&prompt);
    /* A terminal echoes the answer and its newline; a file or a pipe does not. */
    int got = fgets(line, sizeof line, in) != NULL;
    if (!got || !isatty(fileno(in)))
        fputc('\n', t->f);
    if (!got)
        return 0;
    const char *w = line + strspn(line, " \t");
    size_t n = strcspn(w, " \t\r\n");
    if (w[n + strspn(w + n, " \t\r\n")] != '\0')
        return 0;
    return (n == 1 && (w[0] == 'y' || w[0] == 'Y')) || (n == 3 && strncasecmp(w, "yes", 3) == 0);
}

/* The terminal term_secret turned echo off on, and how it was, for a signal to put back. */
static volatile sig_atomic_t secret_fd = -1;
static struct termios secret_was;

static void secret_restore(int sig)
{
    tcsetattr((int)secret_fd, TCSAFLUSH, &secret_was);
    signal(sig, SIG_DFL);
    raise(sig);
}

int term_secret(struct term *t, FILE *in, const char *prompt, struct buf *out)
{
    static const int sigs[] = {SIGINT, SIGQUIT, SIGTERM, SIGHUP};
    struct sigaction restore, was[ARRAY_LEN(sigs)];
    struct termios quiet;
    char line[4096];
    int fd = fileno(in);
    if (!isatty(fd) || tcgetattr(fd, &secret_was) != 0)
        return 1;

    /* A signal that ends vade turns echo back on first. One already ignored or caught is left. */
    memset(&restore, 0, sizeof restore);
    restore.sa_handler = secret_restore;
    secret_fd = fd;
    for (size_t k = 0; k < ARRAY_LEN(sigs); k++) {
        sigaction(sigs[k], NULL, &was[k]);
        if (was[k].sa_handler == SIG_DFL)
            sigaction(sigs[k], &restore, NULL);
    }
    quiet = secret_was;
    quiet.c_lflag &= ~(tcflag_t)ECHO;
    term_ask(t, prompt);
    tcsetattr(fd, TCSAFLUSH, &quiet);
    if (fgets(line, sizeof line, in))
        buf_puts(out, line);
    tcsetattr(fd, TCSAFLUSH, &secret_was);
    for (size_t k = 0; k < ARRAY_LEN(sigs); k++)
        sigaction(sigs[k], &was[k], NULL);
    secret_fd = -1;

    /* The answer's newline was not echoed either. */
    fputc('\n', t->f);
    return 0;
}

/* Markdown ----------------------------------------------------------------- */

static int is_fence(const char *s, size_t n)
{
    size_t lead = 0;
    while (lead < n && s[lead] == ' ')
        lead++;
    return n - lead >= 3 && strncmp(s + lead, "```", 3) == 0;
}

/* Heading level of a line, 0 when it is none. */
static int heading(const char *s, size_t n)
{
    size_t k = 0;
    while (k < n && k < 6 && s[k] == '#')
        k++;
    return k > 0 && k < n && s[k] == ' ' ? (int)k : 0;
}

/* Columns a quoted line's text starts at, past "> ", or 0 when s opens none. */
static size_t quote_hang(const char *s, size_t n)
{
    return n > 2 && s[0] == '>' && s[1] == ' ' ? 2 : 0;
}

/* Columns a list item's text starts at, past "- " or "1. ", or 0 when s opens none. */
static size_t item_hang(const char *s, size_t n)
{
    size_t k = 0;
    while (k < n && s[k] == ' ')
        k++;
    if (k + 1 < n && strchr("-*", s[k]) && s[k + 1] == ' ')
        return k + 2;
    size_t d = k;
    while (d < n && s[d] >= '0' && s[d] <= '9')
        d++;
    return d > k && d + 1 < n && s[d] == '.' && s[d + 1] == ' ' ? d + 2 : 0;
}

/* Whether a closing marker of length m follows position k. */
static int closes(const char *s, size_t n, size_t k, const char *marker, size_t m)
{
    for (size_t j = k; j + m <= n; j++)
        if (memcmp(s + j, marker, m) == 0)
            return 1;
    return 0;
}

/*
 * Code spans and bold as styles, their markers dropped. An unclosed marker
 * stays. base is the style the line already carries, put back after a span
 * ends, since ending one resets the whole line.
 */
static void put_inline(const char *base, const char *s, size_t n, struct buf *out)
{
    int code = 0, bold = 0;
    for (size_t k = 0; k < n; k++) {
        if (s[k] == '`' && (code || closes(s, n, k + 1, "`", 1))) {
            code = !code;
            buf_puts(out, code ? C_CODE : C_RESET);
            if (!code) {
                buf_puts(out, base);
                if (bold)
                    buf_puts(out, C_BOLD);
            }
        } else if (!code && s[k] == '*' && k + 1 < n && s[k + 1] == '*' &&
                   (bold || closes(s, n, k + 2, "**", 2))) {
            bold = !bold;
            buf_puts(out, bold ? C_BOLD : C_RESET);
            if (!bold)
                buf_puts(out, base);
            k++;
        } else {
            buf_putc(out, s[k]);
        }
    }
    if (code || bold)
        buf_puts(out, C_RESET);
}

/* Append line, wrapped at spaces to width, with hang spaces before each continuation. */
static void wrap(const char *line, int width, size_t hang, struct buf *out)
{
    size_t n = strlen(line);
    if (width < TERM_MIN_WIDTH || visible(line, n) <= width) {
        buf_puts(out, line);
        buf_putc(out, '\n');
        return;
    }
    size_t lead = strspn(line, " ");
    int col = (int)lead, start = col;
    buf_put(out, line, lead);
    for (const char *p = line + lead; *p;) {
        size_t wn = strcspn(p, " ");
        int w = visible(p, wn);
        if (col > start && col + 1 + w > width) {
            buf_putc(out, '\n');
            for (size_t k = 0; k < hang; k++)
                buf_putc(out, ' ');
            col = start = (int)hang;
        } else if (col > start) {
            buf_putc(out, ' ');
            col++;
        }
        buf_put(out, p, wn);
        col += w;
        p += wn;
        p += strspn(p, " ");
    }
    buf_putc(out, '\n');
}

static void render(const struct term *t, const char *md, struct buf *out)
{
    struct buf line = BUF_INIT;
    int fence = 0, blank = 1, head = 0;
    int width = t->width > TERM_TEXT_WIDTH ? TERM_TEXT_WIDTH : t->width;
    for (const char *p = md; *p;) {
        size_t n = strcspn(p, "\n");
        const char *s = p;
        p += n + (p[n] == '\n');
        if (n && s[n - 1] == '\r')
            n--;
        buf_reset(&line);
        if (!t->color) {
            buf_put(&line, s, n);
            wrap(buf_str(&line), fence || is_fence(s, n) ? 0 : width, item_hang(s, n), out);
            fence ^= is_fence(s, n);
            continue;
        }
        if (is_fence(s, n)) {
            fence = !fence;
            continue;
        }
        if (n == 0 && !fence) {
            if (!blank)
                buf_putc(out, '\n');
            blank = 1;
            head = 0;
            continue;
        }
        blank = 0;
        int level = fence ? 0 : heading(s, n);
        size_t quote = fence ? 0 : quote_hang(s, n);

        /* A heading stands over a blank line, whether the Markdown left one or not. */
        if (head)
            buf_putc(out, '\n');
        head = level > 0;
        if (fence) {
            buf_printf(out, "  %s%.*s%s\n", C_CODE, (int)n, s, C_RESET);
        } else if (level) {
            buf_printf(out, "%s%.*s%s\n", level == 1 ? C_HEAD : C_BOLD, (int)(n - level - 1),
                       s + level + 1, C_RESET);
        } else if (quote) {
            buf_puts(&line, C_DIM);
            put_inline(C_DIM, s + quote, n - quote, &line);
            buf_puts(&line, C_RESET);
            wrap(buf_str(&line), width, 0, out);
        } else {
            put_inline("", s, n, &line);
            wrap(buf_str(&line), width, item_hang(s, n), out);
        }
    }
    buf_free(&line);
}

/* Show text through $PAGER, less by default. Returns -1 when the pager could not run or a signal
   ended it, so the text still needs printing. */
static int page(struct term *t, const char *text)
{
    const char *pager = getenv("PAGER");
    if (!pager)
        pager = "less";
    if (!*pager)
        return -1;
    const char *const argv[] = {"/bin/sh", "-c", pager, NULL};
    struct buf err = BUF_INIT;
    int status = -1;

    /* less quits at once on a text that fits, and shows its colors. */
    int set_less = !getenv("LESS");
    if (set_less)
        setenv("LESS", "FRX", 1);
    fflush(t->f);
    int rc = proc_attach_input(argv, text, fileno(t->f), &status, &err);
    if (set_less)
        unsetenv("LESS");
    buf_free(&err);
    return rc == 0 && status != 127 && status < 128 ? 0 : -1;
}

void term_markdown(struct term *t, const char *md)
{
    size_t n = strlen(md);
    if (!t->tty) {
        fputs(md, t->f);
        if (n && md[n - 1] != '\n')
            fputc('\n', t->f);
        return;
    }

    /* A block stands apart from the prompt above it and from whatever comes next. */
    struct buf out = BUF_INIT;
    buf_putc(&out, '\n');
    render(t, md, &out);
    while (out.len > 1 && out.ptr[out.len - 1] == '\n' && out.ptr[out.len - 2] == '\n')
        out.ptr[--out.len] = '\0';
    if (out.len > 1) {
        buf_putc(&out, '\n');
        int lines = -2; /* the blank lines around the block are no reason to page it */
        for (const char *p = buf_str(&out); *p; p++)
            lines += *p == '\n';
        if (!(t->height > 0 && lines >= t->height && page(t, buf_str(&out)) == 0))
            fputs(buf_str(&out), t->f);
    }
    buf_free(&out);
}

/* Tables ------------------------------------------------------------------- */

void term_table_init(struct term_table *tb, size_t cols)
{
    memset(tb, 0, sizeof *tb);
    tb->cols = cols < 1 ? 1 : cols > TERM_COLS ? TERM_COLS : cols;
}

void term_table_add(struct term_table *tb, const char *const *row)
{
    for (size_t c = 0; c < tb->cols; c++)
        strlist_push(&tb->cells, row[c] ? row[c] : "");
}

void term_table_title(struct term_table *tb, const char *title)
{
    VEC_PUSH(tb->titles, tb->ntitles, tb->captitles, tb->cells.n / tb->cols);
    strlist_push(&tb->cells, title);
    for (size_t c = 1; c < tb->cols; c++)
        strlist_push(&tb->cells, "");
}

static int is_title(const struct term_table *tb, size_t row)
{
    for (size_t k = 0; k < tb->ntitles; k++)
        if (tb->titles[k] == row)
            return 1;
    return 0;
}

/* Append the first characters of s that fit in w columns, with "..." when it is cut. */
static void cut(const char *s, int w, struct buf *out)
{
    size_t n = strlen(s);
    if (visible(s, n) <= w) {
        buf_puts(out, s);
        return;
    }
    int col = 0;
    size_t k = 0;
    while (k < n && col < w - 3) {
        k++;
        while (k < n && ((unsigned char)s[k] & 0xC0) == 0x80)
            k++;
        col++;
    }
    buf_put(out, s, k);
    buf_puts(out, "...");
}

void term_table_print(struct term *t, const struct term_table *tb)
{
    size_t rows = tb->cells.n / tb->cols;
    int w[TERM_COLS] = {0};
    for (size_t r = 0; r < rows; r++)
        for (size_t c = 0; c + 1 < tb->cols && !is_title(tb, r); c++) {
            const char *cell = tb->cells.v[r * tb->cols + c];
            int cw = visible(cell, strlen(cell));
            if (cw > w[c])
                w[c] = tb->cap[c] && cw > tb->cap[c] ? tb->cap[c] : cw;
        }
    struct buf line = BUF_INIT;
    for (size_t r = 0; r < rows; r++) {
        int head = tb->head && r == 0, col = tb->indent;
        buf_reset(&line);
        if (is_title(tb, r)) {
            if (r > 0)
                buf_putc(&line, '\n');
            put_styled(t, C_BOLD, tb->cells.v[r * tb->cols], &line);
            buf_putc(&line, '\n');
            fputs(line.ptr, t->f);
            continue;
        }
        if (t->color && head)
            buf_puts(&line, C_DIM);
        for (int k = 0; k < tb->indent; k++)
            buf_putc(&line, ' ');
        for (size_t c = 0; c < tb->cols; c++) {
            const char *cell = tb->cells.v[r * tb->cols + c];
            int cw = visible(cell, strlen(cell)), pad = w[c] > cw ? w[c] - cw : 0;
            if (c + 1 == tb->cols) {
                int room = t->width - col;
                if (t->tty && t->width && room >= TERM_MIN_WIDTH / 2)
                    cut(cell, room, &line);
                else
                    buf_puts(&line, cell);
                break;
            }
            if (tb->right & (1u << c))
                buf_printf(&line, "%*s%s  ", pad, "", cell);
            else
                buf_printf(&line, "%s%*s  ", cell, pad, "");
            col += cw + pad + 2;
        }
        while (line.len && line.ptr[line.len - 1] == ' ')
            line.ptr[--line.len] = '\0';
        if (t->color && head)
            buf_puts(&line, C_RESET);
        buf_putc(&line, '\n');
        fputs(line.ptr, t->f);
    }
    buf_free(&line);
}

void term_table_free(struct term_table *tb)
{
    strlist_free(&tb->cells);
    free(tb->titles);
}
