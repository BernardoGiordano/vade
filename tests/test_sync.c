#include "test.h"

#include "sync.h"

#include <stdarg.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#define ENTRY_TEXT(id, goal)                                                                       \
    "---\nid: " id                                                                                 \
    "\ntools: [git]\nsignatures: [git:x]\nverified: 2026-11-06\nscope: global\n---\n"              \
    "## Goal\n" goal "\n\n## Commands\ngit x\n\n## Why these flags\nNone.\n\n## Gotchas\nNone.\n"

/* One machine: a VADE_HOME whose knowledge base is a clone of the remote. */
struct machine {
    struct buf home;
    struct kbset kbs;
    struct author a;
};

static void shell(const char *fmt, ...) VADE_PRINTF(1, 2);

static void shell(const char *fmt, ...)
{
    char cmd[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(cmd, sizeof cmd, fmt, ap);
    va_end(ap);
    if (system(cmd) != 0)
        test_fail(__FILE__, __LINE__, "command failed: %s", cmd);
}

static char *shell_out(const char *cmd)
{
    struct buf out = BUF_INIT;
    FILE *f = popen(cmd, "r");
    if (f) {
        read_all(f, 1u << 20, &out);
        pclose(f);
    }
    return out.ptr ? buf_detach(&out) : xstrdup("");
}

static void write_at(const char *dir, const char *rel, const char *text)
{
    struct buf path = BUF_INIT;
    buf_printf(&path, "%s/%s", dir, rel);
    char *slash = strrchr(path.ptr, '/');
    *slash = '\0';
    CHECK_INT(mkdir_p(path.ptr, 0755), 0);
    *slash = '/';
    CHECK_INT(write_file(path.ptr, text, strlen(text)), 0);
    buf_free(&path);
}

/* Bring up a machine at root/name, cloned from url when it is not NULL. */
static void machine_open(struct machine *m, const char *root, const char *name, const char *url)
{
    struct buf err = BUF_INIT, kb = BUF_INIT, warn = BUF_INIT;
    memset(m, 0, sizeof *m);
    buf_printf(&m->home, "%s/%s", root, name);
    buf_printf(&kb, "%s/kb", m->home.ptr);
    CHECK_INT(mkdir_p(m->home.ptr, 0755), 0);
    setenv("VADE_HOME", m->home.ptr, 1);
    if (url) {
        CHECK_INT(kb_git_clone(url, kb.ptr, &err), 0);
    } else {
        CHECK_INT(mkdir_p(kb.ptr, 0755), 0);
        CHECK_INT(kb_git_init(kb.ptr, &err), 0);
    }
    CHECK_INT(kbset_open(&m->kbs, NULL, &err), 0);
    if (!kb_get(&m->kbs.global, "x"))
        CHECK_INT(kb_reindex(&m->kbs.global, &warn, &err), 0);
    m->a.kbs = &m->kbs;
    m->a.target = &m->kbs.global;
    m->a.today = "2026-11-06";
    buf_free(&err);
    buf_free(&kb);
    buf_free(&warn);
}

static void machine_close(struct machine *m)
{
    kbset_free(&m->kbs);
    buf_free(&m->home);
}

static const char *kb_of(const struct machine *m)
{
    return m->kbs.global.root;
}

static int sync_at(struct machine *m, struct sync_result *r, struct buf *err)
{
    struct buf warn = BUF_INIT;
    setenv("VADE_HOME", m->home.ptr, 1);
    int rc = sync_run(&m->a, r, &warn, err);
    buf_free(&warn);
    return rc;
}

struct world {
    const char *root;
    struct buf remote;
    struct machine a;
};

static void world_open(struct world *w)
{
    w->root = test_home_begin();
    memset(&w->remote, 0, sizeof w->remote);
    buf_printf(&w->remote, "%s/remote.git", w->root);
    shell("git init -q --bare '%s'", w->remote.ptr);
    machine_open(&w->a, w->root, "a", NULL);
    shell("git -C '%s' remote add origin '%s'", kb_of(&w->a), w->remote.ptr);
}

static void world_close(struct world *w)
{
    machine_close(&w->a);
    buf_free(&w->remote);
    setenv("VADE_HOME", w->root, 1);
    test_home_end();
}

static void test_first_push_and_pull(void)
{
    struct world w;
    struct sync_result r;
    struct buf err = BUF_INIT;
    world_open(&w);

    write_at(kb_of(&w.a), "git/one.md", ENTRY_TEXT("git/one", "First."));
    CHECK_INT(sync_at(&w.a, &r, &err), 0);
    CHECK_STR(buf_str(&err), "");
    CHECK_INT(r.sweep.entries, 1);
    CHECK_INT(r.sweep.committed, 1);
    CHECK_INT(r.pushed, 1);
    CHECK_STR(r.remote, "origin");
    sync_result_free(&r);

    /* The upstream is set now, and nothing else moves. */
    struct buf cmd = BUF_INIT;
    buf_printf(&cmd, "git -C '%s' rev-parse --abbrev-ref '@{upstream}'", kb_of(&w.a));
    char *upstream = shell_out(cmd.ptr);
    CHECK(strncmp(upstream, "origin/", 7) == 0);
    free(upstream);
    buf_free(&cmd);
    CHECK_INT(sync_at(&w.a, &r, &err), 0);
    CHECK_INT(r.pushed, 0);
    CHECK_INT(r.pulled, 0);
    CHECK_INT(r.sweep.entries, 0);
    sync_result_free(&r);

    /* A second machine receives it, and sends its own back. */
    struct machine b;
    machine_open(&b, w.root, "b", w.remote.ptr);
    CHECK(kb_get(&b.kbs.global, "git/one") != NULL);
    write_at(kb_of(&b), "git/two.md", ENTRY_TEXT("git/two", "Second."));
    CHECK_INT(sync_at(&b, &r, &err), 0);
    CHECK_INT(r.sweep.committed, 1);
    CHECK_INT(r.pushed, 1);
    sync_result_free(&r);

    CHECK_INT(sync_at(&w.a, &r, &err), 0);
    CHECK_INT(r.pulled, 1);
    CHECK_INT(r.pushed, 0);
    CHECK(kb_get(&w.a.kbs.global, "git/two") != NULL);
    sync_result_free(&r);

    machine_close(&b);
    buf_free(&err);
    world_close(&w);
}

/* Both sides add an entry, so index.tsv differs on both: the merge and rebuild settle it. */
static void test_index_never_conflicts(void)
{
    struct world w;
    struct sync_result r;
    struct buf err = BUF_INIT;
    world_open(&w);
    write_at(kb_of(&w.a), "git/base.md", ENTRY_TEXT("git/base", "Base."));
    CHECK_INT(sync_at(&w.a, &r, &err), 0);
    sync_result_free(&r);

    struct machine b;
    machine_open(&b, w.root, "b", w.remote.ptr);
    write_at(kb_of(&b), "git/from-b.md", ENTRY_TEXT("git/from-b", "B."));
    CHECK_INT(sync_at(&b, &r, &err), 0);
    sync_result_free(&r);

    write_at(kb_of(&w.a), "git/from-a.md", ENTRY_TEXT("git/from-a", "A."));
    CHECK_INT(sync_at(&w.a, &r, &err), 0);
    CHECK_STR(buf_str(&err), "");
    CHECK_INT(r.pulled, 1);
    CHECK(r.pushed >= 1);
    sync_result_free(&r);

    struct buf path = BUF_INIT;
    buf_printf(&path, "%s/index.tsv", kb_of(&w.a));
    char *index = test_slurp(path.ptr);
    CHECK_STR(index, KB_INDEX_HEADER "\n"
                                     "git/base\tgit\t\tgit:x\n"
                                     "git/from-a\tgit\t\tgit:x\n"
                                     "git/from-b\tgit\t\tgit:x\n");
    free(index);
    buf_free(&path);

    /* The attribute that makes this work is local to the clone, and written once. */
    struct buf attr = BUF_INIT;
    buf_printf(&attr, "%s/.git/info/attributes", kb_of(&w.a));
    char *attrs = test_slurp(attr.ptr);
    CHECK(attrs && strstr(attrs, "index.tsv merge=union\n"));
    free(attrs);
    buf_free(&attr);

    CHECK_INT(sync_at(&b, &r, &err), 0);
    CHECK(kb_get(&b.kbs.global, "git/from-a") != NULL);
    sync_result_free(&r);
    machine_close(&b);
    buf_free(&err);
    world_close(&w);
}

static void test_entry_conflict_restores(void)
{
    struct world w;
    struct sync_result r;
    struct buf err = BUF_INIT;
    world_open(&w);
    write_at(kb_of(&w.a), "git/same.md", ENTRY_TEXT("git/same", "Original."));
    CHECK_INT(sync_at(&w.a, &r, &err), 0);
    sync_result_free(&r);

    struct machine b;
    machine_open(&b, w.root, "b", w.remote.ptr);
    write_at(kb_of(&b), "git/same.md", ENTRY_TEXT("git/same", "From B."));
    CHECK_INT(sync_at(&b, &r, &err), 0);
    sync_result_free(&r);

    write_at(kb_of(&w.a), "git/same.md", ENTRY_TEXT("git/same", "From A."));
    CHECK_INT(sync_at(&w.a, &r, &err), -1);
    CHECK(strstr(buf_str(&err), "the entries in git/same.md changed on origin too") != NULL);
    CHECK_INT(r.pushed, 0);
    sync_result_free(&r);

    /* The rebase is gone and A's own commit is still on its branch. */
    struct buf cmd = BUF_INIT, path = BUF_INIT;
    buf_printf(&cmd, "git -C '%s' status --porcelain=v2 --branch | grep -c '^u ' || true",
               kb_of(&w.a));
    char *unmerged = shell_out(cmd.ptr);
    CHECK_STR(unmerged, "0\n");
    free(unmerged);
    buf_printf(&path, "%s/git/same.md", kb_of(&w.a));
    char *text = test_slurp(path.ptr);
    CHECK(text && strstr(text, "From A.") && !strstr(text, "<<<<<<<"));
    free(text);

    /* A remote that lost the race still holds B's version. */
    buf_reset(&err);
    CHECK_INT(sync_at(&b, &r, &err), 0);
    CHECK_INT(r.pulled, 0);
    sync_result_free(&r);

    buf_free(&cmd);
    buf_free(&path);
    machine_close(&b);
    buf_free(&err);
    world_close(&w);
}

static void test_sweep_rules(void)
{
    struct world w;
    struct sync_result r;
    struct buf err = BUF_INIT, path = BUF_INIT, cmd = BUF_INIT;
    world_open(&w);

    /* Secrets leave an entry before it is committed. */
    static const char token[] = "ghp_abcdefghijklmnopqrstuvwxyz0123456789";
    struct buf text = BUF_INIT;
    buf_printf(&text,
               "---\nid: git/leaky\ntools: [git]\nsignatures: [git:y]\n---\n## Goal\n"
               "Use %s here.\n",
               token);
    write_at(kb_of(&w.a), "git/leaky.md", text.ptr);
    CHECK_INT(sync_at(&w.a, &r, &err), 0);
    CHECK_INT(r.sweep.scrubbed, 1);
    sync_result_free(&r);
    buf_printf(&path, "%s/git/leaky.md", kb_of(&w.a));
    char *body = test_slurp(path.ptr);
    CHECK(body && !strstr(body, token));
    free(body);
    buf_printf(&cmd, "git --git-dir='%s' log -p --all | grep -c ghp_ || true", w.remote.ptr);
    char *hits = shell_out(cmd.ptr);
    CHECK_STR(hits, "0\n");
    free(hits);

    /* A hand edit is committed in the stored form. */
    write_at(kb_of(&w.a), "git/old-form.md",
             "---\nid: git/old-form\ntools: [git]\nsignatures: [git:z]\n---\n## Goal\nG\n\n"
             "## Commands\ngit z\n\n## Variations\n### git z -q\nQuietly. Less noise.\n");
    CHECK_INT(sync_at(&w.a, &r, &err), 0);
    CHECK_INT(r.sweep.committed, 1);
    sync_result_free(&r);
    buf_reset(&path);
    buf_printf(&path, "%s/git/old-form.md", kb_of(&w.a));
    body = test_slurp(path.ptr);
    CHECK_STR(body, "---\nid: git/old-form\ntools: [git]\nsignatures: [git:z]\ntags: [git]\n---\n"
                    "## Goal\nG\n\n## Commands\n```sh\ngit z\n```\n\n## Variations\n"
                    "### Quietly\n\n```sh\ngit z -q\n```\n\nLess noise.\n");
    free(body);
    buf_reset(&path);
    buf_printf(&path, "%s/git/leaky.md", kb_of(&w.a));

    /* A broken entry stops everything, with its name in the error. */
    static const struct {
        const char *rel;
        const char *text;
        const char *msg;
    } bad[] = {
        {"git/garbage.md", "no frontmatter\n", "git/garbage.md: "},
        {"git/wrong-id.md", ENTRY_TEXT("git/other", "G"), "does not match the file's path"},
    };
    for (size_t k = 0; k < ARRAY_LEN(bad); k++) {
        struct buf file = BUF_INIT;
        write_at(kb_of(&w.a), bad[k].rel, bad[k].text);
        buf_reset(&err);
        CHECK_INT(sync_at(&w.a, &r, &err), -1);
        CHECK(strstr(buf_str(&err), bad[k].msg) != NULL);
        CHECK_INT(r.pushed, 0);
        CHECK_INT(r.sweep.committed, 0);
        sync_result_free(&r);
        buf_printf(&file, "%s/%s", kb_of(&w.a), bad[k].rel);
        CHECK_INT(remove(file.ptr), 0);
        buf_free(&file);
    }

    /* Deleting an entry is a change like any other. Files that are not entries stay out. */
    CHECK_INT(remove(path.ptr), 0);
    write_at(kb_of(&w.a), "notes.txt", "scratch\n");
    write_at(kb_of(&w.a), "a/b/deep.md", "nested\n");
    write_at(kb_of(&w.a), ".hidden/x.md", "hidden\n");
    buf_reset(&err);
    CHECK_INT(sync_at(&w.a, &r, &err), 0);
    CHECK_INT(r.sweep.entries, 1);
    CHECK_INT(r.sweep.committed, 1);
    CHECK_INT(r.sweep.left.n, 3);
    CHECK(strlist_has(&r.sweep.left, "notes.txt"));
    CHECK(strlist_has(&r.sweep.left, "a/b/deep.md"));
    CHECK(strlist_has(&r.sweep.left, ".hidden/x.md"));
    sync_result_free(&r);

    /* An index that differs from the files, even once committed, is rebuilt in its own commit. */
    struct buf index = BUF_INIT;
    buf_printf(&index, "%s/index.tsv", kb_of(&w.a));
    CHECK_INT(write_file(index.ptr, "junk\n", 5), 0);
    shell("git -C '%s' commit -qm junk -- index.tsv", kb_of(&w.a));
    CHECK_INT(sync_at(&w.a, &r, &err), 0);
    CHECK_INT(r.sweep.committed, 1);
    CHECK_INT(r.sweep.entries, 0);
    sync_result_free(&r);
    buf_reset(&cmd);
    buf_printf(&cmd, "git -C '%s' log -1 --format=%%s", kb_of(&w.a));
    char *subject = shell_out(cmd.ptr);
    CHECK_STR(subject, "vade: rebuild the index\n");
    free(subject);

    buf_free(&index);
    buf_free(&text);
    buf_free(&path);
    buf_free(&cmd);
    buf_free(&err);
    world_close(&w);
}

static void test_review_holds_back(void)
{
    struct world w;
    struct sync_result r;
    struct buf err = BUF_INIT, cmd = BUF_INIT;
    world_open(&w);
    write_at(kb_of(&w.a), "git/one.md", ENTRY_TEXT("git/one", "First."));
    CHECK_INT(sync_at(&w.a, &r, &err), 0);
    sync_result_free(&r);

    struct machine b;
    machine_open(&b, w.root, "b", w.remote.ptr);
    write_at(kb_of(&b), "git/two.md", ENTRY_TEXT("git/two", "Second."));
    CHECK_INT(sync_at(&b, &r, &err), 0);
    sync_result_free(&r);

    /* With review on, a local draft stays uncommitted, while commits still flow. */
    w.a.a.review_global = 1;
    write_at(kb_of(&w.a), "git/draft.md", ENTRY_TEXT("git/draft", "Draft."));
    write_at(kb_of(&w.a), "git/one.md", ENTRY_TEXT("git/one", "Edited."));
    CHECK_INT(sync_at(&w.a, &r, &err), 0);
    CHECK_STR(buf_str(&err), "");
    CHECK_INT(r.sweep.review, 1);
    CHECK_INT(r.sweep.entries, 2);
    CHECK_INT(r.sweep.committed, 0);
    CHECK_INT(r.pulled, 1);
    CHECK_INT(r.pushed, 0);
    CHECK_INT(r.index_rebuilt, 0);
    sync_result_free(&r);

    buf_printf(&cmd, "git -C '%s' status --porcelain=v1 | sort", kb_of(&w.a));
    char *status = shell_out(cmd.ptr);
    CHECK(strstr(status, " M git/one.md\n") != NULL);
    CHECK(strstr(status, "?? git/draft.md\n") != NULL);
    free(status);

    machine_close(&b);
    buf_free(&cmd);
    buf_free(&err);
    world_close(&w);
}

/* Uncommitted work that collides with a pull survives in the stash, and sync stops there. */
static void test_review_clash_keeps_stash(void)
{
    struct world w;
    struct sync_result r;
    struct buf err = BUF_INIT, cmd = BUF_INIT;
    world_open(&w);
    write_at(kb_of(&w.a), "git/same.md", ENTRY_TEXT("git/same", "Original."));
    CHECK_INT(sync_at(&w.a, &r, &err), 0);
    sync_result_free(&r);

    struct machine b;
    machine_open(&b, w.root, "b", w.remote.ptr);
    write_at(kb_of(&b), "git/same.md", ENTRY_TEXT("git/same", "From B."));
    CHECK_INT(sync_at(&b, &r, &err), 0);
    sync_result_free(&r);

    w.a.a.review_global = 1;
    write_at(kb_of(&w.a), "git/same.md", ENTRY_TEXT("git/same", "Draft in A."));
    CHECK_INT(sync_at(&w.a, &r, &err), -1);
    CHECK(strstr(buf_str(&err), "your uncommitted changes to git/same.md clash with what origin") !=
          NULL);
    CHECK_INT(r.pushed, 0);
    sync_result_free(&r);

    buf_printf(&cmd, "git -C '%s' stash show -p | grep -c 'Draft in A' || true", kb_of(&w.a));
    char *kept = shell_out(cmd.ptr);
    CHECK_STR(kept, "1\n");
    free(kept);

    /* Until that is resolved, sync refuses to start. */
    buf_reset(&err);
    CHECK_INT(sync_at(&w.a, &r, &err), -1);
    CHECK(strstr(buf_str(&err), "git/same.md have unresolved conflicts") != NULL);
    sync_result_free(&r);

    machine_close(&b);
    buf_free(&cmd);
    buf_free(&err);
    world_close(&w);
}

static void test_outgoing_scan(void)
{
    static const struct {
        const char *diff;
        const char *file; /* NULL when the diff is clean */
    } cases[] = {
        {"", NULL},
        {"+++ b/git/a.md\n+plain prose here\n", NULL},
        {"+++ b/git/a.md\n-ghp_abcdefghijklmnopqrstuvwxyz0123456789\n", NULL},
        {"+++ b/git/a.md\n+ghp_abcdefghijklmnopqrstuvwxyz0123456789\n", "git/a.md"},
        {"+++ b/git/a.md\n+fine\n+++ b/git/b.md\n+use ghp_abcdefghijklmnopqrstuvwxyz0123456789 "
         "now\n",
         "git/b.md"},
        {"+ghp_abcdefghijklmnopqrstuvwxyz0123456789\n", "?"},
        {"+++ b/notes.txt\n+token ghp_abcdefghijklmnopqrstuvwxyz0123456789\n", "notes.txt"},
        {"+++ b/git/a.md\n+curl -d '{\"password\": \"hunter2\"}' x\n", "git/a.md"},

        /* What the sweep already scrubbed, and references, are not secrets. */
        {"+++ b/git/a.md\n+curl --token=<redacted> -u me:<redacted> x\n", NULL},
        {"+++ b/git/a.md\n+export PGPASSWORD=$PGPASSWORD\n", NULL},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct strlist files = STRLIST_INIT;
        CHECK_INT(sync_scan_diff(cases[k].diff, &files), cases[k].file ? 1 : 0);
        if (cases[k].file)
            CHECK_STR(files.v[0], cases[k].file);
        strlist_free(&files);
    }
}

static void test_message_scan(void)
{
    static const struct {
        const char *log;
        const char *where; /* NULL when every message is clean */
    } cases[] = {
        {"", NULL},
        {"\036abc1234\nvade: add git/x\n\n", NULL},
        {"\036abc1234\nfine\n\036def5678\nuse ghp_abcdefghijklmnopqrstuvwxyz0123456789\n",
         "the message of def5678"},
        {"\036abc1234\nsubject\n\nbody GITHUB_TOKEN=abc\nmore\n", "the message of abc1234"},
        {"\036abc1234", NULL},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct strlist where = STRLIST_INIT;
        CHECK_INT(sync_scan_messages(cases[k].log, &where), cases[k].where ? 1 : 0);
        if (cases[k].where)
            CHECK_STR(where.v[0], cases[k].where);
        strlist_free(&where);
    }
}

/* A secret committed by hand, past the sweep, must never reach the remote. */
static void test_secret_gate(void)
{
    struct world w;
    struct sync_result r;
    struct buf err = BUF_INIT, cmd = BUF_INIT;
    world_open(&w);
    CHECK_INT(sync_at(&w.a, &r, &err), 0);
    sync_result_free(&r);

    write_at(kb_of(&w.a), "git/leak.md",
             ENTRY_TEXT("git/leak", "Token ghp_abcdefghijklmnopqrstuvwxyz0123456789 here."));
    shell("git -C '%s' add -A && git -C '%s' commit -qm 'by hand'", kb_of(&w.a), kb_of(&w.a));
    CHECK_INT(sync_at(&w.a, &r, &err), -1);
    CHECK(strstr(buf_str(&err), "outgoing commits add secret-looking text to git/leak.md") != NULL);
    CHECK_INT(r.pushed, 0);
    sync_result_free(&r);

    /* Even after the file is fixed, the history still holds the secret. */
    write_at(kb_of(&w.a), "git/leak.md", ENTRY_TEXT("git/leak", "Fixed."));
    buf_reset(&err);
    CHECK_INT(sync_at(&w.a, &r, &err), -1);
    CHECK(strstr(buf_str(&err), "secret-looking") != NULL);
    sync_result_free(&r);

    buf_printf(&cmd, "git --git-dir='%s' log -p --all | grep -c ghp_ || true", w.remote.ptr);
    char *hits = shell_out(cmd.ptr);
    CHECK_STR(hits, "0\n");
    free(hits);
    buf_free(&cmd);
    buf_free(&err);
    world_close(&w);
}

/* A commit that lands after the scan stays behind: the push sends the commit that was scanned. */
static void test_push_names_scanned_commit(void)
{
    struct world w;
    struct sync_result r;
    struct buf err = BUF_INIT, cmd = BUF_INIT, bin = BUF_INIT, script = BUF_INIT, path = BUF_INIT;
    world_open(&w);

    /* A git that commits a secret the first time sync counts what it will push. */
    char *real = shell_out("command -v git");
    real[strcspn(real, "\n")] = '\0';
    buf_printf(&bin, "%s/bin", w.root);
    buf_printf(&script,
               "#!/bin/sh\n"
               "case \" $* \" in *' rev-list --count '*)\n"
               "  if [ ! -e '%s/raced' ]; then\n"
               "    : > '%s/raced'\n"
               "    echo 'token ghp_abcdefghijklmnopqrstuvwxyz0123456789' > '%s/raced.txt'\n"
               "    '%s' -C '%s' add raced.txt && '%s' -C '%s' commit -qm raced\n"
               "  fi >/dev/null 2>&1 ;;\n"
               "esac\n"
               "exec '%s' \"$@\"\n",
               w.root, w.root, kb_of(&w.a), real, kb_of(&w.a), real, kb_of(&w.a), real);
    write_at(bin.ptr, "git", script.ptr);
    buf_printf(&cmd, "%s/git", bin.ptr);
    CHECK_INT(chmod(cmd.ptr, 0755), 0);
    char *saved = xstrdup(getenv("PATH"));
    buf_printf(&path, "%s:%s", bin.ptr, saved);
    setenv("PATH", path.ptr, 1);

    write_at(kb_of(&w.a), "git/one.md", ENTRY_TEXT("git/one", "First."));
    CHECK_INT(sync_at(&w.a, &r, &err), 0);
    CHECK_STR(buf_str(&err), "");
    CHECK_INT(r.pushed, 1);
    sync_result_free(&r);
    setenv("PATH", saved, 1);

    /* The race happened, the remote holds the commit before it, and no secret. */
    buf_reset(&cmd);
    buf_printf(&cmd, "git -C '%s' log -1 --format=%%s", kb_of(&w.a));
    char *subject = shell_out(cmd.ptr);
    CHECK_STR(subject, "raced\n");
    free(subject);
    buf_reset(&cmd);
    buf_printf(&cmd, "git -C '%s' rev-parse HEAD~1 '@{upstream}' | uniq | wc -l", kb_of(&w.a));
    char *distinct = shell_out(cmd.ptr);
    CHECK(atoi(distinct) == 1);
    free(distinct);
    buf_reset(&cmd);
    buf_printf(&cmd, "git --git-dir='%s' log -p --all | grep -c ghp_ || true", w.remote.ptr);
    char *hits = shell_out(cmd.ptr);
    CHECK_STR(hits, "0\n");
    free(hits);

    /* The next sync scans the raced commit and refuses it. */
    buf_reset(&err);
    CHECK_INT(sync_at(&w.a, &r, &err), -1);
    CHECK(strstr(buf_str(&err), "secret-looking text to raced.txt") != NULL);
    sync_result_free(&r);

    free(real);
    free(saved);
    buf_free(&path);
    buf_free(&script);
    buf_free(&bin);
    buf_free(&cmd);
    buf_free(&err);
    world_close(&w);
}

/* The gate reads every pushed file and every commit message, not only entries. */
static void test_secret_gate_wide(void)
{
    struct world w;
    struct sync_result r;
    struct buf err = BUF_INIT, cmd = BUF_INIT;
    world_open(&w);
    CHECK_INT(sync_at(&w.a, &r, &err), 0);
    sync_result_free(&r);

    write_at(kb_of(&w.a), "notes.txt", "token ghp_abcdefghijklmnopqrstuvwxyz0123456789\n");
    shell("git -C '%s' add -A && git -C '%s' commit -qm 'notes'", kb_of(&w.a), kb_of(&w.a));
    CHECK_INT(sync_at(&w.a, &r, &err), -1);
    CHECK(strstr(buf_str(&err), "secret-looking text to notes.txt") != NULL);
    CHECK_INT(r.pushed, 0);
    sync_result_free(&r);

    shell("git -C '%s' reset -q --hard HEAD~1", kb_of(&w.a));
    write_at(kb_of(&w.a), "notes.txt", "nothing secret\n");
    shell("git -C '%s' add -A && git -C '%s' commit -qm 'key "
          "ghp_abcdefghijklmnopqrstuvwxyz0123456789'",
          kb_of(&w.a), kb_of(&w.a));
    buf_reset(&err);
    CHECK_INT(sync_at(&w.a, &r, &err), -1);
    CHECK(strstr(buf_str(&err), "secret-looking text to the message of ") != NULL);
    sync_result_free(&r);

    buf_printf(&cmd, "git --git-dir='%s' log --all --format=%%B | grep -c ghp_ || true",
               w.remote.ptr);
    char *hits = shell_out(cmd.ptr);
    CHECK_STR(hits, "0\n");
    free(hits);
    buf_free(&cmd);
    buf_free(&err);
    world_close(&w);
}

static void test_refusals(void)
{
    struct sync_result r;
    struct buf err = BUF_INIT;

    /* No repository at all. */
    const char *root = test_home_begin();
    struct machine m;
    machine_open(&m, root, "plain", NULL);
    shell("rm -rf '%s/.git'", kb_of(&m));
    CHECK_INT(sync_at(&m, &r, &err), -1);
    CHECK(strstr(buf_str(&err), "is not a git repository") != NULL);
    sync_result_free(&r);
    machine_close(&m);

    /* Inside a bigger repository, such as a home directory under git. */
    machine_open(&m, root, "nested", NULL);
    shell("rm -rf '%s/.git' && git init -q '%s'", kb_of(&m), m.home.ptr);
    buf_reset(&err);
    CHECK_INT(sync_at(&m, &r, &err), -1);
    CHECK(strstr(buf_str(&err), "is inside the repository at") != NULL);
    sync_result_free(&r);
    machine_close(&m);

    /* A detached HEAD: a rebase is in progress, or someone is looking around. */
    machine_open(&m, root, "detached", NULL);
    write_at(kb_of(&m), "git/one.md", ENTRY_TEXT("git/one", "First."));
    buf_reset(&err);
    CHECK_INT(sync_at(&m, &r, &err), 0);
    sync_result_free(&r);
    shell("git -C '%s' checkout -q --detach", kb_of(&m));
    buf_reset(&err);
    CHECK_INT(sync_at(&m, &r, &err), -1);
    CHECK(strstr(buf_str(&err), "HEAD is detached") != NULL);
    sync_result_free(&r);
    machine_close(&m);

    /* Unresolved conflicts from a merge someone started by hand. */
    machine_open(&m, root, "conflict", NULL);
    write_at(kb_of(&m), "git/one.md", ENTRY_TEXT("git/one", "First."));
    buf_reset(&err);
    CHECK_INT(sync_at(&m, &r, &err), 0);
    sync_result_free(&r);
    shell("cd '%s' && git checkout -qb side && echo side >> git/one.md && git commit -qam side && "
          "git checkout -q - && echo base >> git/one.md && git commit -qam base && "
          "(git merge -q side >/dev/null 2>&1 || true)",
          kb_of(&m));
    buf_reset(&err);
    CHECK_INT(sync_at(&m, &r, &err), -1);
    CHECK(strstr(buf_str(&err), "git/one.md have unresolved conflicts") != NULL);
    sync_result_free(&r);
    machine_close(&m);

    /* Several remotes, none called origin, and no upstream to say which. */
    machine_open(&m, root, "remotes", NULL);
    shell("git -C '%s' remote add one /nowhere/1 && git -C '%s' remote add two /nowhere/2",
          kb_of(&m), kb_of(&m));
    buf_reset(&err);
    CHECK_INT(sync_at(&m, &r, &err), -1);
    CHECK(strstr(buf_str(&err), "several remotes and no origin") != NULL);
    CHECK(r.remote == NULL);
    sync_result_free(&r);
    machine_close(&m);

    /* One remote under another name is used, and an unreachable one is an error. */
    machine_open(&m, root, "gone", NULL);
    shell("git -C '%s' remote add backup '%s/does-not-exist.git'", kb_of(&m), root);
    buf_reset(&err);
    CHECK_INT(sync_at(&m, &r, &err), -1);
    CHECK_STR(r.remote, "backup");
    CHECK(strstr(buf_str(&err), "git ls-remote: ") != NULL);
    sync_result_free(&r);
    machine_close(&m);

    /* No remote is a fine way to live: the commit happens, and nothing else does. */
    machine_open(&m, root, "local", NULL);
    write_at(kb_of(&m), "git/one.md", ENTRY_TEXT("git/one", "First."));
    buf_reset(&err);
    CHECK_INT(sync_at(&m, &r, &err), 0);
    CHECK(r.remote == NULL);
    CHECK_INT(r.sweep.committed, 1);
    sync_result_free(&r);
    machine_close(&m);

    buf_free(&err);
    setenv("VADE_HOME", root, 1);
    test_home_end();
}

void suite_sync(void)
{
    RUN(test_first_push_and_pull);
    RUN(test_index_never_conflicts);
    RUN(test_entry_conflict_restores);
    RUN(test_sweep_rules);
    RUN(test_review_holds_back);
    RUN(test_review_clash_keeps_stash);
    RUN(test_outgoing_scan);
    RUN(test_secret_gate);
    RUN(test_push_names_scanned_commit);
    RUN(test_secret_gate_wide);
    RUN(test_message_scan);
    RUN(test_refusals);
}
