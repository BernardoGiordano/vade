#include "test.h"

#include "cli.h"
#include "draft.h"
#include "shim.h"

#include <ftw.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

int test_failures;

static int tests_run, tests_failed;
static const char *current, *filter;
static char home[1024], saved_cwd[1024], saved_home[1024];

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

    /* A real Codex on this machine must not show up in any test. */
    char codex[1100];
    snprintf(codex, sizeof codex, "%s/codex", home);
    setenv("CODEX_HOME", codex, 1);

    /* Nor a real pi. */
    char pi[1100];
    snprintf(pi, sizeof pi, "%s/pi", home);
    setenv("PI_CODING_AGENT_DIR", pi, 1);

    /* Nor a real OpenCode. */
    char opencode[1100];
    snprintf(opencode, sizeof opencode, "%s/opencode", home);
    setenv("OPENCODE_CONFIG_DIR", opencode, 1);

    /* Nor a real reader, whose home only HOME moves. HOME/.vade must not be the test's project. */
    char user[1100];
    snprintf(user, sizeof user, "%s/home", home);
    snprintf(saved_home, sizeof saved_home, "%s", getenv("HOME") ? getenv("HOME") : "");
    if (mkdir(user, 0700) != 0) {
        perror("mkdir");
        exit(2);
    }
    setenv("HOME", user, 1);
    if (!getcwd(saved_cwd, sizeof saved_cwd) || chdir(home) != 0) {
        perror("chdir");
        exit(2);
    }
    return home;
}

static struct fake_model fake;

static void fake_reset(void)
{
    buf_free(&fake.system);
    buf_free(&fake.user);
    memset(&fake, 0, sizeof fake);
}

static int fake_complete(const struct model *m, const char *system, const char *user,
                         struct buf *reply, struct buf *err)
{
    struct fake_model *f = m->ctx;
    f->calls++;
    buf_reset(&f->system);
    buf_puts(&f->system, system);
    buf_reset(&f->user);
    buf_puts(&f->user, user);
    const char *text = f->answer ? f->answer(f) : f->fail ? NULL : f->reply;
    if (!text) {
        buf_puts(err, f->fail ? f->fail : "the fake model has no reply");
        return -1;
    }
    buf_puts(reply, text);
    return 0;
}

struct fake_model *test_model_begin(void)
{
    fake_reset();
    model_intercept(fake_complete, &fake);
    return &fake;
}

void test_home_end(void)
{
    model_intercept(NULL, NULL);
    fake_reset();
    if (chdir(saved_cwd) != 0)
        perror("chdir");
    nftw(home, remove_entry, 16, FTW_DEPTH | FTW_PHYS);
    unsetenv("VADE_HOME");
    unsetenv("CODEX_HOME");
    unsetenv("PI_CODING_AGENT_DIR");
    unsetenv("OPENCODE_CONFIG_DIR");
    unsetenv("CLAUDE_CONFIG_DIR");
    setenv("HOME", saved_home, 1);
}

const char *test_file(const char *rel, const char *text)
{
    static char path[2048];
    snprintf(path, sizeof path, "%s/%s", home, rel);
    char *slash = strrchr(path, '/');
    *slash = '\0';
    mkdir_p(path, 0755);
    *slash = '/';
    FILE *f = fopen(path, "w");
    if (!f) {
        perror(path);
        exit(2);
    }
    fputs(text, f);
    fclose(f);
    return path;
}

FILE *test_tmpfile(void)
{
    FILE *f = tmpfile();
    if (!f) {
        perror("tmpfile");
        exit(2);
    }
    return f;
}

static FILE *stderr_file;
static int stderr_saved = -1;

void test_stderr_begin(void)
{
    fflush(stderr);
    stderr_file = test_tmpfile();
    stderr_saved = dup(STDERR_FILENO);
    dup2(fileno(stderr_file), STDERR_FILENO);
}

char *test_stderr_end(void)
{
    struct buf b = BUF_INIT;
    fflush(stderr);
    dup2(stderr_saved, STDERR_FILENO);
    close(stderr_saved);
    stderr_saved = -1;
    rewind(stderr_file);
    read_all(stderr_file, 1u << 20, &b);
    fclose(stderr_file);
    stderr_file = NULL;
    return buf_detach(&b);
}

char *test_slurp(const char *path)
{
    struct buf b = BUF_INIT;
    if (read_file(path, 1u << 24, &b) != 0) {
        buf_free(&b);
        return NULL;
    }
    return buf_detach(&b);
}

int main(int argc, char *argv[])
{
    /* proc_detach runs this executable again for hooks and the shim, as it does vade itself. */
    if (argc > 1 && strcmp(argv[1], CLI_HOOK_WORKER) == 0)
        return cli_main(argc, argv, stdin, stdout, stderr);
    if (argc > 1 && strcmp(argv[1], SHIM_WORKER_ARG) == 0)
        return shim_worker(argv);
    if (argc > 1 && strcmp(argv[1], TEST_PROC_WORKER) == 0)
        return test_proc_worker(argv);
    if (argc > 2 && strcmp(argv[1], TEST_SECRET_WORKER) == 0)
        return test_secret_worker(argv);

    filter = argc > 1 ? argv[1] : NULL;
    setenv("TZ", "UTC", 1);
    tzset();
    unsetenv("VADE_SHELL");
    unsetenv("VADE_AGENT");
    unsetenv("VADE_SESSION");
    unsetenv("NO_COLOR");
    unsetenv("VADE_DISABLE");
    unsetenv("CLAUDE_PROJECT_DIR");
    unsetenv("CLAUDE_CONFIG_DIR");
    unsetenv("CODEX_HOME");
    unsetenv("PI_CODING_AGENT_DIR");
    unsetenv("OPENCODE_CONFIG_DIR");
    unsetenv("XDG_CONFIG_HOME");

    /* git must not read the developer's configuration, and needs an identity to commit. */
    setenv("GIT_CONFIG_GLOBAL", "/dev/null", 1);
    setenv("GIT_CONFIG_NOSYSTEM", "1", 1);
    setenv("GIT_AUTHOR_NAME", "vade test", 1);
    setenv("GIT_AUTHOR_EMAIL", "test@vade.invalid", 1);
    setenv("GIT_COMMITTER_NAME", "vade test", 1);
    setenv("GIT_COMMITTER_EMAIL", "test@vade.invalid", 1);

    suite_util();
    suite_term();
    suite_lex();
    suite_sig();
    suite_redact();
    suite_analyze();
    suite_logdb();
    suite_capture();
    suite_shim();
    suite_toml();
    suite_config();
    suite_proc();
    suite_entry();
    suite_card();
    suite_kb();
    suite_lookup();
    suite_draft();
    suite_author();
    suite_harness();
    suite_hook();
    suite_install();
    suite_mcp();
    suite_worth();
    suite_digest();
    suite_data();
    suite_quiz();
    suite_sync();
    suite_complete();
    suite_doctor();
    suite_status();
    suite_cli();

    printf("%d tests, %d failed\n", tests_run, tests_failed);
    return tests_failed ? 1 : 0;
}
