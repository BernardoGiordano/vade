#include "toml.h"

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

struct parser {
    const char *p;
    int line;
    struct buf *err;
};

static int fail(struct parser *ps, const char *msg)
{
    buf_printf(ps->err, "line %d: %s", ps->line, msg);
    return -1;
}

static void skip_blank(struct parser *ps)
{
    while (*ps->p == ' ' || *ps->p == '\t')
        ps->p++;
}

/* After a value or header: only a comment may follow on the line. */
static int end_line(struct parser *ps)
{
    skip_blank(ps);
    if (*ps->p == '#')
        while (*ps->p && *ps->p != '\n')
            ps->p++;
    if (*ps->p == '\r')
        ps->p++;
    if (*ps->p != '\n' && *ps->p != '\0')
        return fail(ps, "unexpected text after value");
    return 0;
}

static int bare_key_char(char c)
{
    return isalnum((unsigned char)c) || c == '_' || c == '-';
}

static int parse_key(struct parser *ps, struct buf *key)
{
    const char *start = ps->p;
    while (bare_key_char(*ps->p))
        ps->p++;
    if (ps->p == start)
        return fail(ps, "expected a key");
    buf_put(key, start, (size_t)(ps->p - start));
    return 0;
}

static int parse_basic(struct parser *ps, struct buf *out)
{
    for (ps->p++; *ps->p != '"'; ps->p++) {
        char c = *ps->p;
        if (c == '\0' || c == '\n')
            return fail(ps, "unterminated string");
        if (c != '\\') {
            buf_putc(out, c);
            continue;
        }
        switch (*++ps->p) {
        case '"':
            buf_putc(out, '"');
            break;
        case '\\':
            buf_putc(out, '\\');
            break;
        case 'n':
            buf_putc(out, '\n');
            break;
        case 't':
            buf_putc(out, '\t');
            break;
        default:
            return fail(ps, "unsupported escape in string");
        }
    }
    ps->p++;
    return 0;
}

static int parse_literal(struct parser *ps, struct buf *out)
{
    const char *start = ++ps->p;
    while (*ps->p != '\'') {
        if (*ps->p == '\0' || *ps->p == '\n')
            return fail(ps, "unterminated string");
        ps->p++;
    }
    buf_put(out, start, (size_t)(ps->p - start));
    ps->p++;
    return 0;
}

static int parse_value(struct parser *ps, struct toml_kv *kv)
{
    struct buf s = BUF_INIT;
    if (*ps->p == '"' || *ps->p == '\'') {
        int rc = *ps->p == '"' ? parse_basic(ps, &s) : parse_literal(ps, &s);
        if (rc != 0) {
            buf_free(&s);
            return -1;
        }
        kv->type = TOML_STRING;
        kv->str = buf_detach(&s);
        return 0;
    }
    if (strncmp(ps->p, "true", 4) == 0 && !bare_key_char(ps->p[4])) {
        kv->type = TOML_BOOL;
        kv->num = 1;
        ps->p += 4;
        return 0;
    }
    if (strncmp(ps->p, "false", 5) == 0 && !bare_key_char(ps->p[5])) {
        kv->type = TOML_BOOL;
        ps->p += 5;
        return 0;
    }
    if (isdigit((unsigned char)*ps->p) || *ps->p == '-' || *ps->p == '+') {
        char *end;
        errno = 0;
        long long v = strtoll(ps->p, &end, 10);
        if (end == ps->p || errno != 0 || bare_key_char(*end) || *end == '.')
            return fail(ps, "invalid integer");
        kv->type = TOML_INT;
        kv->num = v;
        ps->p = end;
        return 0;
    }
    return fail(ps, "expected a string, integer or boolean");
}

void toml_free(struct toml *t)
{
    for (size_t k = 0; k < t->n; k++) {
        free(t->kv[k].key);
        free(t->kv[k].str);
    }
    free(t->kv);
    memset(t, 0, sizeof *t);
}

const struct toml_kv *toml_get(const struct toml *t, const char *key)
{
    for (size_t k = 0; k < t->n; k++)
        if (strcmp(t->kv[k].key, key) == 0)
            return &t->kv[k];
    return NULL;
}

static int parse_line(struct parser *ps, struct toml *out, struct buf *table)
{
    skip_blank(ps);
    if (*ps->p == '#' || *ps->p == '\n' || *ps->p == '\r' || *ps->p == '\0')
        return end_line(ps);

    if (*ps->p == '[') {
        ps->p++;
        skip_blank(ps);
        buf_reset(table);
        if (parse_key(ps, table) != 0)
            return -1;
        skip_blank(ps);
        if (*ps->p != ']')
            return fail(ps, "expected ']'");
        ps->p++;
        return end_line(ps);
    }

    struct buf key = BUF_INIT;
    if (table->len)
        buf_printf(&key, "%s.", table->ptr);
    struct toml_kv kv = {NULL, TOML_STRING, NULL, 0, ps->line};
    int rc = parse_key(ps, &key);
    if (rc == 0) {
        skip_blank(ps);
        rc = *ps->p == '=' ? 0 : fail(ps, "expected '='");
    }
    if (rc == 0) {
        ps->p++;
        skip_blank(ps);
        rc = parse_value(ps, &kv);
    }
    if (rc == 0)
        rc = end_line(ps);
    if (rc == 0 && toml_get(out, key.ptr)) {
        buf_printf(ps->err, "line %d: duplicate key '%s'", ps->line, key.ptr);
        rc = -1;
    }
    if (rc != 0) {
        free(kv.str);
        buf_free(&key);
        return -1;
    }
    kv.key = buf_detach(&key);
    VEC_PUSH(out->kv, out->n, out->cap, kv);
    return 0;
}

int toml_parse(const char *text, struct toml *out, struct buf *err)
{
    struct parser ps = {text, 1, err};
    struct buf table = BUF_INIT;
    memset(out, 0, sizeof *out);
    int rc = 0;
    while (rc == 0) {
        rc = parse_line(&ps, out, &table);
        if (rc != 0 || *ps.p == '\0')
            break;
        ps.p++;
        ps.line++;
    }
    buf_free(&table);
    if (rc != 0)
        toml_free(out);
    return rc;
}
