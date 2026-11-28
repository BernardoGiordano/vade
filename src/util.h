#ifndef VADE_UTIL_H
#define VADE_UTIL_H

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/types.h>

#if defined(__GNUC__) || defined(__clang__)
#define VADE_PRINTF(fmt, args) __attribute__((format(printf, fmt, args)))
#else
#define VADE_PRINTF(fmt, args)
#endif

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

/* Growable byte buffer. ptr is NUL-terminated whenever it is non-NULL. */
struct buf {
    char *ptr;
    size_t len;
    size_t cap;
};

#define BUF_INIT {NULL, 0, 0}

void buf_free(struct buf *b);
void buf_reset(struct buf *b);
void buf_put(struct buf *b, const char *s, size_t n);
void buf_puts(struct buf *b, const char *s);
void buf_putc(struct buf *b, char c);
void buf_printf(struct buf *b, const char *fmt, ...) VADE_PRINTF(2, 3);
void buf_vprintf(struct buf *b, const char *fmt, va_list ap) VADE_PRINTF(2, 0);
const char *buf_str(const struct buf *b);
char *buf_detach(struct buf *b);

/* Allocators that abort on exhaustion. */
_Noreturn void die_oom(void);
void *xmalloc(size_t n);
void *xcalloc(size_t n, size_t size);
void *xreallocarray(void *p, size_t n, size_t size);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);

/* Append v to the array arr of length len and capacity cap. */
#define VEC_PUSH(arr, len, cap, v)                                                                 \
    do {                                                                                           \
        if ((len) == (cap)) {                                                                      \
            (cap) = (cap) ? (cap) * 2 : 8;                                                         \
            (arr) = xreallocarray((arr), (cap), sizeof *(arr));                                    \
        }                                                                                          \
        (arr)[(len)++] = (v);                                                                      \
    } while (0)

/* A growable list of owned strings. */
struct strlist {
    char **v;
    size_t n;
    size_t cap;
};

#define STRLIST_INIT {NULL, 0, 0}

void strlist_push(struct strlist *l, const char *s);
/* Push s unless the list already holds it. Returns 1 when it was added. */
int strlist_add(struct strlist *l, const char *s);
int strlist_has(const struct strlist *l, const char *s);
void strlist_free(struct strlist *l);

/* $VADE_HOME, or $HOME/.vade. Returns -1 when neither is set. */
int vade_home(struct buf *out);

/* Create path and any missing parents. Returns 0, or -1 with errno set. */
int mkdir_p(const char *path, mode_t mode);

/*
 * Remove path and all it holds, as far as it can, without following a symbolic
 * link. Returns 0 when nothing is left at path, or -1 with errno from the first
 * failure.
 */
int remove_tree(const char *path);

long long now_ms(void);

/* Read f to EOF. Returns -1 on a read error or when the input exceeds limit bytes. */
int read_all(FILE *f, size_t limit, struct buf *out);

/* Read the file at path. Returns -1 with errno set, or with errno EFBIG past limit bytes. */
int read_file(const char *path, size_t limit, struct buf *out);

/* The directory part of path: "." when it has no slash, "/" for a file at the root. */
void path_dir(const char *path, struct buf *out);

/* Whether a and b name one file. Returns 0 when either cannot be read. */
int same_file(const char *a, const char *b);

/* Write all of data to fd. A write that makes no progress fails with EIO. Returns -1 with errno. */
int write_all(int fd, const char *data, size_t len);

/*
 * Replace path with data through a temporary file, synced before the rename,
 * and the directory synced after it. Returns -1 with errno set.
 */
int write_file(const char *path, const char *data, size_t len);

/* write_file, leaving the file with permissions mode instead of 0644. */
int write_file_mode(const char *path, const char *data, size_t len, mode_t mode);

/*
 * Append "<ms> who: msg" to $VADE_HOME/errors.log. For detached work with no
 * terminal. Returns -1 when the log cannot take it, after saying it on stderr.
 */
int log_error(const char *who, const char *msg);

/* s quoted for a POSIX shell; left bare when it needs no quoting. */
void shell_quote(const char *s, struct buf *out);

/* Copy text to out with every occurrence of name replaced by value. An empty name matches none. */
void buf_replace(const char *text, const char *name, const char *value, struct buf *out);

/* Copy text to out with every occurrence of each of names replaced by value. */
void buf_replace_all(const char *text, const struct strlist *names, const char *value,
                     struct buf *out);

/* s on one line, cut to at most max bytes on a UTF-8 boundary with "..." after the cut. */
void one_line(const char *s, size_t max, struct buf *out);

/*
 * Absolute path of this program from argv[0], searching PATH for a bare name; argv0 if not
 * found. Symlinks stay unresolved, so the path survives a package manager's upgrade.
 */
void self_path(const char *argv0, struct buf *out);

#endif
