#include "test.h"

#include <ftw.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

int test_failures;

static int tests_run, tests_failed;
static const char *current, *filter;
static char home[1024];

void test_fail(const char *file, int line, const char *fmt, ...)
{
    va_list ap;
    test_failures++;
    fprintf(stderr, "%s:%d: %s: ", file, line, current);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

void test_run(const char *name, void (*fn)(void))
{
    if (filter && !strstr(name, filter))
        return;
    int before = test_failures;
    current = name;
    fn();
    tests_run++;
    if (test_failures != before)
        tests_failed++;
}

static int remove_entry(const char *path, const struct stat *sb, int flag, struct FTW *ftw)
{
    (void)sb;
    (void)flag;
    (void)ftw;
    return remove(path);
}

const char *test_home_begin(void)
{
    const char *tmp = getenv("TMPDIR");
    snprintf(home, sizeof home, "%s/vade-test-XXXXXX", tmp && *tmp ? tmp : "/tmp");
    if (!mkdtemp(home)) {
        perror("mkdtemp");
        exit(2);
    }
    setenv("VADE_HOME", home, 1);
    return home;
}

void test_home_end(void)
{
    nftw(home, remove_entry, 16, FTW_DEPTH | FTW_PHYS);
    unsetenv("VADE_HOME");
}

int main(int argc, char *argv[])
{
    filter = argc > 1 ? argv[1] : NULL;
    setenv("TZ", "UTC", 1);
    tzset();
    unsetenv("VADE_SHELL");
    unsetenv("VADE_AGENT");
    unsetenv("VADE_SESSION");

    suite_util();
    suite_lex();
    suite_sig();
    suite_redact();
    suite_analyze();
    suite_logdb();
    suite_capture();
    suite_shim();
    suite_cli();

    printf("%d tests, %d failed\n", tests_run, tests_failed);
    return tests_failed ? 1 : 0;
}
