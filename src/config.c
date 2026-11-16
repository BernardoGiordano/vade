#include "config.h"

#include "harness.h"
#include "toml.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define CONFIG_MAX_SIZE (1u << 16)

const char config_template[] =
    "# vade configuration. Every key is optional.\n"
    "\n"
    "# The model that drafts entries for `vade write` and `vade why`:\n"
    "#   anthropic:<model>   Anthropic Messages API, key from $ANTHROPIC_API_KEY\n"
    "#   openai:<model>      OpenAI-compatible chat completions, key from $OPENAI_API_KEY\n"
    "#   exec:<command>      run a local command: prompt on stdin, entry on stdout\n"
    "# model = \"anthropic:claude-haiku-5-5\"\n"
    "# model = \"openai:llama3.2\"   # with model_url pointing at Ollama, below\n"
    "# model = \"exec:claude -p\"\n"
    "\n"
    "# model_url = \"http://localhost:11434/v1/chat/completions\"\n"
    "# model_key_env = \"ANTHROPIC_API_KEY\"\n"
    "# model_max_tokens = 8192\n"
    "# model_timeout = 120\n"
    "# curl = \"curl\"\n"
    "\n"
    "# The program vade runs for each agent, to resume a session when it ends and to\n"
    "# register its MCP server.\n"
    "# claude = \"claude\"\n"
    "# codex = \"codex\"\n"
    "# pi = \"pi\"\n"
    "# opencode = \"opencode\"\n"
    "\n"
    "# Resume a session when it ends, for an agent that can do so with no tools, hooks\n"
    "# or MCP, and without saving a session. Otherwise only the model above drafts.\n"
    "# resume = true\n"
    "\n"
    "# Where the global knowledge base lives, such as a folder of its own in a notes vault.\n"
    "# Inside a larger git repository, vade writes entries there and you commit them.\n"
    "# kb = \"~/Notes/vade\"\n"
    "\n"
    "# Write entries without committing them, so you can review the diff first.\n"
    "# review = false\n"
    "# project_review = true\n"
    "\n"
    "# Where the weekly digest reaches you, besides `vade digest` itself. strftime\n"
    "# patterns name the file, so %G-W%V keeps one a week.\n"
    "# digest_file = \"~/Notes/digests/%G-W%V.md\"\n"
    "# digest_shell = false   # print it in the first interactive shell of the week\n";

void config_defaults(struct config *c)
{
    memset(c, 0, sizeof *c);
    c->curl = xstrdup("curl");
    c->model_max_tokens = 8192;
    c->model_timeout = 120;
    c->project_review = 1;
    c->resume = 1;
}

void config_free(struct config *c)
{
    free(c->model);
    free(c->model_url);
    free(c->model_key_env);
    free(c->curl);
    free(c->kb);
    free(c->digest_file);
    strlist_free(&c->binaries);
    memset(c, 0, sizeof *c);
}

struct key {
    const char *name;
    enum toml_type type;
    size_t offset;
};

#define KEY(name, type, field) {name, type, offsetof(struct config, field)}

static const struct key keys[] = {
    KEY("model", TOML_STRING, model),
    KEY("model_url", TOML_STRING, model_url),
    KEY("model_key_env", TOML_STRING, model_key_env),
    KEY("curl", TOML_STRING, curl),
    KEY("kb", TOML_STRING, kb),
    KEY("digest_file", TOML_STRING, digest_file),
    KEY("model_max_tokens", TOML_INT, model_max_tokens),
    KEY("model_timeout", TOML_INT, model_timeout),
    KEY("review", TOML_BOOL, review),
    KEY("project_review", TOML_BOOL, project_review),
    KEY("digest_shell", TOML_BOOL, digest_shell),
    KEY("resume", TOML_BOOL, resume),
};

static const char *type_name(enum toml_type t)
{
    return t == TOML_STRING ? "a string" : t == TOML_INT ? "an integer" : "true or false";
}

/* Whether a row of the harness table runs a program called name. */
static int is_binary(const char *name)
{
    for (size_t k = 0; harness_at(k); k++)
        if (harness_at(k)->binary && strcmp(harness_at(k)->binary, name) == 0)
            return 1;
    return 0;
}

static int apply(const struct toml_kv *kv, struct config *c, struct buf *err)
{
    const struct key *k = NULL;
    for (size_t i = 0; i < ARRAY_LEN(keys) && !k; i++)
        if (strcmp(keys[i].name, kv->key) == 0)
            k = &keys[i];
    if (!k && is_binary(kv->key)) {
        if (kv->type != TOML_STRING) {
            buf_printf(err, "line %d: %s must be %s", kv->line, kv->key, type_name(TOML_STRING));
            return -1;
        }
        strlist_push(&c->binaries, kv->key);
        strlist_push(&c->binaries, kv->str);
        return 0;
    }
    if (!k) {
        buf_printf(err, "line %d: unknown key '%s'", kv->line, kv->key);
        return -1;
    }
    if (k->type != kv->type) {
        buf_printf(err, "line %d: %s must be %s", kv->line, kv->key, type_name(k->type));
        return -1;
    }
    char *field = (char *)c + k->offset;
    if (k->type == TOML_STRING) {
        char **s = (char **)(void *)field;
        free(*s);
        *s = xstrdup(kv->str);
    } else if (k->type == TOML_INT) {
        if (kv->num <= 0) {
            buf_printf(err, "line %d: %s must be positive", kv->line, kv->key);
            return -1;
        }
        *(long long *)(void *)field = kv->num;
    } else {
        *(int *)(void *)field = (int)kv->num;
    }
    return 0;
}

int config_parse(const char *text, struct config *c, struct buf *err)
{
    struct toml t;
    if (toml_parse(text, &t, err) != 0)
        return -1;
    int rc = 0;
    for (size_t k = 0; k < t.n && rc == 0; k++)
        rc = apply(&t.kv[k], c, err);
    toml_free(&t);
    return rc;
}

int config_load(struct config *c, struct buf *err)
{
    struct buf path = BUF_INIT, text = BUF_INIT;
    config_defaults(c);
    if (vade_home(&path) != 0) {
        buf_puts(err, "neither VADE_HOME nor HOME is set");
        config_free(c);
        return -1;
    }
    buf_puts(&path, "/config.toml");
    FILE *f = fopen(path.ptr, "r");
    int rc = 0;
    if (!f) {
        if (errno != ENOENT) {
            buf_printf(err, "%s: %s", path.ptr, strerror(errno));
            rc = -1;
        }
    } else {
        if (read_all(f, CONFIG_MAX_SIZE, &text) != 0) {
            buf_printf(err, "%s: unreadable or too large", path.ptr);
            rc = -1;
        }
        fclose(f);
        if (rc == 0) {
            struct buf perr = BUF_INIT;
            rc = config_parse(text.ptr, c, &perr);
            if (rc != 0)
                buf_printf(err, "%s: %s", path.ptr, perr.ptr);
            buf_free(&perr);
        }
    }
    buf_free(&path);
    buf_free(&text);
    if (rc != 0)
        config_free(c);
    return rc;
}

const char *config_binary(const struct config *c, const char *binary)
{
    for (size_t k = 0; k + 1 < c->binaries.n; k += 2)
        if (strcmp(c->binaries.v[k], binary) == 0)
            return c->binaries.v[k + 1];
    return binary;
}

int config_path(const char *key, const char *value, struct buf *out, struct buf *err)
{
    const char *home = getenv("HOME");
    size_t start = out->len;
    if (strncmp(value, "~/", 2) == 0) {
        if (!home || !*home) {
            buf_printf(err, "%s starts with ~/, and HOME is not set", key);
            return -1;
        }
        buf_printf(out, "%s/%s", home, value + 2);
    } else if (value[0] == '/') {
        buf_puts(out, value);
    } else {
        buf_printf(err, "%s must be an absolute path: %s", key, value);
        return -1;
    }
    while (out->len > start + 1 && out->ptr[out->len - 1] == '/')
        out->ptr[--out->len] = '\0';
    return 0;
}
