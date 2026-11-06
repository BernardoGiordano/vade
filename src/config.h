#ifndef VADE_CONFIG_H
#define VADE_CONFIG_H

#include "util.h"

/*
 * $VADE_HOME/config.toml. Every key is optional; a missing file is the
 * default configuration.
 */

struct config {
    char *model;         /* anthropic:<model>, openai:<model> or exec:<command>; NULL if unset */
    char *model_url;     /* endpoint override, as for a local OpenAI-compatible server */
    char *model_key_env; /* environment variable holding the API key */
    char *curl;          /* curl binary used for API calls */
    char *claude;        /* Claude Code binary the session-end hook runs */
    char *digest_file;   /* where vade digest also writes its text; NULL if unset */
    long long model_max_tokens;
    long long model_timeout; /* seconds */
    int review;              /* write global entries without committing them */
    int project_review;      /* the same for project knowledge bases */
    int digest_shell;        /* the first interactive shell of the week prints the digest */
};

/* The file vade init writes: every key, commented out, with its default. */
extern const char config_template[];

void config_defaults(struct config *c);
void config_free(struct config *c);

/* Parse config text. Unknown keys and wrong types are errors. */
int config_parse(const char *text, struct config *c, struct buf *err);

/* Load $VADE_HOME/config.toml, or the defaults when it does not exist. */
int config_load(struct config *c, struct buf *err);

#endif
