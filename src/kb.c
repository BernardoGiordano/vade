#include "kb.h"

#include "config.h"
#include "proc.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define INDEX_MAX_SIZE (1u << 24)

/* A shelf key never outgrows this many bytes, so its path stays well under PATH_MAX. */
#define SHELF_KEY_MAX 120

int kb_global_root(struct buf *root, struct buf *err)
{
    struct config cfg;
    if (config_load(&cfg, err) != 0)
        return -1;
    int rc = 0;
    if (cfg.kb) {
        rc = config_path("kb", cfg.kb, root, err);
    } else if (vade_home(root) == 0) {
        buf_puts(root, "/kb");
    } else {
        buf_puts(err, "neither VADE_HOME nor HOME is set");
        rc = -1;
    }
    config_free(&cfg);
    return rc;
}

static int is_dir(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

/* Whether the resolved path is dir, resolved too, or lies inside it. */
static int at_or_under(const char *path, const char *dir)
{
    char dpath[PATH_MAX];
    if (!realpath(dir, dpath))
        return 0;
    size_t n = strlen(dpath);
    return strncmp(path, dpath, n) == 0 && (path[n] == '\0' || path[n] == '/');
}

/* Whether the resolved path is a global base, this vade's or the default one in $HOME/.vade,
   or lies inside one. */
static int in_global(const char *path)
{
    struct buf global = BUF_INIT, gerr = BUF_INIT;
    const char *home = getenv("HOME");
    int in = kb_global_root(&global, &gerr) == 0 && at_or_under(path, global.ptr);
    buf_reset(&global);
    if (!in && home && *home) {
        buf_printf(&global, "%s/.vade/kb", home);
        in = at_or_under(path, global.ptr);
    }
    buf_free(&global);
    buf_free(&gerr);
    return in;
}

int kb_find_project(const char *dir, struct buf *root, struct buf *name)
{
    struct buf cand = BUF_INIT;
    char cpath[PATH_MAX];
    char *cur = xstrdup(dir);
    int found = 0;
    for (;;) {
        buf_reset(&cand);
        buf_printf(&cand, "%s/.vade/kb", strcmp(cur, "/") == 0 ? "" : cur);
        if (is_dir(cand.ptr) && realpath(cand.ptr, cpath) && !in_global(cpath)) {
            const char *base = strrchr(cur, '/');
            buf_puts(root, cand.ptr);
            buf_puts(name, base && base[1] ? base + 1 : "root");
            found = 1;
            break;
        }
        char *slash = strrchr(cur, '/');
        if (!slash || strcmp(cur, "/") == 0)
            break;
        if (slash == cur)
            slash[1] = '\0';
        else
            *slash = '\0';
    }
    free(cur);
    buf_free(&cand);
    return found;
}

/* s, made safe as one path component: an unsafe run collapses to a single '_'. */
static void shelf_key(const char *s, struct buf *out)
{
    int squeeze = 0;
    for (; *s && out->len < SHELF_KEY_MAX; s++) {
        unsigned char c = (unsigned char)*s;
        if (isalnum(c) || c == '.' || c == '-' || c == '_') {
            buf_putc(out, (char)c);
            squeeze = 0;
        } else if (!squeeze) {
            buf_putc(out, '_');
            squeeze = 1;
        }
    }
}

/* The one-line answer of running args in dir through git, trimmed, or NULL when git failed,
   was not found, or had nothing to say. */
static char *git_line(const char *dir, const char *const *args)
{
    struct buf out = BUF_INIT, ignored = BUF_INIT;
    int status = 1;
    int rc = kb_git_run(dir, args, 0, &out, &status, &ignored);
    buf_free(&ignored);
    if (rc != 0 || status != 0) {
        buf_free(&out);
        return NULL;
    }
    while (out.len && out.ptr[out.len - 1] == '\n')
        out.ptr[--out.len] = '\0';
    if (out.len == 0) {
        buf_free(&out);
        return NULL;
    }
    return buf_detach(&out);
}

/*
 * A remote as a shelf key: no scheme, credentials or .git suffix, so the ssh
 * and https spellings of one repository share a shelf and no token reaches a
 * path.
 */
static void remote_key(const char *url, struct buf *out)
{
    const char *s = strstr(url, "://");
    s = s ? s + 3 : url;
    const char *end = s + strcspn(s, "/");
    for (const char *p = s; p < end; p++)
        if (*p == '@')
            s = p + 1;
    size_t n = strlen(s);
    while (n && s[n - 1] == '/')
        n--;
    if (n > 4 && strncmp(s + n - 4, ".git", 4) == 0)
        n -= 4;
    buf_put(out, s, n);
}

int kb_find_shelf(const char *dir, struct buf *root, struct buf *name, struct buf *err)
{
    static const char *const toplevel[] = {"rev-parse", "--show-toplevel", NULL};
    static const char *const remote_url[] = {"remote", "get-url", "origin", NULL};
    char dpath[PATH_MAX];
    char *top = git_line(dir, toplevel);

    /* The global base is no project, whether it is its own repository or sits in a vault's. */
    if (!top || (realpath(dir, dpath) && in_global(dpath))) {
        free(top);
        return 0;
    }
    char *remote = git_line(dir, remote_url);
    struct buf home = BUF_INIT, from = BUF_INIT, key = BUF_INIT;
    int rc = vade_home(&home);
    if (rc != 0) {
        buf_puts(err, "neither VADE_HOME nor HOME is set");
    } else {
        if (remote)
            remote_key(remote, &from);
        else
            buf_puts(&from, top);
        shelf_key(from.ptr, &key);
        buf_printf(root, "%s/shelf/%s/kb", home.ptr, key.ptr);
        const char *base = strrchr(top, '/');
        buf_puts(name, base && base[1] ? base + 1 : "root");
    }
    buf_free(&home);
    buf_free(&from);
    buf_free(&key);
    free(top);
    free(remote);
    return rc == 0 ? 1 : -1;
}

void kb_free(struct kb *kb)
{
    free(kb->root);
    free(kb->scope);
    for (size_t k = 0; k < kb->n; k++)
        entry_free(&kb->ents[k]);
    free(kb->ents);
    memset(kb, 0, sizeof *kb);
}

static void clear_entries(struct kb *kb)
{
    for (size_t k = 0; k < kb->n; k++)
        entry_free(&kb->ents[k]);
    free(kb->ents);
    kb->ents = NULL;
    kb->n = kb->cap = 0;
}

static int cmp_entry(const void *a, const void *b)
{
    return strcmp(((const struct entry *)a)->id, ((const struct entry *)b)->id);
}

static int cmp_name(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* Visible names in dir, sorted. Returns -1 when dir cannot be opened. */
static int list_dir(const char *dir, struct strlist *out)
{
    DIR *d = opendir(dir);
    if (!d)
        return -1;
    struct dirent *de;
    while ((de = readdir(d)) != NULL)
        if (de->d_name[0] != '.')
            strlist_push(out, de->d_name);
    closedir(d);
    if (out->n > 1)
        qsort(out->v, out->n, sizeof *out->v, cmp_name);
    return 0;
}

static void scan_file(const char *root, const char *dir, const char *file, struct kb *kb,
                      struct buf *warn)
{
    struct buf path = BUF_INIT, text = BUF_INIT, e2 = BUF_INIT, want = BUF_INIT;
    struct entry e;
    size_t n = strlen(file);
    buf_printf(&path, "%s/%s/%s", root, dir, file);
    buf_printf(&want, "%s/%.*s", dir, (int)(n - 3), file);
    if (read_file(path.ptr, ENTRY_MAX_SIZE, &text) != 0) {
        buf_printf(warn, "%s: %s\n", path.ptr, strerror(errno));
    } else if (entry_parse(text.ptr, &e, &e2) != 0) {
        buf_printf(warn, "%s: %s\n", path.ptr, e2.ptr);
    } else {
        if (entry_check(&e, &e2) != 0) {
            buf_printf(warn, "%s: %s\n", path.ptr, e2.ptr);
            entry_free(&e);
        } else if (strcmp(e.id, want.ptr) != 0) {
            buf_printf(warn, "%s: id '%s' does not match the file's path\n", path.ptr, e.id);
            entry_free(&e);
        } else {
            VEC_PUSH(kb->ents, kb->n, kb->cap, e);
        }
    }
    buf_free(&path);
    buf_free(&text);
    buf_free(&e2);
    buf_free(&want);
}

int kb_entry_files(const char *root, struct strlist *rels)
{
    struct strlist dirs = STRLIST_INIT;
    if (list_dir(root, &dirs) != 0)
        return -1;
    for (size_t k = 0; k < dirs.n; k++) {
        struct buf sub = BUF_INIT, rel = BUF_INIT;
        struct strlist files = STRLIST_INIT;
        buf_printf(&sub, "%s/%s", root, dirs.v[k]);
        if (is_dir(sub.ptr) && list_dir(sub.ptr, &files) == 0) {
            for (size_t m = 0; m < files.n; m++) {
                size_t n = strlen(files.v[m]);
                buf_reset(&rel);
                buf_printf(&rel, "%s/%s", dirs.v[k], files.v[m]);
                if (n > 3 && strcmp(files.v[m] + n - 3, ".md") == 0)
                    strlist_push(rels, rel.ptr);
            }
        }
        strlist_free(&files);
        buf_free(&sub);
        buf_free(&rel);
    }
    strlist_free(&dirs);
    return 0;
}

int kb_scan(const char *root, struct kb *kb, struct buf *warn, struct buf *err)
{
    struct strlist rels = STRLIST_INIT;
    if (kb_entry_files(root, &rels) != 0) {
        buf_printf(err, "%s: %s", root, strerror(errno));
        return -1;
    }
    clear_entries(kb);
    for (size_t k = 0; k < rels.n; k++) {
        char *slash = strchr(rels.v[k], '/');
        *slash = '\0';
        scan_file(root, rels.v[k], slash + 1, kb, warn);
    }
    strlist_free(&rels);
    if (kb->n > 1)
        qsort(kb->ents, kb->n, sizeof *kb->ents, cmp_entry);
    return 0;
}

static void put_list(struct buf *b, const struct strlist *l)
{
    for (size_t k = 0; k < l->n; k++) {
        if (k)
            buf_putc(b, '|');
        buf_puts(b, l->v[k]);
    }
}

void kb_index_text(const struct kb *kb, struct buf *out)
{
    buf_puts(out, KB_INDEX_HEADER "\n");
    for (size_t k = 0; k < kb->n; k++) {
        const struct entry *e = &kb->ents[k];
        buf_puts(out, e->id);
        buf_putc(out, '\t');
        put_list(out, &e->tools);
        buf_putc(out, '\t');
        put_list(out, &e->aliases);
        buf_putc(out, '\t');
        put_list(out, &e->signatures);
        buf_putc(out, '\n');
    }
}

static void split_list(const char *s, size_t n, struct strlist *out)
{
    size_t start = 0;
    for (size_t k = 0; k <= n; k++) {
        if (k == n || s[k] == '|') {
            if (k > start) {
                char *item = xstrndup(s + start, k - start);
                strlist_push(out, item);
                free(item);
            }
            start = k + 1;
        }
    }
}

int kb_index_parse(const char *text, struct kb *kb, struct buf *warn, struct buf *err)
{
    clear_entries(kb);
    const char *p = text;
    for (int lineno = 1; *p; lineno++) {
        const char *nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) : strlen(p);
        const char *cols[5];
        size_t lens[4], ncol = 0;
        cols[0] = p;
        for (size_t k = 0; k <= n && ncol < 4; k++) {
            if (k == n || p[k] == '\t') {
                lens[ncol] = (size_t)(p + k - cols[ncol]);
                cols[++ncol] = p + k + 1;
            }
        }
        int header = n == strlen(KB_INDEX_HEADER) && memcmp(p, KB_INDEX_HEADER, n) == 0;
        if (n > 0 && !header) {
            if (ncol != 4 || cols[4] <= p + n || lens[0] == 0) {
                buf_printf(err, "index.tsv line %d: expected four tab-separated columns", lineno);
                clear_entries(kb);
                return -1;
            }
            struct entry e;
            memset(&e, 0, sizeof e);
            e.id = xstrndup(cols[0], lens[0]);

            /* An id names a file under the root, so a cloned or merged index cannot widen that. */
            if (entry_valid_id(e.id)) {
                split_list(cols[1], lens[1], &e.tools);
                split_list(cols[2], lens[2], &e.aliases);
                split_list(cols[3], lens[3], &e.signatures);
                VEC_PUSH(kb->ents, kb->n, kb->cap, e);
            } else {
                buf_printf(warn, "index.tsv line %d: '%s' is not an entry id\n", lineno, e.id);
                free(e.id);
            }
        }
        p += nl ? n + 1 : n;
    }
    return 0;
}

int kb_load(struct kb *kb, const char *root, const char *scope, int project, struct buf *err)
{
    struct buf path = BUF_INIT, text = BUF_INIT, warn = BUF_INIT;
    memset(kb, 0, sizeof *kb);
    kb->root = xstrdup(root);
    kb->scope = xstrdup(scope);
    kb->project = project;
    buf_printf(&path, "%s/index.tsv", root);
    int rc;
    if (read_file(path.ptr, INDEX_MAX_SIZE, &text) == 0) {
        rc = kb_index_parse(text.ptr, kb, &warn, err);
    } else if (errno == ENOENT && !is_dir(root)) {

        /* A shelf has no directory until something is written to it. */
        rc = 0;
    } else if (errno == ENOENT) {
        rc = kb_scan(root, kb, &warn, err);
    } else {
        buf_printf(err, "%s: %s", path.ptr, strerror(errno));
        rc = -1;
    }
    buf_free(&path);
    buf_free(&text);
    buf_free(&warn);
    if (rc != 0)
        kb_free(kb);
    return rc;
}

int kb_reload(struct kb *kb, struct buf *err)
{
    struct kb fresh;
    if (kb_load(&fresh, kb->root, kb->scope, kb->project, err) != 0)
        return -1;
    fresh.shelf = kb->shelf;
    kb_free(kb);
    *kb = fresh;
    return 0;
}

int kb_reindex(struct kb *kb, struct buf *warn, struct buf *err)
{
    struct buf path = BUF_INIT, text = BUF_INIT;
    if (kb_scan(kb->root, kb, warn, err) != 0)
        return -1;
    kb_index_text(kb, &text);
    buf_printf(&path, "%s/index.tsv", kb->root);
    int rc = write_file(path.ptr, text.ptr, text.len);
    if (rc != 0)
        buf_printf(err, "write %s: %s", path.ptr, strerror(errno));
    buf_free(&path);
    buf_free(&text);
    return rc;
}

const struct entry *kb_get(const struct kb *kb, const char *id)
{
    for (size_t k = 0; k < kb->n; k++)
        if (strcmp(kb->ents[k].id, id) == 0)
            return &kb->ents[k];
    return NULL;
}

void kb_entry_path(const struct kb *kb, const char *id, struct buf *path)
{
    buf_printf(path, "%s/%s.md", kb->root, id);
}

int kb_read_entry(const struct kb *kb, const char *id, struct entry *e, struct buf *err)
{
    struct buf path = BUF_INIT, text = BUF_INIT, perr = BUF_INIT;
    kb_entry_path(kb, id, &path);
    int rc = read_file(path.ptr, ENTRY_MAX_SIZE, &text);
    if (rc != 0)
        buf_printf(err, "%s: %s", path.ptr, strerror(errno));
    if (rc == 0 && (rc = entry_parse(text.ptr, e, &perr)) != 0)
        buf_printf(err, "%s: %s", path.ptr, perr.ptr);
    buf_free(&path);
    buf_free(&text);
    buf_free(&perr);
    return rc;
}

int kb_write_entry(const struct kb *kb, const struct entry *e, struct buf *err)
{
    struct buf path = BUF_INIT, text = BUF_INIT;
    entry_text(e, &text);

    /* Reads refuse a file past the limit, so no write may make one. */
    if (text.len > ENTRY_MAX_SIZE) {
        buf_printf(err, "%s would be %zu bytes, past the %u-byte limit for an entry", e->id,
                   text.len, ENTRY_MAX_SIZE);
        buf_free(&text);
        return -1;
    }
    kb_entry_path(kb, e->id, &path);
    char *slash = strrchr(path.ptr, '/');
    *slash = '\0';
    int rc = mkdir_p(path.ptr, 0755);
    *slash = '/';
    if (rc == 0)
        rc = write_file(path.ptr, text.ptr, text.len);
    if (rc != 0)
        buf_printf(err, "write %s: %s", path.ptr, strerror(errno));
    buf_free(&path);
    buf_free(&text);
    return rc;
}

/* Run git; *status is its exit code. A nonzero status adds git's message to err under what. */
static int git(const char *const *args, const char *what, int timeout_s, struct buf *out,
               int *status, struct buf *err)
{
    struct buf gout = BUF_INIT, gerr = BUF_INIT;
    struct proc p = {args, NULL, 0, timeout_s};
    int rc = proc_run(&p, out ? out : &gout, &gerr, status, err);
    if (rc == 0 && *status == 127) {
        buf_puts(err, "git is not installed");
        rc = -1;
    } else if (rc == 0 && *status != 0) {
        size_t n = gerr.len;
        while (n && (gerr.ptr[n - 1] == '\n' || gerr.ptr[n - 1] == ' '))
            n--;
        buf_printf(err, "git %s: %.*s", what, (int)n, gerr.ptr);
    }
    buf_free(&gout);
    buf_free(&gerr);
    return rc;
}

/* git -C root <args> <paths> */
static int git_paths(const char *root, const char *const *args, size_t nargs,
                     const char *const *paths, size_t npaths, int *status, struct buf *err)
{
    const char **argv = xreallocarray(NULL, nargs + npaths + 4, sizeof *argv);
    size_t k = 0;
    argv[k++] = "git";
    argv[k++] = "-C";
    argv[k++] = root;
    for (size_t m = 0; m < nargs; m++)
        argv[k++] = args[m];
    for (size_t m = 0; m < npaths; m++)
        argv[k++] = paths[m];
    argv[k] = NULL;
    int rc = git(argv, args[0], 0, NULL, status, err);
    free(argv);
    return rc;
}

int kb_repo(const char *root, enum kb_repo *where, struct buf *top, struct buf *err)
{
    static const char *const toplevel[] = {"rev-parse", "--show-toplevel", NULL};
    struct buf out = BUF_INIT, ignored = BUF_INIT;
    char real[PATH_MAX];
    int status;
    *where = KB_REPO_NONE;

    /* A git that did not run says nothing about the tree, so only its own answer means no repo. */
    int rc = kb_git_run(root, toplevel, 0, &out, &status, &ignored);
    if (rc != 0)
        buf_puts(err, buf_str(&ignored));
    while (out.len && out.ptr[out.len - 1] == '\n')
        out.ptr[--out.len] = '\0';
    if (rc == 0 && status == 0 && realpath(root, real) && strcmp(buf_str(&out), real) == 0) {
        *where = KB_REPO_OWN;
    } else if (rc == 0 && status == 0) {
        *where = KB_REPO_OUTER;
        if (top)
            buf_puts(top, buf_str(&out));
    }
    buf_free(&out);
    buf_free(&ignored);
    return rc;
}

int kb_commit(const struct kb *kb, const char *const *paths, size_t n, const char *msg,
              int *committed, struct buf *err)
{
    static const char *const add[] = {"add", "--"};
    static const char *const staged[] = {"diff", "--cached", "--quiet", "--"};
    const char *const commit[] = {"commit", "-q", "-m", msg, "--"};
    struct buf ignored = BUF_INIT;
    enum kb_repo where;
    int status;
    *committed = 0;

    if (kb->shelf)
        return 0;
    if (kb_repo(kb->root, &where, NULL, err) != 0)
        return -1;

    /* A project base belongs to the repository that holds it; the global base only to its own. */
    if (where == KB_REPO_NONE || (!kb->project && where != KB_REPO_OWN))
        return 0;
    if (git_paths(kb->root, add, 2, paths, n, &status, err) != 0 || status != 0)
        return -1;
    if (git_paths(kb->root, staged, 4, paths, n, &status, &ignored) != 0) {
        buf_puts(err, ignored.ptr);
        buf_free(&ignored);
        return -1;
    }
    buf_free(&ignored);
    if (status == 0)
        return 0;
    if (git_paths(kb->root, commit, 5, paths, n, &status, err) != 0 || status != 0)
        return -1;
    *committed = 1;
    return 0;
}

int kb_git_run(const char *root, const char *const *args, int timeout_s, struct buf *out,
               int *status, struct buf *err)
{
    size_t n = 0;
    while (args[n])
        n++;
    const char **argv = xreallocarray(NULL, n + 4, sizeof *argv);
    argv[0] = "git";
    argv[1] = "-C";
    argv[2] = root;
    for (size_t k = 0; k <= n; k++)
        argv[k + 3] = args[k];
    int rc = git(argv, args[0], timeout_s, out, status, err);
    free(argv);
    return rc;
}

int kb_git_changed(const char *root, struct strlist *paths, struct buf *err)
{
    static const char *const args[] = {
        "status", "--porcelain=v1", "-z", "--untracked-files=all", "--no-renames", NULL};
    struct buf out = BUF_INIT;
    int status;
    int rc = kb_git_run(root, args, 0, &out, &status, err) == 0 && status == 0 ? 0 : -1;
    for (size_t k = 0; rc == 0 && k + 3 < out.len; k += strlen(out.ptr + k) + 1)
        strlist_push(paths, out.ptr + k + 3);
    buf_free(&out);
    return rc;
}

int kb_git_init(const char *root, struct buf *err)
{
    const char *const argv[] = {"git", "init", "-q", root, NULL};
    int status;
    return git(argv, "init", 0, NULL, &status, err) == 0 && status == 0 ? 0 : -1;
}

int kb_git_clone(const char *url, const char *root, struct buf *err)
{
    const char *const argv[] = {"git", "clone", "-q", "--", url, root, NULL};
    int status;
    return git(argv, "clone", 0, NULL, &status, err) == 0 && status == 0 ? 0 : -1;
}

int kb_lock(int *fd, struct buf *err)
{
    struct buf path = BUF_INIT;
    if (vade_home(&path) != 0 || mkdir_p(path.ptr, 0700) != 0) {
        buf_puts(err, "cannot create the vade home directory");
        buf_free(&path);
        return -1;
    }
    buf_puts(&path, "/write.lock");
    *fd = open(path.ptr, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    struct flock fl;
    memset(&fl, 0, sizeof fl);
    fl.l_type = F_WRLCK;
    fl.l_whence = SEEK_SET;
    int rc = *fd < 0 ? -1 : 0;
    while (rc == 0 && fcntl(*fd, F_SETLKW, &fl) != 0)
        if (errno != EINTR)
            rc = -1;
    if (rc != 0) {
        buf_printf(err, "lock %s: %s", path.ptr, strerror(errno));
        if (*fd >= 0)
            close(*fd);
        *fd = -1;
    }
    buf_free(&path);
    return rc;
}

void kb_unlock(int fd)
{
    if (fd >= 0)
        close(fd);
}

int kbset_open(struct kbset *s, const char *cwd, struct buf *err)
{
    struct buf root = BUF_INIT, name = BUF_INIT;
    memset(s, 0, sizeof *s);
    int rc = kb_global_root(&root, err);
    if (rc == 0 && is_dir(root.ptr)) {
        rc = kb_load(&s->global, root.ptr, "global", 0, err);
        s->has_global = rc == 0;
    }
    buf_reset(&root);
    int found = rc == 0 && cwd ? kb_find_project(cwd, &root, &name) : 0, shelf = 0;

    /* Once vade has a global base, a repository with no base of its own has a shelf. */
    if (rc == 0 && cwd && !found && s->has_global) {
        found = shelf = kb_find_shelf(cwd, &root, &name, err);
        rc = found >= 0 ? 0 : -1;
    }
    if (rc == 0 && found > 0) {
        rc = kb_load(&s->project, root.ptr, name.ptr, 1, err);
        s->has_project = rc == 0;
        s->project.shelf = s->has_project && shelf > 0;
    }
    buf_free(&root);
    buf_free(&name);
    if (rc != 0)
        kbset_free(s);
    return rc;
}

void kbset_free(struct kbset *s)
{
    if (s->has_global)
        kb_free(&s->global);
    if (s->has_project)
        kb_free(&s->project);
    memset(s, 0, sizeof *s);
}

/* Copy the fields index.tsv holds, which are all a view reads. */
static void copy_listing(struct entry *dst, const struct entry *src)
{
    memset(dst, 0, sizeof *dst);
    dst->id = xstrdup(src->id);
    for (size_t k = 0; k < src->tools.n; k++)
        strlist_push(&dst->tools, src->tools.v[k]);
    for (size_t k = 0; k < src->aliases.n; k++)
        strlist_push(&dst->aliases, src->aliases.v[k]);
    for (size_t k = 0; k < src->signatures.n; k++)
        strlist_push(&dst->signatures, src->signatures.v[k]);
}

/* Room for n items, so the copies never move once an item points at one. */
static void view_alloc(struct view *out, size_t n)
{
    memset(out, 0, sizeof *out);
    if (n) {
        out->v = xcalloc(n, sizeof *out->v);
        out->ents = xcalloc(n, sizeof *out->ents);
    }
}

static void view_add(struct view *out, const struct entry *e, const struct kb *kb)
{
    struct entry *copy = &out->ents[out->n];
    copy_listing(copy, e);
    out->v[out->n].e = copy;
    out->v[out->n].kb = kb;
    out->n++;
}

static int shadowed(const struct kbset *s, const struct entry *e)
{
    return s->has_project && kb_get(&s->project, e->id) != NULL;
}

void kbset_view(const struct kbset *s, struct view *out)
{
    size_t n = s->has_project ? s->project.n : 0;
    for (size_t k = 0; s->has_global && k < s->global.n; k++)
        n += !shadowed(s, &s->global.ents[k]);
    view_alloc(out, n);
    for (size_t k = 0; s->has_project && k < s->project.n; k++)
        view_add(out, &s->project.ents[k], &s->project);
    for (size_t k = 0; s->has_global && k < s->global.n; k++)
        if (!shadowed(s, &s->global.ents[k]))
            view_add(out, &s->global.ents[k], &s->global);
}

static int involves(const struct view_item *it, const char *tool)
{
    return !tool || strlist_has(&it->e->tools, tool);
}

void view_involving(const struct view *v, const char *tool, struct view *out)
{
    size_t n = 0;
    for (size_t k = 0; k < v->n; k++)
        n += involves(&v->v[k], tool);
    view_alloc(out, n);
    for (size_t k = 0; k < v->n; k++)
        if (involves(&v->v[k], tool))
            view_add(out, v->v[k].e, v->v[k].kb);
}

/* Epoch milliseconds from a line of decimal seconds, or 0 when the line is not one. */
static long long epoch_line_ms(const char *line, size_t n)
{
    long long s = 0;
    if (n == 0 || n > 11)
        return 0;
    for (size_t k = 0; k < n; k++) {
        if (line[k] < '0' || line[k] > '9')
            return 0;
        s = s * 10 + (line[k] - '0');
    }
    return s * 1000;
}

/* Keep the earliest time the entry that rel names, without its .md, entered the base. */
static void note_added(const struct kb *kb, const char *rel, size_t n, long long ms,
                       long long *times)
{
    for (size_t k = 0; k < kb->n; k++) {
        const char *id = kb->ents[k].id;
        if (strncmp(id, rel, n) == 0 && id[n] == '\0' && (times[k] == 0 || ms < times[k]))
            times[k] = ms;
    }
}

/*
 * When each entry entered the base, in kb->ents order: the earliest commit that
 * added its file, or the file's own time when no commit holds it. A base outside
 * git leaves every entry on its file, and a git that cannot run is an error.
 */
static int kb_added(const struct kb *kb, long long *times, struct buf *err)
{
    static const char *const args[] = {"log",          "--root",      "--diff-filter=A",
                                       "--format=%ct", "--name-only", "--relative",
                                       "--",           ".",           NULL};
    struct buf out = BUF_INIT, ignored = BUF_INIT;
    long long ts = 0;
    int status;

    for (size_t k = 0; k < kb->n; k++)
        times[k] = 0;
    int rc = kb_git_run(kb->root, args, 0, &out, &status, &ignored);
    if (rc != 0)
        buf_puts(err, buf_str(&ignored));
    for (const char *p = buf_str(&out); rc == 0 && status == 0 && *p;) {
        size_t n = strcspn(p, "\n");
        long long t = epoch_line_ms(p, n);
        if (t)
            ts = t;
        else if (n > 3 && strncmp(p + n - 3, ".md", 3) == 0)
            note_added(kb, p, n - 3, ts, times);
        p += n + (p[n] == '\n');
    }
    for (size_t k = 0; rc == 0 && k < kb->n; k++) {
        if (times[k] == 0) {
            struct buf path = BUF_INIT;
            struct stat st;
            kb_entry_path(kb, kb->ents[k].id, &path);
            if (stat(path.ptr, &st) == 0)
                times[k] = (long long)st.st_mtime * 1000;
            buf_free(&path);
        }
    }
    buf_free(&out);
    buf_free(&ignored);
    return rc;
}

/* An item and when its entry entered its base, with the place in the view that breaks a tie. */
struct dated {
    struct view_item it;
    long long ms;
    size_t order;
};

static int dated_cmp(const void *a, const void *b)
{
    const struct dated *x = a, *y = b;
    if (x->ms != y->ms)
        return x->ms < y->ms ? 1 : -1;
    return x->order < y->order ? -1 : 1;
}

int view_newest(struct view *v, const struct kbset *s, long long *added, struct buf *err)
{
    const struct kb *bases[2] = {s->has_global ? &s->global : NULL,
                                 s->has_project ? &s->project : NULL};
    long long *at[2] = {NULL, NULL};
    int rc = 0;

    for (size_t b = 0; rc == 0 && b < 2; b++) {
        if (bases[b]) {
            at[b] = xreallocarray(NULL, bases[b]->n + 1, sizeof *at[b]);
            rc = kb_added(bases[b], at[b], err);
        }
    }
    if (rc == 0) {
        struct dated *rows = xreallocarray(NULL, v->n + 1, sizeof *rows);
        for (size_t k = 0; k < v->n; k++) {
            rows[k].it = v->v[k];
            rows[k].ms = 0;
            rows[k].order = k;
            for (size_t b = 0; b < 2; b++) {
                if (!bases[b] || bases[b] != v->v[k].kb)
                    continue;
                const struct entry *e = kb_get(bases[b], v->v[k].e->id);
                if (e)
                    rows[k].ms = at[b][e - bases[b]->ents];
            }
        }
        qsort(rows, v->n, sizeof *rows, dated_cmp);
        for (size_t k = 0; k < v->n; k++) {
            v->v[k] = rows[k].it;
            added[k] = rows[k].ms;
        }
        free(rows);
    }
    free(at[0]);
    free(at[1]);
    return rc;
}

const struct view_item *view_get(const struct view *v, const char *id)
{
    for (size_t k = 0; k < v->n; k++)
        if (strcmp(v->v[k].e->id, id) == 0)
            return &v->v[k];
    return NULL;
}

void view_free(struct view *v)
{
    for (size_t k = 0; k < v->n; k++)
        entry_free(&v->ents[k]);
    free(v->ents);
    free(v->v);
    memset(v, 0, sizeof *v);
}
