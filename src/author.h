#ifndef VADE_AUTHOR_H
#define VADE_AUTHOR_H

#include "draft.h"
#include "kb.h"
#include "logdb.h"

/*
 * The authoring pipeline. Every path that changes the knowledge base ends
 * here, so validation, secret scrubbing, the index and the commit happen
 * in one place:
 *
 *   author_signature  draft or enrich from what the log knows (vade write, vade why)
 *   author_add        store an entry written elsewhere, as by an agent (vade add)
 *   author_alias      teach an entry a phrasing that missed (vade <query>)
 *   author_sweep      bring hand edits under the same rules (vade sync)
 */

struct author {
    struct kbset *kbs;
    struct kb *target;         /* where new entries go */
    const struct model *model; /* NULL when none is configured */
    const char *today;         /* YYYY-MM-DD */
    int review_global;         /* leave global changes uncommitted */
    int review_project;
};

enum author_outcome {
    AUTHOR_KNOWN,     /* an entry already lists the signature */
    AUTHOR_CREATED,   /* a new entry */
    AUTHOR_ENRICHED,  /* a variation appended to the entry of the same coarse signature */
    AUTHOR_NOTED,     /* the signature joined that entry; its flags fell below the threshold */
    AUTHOR_DUPLICATE, /* the model matched the operation to an existing entry */
    AUTHOR_ADDED,
    AUTHOR_UPDATED,
    AUTHOR_ALIASED,
};

struct author_result {
    enum author_outcome outcome;
    char *id;
    char *path;
    int committed;
    int scrubbed;       /* secret-looking words replaced */
    char *commit_error; /* the entry is written, but the commit failed */
};

void author_result_free(struct author_result *r);
const char *author_outcome_name(enum author_outcome o);

int author_signature(struct author *a, const struct sig_context *c, struct author_result *r,
                     struct buf *err);
int author_add(struct author *a, const char *text, struct author_result *r, struct buf *err);
int author_alias(struct author *a, const struct kb *kb, const char *id, const char *alias,
                 struct author_result *r, struct buf *err);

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

/* Tell the log which signatures the visible knowledge bases document, so its queue skips them. */
int author_documented(sqlite3 *db, const struct kbset *kbs, struct buf *err);

/* Context for a command that is not in the log, as pasted into vade why. */
void author_context_from(const char *fine, const char *coarse, const char *tool, const char *text,
                         struct sig_context *c);

/* The fixed prompts. */
extern const char author_create_system[];
extern const char author_enrich_system[];
void author_create_prompt(const struct sig_context *c, const struct view *v, struct buf *user);
void author_enrich_prompt(const struct sig_context *c, const char *entry, struct buf *user);

#endif
