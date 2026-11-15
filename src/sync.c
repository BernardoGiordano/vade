#include "sync.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define GIT(root, timeout, out, status, err, ...)                                                  \
    kb_git_run(root, (const char *const[]){__VA_ARGS__, NULL}, timeout, out, status, err)

void sync_result_free(struct sync_result *r)
{
    author_sweep_free(&r->sweep);
    free(r->remote);
    free(r->branch);
    memset(r, 0, sizeof *r);
}

/* The output of a git command with the trailing newline cut, or NULL when it failed. */
static char *ask(const char *root, const char *const *args)
{
    struct buf out = BUF_INIT, ignored = BUF_INIT;
    int status = 1;
    int rc = kb_git_run(root, args, 0, &out, &status, &ignored);
    buf_free(&ignored);
    if (rc != 0 || status != 0) {
        buf_free(&out);
        return NULL;
    }
    while (out.len && out.ptr[out.len - 1] == '\n')
        out.ptr[--out.len] = '\0';
    return out.ptr ? buf_detach(&out) : xstrdup("");
}

#define ASK(root, ...) ask(root, (const char *const[]){__VA_ARGS__, NULL})

/* The base must be a repository of its own, or a push would carry someone's whole home. */
static int check_repository(const char *root, struct buf *err)
{
    struct buf top = BUF_INIT;
    enum kb_repo where;
    int rc = kb_repo(root, &where, &top, err);
    if (rc == 0 && where == KB_REPO_NONE)
        buf_printf(err, "%s is not a git repository; run git init there, or vade init <url>", root);
    else if (rc == 0 && where == KB_REPO_OUTER)
        buf_printf(err,
                   "%s is inside the repository at %s, so vade will not push it; commit and push "
                   "that repository yourself",
                   root, top.ptr);
    buf_free(&top);
    return rc == 0 && where == KB_REPO_OWN ? 0 : -1;
}

/* The paths with unresolved conflicts, joined by commas, or NULL when there are none. */
static char *conflicts(const char *root)
{
    char *names = ASK(root, "diff", "--name-only", "--diff-filter=U");
    if (names && !*names) {
        free(names);
        return NULL;
    }
    for (char *p = names; p && *p; p++)
        if (*p == '\n')
            *p = ',';
    return names;
}

/* Set *remote to the branch's own, then origin, then the only one, or NULL when there is none. */
static int pick_remote(const char *root, const char *branch, char **remote, struct buf *err)
{
    struct buf key = BUF_INIT;
    buf_printf(&key, "branch.%s.remote", branch);
    *remote = ASK(root, "config", "--get", key.ptr);
    buf_free(&key);
    if (*remote)
        return 0;

    char *all = ASK(root, "remote");
    struct strlist names = STRLIST_INIT;
    for (char *line = all ? strtok(all, "\n") : NULL; line; line = strtok(NULL, "\n"))
        strlist_push(&names, line);
    int rc = 0;
    if (strlist_has(&names, "origin")) {
        *remote = xstrdup("origin");
    } else if (names.n == 1) {
        *remote = xstrdup(names.v[0]);
    } else if (names.n > 1) {
        buf_puts(err,
                 "several remotes and no origin; choose one with git branch --set-upstream-to");
        rc = -1;
    }
    strlist_free(&names);
    free(all);
    return rc;
}

/* Rebuild the index after a pull and commit it when it changed and review is off. */
static int refresh_index(struct author *a, struct kb *kb, struct sync_result *r, struct buf *warn,
                         struct buf *err)
{
    if (kb_reindex(kb, warn, err) != 0)
        return -1;
    if (a->review_global)
        return 0;
    const char *const paths[] = {"index.tsv"};
    return kb_commit(kb, paths, 1, "vade: rebuild the index", &r->index_rebuilt, err);
}

/* A union merge keeps both sides of a generated file; refresh_index then rebuilds it. */
static int mark_index_union(const char *root, struct buf *err)
{
    static const char line[] = "index.tsv merge=union\n";
    char *rel = ASK(root, "rev-parse", "--git-path", "info/attributes");
    struct buf path = BUF_INIT, text = BUF_INIT;
    int rc = -1;
    if (!rel) {
        buf_puts(err, "cannot find the repository's info/attributes");
        goto done;
    }
    if (rel[0] == '/')
        buf_puts(&path, rel);
    else
        buf_printf(&path, "%s/%s", root, rel);
    if (read_file(path.ptr, 1u << 16, &text) == 0 && strstr(text.ptr, line)) {
        rc = 0;
        goto done;
    }
    char *slash = strrchr(path.ptr, '/');
    *slash = '\0';
    int made = mkdir_p(path.ptr, 0755);
    *slash = '/';
    if (text.len && text.ptr[text.len - 1] != '\n')
        buf_putc(&text, '\n');
    buf_puts(&text, line);
    rc = made == 0 ? write_file(path.ptr, text.ptr, text.len) : -1;
    if (rc != 0)
        buf_printf(err, "write %s: %s", path.ptr, strerror(errno));
done:
    free(rel);
    buf_free(&path);
    buf_free(&text);
    return rc;
}

/* Rebase onto FETCH_HEAD. A conflict puts everything back as it was and fails. */
static int rebase(const char *root, const char *remote, struct buf *err)
{
    struct buf e = BUF_INIT, ignored = BUF_INIT;
    int status = 0;
    int rc = GIT(root, 0, NULL, &status, &e, "rebase", "--autostash", "FETCH_HEAD");
    char *clash = conflicts(root);
    if (rc == 0 && status == 0 && !clash) {
        buf_free(&e);
        return 0;
    }
    if (status != 0 && clash) {
        GIT(root, 0, NULL, &status, &ignored, "rebase", "--abort");
        buf_printf(err,
                   "the entries in %s changed on %s too. Nothing was pushed, and the knowledge "
                   "base is as it was. Resolve it with git -C %s pull --rebase, then sync again",
                   clash, remote, root);
    } else if (clash) {
        buf_printf(err,
                   "your uncommitted changes to %s clash with what %s sent. They are in git "
                   "stash and the conflict markers are in the work tree; nothing was pushed",
                   clash, remote);
    } else {
        buf_puts(err, buf_str(&e));
    }
    free(clash);
    buf_free(&e);
    buf_free(&ignored);
    return -1;
}

/* Whether a line holds text that looks secret. */
static int secret_line(const char *s, size_t n)
{
    struct buf clean = BUF_INIT;
    char *line = xstrndup(s, n);
    int hit = entry_scrub(line, &clean) > 0;
    free(line);
    buf_free(&clean);
    return hit;
}

int sync_scan_diff(const char *diff, struct strlist *files)
{
    size_t before = files->n;
    const char *file = "?";
    char *owned = NULL;
    for (const char *p = diff; *p;) {
        const char *nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) : strlen(p);
        if (n > 6 && strncmp(p, "+++ b/", 6) == 0) {
            free(owned);
            owned = xstrndup(p + 6, n - 6);
            file = owned;
        } else if (n > 1 && p[0] == '+' && strncmp(p, "+++", 3) != 0 && secret_line(p + 1, n - 1)) {
            strlist_add(files, file);
        }
        p += nl ? n + 1 : n;
    }
    free(owned);
    return (int)(files->n - before);
}

int sync_scan_messages(const char *log, struct strlist *where)
{
    size_t before = where->n;
    for (const char *rec = strchr(log, '\x1e'); rec; rec = strchr(rec, '\x1e')) {
        const char *hash = ++rec, *nl = strchr(hash, '\n'), *end = strchr(hash, '\x1e');
        if (!end)
            end = hash + strlen(hash);
        if (!nl || nl > end)
            continue;
        for (const char *p = nl + 1; p < end;) {
            const char *eol = memchr(p, '\n', (size_t)(end - p));
            size_t n = eol ? (size_t)(eol - p) : (size_t)(end - p);
            if (secret_line(p, n)) {
                struct buf label = BUF_INIT;
                buf_printf(&label, "the message of %.*s", (int)(nl - hash), hash);
                strlist_add(where, label.ptr);
                buf_free(&label);
                break;
            }
            p += n + 1;
        }
    }
    return (int)(where->n - before);
}

/* Fail when commits in range add text that looks secret, to any file or in a message. */
static int check_outgoing(const char *root, const char *range, struct buf *err)
{
    struct buf diff = BUF_INIT, log = BUF_INIT;
    struct strlist where = STRLIST_INIT;
    int status = 0;
    int rc = GIT(root, 0, &diff, &status, err, "log", "-p", "--unified=0", "--no-color",
                 "--no-ext-diff", "--format=", range);
    if (rc == 0 && status == 0)
        rc = GIT(root, 0, &log, &status, err, "log", SYNC_MESSAGE_FORMAT, range);
    if (rc == 0 && status != 0)
        rc = -1;
    if (rc == 0) {
        sync_scan_diff(buf_str(&diff), &where);
        sync_scan_messages(buf_str(&log), &where);
    }
    if (rc == 0 && where.n > 0) {
        buf_puts(err, "outgoing commits add secret-looking text to");
        for (size_t k = 0; k < where.n; k++)
            buf_printf(err, "%s %s", k ? "," : "", where.v[k]);
        buf_puts(err, ". Nothing was pushed. Rewrite those commits with git; if this is a false "
                      "alarm, git push them yourself");
        rc = -1;
    }
    strlist_free(&where);
    buf_free(&diff);
    buf_free(&log);
    return rc;
}

static long long count_commits(const char *root, const char *range)
{
    char *n = ASK(root, "rev-list", "--count", range);
    long long v = n ? strtoll(n, NULL, 10) : 0;
    free(n);
    return v;
}

/* Point the branch at what it was pushed to. A push of a bare sha sets no upstream itself. */
static int track(const char *root, const char *branch, const char *remote, const char *ref,
                 struct buf *err)
{
    struct buf key = BUF_INIT;
    int status = 0;
    buf_printf(&key, "branch.%s.remote", branch);
    int rc = GIT(root, 0, NULL, &status, err, "config", key.ptr, remote);
    if (rc == 0 && status == 0) {
        buf_reset(&key);
        buf_printf(&key, "branch.%s.merge", branch);
        rc = GIT(root, 0, NULL, &status, err, "config", key.ptr, ref);
    }
    buf_free(&key);
    return rc == 0 && status == 0 ? 0 : -1;
}

/* Under the write lock: rebase what was fetched, and bring the index up to date. */
static int integrate(struct author *a, struct kb *kb, const char *remote, struct sync_result *r,
                     struct buf *warn, struct buf *err)
{
    int lock = -1;
    if (kb_lock(&lock, err) != 0)
        return -1;
    int rc = rebase(kb->root, remote, err);
    if (rc == 0)
        rc = refresh_index(a, kb, r, warn, err);
    kb_unlock(lock);
    return rc;
}

/* Fetch the remote branch when it exists. *exists says whether it did. */
static int fetch(const char *root, const char *remote, const char *ref, int *exists,
                 struct buf *err)
{
    struct buf out = BUF_INIT;
    int status = 0;
    int rc = GIT(root, SYNC_NET_TIMEOUT, &out, &status, err, "ls-remote", "--heads", remote, ref);
    if (rc == 0 && status != 0)
        rc = -1;
    *exists = rc == 0 && out.len > 0;
    if (*exists) {
        rc = GIT(root, SYNC_NET_TIMEOUT, NULL, &status, err, "fetch", "-q", remote, ref);
        if (rc == 0 && status != 0)
            rc = -1;
    }
    buf_free(&out);
    return rc;
}

int sync_run(struct author *a, struct sync_result *r, struct buf *warn, struct buf *err)
{
    struct kb *kb = a->target;
    const char *root = kb->root;
    char *branch = NULL, *merge = NULL, *clash = NULL, *tip = NULL;
    struct buf key = BUF_INIT, ref = BUF_INIT, range = BUF_INIT;
    int lock = -1, rc = -1, exists = 0, status = 0;
    memset(r, 0, sizeof *r);

    if (check_repository(root, err) != 0)
        goto done;
    branch = ASK(root, "symbolic-ref", "--short", "-q", "HEAD");
    if (!branch) {
        buf_puts(err, "HEAD is detached; finish any rebase in progress and check out a branch");
        goto done;
    }
    if ((clash = conflicts(root)) != NULL) {
        buf_printf(err, "%s have unresolved conflicts; resolve them first", clash);
        goto done;
    }

    if (kb_lock(&lock, err) != 0)
        goto done;
    rc = author_sweep(a, kb, &r->sweep, warn, err);
    kb_unlock(lock);
    if (rc != 0)
        goto done;

    rc = pick_remote(root, branch, &r->remote, err);
    if (rc != 0 || !r->remote)
        goto done;

    rc = -1;
    buf_printf(&key, "branch.%s.merge", branch);
    merge = ASK(root, "config", "--get", key.ptr);
    r->branch = xstrdup(merge && strncmp(merge, "refs/heads/", 11) == 0 ? merge + 11 : branch);
    buf_printf(&ref, "refs/heads/%s", r->branch);

    if (mark_index_union(root, err) != 0 || fetch(root, r->remote, ref.ptr, &exists, err) != 0)
        goto done;
    if (exists) {
        r->pulled = count_commits(root, "HEAD..FETCH_HEAD");
        if (integrate(a, kb, r->remote, r, warn, err) != 0)
            goto done;
    }

    /* Resolve the tip once. The scan and the push then name the same commit, so a commit
       made between them cannot slip out unscanned. */
    tip = ASK(root, "rev-parse", "HEAD");
    if (!tip) {
        buf_puts(err, "cannot resolve HEAD to a commit");
        goto done;
    }
    if (exists)
        buf_printf(&range, "FETCH_HEAD..%s", tip);
    else
        buf_puts(&range, tip);
    if (check_outgoing(root, range.ptr, err) != 0)
        goto done;
    long long ahead = count_commits(root, range.ptr);
    if (ahead > 0) {
        struct buf spec = BUF_INIT;
        buf_printf(&spec, "%s:%s", tip, ref.ptr);
        int pushed =
            GIT(root, SYNC_NET_TIMEOUT, NULL, &status, err, "push", "-q", r->remote, spec.ptr);
        buf_free(&spec);
        if (pushed != 0 || status != 0)
            goto done;
        r->pushed = ahead;
        if (track(root, branch, r->remote, ref.ptr, err) != 0)
            goto done;
    }
    rc = 0;
done:
    free(branch);
    free(merge);
    free(clash);
    free(tip);
    buf_free(&key);
    buf_free(&ref);
    buf_free(&range);
    return rc;
}
