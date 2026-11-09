#include "test.h"

#include "proc.h"

#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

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

static void test_attach(void)
{
    struct buf err = BUF_INIT;
    int status = -1;
    CHECK_INT(proc_attach((const char *const[]){"/bin/sh", "-c", "exit 3", NULL}, &status, &err),
              0);
    CHECK_INT(status, 3);
    CHECK_INT(
        proc_attach((const char *const[]){"/bin/sh", "-c", "kill -TERM $$", NULL}, &status, &err),
        0);
    CHECK_INT(status, 128 + 15);
    CHECK_STR(buf_str(&err), "");
    int rc = proc_attach((const char *const[]){"vade-test-no-such-program", NULL}, &status, &err);
    CHECK(rc == -1 ? strstr(err.ptr, "cannot run vade-test-no-such-program") != NULL
                   : status == 127);
    buf_free(&err);
}

/* A caller that ignores SIGCHLD still gets each child's status, and keeps its own disposition. */
static void test_ignored_sigchld(void)
{
    struct sigaction ign, was, now;
    memset(&ign, 0, sizeof ign);
    ign.sa_handler = SIG_IGN;
    sigaction(SIGCHLD, &ign, &was);

    struct run r = run("exit 3", NULL, 10);
    CHECK_INT(r.rc, 0);
    CHECK_INT(r.status, 3);
    CHECK_STR(r.err, "");
    run_free(&r);

    struct buf err = BUF_INIT;
    int status = -1;
    CHECK_INT(proc_attach((const char *const[]){"/bin/sh", "-c", "exit 4", NULL}, &status, &err),
              0);
    CHECK_INT(status, 4);
    CHECK_STR(buf_str(&err), "");
    buf_free(&err);

    sigaction(SIGCHLD, NULL, &now);
    CHECK(now.sa_handler == SIG_IGN);
    sigaction(SIGCHLD, &was, NULL);
}

/* SIGTERM and SIGHUP reach the child through vade, which outlives it. */
static void test_attach_signals(void)
{
    static const struct {
        int sig;
        const char *script;
    } cases[] = {
        {SIGTERM, "trap 'exit 42' TERM; kill -TERM $PPID; sleep 2 >/dev/null 2>&1 & wait"},
        {SIGHUP, "trap 'exit 42' HUP; kill -HUP $PPID; sleep 2 >/dev/null 2>&1 & wait"},
    };
    struct buf err = BUF_INIT;
    int status = -1;
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct sigaction before, after;
        sigaction(cases[k].sig, NULL, &before);
        CHECK_INT(proc_attach((const char *const[]){"/bin/sh", "-c", cases[k].script, NULL},
                              &status, &err),
                  0);
        CHECK_INT(status, 42);
        sigaction(cases[k].sig, NULL, &after);
        CHECK(after.sa_handler == before.sa_handler);
    }

    /* Ignored on the way in, as under nohup, it stays ignored for vade and the child. */
    signal(SIGHUP, SIG_IGN);
    CHECK_INT(proc_attach((const char *const[]){"/bin/sh", "-c",
                                                "kill -HUP $$; kill -HUP $PPID; exit 7", NULL},
                          &status, &err),
              0);
    CHECK_INT(status, 7);
    signal(SIGHUP, SIG_DFL);
    CHECK_STR(buf_str(&err), "");
    buf_free(&err);
}

static void test_attach_input(void)
{
    struct buf err = BUF_INIT, got = BUF_INIT;
    int status = -1;
    FILE *out = test_tmpfile();

    /* The child reads the input and writes where it is told. */
    CHECK_INT(proc_attach_input((const char *const[]){"/bin/sh", "-c", "tr a-z A-Z", NULL},
                                "paged text\n", fileno(out), &status, &err),
              0);
    CHECK_INT(status, 0);
    rewind(out);
    read_all(out, 1u << 16, &got);
    CHECK_STR(got.ptr, "PAGED TEXT\n");

    /* A child that quits without reading, as a pager does on q, is no error. */
    size_t n = 1u << 20;
    char *big = xmalloc(n + 1);
    memset(big, 'x', n);
    big[n] = '\0';
    CHECK_INT(proc_attach_input((const char *const[]){"/bin/sh", "-c", "exit 3", NULL}, big,
                                fileno(out), &status, &err),
              0);
    CHECK_INT(status, 3);
    free(big);
    CHECK_STR(buf_str(&err), "");

    CHECK_INT(proc_attach_input((const char *const[]){"vade-test-no-such-program", NULL}, "x",
                                fileno(out), &status, &err),
              -1);
    CHECK(strstr(buf_str(&err), "cannot run vade-test-no-such-program") != NULL);
    fclose(out);
    buf_free(&got);
    buf_free(&err);
}

/* Report what a worker can see of its own process, for test_detach to check. */
int test_proc_worker(char *const argv[])
{
    const char *mode = argv[2];
    if (strcmp(mode, "fail") == 0)
        return 1;
    if (strcmp(mode, "stall") == 0) {
        struct timespec ts = {60, 0};
        nanosleep(&ts, NULL);
        return 0;
    }

    struct buf input = BUF_INIT, err = BUF_INIT;
    int rc = proc_worker_begin(argv, 1u << 21, &input, &err);
    int fds = 0;
    for (int fd = STDERR_FILENO + 1; fd < 256; fd++)
        fds += fcntl(fd, F_GETFD) != -1;
    struct stat out, null;
    int to_null = fstat(STDOUT_FILENO, &out) == 0 && stat("/dev/null", &null) == 0 &&
                  out.st_rdev == null.st_rdev;

    FILE *f = fopen(argv[3], "w");
    if (!f) {
        buf_free(&input);
        buf_free(&err);
        return 1;
    }
    if (rc != 0)
        fprintf(f, "error: %s\n", buf_str(&err));
    else
        fprintf(f, "leader=%d stage_env=%d null_out=%d fds=%d bytes=%zu\n", getsid(0) == getpid(),
                getenv("VADE_WORKER_STAGE") != NULL, to_null, fds, input.len);
    fputs("end\n", f);
    fclose(f);
    buf_free(&input);
    buf_free(&err);
    return 0;
}

static char *wait_report(const char *path)
{
    char *text = NULL;
    for (int i = 0; i < 300; i++) {
        free(text);
        text = test_slurp(path);
        if (text && strstr(text, "end\n"))
            break;
        struct timespec ts = {0, 50 * 1000 * 1000};
        nanosleep(&ts, NULL);
    }
    return text;
}

static void test_detach(void)
{
    test_home_begin();

    /* Send more than a pipe holds, so proc_detach must wait for the worker to read. */
    size_t n = 1u << 20;
    char *big = xmalloc(n);
    memset(big, 'x', n);
    const char *const argv[] = {"vade_test", TEST_PROC_WORKER, "report", "report.txt", NULL};
    struct buf err = BUF_INIT;
    CHECK_INT(proc_detach(argv, big, n, &err), 0);
    CHECK_STR(buf_str(&err), "");

    /* A caller about to exec a shell must leave it no unknown child to wait for. */
    CHECK_INT(waitpid(-1, NULL, WNOHANG), -1);

    char *report = wait_report("report.txt");
    CHECK_STR(report, "leader=1 stage_env=0 null_out=1 fds=0 bytes=1048576\nend\n");
    free(report);

    /* Empty input is still a complete message. */
    const char *const empty[] = {"vade_test", TEST_PROC_WORKER, "report", "empty.txt", NULL};
    CHECK_INT(proc_detach(empty, "", 0, &err), 0);
    report = wait_report("empty.txt");
    CHECK(report && strstr(report, " bytes=0\n"));
    free(report);
    buf_free(&err);
    free(big);
    test_home_end();
}

static void test_detach_errors(void)
{
    test_home_begin();
    struct buf err = BUF_INIT;
    const char *const fail[] = {"vade_test", TEST_PROC_WORKER, "fail", NULL};
    CHECK_INT(proc_detach(fail, "input", 5, &err), -1);
    CHECK(err.len > 0);
    buf_reset(&err);

    /* A worker that never reads costs the caller a bounded wait and leaves no child behind. */
    size_t n = 1u << 20;
    char *big = xmalloc(n);
    memset(big, 'x', n);
    const char *const stall[] = {"vade_test", TEST_PROC_WORKER, "stall", NULL};
    long long start = now_ms();
    CHECK_INT(proc_detach(stall, big, n, &err), -1);
    CHECK(strstr(buf_str(&err), "read no input") != NULL);
    CHECK(now_ms() - start < 10000);
    CHECK_INT(waitpid(-1, NULL, WNOHANG), -1);
    free(big);
    buf_free(&err);
    test_home_end();
}

/* A worker must refuse input that arrived damaged, because a cut command is a wrong capture. */
static void test_worker_input(void)
{
    test_home_begin();
    struct buf exe = BUF_INIT;
    CHECK_INT(proc_exe_path(&exe), 0);
    CHECK(strstr(buf_str(&exe), "vade_test") != NULL);

    struct {
        uint64_t len;
        char text[4];
    } cut = {10, "abc"}, huge = {UINT64_MAX, ""};
    static const char short_header[] = "ab";
    const struct {
        const void *input;
        size_t len;
        const char *want;
    } cases[] = {
        {short_header, 2, "error: detached worker got no input\n"},
        {&cut, sizeof cut.len + 3, "error: detached worker input cut short at 3 of 10 bytes\n"},
        {&huge, sizeof huge.len, "error: detached worker input unreadable or over 2097152 bytes\n"},
    };

    setenv("VADE_WORKER_STAGE", "1", 1);
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        const char *argv[] = {exe.ptr, TEST_PROC_WORKER, "report", "bad.txt", NULL};
        struct proc p = {argv, cases[k].input, cases[k].len, 30};
        struct buf out = BUF_INIT, errout = BUF_INIT, err = BUF_INIT;
        int status;
        CHECK_INT(proc_run(&p, &out, &errout, &status, &err), 0);
        CHECK_INT(status, 0);
        char *report = test_slurp("bad.txt");
        CHECK(report && strncmp(report, cases[k].want, strlen(cases[k].want)) == 0);
        free(report);
        buf_free(&out);
        buf_free(&errout);
        buf_free(&err);
        setenv("VADE_WORKER_STAGE", "1", 1);
    }
    unsetenv("VADE_WORKER_STAGE");
    buf_free(&exe);
    test_home_end();
}

void suite_proc(void)
{
    RUN(test_table);
    RUN(test_large_io);
    RUN(test_errors);
    RUN(test_attach);
    RUN(test_attach_signals);
    RUN(test_attach_input);
    RUN(test_ignored_sigchld);
    RUN(test_detach);
    RUN(test_detach_errors);
    RUN(test_worker_input);
}
