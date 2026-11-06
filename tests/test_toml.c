#include "test.h"

#include "toml.h"

/* Each key as key=value, with strings in quotes. */
static void dump(const struct toml *t, struct buf *out)
{
    for (size_t k = 0; k < t->n; k++) {
        const struct toml_kv *kv = &t->kv[k];
        if (kv->type == TOML_STRING)
            buf_printf(out, "%s=\"%s\";", kv->key, kv->str);
        else if (kv->type == TOML_BOOL)
            buf_printf(out, "%s=%s;", kv->key, kv->num ? "true" : "false");
        else
            buf_printf(out, "%s=%lld;", kv->key, kv->num);
    }
}

static void test_parse(void)
{
    static const struct {
        const char *in;
        const char *want; /* the dump, or "!" and the error */
    } cases[] = {
        {"", ""},
        {"# only a comment\n\n", ""},
        {"model = \"anthropic:claude-haiku-5-5\"\n", "model=\"anthropic:claude-haiku-5-5\";"},
        {"a = 'C:\\path'  # literal\n", "a=\"C:\\path\";"},
        {"a = \"q\\\"\\\\\\n\\t\"", "a=\"q\"\\\n\t\";"},
        {"n = 42\nm = -7\r\nyes = true\nno = false", "n=42;m=-7;yes=true;no=false;"},
        {"[model]\nname = \"x\"\n[ other ]\nk-1 = 1\n", "model.name=\"x\";other.k-1=1;"},
        {"a", "!line 1: expected '='"},
        {" = 1", "!line 1: expected a key"},
        {"a = \"open", "!line 1: unterminated string"},
        {"a = 'open\n", "!line 1: unterminated string"},
        {"a = \"\\x\"", "!line 1: unsupported escape in string"},
        {"a = 1.5", "!line 1: invalid integer"},
        {"a = 99999999999999999999", "!line 1: invalid integer"},
        {"a = yes", "!line 1: expected a string, integer or boolean"},
        {"a = truex", "!line 1: expected a string, integer or boolean"},
        {"a = 1 2", "!line 1: unexpected text after value"},
        {"\n[t\n", "!line 2: expected ']'"},
        {"[]", "!line 1: expected a key"},
        {"a = 1\na = 2", "!line 2: duplicate key 'a'"},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct toml t;
        struct buf got = BUF_INIT, err = BUF_INIT;
        if (toml_parse(cases[k].in, &t, &err) == 0) {
            dump(&t, &got);
            toml_free(&t);
        } else {
            buf_printf(&got, "!%s", err.ptr);
        }
        CHECK_STR(buf_str(&got), cases[k].want);
        buf_free(&got);
        buf_free(&err);
    }
}

static void test_get(void)
{
    struct toml t;
    struct buf err = BUF_INIT;
    CHECK_INT(toml_parse("a = 1\n[s]\nb = 'x'\n", &t, &err), 0);
    CHECK_INT(toml_get(&t, "a")->num, 1);
    CHECK_STR(toml_get(&t, "s.b")->str, "x");
    CHECK(toml_get(&t, "b") == NULL);
    CHECK_INT(toml_get(&t, "s.b")->line, 3);
    toml_free(&t);
    buf_free(&err);
}

void suite_toml(void)
{
    RUN(test_parse);
    RUN(test_get);
}
