#include "test.h"

#include "proc.h"

#include <stdlib.h>

struct run {
    int rc;
    int status;
    char *out;
    char *errout;
    char *err;
};

static struct run run(const char *script, const char *input, int timeout)
{
    const char *argv[] = {"/bin/sh", "-c", script, NULL};
    struct proc p = {argv, input, input ? strlen(input) : 0, timeout};
    struct buf out = BUF_INIT, errout = BUF_INIT, err = BUF_INIT;
    struct run r;
    r.rc = proc_run(&p, &out, &errout, &r.status, &err);
    r.out = buf_detach(&out);
    r.errout = buf_detach(&errout);
    r.err = buf_detach(&err);
    return r;
}

static void run_free(struct run *r)
{
    free(r->out);
    free(r->errout);
    free(r->err);
}

static void test_table(void)
{
    static const struct {
        const char *script;
        const char *input;
        int status;
        const char *out;
        const char *errout;
    } cases[] = {
        {"echo hi", NULL, 0, "hi\n", ""},
        {"cat", "piped through", 0, "piped through", ""},
        {"echo oops >&2; exit 3", NULL, 3, "", "oops\n"},
        {"exit 0", "ignored input the child never reads", 0, "", ""},
        {"kill -9 $$", NULL, 137, "", ""},
        {"tr a-z A-Z", "", 0, "", ""},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct run r = run(cases[k].script, cases[k].input, 10);
        CHECK_INT(r.rc, 0);
        CHECK_INT(r.status, cases[k].status);
        CHECK_STR(r.out, cases[k].out);
        CHECK_STR(r.errout, cases[k].errout);
        run_free(&r);
    }
}

static void test_large_io(void)
{
    /* More than a pipe buffer each way, so writing and reading must interleave. */
    size_t n = 1u << 20;
    char *big = xmalloc(n + 1);
    memset(big, 'x', n);
    big[n] = '\0';
    struct run r = run("cat", big, 30);
    CHECK_INT(r.rc, 0);
    CHECK_INT(strlen(r.out), n);
    run_free(&r);

    /* A child that exits early: the rest of the input hits a closed pipe, not SIGPIPE. */
    r = run("head -c 10", big, 30);
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "xxxxxxxxxx");
    run_free(&r);
    free(big);
}

static void test_errors(void)
{
    const char *argv[] = {"vade-test-no-such-program", NULL};
    struct proc p = {argv, NULL, 0, 5};
    struct buf out = BUF_INIT, errout = BUF_INIT, err = BUF_INIT;
    int status;
    CHECK_INT(proc_run(&p, &out, &errout, &status, &err), 0);
    CHECK_INT(status, 127);
    CHECK(strstr(errout.ptr, "vade-test-no-such-program") != NULL);
    buf_free(&out);
    buf_free(&errout);
    buf_free(&err);

    struct run r = run("sleep 5", NULL, 1);
    CHECK_INT(r.rc, -1);
    CHECK_STR(r.err, "/bin/sh timed out after 1 seconds");
    run_free(&r);

    r = run("head -c 5000000 /dev/zero", NULL, 30);
    CHECK_INT(r.rc, -1);
    CHECK(strstr(r.err, "wrote more than") != NULL);
    run_free(&r);
}

void suite_proc(void)
{
    RUN(test_table);
    RUN(test_large_io);
    RUN(test_errors);
}
