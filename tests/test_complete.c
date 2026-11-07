#include "test.h"

#include "complete.h"

static void test_script(void)
{
    static const struct {
        const char *shell;
        const char *has;
    } cases[] = {
        {"bash", "complete -o default -F _vade vade\n"},
        {"bash", "done < <(_vade_words \"$cmd\")"},
        {"zsh", "compdef _vade vade\n"},
        {"zsh", "compadd -- $cands"},
        {"zsh", "write)\n    printf '%s\\n' -n --all --session --project --dry-run\n"
                "    '/opt/my vade' __complete sigs\n"},
        {"bash", "--)\n    '/opt/my vade' __complete ids\n"},
        {"bash", "shell-init)\n    printf '%s\\n' zsh bash\n"},
        {"bash", " digest "},
        {"bash", " quiz "},
        {"bash", " sync "},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct buf out = BUF_INIT;
        CHECK_INT(complete_script(cases[k].shell, "/opt/my vade", &out), 0);
        CHECK(strstr(out.ptr, cases[k].has) != NULL);
        buf_free(&out);
    }
    struct buf none = BUF_INIT;
    CHECK_INT(complete_script("fish", "vade", &none), -1);
    CHECK(none.ptr == NULL);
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
    RUN(test_word_ok);
}
