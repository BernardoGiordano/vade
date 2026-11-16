#ifndef VADE_TEST_H
#define VADE_TEST_H

#include "util.h"

#include <string.h>

/*
 * Minimal test harness. A suite calls RUN for each test; a failed CHECK
 * reports and lets the test continue.
 */

extern int test_failures;

void test_fail(const char *file, int line, const char *fmt, ...) VADE_PRINTF(3, 4);
void test_run(const char *name, void (*fn)(void));

#define RUN(fn) test_run(#fn, fn)

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond))                                                                               \
            test_fail(__FILE__, __LINE__, "%s", #cond);                                            \
    } while (0)

#define CHECK_STR(got, want)                                                                       \
    do {                                                                                           \
        const char *g_ = (got), *w_ = (want);                                                      \
        if (g_ && w_ ? strcmp(g_, w_) != 0 : g_ != w_)                                             \
            test_fail(__FILE__, __LINE__, "%s\n  got:  \"%s\"\n  want: \"%s\"", #got,              \
                      g_ ? g_ : "(null)", w_ ? w_ : "(null)");                                     \
    } while (0)

#define CHECK_INT(got, want)                                                                       \
    do {                                                                                           \
        long long g_ = (long long)(got), w_ = (long long)(want);                                   \
        if (g_ != w_)                                                                              \
            test_fail(__FILE__, __LINE__, "%s = %lld, want %lld", #got, g_, w_);                   \
    } while (0)

/* A fresh VADE_HOME for the current test, also the working directory, removed by test_home_end. */
const char *test_home_begin(void);
void test_home_end(void);

/* Write text to home/rel, creating directories; returns the full path in a static buffer. */
const char *test_file(const char *rel, const char *text);

/* Contents of path, or NULL. The caller frees it. */
char *test_slurp(const char *path);

/* tmpfile(), ending the run when there is no writable temporary directory. */
FILE *test_tmpfile(void);

/* Send stderr to a temporary file until test_stderr_end, which returns what arrived. */
void test_stderr_begin(void);
char *test_stderr_end(void);

/*
 * The in-memory model. Each call counts itself, keeps the prompt it was sent,
 * and answers with reply, or fails with fail when that is set. When answer is
 * set, it picks the reply instead, and a NULL from it fails with fail.
 */
struct fake_model {
    const char *reply;
    const char *fail;
    const char *(*answer)(const struct fake_model *f);
    const char *script; /* for answer to read */
    size_t calls;
    struct buf system; /* the last call's prompt */
    struct buf user;
};

/* Reset the in-memory model and route every model model_init builds through it until
   test_home_end. */
struct fake_model *test_model_begin(void);

/* The worker test_proc starts through proc_detach; main dispatches here on TEST_PROC_WORKER. */
#define TEST_PROC_WORKER "__proc-worker"
int test_proc_worker(char *const argv[]);

/* The asker test_term interrupts mid-prompt; main dispatches here on TEST_SECRET_WORKER. */
#define TEST_SECRET_WORKER "__secret-worker"
int test_secret_worker(char *const argv[]);

void suite_util(void);
void suite_lex(void);
void suite_sig(void);
void suite_redact(void);
void suite_analyze(void);
void suite_logdb(void);
void suite_capture(void);
void suite_shim(void);
void suite_cli(void);
void suite_status(void);
void suite_toml(void);
void suite_config(void);
void suite_proc(void);
void suite_entry(void);
void suite_card(void);
void suite_term(void);
void suite_kb(void);
void suite_lookup(void);
void suite_draft(void);
void suite_author(void);
void suite_harness(void);
void suite_hook(void);
void suite_install(void);
void suite_mcp(void);
void suite_digest(void);
void suite_data(void);
void suite_quiz(void);
void suite_sync(void);
void suite_complete(void);
void suite_worth(void);
void suite_doctor(void);

#endif
