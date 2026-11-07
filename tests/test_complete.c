#include "test.h"

#include "complete.h"

static const struct cli_command table[] = {
    {.group = CLI_LOOKUP, .usage = "<query>"},
    {.name = "write", .flags = {{"-n", "N", "n"}, {"--all", NULL, "a"}}, .dynamic = "sigs"},
    {.name = "shell-init", .words = "zsh bash"},
    {.name = "setup", .flags = {{"--yes", NULL, "y"}}, .words = "claude-code"},
    {.name = "index"},
    {.name = "--", .dynamic = "ids"},
    {.name = "__complete", .group = CLI_HIDDEN, .words = "x", .dynamic = "ids"},
};

static void test_script(void)
{
    static const struct {
        const char *shell;
        const char *has;
        int want;
    } cases[] = {
        {"bash", "complete -o default -F _vade vade\n", 1},
        {"bash", "done < <(_vade_words \"$cmd\")", 1},
        {"zsh", "compdef _vade vade\n", 1},
        {"zsh", "compadd -- $cands", 1},

        /* A command offers its words, then its options, then what vade adds. */
        {"zsh", "write)\n    printf '%s\\n' -n --all\n    '/opt/my vade' __complete sigs\n", 1},
        {"bash", "setup)\n    printf '%s\\n' claude-code --yes\n    ;;\n", 1},
        {"bash", "shell-init)\n    printf '%s\\n' zsh bash\n", 1},
        {"bash", "--)\n    '/opt/my vade' __complete ids\n", 1},

        /* The first word offers every command with a name that is not hidden. */
        {"bash",
         "printf '%s\\n' write shell-init setup index --\n    '/opt/my vade' __complete ids\n", 1},
        {"bash", "index)", 0},
        {"bash", "__complete)", 0},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct buf out = BUF_INIT;
        CHECK_INT(complete_script(cases[k].shell, "/opt/my vade", table, ARRAY_LEN(table), &out),
                  0);
        if ((strstr(out.ptr, cases[k].has) != NULL) != cases[k].want)
            test_fail(__FILE__, __LINE__, "%s: '%s' %s", cases[k].shell, cases[k].has,
                      cases[k].want ? "missing" : "present");
        buf_free(&out);
    }
    struct buf none = BUF_INIT;
    CHECK_INT(complete_script("fish", "vade", table, ARRAY_LEN(table), &none), -1);
    CHECK(none.ptr == NULL);
}

static void test_offered(void)
{
    static const int want[] = {0, 1, 1, 1, 1, 1, 0};
    for (size_t k = 0; k < ARRAY_LEN(table); k++)
        CHECK_INT(complete_offered(&table[k]), want[k]);
}

static void test_word_ok(void)
{
    static const struct {
        const char *word;
        int ok;
    } cases[] = {
        {"git/merge-branch", 1}, {"tshark::-Y,-r", 1}, {"", 0},       {"two words", 0},
        {"tab\there", 0},        {"new\nline", 0},     {"bell\a", 0}, {"caf\xc3\xa9", 1},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++)
        CHECK_INT(complete_word_ok(cases[k].word), cases[k].ok);
}

void suite_complete(void)
{
    RUN(test_script);
    RUN(test_offered);
    RUN(test_word_ok);
}
