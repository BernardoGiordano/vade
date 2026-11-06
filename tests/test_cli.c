#include "test.h"

#include "capture.h"
#include "cli.h"

#include <stdlib.h>

struct result {
    int rc;
    char *out;
    char *err;
};

static char *slurp(FILE *f)
{
    struct buf b = BUF_INIT;
    rewind(f);
    read_all(f, 1u << 24, &b);
    fclose(f);
    return buf_detach(&b);
}

static struct result cli(const char *input, const char *const *args)
{
    struct result r;
    int argc = 0;
    while (args[argc])
        argc++;
    char **argv = xreallocarray(NULL, (size_t)argc + 1, sizeof *argv);
    for (int k = 0; k < argc; k++)
        argv[k] = xstrdup(args[k]);
    argv[argc] = NULL;

    FILE *in = tmpfile(), *out = tmpfile(), *err = tmpfile();
    if (input)
        fputs(input, in);
    rewind(in);
    r.rc = cli_main(argc, argv, in, out, err);
    fclose(in);
    r.out = slurp(out);
    r.err = slurp(err);
    for (int k = 0; k < argc; k++)
        free(argv[k]);
    free(argv);
    return r;
}

#define CLI(input, ...) cli(input, (const char *const[]){"vade", __VA_ARGS__, NULL})

static void result_free(struct result *r)
{
    free(r->out);
    free(r->err);
}

static void test_help_version(void)
{
    struct result r = cli(NULL, (const char *const[]){"vade", NULL});
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "usage: vade") != NULL);
    result_free(&r);

    static const char *const help[] = {"help", "-h", "--help"};
    for (size_t k = 0; k < ARRAY_LEN(help); k++) {
        r = CLI(NULL, help[k]);
        CHECK_INT(r.rc, 0);
        CHECK(strstr(r.out, "commands:") != NULL);
        result_free(&r);
    }

    r = CLI(NULL, "--version");
    CHECK_STR(r.out, "vade " VADE_VERSION "\n");
    result_free(&r);

    r = CLI(NULL, "frob");
    CHECK_INT(r.rc, 2);
    CHECK(strstr(r.err, "unknown command 'frob'") != NULL);
    result_free(&r);
}

static void test_sig(void)
{
    struct result r = CLI(NULL, "sig", "git", "merge", "--no-ff", "main");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "git merge --no-ff main\n  git:merge:--no-ff  git merge --no-ff main\n");
    result_free(&r);

    r = CLI(NULL, "sig", "pass show github");
    CHECK_STR(r.out, "dropped: the command matches the denylist and is never logged\n");
    result_free(&r);

    r = CLI(NULL, "sig");
    CHECK_INT(r.rc, 2);
    result_free(&r);
}

static void test_capture_and_new(void)
{
    test_home_begin();
    struct result r = CLI(NULL, "new");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "Nothing queued yet") != NULL);
    result_free(&r);

    r = CLI("{\"command\": \"git merge --no-ff main\", \"timestamp\": 1762437120}", "capture");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.err, "");
    result_free(&r);
    r = CLI("{\"command\": \"cd /x && git status\", \"timestamp\": 1762437180}", "capture");
    CHECK_INT(r.rc, 0);
    result_free(&r);

    r = CLI(NULL, "new");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "COUNT  LAST SEEN         SIGNATURE          EXAMPLE\n"
                     "    1  2025-11-06 13:53  git:status         git status\n"
                     "    1  2025-11-06 13:52  git:merge:--no-ff  git merge --no-ff main\n");
    result_free(&r);

    r = CLI(NULL, "new", "-n", "1");
    CHECK(strstr(r.out, "git:status") != NULL);
    CHECK(strstr(r.out, "git:merge") == NULL);
    result_free(&r);

    r = CLI(NULL, "new", "--all");
    CHECK(strstr(r.out, "git:merge") != NULL);
    result_free(&r);

    static const char *const bad[][2] = {{"-n", "0"}, {"-n", "x"}, {"--bogus", NULL}};
    for (size_t k = 0; k < ARRAY_LEN(bad); k++) {
        r = cli(NULL, (const char *const[]){"vade", "new", bad[k][0], bad[k][1], NULL});
        CHECK_INT(r.rc, 2);
        result_free(&r);
    }
    test_home_end();
}

static void test_examples(void)
{
    struct buf cmd = BUF_INIT, json = BUF_INIT;
    test_home_begin();

    /* "grep " then two-byte characters: the 72-byte cut lands inside one. */
    buf_puts(&cmd, "grep ");
    for (int i = 0; i < 60; i++)
        buf_puts(&cmd, "\xc3\xa9");
    buf_printf(&json, "{\"command\": \"%s\"}", cmd.ptr);
    struct result r = CLI(json.ptr, "capture");
    CHECK_INT(r.rc, 0);
    result_free(&r);

    r = CLI("{\"command\": \"grepx 'a\\nb'\"}", "capture");
    result_free(&r);

    r = CLI(NULL, "new");
    CHECK(strstr(r.out, "\xc3\xa9...\n") != NULL);
    CHECK(strstr(r.out, "grepx 'a b'") != NULL);
    result_free(&r);

    buf_free(&cmd);
    buf_free(&json);
    test_home_end();
}

static void test_error_paths(void)
{
    test_home_begin();
    struct result r = CLI("not json", "capture");
    CHECK_INT(r.rc, 1);
    CHECK_STR(r.err, "vade: capture: input is not valid JSON\n");
    result_free(&r);

    char *big = xmalloc(CAPTURE_MAX_INPUT + 2);
    memset(big, ' ', CAPTURE_MAX_INPUT + 1);
    big[CAPTURE_MAX_INPUT + 1] = '\0';
    r = CLI(big, "capture");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "over") != NULL);
    result_free(&r);
    free(big);

    sqlite3 *db;
    struct buf err = BUF_INIT;
    capture_open(&db, &err);
    sqlite3_exec(db, "DROP TABLE invocations", NULL, NULL, NULL);
    sqlite3_close(db);
    r = CLI("{\"command\": \"ls\"}", "capture");
    CHECK_INT(r.rc, 1);
    result_free(&r);
    r = CLI(NULL, "new");
    CHECK_INT(r.rc, 1);
    result_free(&r);
    buf_free(&err);
    test_home_end();

    setenv("VADE_HOME", "/dev/null/vade", 1);
    r = CLI(NULL, "new");
    CHECK_INT(r.rc, 1);
    result_free(&r);
    unsetenv("VADE_HOME");
}

static void test_ignored(void)
{
    CHECK(cli_ignored("cd"));
    CHECK(cli_ignored("echo"));
    CHECK(!cli_ignored("git"));
}

void suite_cli(void)
{
    RUN(test_ignored);
    RUN(test_help_version);
    RUN(test_sig);
    RUN(test_capture_and_new);
    RUN(test_examples);
    RUN(test_error_paths);
}
