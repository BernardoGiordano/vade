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
    char *kb;            /* where the global base lives; NULL means $VADE_HOME/kb */
    char *digest_file;   /* where vade digest also writes its text; NULL if unset */
    struct strlist binaries; /* in pairs: a harness row's binary, then what replaces it */
    long long model_max_tokens;
    long long model_timeout; /* seconds */
    int review;              /* write global entries without committing them */
    int project_review;      /* the same for project knowledge bases */
    int digest_shell;        /* the first interactive shell of the week prints the digest */
    int resume;              /* a session that ends may run its harness's resume recipe */
};

/* The file vade init writes: every key, commented out, with its default. */
extern const char config_template[];

void config_defaults(struct config *c);
void config_free(struct config *c);

/* Parse config text. Unknown keys and wrong types are errors. */
int config_parse(const char *text, struct config *c, struct buf *err);

/*
 * Load $VADE_HOME/config.toml, or the defaults when it does not exist. On
 * failure c holds nothing and needs no config_free, though calling it is
 * harmless, and config_binary answers from it with the binary itself.
 */
int config_load(struct config *c, struct buf *err);

/* What config.toml's key named binary holds, or binary itself. */
const char *config_binary(const struct config *c, const char *binary);

/*
 * value, a path from config.toml, as an absolute path with no trailing slash. A leading ~/ is
 * the home directory. Anything else that does not start with / is an error that names key.
 */
int config_path(const char *key, const char *value, struct buf *out, struct buf *err);

#endif
