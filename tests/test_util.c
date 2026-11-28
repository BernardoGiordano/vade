#include "test.h"

#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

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

static void test_remove_tree(void)
{
    test_home_begin();
    test_file("tree/a/b/deep", "x");
    test_file("tree/top", "x");
    test_file("outside", "x");
    CHECK_INT(symlink("../outside", "tree/link"), 0);
    CHECK_INT(remove_tree("tree"), 0);
    CHECK(access("tree", F_OK) != 0);
    CHECK(access("outside", F_OK) == 0);
    CHECK_INT(remove_tree("no-such-tree"), 0);

    /* A directory it cannot empty survives, and the caller hears why. */
    test_file("stuck/locked/f", "x");
    chmod("stuck/locked", 0500);
    if (getuid() != 0) {
        errno = 0;
        CHECK_INT(remove_tree("stuck"), -1);
        CHECK_INT(errno, EACCES);
        CHECK(access("stuck/locked/f", F_OK) == 0);
    }
    chmod("stuck/locked", 0700);
    CHECK_INT(remove_tree("stuck"), 0);
    test_home_end();
}

static void test_write_file(void)
{
    struct buf b = BUF_INIT;
    struct stat st;
    test_home_begin();
    CHECK_INT(write_file("plain", "a", 1), 0);
    CHECK(stat("plain", &st) == 0 && (st.st_mode & 0777) == 0644);
    CHECK_INT(write_file_mode("secret", "bc", 2, 0600), 0);
    CHECK(stat("secret", &st) == 0 && (st.st_mode & 0777) == 0600);
    CHECK_INT(read_file("secret", 16, &b), 0);
    CHECK_STR(buf_str(&b), "bc");
    CHECK_INT(write_file_mode("missing/dir/f", "x", 1, 0600), -1);
    test_file("sub/.keep", "");
    CHECK_INT(write_file("sub/f", "de", 2), 0);
    buf_reset(&b);
    CHECK_INT(read_file("sub/f", 16, &b), 0);
    CHECK_STR(buf_str(&b), "de");

    static const struct {
        const char *path, *dir;
    } dirs[] = {{"a/b/c", "a/b"}, {"c", "."}, {"/c", "/"}, {"/a/c", "/a"}};
    for (size_t k = 0; k < ARRAY_LEN(dirs); k++) {
        struct buf d = BUF_INIT;
        path_dir(dirs[k].path, &d);
        CHECK_STR(d.ptr, dirs[k].dir);
        buf_free(&d);
    }

    /* A reader gone mid-write is an error, not a spin. */
    int fds[2];
    struct sigaction ign, old;
    memset(&ign, 0, sizeof ign);
    ign.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &ign, &old);
    CHECK_INT(pipe(fds), 0);
    CHECK_INT(write_all(fds[1], "ok", 2), 0);
    close(fds[0]);
    errno = 0;
    CHECK_INT(write_all(fds[1], "gone", 4), -1);
    CHECK_INT(errno, EPIPE);
    CHECK_INT(write_all(fds[1], "", 0), 0);
    close(fds[1]);
    sigaction(SIGPIPE, &old, NULL);
    buf_free(&b);
    test_home_end();
}

static void test_read_all(void)
{
    struct buf b = BUF_INIT;
    FILE *f = test_tmpfile();
    fputs("hello world", f);
    rewind(f);
    CHECK_INT(read_all(f, 100, &b), 0);
    CHECK_STR(buf_str(&b), "hello world");

    buf_reset(&b);
    rewind(f);
    CHECK_INT(read_all(f, 5, &b), -1);
    fclose(f);

    buf_free(&b);
    f = test_tmpfile();
    CHECK_INT(read_all(f, 5, &b), 0);
    CHECK(b.ptr != NULL);
    CHECK_STR(buf_str(&b), "");
    fclose(f);
    buf_free(&b);

    CHECK(now_ms() > 1700000000000LL);
}

static void test_shell_quote(void)
{
    static const struct {
        const char *in, *want;
    } cases[] = {
        {"/usr/local/bin/vade", "/usr/local/bin/vade"},
        {"a-b_c.d:e,f@g%h+i=j", "a-b_c.d:e,f@g%h+i=j"},
        {"", "''"},
        {"/opt/my tools/vade", "'/opt/my tools/vade'"},
        {"it's", "'it'\\''s'"},
        {"$HOME", "'$HOME'"},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct buf b = BUF_INIT;
        shell_quote(cases[k].in, &b);
        CHECK_STR(b.ptr, cases[k].want);
        buf_free(&b);
    }
}

static void test_self_path(void)
{
    const char *home = test_home_begin();
    struct buf b = BUF_INIT, want = BUF_INIT, path = BUF_INIT;
    char real[PATH_MAX];
    char *saved = getenv("PATH") ? xstrdup(getenv("PATH")) : NULL;
    chmod(test_file("bin/tool", "#!/bin/sh\n"), 0755);
    test_file("bin/plain", "");
    CHECK(realpath(home, real) != NULL);
    buf_printf(&want, "%s/bin/tool", real);

    /* A relative path joins the working directory, with "." and ".." taken out. */
    self_path("./bin/tool", &b);
    CHECK_STR(b.ptr, want.ptr);
    buf_reset(&b);
    self_path("bin/.//../bin/tool", &b);
    CHECK_STR(b.ptr, want.ptr);
    buf_reset(&b);
    self_path("./bin/missing", &b);
    CHECK_STR(b.ptr, "./bin/missing");

    /* ".." after a linked directory climbs from where the link points. */
    test_file("deep/sub/.keep", "");
    CHECK_INT(symlink("deep/sub", "hop"), 0);
    buf_reset(&b);
    self_path("hop/../../bin/tool", &b);
    CHECK_STR(b.ptr, want.ptr);

    /* A link stays a link, as /opt/homebrew/bin/vade must outlive its Cellar version. */
    CHECK_INT(symlink(want.ptr, "bin/link"), 0);
    buf_reset(&b);
    buf_reset(&want);
    buf_printf(&want, "%s/bin/link", real);
    self_path("./bin/link", &b);
    CHECK_STR(b.ptr, want.ptr);

    /* So does a linked directory on PATH, as a Nix profile's bin is. A directory
       named like the program, earlier on PATH, is not the program. */
    CHECK_INT(symlink("bin", "profile"), 0);
    test_file("shadow/tool/.keep", "");
    buf_printf(&path, "/nonexistent:%s/shadow::%s/profile", real, real);
    setenv("PATH", path.ptr, 1);
    buf_reset(&b);
    buf_reset(&want);
    buf_printf(&want, "%s/profile/tool", real);
    self_path("tool", &b);
    CHECK_STR(b.ptr, want.ptr);
    buf_reset(&b);
    self_path("plain", &b);
    CHECK_STR(b.ptr, "plain");
    unsetenv("PATH");
    buf_reset(&b);
    self_path("tool", &b);
    CHECK_STR(b.ptr, "tool");

    if (saved)
        setenv("PATH", saved, 1);
    free(saved);
    buf_free(&b);
    buf_free(&want);
    buf_free(&path);
    test_home_end();
}

static void test_log_error(void)
{
    test_home_begin();
    log_error("vade hook", "first");
    log_error("vade hook", "second");
    char *text = test_slurp("errors.log");
    CHECK(text && strstr(text, " vade hook: first\n") && strstr(text, " vade hook: second\n"));
    free(text);
    test_stderr_begin();
    CHECK_INT(log_error("vade hook", "third"), 0);
    text = test_stderr_end();
    CHECK_STR(text, "");
    free(text);

    /* A log that cannot take the line leaves it on stderr. */
    mkdir("errors.log.d", 0700);
    setenv("VADE_HOME", "errors.log.d/errors.log", 1);
    mkdir("errors.log.d/errors.log", 0700);
    mkdir("errors.log.d/errors.log/errors.log", 0700);
    test_stderr_begin();
    CHECK_INT(log_error("vade hook", "fourth"), -1);
    text = test_stderr_end();
    CHECK_STR(text, "vade: vade hook: fourth\n");
    free(text);
    test_home_end();
}

static void test_replace_and_one_line(void)
{
    static const struct {
        const char *text, *name, *value, *want;
    } replace[] = {
        {"", "@X@", "v", NULL},
        {"plain", "@X@", "v", "plain"},
        {"@X@ and @X@", "@X@", "v", "v and v"},
        {"a@X@b", "@X@", "", "ab"},
        {"abc", "", "v", "abc"},
    };
    for (size_t k = 0; k < ARRAY_LEN(replace); k++) {
        struct buf out = BUF_INIT;
        buf_replace(replace[k].text, replace[k].name, replace[k].value, &out);
        CHECK_STR(out.ptr, replace[k].want);
        buf_free(&out);
    }

    struct strlist names = STRLIST_INIT;
    struct buf all = BUF_INIT;
    buf_replace_all("a b", &names, "v", &all);
    CHECK_STR(all.ptr, "a b");
    buf_reset(&all);
    strlist_push(&names, "aa");
    strlist_push(&names, "b");
    buf_replace_all("aab aa b", &names, "<x>", &all);
    CHECK_STR(all.ptr, "<x><x> <x> <x>");
    buf_reset(&all);
    buf_replace_all("", &names, "v", &all);
    CHECK_STR(all.ptr, "");
    strlist_free(&names);
    buf_free(&all);

    static const struct {
        const char *in;
        size_t max;
        const char *want;
    } lines[] = {
        {"short", 10, "short"},    {"a\nb\tc\rd", 10, "a b c d"}, {"exactly", 7, "exactly"},
        {"too long", 3, "too..."}, {"caf\xc3\xa9", 4, "caf..."},
    };
    for (size_t k = 0; k < ARRAY_LEN(lines); k++) {
        struct buf out = BUF_INIT;
        one_line(lines[k].in, lines[k].max, &out);
        CHECK_STR(out.ptr, lines[k].want);
        buf_free(&out);
    }
}

void suite_util(void)
{
    RUN(test_buf);
    RUN(test_strings);
    RUN(test_vade_home);
    RUN(test_mkdir_p);
    RUN(test_remove_tree);
    RUN(test_write_file);
    RUN(test_read_all);
    RUN(test_shell_quote);
    RUN(test_self_path);
    RUN(test_log_error);
    RUN(test_replace_and_one_line);
}
