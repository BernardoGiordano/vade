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

    /* With no errors.log either, the error goes to stderr. */
    setenv("VADE_HOME", "/dev/null/vade", 1);
    test_stderr_begin();
    CHECK(shim_capture("ls") != 0);
    char *said = test_stderr_end();
    CHECK(strstr(said, "vade: vade-sh: ") != NULL);
    free(said);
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

static void test_path(void)
{
    const char *home = test_home_begin();
    char *was = xstrdup(getenv("PATH"));
    struct buf vade = BUF_INIT, out = BUF_INIT, path = BUF_INIT;

    /* Beside this vade comes first. */
    chmod(test_file("beside/vade-sh", "#!/bin/sh\n"), 0755);
    chmod(test_file("onpath/vade-sh", "#!/bin/sh\n"), 0755);
    buf_printf(&path, "%s/onpath", home);
    setenv("PATH", path.ptr, 1);
    buf_printf(&vade, "%s/beside/vade", home);
    CHECK_INT(shim_path(vade.ptr, &out), 0);
    CHECK(strstr(out.ptr, "/beside/vade-sh") != NULL);

    /* Then beside the file a lone link to vade points at. */
    chmod(test_file("build/vade", "#!/bin/sh\n"), 0755);
    chmod(test_file("build/vade-sh", "#!/bin/sh\n"), 0755);
    test_file("links/.keep", "");
    CHECK_INT(symlink("../build/vade", "links/vade"), 0);
    buf_reset(&out);
    buf_reset(&vade);
    buf_printf(&vade, "%s/links/vade", home);
    CHECK_INT(shim_path(vade.ptr, &out), 0);
    CHECK(strstr(out.ptr, "/build/vade-sh") != NULL);

    /* Then PATH, for a vade with no shim beside it or no known directory. */
    buf_reset(&out);
    buf_reset(&vade);
    buf_printf(&vade, "%s/lonely/vade", home);
    CHECK_INT(shim_path(vade.ptr, &out), 0);
    CHECK(strstr(out.ptr, "/onpath/vade-sh") != NULL);
    buf_reset(&out);
    CHECK_INT(shim_path("vade", &out), 0);
    CHECK(strstr(out.ptr, "/onpath/vade-sh") != NULL);

    buf_reset(&out);
    setenv("PATH", "/nonexistent", 1);
    CHECK_INT(shim_path(vade.ptr, &out), -1);
    CHECK_STR(buf_str(&out), "");

    setenv("PATH", was, 1);
    free(was);
    buf_free(&vade);
    buf_free(&out);
    buf_free(&path);
    test_home_end();
}

static void test_wrap(void)
{
    test_home_begin();
    char *was = xstrdup(getenv("SHELL") ? getenv("SHELL") : "/bin/sh");
    char *agent = xstrdup(test_file("agent", "#!/bin/sh\n"
                                             "printf '%s|%s|%s|%s' \"$SHELL\" \"$VADE_SHELL\" "
                                             "\"$VADE_AGENT\" \"$VADE_SESSION\" > seen\n"
                                             "exit 3\n"));
    chmod(agent, 0755);
    const char *argv[] = {agent, NULL};
    struct buf err = BUF_INIT;
    int status = -1;

    /* The shell this person uses goes on running commands, and nothing outlives the run. */
    setenv("SHELL", "/bin/sh", 1);
    CHECK_INT(shim_wrap("/x/vade-sh", "aider", "s1", argv, &status, &err), 0);
    CHECK_INT(status, 3);
    char *seen = test_slurp("seen");
    CHECK_STR(seen, "/x/vade-sh|/bin/sh|aider|s1");
    free(seen);
    CHECK_STR(getenv("SHELL"), "/bin/sh");
    CHECK(getenv("VADE_SHELL") == NULL);
    CHECK(getenv("VADE_AGENT") == NULL);
    CHECK(getenv("VADE_SESSION") == NULL);

    /* A shell someone named stays, and what the variables held comes back. */
    setenv("VADE_SHELL", "/bin/bash", 1);
    setenv("VADE_AGENT", "outer", 1);
    CHECK_INT(shim_wrap("/x/vade-sh", "aider", "s2", argv, &status, &err), 0);
    seen = test_slurp("seen");
    CHECK_STR(seen, "/x/vade-sh|/bin/bash|aider|s2");
    free(seen);
    CHECK_STR(getenv("VADE_SHELL"), "/bin/bash");
    CHECK_STR(getenv("VADE_AGENT"), "outer");
    unsetenv("VADE_SHELL");
    unsetenv("VADE_AGENT");

    /* A $SHELL that is the shim already, as in a nested wrap, is no real shell. */
    const char *shim = test_file("vade-sh", "#!/bin/sh\n");
    chmod(shim, 0755);
    setenv("SHELL", shim, 1);
    CHECK_INT(shim_wrap("/x/vade-sh", "aider", "s3", argv, &status, &err), 0);
    seen = test_slurp("seen");
    CHECK_STR(seen, "/x/vade-sh||aider|s3");
    free(seen);
    CHECK_STR(buf_str(&err), "");

    setenv("SHELL", was, 1);
    free(was);
    free(agent);
    buf_free(&err);
    test_home_end();
}

void suite_shim(void)
{
    RUN(test_script);
    RUN(test_real_shell);
    RUN(test_argv);
    RUN(test_capture_inline);
    RUN(test_capture_async);
    RUN(test_path);
    RUN(test_wrap);
}
