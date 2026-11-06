#ifndef VADE_TOML_H
#define VADE_TOML_H

#include "util.h"

/*
 * The TOML subset config.toml needs: comments, [table] headers, and bare
 * keys holding basic or literal strings, integers or booleans. Keys under a
 * table are stored as "table.key".
 */

enum toml_type {
    TOML_STRING,
    TOML_INT,
    TOML_BOOL,
};

struct toml_kv {
    char *key;
    enum toml_type type;
    char *str;
    long long num; /* the integer, or 0/1 for a boolean */
    int line;
};

struct toml {
    struct toml_kv *kv;
    size_t n;
    size_t cap;
};

/* Parse text. Errors name the line, as in "line 3: expected '='". */
int toml_parse(const char *text, struct toml *out, struct buf *err);
void toml_free(struct toml *t);

const struct toml_kv *toml_get(const struct toml *t, const char *key);

#endif
