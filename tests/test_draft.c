#include "test.h"

#include "draft.h"

#include <stdlib.h>
#include <sys/stat.h>

/* Stands in for curl: records its argv and config, then plays back a canned reply. */
static const char fake_curl[] =
    "#!/bin/sh\n"
    "printf '%s\\n' \"$@\" > \"$VADE_HOME/curl.argv\"\n"
    "cat > \"$VADE_HOME/curl.config\"\n"
    "cat \"$VADE_HOME/curl.reply\"\n"
    "printf '\\n%s' \"$(cat \"$VADE_HOME/curl.status\")\"\n"
    "[ -f \"$VADE_HOME/curl.fail\" ] && { echo 'curl: (6) no host' >&2; "
    "exit 6; }\n"
    "exit 0\n";

static void test_init(void)
{
    static const struct {
        const char *model, *url, *key_env;
        int rc;
        enum model_kind kind;
        const char *name, *want_url, *want_key;
        const char *err;
    } cases[] = {
        {NULL, NULL, NULL, 1, MODEL_EXEC, NULL, NULL, NULL, NULL},
        {"", NULL, NULL, 1, MODEL_EXEC, NULL, NULL, NULL, NULL},
        {"exec:cat -n", NULL, NULL, 0, MODEL_EXEC, "cat -n", NULL, NULL, NULL},
        {"anthropic:claude-haiku-5-5", NULL, NULL, 0, MODEL_ANTHROPIC, "claude-haiku-5-5",
         ANTHROPIC_URL, "ANTHROPIC_API_KEY", NULL},
        {"openai:llama3.2", "http://localhost:11434/v1/chat/completions", "NONE", 0, MODEL_OPENAI,
         "llama3.2", "http://localhost:11434/v1/chat/completions", "NONE", NULL},
        {"openai:gpt", NULL, NULL, 0, MODEL_OPENAI, "gpt", OPENAI_URL, "OPENAI_API_KEY", NULL},
        {"claude-haiku", NULL, NULL, -1, MODEL_EXEC, NULL, NULL, NULL,
         "model 'claude-haiku' must start with anthropic:, openai: or exec:"},
        {"gemini:x", NULL, NULL, -1, MODEL_EXEC, NULL, NULL, NULL,
         "model 'gemini:x' must start with anthropic:, openai: or exec:"},
        {"anthropic:", NULL, NULL, -1, MODEL_EXEC, NULL, NULL, NULL,
         "model 'anthropic:' names no model or command after the colon"},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct config c;
        struct model m;
        struct buf err = BUF_INIT;
        config_defaults(&c);
        c.model = cases[k].model ? xstrdup(cases[k].model) : NULL;
        c.model_url = cases[k].url ? xstrdup(cases[k].url) : NULL;
        c.model_key_env = cases[k].key_env ? xstrdup(cases[k].key_env) : NULL;
        int rc = model_init(&m, &c, &err);
        CHECK_INT(rc, cases[k].rc);
        if (rc == 0) {
            CHECK_INT(m.kind, cases[k].kind);
            CHECK_STR(m.name, cases[k].name);
            CHECK_STR(m.url, cases[k].want_url);
            CHECK_STR(m.key_env, cases[k].want_key);
            CHECK_INT(m.timeout, 120);
        }
        if (cases[k].err)
            CHECK_STR(err.ptr, cases[k].err);
        model_free(&m);
        config_free(&c);
        buf_free(&err);
    }
}

static void test_curl_option(void)
{
    struct buf b = BUF_INIT;
    model_curl_option(&b, "data-binary", "{\"a\":\"x\\ny\"}\n\t\r");
    CHECK_STR(b.ptr, "data-binary = \"{\\\"a\\\":\\\"x\\\\ny\\\"}\\n\\t\\r\"\n");
    buf_free(&b);
}

static struct model exec_model(const char *cmd)
{
    struct config c;
    struct model m;
    struct buf err = BUF_INIT;
    config_defaults(&c);
    c.model = xstrdup(cmd);
    c.model_timeout = 10;
    CHECK_INT(model_init(&m, &c, &err), 0);
    config_free(&c);
    buf_free(&err);
    return m;
}

static void test_exec(void)
{
    test_home_begin();
    struct buf reply = BUF_INIT, err = BUF_INIT;
    struct model m = exec_model("exec:tr a-z A-Z");
    CHECK_INT(model_complete(&m, "sys", "user", &reply, &err), 0);
    CHECK_STR(reply.ptr, "SYS\n\nUSER");
    model_free(&m);

    buf_reset(&reply);
    m = exec_model("exec:echo bad model >&2; exit 4");
    CHECK_INT(model_complete(&m, "s", "u", &reply, &err), -1);
    CHECK_STR(err.ptr, "model command exited with status 4: bad model");
    model_free(&m);

    buf_reset(&err);
    m = exec_model("exec:exit 1");
    CHECK_INT(model_complete(&m, "s", "u", &reply, &err), -1);
    CHECK_STR(err.ptr, "model command exited with status 1");
    model_free(&m);
    buf_free(&reply);
    buf_free(&err);
    test_home_end();
}

/* A transport that answers with its context, the model key and the prompt it was sent. */
static int echo_transport(const struct model *m, const char *system, const char *user,
                          struct buf *reply, struct buf *err)
{
    (void)err;
    buf_printf(reply, "%s|%s|%s|%s", (const char *)m->ctx, m->spec, system, user);
    return 0;
}

static void test_intercept(void)
{
    test_home_begin();
    static char tag[] = "supplied";
    struct buf reply = BUF_INIT, err = BUF_INIT;

    /* A supplied transport stands in for any kind's adapter, and no process starts. */
    model_intercept(echo_transport, tag);
    struct model m = exec_model("anthropic:m");
    CHECK_INT(model_complete(&m, "sys", "user", &reply, &err), 0);
    CHECK_STR(reply.ptr, "supplied|anthropic:m|sys|user");
    model_free(&m);

    /* NULL gives each kind its adapter back. */
    model_intercept(NULL, NULL);
    buf_reset(&reply);
    m = exec_model("exec:echo adapter");
    CHECK(m.ctx == NULL);
    CHECK_INT(model_complete(&m, "s", "u", &reply, &err), 0);
    CHECK_STR(reply.ptr, "adapter\n");
    model_free(&m);
    buf_free(&reply);
    buf_free(&err);
    test_home_end();
}

static void test_http(void)
{
    static const struct {
        const char *model;
        const char *key;   /* value of VADE_TEST_KEY, or NULL */
        const char *reply; /* the response body */
        const char *status;
        int fail; /* curl itself fails */
        int rc;
        const char *want; /* the reply text, or a substring of the error */
    } cases[] = {
        {"anthropic:m", "sk-test",
         "{\"content\":[{\"type\":\"thinking\",\"thinking\":\"\"},{\"type\":\"text\",\"text\":"
         "\"Hello \"},{\"type\":\"text\",\"text\":\"there\"}],\"stop_reason\":\"end_turn\"}",
         "200", 0, 0, "Hello there"},
        {"anthropic:m", NULL, "{}", "200", 0, -1,
         "VADE_TEST_KEY is not set; it holds the API key for anthropic:m"},
        {"anthropic:m", "sk-test", "{\"error\":{\"message\":\"invalid x-api-key\"}}", "401", 0, -1,
         "returned HTTP 401: invalid x-api-key"},
        {"anthropic:m", "sk-test", "<html>bad gateway</html>", "502", 0, -1,
         "returned HTTP 502: <html>bad gateway</html>"},
        {"anthropic:m", "sk-test",
         "{\"content\":[{\"type\":\"text\",\"text\":\"cut\"}],\"stop_reason\":\"max_tokens\"}",
         "200", 0, -1, "raise model_max_tokens"},
        {"anthropic:m", "sk-test", "{\"content\":[],\"stop_reason\":\"refusal\"}", "200", 0, -1,
         "the model declined"},
        {"anthropic:m", "sk-test", "{\"content\":[]}", "200", 0, -1, "returned no text"},
        {"anthropic:m", "sk-test", "{}", "200", 1, -1, "exited with status 6: curl: (6) no host"},
        {"openai:llama", NULL,
         "{\"choices\":[{\"message\":{\"content\":\"local reply\"},\"finish_reason\":\"stop\"}]}",
         "200", 0, 0, "local reply"},
        {"openai:gpt", "sk-openai",
         "{\"choices\":[{\"message\":{\"content\":\"x\"},\"finish_reason\":\"length\"}]}", "200", 0,
         -1, "raise model_max_tokens"},
        {"openai:gpt", "sk-openai", "{\"error\":{\"message\":\"no such model\"}}", "404", 0, -1,
         "returned HTTP 404: no such model"},
        {"openai:gpt", "sk-openai", "{}", "x", 0, -1, "carries no HTTP status"},
    };
    const char *home = test_home_begin();
    const char *curl = test_file("fake-curl", fake_curl);
    chmod(curl, 0755);
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct config c;
        struct model m;
        struct buf reply = BUF_INIT, err = BUF_INIT, path = BUF_INIT;
        config_defaults(&c);
        free(c.curl);
        buf_printf(&path, "%s/fake-curl", home);
        c.curl = buf_detach(&path);
        c.model = xstrdup(cases[k].model);
        c.model_key_env = xstrdup("VADE_TEST_KEY");
        if (cases[k].key)
            setenv("VADE_TEST_KEY", cases[k].key, 1);
        else
            unsetenv("VADE_TEST_KEY");
        test_file("curl.reply", cases[k].reply);
        test_file("curl.status", cases[k].status);
        if (cases[k].fail)
            test_file("curl.fail", "");
        else
            remove(test_file("curl.fail", ""));
        CHECK_INT(model_init(&m, &c, &err), 0);
        int rc = model_complete(&m, "the system", "the \"user\"\nprompt", &reply, &err);
        if (rc != cases[k].rc || !strstr(rc == 0 ? reply.ptr : err.ptr, cases[k].want))
            test_fail(__FILE__, __LINE__, "case %zu: rc %d, reply '%s', err '%s'", k, rc,
                      buf_str(&reply), buf_str(&err));
        model_free(&m);
        config_free(&c);
        buf_free(&reply);
        buf_free(&err);
    }
    unsetenv("VADE_TEST_KEY");

    /* The last anthropic run: the key went to curl's stdin, never to its argv. */
    struct buf p = BUF_INIT;
    buf_printf(&p, "%s/curl.argv", home);
    char *argv = test_slurp(p.ptr);
    CHECK_STR(argv, "-sS\n-K\n-\n");
    free(argv);
    buf_reset(&p);
    buf_printf(&p, "%s/curl.config", home);
    char *config = test_slurp(p.ptr);
    CHECK(strstr(config, "url = \"" OPENAI_URL "\"\n") != NULL);
    CHECK(strstr(config, "header = \"authorization: Bearer sk-openai\"\n") != NULL);
    CHECK(strstr(config, "\\\"content\\\":\\\"the \\\\\\\"user\\\\\\\"\\\\nprompt\\\"") != NULL);
    CHECK(strstr(config, "write-out = \"\\n%{http_code}\"\n") != NULL);
    free(config);
    buf_free(&p);

    /* curl missing from PATH. */
    struct config c;
    struct model m;
    struct buf reply = BUF_INIT, err = BUF_INIT;
    config_defaults(&c);
    free(c.curl);
    c.curl = xstrdup("vade-test-no-curl");
    c.model = xstrdup("openai:x");
    CHECK_INT(model_init(&m, &c, &err), 0);
    CHECK_INT(model_complete(&m, "s", "u", &reply, &err), -1);
    CHECK_STR(err.ptr, "cannot run vade-test-no-curl; install curl or set curl in config.toml");
    model_free(&m);
    config_free(&c);
    buf_free(&reply);
    buf_free(&err);
    test_home_end();
}

static void test_anthropic_request(void)
{
    const char *home = test_home_begin();
    char *curl = xstrdup(test_file("fake-curl", fake_curl));
    chmod(curl, 0755);
    test_file("curl.reply", "{\"content\":[{\"type\":\"text\",\"text\":\"ok\"}]}");
    test_file("curl.status", "200");
    struct config c;
    struct model m;
    struct buf reply = BUF_INIT, err = BUF_INIT, p = BUF_INIT;
    config_defaults(&c);
    free(c.curl);
    c.curl = curl;
    c.model = xstrdup("anthropic:claude-haiku-5-5");
    c.model_max_tokens = 1000;
    setenv("ANTHROPIC_API_KEY", "sk-ant-test", 1);
    CHECK_INT(model_init(&m, &c, &err), 0);
    CHECK_INT(model_complete(&m, "sys", "usr", &reply, &err), 0);
    CHECK_STR(buf_str(&err), "");
    unsetenv("ANTHROPIC_API_KEY");
    buf_printf(&p, "%s/curl.config", home);
    char *config = test_slurp(p.ptr);
    CHECK_STR(config,
              "url = \"https://api.anthropic.com/v1/messages\"\n"
              "request = \"POST\"\n"
              "header = \"content-type: application/json\"\n"
              "header = \"anthropic-version: 2026-10-21\"\n"
              "header = \"x-api-key: sk-ant-test\"\n"
              "data-binary = \"{\\\"model\\\":\\\"claude-haiku-5-5\\\",\\\"max_tokens\\\":"
              "1000,\\\"system\\\":\\\"sys\\\",\\\"messages\\\":[{\\\"role\\\":\\\"user\\\","
              "\\\"content\\\":\\\"usr\\\"}]}\"\n"
              "max-time = 120\n"
              "write-out = \"\\n%{http_code}\"\n");
    free(config);
    model_free(&m);
    config_free(&c);
    buf_free(&reply);
    buf_free(&err);
    buf_free(&p);
    test_home_end();
}

void suite_draft(void)
{
    RUN(test_init);
    RUN(test_curl_option);
    RUN(test_exec);
    RUN(test_intercept);
    RUN(test_http);
    RUN(test_anthropic_request);
}
