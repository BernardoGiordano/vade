#ifndef VADE_KB_H
#define VADE_KB_H

#include "entry.h"
#include "util.h"

/*
 * A knowledge base: entry files under <root>/<tool>/<slug>.md and the
 * generated index, <root>/index.tsv, one line per entry:
 *
 *   id <TAB> tools <TAB> aliases <TAB> signatures
 *
 * with list items joined by '|'. The global base lives where config.toml's kb
 * says, $VADE_HOME/kb by default; a project may hold its own in .vade/kb, whose
 * entries shadow global ones with the same id. Until a repository gets one with
 * `vade init --project`, its project facts land on a shelf under
 * $VADE_HOME/shelf, keyed by the repository's remote or its path: see
 * kb_find_shelf.
 *
 * Where a base sits decides whether vade commits it: see kb_commit.
 */

#define KB_INDEX_HEADER "id\ttools\taliases\tsignatures"

/*
 * kb_reload, kb_reindex, kb_scan and kb_index_parse replace ents, so a pointer
 * into them, such as kb_get's, does not survive any of them.
 */
struct kb {
    char *root;
    char *scope; /* "global", or the project name */
    int project;
    int shelf;          /* a project's base kept under $VADE_HOME until it gets its own */
    struct entry *ents; /* frontmatter fields only */
    size_t n;
    size_t cap;
};

/* Where config.toml's kb puts the global base, or $VADE_HOME/kb. A broken config.toml is an
   error. */
int kb_global_root(struct buf *root, struct buf *err);

/*
 * The nearest .vade/kb at or above dir that is not a global base, this vade's
 * or the default one in $HOME/.vade, or inside one. Returns 1 when found.
 */
int kb_find_project(const char *dir, struct buf *root, struct buf *name);

/*
 * dir's shelf: $VADE_HOME/shelf/<key>/kb, where key comes from dir's git remote, or its
 * repository's path when it has none. root and name are set as kb_find_project's are. The
 * directory appears with the first entry written there, and kb_load reads a missing one as
 * empty. Returns 1 when dir is inside a git work tree and outside the global base, 0 when it
 * is not, -1 on an error (root and name are untouched).
 */
int kb_find_shelf(const char *dir, struct buf *root, struct buf *name, struct buf *err);

/* Load root/index.tsv, or scan the entry files when there is no index yet. A missing root is an
   empty base. */
int kb_load(struct kb *kb, const char *root, const char *scope, int project, struct buf *err);
void kb_free(struct kb *kb);

/* Load kb again from its root. On failure kb stays as it was. */
int kb_reload(struct kb *kb, struct buf *err);

/* Push the path of every <tool>/<slug>.md under root, relative to it, valid or not. */
int kb_entry_files(const char *root, struct strlist *rels);

/* Parse every entry file under root, sorted by id. Bad files are described in warn and skipped. */
int kb_scan(const char *root, struct kb *kb, struct buf *warn, struct buf *err);

/* Rebuild root/index.tsv from the files and reload kb from it. */
int kb_reindex(struct kb *kb, struct buf *warn, struct buf *err);

void kb_index_text(const struct kb *kb, struct buf *out);

/* Replace kb's entries with index.tsv's rows. A row whose id is not valid is described in warn
   and skipped. */
int kb_index_parse(const char *text, struct kb *kb, struct buf *warn, struct buf *err);

/* The entry with this id in kb, or NULL. */
const struct entry *kb_get(const struct kb *kb, const char *id);

int kb_read_entry(const struct kb *kb, const char *id, struct entry *e, struct buf *err);
/* Write e's file, refusing one larger than ENTRY_MAX_SIZE, which no read would load. */
int kb_write_entry(const struct kb *kb, const struct entry *e, struct buf *err);
void kb_entry_path(const struct kb *kb, const char *id, struct buf *path);

enum kb_repo {
    KB_REPO_NONE,  /* no git work tree holds root */
    KB_REPO_OWN,   /* root is the top of its own repository */
    KB_REPO_OUTER, /* root sits inside a larger repository, such as a notes vault */
};

/* Which repository holds root, an existing directory. top, when not NULL, receives an outer
   repository's top. A git that cannot run is an error, never taken for no repository. */
int kb_repo(const char *root, enum kb_repo *where, struct buf *top, struct buf *err);

/*
 * Commit paths, relative to root, when vade commits kb: a global base that is
 * its own repository, or a project base inside its project's. A shelf, and a
 * global base inside a larger repository or none, is written and indexed but
 * never committed, so this returns 0 with *committed 0.
 */
int kb_commit(const struct kb *kb, const char *const *paths, size_t n, const char *msg,
              int *committed, struct buf *err);

/*
 * Run git -C root args..., with args NULL-terminated. *status is git's exit
 * code, and a nonzero one adds git's message to err. out may be NULL.
 */
int kb_git_run(const char *root, const char *const *args, int timeout_s, struct buf *out,
               int *status, struct buf *err);

/* Paths changed or untracked in root's work tree, relative to the repository's top. */
int kb_git_changed(const char *root, struct strlist *paths, struct buf *err);

int kb_git_init(const char *root, struct buf *err);
int kb_git_clone(const char *url, const char *root, struct buf *err);

/* Serialize knowledge-base writers across processes. */
int kb_lock(int *fd, struct buf *err);
void kb_unlock(int fd);

/* The global base and the current project's, merged at lookup time. */
struct kbset {
    struct kb global;
    struct kb project;
    int has_global;
    int has_project;
};

/*
 * A view owns a copy of each entry's index fields, so it stays readable when a
 * base reloads underneath it. An item's kb points at a base in the kbset, so a
 * view must not outlive its kbset.
 */
struct view_item {
    const struct entry *e;
    const struct kb *kb;
};

struct view {
    struct view_item *v;
    size_t n;
    struct entry *ents; /* the copies the items point at */
};

/* Load the global base and, when cwd is inside a project, the project base: its own .vade/kb,
   or failing that, once the global base exists, its shelf. */
int kbset_open(struct kbset *s, const char *cwd, struct buf *err);
void kbset_free(struct kbset *s);

/* Visible entries: the project's, then global ones no project entry shadows. */
void kbset_view(const struct kbset *s, struct view *out);
/* The items of v whose entry involves tool, in order; all of them when tool is NULL. */
void view_involving(const struct view *v, const char *tool, struct view *out);

/*
 * Order v newest first by when each entry entered its base: the earliest commit
 * that added its file, or the file's own time when no commit holds it. added
 * takes v->n times, in v's new order, and ties keep the order v had.
 */
int view_newest(struct view *v, const struct kbset *s, long long *added, struct buf *err);

/* The visible entry with this id, or NULL. */
const struct view_item *view_get(const struct view *v, const char *id);

void view_free(struct view *v);

#endif
