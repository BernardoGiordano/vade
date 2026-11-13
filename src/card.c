#include "card.h"

#include "analyze.h"
#include "sig.h"

#include <stdlib.h>
#include <string.h>

/* Same signature as the query; any other fit scores below. */
#define FIT_EXACT 1000

/* What the card shows as the command. */
struct pick {
    char *commands; /* the Commands section, or one variation's commands */
    char *prose;    /* the variation's text; NULL for the Commands section */
    char *fine;     /* the signature of its first command, or NULL */
    int variation;  /* commands is a variation's */
};

/* The signature of a command line, or NULL. */
static char *line_fine(const char *line)
{
    struct analysis a;
    analyze(line, &a);
    char *fine = a.ninv && !a.dropped ? xstrdup(a.inv[0].fine) : NULL;
    analysis_free(&a);
    return fine;
}

/* How well line fits fine: FIT_EXACT for the same signature, else shared flags less extra ones. */
static int fit(const char *line, const char *fine)
{
    char *mine = line_fine(line), *coarse = entry_sig_coarse(fine);
    char *line_coarse = mine ? entry_sig_coarse(mine) : NULL;
    int score = -FIT_EXACT;
    if (mine && strcmp(mine, fine) == 0) {
        score = FIT_EXACT;
    } else if (line_coarse && strcmp(line_coarse, coarse) == 0) {
        struct strlist have = STRLIST_INIT, want = STRLIST_INIT;
        sig_flags(mine, &have);
        sig_flags(fine, &want);
        score = 0;
        for (size_t k = 0; k < have.n; k++)
            score += strlist_has(&want, have.v[k]) ? 10 : -1;
        strlist_free(&have);
        strlist_free(&want);
    }
    free(mine);
    free(coarse);
    free(line_coarse);
    return score;
}

/* Whether a line of Commands is a command: not blank, a fence or a comment. */
static int is_command(const char *s, size_t n)
{
    return n && s[0] != '#' && !(n >= 3 && strncmp(s, "```", 3) == 0);
}

/* The best fit for fine among the lines of commands, or -FIT_EXACT when none is a command. */
static int best_line(const char *commands, const char *fine)
{
    int best = -FIT_EXACT;
    for (const char *p = commands; *p;) {
        size_t n = strcspn(p, "\n");
        const char *s = p;
        p += n + (p[n] == '\n');
        s += strspn(s, " \t");
        n = strcspn(s, "\n");
        if (!is_command(s, n))
            continue;
        char *line = xstrndup(s, n);
        int score = fit(line, fine);
        free(line);
        if (score > best)
            best = score;
    }
    return best;
}

/* Replace p with the variation that fits fine better than score, if one does. */
static void pick_variation(const struct entry *e, const char *fine, int score, struct pick *p)
{
    struct strlist commands = STRLIST_INIT, texts = STRLIST_INIT;
    entry_variations(e->body, &commands, &texts);
    int best = score;
    size_t at = commands.n;
    for (size_t k = 0; k < commands.n; k++) {
        int f = best_line(commands.v[k], fine);
        if (f > best) {
            best = f;
            at = k;
        }
    }
    if (at < commands.n) {
        free(p->commands);
        p->commands = xstrdup(commands.v[at]);
        p->prose = *texts.v[at] ? xstrdup(texts.v[at]) : NULL;
        p->variation = 1;
    }
    strlist_free(&commands);
    strlist_free(&texts);
}

static void pick_commands(const struct entry *e, const char *fine, struct pick *p)
{
    memset(p, 0, sizeof *p);
    p->commands = entry_section(e->body, "Commands");
    if (fine)
        pick_variation(e, fine, p->commands ? best_line(p->commands, fine) : -FIT_EXACT, p);
    char *first = p->variation ? xstrdup(p->commands) : entry_command(e->body, NULL);
    p->fine = first ? line_fine(first) : NULL;
    free(first);
}

static void pick_free(struct pick *p)
{
    free(p->commands);
    free(p->prose);
    free(p->fine);
}

/* Commands in a code fence, unless they bring their own. */
static void put_commands(const char *commands, struct buf *out)
{
    int fenced = strncmp(commands, "```", 3) == 0 || strstr(commands, "\n```") != NULL;
    buf_printf(out, fenced ? "\n%s\n" : "\n```\n%s\n```\n", commands);
}

/* Where the entry belongs and when it was last verified, as a closing note. */
static void put_provenance(const struct entry *e, struct buf *out)
{
    const char *scope = e->scope ? e->scope : "global";
    buf_printf(out, "\n> %s%s", strcmp(scope, "global") ? "project " : "", scope);
    if (e->verified)
        buf_printf(out, ", verified %s", e->verified);
    buf_putc(out, '\n');
}

static void put_goal(const struct entry *e, struct buf *out)
{
    char *goal = entry_section(e->body, "Goal");
    char *brief = goal ? entry_sentences(goal, 2) : NULL;
    if (brief && *brief)
        buf_printf(out, "\n%s\n", brief);
    free(goal);
    free(brief);
}

/* The notes for fine's flags, or for the picked command's when fine names none they explain. */
static size_t put_notes(const struct entry *e, const char *fine, const struct pick *p,
                        struct buf *out)
{
    struct strlist notes = STRLIST_INIT;
    entry_flag_notes(e->body, fine, &notes);
    if (notes.n == 0 && p->fine)
        entry_flag_notes(e->body, p->fine, &notes);
    for (size_t k = 0; k < notes.n; k++)
        buf_printf(out, "%s- %s\n", k ? "" : "\n", notes.v[k]);
    size_t n = notes.n;
    strlist_free(&notes);
    return n;
}

/* The Gotchas section, unless it names none. Returns whether it put them. */
static int put_gotchas(const struct entry *e, struct buf *out)
{
    char *gotchas = entry_section(e->body, "Gotchas");
    int put = gotchas && *gotchas && !entry_says_none(gotchas);
    if (put)
        buf_printf(out, "\n## Gotchas\n\n%s\n", gotchas);
    free(gotchas);
    return put;
}

/* The gotchas, then the goal or a variation, the commands that fit the query and their flags. */
static void put_view(const struct entry *e, enum card_kind kind, const char *fine, struct buf *out)
{
    struct pick p;
    pick_commands(e, fine, &p);
    if (kind == CARD_QUERY && put_gotchas(e, out))
        buf_puts(out, "\n## Commands\n");
    if (p.prose)
        buf_printf(out, "\nVariation: %s\n", p.prose);
    else if (kind == CARD_QUERY)
        put_goal(e, out);
    if (p.commands && *p.commands)
        put_commands(p.commands, out);
    if (put_notes(e, fine, &p, out) == 0 && kind == CARD_FLAGS && !p.variation)
        put_goal(e, out);
    pick_free(&p);
}

void card_render(const struct entry *e, enum card_kind kind, const char *fine, struct buf *out)
{
    buf_printf(out, "# %s\n", e->id);
    if (kind == CARD_FULL) {
        struct buf body = BUF_INIT;
        entry_body_fenced(e->body, &body);
        buf_printf(out, "\n%s", buf_str(&body));
        buf_free(&body);
    } else {
        put_view(e, kind, fine, out);
    }
    put_provenance(e, out);
}
