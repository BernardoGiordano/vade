#ifndef VADE_UTIL_H
#define VADE_UTIL_H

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

/* $VADE_HOME, or $HOME/.vade. Returns -1 when neither is set. */
int vade_home(struct buf *out);

/* Create path and any missing parents. Returns 0, or -1 with errno set. */
int mkdir_p(const char *path, mode_t mode);

long long now_ms(void);

/* Read f to EOF. Returns -1 on a read error or when the input exceeds limit bytes. */
int read_all(FILE *f, size_t limit, struct buf *out);

#endif
