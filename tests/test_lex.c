#include "test.h"

#include "lex.h"

#include <stdlib.h>

/* Tokens as [kind:text], kinds w s r h c. */
static char *dump(const char *src, int *incomplete)
{
    static const char kinds[] = "wsrhc";
    struct lexed lx;
    struct buf b = BUF_INIT;
    lex(src, strlen(src), &lx);
    for (size_t i = 0; i < lx.len; i++)
        buf_printf(&b, "[%c:%s]", kinds[lx.toks[i].kind], lx.toks[i].text);
    if (incomplete)
        *incomplete = lx.incomplete;
    lex_free(&lx);
    return buf_detach(&b);
}

static void test_tokens(void)
{
    static const struct {
        const char *src, *want;
    } cases[] = {
        {"git merge --no-ff main", "[w:git][w:merge][w:--no-ff][w:main]"},
        {"a&&b||c;d|e&", "[w:a][s:&&][w:b][s:||][w:c][s:;][w:d][s:|][w:e][s:&]"},
        {"a |& b ;; c", "[w:a][s:|&][w:b][s:;;][w:c]"},
        {"echo 'a b' \"c $HOME\" d\\ e", "[w:echo][w:a b][w:c $HOME][w:d e]"},
        {"echo '' \"\"", "[w:echo][w:][w:]"},
        {"printf $'a\\tb\\q'", "[w:printf][w:a\tb\\q]"},
        {"echo $\"loc\"", "[w:echo][w:loc]"},
        {"echo \"a\\\"b\\\\c\\$d\\x\"", "[w:echo][w:a\"b\\c$d\\x]"},
        {"echo $(date +%s) ${HOME} `id`", "[w:echo][w:$(date +%s)][w:${HOME}][w:`id`]"},
        {"echo \"$(printf ')')\" \"${x}\" \"`a\\`b`\"",
         "[w:echo][w:$(printf ')')][w:${x}][w:`a\\`b`]"},
        {"echo $((1+(2*3)))", "[w:echo][w:$((1+(2*3)))]"},
        {"cmd 2>&1 >out <in >>log &>all 10<x",
         "[w:cmd][r:2>&][w:1][r:>][w:out][r:<][w:in][r:>>][w:log][r:&>][w:all][r:10<][w:x]"},
        {"tr a b <<< word", "[w:tr][w:a][w:b][r:<<<][w:word]"},
        {"echo 2 3", "[w:echo][w:2][w:3]"},
        {"cat <<EOF\nhello\nEOF\necho done",
         "[w:cat][r:<<][w:EOF][s:\n][h:hello\n][w:echo][w:done]"},
        {"cat <<-END\n\tx\n\tEND\nls", "[w:cat][r:<<-][w:END][s:\n][h:\tx\n][w:ls]"},
        {"cat <<'E O' >f\n$x\nE O\n", "[w:cat][r:<<][w:E O][r:>][w:f][s:\n][h:$x\n]"},
        {"a <<X; b <<Y\n1\nX\n2\nY\n", "[w:a][r:<<][w:X][s:;][w:b][r:<<][w:Y][s:\n][h:1\n][h:2\n]"},
        {"cat <<EOF\nEOF\n", "[w:cat][r:<<][w:EOF][s:\n]"},
        {"ls # list\npwd", "[w:ls][c:# list][s:\n][w:pwd]"},
        {"echo a#b", "[w:echo][w:a#b]"},
        {"diff <(sort a) >(tee b)", "[w:diff][w:<(sort a)][w:>(tee b)]"},
        {"git \\\n  status", "[w:git][w:status]"},
        {"ab\\\ncd", "[w:abcd]"},
        {"(cd x; make)", "[s:(][w:cd][w:x][s:;][w:make][s:)]"},
        {"echo a\r\n", "[w:echo][w:a][s:\n]"},
        {"echo \\", "[w:echo][w:]"},
        {"", ""},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        int incomplete;
        char *got = dump(cases[k].src, &incomplete);
        CHECK_STR(got, cases[k].want);
        CHECK_INT(incomplete, 0);
        free(got);
    }
}

static void test_incomplete(void)
{
    static const struct {
        const char *src, *want;
    } cases[] = {
        {"echo 'abc", "[w:echo][w:abc]"},
        {"echo '", "[w:echo][w:]"},
        {"echo \"abc", "[w:echo][w:abc]"},
        {"echo $(foo", "[w:echo][w:$(foo]"},
        {"echo \"$(foo", "[w:echo][w:$(foo]"},
        {"echo `foo", "[w:echo][w:`foo]"},
        {"echo $'abc", "[w:echo][w:abc]"},
        {"cat <<EOF\nabc", "[w:cat][r:<<][w:EOF][s:\n][h:abc]"},
        {"cat <<EOF", "[w:cat][r:<<][w:EOF]"},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        int incomplete;
        char *got = dump(cases[k].src, &incomplete);
        CHECK_STR(got, cases[k].want);
        CHECK_INT(incomplete, 1);
        free(got);
    }
}

static void test_spans_and_flags(void)
{
    const char *src = "a  'b c' $x \"$(y)\" 2>e";
    struct lexed lx;
    lex(src, strlen(src), &lx);
    CHECK_INT(lx.len, 6);
    CHECK_INT(lx.toks[1].start, 3);
    CHECK_INT(lx.toks[1].end, 8);
    CHECK_INT(lx.toks[0].quoted, 0);
    CHECK_INT(lx.toks[1].quoted, 1);
    CHECK_INT(lx.toks[2].expands, 1);
    CHECK_INT(lx.toks[2].quoted, 0);
    CHECK_INT(lx.toks[3].expands, 1);
    CHECK_INT(lx.toks[3].quoted, 1);
    CHECK_INT(lx.toks[4].kind, TOK_REDIR);
    CHECK_INT(lx.toks[4].start, 19);
    CHECK_INT(lx.toks[5].end, strlen(src));
    lex_free(&lx);
    CHECK(lx.toks == NULL && lx.len == 0);
}

void suite_lex(void)
{
    RUN(test_tokens);
    RUN(test_incomplete);
    RUN(test_spans_and_flags);
}
