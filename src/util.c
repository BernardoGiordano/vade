#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

_Noreturn void die_oom(void)
{
    fputs("vade: out of memory\n", stderr);
    abort();
}

void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p)
        die_oom();
    return p;
}

void *xcalloc(size_t n, size_t size)
{
    void *p = calloc(n ? n : 1, size ? size : 1);
    if (!p)
        die_oom();
    return p;
}

void *xreallocarray(void *p, size_t n, size_t size)
{
    if (size && n > SIZE_MAX / size)
        die_oom();
    p = realloc(p, n * size ? n * size : 1);
    if (!p)
        die_oom();
    return p;
}

char *xstrdup(const char *s)
{
    return xstrndup(s, strlen(s));
}

char *xstrndup(const char *s, size_t n)
{
    char *p = xmalloc(n + 1);
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

static void buf_reserve(struct buf *b, size_t extra)
{
    if (extra > SIZE_MAX - b->len - 1)
        die_oom();
    size_t need = b->len + extra + 1;
    if (b->ptr && need <= b->cap)
        return;
    size_t cap = b->cap ? b->cap : 32;
    while (cap < need)
        cap = cap > SIZE_MAX / 2 ? need : cap * 2;
    b->ptr = xreallocarray(b->ptr, cap, 1);
    b->cap = cap;
}

void buf_free(struct buf *b)
{
    free(b->ptr);
    b->ptr = NULL;
    b->len = b->cap = 0;
}

void buf_reset(struct buf *b)
{
    b->len = 0;
    if (b->ptr)
        b->ptr[0] = '\0';
}

void buf_put(struct buf *b, const char *s, size_t n)
{
    buf_reserve(b, n);
    if (n)
        memcpy(b->ptr + b->len, s, n);
    b->len += n;
    b->ptr[b->len] = '\0';
}

void buf_puts(struct buf *b, const char *s)
{
    buf_put(b, s, strlen(s));
}

void buf_putc(struct buf *b, char c)
{
    buf_put(b, &c, 1);
}

void buf_vprintf(struct buf *b, const char *fmt, va_list ap)
{
    va_list again;
    va_copy(again, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    if (n >= 0) {
        buf_reserve(b, (size_t)n);
        vsnprintf(b->ptr + b->len, (size_t)n + 1, fmt, again);
        b->len += (size_t)n;
    }
    va_end(again);
}

void buf_printf(struct buf *b, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    buf_vprintf(b, fmt, ap);
    va_end(ap);
}

const char *buf_str(const struct buf *b)
{
    return b->ptr ? b->ptr : "";
}

char *buf_detach(struct buf *b)
{
    char *p = b->ptr ? b->ptr : xstrdup("");
    b->ptr = NULL;
    b->len = b->cap = 0;
    return p;
}

void strlist_push(struct strlist *l, const char *s)
{
    char *copy = xstrdup(s);
    VEC_PUSH(l->v, l->n, l->cap, copy);
}

int strlist_add(struct strlist *l, const char *s)
{
    if (strlist_has(l, s))
        return 0;
    strlist_push(l, s);
    return 1;
}

int strlist_has(const struct strlist *l, const char *s)
{
    for (size_t k = 0; k < l->n; k++)
        if (strcmp(l->v[k], s) == 0)
            return 1;
    return 0;
}

void strlist_free(struct strlist *l)
{
    for (size_t k = 0; k < l->n; k++)
        free(l->v[k]);
    free(l->v);
    l->v = NULL;
    l->n = l->cap = 0;
}

int vade_home(struct buf *out)
{
    const char *home = getenv("VADE_HOME");
    if (home && *home) {
        buf_puts(out, home);
        return 0;
    }
    home = getenv("HOME");
    if (!home || !*home)
        return -1;
    buf_puts(out, home);
    buf_puts(out, "/.vade");
    return 0;
}

int mkdir_p(const char *path, mode_t mode)
{
    char *p = xstrdup(path);
    int rc = 0;
    for (char *s = p + 1; rc == 0; s++) {
        if (*s != '/' && *s != '\0')
            continue;
        char saved = *s;
        *s = '\0';
        if (mkdir(p, mode) != 0 && errno != EEXIST)
            rc = -1;
        *s = saved;
        if (saved == '\0')
            break;
    }
    free(p);
    return rc;
}

static int remove_entry(const char *path, const struct stat *st, int flag, struct FTW *ftw)
{
    (void)st;
    (void)flag;
    (void)ftw;
    remove(path);
    return 0;
}

void remove_tree(const char *path)
{
    nftw(path, remove_entry, 16, FTW_DEPTH | FTW_PHYS);
}

long long now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (long long)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

int read_all(FILE *f, size_t limit, struct buf *out)
{
    char chunk[4096];
    for (;;) {
        size_t n = fread(chunk, 1, sizeof chunk, f);
        if (out->len + n > limit)
            return -1;
        buf_put(out, chunk, n);

        /* A short read means end of file or an error; reading on would be undefined. */
        if (n < sizeof chunk)
            break;
    }
    if (!out->ptr)
        buf_put(out, "", 0);
    return ferror(f) ? -1 : 0;
}

int read_file(const char *path, size_t limit, struct buf *out)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    int rc = read_all(f, limit, out);
    int saved = ferror(f) ? EIO : EFBIG;
    fclose(f);
    if (rc != 0)
        errno = saved;
    return rc;
}

int same_file(const char *a, const char *b)
{
    struct stat sa, sb;
    return stat(a, &sa) == 0 && stat(b, &sb) == 0 && sa.st_dev == sb.st_dev &&
           sa.st_ino == sb.st_ino;
}

int write_file(const char *path, const char *data, size_t len)
{
    return write_file_mode(path, data, len, 0644);
}

int write_file_mode(const char *path, const char *data, size_t len, mode_t mode)
{
    struct buf tmp = BUF_INIT;
    buf_printf(&tmp, "%s.tmp-XXXXXX", path);
    int fd = mkstemp(tmp.ptr);
    if (fd < 0) {
        buf_free(&tmp);
        return -1;
    }
    int rc = 0;
    for (size_t done = 0; done < len && rc == 0;) {
        ssize_t n = write(fd, data + done, len - done);
        if (n > 0)
            done += (size_t)n;
        else if (n < 0 && errno != EINTR)
            rc = -1;
    }
    if (rc == 0)
        rc = fchmod(fd, mode);
    int saved = errno;
    if (close(fd) != 0 && rc == 0) {
        rc = -1;
        saved = errno;
    }
    if (rc == 0 && rename(tmp.ptr, path) != 0) {
        rc = -1;
        saved = errno;
    }
    if (rc != 0) {
        unlink(tmp.ptr);
        errno = saved;
    }
    buf_free(&tmp);
    return rc;
}

void log_error(const char *who, const char *msg)
{
    struct buf path = BUF_INIT, line = BUF_INIT;
    if (vade_home(&path) == 0) {
        buf_puts(&path, "/errors.log");
        int fd = open(path.ptr, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
        if (fd >= 0) {
            buf_printf(&line, "%lld %s: %s\n", now_ms(), who, msg);
            ssize_t w = write(fd, line.ptr, line.len);
            (void)w;
            close(fd);
        }
    }
    buf_free(&path);
    buf_free(&line);
}

void shell_quote(const char *s, struct buf *out)
{
    size_t safe =
        strspn(s, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789@%+=:,./_-");
    if (*s && !s[safe]) {
        buf_puts(out, s);
        return;
    }
    buf_putc(out, '\'');
    for (; *s; s++) {
        if (*s == '\'')
            buf_puts(out, "'\\''");
        else
            buf_putc(out, *s);
    }
    buf_putc(out, '\'');
}

static int resolve(const char *path, struct buf *out)
{
    char resolved[PATH_MAX];
    if (access(path, X_OK) != 0 || !realpath(path, resolved))
        return -1;
    buf_puts(out, resolved);
    return 0;
}

void self_path(const char *argv0, struct buf *out)
{
    if (strchr(argv0, '/')) {
        if (resolve(argv0, out) != 0)
            buf_puts(out, argv0);
        return;
    }
    const char *path = getenv("PATH");
    struct buf cand = BUF_INIT;
    for (const char *p = path ? path : ""; *p;) {
        size_t n = strcspn(p, ":");
        buf_reset(&cand);
        buf_printf(&cand, "%.*s/%s", (int)n, n ? p : ".", argv0);
        if (resolve(cand.ptr, out) == 0) {
            buf_free(&cand);
            return;
        }
        p += n + (p[n] == ':');
    }
    buf_free(&cand);
    buf_puts(out, argv0);
}

void buf_replace(const char *text, const char *name, const char *value, struct buf *out)
{
    size_t n = strlen(name);
    for (const char *p = text; *p;) {
        const char *at = strstr(p, name);
        if (!at) {
            buf_puts(out, p);
            break;
        }
        buf_put(out, p, (size_t)(at - p));
        buf_puts(out, value);
        p = at + n;
    }
}

void buf_replace_all(const char *text, const struct strlist *names, const char *value,
                     struct buf *out)
{
    struct buf cur = BUF_INIT, next = BUF_INIT;
    buf_puts(&cur, text);
    for (size_t k = 0; k < names->n; k++) {
        buf_reset(&next);
        buf_put(&next, "", 0);
        buf_replace(cur.ptr, names->v[k], value, &next);
        struct buf t = cur;
        cur = next;
        next = t;
    }
    buf_put(out, cur.ptr, cur.len);
    buf_free(&cur);
    buf_free(&next);
}

void one_line(const char *s, size_t max, struct buf *out)
{
    size_t n = strlen(s);
    if (n > max) {
        n = max;
        while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80)
            n--;
    }
    for (size_t k = 0; k < n; k++)
        buf_putc(out, strchr("\n\r\t", s[k]) ? ' ' : s[k]);
    if (n < strlen(s))
        buf_puts(out, "...");
}
