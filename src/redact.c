#include "redact.h"

#include "sig.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static const char *const denied_tools[] = {
    "aws-vault", "bw",   "gopass",      "keepassxc-cli", "kwallet-query", "lpass",
    "op",        "pass", "secret-tool", "security",      "vault",
};

/*
 * Where a tool's command line carries a secret that no name or shape gives
 * away. A row covers the words after its tool once sub, when set, has
 * appeared among them.
 */
enum arg_kind {
    ARG_SHORT,   /* -pVALUE, and -p VALUE when separate */
    ARG_LONG,    /* --opt=VALUE and --opt VALUE */
    ARG_LITERAL, /* --opt=KEY=VALUE and --opt KEY=VALUE */
    ARG_CONFIG,  /* KEY VALUE and KEY=VALUE, when KEY names a secret */
    ARG_LAST,    /* the last word, once the short flag opt is set */
};

static const struct {
    const char *tool;
    const char *sub;
    enum arg_kind kind;
    const char *opt; /* the flag; ARG_CONFIG has none */
    int separate;    /* ARG_SHORT: the value may also be the next word */
    int userinfo;    /* the value is user:password, and the user stays */
} secret_args[] = {
    {"aws", "configure", ARG_CONFIG, "", 0, 0},
    {"curl", NULL, ARG_SHORT, "-u", 1, 1},
    {"curl", NULL, ARG_SHORT, "-U", 1, 1},
    {"curl", NULL, ARG_LONG, "--user", 0, 1},
    {"curl", NULL, ARG_LONG, "--proxy-user", 0, 1},
    {"docker", "login", ARG_SHORT, "-p", 1, 0},
    {"htpasswd", NULL, ARG_LAST, "-b", 0, 0},
    {"kubectl", "secret", ARG_LITERAL, "--from-literal", 0, 0},
    {"mariadb", NULL, ARG_SHORT, "-p", 0, 0},
    {"mysql", NULL, ARG_SHORT, "-p", 0, 0},
    {"mysqladmin", NULL, ARG_SHORT, "-p", 0, 0},
    {"mysqldump", NULL, ARG_SHORT, "-p", 0, 0},
    {"mysqlimport", NULL, ARG_SHORT, "-p", 0, 0},
    {"mysqlshow", NULL, ARG_SHORT, "-p", 0, 0},
    {"npm", "config", ARG_CONFIG, "", 0, 0},
    {"pnpm", "config", ARG_CONFIG, "", 0, 0},
    {"podman", "login", ARG_SHORT, "-p", 1, 0},
    {"redis-cli", NULL, ARG_SHORT, "-a", 1, 0},
    {"sshpass", NULL, ARG_SHORT, "-p", 1, 0},
    {"yarn", "config", ARG_CONFIG, "", 0, 0},
};

/* Commands that read a secret on stdin once sub and opt, when set, appear after the tool. */
static const struct {
    const char *tool;
    const char *sub;
    const char *opt;
} stdin_secret[] = {
    {"chpasswd", NULL, NULL},
    {"docker", "login", "--password-stdin"},
    {"gh", "login", "--with-token"},
    {"helm", "login", "--password-stdin"},
    {"passwd", NULL, "--stdin"},
    {"podman", "login", "--password-stdin"},
    {"sudo", NULL, "-S"},
    {"sudo", NULL, "--stdin"},
    {"vade", "redact", "--value"},
};

/* Commands that write their arguments, as they would to a pipe. */
static const char *const writers[] = {"echo", "printf"};

enum charset { CS_ALNUM, CS_ALNUM_US, CS_B64URL, CS_UPPER_DIGIT, CS_HEX, CS_JWT };

/* Known token formats: a literal prefix followed by at least min charset bytes. */
static const struct {
    const char *prefix;
    enum charset cs;
    size_t min;
} shapes[] = {
    {"github_pat_", CS_ALNUM_US, 30},
    {"ghp_", CS_ALNUM, 30},
    {"gho_", CS_ALNUM, 30},
    {"ghu_", CS_ALNUM, 30},
    {"ghs_", CS_ALNUM, 30},
    {"ghr_", CS_ALNUM, 30},
    {"glpat-", CS_B64URL, 20},
    {"xoxa-", CS_B64URL, 10},
    {"xoxb-", CS_B64URL, 10},
    {"xoxe-", CS_B64URL, 10},
    {"xoxp-", CS_B64URL, 10},
    {"xoxr-", CS_B64URL, 10},
    {"xoxs-", CS_B64URL, 10},
    {"xapp-", CS_B64URL, 10},
    {"sk-", CS_B64URL, 20},
    {"sk_live_", CS_ALNUM, 16},
    {"sk_test_", CS_ALNUM, 16},
    {"rk_live_", CS_ALNUM, 16},
    {"rk_test_", CS_ALNUM, 16},
    {"whsec_", CS_ALNUM, 16},
    {"AKIA", CS_UPPER_DIGIT, 16},
    {"ASIA", CS_UPPER_DIGIT, 16},
    {"AIza", CS_B64URL, 35},
    {"npm_", CS_ALNUM, 36},
    {"hf_", CS_ALNUM, 30},
    {"pypi-", CS_B64URL, 50},
    {"dop_v1_", CS_HEX, 64},
    {"shpat_", CS_HEX, 32},
    {"shpss_", CS_HEX, 32},
    {"SG.", CS_JWT, 40},
    {"eyJ", CS_JWT, 30},
};

static const char *const header_names[] = {
    "authorization:", "api-key:", "apikey:", "token:", "cookie:", "secret:", "password:",
};

int redact_denied(const char *tool, const char *coarse)
{
    for (size_t k = 0; k < ARRAY_LEN(denied_tools); k++)
        if (strcmp(tool, denied_tools[k]) == 0)
            return 1;
    return strncmp(tool, "git-credential-", 15) == 0 || strncmp(coarse, "git:credential", 14) == 0;
}

static int ends_with(const char *s, size_t n, const char *suffix)
{
    size_t m = strlen(suffix);
    return n >= m && memcmp(s + n - m, suffix, m) == 0;
}

/* Whether a flag, variable, key or parameter name suggests its value is a secret. */
static int secret_name(const char *s, size_t n)
{
    static const char *const words[] = {
        "pass",       "token",       "secret",      "apikey",     "api_key",    "api-key",
        "credential", "private_key", "private-key", "privatekey", "access_key", "access-key",
        "accesskey",  "bearer",      "cookie",      "signature",
    };
    static const char *const benign[] = {"bypass", "passthrough", "pass-through", "compass"};
    static const char *const suffixes[] = {"file",    "path", "stdin", "dir",  "env", "cmd",
                                           "command", "url",  "type",  "name", "ttl", "endpoint"};
    char low[128];
    while (n && *s == '-') {
        s++;
        n--;
    }
    if (n == 0 || n >= sizeof low)
        return 0;
    for (size_t i = 0; i < n; i++)
        low[i] = (char)tolower((unsigned char)s[i]);
    low[n] = '\0';
    if (strncmp(low, "no-", 3) == 0)
        return 0;
    for (size_t k = 0; k < ARRAY_LEN(suffixes); k++)
        if (ends_with(low, n, suffixes[k]))
            return 0;
    for (size_t k = 0; k < ARRAY_LEN(benign); k++)
        if (strstr(low, benign[k]))
            return 0;
    for (size_t k = 0; k < ARRAY_LEN(words); k++)
        if (strstr(low, words[k]))
            return 1;

    /* auth and authorization, but not author or authority. */
    for (const char *a = low; (a = strstr(a, "auth")) != NULL; a += 4)
        if (strncmp(a + 4, "or", 2) != 0 || strncmp(a + 4, "oriz", 4) == 0 ||
            strncmp(a + 4, "oris", 4) == 0)
            return 1;
    return strcmp(low, "key") == 0 || ends_with(low, n, "_key") || ends_with(low, n, "-key");
}

static int secret_param(const char *s, size_t n)
{
    return secret_name(s, n) ||
           (n == 3 && (s[0] | 0x20) == 's' && (s[1] | 0x20) == 'i' && (s[2] | 0x20) == 'g');
}

/* <branch>, <file-name>: a placeholder the reader fills in, never a value. REDACTED is one too. */
static int placeholder(const char *s, size_t n)
{
    if (n < 3 || s[0] != '<' || s[n - 1] != '>')
        return 0;
    for (size_t k = 1; k + 1 < n; k++)
        if (!isalnum((unsigned char)s[k]) && s[k] != '-' && s[k] != '_')
            return 0;
    return 1;
}

/* Whether a value could be a secret: not empty, not a placeholder, and not only a $REFERENCE. */
static int secret_value(const char *v, size_t n)
{
    if (n >= 2 && (v[0] == '"' || v[0] == '\'') && v[n - 1] == v[0]) {
        v++;
        n -= 2;
    }
    if (n == 0 || placeholder(v, n))
        return 0;
    if (v[0] != '$' || n == 1)
        return 1;
    size_t i = 1, brace = v[1] == '{';
    i += brace;
    if (i < n && isdigit((unsigned char)v[i])) {
        while (i < n && isdigit((unsigned char)v[i]))
            i++;
    } else if (i < n && (isalpha((unsigned char)v[i]) || v[i] == '_')) {
        while (i < n && (isalnum((unsigned char)v[i]) || v[i] == '_'))
            i++;
    } else {
        return 1;
    }
    if (brace) {
        if (i >= n || v[i] != '}')
            return 1;
        i++;
    }
    return i != n;
}

/*
 * The first plen bytes of word, then REDACTED in place of value, or NULL when
 * value cannot be a secret. With userinfo, value is user:password and the
 * user stays.
 */
static char *with_value(const char *word, size_t plen, const char *value, int userinfo)
{
    struct buf b = BUF_INIT;
    if (userinfo) {
        const char *colon = strchr(value, ':');
        if (!colon || !secret_value(colon + 1, strlen(colon + 1)))
            return NULL;
        plen = (size_t)(colon + 1 - word);
    } else if (!secret_value(value, strlen(value))) {
        return NULL;
    }
    buf_put(&b, word, plen);
    buf_puts(&b, REDACTED);
    return buf_detach(&b);
}

static int has_word(const char *const *w, size_t from, size_t to, const char *s)
{
    for (size_t k = from; k < to; k++)
        if (strcmp(w[k], s) == 0)
            return 1;
    return 0;
}

static int has_rows(const char *tool)
{
    for (size_t r = 0; r < ARRAY_LEN(secret_args); r++)
        if (strcmp(tool, secret_args[r].tool) == 0)
            return 1;
    return 0;
}

/* Whether w sets opt: the same word, or for a short opt such as -S a cluster like -kS. */
static int sets_flag(const char *w, const char *opt)
{
    if (strcmp(w, opt) == 0)
        return 1;
    if (opt[0] != '-' || opt[1] == '-' || opt[2] || w[0] != '-' || !w[1])
        return 0;
    for (const char *p = w + 1; *p; p++)
        if (!isalpha((unsigned char)*p))
            return 0;
    return strchr(w + 1, opt[1]) != NULL;
}

/*
 * Redact w[k] by the rows for the tool named at w[t]. *claimed says a row read
 * w[k] as a value, which keeps the name rules away from it and the next word.
 */
static char *by_rows(const char *const *w, size_t n, size_t t, size_t k, int *claimed)
{
    const char *tool = sig_basename(w[t]), *word = w[k], *prev = k > t + 1 ? w[k - 1] : NULL;
    for (size_t r = 0; r < ARRAY_LEN(secret_args); r++) {
        const char *opt = secret_args[r].opt, *value = NULL;
        size_t olen = strlen(opt), plen = 0;
        if (strcmp(tool, secret_args[r].tool) != 0 ||
            (secret_args[r].sub && !has_word(w, t + 1, k, secret_args[r].sub)))
            continue;
        switch (secret_args[r].kind) {
        case ARG_SHORT:
            if (olen == 2 && word[0] == '-' && word[1] == opt[1] && word[2]) {
                value = word + 2;
                plen = 2;
            } else if (secret_args[r].separate && prev && strcmp(prev, opt) == 0) {
                value = word;
            }
            break;
        case ARG_LONG:
        case ARG_LITERAL:
            if (strncmp(word, opt, olen) == 0 && word[olen] == '=')
                value = word + olen + 1;
            else if (prev && strcmp(prev, opt) == 0)
                value = word;
            if (value && secret_args[r].kind == ARG_LITERAL)
                value = strchr(value, '=') ? strchr(value, '=') + 1 : NULL;
            plen = value ? (size_t)(value - word) : 0;
            break;
        case ARG_CONFIG: {
            const char *eq = strchr(word, '=');
            if (word[0] == '-')
                break;
            if (eq && secret_name(word, (size_t)(eq - word))) {
                value = eq + 1;
                plen = (size_t)(value - word);
            } else if (prev && prev[0] != '-' && !strchr(prev, '=') &&
                       secret_name(prev, strlen(prev))) {
                value = word;
            }
            break;
        }
        case ARG_LAST:
            for (size_t j = t + 1; k == n - 1 && word[0] != '-' && j < k && !value; j++)
                if (sets_flag(w[j], opt))
                    value = word;
            break;
        }
        if (value) {
            *claimed = 1;
            return with_value(word, plen, value, secret_args[r].userinfo);
        }
    }
    return NULL;
}

/* Redact word by names: a flag before it that takes a secret, or its own NAME= or --flag=. */
static char *by_name(const char *word, const char *prev)
{
    char *r = NULL;
    if (prev && prev[0] == '-' && prev[1] && !strchr(prev, '=') && (prev[1] == '-' || prev[2]) &&
        secret_name(prev, strlen(prev)) && (r = with_value(word, 0, word, 0)) != NULL)
        return r;
    const char *eq = strchr(word, '=');
    if (eq && (sig_is_assignment(word) || word[0] == '-') && secret_name(word, (size_t)(eq - word)))
        r = with_value(word, (size_t)(eq + 1 - word), eq + 1, 0);
    return r;
}

static void replace(struct buf *cur, struct buf *next)
{
    buf_free(cur);
    *cur = *next;
    *next = (struct buf)BUF_INIT;
}

static void rule_header(struct buf *cur)
{
    char *low = xstrdup(cur->ptr);
    size_t best = cur->len, end = 0;
    for (size_t i = 0; low[i]; i++)
        low[i] = (char)tolower((unsigned char)low[i]);
    for (size_t k = 0; k < ARRAY_LEN(header_names); k++) {
        const char *hit = strstr(low, header_names[k]);
        if (hit && (size_t)(hit - low) < best) {
            best = (size_t)(hit - low);
            end = best + strlen(header_names[k]);
        }
    }
    free(low);
    if (best == cur->len)
        return;
    while (end < cur->len && (cur->ptr[end] == ' ' || cur->ptr[end] == '\t'))
        end++;
    if (end >= cur->len)
        return;

    /* Authorization: Bearer $TOKEN names the secret without holding it. */
    const char *last = strrchr(cur->ptr + end, ' ');
    last = last ? last + 1 : cur->ptr + end;
    if (!secret_value(last, strlen(last)))
        return;
    struct buf out = BUF_INIT;
    buf_put(&out, cur->ptr, end);
    buf_puts(&out, REDACTED);
    replace(cur, &out);
}

/* The end of the string that opens with the quote at s[i], or n when it never closes. */
static size_t string_end(const char *s, size_t i, size_t n)
{
    char q = s[i];
    for (i++; i < n && s[i] != q; i++)
        if (s[i] == '\\' && i + 1 < n)
            i++;
    return i;
}

/*
 * Every quote may open a key, so a pair inside a quoted shell word, as in
 * '{"password": "x"}', is still found.
 */
static size_t pairs(const char *s, size_t n, struct buf *out)
{
    size_t done = 0, count = 0;
    for (size_t i = 0; i < n;) {
        if (s[i] != '"' && s[i] != '\'') {
            i++;
            continue;
        }
        size_t key = i + 1, key_end = string_end(s, i, n), j = key_end + 1;
        i = key;
        while (j < n && (s[j] == ' ' || s[j] == '\t'))
            j++;
        if (key_end >= n || j >= n || s[j] != ':')
            continue;
        for (j++; j < n && (s[j] == ' ' || s[j] == '\t'); j++)
            ;
        if (j >= n || (s[j] != '"' && s[j] != '\''))
            continue;
        size_t val = j + 1, val_end = string_end(s, j, n);
        if (val_end >= n)
            continue;
        i = val_end + 1;
        if (secret_name(s + key, key_end - key) && secret_value(s + val, val_end - val)) {
            buf_put(out, s + done, val - done);
            buf_puts(out, REDACTED);
            done = val_end;
            count++;
        }
    }
    buf_put(out, s + done, n - done);
    return count;
}

size_t redact_pairs(const char *text, struct buf *out)
{
    return pairs(text, strlen(text), out);
}

static void rule_pairs(struct buf *cur)
{
    struct buf out = BUF_INIT;
    if (pairs(cur->ptr, cur->len, &out))
        replace(cur, &out);
    buf_free(&out);
}

static void rule_urls(struct buf *cur)
{
    const char *s = cur->ptr;
    size_t n = cur->len, i = 0;
    if (!strstr(s, "://"))
        return;
    struct buf out = BUF_INIT;
    while (i < n) {
        const char *sep = strstr(s + i, "://");
        if (!sep) {
            buf_put(&out, s + i, n - i);
            break;
        }
        size_t a = (size_t)(sep - s) + 3, e = a;
        buf_put(&out, s + i, a - i);
        while (e < n && !strchr("/?#\"' \t\n", s[e]))
            e++;

        /* user:password@host keeps the user and drops the password. */
        const char *at = NULL, *colon = NULL;
        for (size_t k = a; k < e; k++)
            if (s[k] == '@')
                at = s + k;
        if (at)
            colon = memchr(s + a, ':', (size_t)(at - (s + a)));
        if (colon && secret_value(colon + 1, (size_t)(at - colon - 1))) {
            buf_put(&out, s + a, (size_t)(colon + 1 - (s + a)));
            buf_puts(&out, REDACTED);
            buf_put(&out, at, (size_t)(s + e - at));
        } else {
            buf_put(&out, s + a, e - a);
        }

        /* Query parameters with secret-sounding keys. */
        size_t u = e, k = e;
        while (u < n && !strchr("\"' \t\n", s[u]))
            u++;
        while (k < u) {
            char c = s[k++];
            buf_putc(&out, c);
            if (c != '?' && c != '&')
                continue;
            size_t key = k;
            while (k < u && !strchr("=&#", s[k]))
                k++;
            buf_put(&out, s + key, k - key);
            if (k >= u || s[k] != '=')
                continue;
            size_t keylen = k - key, val = ++k;
            buf_putc(&out, '=');
            while (k < u && s[k] != '&' && s[k] != '#')
                k++;
            if (secret_param(s + key, keylen) && secret_value(s + val, k - val)) {
                buf_puts(&out, REDACTED);
            } else {
                buf_put(&out, s + val, k - val);
            }
        }
        i = u;
    }
    replace(cur, &out);
}

static int in_charset(char c, enum charset cs)
{
    unsigned char u = (unsigned char)c;
    switch (cs) {
    case CS_ALNUM:
        return isalnum(u);
    case CS_ALNUM_US:
        return isalnum(u) || c == '_';
    case CS_B64URL:
        return isalnum(u) || c == '_' || c == '-';
    case CS_UPPER_DIGIT:
        return isupper(u) || isdigit(u);
    case CS_HEX:
        return isdigit(u) || (c >= 'a' && c <= 'f');
    case CS_JWT:
        return isalnum(u) || c == '_' || c == '-' || c == '.';
    }
    return 0;
}

/*
 * Length of a known token shape starting at s, or 0. Mid-word, as in xghp_...,
 * only a prefix of four bytes or more that ends in a separator counts, since
 * no identifier holds one; sk- would match inside mask-.
 */
static size_t shape_at(const char *s, int mid_word)
{
    for (size_t k = 0; k < ARRAY_LEN(shapes); k++) {
        size_t plen = strlen(shapes[k].prefix), run = 0, dots = 0;
        char last = shapes[k].prefix[plen - 1];
        if (mid_word && (plen < 4 || (last != '_' && last != '-')))
            continue;
        if (strncmp(s, shapes[k].prefix, plen) != 0)
            continue;
        while (s[plen + run] && in_charset(s[plen + run], shapes[k].cs))
            dots += s[plen + run++] == '.';
        if (run < shapes[k].min)
            continue;
        if (strcmp(shapes[k].prefix, "eyJ") == 0 && dots < 2)
            continue;
        return plen + run;
    }
    return 0;
}

static void rule_shapes(struct buf *cur)
{
    struct buf out = BUF_INIT;
    const char *s = cur->ptr;
    for (size_t i = 0; i < cur->len;) {
        size_t len = shape_at(s + i, i > 0 && isalnum((unsigned char)s[i - 1]));
        if (len) {
            buf_puts(&out, REDACTED);
            i += len;
        } else {
            buf_putc(&out, s[i++]);
        }
    }
    replace(cur, &out);
}

double redact_entropy(const char *s, size_t n)
{
    size_t count[256] = {0};
    double h = 0;
    for (size_t i = 0; i < n; i++)
        count[(unsigned char)s[i]]++;
    for (size_t k = 0; k < 256; k++) {
        if (count[k]) {
            double p = (double)count[k] / (double)n;
            h -= p * log2(p);
        }
    }
    return h;
}

/* Whether a run of token characters looks like generated key material. */
static int looks_random(const char *s, size_t n)
{
    size_t lower = 0, upper = 0, digit = 0, hexdigits = 0, nonhex = 0;
    if (n < 20)
        return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        lower += islower(c) != 0;
        upper += isupper(c) != 0;
        digit += isdigit(c) != 0;
        if (isxdigit(c))
            hexdigits++;
        else if (c != '-')
            nonhex++;
    }
    if (digit < 2 || lower + upper == 0)
        return 0;
    double h = redact_entropy(s, n);
    if (lower && upper && h >= 3.5)
        return 1;
    if (nonhex == 0 && hexdigits >= 32)
        return 1;
    return n >= 24 && digit >= 4 && h >= 4.0;
}

static int run_char(char c)
{
    return isalnum((unsigned char)c) || c == '_' || c == '+' || c == '-';
}

static void rule_entropy(struct buf *cur)
{
    const char *s = buf_str(cur);
    if (strpbrk(s, "/ \t\n"))
        return;
    struct buf out = BUF_INIT;
    for (size_t i = 0; i < cur->len;) {
        if (!run_char(s[i])) {
            buf_putc(&out, s[i++]);
            continue;
        }
        size_t j = i;
        while (j < cur->len && run_char(s[j]))
            j++;
        if (looks_random(s + i, j - i)) {
            buf_puts(&out, REDACTED);
        } else {
            buf_put(&out, s + i, j - i);
        }
        i = j;
    }
    replace(cur, &out);
}

char *redact_word(const char *w)
{
    char *r = by_name(w, NULL);
    if (r || w[0] == '\0')
        return r;
    if (strstr(w, "-----BEGIN") && strstr(w, "PRIVATE KEY"))
        return xstrdup(REDACTED);

    struct buf cur = BUF_INIT;
    buf_puts(&cur, w);
    rule_header(&cur);
    rule_pairs(&cur);
    rule_urls(&cur);
    rule_shapes(&cur);
    rule_entropy(&cur);
    if (strcmp(buf_str(&cur), w) == 0) {
        buf_free(&cur);
        return NULL;
    }
    return buf_detach(&cur);
}

int redact_reads_secret(const char *const *w, size_t n)
{
    for (size_t t = 0; t < n; t++) {
        for (size_t r = 0; r < ARRAY_LEN(stdin_secret); r++) {
            if (strcmp(sig_basename(w[t]), stdin_secret[r].tool) != 0 ||
                (stdin_secret[r].sub && !has_word(w, t + 1, n, stdin_secret[r].sub)))
                continue;
            if (!stdin_secret[r].opt)
                return 1;
            for (size_t k = t + 1; k < n; k++)
                if (sets_flag(w[k], stdin_secret[r].opt))
                    return 1;
        }
    }
    return 0;
}

static void set_out(char **out, size_t k, char *r, const char *orig, size_t *changed)
{
    if (r && strcmp(r, orig) == 0) {
        free(r);
        r = NULL;
    }
    out[k] = r;
    *changed += r != NULL;
}

size_t redact_command(const char *const *w, size_t n, char **out)
{
    size_t changed = 0, t = n; /* the word naming the tool whose rows apply, or n */
    int prev_claimed = 0;
    for (size_t k = 0; k < n; k++) {
        int claimed = 0;
        char *r = t < n ? by_rows(w, n, t, k, &claimed) : NULL;
        if (!claimed)
            r = by_name(w[k], k && !prev_claimed ? w[k - 1] : NULL);
        if (!claimed && !r)
            r = redact_word(w[k]);

        /* A row finds its value, not a token elsewhere in the word, as in -u ghp_...:x. */
        char *more = claimed ? redact_word(r ? r : w[k]) : NULL;
        if (more) {
            free(r);
            r = more;
        }
        set_out(out, k, r, w[k], &changed);
        prev_claimed = claimed;
        if (has_rows(sig_basename(w[k])))
            t = k;
    }

    /* A here-string, which entries keep among the words, is stdin too. */
    for (size_t k = 0; k < n && redact_reads_secret(w, n); k++) {
        if (strncmp(w[k], "<<<", 3) != 0)
            continue;
        size_t v = w[k][3] ? k : k + 1, skip = v == k ? 3 : 0;
        if (v >= n || !secret_value(w[v] + skip, strlen(w[v] + skip)))
            continue;
        if (out[v]) {
            free(out[v]);
            changed--;
        }
        set_out(out, v, xstrdup(skip ? "<<<" REDACTED : REDACTED), w[v], &changed);
    }
    return changed;
}

size_t redact_piped(const char *const *w, size_t n, char **out)
{
    size_t changed = 0, k = 0;
    for (size_t j = 0; j < n; j++)
        out[j] = NULL;
    while (k < n && !has_word(writers, 0, ARRAY_LEN(writers), sig_basename(w[k])))
        k++;
    if (k == n)
        return 0;

    /* echo's own options are not what it writes. */
    int echo = strcmp(sig_basename(w[k]), "echo") == 0;
    for (k++;
         echo && k < n && w[k][0] == '-' && w[k][1] && strspn(w[k] + 1, "neE") == strlen(w[k] + 1);
         k++)
        ;
    for (; k < n; k++)
        if (secret_value(w[k], strlen(w[k])))
            set_out(out, k, xstrdup(REDACTED), w[k], &changed);
    return changed;
}

char *redact_quote(const char *s)
{
    size_t n = strlen(s), plen = strlen(REDACTED);
    int safe = n > 0;
    for (size_t i = 0; i < n && safe; i++) {
        if (strncmp(s + i, REDACTED, plen) == 0) {
            i += plen - 1;
            continue;
        }
        safe = isalnum((unsigned char)s[i]) || strchr("_@%+=:,./-", s[i]) != NULL;
    }
    if (safe)
        return xstrdup(s);
    struct buf b = BUF_INIT;

    /* Double quotes read better around nested single quotes when nothing would expand. */
    if (strchr(s, '\'') && !strpbrk(s, "\"$`\\!")) {
        buf_printf(&b, "\"%s\"", s);
        return buf_detach(&b);
    }
    buf_putc(&b, '\'');
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '\'') {
            buf_puts(&b, "'\\''");
        } else {
            buf_putc(&b, s[i]);
        }
    }
    buf_putc(&b, '\'');
    return buf_detach(&b);
}
