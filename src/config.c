#include "config.h"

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
    "# The Claude Code binary that writes entries when a Claude Code session ends.\n"
    "# claude = \"claude\"\n"
    "\n"
    "# Write entries without committing them, so you can review the diff first.\n"
    "# review = false\n"
    "# project_review = true\n"
    "\n"
    "# Where the weekly digest reaches you, besides `vade digest` itself.\n"
    "# digest_file = \"~/vade-digest.md\"\n"
    "# digest_shell = false   # print it in the first interactive shell of the week\n";

void config_defaults(struct config *c)
{
    memset(c, 0, sizeof *c);
    c->curl = xstrdup("curl");
    c->claude = xstrdup("claude");
    c->model_max_tokens = 8192;
    c->model_timeout = 120;
    c->project_review = 1;
}

void config_free(struct config *c)
{
    free(c->model);
    free(c->model_url);
    free(c->model_key_env);
    free(c->curl);
    free(c->claude);
    free(c->digest_file);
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
    KEY("claude", TOML_STRING, claude),
    KEY("digest_file", TOML_STRING, digest_file),
    KEY("model_max_tokens", TOML_INT, model_max_tokens),
    KEY("model_timeout", TOML_INT, model_timeout),
    KEY("review", TOML_BOOL, review),
    KEY("project_review", TOML_BOOL, project_review),
    KEY("digest_shell", TOML_BOOL, digest_shell),
};

static const char *type_name(enum toml_type t)
{
    return t == TOML_STRING ? "a string" : t == TOML_INT ? "an integer" : "true or false";
}

static int apply(const struct toml_kv *kv, struct config *c, struct buf *err)
{
    const struct key *k = NULL;
    for (size_t i = 0; i < ARRAY_LEN(keys) && !k; i++)
        if (strcmp(keys[i].name, kv->key) == 0)
            k = &keys[i];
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
    return rc;
}
