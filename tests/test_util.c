#include "test.h"

#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>

static void test_buf(void)
{
    struct buf b = BUF_INIT;
    CHECK_STR(buf_str(&b), "");
    buf_puts(&b, "git");
    buf_putc(&b, ':');
    buf_put(&b, "merge-xyz", 5);
    buf_printf(&b, ":%s,%d", "--no-ff", 42);
    CHECK_STR(buf_str(&b), "git:merge:--no-ff,42");
    CHECK_INT(b.len, 20);
    buf_reset(&b);
    CHECK_STR(buf_str(&b), "");
    for (int i = 0; i < 1000; i++)
        buf_putc(&b, 'x');
    CHECK_INT(b.len, 1000);
    char *s = buf_detach(&b);
    CHECK_INT(strlen(s), 1000);
    CHECK(b.ptr == NULL && b.len == 0);
    free(s);

    s = buf_detach(&b);
    CHECK_STR(s, "");
    free(s);
    buf_free(&b);
}

static void test_strings(void)
{
    char *s = xstrndup("abcdef", 3);
    CHECK_STR(s, "abc");
    free(s);
    s = xstrdup("");
    CHECK_STR(s, "");
    free(s);

    int *v = NULL;
    size_t n = 0, cap = 0;
    for (int i = 0; i < 100; i++)
        VEC_PUSH(v, n, cap, i * 2);
    CHECK_INT(n, 100);
    CHECK_INT(v[99], 198);
    CHECK(cap >= 100);
    free(v);
    free(xcalloc(0, 0));
    free(xmalloc(0));
}

static void test_vade_home(void)
{
    struct buf b = BUF_INIT;
    char *saved = getenv("HOME") ? xstrdup(getenv("HOME")) : NULL;

    setenv("VADE_HOME", "/data/vade", 1);
    CHECK_INT(vade_home(&b), 0);
    CHECK_STR(buf_str(&b), "/data/vade");

    buf_reset(&b);
    unsetenv("VADE_HOME");
    setenv("HOME", "/home/me", 1);
    CHECK_INT(vade_home(&b), 0);
    CHECK_STR(buf_str(&b), "/home/me/.vade");

    buf_reset(&b);
    unsetenv("HOME");
    CHECK_INT(vade_home(&b), -1);

    if (saved)
        setenv("HOME", saved, 1);
    free(saved);
    buf_free(&b);
}

static void test_mkdir_p(void)
{
    const char *home = test_home_begin();
    struct buf p = BUF_INIT;
    struct stat st;
    buf_printf(&p, "%s/a/b/c", home);
    CHECK_INT(mkdir_p(p.ptr, 0700), 0);
    CHECK(stat(p.ptr, &st) == 0 && S_ISDIR(st.st_mode));
    CHECK_INT(mkdir_p(p.ptr, 0700), 0);
    CHECK_INT(mkdir_p("/dev/null/x", 0700), -1);
    buf_free(&p);
    test_home_end();
}

static void test_read_all(void)
{
    struct buf b = BUF_INIT;
    FILE *f = tmpfile();
    fputs("hello world", f);
    rewind(f);
    CHECK_INT(read_all(f, 100, &b), 0);
    CHECK_STR(buf_str(&b), "hello world");

    buf_reset(&b);
    rewind(f);
    CHECK_INT(read_all(f, 5, &b), -1);
    fclose(f);

    buf_free(&b);
    f = tmpfile();
    CHECK_INT(read_all(f, 5, &b), 0);
    CHECK(b.ptr != NULL);
    CHECK_STR(buf_str(&b), "");
    fclose(f);
    buf_free(&b);

    CHECK(now_ms() > 1700000000000LL);
}

void suite_util(void)
{
    RUN(test_buf);
    RUN(test_strings);
    RUN(test_vade_home);
    RUN(test_mkdir_p);
    RUN(test_read_all);
}
