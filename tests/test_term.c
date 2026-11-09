#include "test.h"

#include "proc.h"
#include "term.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

/* A stream to render into, described as a terminal or not. */
struct sink {
    FILE *f;
    struct term t;
};

static void sink_open(struct sink *s, int tty, int color, int width)
{
    s->f = test_tmpfile();
    term_open(&s->t, s->f);
    s->t.tty = tty;
    s->t.color = color;
    s->t.width = width;
}

static char *sink_read(struct sink *s)
{
    struct buf b = BUF_INIT;
    fflush(s->f);
    rewind(s->f);
    read_all(s->f, 1u << 20, &b);
    fclose(s->f);
    return buf_detach(&b);
}

#define B "\033[1m"
#define D "\033[2m"
#define H "\033[1;34m"
#define C "\033[36m"
#define R "\033[0m"

static void test_open(void)
{
    struct sink s;
    sink_open(&s, 0, 0, 0);
    struct term fresh;
    term_open(&fresh, s.f);
    CHECK_INT(fresh.tty, 0);
    CHECK_INT(fresh.color, 0);
    CHECK_INT(fresh.width, 0);
    CHECK_INT(fresh.height, 0);
    free(sink_read(&s));
}

static void test_lines(void)
{
    struct sink s;
    sink_open(&s, 0, 0, 0);
    s.t.home = "/home/u";
    term_say(&s.t, "wrote %d in /home/u/kb\n\n", 3);
    term_line(&s.t, "a\nb");
    term_status(&s.t, TONE_GOOD, TERM_WORD, "created", "%s", "git/x");
    term_status(&s.t, TONE_BAD, 2, "fail", "over its width");
    term_detail(&s.t, 4, "more");
    term_hint(&s.t, "vade x", "never on a pipe");
    term_raw(&s.t, "as is  \n\n");
    term_ask(&s.t, "go? ");
    char *got = sink_read(&s);
    CHECK_STR(got, "vade: wrote 3 in /home/u/kb\n"
                   "a\nb\n"
                   "created    git/x\n"
                   "fail  over its width\n"
                   "    more\n"
                   "as is  \n\n"
                   "go? ");
    free(got);

    sink_open(&s, 1, 1, 80);
    s.t.home = "/home/u/";
    term_say(&s.t, "wrote /home/u/kb, kept /home/user2 and '/home/u'");
    term_status(&s.t, TONE_BAD, 4, "fail", "x");
    term_status(&s.t, TONE_PLAIN, 4, "ok", "x");
    term_detail(&s.t, 2, "d");
    term_hint(&s.t, "vade x", "does y");
    term_ask(&s.t, "go? ");
    got = sink_read(&s);
    CHECK_STR(got, B "vade:" R " wrote ~/kb, kept /home/user2 and '~'\n"
                     "\033[31mfail" R "  x\n"
                     "ok    x\n"
                     "  " D "d" R "\n"
                     "  " C "vade x" R "  " D "does y" R "\n" D "go? " R);
    free(got);

    /* A home of / is no prefix worth hiding. */
    sink_open(&s, 1, 0, 0);
    s.t.home = "/";
    term_line(&s.t, "/etc");
    got = sink_read(&s);
    CHECK_STR(got, "/etc\n");
    free(got);
}

static void test_markdown(void)
{
    static const char md[] = "# vade digest\n"
                             "\n"
                             "## Gotchas\n"
                             "### tar -xzf a\n"
                             "see `x`, **bold `y`** and `open\r\n"
                             "\n"
                             "\n"
                             "- item `c`\n"
                             "```sh\n"
                             "make  -j8\n"
                             "```\n"
                             "1. one\n"
                             "\n"
                             "> a note, `quoted`\n";
    struct sink s;
    sink_open(&s, 0, 0, 0);
    term_markdown(&s.t, md);
    term_markdown(&s.t, "a line with no newline");
    term_markdown(&s.t, "");
    char *got = sink_read(&s);
    struct buf want = BUF_INIT;
    buf_printf(&want, "%sa line with no newline\n", md);
    CHECK_STR(got, want.ptr);
    buf_free(&want);
    free(got);

    /* A terminal sets the block apart, titles it in colour and dims a quoted note. */
    sink_open(&s, 1, 1, 0);
    term_markdown(&s.t, md);
    got = sink_read(&s);
    CHECK_STR(got, "\n" H "vade digest" R "\n"
                   "\n" B "Gotchas" R "\n\n" B "tar -xzf a" R "\n\n"
                   "see " C "x" R ", " B "bold " C "y" R B R " and `open\n"
                   "\n"
                   "- item " C "c" R "\n"
                   "  " C "make  -j8" R "\n"
                   "1. one\n"
                   "\n" D "a note, " C "quoted" R D R "\n"
                   "\n");
    free(got);

    /* Prose wraps at spaces, list items hang under their text, code never wraps. */
    static const char prose[] = "one two three four five six seven eight nine\n"
                                "- alpha beta gamma delta epsilon zeta eta theta\n"
                                "  12. iota kappa lambda mu nu xi omicron pi\n"
                                "```\n"
                                "a very long command line that stays on one line\n"
                                "```\n"
                                "unbroken_word_longer_than_the_terminal_width_here\n";
    sink_open(&s, 1, 0, 22);
    term_markdown(&s.t, prose);
    got = sink_read(&s);
    CHECK_STR(got, "\none two three four\nfive six seven eight\nnine\n"
                   "- alpha beta gamma\n  delta epsilon zeta\n  eta theta\n"
                   "  12. iota kappa\n      lambda mu nu xi\n      omicron pi\n"
                   "```\na very long command line that stays on one line\n```\n"
                   "unbroken_word_longer_than_the_terminal_width_here\n\n");
    free(got);

    sink_open(&s, 1, 1, 22);
    term_markdown(&s.t, "- `alpha` beta gamma delta epsilon\n");
    got = sink_read(&s);
    CHECK_STR(got, "\n- " C "alpha" R " beta gamma\n  delta epsilon\n\n");
    free(got);

    /* Too narrow to wrap well, so lines stay whole. */
    sink_open(&s, 1, 0, 8);
    term_markdown(&s.t, "one two three four five\n");
    got = sink_read(&s);
    CHECK_STR(got, "\none two three four five\n\n");
    free(got);

    /* Prose stops at 80 columns however wide the terminal is; a fence still does not wrap. */
    sink_open(&s, 1, 0, 200);
    term_markdown(&s.t, "a23456789 b23456789 c23456789 d23456789 e23456789 f23456789 g23456789 "
                        "h23456789 i23456789\n");
    got = sink_read(&s);
    CHECK_STR(got, "\na23456789 b23456789 c23456789 d23456789 e23456789 f23456789 g23456789 "
                   "h23456789\ni23456789\n\n");
    free(got);
}

static void test_pager(void)
{
    const char *home = test_home_begin();
    const char *was = getenv("PAGER");
    char *saved = was ? xstrdup(was) : NULL;
    struct buf paged = BUF_INIT;
    buf_printf(&paged, "%s/paged", home);

    /* Longer than the screen goes through the pager. */
    setenv("PAGER", "cat > paged", 1);
    struct sink s;
    sink_open(&s, 1, 0, 0);
    s.t.height = 3;
    term_markdown(&s.t, "a\nb\nc\nd\n");
    char *got = sink_read(&s);
    CHECK_STR(got, "");
    free(got);
    got = test_slurp(paged.ptr);
    CHECK_STR(got, "\na\nb\nc\nd\n\n");
    free(got);

    /* less, the default, is told to quit on a short text; a LESS of the user's own stays. */
    unsetenv("LESS");
    setenv("PAGER", "printf %s \"$LESS\" > less; cat > /dev/null", 1);
    sink_open(&s, 1, 0, 0);
    s.t.height = 3;
    term_markdown(&s.t, "a\nb\nc\nd\n");
    free(sink_read(&s));
    got = test_slurp("less");
    CHECK_STR(got, "FRX");
    free(got);
    CHECK(getenv("LESS") == NULL);
    setenv("LESS", "X", 1);
    sink_open(&s, 1, 0, 0);
    s.t.height = 3;
    term_markdown(&s.t, "a\nb\nc\nd\n");
    free(sink_read(&s));
    got = test_slurp("less");
    CHECK_STR(got, "X");
    free(got);
    unsetenv("LESS");

    /* Shorter text, an empty PAGER, a pager that cannot run and one a signal ends all print
       directly. */
    static const char *const pagers[] = {"cat > paged", "", "exit 127", "kill -9 $$"};
    static const char *const texts[] = {"a\n", "a\nb\nc\n", "a\nb\nc\n", "a\nb\nc\n"};
    for (size_t k = 0; k < ARRAY_LEN(pagers); k++) {
        struct buf want = BUF_INIT;
        setenv("PAGER", pagers[k], 1);
        sink_open(&s, 1, 0, 0);
        s.t.height = 3;
        term_markdown(&s.t, texts[k]);
        got = sink_read(&s);
        buf_printf(&want, "\n%s\n", texts[k]);
        CHECK_STR(got, want.ptr);
        buf_free(&want);
        free(got);
    }

    if (saved)
        setenv("PAGER", saved, 1);
    else
        unsetenv("PAGER");
    free(saved);
    buf_free(&paged);
    test_home_end();
}

static void test_pick(void)
{
    static const struct {
        const char *answer;
        int pick;
    } cases[] = {
        {"2\n", 1}, {" 3 \r\n", 2}, {"0\n", -1}, {"4\n", -1}, {"x\n", -1}, {"2x\n", -1}, {"", -1},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct sink s;
        FILE *in = test_tmpfile();
        fputs(cases[k].answer, in);
        rewind(in);
        sink_open(&s, 1, 0, 0);
        CHECK_INT(term_pick(&s.t, in, 3), cases[k].pick);
        char *got = sink_read(&s);
        CHECK_STR(got, *cases[k].answer ? "Pick one [1-3]: " : "Pick one [1-3]: \n");
        free(got);
        fclose(in);
    }
}

static void test_confirm(void)
{
    static const struct {
        const char *answer;
        int yes;
    } cases[] = {
        {"y\n", 1},          {" Yes \r\n", 1}, {"YES", 1},  {"\n", 0}, {"n\n", 0},
        {"yes please\n", 0}, {"yep\n", 0},     {"ya\n", 0}, {"", 0},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct sink s;
        FILE *in = test_tmpfile();
        fputs(cases[k].answer, in);
        rewind(in);
        sink_open(&s, 1, 0, 0);
        CHECK_INT(term_confirm(&s.t, in, "Write it?"), cases[k].yes);
        char *got = sink_read(&s);
        CHECK_STR(got, "Write it? [y/N] \n");
        free(got);
        fclose(in);
    }
}

static void test_key(void)
{
    static const struct {
        const char *answer;
        int key;
    } cases[] = {{"s\n", 's'}, {"  Q\n", 'q'}, {"x\n", 0}, {"\n", 0}, {"", 0}};
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct sink s;
        FILE *in = test_tmpfile();
        fputs(cases[k].answer, in);
        rewind(in);
        sink_open(&s, 1, 0, 0);
        CHECK_INT(term_key(&s.t, in, "Next? ", "sq"), cases[k].key);
        char *got = sink_read(&s);
        CHECK_STR(got, "Next? \n");
        free(got);
        fclose(in);
    }
}

/* Open a pseudo-terminal: its master end, and the path of its slave in name. */
static int pty_open(int *master, char *name, size_t cap)
{
    *master = posix_openpt(O_RDWR | O_NOCTTY);
    if (*master < 0)
        return -1;
    const char *slave = grantpt(*master) == 0 && unlockpt(*master) == 0 ? ptsname(*master) : NULL;
    if (!slave) {
        close(*master);
        return -1;
    }
    snprintf(name, cap, "%s", slave);
    return 0;
}

/* Whether the terminal at fd echoes, polled until it says want or a few seconds pass. */
static int echo_becomes(int fd, int want)
{
    struct termios tio;
    for (int i = 0; i < 500; i++) {
        if (tcgetattr(fd, &tio) == 0 && ((tio.c_lflag & ECHO) != 0) == want)
            return 1;
        struct timespec ts = {0, 10 * 1000 * 1000};
        nanosleep(&ts, NULL);
    }
    return 0;
}

int test_secret_worker(char *const argv[])
{
    struct term t;
    struct buf got = BUF_INIT;
    FILE *in = fopen(argv[2], "r"), *out = fopen("/dev/null", "w");
    if (!in || !out)
        return 2;
    term_open(&t, out);
    term_secret(&t, in, "secret: ", &got);
    buf_free(&got);
    fclose(in);
    fclose(out);
    return 0;
}

static void test_secret(void)
{
    struct sink s;
    struct buf got = BUF_INIT, exe = BUF_INIT;
    char name[256], sh[] = "/bin/sh", c[] = "-c",
                    typist[] = "while :; do printf 'hunter22\\n'; sleep 0.05; done",
                    worker[] = TEST_SECRET_WORKER;
    int master, ws = 0;
    pid_t pid;

    /* A file is no terminal, so nothing is asked. */
    FILE *in = test_tmpfile();
    sink_open(&s, 1, 0, 0);
    CHECK_INT(term_secret(&s.t, in, "secret: ", &got), 1);
    char *said = sink_read(&s);
    CHECK_STR(said, "");
    free(said);
    fclose(in);

    if (pty_open(&master, name, sizeof name) != 0) {
        test_fail(__FILE__, __LINE__, "no pseudo-terminal: %s", strerror(errno));
        return;
    }
    int slave = open(name, O_RDWR | O_NOCTTY);
    CHECK(slave >= 0 && echo_becomes(slave, 1));
    in = fdopen(slave, "r");

    /* The prompt drops what was typed before it, so the typist repeats the line. */
    char *typing[] = {sh, c, typist, NULL};
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, master, STDOUT_FILENO);
    CHECK_INT(posix_spawn(&pid, sh, &fa, NULL, typing, environ), 0);
    posix_spawn_file_actions_destroy(&fa);
    sink_open(&s, 1, 0, 0);
    CHECK_INT(term_secret(&s.t, in, "secret: ", &got), 0);
    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
    CHECK_STR(got.ptr, "hunter22\n");
    said = sink_read(&s);
    CHECK_STR(said, "secret: \n");
    free(said);
    CHECK(echo_becomes(slave, 1));

    /* A signal mid-prompt ends the asker, which turns echo back on first. */
    CHECK_INT(proc_exe_path(&exe), 0);
    char *asking[] = {exe.ptr, worker, name, NULL};
    sigset_t dfl;
    posix_spawnattr_t attr;
    sigemptyset(&dfl);
    sigaddset(&dfl, SIGTERM);
    posix_spawnattr_init(&attr);
    posix_spawnattr_setsigdefault(&attr, &dfl);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGDEF);
    CHECK_INT(posix_spawn(&pid, exe.ptr, NULL, &attr, asking, environ), 0);
    posix_spawnattr_destroy(&attr);
    CHECK(echo_becomes(slave, 0));
    kill(pid, SIGTERM);
    waitpid(pid, &ws, 0);
    CHECK(WIFSIGNALED(ws) && WTERMSIG(ws) == SIGTERM);
    CHECK(echo_becomes(slave, 1));

    fclose(in);
    close(master);
    buf_free(&got);
    buf_free(&exe);
}

static void test_table(void)
{
    struct term_table tb;
    term_table_init(&tb, 4);
    tb.head = 1;
    tb.right = 1;
    tb.cap[2] = 6;
    term_table_add(&tb, (const char *const[]){"N", "WHEN", "SIG", "EXAMPLE"});
    term_table_add(&tb,
                   (const char *const[]){"10", "today", "git:gc", "git gc --aggressive --prune"});
    term_table_add(&tb, (const char *const[]){"3", "née", "a-very-long-signature", NULL});

    struct sink s;
    sink_open(&s, 0, 0, 0);
    term_table_print(&s.t, &tb);
    char *got = sink_read(&s);
    CHECK_STR(got, " N  WHEN   SIG     EXAMPLE\n"
                   "10  today  git:gc  git gc --aggressive --prune\n"
                   " 3  née    a-very-long-signature\n");
    free(got);

    /* A terminal dims the header and cuts the last column to the width. */
    sink_open(&s, 1, 1, 34);
    term_table_print(&s.t, &tb);
    got = sink_read(&s);
    CHECK_STR(got, D " N  WHEN   SIG     EXAMPLE" R "\n"
                     "10  today  git:gc  git gc --agg...\n"
                     " 3  née    a-very-long-signature\n");
    free(got);
    term_table_free(&tb);

    term_table_init(&tb, 2);
    tb.indent = 2;
    term_table_add(&tb, (const char *const[]){"a", "one"});
    term_table_add(&tb, (const char *const[]){"bbb", "two"});
    sink_open(&s, 0, 0, 0);
    term_table_print(&s.t, &tb);
    got = sink_read(&s);
    CHECK_STR(got, "  a    one\n  bbb  two\n");
    free(got);
    term_table_free(&tb);

    /* Titles share the columns and leave their widths alone. */
    term_table_init(&tb, 2);
    tb.indent = 2;
    term_table_title(&tb, "a long section title:");
    term_table_add(&tb, (const char *const[]){"a", "one"});
    term_table_title(&tb, "next:");
    term_table_add(&tb, (const char *const[]){"bbb", "two"});
    sink_open(&s, 0, 0, 0);
    term_table_print(&s.t, &tb);
    got = sink_read(&s);
    CHECK_STR(got, "a long section title:\n  a    one\n\nnext:\n  bbb  two\n");
    free(got);
    sink_open(&s, 1, 1, 80);
    term_table_print(&s.t, &tb);
    got = sink_read(&s);
    static const char bold[] = B "a long section title:" R "\n";
    CHECK(strncmp(got, bold, strlen(bold)) == 0);
    free(got);
    term_table_free(&tb);

    term_table_init(&tb, 99);
    CHECK_INT(tb.cols, TERM_COLS);
    term_table_free(&tb);
}

void suite_term(void)
{
    RUN(test_open);
    RUN(test_lines);
    RUN(test_markdown);
    RUN(test_pager);
    RUN(test_pick);
    RUN(test_confirm);
    RUN(test_key);
    RUN(test_secret);
    RUN(test_table);
}
