#include "test.h"

#include "term.h"

#include <stdlib.h>

/* A stream to render into, described as a terminal or not. */
struct sink {
    FILE *f;
    struct term t;
};

static void sink_open(struct sink *s, int tty, int color, int width)
{
    s->f = tmpfile();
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
                             "1. one\n";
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

    sink_open(&s, 1, 1, 0);
    term_markdown(&s.t, md);
    got = sink_read(&s);
    CHECK_STR(got, B "vade digest" R "\n"
                     "\n" H "Gotchas" R "\n" B "tar -xzf a" R "\n"
                     "see " C "x" R ", " B "bold " C "y" R B R " and `open\n"
                     "\n"
                     "- item " C "c" R "\n"
                     "  " C "make  -j8" R "\n"
                     "1. one\n");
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
    CHECK_STR(got, "one two three four\nfive six seven eight\nnine\n"
                   "- alpha beta gamma\n  delta epsilon zeta\n  eta theta\n"
                   "  12. iota kappa\n      lambda mu nu xi\n      omicron pi\n"
                   "```\na very long command line that stays on one line\n```\n"
                   "unbroken_word_longer_than_the_terminal_width_here\n");
    free(got);

    sink_open(&s, 1, 1, 22);
    term_markdown(&s.t, "- `alpha` beta gamma delta epsilon\n");
    got = sink_read(&s);
    CHECK_STR(got, "- " C "alpha" R " beta gamma\n  delta epsilon\n");
    free(got);

    /* Too narrow to wrap well, so lines stay whole. */
    sink_open(&s, 1, 0, 8);
    term_markdown(&s.t, "one two three four five\n");
    got = sink_read(&s);
    CHECK_STR(got, "one two three four five\n");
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
    CHECK_STR(got, "a\nb\nc\nd\n");
    free(got);

    /* Shorter text, an empty PAGER and a pager that cannot run all print directly. */
    static const char *const pagers[] = {"cat > paged", "", "exit 127"};
    static const char *const texts[] = {"a\n", "a\nb\nc\n", "a\nb\nc\n"};
    for (size_t k = 0; k < ARRAY_LEN(pagers); k++) {
        setenv("PAGER", pagers[k], 1);
        sink_open(&s, 1, 0, 0);
        s.t.height = 3;
        term_markdown(&s.t, texts[k]);
        got = sink_read(&s);
        CHECK_STR(got, texts[k]);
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
        FILE *in = tmpfile();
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
        FILE *in = tmpfile();
        fputs(cases[k].answer, in);
        rewind(in);
        sink_open(&s, 1, 0, 0);
        CHECK_INT(term_confirm(&s.t, in, "Write it?"), cases[k].yes);
        char *got = sink_read(&s);
        CHECK_STR(got, *cases[k].answer ? "Write it? [y/N] " : "Write it? [y/N] \n");
        free(got);
        fclose(in);
    }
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
    RUN(test_table);
}
