#include "author.h"

#include "lookup.h"
#include "sig.h"

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ALIASES_MAX 8
#define ALIAS_LEN   80
#define EXAMPLE_MAX 72

const char author_create_system[] =
    "You write entries for vade, a personal handbook of shell operations. An entry\n"
    "teaches an experienced developer to run one operation without help: what it\n"
    "achieves, the command, and what goes wrong. The reader knows what common flags\n"
    "do, so explain a flag only when its effect would surprise them. Be brief and\n"
    "concrete. Never include secrets: write placeholders such as <token>, <host> or\n"
    "<branch> for anything specific to one invocation.\n"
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
    "```sh\n"
    "<the command line, generalized with placeholders>\n"
    "```\n"
    "\n"
    "## Why these flags\n"
    "<a sentence or two for each flag whose effect would surprise someone who knows\n"
    "the tool; if none would, write None.>\n"
    "\n"
    "## Gotchas\n"
    "- <one to three bullets, each something that goes wrong and how to recover>\n"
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
    "### <what these flags achieve, in a few words>\n"
    "\n"
    "```sh\n"
    "<the command line, generalized with placeholders>\n"
    "```\n"
    "\n"
    "<two or three sentences: what these flags change and when to reach for them>\n"
    "\n"
    "Never include secrets: write placeholders such as <token> or <host>.\n";

const char author_scope_note[] =
    "This repository has its own handbook. Add the line scope: project to the\n"
    "frontmatter of an entry that is only true in this repository, and scope: global\n"
    "to one that holds anywhere.\n";

void author_result_free(struct author_result *r)
{
    free(r->id);
    free(r->path);
    free(r->commit_error);
    strlist_free(&r->signed_from);
    strlist_free(&r->skipped);
    memset(r, 0, sizeof *r);
}

const char *author_outcome_name(enum author_outcome o)
{
    static const char *const names[] = {"known",     "created", "enriched", "noted",
                                        "duplicate", "added",   "aliased",  "edited"};
    return names[o];
}

void author_report(const struct author_result *r, const char *label, struct term *out,
                   struct term *err)
{
    static const enum term_tone tones[] = {TONE_PLAIN, TONE_GOOD, TONE_GOOD, TONE_PLAIN,
                                           TONE_PLAIN, TONE_GOOD, TONE_GOOD, TONE_GOOD};
    term_status(out, tones[r->outcome], TERM_WORD, author_outcome_name(r->outcome), "%-*s  %s",
                AUTHOR_ID_WIDTH, r->id ? r->id : "-", label);
    if (r->signed_from.n) {
        struct buf sigs = BUF_INIT;
        for (size_t k = 0; k < r->signed_from.n; k++)
            buf_printf(&sigs, "%s%s",
                       !k                         ? ""
                       : k + 1 < r->signed_from.n ? ", "
                                                  : " and ",
                       r->signed_from.v[k]);
        term_detail(out, TERM_WORD + 2, "signed %s from its commands", sigs.ptr);
        buf_free(&sigs);
    }
    if (r->scrubbed)
        term_say(err, "redacted %d secret-looking word%s in %s", r->scrubbed,
                 r->scrubbed == 1 ? "" : "s", r->id ? r->id : "a draft");
    if (r->commit_error)
        term_say(err, "%s is written but not committed: %s", r->id, r->commit_error);
    for (size_t k = 0; k < r->skipped.n; k++)
        term_say(err, "skipped %s", r->skipped.v[k]);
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

    struct strlist tool = STRLIST_INIT;
    strlist_push(&tool, c->tool);
    buf_printf(user, "\nExisting entries for %s:\n", c->tool);
    if (author_list_entries(v, &tool, user) == 0)
        buf_puts(user, "(none)\n");
    strlist_free(&tool);
}

size_t author_list_entries(const struct view *v, const struct strlist *tools, struct buf *out)
{
    size_t listed = 0;
    for (size_t k = 0; k < v->n; k++) {
        const struct entry *e = v->v[k].e;
        int match = 0;
        for (size_t m = 0; m < tools->n && !match; m++)
            match = strlist_has(&e->tools, tools->v[m]);
        if (!match)
            continue;
        buf_printf(out, "- %s:", e->id);
        for (size_t m = 0; m < e->aliases.n; m++)
            buf_printf(out, "%s %s", m ? ";" : "", e->aliases.v[m]);
        buf_putc(out, '\n');
        listed++;
    }
    return listed;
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

/* The base a finished draft belongs in. Unsure knowledge stays in the project, where review holds
 * it. */
static struct kb *route(const struct author *a, const struct entry *e)
{
    struct kbset *s = a->kbs;
    if (!a->route)
        return a->target;
    if (!s->has_project)
        return &s->global;
    if (!s->has_global)
        return &s->project;
    if (e->scope)
        return strcmp(e->scope, "global") == 0 ? &s->global : &s->project;

    /* With no scope, a draft that names an entry goes where that entry is. */
    if (e->extends && !kb_get(&s->project, e->extends) && kb_get(&s->global, e->extends))
        return &s->global;
    return &s->project;
}

/* Take the write lock and read both bases again, to see what others wrote during a draft. */
static int write_begin(struct author *a, int *lock, struct buf *err)
{
    struct kbset *s = a->kbs;
    if (kb_lock(lock, err) != 0)
        return -1;
    if ((s->has_global && kb_reload(&s->global, err) != 0) ||
        (s->has_project && kb_reload(&s->project, err) != 0)) {
        kb_unlock(*lock);
        return -1;
    }
    return 0;
}

/* Write e in the stored form, index it and commit, unless review holds its base. */
static int store(struct author *a, struct kb *kb, struct entry *e, const char *msg,
                 struct author_result *r, struct buf *err)
{
    struct buf warn = BUF_INIT, rel = BUF_INIT, path = BUF_INIT, cerr = BUF_INIT;
    r->scrubbed += entry_normalize(e);
    int rc = kb_write_entry(kb, e, err);
    if (rc == 0)
        rc = kb_reindex(kb, &warn, err);

    /* The index leaves out a file it cannot read, and the report says which. */
    for (const char *p = buf_str(&warn); *p;) {
        size_t n = strcspn(p, "\n");
        char *line = xstrndup(p, n);
        strlist_add(&r->skipped, line);
        free(line);
        p += n + (p[n] == '\n');
    }
    if (rc == 0) {
        free(r->id);
        free(r->path);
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

static void result_known(const struct kb *kb, const char *id, struct author_result *r)
{
    struct buf path = BUF_INIT;
    r->outcome = AUTHOR_KNOWN;
    free(r->id);
    free(r->path);
    r->id = xstrdup(id);
    kb_entry_path(kb, id, &path);
    r->path = buf_detach(&path);
}

/* The first entry in kb that lists sig. */
static const struct entry *entry_listing(const struct kb *kb, const char *sig)
{
    for (size_t k = 0; k < kb->n; k++)
        if (strlist_has(&kb->ents[k].signatures, sig))
            return &kb->ents[k];
    return NULL;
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

static int alias_fits(const char *alias)
{
    return *alias && strlen(alias) <= ALIAS_LEN && !strpbrk(alias, "|\t\n");
}

/* The programs sigs name, "git:merge:--no-ff" naming git. */
static void sig_programs(const struct strlist *sigs, struct strlist *out)
{
    for (size_t k = 0; k < sigs->n; k++) {
        char *program = xstrndup(sigs->v[k], strcspn(sigs->v[k], ":"));
        if (entry_valid_tool(program))
            strlist_add(out, program);
        free(program);
    }
}

/* tools join e's own, which stay first. */
static void add_tools(struct entry *e, const struct strlist *tools)
{
    struct strlist all = STRLIST_INIT;
    for (size_t k = 0; k < e->tools.n; k++)
        strlist_push(&all, e->tools.v[k]);
    for (size_t k = 0; k < tools->n; k++)
        strlist_add(&all, tools->v[k]);
    entry_set_list(e, "tools", &all);
    strlist_free(&all);
}

/*
 * Join sigs to the entry id in kb, with the programs they name when with_tools
 * is set and variation as new prose when there is one. Aliases never move. A
 * signature any entry in kb lists stays where it is, and with every one listed
 * already, nothing changes. The caller holds the lock.
 */
static int fold(struct author *a, struct kb *kb, const char *id, const struct strlist *sigs,
                int with_tools, const char *variation, enum author_outcome outcome,
                struct author_result *r, struct buf *err)
{
    struct entry e;
    struct buf msg = BUF_INIT;
    struct strlist fresh = STRLIST_INIT;
    const struct entry *listed = NULL;
    if (kb_read_entry(kb, id, &e, err) != 0)
        return -1;
    for (size_t k = 0; k < sigs->n; k++) {
        const struct entry *has = entry_listing(kb, sigs->v[k]);
        if (!has)
            strlist_push(&fresh, sigs->v[k]);
        listed = listed ? listed : has;
    }
    int rc = 0;
    if (!fresh.n) {
        result_known(kb, listed ? listed->id : id, r);
    } else {
        for (size_t k = 0; k < fresh.n; k++)
            add_signature(a, &e, fresh.v[k]);
        if (with_tools) {
            struct strlist tools = STRLIST_INIT;
            sig_programs(&fresh, &tools);
            add_tools(&e, &tools);
            strlist_free(&tools);
        }
        r->outcome = outcome;
        if (variation && entry_add_variation(&e, variation) == 0) {
            buf_printf(&msg, "vade: enrich %s with %s", id, fresh.v[0]);
        } else {
            buf_printf(&msg, "vade: note %s in %s", fresh.v[0], id);

            /* A variation the entry already has adds only its signatures. */
            if (variation)
                r->outcome = AUTHOR_NOTED;
        }
        rc = store(a, kb, &e, msg.ptr, r, err);
    }
    entry_free(&e);
    strlist_free(&fresh);
    buf_free(&msg);
    return rc;
}

static int fold_locked(struct author *a, struct kb *kb, const char *id, const struct strlist *sigs,
                       int with_tools, const char *variation, enum author_outcome outcome,
                       struct author_result *r, struct buf *err)
{
    int lock;
    if (write_begin(a, &lock, err) != 0)
        return -1;
    int rc = fold(a, kb, id, sigs, with_tools, variation, outcome, r, err);
    kb_unlock(lock);
    return rc;
}

static int is_fence_line(const char *s)
{
    return strncmp(s + strspn(s, " \t"), "```", 3) == 0;
}

/* The code of a Commands section: what its fences hold, or every line when it has none. */
static void commands_code(const char *section, struct buf *out)
{
    int fenced = 0, in = 0;
    for (const char *p = section; *p && !fenced; p += *p == '\n') {
        fenced = is_fence_line(p);
        p += strcspn(p, "\n");
    }
    for (const char *p = section; *p;) {
        size_t n = strcspn(p, "\n");
        const char *s = p;
        p += n + (p[n] == '\n');
        if (is_fence_line(s))
            in = !in;
        else if (strspn(s, " \t") < n && (in || !fenced))
            buf_printf(out, "%.*s\n", (int)n, s);
    }
}

/*
 * A whole draft as one variation, so a fold loses none of it: titled by the
 * first sentence of its goal, then its commands in a fence, the rest of its
 * goal, its reasons, its gotchas and its own variations. A section that says
 * only None is left out.
 */
static void draft_variation(const struct entry *e, struct buf *out)
{
    static const char *const sections[] = {"Why these flags", "Gotchas", "Variations"};
    char *goal = entry_section(e->body, "Goal");
    char *first = entry_sentences(goal ? goal : "", 1);
    char *commands = entry_section(e->body, "Commands");
    const char *rest = goal ? goal + strlen(first) : "";
    size_t n = strlen(first);
    struct buf title = BUF_INIT;
    while (n && first[n - 1] == '.')
        first[--n] = '\0';
    one_line(first, n, &title);
    buf_printf(out, "### %s\n\n```sh\n", title.len ? title.ptr : e->id);
    commands_code(commands ? commands : "", out);
    buf_puts(out, "```\n");
    while (isspace((unsigned char)*rest))
        rest++;
    if (*rest)
        buf_printf(out, "\n%s\n", rest);
    for (size_t k = 0; k < ARRAY_LEN(sections); k++) {
        char *text = entry_section(e->body, sections[k]);
        if (text && !entry_says_none(text))
            buf_printf(out, "\n%s\n", text);
        free(text);
    }
    free(goal);
    free(first);
    free(commands);
    buf_free(&title);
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

/* The intake ---------------------------------------------------------------- */

/* A coarse signature only restates the fine one beside it in the same draft. */
static int restates(const struct strlist *sigs, const char *sig)
{
    int found = 0;
    for (size_t k = 0; k < sigs->n && !found; k++) {
        char *coarse = entry_sig_coarse(sigs->v[k]);
        found = strcmp(sigs->v[k], sig) != 0 && strcmp(coarse, sig) == 0;
        free(coarse);
    }
    return found;
}

/*
 * Refuse a signature of sigs that no command signs as, unless kept lists it.
 * A malformed one is left for entry_check to describe.
 */
static int sigs_reachable(const struct strlist *sigs, const struct strlist *kept, struct buf *err)
{
    for (size_t k = 0; k < sigs->n; k++) {
        const char *sig = sigs->v[k];
        if ((kept && strlist_has(kept, sig)) || !entry_valid_sig(sig))
            continue;
        char *spelled, *fine;
        int ok = sig_reachable(sig, &spelled, &fine);
        if (!ok)
            buf_printf(err, "signature '%s' matches no command; %s signs as %s", sig, spelled,
                       fine);
        free(spelled);
        free(fine);
        if (!ok)
            return -1;
    }
    return 0;
}

/* Refuse a See also link to an entry kb does not hold, since the link would lead nowhere. */
static int links_resolve(const struct kb *kb, const struct entry *e, struct buf *err)
{
    struct strlist ids = STRLIST_INIT;
    int rc = 0;
    entry_see_also(e->body, &ids);
    for (size_t k = 0; k < ids.n && rc == 0; k++) {
        if (!kb_get(kb, ids.v[k])) {
            buf_printf(err, "See also links to %s, which is not an entry in the %s base", ids.v[k],
                       kb->project ? "project" : "global");
            rc = -1;
        }
    }
    strlist_free(&ids);
    return rc;
}

/* Name the base e belongs in and check e against the rules for what gets stored. */
static struct kb *intake_prepare(struct author *a, struct entry *e, struct buf *err)
{
    struct kb *kb = route(a, e);
    if (!e->verified)
        entry_set(e, "verified", a->today);
    entry_set(e, "scope", kb->scope);
    return entry_check(e, err) != 0 || entry_check_body(e->body, err) != 0 ||
                   links_resolve(kb, e, err) != 0
               ? NULL
               : kb;
}

/* The programs the commands of e run, its variations' included. */
static void commands_run(const struct entry *e, struct strlist *out)
{
    struct strlist commands = STRLIST_INIT;
    entry_commands(e->body, &commands);
    for (size_t k = 0; k < commands.n; k++) {
        struct analysis an;
        analyze(commands.v[k], &an);
        for (size_t m = 0; m < an.ninv && !an.dropped; m++)
            strlist_add(out, an.inv[m].tool);
        analysis_free(&an);
    }
    strlist_free(&commands);
}

enum place_kind {
    PLACE_KNOWN,  /* every signature is listed already */
    PLACE_EXTEND, /* the draft joins the entry it names as a variation */
    PLACE_NEW,
};

struct placement {
    enum place_kind kind;
    char *id;            /* the entry that lists a signature, or the one the draft extends */
    struct strlist sigs; /* what the draft adds */
};

/*
 * Decide where draft e goes in kb, the base it belongs in. A signature an entry
 * lists stays there. A draft joins an entry only when it names it with extends,
 * and brings only the signatures of programs its commands run. Any other draft
 * is a new entry, as is one whose scope keeps it out of other, the base that
 * holds the entry it names. Returns -1, with why in err, when the draft cannot
 * go anywhere.
 */
static int place(const struct kb *kb, const struct kb *other, const struct entry *e,
                 struct placement *p, struct buf *err)
{
    struct strlist fresh = STRLIST_INIT, runs = STRLIST_INIT;
    memset(p, 0, sizeof *p);
    for (size_t k = 0; k < e->signatures.n; k++) {
        const char *sig = e->signatures.v[k];
        const struct entry *has = entry_listing(kb, sig);
        if (has) {
            p->id = p->id ? p->id : xstrdup(has->id);
            continue;
        }
        strlist_push(&p->sigs, sig);
        if (!restates(&e->signatures, sig))
            strlist_push(&fresh, sig);
    }
    int rc = 0;
    if (fresh.n == 0) {
        p->kind = PLACE_KNOWN;
    } else if (!e->extends || (!kb_get(kb, e->extends) && other && kb_get(other, e->extends))) {
        p->kind = PLACE_NEW;
    } else if (!kb_get(kb, e->extends)) {
        buf_printf(err, "%s extends '%s', which is not an entry in the %s base", e->id, e->extends,
                   kb->project ? "project" : "global");
        rc = -1;
    } else {
        p->kind = PLACE_EXTEND;
        free(p->id);
        p->id = xstrdup(e->extends);
        strlist_free(&p->sigs);
        commands_run(e, &runs);
        for (size_t k = 0; k < fresh.n; k++) {
            char *program = xstrndup(fresh.v[k], strcspn(fresh.v[k], ":"));
            if (strlist_has(&runs, program))
                strlist_push(&p->sigs, fresh.v[k]);
            free(program);
        }
        if (p->sigs.n == 0) {
            buf_printf(err,
                       "%s extends %s, but none of its commands runs a program its "
                       "signatures name",
                       e->id, e->extends);
            rc = -1;
        }
    }
    strlist_free(&fresh);
    strlist_free(&runs);
    return rc;
}

static void placement_free(struct placement *p)
{
    free(p->id);
    strlist_free(&p->sigs);
}

/* Place a finished, scrubbed draft in kb, and write what that changes. */
static int intake(struct author *a, struct kb *kb, struct entry *e, enum author_outcome created,
                  struct author_result *r, struct buf *err)
{
    int lock;
    if (write_begin(a, &lock, err) != 0)
        return -1;
    struct placement p;
    struct buf msg = BUF_INIT, text = BUF_INIT;
    struct kbset *s = a->kbs;
    const struct kb *other = kb == &s->project ? (s->has_global ? &s->global : NULL)
                             : s->has_project  ? &s->project
                                               : NULL;
    int rc = place(kb, other, e, &p, err);
    if (rc != 0) {
        r->bad_draft = 1;
    } else if (p.kind == PLACE_KNOWN) {
        result_known(kb, p.id, r);
    } else if (p.kind == PLACE_EXTEND) {
        draft_variation(e, &text);
        rc = fold(a, kb, p.id, &p.sigs, 1, text.ptr, AUTHOR_ENRICHED, r, err);
    } else {
        entry_set(e, "extends", NULL);
        entry_set_list(e, "signatures", &p.sigs);
        unique_id(kb, e);
        buf_printf(&msg, "vade: add %s", e->id);
        r->outcome = created;
        rc = store(a, kb, e, msg.ptr, r, err);
    }
    kb_unlock(lock);
    placement_free(&p);
    buf_free(&msg);
    buf_free(&text);
    return rc;
}

/* The model adapter --------------------------------------------------------- */

static int enrich(struct author *a, struct kb *kb, const char *id, const struct sig_context *c,
                  struct author_result *r, struct buf *err)
{
    struct entry e;
    struct buf text = BUF_INIT, user = BUF_INIT, reply = BUF_INIT, clean = BUF_INIT;
    struct strlist sigs = STRLIST_INIT;
    char *body = NULL;
    if (kb_read_entry(kb, id, &e, err) != 0)
        return -1;
    entry_text(&e, &text);
    entry_free(&e);
    author_enrich_prompt(c, text.ptr, &user);
    strlist_push(&sigs, c->fine);
    int rc = model_complete(a->model, author_enrich_system, user.ptr, &reply, err);
    if (rc == 0) {
        body = unwrap(reply.ptr);
        if (strncmp(body, "NO VARIATION", 12) == 0) {
            rc = fold_locked(a, kb, id, &sigs, 0, NULL, AUTHOR_NOTED, r, err);
        } else {
            const char *h = line_starting(body, "### ");
            const char *nl = h ? strchr(h, '\n') : NULL;
            const char *t = nl;
            while (t && isspace((unsigned char)*t))
                t++;
            if (!t || !*t) {
                buf_puts(err, "the model's reply is neither NO VARIATION nor a ### variation");
                r->bad_draft = 1;
                rc = -1;
            } else {
                r->scrubbed = entry_scrub(h, &clean);
                rc = fold_locked(a, kb, id, &sigs, 0, clean.ptr, AUTHOR_ENRICHED, r, err);
            }
        }
    }
    free(body);
    strlist_free(&sigs);
    buf_free(&text);
    buf_free(&user);
    buf_free(&reply);
    buf_free(&clean);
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
        r->bad_draft = 1;
    } else {
        struct strlist sigs = STRLIST_INIT;
        strlist_push(&sigs, c->fine);
        rc = fold_locked(a, owner(a, it->kb), id, &sigs, 0, NULL, AUTHOR_DUPLICATE, r, err);
        strlist_free(&sigs);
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
    for (size_t k = 0; k < e->aliases.n && aliases.n < ALIASES_MAX; k++)
        if (alias_fits(e->aliases.v[k]))
            strlist_add(&aliases, e->aliases.v[k]);
    strlist_add(&sigs, c->coarse);
    strlist_add(&sigs, c->fine);
    entry_set_list(e, "tools", &tools);
    entry_set_list(e, "aliases", &aliases);
    entry_set_list(e, "signatures", &sigs);
    entry_set(e, "verified", a->today);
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

static int create(struct author *a, const struct view *v, const struct sig_context *c,
                  struct author_result *r, struct buf *err)
{
    struct buf user = BUF_INIT, reply = BUF_INIT, perr = BUF_INIT;
    struct entry e;
    char *text = NULL;
    int parsed = 0;
    author_create_prompt(c, v, &user);
    if (a->route && a->kbs->has_project)
        buf_printf(&user, "\n%s", author_scope_note);
    int rc = model_complete(a->model, author_create_system, user.ptr, &reply, err);
    if (rc != 0)
        goto done;

    /* From here on the model has answered, so a failure is the draft's. */
    r->bad_draft = 1;
    text = unwrap(reply.ptr);
    if (strncmp(text, "DUPLICATE", 9) == 0) {
        r->bad_draft = 0;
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
        drop_title(&e);
        rc = fix_fields(a, c, &e, err);
    }
    if (rc == 0 && scrub_entry(&e, &r->scrubbed, &perr) != 0) {
        buf_printf(err, "the drafted entry does not parse once scrubbed: %s", perr.ptr);
        parsed = 0;
        rc = -1;
    }
    struct kb *kb = NULL;
    if (rc == 0 && (kb = intake_prepare(a, &e, &perr)) == NULL) {
        buf_printf(err, "the drafted entry is invalid: %s", perr.ptr);
        rc = -1;
    }
    if (rc == 0) {
        r->bad_draft = 0;
        rc = intake(a, kb, &e, AUTHOR_CREATED, r, err);
    }
    if (parsed)
        entry_free(&e);
done:
    free(text);
    buf_free(&user);
    buf_free(&reply);
    buf_free(&perr);
    return rc;
}

/* A person's edit ----------------------------------------------------------- */

/* Refuse a signature the edit adds that no command signs as. before is the file as it was. */
static int edit_reachable(const char *before, const struct entry *e, struct buf *err)
{
    struct entry was;
    struct buf ignored = BUF_INIT;
    int had = entry_parse(before, &was, &ignored) == 0;
    int rc = sigs_reachable(&e->signatures, had ? &was.signatures : NULL, err);
    if (had)
        entry_free(&was);
    buf_free(&ignored);
    return rc;
}

/* Check e as the new text of entry id in kb, which the write lock holds. */
static int edit_fits(const struct kb *kb, const char *id, const struct entry *e, struct buf *err)
{
    for (size_t k = 0; k < e->signatures.n; k++) {
        const struct entry *has = entry_listing(kb, e->signatures.v[k]);
        if (has && strcmp(has->id, id) != 0) {
            buf_printf(err, "signature '%s' already belongs to %s", e->signatures.v[k], has->id);
            return -1;
        }
    }
    return 0;
}

int author_edit(struct author *a, const struct kb *kb, const char *id, const char *before,
                const char *text, struct author_result *r, struct buf *err)
{
    struct kb *k = owner(a, kb);
    struct buf clean = BUF_INIT, why = BUF_INIT, path = BUF_INIT, now = BUF_INIT, msg = BUF_INIT;
    struct entry e;
    int lock = -1, parsed = 0, rc = -1;
    memset(r, 0, sizeof *r);
    r->outcome = AUTHOR_EDITED;
    r->bad_draft = 1;
    r->scrubbed = entry_scrub(text, &clean);
    if (entry_parse(clean.ptr, &e, &why) != 0)
        goto done;
    parsed = 1;
    if (!e.id || strcmp(e.id, id) != 0) {
        buf_printf(&why, "the id must stay %s; an edit never renames an entry", id);
        goto done;
    }
    entry_set(&e, "verified", a->today);
    entry_set(&e, "scope", k->scope);
    if (entry_check(&e, &why) != 0 || entry_check_body(e.body, &why) != 0 ||
        links_resolve(k, &e, &why) != 0 || edit_reachable(before, &e, &why) != 0)
        goto done;
    if (write_begin(a, &lock, &why) != 0) {
        r->bad_draft = 0;
        goto done;
    }
    kb_entry_path(k, id, &path);
    if (edit_fits(k, id, &e, &why) != 0) {
        /* the text is at fault */
    } else if (read_file(path.ptr, ENTRY_MAX_SIZE, &now) != 0 || strcmp(now.ptr, before) != 0) {
        buf_printf(&why, "%s changed while it was being edited, so it is left as it is", id);
        r->bad_draft = 0;
    } else {
        r->bad_draft = 0;
        buf_printf(&msg, "vade: edit %s", id);
        rc = store(a, k, &e, msg.ptr, r, &why);
    }
    kb_unlock(lock);
done:
    if (rc != 0)
        buf_puts(err, why.ptr);
    if (parsed)
        entry_free(&e);
    buf_free(&clean);
    buf_free(&why);
    buf_free(&path);
    buf_free(&now);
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

/* Bring a hand-edited file to the stored form, scrubbed, and say why when it cannot be. */
static int sweep_entry(const struct kb *kb, const char *rel, int *scrubbed, struct buf *err)
{
    struct buf path = BUF_INIT, text = BUF_INIT, clean = BUF_INIT, why = BUF_INIT,
               stored = BUF_INIT;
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
            if (rc == 0) {
                n += entry_normalize(&e);
                entry_text(&e, &stored);
            }
            entry_free(&e);
        }
        if (rc == 0 && strcmp(stored.ptr, buf_str(&text)) != 0 &&
            write_file(path.ptr, stored.ptr, stored.len) != 0) {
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
    buf_free(&stored);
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

/* Redacting ----------------------------------------------------------------- */

/* Whether the git history under root holds any of values. A base outside git has none. */
static int in_history(const char *root, const struct strlist *values, int *found, struct buf *err)
{
    static const char *const args[] = {"log",         "--all", "-p", "--no-color", "--no-ext-diff",
                                       "--format=%B", "--",    ".",  NULL};
    struct buf out = BUF_INIT, why = BUF_INIT;
    int status = 0;
    int rc = kb_git_run(root, args, 0, &out, &status, &why);
    *found = 0;
    for (size_t k = 0; rc == 0 && status == 0 && k < values->n && !*found; k++)
        *found = strstr(buf_str(&out), values->v[k]) != NULL;
    if (rc != 0)
        buf_puts(err, buf_str(&why));
    buf_free(&out);
    buf_free(&why);
    return rc;
}

int author_redact(struct author *a, struct kb *kb, const struct strlist *values,
                  struct author_redact *r, struct buf *warn, struct buf *err)
{
    struct strlist rels = STRLIST_INIT, paths = STRLIST_INIT;
    struct buf msg = BUF_INIT;
    int lock = -1;
    memset(r, 0, sizeof *r);
    r->review = kb->project ? a->review_project : a->review_global;
    if (kb_lock(&lock, err) != 0)
        return -1;
    int rc = kb_entry_files(kb->root, &rels);
    if (rc != 0)
        buf_printf(err, "%s: %s", kb->root, strerror(errno));
    for (size_t k = 0; rc == 0 && k < rels.n; k++) {
        struct buf path = BUF_INIT, text = BUF_INIT, clean = BUF_INIT;
        buf_printf(&path, "%s/%s", kb->root, rels.v[k]);
        if (read_file(path.ptr, ENTRY_MAX_SIZE, &text) != 0) {
            buf_printf(warn, "%s: %s\n", rels.v[k], strerror(errno));
        } else if (entry_redact(text.ptr, values, &clean)) {
            if (write_file(path.ptr, clean.ptr, clean.len) != 0) {
                buf_printf(err, "%s: %s", rels.v[k], strerror(errno));
                rc = -1;
            } else {
                strlist_push(&paths, rels.v[k]);
            }
        }
        buf_free(&path);
        buf_free(&text);
        buf_free(&clean);
    }
    r->entries = (int)paths.n;
    if (rc == 0 && paths.n) {
        rc = kb_reindex(kb, warn, err);
        strlist_push(&paths, "index.tsv");
        buf_printf(&msg, "vade: redact %d entr%s", r->entries, r->entries == 1 ? "y" : "ies");
        if (rc == 0 && !r->review)
            rc = kb_commit(kb, (const char *const *)paths.v, paths.n, msg.ptr, &r->committed, err);
    }
    kb_unlock(lock);
    if (rc == 0 && values->n)
        rc = in_history(kb->root, values, &r->in_history, err);
    strlist_free(&rels);
    strlist_free(&paths);
    buf_free(&msg);
    return rc;
}

/* Entry points ------------------------------------------------------------- */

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
        result_known(known->kb, known->e->id, r);
    } else if (!a->model) {
        buf_puts(err, "no model is configured; set model in config.toml");
        rc = -1;
    } else if (near) {
        rc = enrich(a, owner(a, near->kb), near->e->id, c, r, err);
    } else {
        rc = create(a, &v, c, r, err);
    }
    view_free(&v);
    return rc;
}

/*
 * Say what drafts now. A signature an entry lists costs no draft, so it gets
 * no line. The count is the entry this draft would be, out of the most the run
 * can store with left signatures still to try.
 */
static void say_drafting(const struct author *a, const struct sig_context *c, size_t stored,
                         size_t limit, size_t left, struct term *t)
{
    struct view v;
    kbset_view(a->kbs, &v);
    int known = lookup_sig(&v, c->fine) != NULL;
    view_free(&v);
    if (known || !a->model)
        return;
    size_t most = limit && limit - stored < left ? limit - stored : left;
    struct buf ex = BUF_INIT;
    one_line(c->nexamples ? c->examples[0].text : c->fine, EXAMPLE_MAX, &ex);
    term_say(t, "drafting %zu of %zu  %s", stored + 1, stored + most, ex.ptr);
    buf_free(&ex);
}

int author_write(struct author *a, sqlite3 *db, const struct strlist *sigs, size_t limit,
                 struct term *out, struct term *err)
{
    int rc = 0, stop = 0, strikes = 0;
    size_t stored = 0;
    for (size_t k = 0; !stop && k < sigs->n && (!limit || stored < limit); k++) {
        struct sig_context sc;
        struct author_result r;
        struct buf e = BUF_INIT, clean = BUF_INIT;
        int found = logdb_context(db, sigs->v[k], &sc, &e);
        if (found > 0) {
            term_say(err, "%s is not in the log", sigs->v[k]);
            rc = -1;
        } else if (found < 0) {
            term_say(err, "%s", e.ptr);
            rc = -1;
            stop = 1;
        } else {
            say_drafting(a, &sc, stored, limit, sigs->n - k, err);
            if (author_signature(a, &sc, &r, &e) == 0) {
                author_report(&r, sigs->v[k], out, err);
                stored++;
                strikes = 0;
            } else {
                /* The message may quote the model, and this can be a log file. */
                entry_scrub(e.ptr, &clean);
                term_say(err, "%s: %s", sigs->v[k], clean.ptr);
                rc = -1;
                buf_reset(&e);
                if (!r.bad_draft)
                    stop = 1;
                else if (logdb_draft_failed(db, sigs->v[k], &e) != 0)
                    term_say(err, "%s", e.ptr);
                if (r.bad_draft && ++strikes == AUTHOR_STRIKES && k + 1 < sigs->n) {
                    term_say(err,
                             "stopped after %d bad drafts in a row; the model may be "
                             "misconfigured",
                             AUTHOR_STRIKES);
                    term_hint(err, "vade doctor", "shows which model drafts entries");
                    stop = 1;
                }
            }
            author_result_free(&r);
            sig_context_free(&sc);
        }
        buf_free(&e);
        buf_free(&clean);
    }
    return rc;
}

/* Keep the signatures of e that were offered. Returns -1 when none are left. */
static int claim_offered(struct entry *e, const struct strlist *offered, struct buf *err)
{
    if (!offered)
        return 0;
    struct strlist kept = STRLIST_INIT;
    for (size_t k = 0; k < e->signatures.n; k++)
        if (strlist_has(offered, e->signatures.v[k]))
            strlist_push(&kept, e->signatures.v[k]);
    int rc = kept.n ? 0 : -1;
    if (rc == 0)
        entry_set_list(e, "signatures", &kept);
    else
        buf_printf(err, "%s covers none of the signatures it was asked about",
                   e->id ? e->id : "the draft");
    strlist_free(&kept);
    return rc;
}

static int is_blank(const char *s)
{
    while (isspace((unsigned char)*s))
        s++;
    return !*s;
}

/* An entry with no body: its signatures join the existing entry it names. */
static int take_note(struct author *a, const struct entry *e, struct author_result *r,
                     struct buf *err)
{
    struct view v;
    const struct view_item *it = NULL;
    kbset_view(a->kbs, &v);
    for (size_t k = 0; k < v.n && !it && e->id; k++)
        if (strcmp(v.v[k].e->id, e->id) == 0)
            it = &v.v[k];
    int rc = -1;
    if (!it) {
        buf_printf(err, "'%s' names no existing entry, and a new entry needs its four sections",
                   e->id ? e->id : "");
        r->bad_draft = 1;
    } else if (e->signatures.n == 0) {
        buf_printf(err, "%s adds no signatures", e->id);
        r->bad_draft = 1;
    } else {
        struct kb *kb = owner(a, it->kb);
        rc = 0;
        for (size_t k = 0; rc == 0 && k < e->signatures.n; k++) {
            if (!entry_valid_sig(e->signatures.v[k])) {
                buf_printf(err, "signature '%s' is malformed", e->signatures.v[k]);
                r->bad_draft = 1;
                rc = -1;
            }
        }
        if (rc == 0)
            rc = fold_locked(a, kb, e->id, &e->signatures, 1, NULL, AUTHOR_NOTED, r, err);
    }
    view_free(&v);
    return rc;
}

/*
 * Sign a draft that lists no signatures from those of its commands that run
 * one of its tools. Returns -1 when none does.
 */
static int sign_from_commands(struct entry *e, struct author_result *r, struct buf *err)
{
    if (e->signatures.n || !e->tools.n)
        return 0;
    struct strlist commands = STRLIST_INIT, sigs = STRLIST_INIT;
    entry_commands(e->body, &commands);
    for (size_t k = 0; k < commands.n; k++) {
        struct analysis an;
        analyze(commands.v[k], &an);
        for (size_t m = 0; m < an.ninv && !an.dropped; m++) {
            if (strlist_has(&e->tools, an.inv[m].tool)) {
                strlist_add(&sigs, an.inv[m].coarse);
                strlist_add(&sigs, an.inv[m].fine);
            }
        }
        analysis_free(&an);
    }
    int rc = sigs.n ? 0 : -1;
    if (rc == 0) {
        entry_set_list(e, "signatures", &sigs);
        for (size_t k = 0; k < sigs.n; k++)
            strlist_push(&r->signed_from, sigs.v[k]);
    } else {
        buf_puts(err, "the entry lists no signatures, and none of its commands runs ");
        for (size_t k = 0; k < e->tools.n; k++)
            buf_printf(err, "%s%s", k ? " or " : "", e->tools.v[k]);
    }
    strlist_free(&commands);
    strlist_free(&sigs);
    return rc;
}

/* The adapter for entries written elsewhere: from text to the intake. */
static int take_text(struct author *a, const char *text, const struct strlist *offered,
                     struct author_result *r, struct buf *err)
{
    struct buf clean = BUF_INIT, perr = BUF_INIT;
    struct entry e;
    memset(r, 0, sizeof *r);
    r->scrubbed = entry_scrub(text, &clean);
    int rc = entry_parse(clean.ptr, &e, &perr);
    if (rc != 0) {
        buf_puts(err, perr.ptr);
        r->bad_draft = 1;
    } else {
        drop_title(&e);
        struct kb *kb = NULL;

        /* Only hand-written signatures are checked; the log and the commands sign correctly. */
        if ((!is_blank(e.body) && sign_from_commands(&e, r, err) != 0) ||
            claim_offered(&e, offered, err) != 0 ||
            (!offered && sigs_reachable(&e.signatures, &r->signed_from, err) != 0)) {
            r->bad_draft = 1;
            rc = -1;
        } else if (is_blank(e.body)) {
            rc = take_note(a, &e, r, err);
        } else if ((kb = intake_prepare(a, &e, &perr)) == NULL) {
            buf_puts(err, perr.ptr);
            r->bad_draft = 1;
            rc = -1;
        } else {
            rc = intake(a, kb, &e, AUTHOR_ADDED, r, err);
        }
        entry_free(&e);
    }
    buf_free(&clean);
    buf_free(&perr);
    return rc;
}

int author_add(struct author *a, const char *text, struct author_result *r, struct buf *err)
{
    return take_text(a, text, NULL, r, err);
}

static int reply_is_none(const char *reply)
{
    while (isspace((unsigned char)*reply))
        reply++;
    return strncmp(reply, "NONE", 4) == 0 && (!reply[4] || isspace((unsigned char)reply[4]));
}

size_t author_reply(struct author *a, sqlite3 *db, const char *reply, const struct strlist *offered,
                    struct term *log)
{
    struct strlist parts = STRLIST_INIT;
    int failed = 0;
    entry_split(reply, &parts);
    for (size_t k = 0; k < parts.n; k++) {
        struct author_result r;
        struct buf e = BUF_INIT;
        if (take_text(a, parts.v[k], offered, &r, &e) == 0) {
            author_report(&r, r.path, log, log);
        } else {
            term_say(log, "rejected a draft: %s", e.ptr);
            failed = 1;
        }
        author_result_free(&r);
        buf_free(&e);
    }
    size_t drafts = parts.n;
    strlist_free(&parts);
    if (failed || (drafts == 0 && !reply_is_none(reply)))
        return drafts;

    struct view v;
    kbset_view(a->kbs, &v);
    for (size_t k = 0; k < offered->n; k++) {
        struct buf e = BUF_INIT;
        if (lookup_sig(&v, offered->v[k])) {
            /* the reply documented it */
        } else if (logdb_decline(db, offered->v[k], now_ms(), &e) == 0) {
            term_status(log, TONE_PLAIN, TERM_WORD, "declined", "%-*s  %s", AUTHOR_ID_WIDTH, "-",
                        offered->v[k]);
        } else {
            term_say(log, "%s", e.ptr);
        }
        buf_free(&e);
    }
    view_free(&v);
    return drafts;
}

int author_alias(struct author *a, const struct kb *kb, const char *id, const char *alias,
                 struct author_result *r, struct buf *err)
{
    struct kb *k = owner(a, kb);
    struct entry e;
    struct buf msg = BUF_INIT;
    int lock;
    memset(r, 0, sizeof *r);
    r->outcome = AUTHOR_ALIASED;
    if (!alias_fits(alias)) {
        buf_printf(err, "'%s' cannot be an alias", alias);
        return -1;
    }
    if (write_begin(a, &lock, err) != 0)
        return -1;
    if (kb_read_entry(k, id, &e, err) != 0) {
        kb_unlock(lock);
        return -1;
    }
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
    kb_unlock(lock);
    entry_free(&e);
    buf_free(&msg);
    return rc;
}
