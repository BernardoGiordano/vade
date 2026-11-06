#include "redact.h"

#include "sig.h"
#include "util.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static const char *const denied_tools[] = {
    "aws-vault", "bw",   "gopass",      "keepassxc-cli", "kwallet-query", "lpass",
    "op",        "pass", "secret-tool", "security",      "vault",
};

/* Tools whose short flag carries a secret. separate: the secret may also be the next word. */
static const struct {
    const char *tool;
    char flag;
    int separate;
} secret_tools[] = {
    {"curl", 'u', 1},       {"mariadb", 'p', 0},   {"mysql", 'p', 0},
    {"mysqladmin", 'p', 0}, {"mysqldump", 'p', 0}, {"mysqlimport", 'p', 0},
    {"mysqlshow", 'p', 0},  {"redis-cli", 'a', 1}, {"sshpass", 'p', 1},
};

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

static char secret_flag(const char *tool, int *separate)
{
    for (size_t k = 0; k < ARRAY_LEN(secret_tools); k++) {
        if (strcmp(tool, secret_tools[k].tool) == 0) {
            *separate = secret_tools[k].separate;
            return secret_tools[k].flag;
        }
    }
    *separate = 0;
    return 0;
}

int redact_secret_tool(const char *tool)
{
    int separate;
    return secret_flag(tool, &separate) != 0;
}

static int ends_with(const char *s, size_t n, const char *suffix)
{
    size_t m = strlen(suffix);
    return n >= m && memcmp(s + n - m, suffix, m) == 0;
}

/* Whether a flag, variable or parameter name suggests its value is a secret. */
static int secret_name(const char *s, size_t n)
{
    static const char *const words[] = {
        "pass",       "token",      "secret",      "apikey",      "api_key",    "api-key",
        "auth",       "credential", "private_key", "private-key", "privatekey", "access_key",
        "access-key", "accesskey",  "bearer",      "cookie",      "signature",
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
    return strcmp(low, "key") == 0 || ends_with(low, n, "_key") || ends_with(low, n, "-key");
}

static int secret_param(const char *s, size_t n)
{
    return secret_name(s, n) ||
           (n == 3 && (s[0] | 0x20) == 's' && (s[1] | 0x20) == 'i' && (s[2] | 0x20) == 'g');
}

static int prev_takes_secret(const char *prev, const char *stool)
{
    if (prev[0] != '-' || prev[1] == '\0' || strchr(prev, '='))
        return 0;
    if (stool) {
        /* With an attached value, as in -pSECRET, prev holds the secret, not a flag name. */
        int separate;
        char f = secret_flag(stool, &separate);
        if (f && prev[1] == f)
            return separate && prev[2] == '\0';
        if (strcmp(stool, "curl") == 0 &&
            (strcmp(prev, "--user") == 0 || strcmp(prev, "--proxy-user") == 0 ||
             strcmp(prev, "-U") == 0))
            return 1;
    }
    if (prev[1] != '-' && prev[2] == '\0')
        return 0;
    return secret_name(prev, strlen(prev));
}

/* prefix + user:<redacted> for curl credentials; NULL when there is no password part. */
static char *curl_userinfo(const char *prefix, const char *value)
{
    const char *colon = strchr(value, ':');
    if (!colon || !colon[1])
        return NULL;
    struct buf b = BUF_INIT;
    buf_puts(&b, prefix);
    buf_put(&b, value, (size_t)(colon + 1 - value));
    buf_puts(&b, REDACTED);
    return buf_detach(&b);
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
    struct buf out = BUF_INIT;
    buf_put(&out, cur->ptr, end);
    buf_puts(&out, REDACTED);
    replace(cur, &out);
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
        if (colon && colon + 1 < at) {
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
            if (k > val && secret_param(s + key, keylen)) {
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

/* Length of a known token shape starting at s, or 0. */
static size_t shape_at(const char *s)
{
    for (size_t k = 0; k < ARRAY_LEN(shapes); k++) {
        size_t plen = strlen(shapes[k].prefix), run = 0, dots = 0;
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
        size_t len = (i == 0 || !isalnum((unsigned char)s[i - 1])) ? shape_at(s + i) : 0;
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
    const char *s = cur->ptr;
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

char *redact_word(const char *w, const struct redact_ctx *ctx)
{
    int separate = 0, curl = ctx->stool && strcmp(ctx->stool, "curl") == 0;
    char f = ctx->stool ? secret_flag(ctx->stool, &separate) : 0;

    if (w[0] == '\0')
        return NULL;
    if (ctx->prev && prev_takes_secret(ctx->prev, ctx->stool))
        return curl ? curl_userinfo("", w) : xstrdup(REDACTED);

    const char *eq = strchr(w, '=');
    if (eq && eq[1] && (sig_is_assignment(w) || w[0] == '-') && secret_name(w, (size_t)(eq - w))) {
        struct buf b = BUF_INIT;
        buf_put(&b, w, (size_t)(eq + 1 - w));
        buf_puts(&b, REDACTED);
        return buf_detach(&b);
    }

    if (f && w[0] == '-' && w[1] == f && w[2]) {
        if (curl) {
            char prefix[3] = {'-', f, '\0'};
            return curl_userinfo(prefix, w + 2);
        }
        struct buf b = BUF_INIT;
        buf_printf(&b, "-%c%s", f, REDACTED);
        return buf_detach(&b);
    }

    if (strstr(w, "-----BEGIN") && strstr(w, "PRIVATE KEY"))
        return xstrdup(REDACTED);

    struct buf cur = BUF_INIT;
    buf_puts(&cur, w);
    rule_header(&cur);
    rule_urls(&cur);
    rule_shapes(&cur);
    rule_entropy(&cur);
    if (strcmp(buf_str(&cur), w) == 0) {
        buf_free(&cur);
        return NULL;
    }
    return buf_detach(&cur);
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
