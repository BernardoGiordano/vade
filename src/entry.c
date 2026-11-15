#include "entry.h"

#include "redact.h"
#include "sig.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define SLUG_MAX 48

static const char *const required[] = {"Goal", "Commands", "Why these flags", "Gotchas"};
static const char *const optional[] = {"See also", "Variations"};

enum {
    KEY_ID = 1,
    KEY_TOOLS = 2,
    KEY_ALIASES = 4,
    KEY_SIGS = 8,
    KEY_VERIFIED = 16,
    KEY_SCOPE = 32,
    KEY_EXTENDS = 64,
    KEY_TAGS = 128
};

struct line {
    const char *s;
    size_t n; /* without the newline or a trailing \r */
};

static int next_line(const char **p, struct line *l)
{
    if (!**p)
        return 0;
    const char *nl = strchr(*p, '\n');
    size_t n = nl ? (size_t)(nl - *p) : strlen(*p);
    l->s = *p;
    l->n = n && (*p)[n - 1] == '\r' ? n - 1 : n;
    *p += nl ? n + 1 : n;
    return 1;
}

static void trim(const char **s, size_t *n)
{
    while (*n && isspace((unsigned char)**s)) {
        (*s)++;
        (*n)--;
    }
    while (*n && isspace((unsigned char)(*s)[*n - 1]))
        (*n)--;
}

static int starts(const struct line *l, const char *prefix)
{
    size_t n = strlen(prefix);
    return l->n >= n && memcmp(l->s, prefix, n) == 0;
}

static int is_delim(const struct line *l)
{
    if (!starts(l, "---"))
        return 0;
    for (size_t k = 3; k < l->n; k++)
        if (!isspace((unsigned char)l->s[k]))
            return 0;
    return 1;
}

static int is_fence(const struct line *l)
{
    const char *s = l->s;
    size_t n = l->n;
    trim(&s, &n);
    return n >= 3 && memcmp(s, "```", 3) == 0;
}

/* "## Name" with the name trimmed, or 0 when l is not a level-2 heading. */
static int heading(const struct line *l, const char **name, size_t *n)
{
    if (!starts(l, "## "))
        return 0;
    *name = l->s + 3;
    *n = l->n - 3;
    trim(name, n);
    return 1;
}

static int name_is(const char *name, size_t n, const char *want)
{
    return strlen(want) == n && strncasecmp(name, want, n) == 0;
}

/* s trimmed, and without a backtick span that wraps all of it: "`git log`" is "git log". */
static void unquote(const char **s, size_t *n)
{
    trim(s, n);
    if (*n > 2 && (*s)[0] == '`' && (*s)[*n - 1] == '`' && !memchr(*s + 1, '`', *n - 2)) {
        (*s)++;
        *n -= 2;
        trim(s, n);
    }
}

/* Streams of entries --------------------------------------------------------- */

void entry_drop_stray_fence(char *text)
{
    int fences = 0;
    char *last = NULL;
    for (char *p = text; *p;) {
        char *nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) : strlen(p);
        if (n >= 3 && strncmp(p, "```", 3) == 0) {
            fences++;
            last = p;
        } else if (n > 0) {
            last = NULL;
        }
        p += nl ? n + 1 : n;
    }
    if (last && fences % 2 == 1)
        *last = '\0';
}

/* A frontmatter line: a lowercase key and a colon. */
static int is_key_line(const struct line *l)
{
    size_t k = 0;
    while (k < l->n && (islower((unsigned char)l->s[k]) || l->s[k] == '_'))
        k++;
    return k > 0 && k < l->n && l->s[k] == ':';
}

static void push_part(const char *s, size_t n, struct strlist *out)
{
    char *part = xstrndup(s, n);
    entry_drop_stray_fence(part);
    strlist_push(out, part);
    free(part);
}

void entry_split(const char *text, struct strlist *out)
{
    enum { OUTSIDE, FRONT, BODY } state = OUTSIDE;
    const char *start = text, *p = text;
    int fenced = 0;
    struct line l;
    for (;;) {
        const char *at = p;
        if (!next_line(&p, &l))
            break;
        if (state == OUTSIDE) {
            if (is_delim(&l)) {
                start = at;
                state = FRONT;
            }
        } else if (state == FRONT) {
            if (is_delim(&l)) {
                state = BODY;
                fenced = 0;
            }
        } else if (is_fence(&l)) {
            fenced = !fenced;
        } else if (!fenced && is_delim(&l)) {
            const char *q = p;
            struct line next;
            if (next_line(&q, &next) && is_key_line(&next)) {
                push_part(start, (size_t)(at - start), out);
                start = at;
                state = FRONT;
            }
        }
    }
    if (state != OUTSIDE)
        push_part(start, (size_t)(p - start), out);
}

/* Frontmatter parsing ------------------------------------------------------ */

static int rest_is_comment(const char *s, size_t n)
{
    size_t j = 0;
    while (j < n && (s[j] == ' ' || s[j] == '\t'))
        j++;
    return j == n || s[j] == '#';
}

static int scalar(const char *s, size_t n, char **out)
{
    struct buf b = BUF_INIT;
    if (n && (s[0] == '"' || s[0] == '\'')) {
        char q = s[0];
        size_t i = 1;
        for (; i < n; i++) {
            if (s[i] == q && q == '\'' && i + 1 < n && s[i + 1] == '\'') {
                i++;
            } else if (s[i] == q) {
                break;
            } else if (s[i] == '\\' && q == '"' && i + 1 < n) {
                i++;
            }
            buf_putc(&b, s[i]);
        }
        if (i >= n || !rest_is_comment(s + i + 1, n - i - 1)) {
            buf_free(&b);
            return -1;
        }
    } else {
        size_t end = n;
        for (size_t i = 0; i + 1 < n; i++) {
            if ((s[i] == ' ' || s[i] == '\t') && s[i + 1] == '#') {
                end = i;
                break;
            }
        }
        while (end && isspace((unsigned char)s[end - 1]))
            end--;
        buf_put(&b, s, end);
    }
    if (!b.ptr)
        buf_put(&b, "", 0);
    *out = buf_detach(&b);
    return 0;
}

static int push_item(const char *s, size_t n, struct strlist *out)
{
    char *v;
    trim(&s, &n);
    if (n == 0)
        return 0;
    if (scalar(s, n, &v) != 0)
        return -1;
    if (*v)
        strlist_push(out, v);
    free(v);
    return 0;
}

static int flow_list(const char *s, size_t n, struct strlist *out)
{
    size_t start = 1;
    char q = 0;
    for (size_t i = 1; i < n; i++) {
        char c = s[i];
        if (q) {
            if (c == q)
                q = 0;
            else if (c == '\\' && q == '"')
                i++;
            continue;
        }
        if (c == '"' || c == '\'') {
            q = c;
        } else if (c == ',' || c == ']') {
            if (push_item(s + start, i - start, out) != 0)
                return -1;
            start = i + 1;
            if (c == ']')
                return rest_is_comment(s + i + 1, n - i - 1) ? 0 : -1;
        }
    }
    return -1;
}

static int set_scalar(char **field, const char *s, size_t n)
{
    char *v;
    if (scalar(s, n, &v) != 0)
        return -1;
    free(*field);
    *field = v;
    return 0;
}

static int front_value(struct entry *e, const char *key, size_t klen, const char *v, size_t vn,
                       struct strlist **block, unsigned *seen)
{
    static const struct {
        const char *name;
        unsigned bit;
    } known[] = {{"id", KEY_ID},           {"tools", KEY_TOOLS},       {"aliases", KEY_ALIASES},
                 {"signatures", KEY_SIGS}, {"verified", KEY_VERIFIED}, {"scope", KEY_SCOPE},
                 {"extends", KEY_EXTENDS}, {"tags", KEY_TAGS}};
    unsigned bit = 0;
    for (size_t k = 0; k < ARRAY_LEN(known); k++)
        if (strlen(known[k].name) == klen && memcmp(known[k].name, key, klen) == 0)
            bit = known[k].bit;
    if (!bit)
        return 0;
    if (*seen & bit)
        return -2;
    *seen |= bit;

    struct strlist *list = bit == KEY_TOOLS     ? &e->tools
                           : bit == KEY_ALIASES ? &e->aliases
                           : bit == KEY_SIGS    ? &e->signatures
                           : bit == KEY_TAGS    ? &e->tags
                                                : NULL;
    if (!list)
        return set_scalar(bit == KEY_ID         ? &e->id
                          : bit == KEY_VERIFIED ? &e->verified
                          : bit == KEY_SCOPE    ? &e->scope
                                                : &e->extends,
                          v, vn);
    if (vn == 0 || v[0] == '#') {
        *block = list;
        return 0;
    }
    if (v[0] == '[')
        return flow_list(v, vn, list);
    return push_item(v, vn, list);
}

static int parse_front(struct entry *e, struct buf *err)
{
    const char *p = e->front;
    struct line l;
    struct strlist *block = NULL;
    unsigned seen = 0;
    for (int lineno = 2; next_line(&p, &l); lineno++) {
        const char *s = l.s;
        size_t n = l.n;
        trim(&s, &n);
        if (n == 0 || s[0] == '#')
            continue;
        if (l.s[0] == ' ' || l.s[0] == '\t' || l.s[0] == '-') {
            if (s[0] == '-' && (n == 1 || s[1] == ' ') && block) {
                if (push_item(s + 1, n - 1, block) != 0) {
                    buf_printf(err, "line %d: unterminated quote", lineno);
                    return -1;
                }
                continue;
            }
            buf_printf(err, "line %d: unsupported frontmatter syntax", lineno);
            return -1;
        }
        block = NULL;
        size_t klen = 0;
        while (klen < n && (isalnum((unsigned char)s[klen]) || s[klen] == '_' || s[klen] == '-'))
            klen++;
        if (klen == 0 || klen >= n || s[klen] != ':') {
            buf_printf(err, "line %d: expected 'key: value'", lineno);
            return -1;
        }
        const char *v = s + klen + 1;
        size_t vn = n - klen - 1;
        trim(&v, &vn);
        int rc = front_value(e, s, klen, v, vn, &block, &seen);
        if (rc != 0) {
            buf_printf(err, "line %d: %s '%.*s'", lineno,
                       rc == -2 ? "duplicate key" : "malformed value for", (int)klen, s);
            return -1;
        }
    }
    return 0;
}

int entry_parse(const char *text, struct entry *e, struct buf *err)
{
    const char *p = text;
    struct line l;
    memset(e, 0, sizeof *e);
    if (!next_line(&p, &l) || !is_delim(&l)) {
        buf_puts(err, "an entry starts with a --- line opening its frontmatter");
        return -1;
    }
    const char *front = p;
    for (;;) {
        const char *at = p;
        if (!next_line(&p, &l)) {
            buf_puts(err, "the frontmatter is not closed by a --- line");
            return -1;
        }
        if (is_delim(&l)) {
            e->front = xstrndup(front, (size_t)(at - front));
            e->body = xstrdup(p);
            break;
        }
    }
    if (parse_front(e, err) != 0) {
        entry_free(e);
        return -1;
    }
    return 0;
}

void entry_free(struct entry *e)
{
    free(e->id);
    strlist_free(&e->tools);
    strlist_free(&e->aliases);
    strlist_free(&e->signatures);
    strlist_free(&e->tags);
    free(e->verified);
    free(e->scope);
    free(e->extends);
    free(e->front);
    free(e->body);
    memset(e, 0, sizeof *e);
}

/* Validation --------------------------------------------------------------- */

static int slug_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

int entry_valid_tool(const char *tool)
{
    size_t n = 0;
    if (tool[0] == '.' || tool[0] == '-')
        return 0;
    for (; tool[n]; n++)
        if (!isalnum((unsigned char)tool[n]) && !strchr("._+-", tool[n]))
            return 0;
    return n > 0 && n <= 64;
}

int entry_valid_id(const char *id)
{
    const char *slash = strchr(id, '/');
    if (!slash || slash - id > 64)
        return 0;
    char dir[65];
    memcpy(dir, id, (size_t)(slash - id));
    dir[slash - id] = '\0';
    if (!entry_valid_tool(dir))
        return 0;
    const char *s = slash + 1;
    size_t n = strlen(s);
    if (n == 0 || n > 64 || !slug_char(s[0]) || !slug_char(s[n - 1]))
        return 0;
    for (size_t k = 0; k < n; k++)
        if (!slug_char(s[k]) && !(s[k] == '-' && s[k + 1] != '-'))
            return 0;
    return 1;
}

int entry_valid_sig(const char *sig)
{
    const char *colon = strchr(sig, ':');
    size_t n = colon ? (size_t)(colon - sig) : strlen(sig);
    char tool[65];
    if (n == 0 || n > 64)
        return 0;
    memcpy(tool, sig, n);
    tool[n] = '\0';
    if (!entry_valid_tool(tool))
        return 0;
    if (!colon)
        return 1;

    const char *sub = colon + 1;
    size_t m = 0;
    for (; sub[m] && sub[m] != ':'; m++)
        if (!slug_char(sub[m]) && sub[m] != '-' && sub[m] != '.')
            return 0;
    if (!sub[m])
        return m > 0;

    const char *f = sub + m + 1;
    if (!*f)
        return 0;
    while (*f) {
        if (f[0] != '-' || f[1] == '\0' || f[1] == ',')
            return 0;
        for (f++; *f && *f != ','; f++)
            if (!isgraph((unsigned char)*f) || *f == '|')
                return 0;
        if (*f == ',' && *++f == '\0')
            return 0;
    }
    return 1;
}

char *entry_sig_coarse(const char *sig)
{
    const char *a = strchr(sig, ':');
    const char *b = a ? strchr(a + 1, ':') : NULL;
    if (!b)
        return xstrdup(sig);
    return xstrndup(sig, (size_t)((b == a + 1 ? a : b) - sig));
}

static int valid_date(const char *d)
{
    if (strlen(d) != 10 || d[4] != '-' || d[7] != '-')
        return 0;
    for (int k = 0; k < 10; k++)
        if (k != 4 && k != 7 && !isdigit((unsigned char)d[k]))
            return 0;
    return 1;
}

static int valid_scope(const char *s)
{
    size_t n = 0;
    for (; s[n]; n++)
        if (!isalnum((unsigned char)s[n]) && !strchr("._-", s[n]))
            return 0;
    return n > 0 && n <= 64;
}

int entry_check(const struct entry *e, struct buf *err)
{
    if (!e->id || !entry_valid_id(e->id)) {
        buf_printf(err, "id '%s' must look like tool/lowercase-words", e->id ? e->id : "");
        return -1;
    }
    if (e->tools.n == 0) {
        buf_puts(err, "tools must list at least the primary tool");
        return -1;
    }
    for (size_t k = 0; k < e->tools.n; k++) {
        if (!entry_valid_tool(e->tools.v[k])) {
            buf_printf(err, "tool '%s' is not a command name", e->tools.v[k]);
            return -1;
        }
    }
    size_t dir = (size_t)(strchr(e->id, '/') - e->id);
    if (strlen(e->tools.v[0]) != dir || strncmp(e->tools.v[0], e->id, dir) != 0) {
        buf_printf(err, "the first tool, '%s', must match the id's directory", e->tools.v[0]);
        return -1;
    }
    if (e->signatures.n == 0) {
        buf_puts(err, "signatures must list at least one signature");
        return -1;
    }
    for (size_t k = 0; k < e->signatures.n; k++) {
        if (!entry_valid_sig(e->signatures.v[k])) {
            buf_printf(err,
                       "signature '%s' is malformed; quote signatures that contain commas, as in "
                       "\"tshark::-Y,-r\"",
                       e->signatures.v[k]);
            return -1;
        }
    }
    for (size_t k = 0; k < e->aliases.n; k++) {
        if (strpbrk(e->aliases.v[k], "|\t\n")) {
            buf_printf(err, "alias '%s' may not contain '|', tabs or newlines", e->aliases.v[k]);
            return -1;
        }
    }
    if (e->verified && !valid_date(e->verified)) {
        buf_printf(err, "verified '%s' must be a date, YYYY-MM-DD", e->verified);
        return -1;
    }
    if (e->scope && !valid_scope(e->scope)) {
        buf_printf(err, "scope '%s' must be global or a project name", e->scope);
        return -1;
    }
    return 0;
}

/* "- " or "* " opening a trimmed line. */
static int is_item(const char *s, size_t n)
{
    return n > 2 && strchr("-*", s[0]) && s[1] == ' ';
}

int entry_says_none(const char *section)
{
    static const char *const words[] = {"none", "nothing", "n/a"};
    const char *p = section;
    struct line l;
    int fence = 0;
    while (next_line(&p, &l)) {
        int code = fence;
        fence ^= is_fence(&l);
        const char *s = l.s;
        size_t n = l.n;
        trim(&s, &n);
        if (n == 0 || is_fence(&l))
            continue;
        if (code)
            return 0;
        if (is_item(s, n)) {
            s += 2;
            n -= 2;
            trim(&s, &n);
        }
        while (n && strchr(".!", s[n - 1]))
            n--;
        int none = 0;
        for (size_t k = 0; k < ARRAY_LEN(words) && !none; k++)
            none = name_is(s, n, words[k]);
        if (!none)
            return 0;
    }
    return 1;
}

/*
 * Gotchas name at least one, each a list item, so a renderer never runs two
 * together. An indented line or one right under an item continues it, and code
 * fences may stand anywhere.
 */
static int check_gotchas(const char *body, struct buf *err)
{
    char *section = entry_section(body, "Gotchas");
    const char *p = section;
    struct line l;
    int fence = 0, open = 0, items = 0, loose = 0, rc = 0;
    while (next_line(&p, &l)) {
        if (is_fence(&l)) {
            fence = !fence;
            open = 0;
            continue;
        }
        const char *s = l.s;
        size_t n = l.n;
        int indented = n && isspace((unsigned char)s[0]);
        trim(&s, &n);
        if (fence)
            continue;
        if (n == 0) {
            open = 0;
            continue;
        }
        if (is_item(s, n))
            items++;
        else if (!open && !indented)
            loose = 1;
        open = 1;
    }
    if (entry_says_none(section)) {
        buf_puts(err, "section '## Gotchas' names no gotcha; an entry that only explains its "
                      "flags is not kept");
        rc = -1;
    } else if (loose || items == 0) {
        buf_puts(err, "section '## Gotchas' is not a bullet list; start each gotcha with '- '");
        rc = -1;
    }
    free(section);
    return rc;
}

/*
 * The entry a See also item names at the start of s: a relative link, a
 * [[wikilink]] or a bare id. Sets id, the text to link and how much of s the
 * reference spans. Returns 0 when s names no entry.
 */
static int see_also_ref(const char *s, size_t n, char **id, char **text, size_t *used)
{
    const char *target = s, *label = NULL, *close = NULL, *end = s + n;
    size_t tn, ln = 0;
    if (n > 4 && strncmp(s, "[[", 2) == 0) {
        for (const char *c = s + 2; c + 1 < end && !close; c++)
            if (c[0] == ']' && c[1] == ']')
                close = c;
        if (!close)
            return 0;
        target = s + 2;
        tn = (size_t)(close - target);
        const char *bar = memchr(target, '|', tn);
        if (bar) {
            label = bar + 1;
            ln = (size_t)(close - label);
            tn = (size_t)(bar - target);
        }
        *used = (size_t)(close + 2 - s);
    } else if (n > 1 && s[0] == '[') {
        const char *paren;
        close = memchr(s, ']', n);
        if (!close || close + 1 >= end || close[1] != '(' ||
            !(paren = memchr(close, ')', (size_t)(end - close))))
            return 0;
        label = s + 1;
        ln = (size_t)(close - label);
        target = close + 2;
        tn = (size_t)(paren - target);
        *used = (size_t)(paren + 1 - s);
    } else {
        tn = 0;
        while (tn < n && !isspace((unsigned char)s[tn]))
            tn++;
        while (tn && strchr(",;:.", s[tn - 1]))
            tn--;
        *used = tn;
        if (tn > 2 && s[0] == '`' && s[tn - 1] == '`') {
            target++;
            tn -= 2;
        }
    }
    for (;;) {
        if (tn > 3 && strncmp(target, "../", 3) == 0) {
            target += 3;
            tn -= 3;
        } else if (tn > 2 && strncmp(target, "./", 2) == 0) {
            target += 2;
            tn -= 2;
        } else if (tn > 1 && target[0] == '/') {
            target++;
            tn--;
        } else {
            break;
        }
    }
    if (tn > 3 && strncmp(target + tn - 3, ".md", 3) == 0)
        tn -= 3;
    char *t = xstrndup(target, tn);
    if (!entry_valid_id(t)) {
        free(t);
        return 0;
    }
    trim(&label, &ln);
    *id = t;
    *text = ln ? xstrndup(label, ln) : xstrdup(t);
    return 1;
}

/* The reference opening a See also line, or 0 when the line is not an item that names an entry. */
static int see_also_item(const struct line *l, char **id, char **text, const char **rest,
                         size_t *rn)
{
    const char *s = l->s;
    size_t n = l->n, used;
    trim(&s, &n);
    if (!is_item(s, n))
        return 0;
    s += 2;
    n -= 2;
    trim(&s, &n);
    if (!see_also_ref(s, n, id, text, &used))
        return 0;
    *rest = s + used;
    *rn = n - used;
    return 1;
}

void entry_see_also(const char *body, struct strlist *ids)
{
    char *section = entry_section(body, "See also");
    const char *p = section ? section : "", *rest;
    struct line l;
    char *id, *text;
    size_t rn;
    while (next_line(&p, &l)) {
        if (see_also_item(&l, &id, &text, &rest, &rn)) {
            strlist_add(ids, id);
            free(id);
            free(text);
        }
    }
    free(section);
}

/* See also lists entries, one item each. */
static int check_see_also(const char *body, struct buf *err)
{
    char *section = entry_section(body, "See also");
    const char *p = section ? section : "", *rest;
    struct line l;
    char *id, *text;
    size_t rn;
    int rc = 0;
    while (rc == 0 && next_line(&p, &l)) {
        if (see_also_item(&l, &id, &text, &rest, &rn)) {
            free(id);
            free(text);
        } else if (l.n) {
            buf_printf(err,
                       "section '## See also' lists entries, one '- ' item each, as in '- "
                       "git/merge-branch'; '%.*s' names none",
                       (int)l.n, l.s);
            rc = -1;
        }
    }
    free(section);
    return rc;
}

static int section_index(const char *name, size_t n)
{
    for (size_t k = 0; k < ARRAY_LEN(required); k++)
        if (name_is(name, n, required[k]))
            return (int)k;
    for (size_t k = 0; k < ARRAY_LEN(optional); k++)
        if (name_is(name, n, optional[k]))
            return (int)(ARRAY_LEN(required) + k);
    return -1;
}

int entry_check_body(const char *body, struct buf *err)
{
    enum { NSECT = ARRAY_LEN(required) + ARRAY_LEN(optional) };
    int seen[NSECT] = {0}, filled[NSECT] = {0}, cur = -1, fence = 0;
    const char *p = body, *name;
    size_t n;
    struct line l;
    while (next_line(&p, &l)) {
        if (!fence && heading(&l, &name, &n)) {
            cur = section_index(name, n);
            if (cur < 0) {
                buf_printf(err, "unknown section '## %.*s'", (int)n, name);
                return -1;
            }
            if (seen[cur]++) {
                buf_printf(err, "section '## %.*s' appears twice", (int)n, name);
                return -1;
            }
            continue;
        }
        if (is_fence(&l))
            fence = !fence;
        const char *s = l.s;
        size_t len = l.n;
        trim(&s, &len);
        if (len == 0)
            continue;
        if (cur < 0) {
            buf_puts(err, "text before the first section; the body starts with ## Goal");
            return -1;
        }
        filled[cur] = 1;
    }
    for (size_t k = 0; k < ARRAY_LEN(required); k++) {
        if (!seen[k] || !filled[k]) {
            buf_printf(err, "section '## %s' is %s", required[k], seen[k] ? "empty" : "missing");
            return -1;
        }
    }
    return check_gotchas(body, err) != 0 ? -1 : check_see_also(body, err);
}

/* Editing ------------------------------------------------------------------ */

static int needs_quote(const char *s)
{
    size_t n = strlen(s);
    if (n == 0 || isspace((unsigned char)s[0]) || isspace((unsigned char)s[n - 1]))
        return 1;
    if (strchr("-?:,[]{}#&*!|>'\"%@`", s[0]))
        return 1;
    return strpbrk(s, ",[]{}\"\t\n") || strstr(s, ": ") || strstr(s, " #");
}

static void put_scalar(struct buf *b, const char *s)
{
    if (!needs_quote(s)) {
        buf_puts(b, s);
        return;
    }
    buf_putc(b, '"');
    for (; *s; s++) {
        if (*s == '"' || *s == '\\')
            buf_putc(b, '\\');
        buf_putc(b, *s);
    }
    buf_putc(b, '"');
}

/* Set key's line in the frontmatter to value, or drop it when value is NULL. */
static void front_put(struct entry *e, const char *key, const char *value)
{
    struct buf out = BUF_INIT;
    const char *p = e->front;
    struct line l;
    size_t klen = strlen(key);
    int done = 0, skipping = 0;
    while (next_line(&p, &l)) {
        if (skipping && l.n && (l.s[0] == ' ' || l.s[0] == '\t' || l.s[0] == '-'))
            continue;
        skipping = 0;
        if (!done && l.n > klen && memcmp(l.s, key, klen) == 0 && l.s[klen] == ':') {
            if (value)
                buf_printf(&out, "%s: %s\n", key, value);
            done = skipping = 1;
            continue;
        }
        buf_put(&out, l.s, l.n);
        buf_putc(&out, '\n');
    }
    if (!done && value)
        buf_printf(&out, "%s: %s\n", key, value);
    free(e->front);
    e->front = buf_detach(&out);
}

void entry_set(struct entry *e, const char *key, const char *value)
{
    struct buf v = BUF_INIT;
    if (value)
        put_scalar(&v, value);
    front_put(e, key, value ? v.ptr : NULL);
    buf_free(&v);
    char **field = strcmp(key, "id") == 0         ? &e->id
                   : strcmp(key, "verified") == 0 ? &e->verified
                   : strcmp(key, "scope") == 0    ? &e->scope
                   : strcmp(key, "extends") == 0  ? &e->extends
                                                  : NULL;
    if (field) {
        free(*field);
        *field = value ? xstrdup(value) : NULL;
    }
}

void entry_set_list(struct entry *e, const char *key, const struct strlist *items)
{
    struct buf v = BUF_INIT;
    buf_putc(&v, '[');
    for (size_t k = 0; k < items->n; k++) {
        if (k)
            buf_puts(&v, ", ");
        put_scalar(&v, items->v[k]);
    }
    buf_putc(&v, ']');
    front_put(e, key, v.ptr);
    buf_free(&v);

    struct strlist *list = strcmp(key, "tools") == 0        ? &e->tools
                           : strcmp(key, "aliases") == 0    ? &e->aliases
                           : strcmp(key, "signatures") == 0 ? &e->signatures
                           : strcmp(key, "tags") == 0       ? &e->tags
                                                            : NULL;
    if (list && list != items) {
        strlist_free(list);
        for (size_t k = 0; k < items->n; k++)
            strlist_push(list, items->v[k]);
    }
}

void entry_text(const struct entry *e, struct buf *out)
{
    buf_puts(out, "---\n");
    buf_puts(out, e->front);
    if (e->front[0] && e->front[strlen(e->front) - 1] != '\n')
        buf_putc(out, '\n');
    buf_puts(out, "---\n");
    buf_puts(out, e->body);
}

/* Locate section name: [*start, *end) spans its content, *next the following heading. */
static int find_section(const char *body, const char *name, const char **start, const char **end)
{
    const char *p = body, *hname;
    size_t hn;
    struct line l;
    int fence = 0, in = 0;
    while (next_line(&p, &l)) {
        if (!fence && heading(&l, &hname, &hn)) {
            if (in) {
                *end = l.s;
                return 1;
            }
            if (name_is(hname, hn, name)) {
                in = 1;
                *start = p;
            }
            continue;
        }
        if (is_fence(&l))
            fence = !fence;
    }
    if (in)
        *end = p;
    return in;
}

char *entry_section(const char *body, const char *name)
{
    const char *start, *end;
    if (!find_section(body, name, &start, &end))
        return NULL;
    size_t n = (size_t)(end - start);
    trim(&start, &n);
    return xstrndup(start, n);
}

/* Teaching notes ------------------------------------------------------------- */

/* Past the sentence that starts at s and the space after it. */
static const char *sentence_end(const char *s)
{
    static const char *const abbreviations[] = {"e.g", "i.e", "etc", "vs"};
    int tick = 0;
    for (const char *p = s; *p; p++) {
        if (*p == '`')
            tick = !tick;
        if (tick || !strchr(".!?", *p) || (p[1] && !isspace((unsigned char)p[1])))
            continue;
        int abbreviated = 0;
        for (size_t k = 0; k < ARRAY_LEN(abbreviations) && !abbreviated; k++) {
            size_t n = strlen(abbreviations[k]);
            abbreviated = (size_t)(p - s) >= n && strncasecmp(p - n, abbreviations[k], n) == 0 &&
                          (p - n == s || !isalpha((unsigned char)(p - n)[-1]));
        }
        if (abbreviated)
            continue;
        for (p++; isspace((unsigned char)*p); p++)
            ;
        return p;
    }
    return s + strlen(s);
}

char *entry_sentences(const char *text, int count)
{
    const char *end = text;
    for (int k = 0; k < count; k++)
        end = sentence_end(end);
    size_t n = (size_t)(end - text);
    trim(&text, &n);
    return xstrndup(text, n);
}

/* The paragraphs and list items of a section, outside code fences, each on one line. */
static void section_blocks(const char *section, struct strlist *out)
{
    struct buf b = BUF_INIT;
    struct line l;
    const char *p = section;
    int fence = 0;
    while (next_line(&p, &l)) {
        const char *s = l.s;
        size_t n = l.n;
        trim(&s, &n);
        int code = fence || is_fence(&l);
        int item = is_item(s, n);
        fence ^= is_fence(&l);
        if ((code || n == 0 || item) && b.len) {
            strlist_push(out, b.ptr);
            buf_reset(&b);
        }
        if (code || n == 0)
            continue;
        if (item) {
            s += 2;
            n -= 2;
            trim(&s, &n);
        }
        if (b.len)
            buf_putc(&b, ' ');
        buf_put(&b, s, n);
    }
    if (b.len)
        strlist_push(out, b.ptr);
    buf_free(&b);
}

/*
 * Whether word spells a flag in want for the tool in coarse: -xzf spells -f.
 * A word want lists whole counts too, as -list does beside -keystore.
 */
static int spells_wanted(const char *coarse, const char *word, const struct strlist *want)
{
    struct strlist flags = STRLIST_INIT;
    char whole[64];
    if (sig_flag(word, whole, sizeof whole) && strlist_has(want, whole))
        return 1;
    int hit = 0;
    sig_word_flags(coarse, word, &flags);
    for (size_t k = 0; k < flags.n && !hit; k++)
        hit = strlist_has(want, flags.v[k]);
    strlist_free(&flags);
    return hit;
}

/*
 * The first flag in block, as the block spells it, copied to flag, and where it
 * stands. With want, only a word that spells a flag it lists counts. Without
 * want, a flag inside a backtick span counts only as the span's first word.
 */
static const char *block_flag(const char *block, const char *coarse, const struct strlist *want,
                              char *flag, size_t cap)
{
    int tick = 0, first = 0;
    const char *p = block;
    while (*p) {
        if (*p == '`') {
            tick = !tick;
            first = tick;
            p++;
            continue;
        }
        if (isspace((unsigned char)*p)) {
            p++;
            continue;
        }
        size_t n = strcspn(p, "` \t\r\n");
        const char *w = p;
        size_t wn = n;
        while (wn && strchr("*_(\"'[", *w)) {
            w++;
            wn--;
        }
        while (wn && strchr(",.;:)*_\"'!?]", w[wn - 1]))
            wn--;
        char *word = xstrndup(w, wn);
        int found = sig_flag(word, flag, cap) &&
                    (want ? spells_wanted(coarse, word, want) : !tick || first);
        free(word);
        if (found)
            return p;
        first = 0;
        p += n;
    }
    return NULL;
}

void flag_note_free(struct flag_note *note)
{
    free(note->flag);
    free(note->why);
    memset(note, 0, sizeof *note);
}

int entry_flag_note(const char *body, const char *fine, struct flag_note *note)
{
    struct strlist blocks = STRLIST_INIT, want = STRLIST_INIT;
    char *section = entry_section(body, "Why these flags");
    char flag[64];
    memset(note, 0, sizeof *note);
    if (section)
        section_blocks(section, &blocks);
    sig_flags(fine, &want);
    char *coarse = fine ? entry_sig_coarse(fine) : NULL;
    for (int pass = want.n ? 0 : 1; pass < 2 && !note->flag; pass++) {
        for (size_t k = 0; k < blocks.n && !note->flag; k++) {
            const char *start = blocks.v[k];
            const char *hit =
                block_flag(start, coarse, pass == 0 ? &want : NULL, flag, sizeof flag);
            if (!hit)
                continue;
            for (const char *next; (next = sentence_end(start)) <= hit;)
                start = next;
            note->flag = xstrdup(flag);
            note->why = entry_sentences(start, 2);
        }
    }
    strlist_free(&blocks);
    strlist_free(&want);
    free(coarse);
    free(section);
    return note->flag ? 0 : 1;
}

/* Whether line holds flag as a word of its own, so -r does not match --rebase. */
static int line_uses(const char *line, const char *flag)
{
    size_t n = strlen(flag);
    for (const char *p = line; (p = strstr(p, flag)) != NULL; p++) {
        int before = p == line || isspace((unsigned char)p[-1]) || strchr("'\"(", p[-1]);
        int after = !p[n] || (!isalnum((unsigned char)p[n]) && p[n] != '-');
        if (before && after)
            return 1;
    }
    return 0;
}

char *entry_command(const char *body, const char *flag)
{
    char *section = entry_section(body, "Commands");
    char *first = NULL, *match = NULL;
    const char *p = section ? section : "";
    struct line l;
    while (!match && next_line(&p, &l)) {
        const char *s = l.s;
        size_t n = l.n;
        trim(&s, &n);
        if (n == 0 || is_fence(&l) || s[0] == '#')
            continue;
        char *text = xstrndup(s, n);
        if (flag && line_uses(text, flag)) {
            match = text;
        } else if (!first) {
            first = text;
        } else {
            free(text);
        }
    }
    free(section);
    if (match) {
        free(first);
        return match;
    }
    return first;
}

/* Each command line of text, with lines that end in a backslash joined to the next. */
static void command_lines(const char *text, struct strlist *out)
{
    struct buf command = BUF_INIT;
    const char *p = text;
    struct line l;
    while (next_line(&p, &l)) {
        const char *s = l.s;
        size_t n = l.n;
        trim(&s, &n);
        if (!command.len && (n == 0 || is_fence(&l) || s[0] == '#'))
            continue;
        if (n && s[n - 1] == '\\') {
            buf_put(&command, s, n - 1);
            buf_putc(&command, ' ');
            continue;
        }
        buf_put(&command, s, n);
        strlist_add(out, buf_str(&command));
        buf_reset(&command);
    }
    if (command.len)
        strlist_add(out, buf_str(&command));
    buf_free(&command);
}

void entry_commands(const char *body, struct strlist *out)
{
    char *section = entry_section(body, "Commands");
    struct strlist variations = STRLIST_INIT, texts = STRLIST_INIT;
    command_lines(section ? section : "", out);
    entry_variations(body, &variations, &texts);
    for (size_t k = 0; k < variations.n; k++)
        command_lines(variations.v[k], out);
    strlist_free(&variations);
    strlist_free(&texts);
    free(section);
}

void entry_flag_notes(const char *body, const char *fine, struct strlist *out)
{
    struct strlist blocks = STRLIST_INIT, want = STRLIST_INIT, left = STRLIST_INIT;
    char *section = entry_section(body, "Why these flags");
    char *coarse = fine ? entry_sig_coarse(fine) : NULL;
    char flag[64];
    if (section)
        section_blocks(section, &blocks);
    sig_flags(fine, &want);
    for (size_t k = 0; k < blocks.n && want.n; k++) {
        for (const char *start = blocks.v[k]; *start && want.n;) {
            const char *end = sentence_end(start);
            char *sentence = xstrndup(start, (size_t)(end - start));
            int named = 0;
            for (size_t f = 0; f < want.n; f++) {
                struct strlist one = STRLIST_INIT;
                strlist_push(&one, want.v[f]);
                if (block_flag(sentence, coarse, &one, flag, sizeof flag))
                    named = 1;
                else
                    strlist_push(&left, want.v[f]);
                strlist_free(&one);
            }
            if (named) {
                char *note = entry_sentences(sentence, 1);
                strlist_add(out, note);
                free(note);
            }
            free(sentence);
            strlist_free(&want);
            want = left;
            memset(&left, 0, sizeof left);
            start = end;
        }
    }
    strlist_free(&blocks);
    strlist_free(&want);
    free(coarse);
    free(section);
}

/* Whether text between s and end holds a code fence line. */
static int has_fence(const char *s, const char *end)
{
    char *text = xstrndup(s, (size_t)(end - s));
    const char *p = text;
    struct line l;
    int found = 0;
    while (!found && next_line(&p, &l))
        found = is_fence(&l);
    free(text);
    return found;
}

/* The stored form ------------------------------------------------------------ */

/*
 * Copy the lines of [s, e) to out, giving sh to a fence that opens with no
 * language, or only to the first fence when first is set.
 */
static void copy_sh(const char *s, const char *e, int first, struct buf *out)
{
    const char *p = s;
    struct line l;
    int fence = 0, given = 0;
    while (p < e && next_line(&p, &l)) {
        const char *t = l.s;
        size_t n = l.n;
        trim(&t, &n);
        int delim = is_fence(&l), opens = delim && !fence;
        if (opens && n == 3 && !(first && given)) {
            buf_put(out, l.s, (size_t)(t + 3 - l.s));
            buf_puts(out, "sh");
            buf_put(out, t + 3, (size_t)(p - (t + 3)));
        } else {
            buf_put(out, l.s, (size_t)(p - l.s));
        }
        given |= opens;
        fence ^= delim;
    }
}

static void store_commands(const char *s, const char *e, struct buf *out)
{
    const char *t = s;
    size_t n = (size_t)(e - s);
    trim(&t, &n);
    if (n == 0 || has_fence(s, e)) {
        copy_sh(s, e, 0, out);
        return;
    }
    buf_puts(out, "```sh\n");
    buf_put(out, t, n);
    buf_puts(out, "\n```\n");
    if (*e)
        buf_putc(out, '\n');
}

/*
 * Split prose into the first sentence of its opening paragraph, without a
 * closing period, and the rest, trimmed. Prose that opens with a list item, a
 * fence or a heading has no such sentence.
 */
static void lead_sentence(const char *s, const char *e, struct buf *title, struct buf *rest)
{
    struct buf para = BUF_INIT, tail = BUF_INIT;
    const char *p = s, *after = s;
    struct line l;
    while (p < e && next_line(&p, &l)) {
        const char *t = l.s;
        size_t n = l.n;
        trim(&t, &n);
        if (n == 0 && !para.len) {
            after = p;
            continue;
        }
        if (n == 0 || is_item(t, n) || is_fence(&l) || strchr("#>", t[0]))
            break;
        if (para.len)
            buf_putc(&para, ' ');
        buf_put(&para, t, n);
        after = p;
    }
    const char *text = buf_str(&para), *end = sentence_end(text), *t = text;
    size_t n = (size_t)(end - text);
    trim(&t, &n);
    while (n && t[n - 1] == '.')
        n--;
    buf_put(title, t, n);
    buf_puts(&tail, end);
    if (*end)
        buf_putc(&tail, '\n');
    buf_put(&tail, after, (size_t)(e - after));
    t = buf_str(&tail);
    n = tail.len;
    trim(&t, &n);
    buf_put(rest, t, n);
    buf_free(&para);
    buf_free(&tail);
}

/* One variation, from its ### line to e. One headed by its command gets a title and a fence. */
static void store_variation(const char *s, const char *e, struct buf *out)
{
    const char *p = s, *q;
    struct line h, l;
    next_line(&p, &h);
    int titled = 0;
    for (q = p; !titled && q < e && next_line(&q, &l);) {
        const char *t = l.s;
        size_t n = l.n;
        trim(&t, &n);
        if (n == 0)
            continue;
        titled = is_fence(&l) ? 1 : -1;
    }
    const char *c = h.s + 4;
    size_t cn = h.n - 4;
    unquote(&c, &cn);
    if (titled == 1 || cn == 0) {
        copy_sh(s, e, 1, out);
        return;
    }
    struct buf title = BUF_INIT, rest = BUF_INIT;
    lead_sentence(p, e, &title, &rest);
    if (title.len)
        buf_printf(out, "### %s\n", title.ptr);
    else
        buf_printf(out, "### `%.*s`\n", (int)cn, c);
    buf_printf(out, "\n```sh\n%.*s\n```\n", (int)cn, c);
    if (rest.len)
        buf_printf(out, "\n%s\n", rest.ptr);
    if (*e)
        buf_putc(out, '\n');
    buf_free(&title);
    buf_free(&rest);
}

/* Text before the first ### line stays as it is. */
static void store_variations(const char *s, const char *e, struct buf *out)
{
    const char *p = s, *start = s;
    struct line l;
    int fence = 0, open = 0;
    while (p < e) {
        const char *at = p;
        next_line(&p, &l);
        if (!fence && starts(&l, "### ")) {
            if (open)
                store_variation(start, at, out);
            else
                buf_put(out, s, (size_t)(at - s));
            start = at;
            open = 1;
        }
        fence ^= is_fence(&l);
    }
    if (open)
        store_variation(start, e, out);
    else
        buf_put(out, s, (size_t)(e - s));
}

/* Each item that names an entry, as a link relative to the entry's own directory. */
static void store_links(const char *s, const char *e, struct buf *out)
{
    const char *p = s, *rest;
    struct line l;
    char *id, *text;
    size_t rn;
    while (p < e && next_line(&p, &l)) {
        if (see_also_item(&l, &id, &text, &rest, &rn)) {
            buf_printf(out, "- [%s](../%s.md)%.*s", text, id, (int)rn, rest);
            buf_put(out, l.s + l.n, (size_t)(p - (l.s + l.n)));
            free(id);
            free(text);
        } else {
            buf_put(out, l.s, (size_t)(p - l.s));
        }
    }
}

void entry_body_stored(const char *body, struct buf *out)
{
    enum { OTHER, COMMANDS, VARIATIONS, LINKS } kind = OTHER;
    const char *p = body, *start = body, *name;
    size_t n;
    struct line l;
    int fence = 0;
    for (;;) {
        const char *at = p;
        int more = next_line(&p, &l);
        if (more && (fence || !heading(&l, &name, &n))) {
            fence ^= is_fence(&l);
            continue;
        }
        if (kind == COMMANDS)
            store_commands(start, at, out);
        else if (kind == VARIATIONS)
            store_variations(start, at, out);
        else if (kind == LINKS)
            store_links(start, at, out);
        else
            buf_put(out, start, (size_t)(at - start));
        if (!more)
            break;
        buf_put(out, at, (size_t)(p - at));
        kind = name_is(name, n, "Commands")     ? COMMANDS
               : name_is(name, n, "Variations") ? VARIATIONS
               : name_is(name, n, "See also")   ? LINKS
                                                : OTHER;
        start = p;
    }
}

/* A tool as a tag Obsidian reads: letters, digits, _ and -, and not only digits. */
static char *tool_tag(const char *tool)
{
    char *tag = xstrdup(tool);
    int digits = 1;
    for (char *c = tag; *c; c++) {
        if (!isalnum((unsigned char)*c) && *c != '_')
            *c = '-';
        digits = digits && isdigit((unsigned char)*c);
    }
    if (digits) {
        free(tag);
        return NULL;
    }
    return tag;
}

int entry_normalize(struct entry *e)
{
    struct buf body = BUF_INIT, clean = BUF_INIT;
    struct strlist tags = STRLIST_INIT;
    entry_body_stored(e->body, &body);
    int scrubbed = entry_scrub(body.ptr, &clean);
    free(e->body);
    e->body = buf_detach(&clean);
    for (size_t k = 0; k < e->tools.n; k++) {
        char *tag = tool_tag(e->tools.v[k]);
        if (tag)
            strlist_add(&tags, tag);
        free(tag);
    }
    for (size_t k = 0; k < e->tags.n; k++)
        strlist_add(&tags, e->tags.v[k]);
    if (tags.n)
        entry_set_list(e, "tags", &tags);
    strlist_free(&tags);
    buf_free(&body);
    return scrubbed;
}

/* A titled variation's text opens with its title, as a sentence. */
static void push_variation(const struct buf *head, const struct buf *code, const struct buf *text,
                           int titled, struct strlist *commands, struct strlist *texts)
{
    struct buf lead = BUF_INIT;
    const char *h = buf_str(head);
    size_t hn = head->len;
    if (titled) {
        buf_puts(&lead, h);
        if (hn && text->len)
            buf_puts(&lead, strchr(".!?:", h[hn - 1]) ? " " : ". ");
        strlist_push(commands, buf_str(code));
    } else {
        unquote(&h, &hn);
        char *command = xstrndup(h, hn);
        strlist_push(commands, command);
        free(command);
    }
    buf_puts(&lead, buf_str(text));
    strlist_push(texts, buf_str(&lead));
    buf_free(&lead);
}

void entry_variations(const char *body, struct strlist *commands, struct strlist *texts)
{
    char *section = entry_section(body, "Variations");
    struct buf head = BUF_INIT, code = BUF_INIT, text = BUF_INIT;
    const char *p = section ? section : "";
    struct line l;
    enum { LEAD, CODE, PROSE } at = LEAD;
    int open = 0, titled = 0, fence = 0;
    while (next_line(&p, &l)) {
        if (!fence && starts(&l, "### ")) {
            if (open)
                push_variation(&head, &code, &text, titled, commands, texts);
            const char *s = l.s + 4;
            size_t n = l.n - 4;
            trim(&s, &n);
            buf_reset(&head);
            buf_put(&head, s, n);
            buf_reset(&code);
            buf_reset(&text);
            open = 1;
            titled = 0;
            at = LEAD;
            continue;
        }
        const char *s = l.s;
        size_t n = l.n;
        trim(&s, &n);
        int delim = is_fence(&l);
        if (!open || n == 0) {
            fence ^= delim;
            continue;
        }

        /* A fence right under the heading holds the commands, so the heading is a title. */
        if (at == LEAD && delim) {
            titled = fence = 1;
            at = CODE;
            continue;
        }
        if (at == CODE) {
            if (delim) {
                fence = 0;
                at = PROSE;
            } else {
                if (code.len)
                    buf_putc(&code, '\n');
                buf_put(&code, l.s, l.n);
            }
            continue;
        }
        at = PROSE;
        fence ^= delim;
        if (!fence && !delim && is_item(s, n)) {
            s += 2;
            n -= 2;
            trim(&s, &n);
        }
        if (text.len)
            buf_putc(&text, ' ');
        buf_put(&text, s, n);
    }
    if (open)
        push_variation(&head, &code, &text, titled, commands, texts);
    buf_free(&head);
    buf_free(&code);
    buf_free(&text);
    free(section);
}

/* Whether a line of [start, end) repeats the heading that opens t. */
static int has_heading(const char *start, const char *end, const char *t, size_t tn)
{
    const char *h = t;
    size_t hn = strcspn(t, "\n");
    hn = hn < tn ? hn : tn;
    trim(&h, &hn);
    if (hn <= 4 || strncmp(h, "### ", 4) != 0)
        return 0;
    struct line l;
    for (const char *p = start; p < end && next_line(&p, &l);) {
        const char *s = l.s;
        size_t n = l.n;
        trim(&s, &n);
        if (n == hn && memcmp(s, h, hn) == 0)
            return 1;
    }
    return 0;
}

int entry_add_variation(struct entry *e, const char *text)
{
    const char *start, *end, *t = text;
    size_t tn = strlen(text);
    struct buf b = BUF_INIT;
    trim(&t, &tn);
    int found = find_section(e->body, "Variations", &start, &end);
    if (found && has_heading(start, end, t, tn))
        return 1;
    if (found) {
        size_t keep = (size_t)(end - e->body);
        while (keep && isspace((unsigned char)e->body[keep - 1]))
            keep--;
        buf_put(&b, e->body, keep);
        buf_puts(&b, "\n\n");
        buf_put(&b, t, tn);
        buf_puts(&b, "\n");
        if (*end) {
            buf_puts(&b, "\n");
            buf_puts(&b, end);
        }
    } else {
        size_t keep = strlen(e->body);
        while (keep && isspace((unsigned char)e->body[keep - 1]))
            keep--;
        buf_put(&b, e->body, keep);
        buf_puts(&b, "\n\n## Variations\n\n");
        buf_put(&b, t, tn);
        buf_puts(&b, "\n");
    }
    free(e->body);
    e->body = buf_detach(&b);
    return 0;
}

/* Secrets ------------------------------------------------------------------ */

/* The words of one command in a line, or one word of prose. */
struct scrub_group {
    size_t first;
    size_t n;
    int pipe; /* a pipe follows it */
};

/* In code, a quote that closes before the next backtick keeps its spaces in the word. */
static size_t word_end(const char *s, size_t i, size_t n, int code)
{
    while (i < n && !isspace((unsigned char)s[i]) && s[i] != '`') {
        const char *close = code && (s[i] == '\'' || s[i] == '"') && i + 1 < n
                                ? memchr(s + i + 1, s[i], n - i - 1)
                                : NULL;
        if (close && !memchr(s + i, '`', (size_t)(close - (s + i))))
            i = (size_t)(close - s);
        i++;
    }
    return i;
}

static int is_separator(const char *w, size_t n)
{
    static const char *const seps[] = {"|", "|&", "||", "&&", ";", "&"};
    for (size_t k = 0; k < ARRAY_LEN(seps); k++)
        if (strlen(seps[k]) == n && memcmp(w, seps[k], n) == 0)
            return 1;
    return 0;
}

/*
 * Scrub one line. Code, which is the whole line or what backticks hold, is
 * judged a command at a time, so a flag or tool vouches for the word after
 * it. Prose is judged a word at a time.
 */
static int scrub_line(const char *s, size_t n, int code_line, struct buf *out)
{
    struct scrub_group *g = NULL;
    size_t *span = NULL, ng = 0, capg = 0, nspan = 0, capspan = 0;
    int tick = 0, open = 0, changed = 0;
    for (size_t i = 0; i < n;) {
        if (s[i] == '`' || isspace((unsigned char)s[i])) {
            /* A pipe joins commands only within one stretch of code. */
            if (s[i] == '`') {
                tick = !tick;
                open = 0;
                if (ng)
                    g[ng - 1].pipe = 0;
            }
            i++;
            continue;
        }
        int code = code_line || tick;
        size_t j = word_end(s, i, n, code);
        if (code && is_separator(s + i, j - i)) {
            if (open)
                g[ng - 1].pipe = s[i] == '|' && (j - i == 1 || s[i + 1] == '&');
            open = 0;
        } else {
            if (!open) {
                struct scrub_group fresh = {nspan / 2, 0, 0};
                VEC_PUSH(g, ng, capg, fresh);
            }
            VEC_PUSH(span, nspan, capspan, i);
            VEC_PUSH(span, nspan, capspan, j);
            g[ng - 1].n++;
            open = code;
        }
        i = j;
    }

    /* Each word bare, with the quotes around a whole word set aside. */
    size_t nw = nspan / 2;
    char **text = xcalloc(nw + 1, sizeof *text), **repl = xcalloc(nw + 1, sizeof *repl);
    char *quote = xcalloc(nw + 1, 1);
    for (size_t k = 0; k < nw; k++) {
        const char *w = s + span[2 * k];
        size_t len = span[2 * k + 1] - span[2 * k];
        if (len >= 2 && (w[0] == '\'' || w[0] == '"') && w[len - 1] == w[0] &&
            !memchr(w + 1, w[0], len - 2)) {
            quote[k] = w[0];
            text[k] = xstrndup(w + 1, len - 2);
        } else {
            text[k] = xstrndup(w, len);
        }
    }
    for (size_t k = 0; k < ng; k++)
        redact_command((const char *const *)text + g[k].first, g[k].n, repl + g[k].first);

    /* echo pw | sudo -S: what the writer sends is the reader's secret. */
    for (size_t k = 0; k + 1 < ng; k++) {
        const char *const *next = (const char *const *)text + g[k + 1].first;
        if (!g[k].pipe || !redact_reads_secret(next, g[k + 1].n))
            continue;
        char **piped = xcalloc(g[k].n, sizeof *piped);
        redact_piped((const char *const *)text + g[k].first, g[k].n, piped);
        for (size_t m = 0; m < g[k].n; m++) {
            if (piped[m]) {
                free(repl[g[k].first + m]);
                repl[g[k].first + m] = piped[m];
            }
        }
        free(piped);
    }

    size_t pos = 0;
    for (size_t k = 0; k < nw; k++) {
        buf_put(out, s + pos, span[2 * k] - pos);
        if (repl[k]) {
            if (quote[k])
                buf_putc(out, quote[k]);
            buf_puts(out, repl[k]);
            if (quote[k])
                buf_putc(out, quote[k]);
            changed++;
        } else {
            buf_put(out, s + span[2 * k], span[2 * k + 1] - span[2 * k]);
        }
        pos = span[2 * k + 1];
        free(text[k]);
        free(repl[k]);
    }
    buf_put(out, s + pos, n - pos);
    free(text);
    free(repl);
    free(quote);
    free(span);
    free(g);
    return changed;
}

int entry_scrub(const char *text, struct buf *out)
{
    const char *p = text;
    struct line l;
    int changed = 0, fence = 0, commands = 0;
    while (next_line(&p, &l)) {
        const char *name;
        size_t hn;
        if (!fence && heading(&l, &name, &hn))
            commands = name_is(name, hn, "Commands");
        if (is_fence(&l))
            fence = !fence;

        /* "key": "value" pairs first, since a space can split one across words. */
        struct buf line = BUF_INIT, paired = BUF_INIT;
        buf_put(&line, l.s, l.n);
        changed += (int)redact_pairs(buf_str(&line), &paired);
        changed += scrub_line(buf_str(&paired), paired.len, fence || commands, out);
        buf_free(&line);
        buf_free(&paired);
        if (l.s + l.n < p)
            buf_putc(out, '\n');
    }
    if (!out->ptr)
        buf_put(out, "", 0);
    return changed;
}

int entry_redact(const char *text, const struct strlist *values, struct buf *out)
{
    struct buf cur = BUF_INIT;
    buf_replace_all(text, values, REDACTED, &cur);
    entry_scrub(cur.ptr, out);
    buf_free(&cur);
    return strcmp(buf_str(out), text) != 0;
}

/* Helpers ------------------------------------------------------------------ */

char *entry_slug(const char *text)
{
    struct buf b = BUF_INIT;
    int gap = 0;
    for (const char *s = text; *s; s++) {
        char c = (char)tolower((unsigned char)*s);
        if (slug_char(c)) {
            int dash = gap && b.len;
            if (b.len + (size_t)dash + 1 > SLUG_MAX)
                break;
            if (dash)
                buf_putc(&b, '-');
            buf_putc(&b, c);
            gap = 0;
        } else {
            gap = 1;
        }
    }
    if (b.len == 0) {
        buf_free(&b);
        return xstrdup("entry");
    }
    return buf_detach(&b);
}
