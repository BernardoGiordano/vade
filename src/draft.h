#ifndef VADE_DRAFT_H
#define VADE_DRAFT_H

#include "config.h"
#include "util.h"

/*
 * The drafting model, as config.toml's model key names it:
 *
 *   anthropic:<model>  Anthropic Messages API through the curl binary
 *   openai:<model>     OpenAI-compatible chat completions through curl
 *   exec:<command>     sh -c <command>, prompt on stdin, reply on stdout
 *
 * API keys come from the environment and reach curl on its stdin, so they
 * never appear in a process listing.
 */

#define ANTHROPIC_URL     "https://api.anthropic.com/v1/messages"
#define ANTHROPIC_VERSION "2026-10-21"
#define OPENAI_URL        "https://api.openai.com/v1/chat/completions"

enum model_kind {
    MODEL_EXEC,
    MODEL_ANTHROPIC,
    MODEL_OPENAI,
};

struct model {
    enum model_kind kind;
    char *spec; /* the model key as written */
    char *name; /* model id, or the command for exec */
    char *url;
    char *key_env; /* NULL when no key is sent */
    char *curl;
    long long max_tokens;
    int timeout;
};

/* Returns 1 when config names no model, -1 when the model key is malformed. */
int model_init(struct model *m, const struct config *c, struct buf *err);
void model_free(struct model *m);

/* Ask the model; reply is its text. */
int model_complete(const struct model *m, const char *system, const char *user, struct buf *reply,
                   struct buf *err);

/* A curl config line, `name = "value"` with value escaped for curl's parser. */
void model_curl_option(struct buf *out, const char *name, const char *value);

#endif
