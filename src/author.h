#ifndef VADE_AUTHOR_H
#define VADE_AUTHOR_H

#include "draft.h"
#include "kb.h"
#include "logdb.h"
#include "term.h"

#include <stdio.h>

/*
 * The authoring pipeline. Every path that changes the knowledge base ends
 * here, so validation, secret scrubbing, the index and the commit happen
 * in one place:
 *
 *   author_signature  draft or enrich from what the log knows (vade write, vade why)
 *   author_write      run author_signature over many signatures (vade write, session end)
 *   author_add        take one entry written elsewhere (vade add)
 *   author_reply      take an agent's whole answer to a request for entries (session end)
 *   author_alias      teach an entry a phrasing that missed (vade <query>)
 *   author_edit       take a person's edit of one entry (vade edit)
 *   author_sweep      bring hand edits under the same rules (vade sync)
 *   author_redact     take a leaked value out, and rescrub by today's rules (vade redact)
 *
 * A model and an agent both produce drafts, and one intake decides what
 * becomes of a draft, whichever wrote it, against what the base holds:
 *
 *   every signature listed  known, and nothing changes
 *   extends: <id>           the draft joins that entry as a variation, titled
 *                           by its goal, with the signatures of programs its
 *                           commands run
 *   neither                 a new entry, under an id no entry uses
 *
 * Sharing a program never joins two operations; only the drafter does. A
 * draft with no scope goes to the base of the entry it names. One whose scope
 * puts it in the other base becomes a new entry there. An existing entry is
 * never replaced. Drafting runs outside the write lock; the
 * lock covers only the decision and the write.
 */

struct author {
    struct kbset *kbs;
    struct kb *target;         /* where new entries go */
    const struct model *model; /* NULL when none is configured */
    const char *today;         /* YYYY-MM-DD */
    int review_global;         /* leave global changes uncommitted */
    int review_project;
    int route; /* a draft's scope line picks the base, in place of target */
};

enum author_outcome {
    AUTHOR_KNOWN,     /* an entry already lists the signature */
    AUTHOR_CREATED,   /* a new entry */
    AUTHOR_ENRICHED,  /* a variation appended to an existing entry */
    AUTHOR_NOTED,     /* the signature joined that entry; its flags fell below the threshold */
    AUTHOR_DUPLICATE, /* the model matched the operation to an existing entry */
    AUTHOR_ADDED,     /* a new entry written elsewhere */
    AUTHOR_ALIASED,
    AUTHOR_EDITED, /* a person changed the entry */
};

struct author_result {
    enum author_outcome outcome;
    char *id;
    char *path;
    int committed;
    int scrubbed;       /* secret-looking words replaced */
    int bad_draft;      /* the drafter answered, and nothing can be stored from its answer */
    char *commit_error; /* the entry is written, but the commit failed */
    struct strlist signed_from; /* signatures read from the commands of a draft that listed none */
    struct strlist skipped;     /* files the rebuilt index left out, each with why */
};

void author_result_free(struct author_result *r);
const char *author_outcome_name(enum author_outcome o);

/* Ids pad to this, so the labels after them line up. */
#define AUTHOR_ID_WIDTH 28

/* One line for r on out, with any warnings on err. */
void author_report(const struct author_result *r, const char *label, struct term *out,
                   struct term *err);

int author_signature(struct author *a, const struct sig_context *c, struct author_result *r,
                     struct buf *err);

/* Bad drafts in a row that end a write run. The model is likely misconfigured by then. */
#define AUTHOR_STRIKES 3

/*
 * Draft sigs in order until limit of them are stored, or all when limit is 0.
 * Each draft says on err what it drafts first. A bad draft is reported and
 * sinks in the queue, and the walk goes on until AUTHOR_STRIKES of them come
 * in a row. Any other failure ends it at once: a model that cannot answer, or
 * a tool that cannot name a directory, which the queue never offers. Returns
 * -1 when anything failed.
 */
int author_write(struct author *a, sqlite3 *db, const struct strlist *sigs, size_t limit,
                 struct term *out, struct term *err);

/*
 * Take one entry. An entry with no body names an existing entry by id and adds
 * its signatures there, for an operation that entry already teaches.
 */
int author_add(struct author *a, const char *text, struct author_result *r, struct buf *err);

/*
 * Take an agent's answer to a request for the offered signatures. A draft may
 * claim only those. A bad draft does not stop the rest. When the agent replied
 * NONE or every draft was usable, the offered signatures still undocumented
 * count as declined and leave the queue. Returns how many drafts the reply held.
 */
size_t author_reply(struct author *a, sqlite3 *db, const char *reply, const struct strlist *offered,
                    struct term *log);

/* List the visible entries for any of tools as "- id: alias; alias". Returns how many. */
size_t author_list_entries(const struct view *v, const struct strlist *tools, struct buf *out);
int author_alias(struct author *a, const struct kb *kb, const char *id, const char *alias,
                 struct author_result *r, struct buf *err);

/*
 * Take a person's edit of entry id in kb: text replaces before, the file as the
 * edit began. The edit keeps the id, meets the rules a new entry meets, and
 * lists no signature another entry in kb lists. An entry that changed during
 * the edit is left alone. r->bad_draft is set when the text is at fault, so
 * the editor can open it again.
 */
int author_edit(struct author *a, const struct kb *kb, const char *id, const char *before,
                const char *text, struct author_result *r, struct buf *err);

struct author_sweep {
    int entries;         /* entry files that changed */
    int scrubbed;        /* secret-looking words replaced */
    int committed;       /* 0 when nothing needed committing or review holds it back */
    int review;          /* review is on, so the changes were left alone */
    struct strlist left; /* changed files that are not entries, which vade does not commit */
};

void author_sweep_free(struct author_sweep *s);

/*
 * Validate and scrub every entry file that changed in kb's work tree, rebuild
 * the index and commit them. One invalid entry fails the sweep before anything
 * is committed. With review on, changes stay as they are.
 */
int author_sweep(struct author *a, struct kb *kb, struct author_sweep *s, struct buf *warn,
                 struct buf *err);

struct author_redact {
    int entries;    /* entry files rewritten */
    int committed;  /* 0 when nothing needed committing or review holds it back */
    int review;     /* review is on, so the rewritten files stay uncommitted */
    int in_history; /* git history still holds one of the values */
};

/*
 * Take each of values out of kb's entry files, valid or not, and scrub them by
 * today's rules. Rebuild the index and commit, unless review is on. Then say
 * whether git history still holds a value; vade never rewrites history.
 * Files it cannot read are described in warn and left alone.
 */
int author_redact(struct author *a, struct kb *kb, const struct strlist *values,
                  struct author_redact *r, struct buf *warn, struct buf *err);

/* Context for a command that is not in the log, as pasted into vade why. */
void author_context_from(const char *fine, const char *coarse, const char *tool, const char *text,
                         struct sig_context *c);

/* The fixed prompts. */
extern const char author_create_system[];
extern const char author_enrich_system[];
extern const char author_scope_note[];
void author_create_prompt(const struct sig_context *c, const struct view *v, struct buf *user);
void author_enrich_prompt(const struct sig_context *c, const char *entry, struct buf *user);

#endif
