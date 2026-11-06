#include "author.h"

#include "lookup.h"

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ALIASES_MAX 8
#define ALIAS_LEN   80

const char author_create_system[] =
    "You write entries for vade, a personal handbook of shell operations. An entry\n"
    "teaches an experienced developer to run one operation without help: what it\n"
    "achieves, the command, what each meaningful flag buys, and what goes wrong.\n"
    "Be brief and concrete. Never include secrets: write placeholders such as\n"
    "<token>, <host> or <branch> for anything specific to one invocation.\n"
    "\n"
    "Reply with the entry alone, in exactly this format:\n"
    "\n"
    "---\n"
    "id: <tool>/<slug>\n"
    "tools: [<primary tool>, <other tools involved>]\n"
    "aliases: [<three to six short phrases someone would type to find this>]\n"
    "---\n"
    "## Goal\n"
    "<one or two sentences on what the operation achieves>\n"
    "\n"
    "## Commands\n"
    "<the command line, generalized with placeholders>\n"
    "\n"
    "## Why these flags\n"
    "<a short paragraph for each flag that carries meaning; if none does, say so>\n"
    "\n"
    "## Gotchas\n"
    "<one to three things that go wrong, and how to recover>\n"
    "\n"
    "The slug is two to four lowercase words joined by hyphens. It names the\n"
    "operation, not its flags: git/merge-branch, not git/merge-no-ff.\n"
    "\n"
    "If one of the existing entries listed in the request already describes this\n"
    "operation, reply with only: DUPLICATE <id>\n";

const char author_enrich_system[] =
    "You maintain an entry in vade, a personal handbook of shell operations. A new\n"
    "flag combination of the command it documents has been run. Decide whether it\n"
    "changes what the command does in a way the entry does not already explain.\n"
    "\n"
    "If it does not, reply with only: NO VARIATION\n"
    "\n"
    "Flags that only change output format, verbosity or colour, and flags the\n"
    "entry already explains, never earn a variation. Only valuable knowledge does.\n"
    "\n"
    "If it does, reply with the variation alone, in exactly this format:\n"
    "\n"
    "### <the command line, generalized with placeholders>\n"
    "<two or three sentences: what these flags change and when to reach for them>\n"
    "\n"
    "Never include secrets: write placeholders such as <token> or <host>.\n";

void author_result_free(struct author_result *r)
{
    free(r->id);
    free(r->path);
    free(r->commit_error);
    memset(r, 0, sizeof *r);
}

const char *author_outcome_name(enum author_outcome o)
{
    static const char *const names[] = {"known",     "created", "enriched", "noted",
                                        "duplicate", "added",   "updated",  "aliased"};
    return names[o];
}

void author_context_from(const char *fine, const char *coarse, const char *tool, const char *text,
                         struct sig_context *c)
{
    memset(c, 0, sizeof *c);
    c->fine = xstrdup(fine);
    c->coarse = xstrdup(coarse);
    c->tool = xstrdup(tool);
    sig_context_add_use(&c->examples, &c->nexamples, &c->capexamples, text, 0);
}

/* Prompts ------------------------------------------------------------------ */

static void put_uses(struct buf *b, const struct use *u, size_t n, const char *skip)
{
    for (size_t k = 0; k < n; k++) {
        if (skip && strcmp(u[k].text, skip) == 0)
            continue;
        if (u[k].count > 0)
            buf_printf(b, "- (%lldx) %s\n", u[k].count, u[k].text);
        else
            buf_printf(b, "- %s\n", u[k].text);
    }
}

static void put_lines(struct buf *b, const char *title, const struct strlist *l)
{
    if (l->n == 0)
        return;
    buf_printf(b, "\n%s:\n", title);
    for (size_t k = 0; k < l->n; k++)
        buf_printf(b, "- %s\n", l->v[k]);
}

static void put_seen(struct buf *b, const struct sig_context *c)
{
    if (c->count == 0) {
        buf_puts(b, "Not in the log yet: the user pasted this command to ask about it.\n");
        return;
    }
    buf_printf(b, "Seen %lld time%s", c->count, c->count == 1 ? "" : "s");
    if (c->failed)
        buf_printf(b, ", %lld in commands that failed", c->failed);
    buf_puts(b, ".\n");
}

void author_create_prompt(const struct sig_context *c, const struct view *v, struct buf *user)
{
    buf_printf(user, "Signature: %s\nPrimary tool: %s\n", c->fine, c->tool);
    put_seen(user, c);
    buf_puts(user, "\nInvocations, most frequent first:\n");
    put_uses(user, c->examples, c->nexamples, NULL);

    int siblings = 0;
    for (size_t k = 0; k < c->nsiblings; k++)
        siblings += strcmp(c->siblings[k].text, c->fine) != 0;
    if (siblings) {
        buf_printf(user, "\nOther flag combinations of %s:\n", c->coarse);
        put_uses(user, c->siblings, c->nsiblings, c->fine);
    }
    put_lines(user, "Commands run just before", &c->before);
    put_lines(user, "Commands run just after", &c->after);
    if (c->dirs.n) {
        buf_puts(user, "\nWorking directories: ");
        for (size_t k = 0; k < c->dirs.n; k++)
            buf_printf(user, "%s%s", k ? ", " : "", c->dirs.v[k]);
        buf_putc(user, '\n');
    }

    buf_printf(user, "\nExisting entries for %s:\n", c->tool);
    int any = 0;
    for (size_t k = 0; k < v->n; k++) {
        const struct entry *e = v->v[k].e;
        if (!strlist_has(&e->tools, c->tool))
            continue;
        buf_printf(user, "- %s:", e->id);
        for (size_t m = 0; m < e->aliases.n; m++)
            buf_printf(user, "%s %s", m ? ";" : "", e->aliases.v[m]);
        buf_putc(user, '\n');
        any = 1;
    }
    if (!any)
        buf_puts(user, "(none)\n");
}

void author_enrich_prompt(const struct sig_context *c, const char *entry, struct buf *user)
{
    buf_printf(user, "New signature: %s\n", c->fine);
    put_seen(user, c);
    buf_puts(user, "\nInvocations:\n");
    put_uses(user, c->examples, c->nexamples, NULL);
    buf_printf(user, "\nThe entry:\n\n%s", entry);
}

/* Replies ------------------------------------------------------------------ */

/* The reply trimmed, without a code fence wrapped around all of it. */
static char *unwrap(const char *reply)
{
    const char *s = reply;
    while (isspace((unsigned char)*s))
        s++;
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1]))
        n--;
    if (n >= 3 && memcmp(s, "```", 3) == 0) {
        const char *nl = memchr(s, '\n', n);
        const char *last = s + n;
        while (last > s && last[-1] != '\n')
            last--;
        if (!nl)
            return xstrdup("");
        if (last > nl && s + n - last >= 3 && memcmp(last, "```", 3) == 0)
            n = (size_t)(last - s);
        n -= (size_t)(nl + 1 - s);
        s = nl + 1;
    }
    struct buf b = BUF_INIT;
    buf_put(&b, s, n);
    buf_putc(&b, '\n');
    return buf_detach(&b);
}

/* The first line of text that starts with prefix, or NULL. */
static const char *line_starting(const char *text, const char *prefix)
{
    size_t n = strlen(prefix);
    for (const char *p = text; p && *p;) {
        if (strncmp(p, prefix, n) == 0)
            return p;
        p = strchr(p, '\n');
        if (p)
            p++;
    }
    return NULL;
}

/* Drop a "# Title" line or blank lines before the first section. */
static void drop_title(struct entry *e)
{
    const char *p = e->body;
    for (;;) {
        const char *nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) : strlen(p);
        int blank = 1;
        for (size_t k = 0; k < n && blank; k++)
            blank = isspace((unsigned char)p[k]);
        if (!nl || !(blank || (n > 2 && p[0] == '#' && p[1] == ' ')))
            break;
        p = nl + 1;
    }
    if (p != e->body) {
        char *rest = xstrdup(p);
        free(e->body);
        e->body = rest;
    }
}

/* Storing ------------------------------------------------------------------ */

static struct kb *owner(struct author *a, const struct kb *kb)
{
    return kb == &a->kbs->project ? &a->kbs->project : &a->kbs->global;
}

static int store(struct author *a, struct kb *kb, const struct entry *e, const char *msg,
                 struct author_result *r, struct buf *err)
{
    struct buf warn = BUF_INIT, rel = BUF_INIT, path = BUF_INIT, cerr = BUF_INIT;
    int rc = kb_write_entry(kb, e, err);
    if (rc == 0)
        rc = kb_reindex(kb, &warn, err);
    if (rc == 0) {
        free(r->id);
        r->id = xstrdup(e->id);
        kb_entry_path(kb, e->id, &path);
        r->path = buf_detach(&path);
        if (!(kb->project ? a->review_project : a->review_global)) {
            buf_printf(&rel, "%s.md", e->id);
            const char *paths[] = {rel.ptr, "index.tsv"};
            if (kb_commit(kb, paths, 2, msg, &r->committed, &cerr) != 0)
                r->commit_error = buf_detach(&cerr);
        }
    }
    buf_free(&warn);
    buf_free(&rel);
    buf_free(&path);
    buf_free(&cerr);
    return rc;
}

/* Add sig to an entry's signatures and mark it verified today. */
static void add_signature(struct author *a, struct entry *e, const char *sig)
{
    struct strlist sigs = STRLIST_INIT;
    for (size_t k = 0; k < e->signatures.n; k++)
        strlist_push(&sigs, e->signatures.v[k]);
    strlist_add(&sigs, sig);
    entry_set_list(e, "signatures", &sigs);
    entry_set(e, "verified", a->today);
    strlist_free(&sigs);
}

static int enrich(struct author *a, struct kb *kb, const char *id, const struct sig_context *c,
                  struct author_result *r, struct buf *err)
{
    struct entry e;
    struct buf text = BUF_INIT, user = BUF_INIT, reply = BUF_INIT, clean = BUF_INIT, msg = BUF_INIT;
    char *body = NULL;
    if (kb_read_entry(kb, id, &e, err) != 0)
        return -1;
    entry_text(&e, &text);
    author_enrich_prompt(c, text.ptr, &user);
    int rc = model_complete(a->model, author_enrich_system, user.ptr, &reply, err);
    if (rc == 0) {
        body = unwrap(reply.ptr);
        if (strncmp(body, "NO VARIATION", 12) == 0) {
            r->outcome = AUTHOR_NOTED;
            buf_printf(&msg, "vade: note %s in %s", c->fine, id);
        } else {
            const char *h = line_starting(body, "### ");
            const char *nl = h ? strchr(h, '\n') : NULL;
            const char *t = nl;
            while (t && isspace((unsigned char)*t))
                t++;
            if (!t || !*t) {
                buf_puts(err, "the model's reply is neither NO VARIATION nor a ### variation");
                rc = -1;
            } else {
                r->scrubbed = entry_scrub(h, &clean);
                entry_add_variation(&e, clean.ptr);
                r->outcome = AUTHOR_ENRICHED;
                buf_printf(&msg, "vade: enrich %s with %s", id, c->fine);
            }
        }
    }
    if (rc == 0) {
        add_signature(a, &e, c->fine);
        rc = store(a, kb, &e, msg.ptr, r, err);
    }
    entry_free(&e);
    free(body);
    buf_free(&text);
    buf_free(&user);
    buf_free(&reply);
    buf_free(&clean);
    buf_free(&msg);
    return rc;
}

static int note_duplicate(struct author *a, const struct view *v, const char *reply,
                          const struct sig_context *c, struct author_result *r, struct buf *err)
{
    const char *s = reply + strlen("DUPLICATE");
    while (*s == ' ' || *s == '\t')
        s++;
    size_t n = 0;
    while (s[n] && !isspace((unsigned char)s[n]))
        n++;
    while (n && strchr(".,;:", s[n - 1]))
        n--;
    char *id = xstrndup(s, n);
    const struct view_item *it = NULL;
    for (size_t k = 0; k < v->n && !it; k++)
        if (strcmp(v->v[k].e->id, id) == 0)
            it = &v->v[k];
    int rc = -1;
    if (!it) {
        buf_printf(err, "the model called %s a duplicate of '%s', which does not exist", c->fine,
                   id);
    } else {
        struct kb *kb = owner(a, it->kb);
        struct entry e;
        struct buf msg = BUF_INIT;
        if (kb_read_entry(kb, id, &e, err) == 0) {
            add_signature(a, &e, c->fine);
            buf_printf(&msg, "vade: note %s in %s", c->fine, id);
            r->outcome = AUTHOR_DUPLICATE;
            rc = store(a, kb, &e, msg.ptr, r, err);
            entry_free(&e);
        }
        buf_free(&msg);
    }
    free(id);
    return rc;
}

/* Overwrite the fields vade owns and keep the model's choices within the rules. */
static int fix_fields(struct author *a, const struct sig_context *c, struct entry *e,
                      struct buf *err)
{
    if (!entry_valid_tool(c->tool)) {
        buf_printf(err, "'%s' cannot name a directory; vade does not file entries for it", c->tool);
        return -1;
    }
    const char *proposed = e->id && *e->id ? e->id : c->coarse;
    const char *slash = strrchr(proposed, '/');
    char *slug = entry_slug(slash ? slash + 1 : proposed);
    struct buf id = BUF_INIT;
    buf_printf(&id, "%s/%s", c->tool, slug);
    free(slug);
    entry_set(e, "id", id.ptr);
    buf_free(&id);

    struct strlist tools = STRLIST_INIT, aliases = STRLIST_INIT, sigs = STRLIST_INIT;
    strlist_push(&tools, c->tool);
    for (size_t k = 0; k < e->tools.n; k++)
        if (entry_valid_tool(e->tools.v[k]))
            strlist_add(&tools, e->tools.v[k]);
    for (size_t k = 0; k < e->aliases.n && aliases.n < ALIASES_MAX; k++) {
        const char *al = e->aliases.v[k];
        if (strlen(al) <= ALIAS_LEN && !strpbrk(al, "|\t\n"))
            strlist_add(&aliases, al);
    }
    strlist_add(&sigs, c->coarse);
    strlist_add(&sigs, c->fine);
    entry_set_list(e, "tools", &tools);
    entry_set_list(e, "aliases", &aliases);
    entry_set_list(e, "signatures", &sigs);
    entry_set(e, "verified", a->today);
    entry_set(e, "scope", a->target->scope);
    strlist_free(&tools);
    strlist_free(&aliases);
    strlist_free(&sigs);
    return 0;
}

/* Scrub secrets from e and parse it again, so the frontmatter is what gets written. */
static int scrub_entry(struct entry *e, int *scrubbed, struct buf *err)
{
    struct buf text = BUF_INIT, clean = BUF_INIT;
    entry_text(e, &text);
    *scrubbed = entry_scrub(text.ptr, &clean);
    entry_free(e);
    int rc = entry_parse(clean.ptr, e, err);
    buf_free(&text);
    buf_free(&clean);
    return rc;
}

/* Give e an id no entry in kb uses yet. */
static void unique_id(const struct kb *kb, struct entry *e)
{
    struct buf id = BUF_INIT, path = BUF_INIT;
    char *base = xstrdup(e->id);
    for (int k = 2;; k++) {
        buf_reset(&path);
        kb_entry_path(kb, e->id, &path);
        if (!kb_get(kb, e->id) && access(path.ptr, F_OK) != 0)
            break;
        buf_reset(&id);
        buf_printf(&id, "%s-%d", base, k);
        entry_set(e, "id", id.ptr);
    }
    free(base);
    buf_free(&id);
    buf_free(&path);
}

static int create(struct author *a, const struct view *v, const struct sig_context *c,
                  struct author_result *r, struct buf *err)
{
    struct buf user = BUF_INIT, reply = BUF_INIT, perr = BUF_INIT, msg = BUF_INIT;
    struct entry e;
    char *text = NULL;
    int parsed = 0;
    author_create_prompt(c, v, &user);
    int rc = model_complete(a->model, author_create_system, user.ptr, &reply, err);
    if (rc == 0) {
        text = unwrap(reply.ptr);
        if (strncmp(text, "DUPLICATE", 9) == 0) {
            rc = note_duplicate(a, v, text, c, r, err);
            goto done;
        }
        const char *found = line_starting(text, "---");
        char *start = found ? text + (found - text) : NULL;
        if (start)
            entry_drop_stray_fence(start);
        if (!start) {
            buf_printf(err, "the model's reply is not an entry: %.80s", text);
            rc = -1;
        } else if (entry_parse(start, &e, &perr) != 0) {
            buf_printf(err, "the drafted entry does not parse: %s", perr.ptr);
            rc = -1;
        } else {
            parsed = 1;
        }
    }
    if (rc == 0) {
        drop_title(&e);
        rc = fix_fields(a, c, &e, err);
    }
    if (rc == 0 && scrub_entry(&e, &r->scrubbed, &perr) != 0) {
        buf_printf(err, "the drafted entry does not parse once scrubbed: %s", perr.ptr);
        parsed = 0;
        rc = -1;
    }
    if (rc == 0 && (entry_check(&e, &perr) != 0 || entry_check_body(e.body, &perr) != 0)) {
        buf_printf(err, "the drafted entry is invalid: %s", perr.ptr);
        rc = -1;
    }
    if (rc == 0) {
        unique_id(a->target, &e);
        buf_printf(&msg, "vade: add %s", e.id);
        r->outcome = AUTHOR_CREATED;
        rc = store(a, a->target, &e, msg.ptr, r, err);
    }
    if (parsed)
        entry_free(&e);
done:
    free(text);
    buf_free(&user);
    buf_free(&reply);
    buf_free(&perr);
    buf_free(&msg);
    return rc;
}

/* Sweeping hand edits ------------------------------------------------------- */

void author_sweep_free(struct author_sweep *s)
{
    strlist_free(&s->left);
    memset(s, 0, sizeof *s);
}

/* <tool>/<slug>.md, the only place an entry can live. */
static int is_entry_path(const char *rel)
{
    const char *slash = strchr(rel, '/');
    size_t n = strlen(rel);
    return slash && rel[0] != '.' && slash[1] != '.' && !strchr(slash + 1, '/') && n > 3 &&
           strcmp(rel + n - 3, ".md") == 0;
}

static int sweep_entry(const struct kb *kb, const char *rel, int *scrubbed, struct buf *err)
{
    struct buf path = BUF_INIT, text = BUF_INIT, clean = BUF_INIT, why = BUF_INIT;
    struct entry e;
    char *want = xstrndup(rel, strlen(rel) - 3);
    int n = 0, rc = -1;
    buf_printf(&path, "%s/%s", kb->root, rel);
    if (access(path.ptr, F_OK) != 0) {
        rc = 0; /* deleted: the commit records that */
    } else if (read_file(path.ptr, ENTRY_MAX_SIZE, &text) != 0) {
        buf_puts(&why, strerror(errno));
    } else {
        n = entry_scrub(text.ptr, &clean);
        if (entry_parse(clean.ptr, &e, &why) == 0) {
            if (entry_check(&e, &why) == 0) {
                if (strcmp(e.id, want) != 0)
                    buf_printf(&why, "id '%s' does not match the file's path", e.id);
                else
                    rc = 0;
            }
            entry_free(&e);
        }
        if (rc == 0 && n > 0 && write_file(path.ptr, clean.ptr, clean.len) != 0) {
            buf_puts(&why, strerror(errno));
            rc = -1;
        }
    }
    if (rc == 0)
        *scrubbed += n;
    else
        buf_printf(err, "%s%s: %s", err->len ? "\n" : "", rel, buf_str(&why));
    free(want);
    buf_free(&path);
    buf_free(&text);
    buf_free(&clean);
    buf_free(&why);
    return rc;
}

int author_sweep(struct author *a, struct kb *kb, struct author_sweep *s, struct buf *warn,
                 struct buf *err)
{
    struct strlist changed = STRLIST_INIT, paths = STRLIST_INIT;
    struct buf msg = BUF_INIT;
    memset(s, 0, sizeof *s);
    s->review = kb->project ? a->review_project : a->review_global;
    int rc = kb_git_changed(kb->root, &changed, err);
    for (size_t k = 0; rc == 0 && k < changed.n; k++) {
        if (strcmp(changed.v[k], "index.tsv") == 0)
            continue;
        if (is_entry_path(changed.v[k])) {
            s->entries++;
            strlist_push(&paths, changed.v[k]);
        } else {
            strlist_push(&s->left, changed.v[k]);
        }
    }
    for (size_t k = 0; rc == 0 && !s->review && k < paths.n; k++)
        if (sweep_entry(kb, paths.v[k], &s->scrubbed, err) != 0)
            rc = -1;
    if (rc == 0 && !s->review) {
        rc = kb_reindex(kb, warn, err);
        strlist_push(&paths, "index.tsv");
        if (s->entries)
            buf_printf(&msg, "vade: sync %d entr%s", s->entries, s->entries == 1 ? "y" : "ies");
        else
            buf_puts(&msg, "vade: rebuild the index");
        if (rc == 0)
            rc = kb_commit(kb, (const char *const *)paths.v, paths.n, msg.ptr, &s->committed, err);
    }
    strlist_free(&changed);
    strlist_free(&paths);
    buf_free(&msg);
    return rc;
}

/* Entry points ------------------------------------------------------------- */

int author_documented(sqlite3 *db, const struct kbset *kbs, struct buf *err)
{
    struct view v;
    struct strlist sigs = STRLIST_INIT;
    kbset_view(kbs, &v);
    for (size_t k = 0; k < v.n; k++)
        for (size_t m = 0; m < v.v[k].e->signatures.n; m++)
            strlist_add(&sigs, v.v[k].e->signatures.v[m]);
    view_free(&v);
    int rc = logdb_documented(db, &sigs, err);
    strlist_free(&sigs);
    return rc;
}

int author_signature(struct author *a, const struct sig_context *c, struct author_result *r,
                     struct buf *err)
{
    struct view v;
    memset(r, 0, sizeof *r);
    kbset_view(a->kbs, &v);
    const struct view_item *known = lookup_sig(&v, c->fine);
    const struct view_item *near = known ? NULL : lookup_coarse(&v, c->coarse);
    int rc = 0;
    if (known) {
        r->outcome = AUTHOR_KNOWN;
        r->id = xstrdup(known->e->id);
    } else if (!a->model) {
        buf_puts(err, "no model is configured; set model in config.toml");
        rc = -1;
    } else if (near) {
        char *id = xstrdup(near->e->id);
        struct kb *kb = owner(a, near->kb);
        rc = enrich(a, kb, id, c, r, err);
        free(id);
    } else {
        rc = create(a, &v, c, r, err);
    }
    view_free(&v);
    return rc;
}

int author_add(struct author *a, const char *text, struct author_result *r, struct buf *err)
{
    struct buf clean = BUF_INIT, perr = BUF_INIT, msg = BUF_INIT;
    struct entry e;
    memset(r, 0, sizeof *r);
    r->scrubbed = entry_scrub(text, &clean);
    int rc = entry_parse(clean.ptr, &e, &perr);
    if (rc == 0) {
        if (!e.verified)
            entry_set(&e, "verified", a->today);
        entry_set(&e, "scope", a->target->scope);
        rc = entry_check(&e, &perr) != 0 || entry_check_body(e.body, &perr) != 0 ? -1 : 0;
        if (rc == 0) {
            int existed = kb_get(a->target, e.id) != NULL;
            r->outcome = existed ? AUTHOR_UPDATED : AUTHOR_ADDED;
            buf_printf(&msg, "vade: %s %s", existed ? "update" : "add", e.id);
            rc = store(a, a->target, &e, msg.ptr, r, err);
        } else {
            buf_puts(err, perr.ptr);
        }
        entry_free(&e);
    } else {
        buf_puts(err, perr.ptr);
    }
    buf_free(&clean);
    buf_free(&perr);
    buf_free(&msg);
    return rc;
}

int author_alias(struct author *a, const struct kb *kb, const char *id, const char *alias,
                 struct author_result *r, struct buf *err)
{
    struct kb *k = owner(a, kb);
    struct entry e;
    struct buf msg = BUF_INIT;
    memset(r, 0, sizeof *r);
    r->outcome = AUTHOR_ALIASED;
    if (!*alias || strlen(alias) > ALIAS_LEN || strpbrk(alias, "|\t\n")) {
        buf_printf(err, "'%s' cannot be an alias", alias);
        return -1;
    }
    if (kb_read_entry(k, id, &e, err) != 0)
        return -1;
    int rc = 0;
    if (strlist_has(&e.aliases, alias)) {
        r->id = xstrdup(id);
    } else {
        struct strlist aliases = STRLIST_INIT;
        for (size_t m = 0; m < e.aliases.n; m++)
            strlist_push(&aliases, e.aliases.v[m]);
        strlist_push(&aliases, alias);
        entry_set_list(&e, "aliases", &aliases);
        strlist_free(&aliases);
        buf_printf(&msg, "vade: alias '%s' for %s", alias, id);
        rc = store(a, k, &e, msg.ptr, r, err);
    }
    entry_free(&e);
    buf_free(&msg);
    return rc;
}
