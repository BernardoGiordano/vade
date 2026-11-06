#include "test.h"

#include "capture.h"
#include "shim.h"

#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static char **make_argv(const char *const *src)
{
    size_t n = 0;
    while (src[n])
        n++;
    char **argv = xreallocarray(NULL, n + 1, sizeof *argv);
    for (size_t k = 0; k < n; k++)
        argv[k] = xstrdup(src[k]);
    argv[n] = NULL;
    return argv;
}

static void free_argv(char **argv)
{
    for (size_t k = 0; argv[k]; k++)
        free(argv[k]);
    free(argv);
}

static void test_script(void)
{
    static const struct {
        const char *args[7];
        const char *want;
    } cases[] = {
        {{"sh", "-c", "ls"}, "ls"},
        {{"sh", "-lc", "ls", "arg0"}, "ls"},
        {{"bash", "-o", "pipefail", "-c", "x"}, "x"},
        {{"bash", "--login", "-c", "x"}, "x"},
        {{"bash", "--rcfile", "f", "-c", "x"}, "x"},
        {{"bash", "+o", "x", "-c", "y"}, "y"},
        {{"bash", "-c", "--", "x"}, "x"},
        {{"bash", "--", "x"}, NULL},
        {{"bash", "script.sh"}, NULL},
        {{"bash", "-c"}, NULL},
        {{"bash", "-x"}, NULL},
        {{"bash"}, NULL},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        char **argv = make_argv(cases[k].args);
        int argc = 0;
        while (argv[argc])
            argc++;
        CHECK_STR(shim_script(argc, argv), cases[k].want);
        free_argv(argv);
    }
}

static void test_real_shell(void)
{
    const char *home = test_home_begin();
    struct buf fake = BUF_INIT, link = BUF_INIT;

    unsetenv("VADE_SHELL");
    CHECK_STR(shim_real_shell(), "/bin/bash");
    setenv("VADE_SHELL", "/bin/sh", 1);
    CHECK_STR(shim_real_shell(), "/bin/sh");
    setenv("VADE_SHELL", "sh", 1);
    CHECK_STR(shim_real_shell(), "/bin/bash");
    setenv("VADE_SHELL", "/nonexistent/zsh", 1);
    CHECK_STR(shim_real_shell(), "/bin/bash");

    /* Pointing VADE_SHELL back at the shim, directly or through a link, must not loop. */
    buf_printf(&fake, "%s/vade-sh", home);
    close(open(fake.ptr, O_WRONLY | O_CREAT, 0755));
    setenv("VADE_SHELL", fake.ptr, 1);
    CHECK_STR(shim_real_shell(), "/bin/bash");
    buf_printf(&link, "%s/myshell", home);
    CHECK_INT(symlink(fake.ptr, link.ptr), 0);
    setenv("VADE_SHELL", link.ptr, 1);
    CHECK_STR(shim_real_shell(), "/bin/bash");

    unsetenv("VADE_SHELL");
    buf_free(&fake);
    buf_free(&link);
    test_home_end();
}

static void test_argv(void)
{
    static const char *const login[] = {"-zsh", "-c", "ls", NULL};
    static const char *const plain[] = {"vade-sh", "-c", "ls", NULL};
    char **in = make_argv(login);
    char **out = shim_argv(3, in, "/bin/bash");
    CHECK_STR(out[0], "-bash");
    CHECK_STR(out[1], "-c");
    CHECK_STR(out[2], "ls");
    CHECK(out[3] == NULL);
    free_argv(in);
    free_argv(out);

    in = make_argv(plain);
    out = shim_argv(3, in, "/bin/sh");
    CHECK_STR(out[0], "/bin/sh");
    free_argv(in);
    free_argv(out);

    out = shim_argv(0, NULL, "/bin/sh");
    CHECK_STR(out[0], "/bin/sh");
    CHECK(out[1] == NULL);
    free_argv(out);
}

static long long query(const char *sql)
{
    sqlite3 *db;
    sqlite3_stmt *st;
    struct buf err = BUF_INIT;
    long long n = -1;
    if (capture_open(&db, &err) == 0) {
        if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) == SQLITE_OK &&
            sqlite3_step(st) == SQLITE_ROW)
            n = sqlite3_column_int64(st, 0);
        sqlite3_finalize(st);
    }
    sqlite3_close(db);
    buf_free(&err);
    return n;
}

static void test_capture_inline(void)
{
    const char *home = test_home_begin();
    struct buf path = BUF_INIT;
    struct stat st;

    setenv("VADE_AGENT", "agent-x", 1);
    setenv("VADE_SESSION", "s9", 1);
    CHECK_INT(shim_capture("git status"), 0);
    CHECK_INT(query("SELECT COUNT(*) FROM captures WHERE agent = 'agent-x' AND session_id = 's9'"
                    " AND exit_code IS NULL AND cwd IS NOT NULL"),
              1);
    unsetenv("VADE_AGENT");
    unsetenv("VADE_SESSION");
    CHECK_INT(shim_capture("ls"), 0);
    CHECK_INT(query("SELECT COUNT(*) FROM captures WHERE agent = 'shim'"), 1);
    test_home_end();

    /* A log.db that cannot be opened is reported in errors.log. */
    home = test_home_begin();
    buf_printf(&path, "%s/log.db", home);
    mkdir(path.ptr, 0700);
    CHECK(shim_capture("ls") != 0);
    buf_reset(&path);
    buf_printf(&path, "%s/errors.log", home);
    CHECK(stat(path.ptr, &st) == 0 && st.st_size > 0);
    test_home_end();

    setenv("VADE_HOME", "/dev/null/vade", 1);
    CHECK(shim_capture("ls") != 0);
    unsetenv("VADE_HOME");
    buf_free(&path);
}

static void test_capture_async(void)
{
    test_home_begin();
    shim_capture_async("make -j2 all");
    long long n = 0;
    for (int i = 0; i < 100 && n < 1; i++) {
        struct timespec ts = {0, 50 * 1000 * 1000};
        nanosleep(&ts, NULL);
        n = query("SELECT COUNT(*) FROM invocations WHERE fine = 'make::-j'");
    }
    CHECK_INT(n, 1);
    test_home_end();
}

void suite_shim(void)
{
    RUN(test_script);
    RUN(test_real_shell);
    RUN(test_argv);
    RUN(test_capture_inline);
    RUN(test_capture_async);
}
