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
    size_t bytes = n * size;
    p = realloc(p, bytes ? bytes : 1);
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

/* The first error remove_tree met. nftw's callback has no other way to pass it out. */
static int remove_errno;

static int remove_entry(const char *path, const struct stat *st, int flag, struct FTW *ftw)
{
    (void)st;
    (void)flag;
    (void)ftw;
    if (remove(path) != 0 && !remove_errno)
        remove_errno = errno;
    return 0;
}

int remove_tree(const char *path)
{
    struct stat st;
    remove_errno = 0;
    if (nftw(path, remove_entry, 16, FTW_DEPTH | FTW_PHYS) != 0 && !remove_errno && errno != ENOENT)
        remove_errno = errno;
    if (lstat(path, &st) != 0 && errno == ENOENT)
        return 0;
    errno = remove_errno ? remove_errno : ENOTEMPTY;
    return -1;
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

int write_all(int fd, const char *data, size_t len)
{
    for (size_t done = 0; done < len;) {
        ssize_t n = write(fd, data + done, len - done);
        if (n > 0) {
            done += (size_t)n;
        } else if (n == 0) {
            errno = EIO;
            return -1;
        } else if (errno != EINTR) {
            return -1;
        }
    }
    return 0;
}

void path_dir(const char *path, struct buf *out)
{
    const char *slash = strrchr(path, '/');
    if (!slash)
        buf_putc(out, '.');
    else
        buf_put(out, path, slash == path ? 1 : (size_t)(slash - path));
}

/* Flush the directory holding path, so a rename in it survives a crash. Some file systems cannot
   sync a directory, and the rename has happened by then, so this is best effort. */
static void sync_parent(const char *path)
{
    struct buf dir = BUF_INIT;
    path_dir(path, &dir);
    int fd = open(dir.ptr, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        fsync(fd);
        close(fd);
    }
    buf_free(&dir);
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
    int rc = write_all(fd, data, len);
    if (rc == 0)
        rc = fchmod(fd, mode);

    /* The data reaches the disk before the name points at it. */
    if (rc == 0)
        rc = fsync(fd);
    int saved = errno;
    if (close(fd) != 0 && rc == 0) {
        rc = -1;
        saved = errno;
    }
    if (rc == 0 && rename(tmp.ptr, path) != 0) {
        rc = -1;
        saved = errno;
    }
    if (rc == 0) {
        sync_parent(path);
    } else {
        unlink(tmp.ptr);
        errno = saved;
    }
    buf_free(&tmp);
    return rc;
}

int log_error(const char *who, const char *msg)
{
    struct buf path = BUF_INIT, line = BUF_INIT;
    int fd = -1, rc = -1;
    buf_printf(&line, "%lld %s: %s\n", now_ms(), who, msg);
    if (vade_home(&path) == 0) {
        buf_puts(&path, "/errors.log");
        fd = open(path.ptr, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
    }
    if (fd >= 0) {
        rc = write_all(fd, line.ptr, line.len);
        if (close(fd) != 0)
            rc = -1;
    }

    /* stderr is the last place left. A detached worker's goes to /dev/null. */
    if (rc != 0)
        fprintf(stderr, "vade: %s: %s\n", who, msg);
    buf_free(&path);
    buf_free(&line);
    return rc;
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

/*
 * path made absolute against the working directory, when it names an executable
 * file. Symlinks stay as written, so a link a package manager keeps in place,
 * such as /opt/homebrew/bin/vade, outlives the versioned file behind it. "."
 * goes lexically, and ".." after a link climbs from its target, as the kernel's
 * lookup does.
 */
static int resolve(const char *path, struct buf *out)
{
    char cwd[PATH_MAX], target[PATH_MAX];
    struct stat st;
    if (path[0] != '/' && !getcwd(cwd, sizeof cwd))
        return -1;
    struct buf full = BUF_INIT, clean = BUF_INIT;
    buf_printf(&full, "%s/%s", path[0] == '/' ? "" : cwd, path);
    for (const char *p = full.ptr; *p;) {
        p += strspn(p, "/");
        size_t n = strcspn(p, "/");
        if (n == 2 && p[0] == '.' && p[1] == '.') {
            if (clean.len && lstat(clean.ptr, &st) == 0 && S_ISLNK(st.st_mode) &&
                realpath(clean.ptr, target)) {
                buf_reset(&clean);
                buf_puts(&clean, target);
            }
            char *up = clean.len ? strrchr(clean.ptr, '/') : NULL;
            if (up) {
                clean.len = (size_t)(up - clean.ptr);
                *up = '\0';
            }
        } else if (n && !(n == 1 && p[0] == '.')) {
            buf_putc(&clean, '/');
            buf_put(&clean, p, n);
        }
        p += n;
    }
    if (!clean.len)
        buf_putc(&clean, '/');
    /* A directory passes access(X_OK) too, but exec skips it. */
    int rc =
        stat(clean.ptr, &st) == 0 && S_ISREG(st.st_mode) && access(clean.ptr, X_OK) == 0 ? 0 : -1;
    if (rc == 0)
        buf_puts(out, clean.ptr);
    buf_free(&full);
    buf_free(&clean);
    return rc;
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
    if (n == 0) {
        buf_puts(out, text);
        return;
    }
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
