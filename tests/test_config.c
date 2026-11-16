#include "test.h"

#include "config.h"
#include "harness.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void test_parse(void)
{
    static const struct {
        const char *in;
        const char *err; /* NULL when it parses */
    } cases[] = {
        {"", NULL},
        {"model = \"exec:cat\"\nreview = true\nmodel_timeout = 5", NULL},
        {"modle = \"x\"", "line 1: unknown key 'modle'"},
        {"review = \"yes\"", "line 1: review must be true or false"},
        {"model = 1", "line 1: model must be a string"},
        {"model_timeout = true", "line 1: model_timeout must be an integer"},
        {"model_max_tokens = 0", "line 1: model_max_tokens must be positive"},
        {"[model]\nname = \"x\"", "line 2: unknown key 'model.name'"},
        {"model = ", "line 1: expected a string, integer or boolean"},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct config c;
        struct buf err = BUF_INIT;
        config_defaults(&c);
        int rc = config_parse(cases[k].in, &c, &err);
        CHECK_INT(rc, cases[k].err ? -1 : 0);
        if (cases[k].err)
            CHECK_STR(err.ptr, cases[k].err);
        config_free(&c);
        buf_free(&err);
    }
}

static void test_values(void)
{
    struct config c;
    struct buf err = BUF_INIT;
    config_defaults(&c);
    CHECK(c.model == NULL);
    CHECK_STR(c.curl, "curl");
    CHECK_STR(config_binary(&c, "claude"), "claude");
    CHECK_INT(c.resume, 1);
    CHECK_INT(c.model_max_tokens, 8192);
    CHECK_INT(c.model_timeout, 120);
    CHECK_INT(c.review, 0);
    CHECK_INT(c.project_review, 1);
    CHECK(c.digest_file == NULL);
    CHECK(c.kb == NULL);
    CHECK_INT(c.digest_shell, 0);
    CHECK_INT(config_parse("model = 'openai:llama3.2'\nmodel_url = \"http://localhost:1/v1\"\n"
                           "model_key_env = \"K\"\ncurl = \"/opt/curl\"\nmodel_max_tokens = 100\n"
                           "model_timeout = 9\nreview = true\nproject_review = false\n"
                           "model = 'exec:x'\n",
                           &c, &err),
              -1);
    CHECK_STR(err.ptr, "line 9: duplicate key 'model'");
    buf_reset(&err);
    CHECK_INT(config_parse("model = 'openai:llama3.2'\nmodel_url = \"http://localhost:1/v1\"\n"
                           "model_key_env = \"K\"\ncurl = \"/opt/curl\"\nmodel_max_tokens = 100\n"
                           "model_timeout = 9\nreview = true\nproject_review = false\n"
                           "claude = \"/opt/claude\"\npi = \"/opt/pi\"\nresume = false\n"
                           "digest_file = \"~/d.md\"\ndigest_shell = true\nkb = \"~/Notes/vade\"\n",
                           &c, &err),
              0);
    CHECK_STR(c.kb, "~/Notes/vade");
    CHECK_STR(config_binary(&c, "claude"), "/opt/claude");
    CHECK_STR(config_binary(&c, "pi"), "/opt/pi");
    CHECK_STR(config_binary(&c, "codex"), "codex");
    CHECK_INT(c.resume, 0);
    CHECK_STR(c.digest_file, "~/d.md");
    CHECK_INT(c.digest_shell, 1);
    CHECK_STR(c.model, "openai:llama3.2");
    CHECK_STR(c.model_url, "http://localhost:1/v1");
    CHECK_STR(c.model_key_env, "K");
    CHECK_STR(c.curl, "/opt/curl");
    CHECK_INT(c.model_max_tokens, 100);
    CHECK_INT(c.model_timeout, 9);
    CHECK_INT(c.review, 1);
    CHECK_INT(c.project_review, 0);
    config_free(&c);

    /* The template parses to the defaults: every key in it is commented out. */
    config_defaults(&c);
    CHECK_INT(config_parse(config_template, &c, &err), 0);
    CHECK(c.model == NULL);
    CHECK_INT(c.resume, 1);
    config_free(&c);

    /* The template names the program of every row, and only a row's program is a key. */
    for (size_t k = 0; harness_at(k); k++) {
        if (!harness_at(k)->binary)
            continue;
        struct buf line = BUF_INIT;
        buf_printf(&line, "# %s = \"%s\"\n", harness_at(k)->binary, harness_at(k)->binary);
        CHECK(strstr(config_template, line.ptr) != NULL);
        buf_free(&line);
    }
    config_defaults(&c);
    buf_reset(&err);
    CHECK_INT(config_parse("pi = 3\n", &c, &err), -1);
    CHECK_STR(err.ptr, "line 1: pi must be a string");
    buf_reset(&err);
    CHECK_INT(config_parse("cursor = \"/opt/cursor\"\n", &c, &err), -1);
    CHECK_STR(err.ptr, "line 1: unknown key 'cursor'");
    config_free(&c);
    buf_free(&err);
}

static void test_load(void)
{
    struct config c;
    struct buf err = BUF_INIT;
    test_home_begin();
    CHECK_INT(config_load(&c, &err), 0);
    CHECK(c.model == NULL);
    config_free(&c);

    test_file("config.toml", "model = \"exec:cat\"\n");
    CHECK_INT(config_load(&c, &err), 0);
    CHECK_STR(c.model, "exec:cat");
    config_free(&c);

    const char *path = test_file("config.toml", "model = 3\n");
    CHECK_INT(config_load(&c, &err), -1);
    CHECK(strstr(err.ptr, "config.toml: line 1: model must be a string") != NULL);
    config_free(&c);

    /* A failed load keeps nothing, not even what parsed before the error, and needs no free. */
    test_file("config.toml", "claude = \"/opt/claude\"\nbogus = 1\n");
    CHECK_INT(config_load(&c, &err), -1);
    CHECK(c.curl == NULL && c.binaries.n == 0);
    CHECK_STR(config_binary(&c, "claude"), "claude");

    buf_reset(&err);
    chmod(path, 0);
    if (getuid() != 0) {
        CHECK_INT(config_load(&c, &err), -1);
        CHECK(strstr(err.ptr, "Permission denied") != NULL);
        config_free(&c);
    }
    chmod(path, 0644);

    buf_reset(&err);
    char big[70000];
    memset(big, '#', sizeof big - 1);
    big[sizeof big - 1] = '\0';
    test_file("config.toml", big);
    CHECK_INT(config_load(&c, &err), -1);
    CHECK(strstr(err.ptr, "too large") != NULL);
    config_free(&c);
    test_home_end();

    buf_reset(&err);
    char *home = getenv("HOME") ? xstrdup(getenv("HOME")) : NULL;
    unsetenv("HOME");
    CHECK_INT(config_load(&c, &err), -1);
    config_free(&c);
    if (home)
        setenv("HOME", home, 1);
    free(home);
    buf_free(&err);
}

static void test_path(void)
{
    static const struct {
        const char *value;
        const char *want; /* after the home directory; NULL for an error */
        const char *error;
    } cases[] = {
        {"~/Notes/vade", "/Notes/vade", NULL},
        {"~/Notes/vade/", "/Notes/vade", NULL},
        {"~/", "", NULL},
        {"relative/kb", NULL, "kb must be an absolute path: relative/kb"},
        {"~user/kb", NULL, "kb must be an absolute path: ~user/kb"},
        {"", NULL, "kb must be an absolute path: "},
    };
    const char *home = test_home_begin();
    char *saved = getenv("HOME") ? xstrdup(getenv("HOME")) : NULL;
    setenv("HOME", home, 1);
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct buf out = BUF_INIT, err = BUF_INIT, want = BUF_INIT;
        int rc = config_path("kb", cases[k].value, &out, &err);
        if (cases[k].want) {
            buf_printf(&want, "%s%s", home, cases[k].want);
            CHECK_INT(rc, 0);
            CHECK_STR(buf_str(&out), want.ptr);
        } else {
            CHECK_INT(rc, -1);
            CHECK_STR(buf_str(&err), cases[k].error);
        }
        buf_free(&out);
        buf_free(&err);
        buf_free(&want);
    }

    /* An absolute path stands as written, but for trailing slashes, and / stays itself. */
    struct buf out = BUF_INIT, err = BUF_INIT;
    CHECK_INT(config_path("kb", "/srv/kb//", &out, &err), 0);
    CHECK_STR(out.ptr, "/srv/kb");
    buf_reset(&out);
    CHECK_INT(config_path("kb", "/", &out, &err), 0);
    CHECK_STR(out.ptr, "/");

    unsetenv("HOME");
    CHECK_INT(config_path("digest_file", "~/d.md", &out, &err), -1);
    CHECK_STR(err.ptr, "digest_file starts with ~/, and HOME is not set");
    if (saved)
        setenv("HOME", saved, 1);
    free(saved);
    buf_free(&out);
    buf_free(&err);
    test_home_end();
}

void suite_config(void)
{
    RUN(test_parse);
    RUN(test_values);
    RUN(test_load);
    RUN(test_path);
}
