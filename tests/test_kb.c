#include "test.h"

#include "kb.h"

#include <limits.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static const char merge[] = "---\n"
                            "id: git/merge-branch\n"
                            "tools: [git]\n"
                            "aliases: [merge two branches]\n"
                            "signatures: [git:merge, git:merge:--no-ff]\n"
                            "---\n"
                            "## Goal\nMerge.\n";

static const char capture[] = "---\n"
                              "id: tshark/remote-capture\n"
                              "tools: [tshark, ssh]\n"
                              "aliases: []\n"
                              "signatures: [\"tshark::-Y,-r\"]\n"
                              "---\n";

static void test_index_text(void)
{
    struct kb kb;
    struct buf text = BUF_INIT, err = BUF_INIT, warn = BUF_INIT, again = BUF_INIT;
    memset(&kb, 0, sizeof kb);
    static const char index[] =
        KB_INDEX_HEADER "\n"
                        "git/merge-branch\tgit\tmerge two branches|combine\tgit:merge\n"
                        "tshark/remote-capture\ttshark|ssh\t\ttshark::-Y,-r\n";
    CHECK_INT(kb_index_parse(index, &kb, &warn, &err), 0);
    CHECK_STR(buf_str(&warn), "");
    CHECK_INT(kb.n, 2);
    CHECK_STR(kb.ents[0].aliases.v[1], "combine");
    CHECK_INT(kb.ents[1].aliases.n, 0);
    CHECK_STR(kb.ents[1].tools.v[1], "ssh");
    kb_index_text(&kb, &text);
    CHECK_STR(text.ptr, index);
    CHECK(kb_get(&kb, "tshark/remote-capture") == &kb.ents[1]);
    CHECK(kb_get(&kb, "nope/x") == NULL);

    static const char *const bad[] = {"a\tb\tc\n", "a\tb\tc\td\te\n", "\tb\tc\td\n",
                                      KB_INDEX_HEADER "\nx\n"};
    for (size_t k = 0; k < ARRAY_LEN(bad); k++) {
        buf_reset(&err);
        CHECK_INT(kb_index_parse(bad[k], &kb, &warn, &err), -1);
        CHECK(strstr(err.ptr, "expected four tab-separated columns") != NULL);
        CHECK_INT(kb.n, 0);
    }
    CHECK_INT(kb_index_parse("\n\ngit/a\tb\tc\td", &kb, &warn, &err), 0);
    CHECK_INT(kb.n, 1);

    /* An id names a file under the root, so a row that is not an id is skipped. */
    static const char hostile[] = KB_INDEX_HEADER "\n"
                                                  "../../../../etc/passwd\tgit\t\tgit\n"
                                                  "noslash\tgit\t\tgit\n"
                                                  "git/ok\tgit\t\tgit\n";
    CHECK_INT(kb_index_parse(hostile, &kb, &warn, &err), 0);
    CHECK_INT(kb.n, 1);
    CHECK_STR(kb.ents[0].id, "git/ok");
    CHECK_STR(buf_str(&warn), "index.tsv line 2: '../../../../etc/passwd' is not an entry id\n"
                              "index.tsv line 3: 'noslash' is not an entry id\n");
    kb_free(&kb);
    buf_free(&text);
    buf_free(&warn);
    buf_free(&err);
    buf_free(&again);
}

static void test_scan_and_reindex(void)
{
    const char *home = test_home_begin();
    struct buf root = BUF_INIT, warn = BUF_INIT, err = BUF_INIT;
    struct kb kb;
    buf_printf(&root, "%s/kb", home);
    test_file("kb/git/merge-branch.md", merge);
    test_file("kb/tshark/remote-capture.md", capture);
    test_file("kb/README.md", "not an entry\n");
    test_file("kb/git/notes.txt", "ignored\n");
    test_file("kb/git/broken.md", "no frontmatter\n");
    test_file("kb/git/elsewhere.md", "---\nid: git/other\ntools: [git]\nsignatures: [git]\n---\n");
    test_file("kb/git/invalid.md", "---\nid: git/invalid\ntools: [ssh]\nsignatures: [git]\n---\n");
    test_file("kb/.git/x/y.md", merge);
    test_file("kb/stray.md", merge);

    /* No index yet: kb_load scans. */
    CHECK_INT(kb_load(&kb, root.ptr, "global", 0, &err), 0);
    CHECK_INT(kb.n, 2);
    CHECK_STR(kb.ents[0].id, "git/merge-branch");
    CHECK_STR(kb.scope, "global");

    CHECK_INT(kb_reindex(&kb, &warn, &err), 0);
    CHECK(strstr(warn.ptr, "broken.md: an entry starts with a --- line") != NULL);
    CHECK(strstr(warn.ptr, "elsewhere.md: id 'git/other' does not match the file's path") != NULL);
    CHECK(strstr(warn.ptr, "invalid.md: the first tool, 'ssh', must match") != NULL);
    struct buf ipath = BUF_INIT;
    buf_printf(&ipath, "%s/index.tsv", root.ptr);
    char *index = test_slurp(ipath.ptr);
    CHECK_STR(index, KB_INDEX_HEADER
              "\n"
              "git/merge-branch\tgit\tmerge two branches\tgit:merge|git:merge:--no-ff\n"
              "tshark/remote-capture\ttshark|ssh\t\ttshark::-Y,-r\n");
    free(index);
    kb_free(&kb);

    /* With an index, kb_load reads it instead of the files. */
    test_file("kb/index.tsv", KB_INDEX_HEADER "\nonly/this\tonly\t\tonly\n");
    CHECK_INT(kb_load(&kb, root.ptr, "global", 0, &err), 0);
    CHECK_INT(kb.n, 1);
    CHECK_STR(kb.ents[0].id, "only/this");
    kb_free(&kb);

    test_file("kb/index.tsv", "broken line\n");
    buf_reset(&err);
    CHECK_INT(kb_load(&kb, root.ptr, "global", 0, &err), -1);
    CHECK(kb.root == NULL);

    buf_reset(&err);
    CHECK_INT(kb_load(&kb, "/dev/null/kb", "global", 0, &err), -1);
    CHECK(err.len > 0);
    buf_reset(&err);
    memset(&kb, 0, sizeof kb);
    CHECK_INT(kb_scan("/dev/null/kb", &kb, &warn, &err), -1);

    /* An index that cannot be read, as opposed to a missing one. */
    chmod(ipath.ptr, 0);
    if (getuid() != 0) {
        buf_reset(&err);
        CHECK_INT(kb_load(&kb, root.ptr, "global", 0, &err), -1);
        CHECK(strstr(err.ptr, "index.tsv") != NULL);
    }
    chmod(ipath.ptr, 0644);

    buf_free(&ipath);
    buf_free(&root);
    buf_free(&warn);
    buf_free(&err);
    test_home_end();
}

static void test_read_write(void)
{
    const char *home = test_home_begin();
    struct kb kb;
    struct entry e, back;
    struct buf err = BUF_INIT, path = BUF_INIT;
    memset(&kb, 0, sizeof kb);
    buf_printf(&path, "%s/kb", home);
    kb.root = buf_detach(&path);
    kb.scope = xstrdup("global");

    CHECK_INT(entry_parse(merge, &e, &err), 0);
    CHECK_INT(kb_write_entry(&kb, &e, &err), 0);
    CHECK_INT(kb_read_entry(&kb, "git/merge-branch", &back, &err), 0);
    CHECK_STR(back.id, "git/merge-branch");
    entry_free(&back);

    CHECK_INT(kb_read_entry(&kb, "git/missing", &back, &err), -1);
    CHECK(strstr(err.ptr, "git/missing.md") != NULL);
    buf_reset(&err);
    test_file("kb/git/bad.md", "nope\n");
    CHECK_INT(kb_read_entry(&kb, "git/bad", &back, &err), -1);
    CHECK(strstr(err.ptr, "an entry starts with") != NULL);

    /* No write makes a file that reads would refuse. */
    buf_reset(&err);
    struct entry big;
    struct buf text = BUF_INIT;
    buf_puts(&text, merge);
    for (size_t n = 0; n < ENTRY_MAX_SIZE / 64 + 1; n++)
        buf_puts(&text, "Another line of prose, long enough to fill the entry up quickly.\n");
    CHECK_INT(entry_parse(text.ptr, &big, &err), 0);
    free(big.id);
    big.id = xstrdup("git/huge");
    CHECK_INT(kb_write_entry(&kb, &big, &err), -1);
    CHECK(strstr(err.ptr, "git/huge would be ") && strstr(err.ptr, "-byte limit for an entry"));
    CHECK(access("kb/git/huge.md", F_OK) != 0);
    entry_free(&big);
    buf_free(&text);

    /* A file where the tool directory should be. */
    buf_reset(&err);
    test_file("kb/blocker", "x");
    free(e.id);
    e.id = xstrdup("blocker/x");
    CHECK_INT(kb_write_entry(&kb, &e, &err), -1);
    CHECK(strstr(err.ptr, "write") != NULL);
    entry_free(&e);

    /* An index that cannot be written. */
    buf_reset(&err);
    struct buf warn = BUF_INIT;
    test_file("kb/index.tsv/x", "");
    CHECK_INT(kb_reindex(&kb, &warn, &err), -1);
    CHECK(strstr(err.ptr, "index.tsv") != NULL);
    buf_free(&warn);
    kb_free(&kb);
    buf_free(&err);
    test_home_end();
}

static void test_find_project(void)
{
    const char *home = test_home_begin();
    struct buf root = BUF_INIT, name = BUF_INIT, dir = BUF_INIT;
    test_file("work/app/.vade/kb/index.tsv", KB_INDEX_HEADER "\n");
    test_file("work/app/src/deep/x", "");
    buf_printf(&dir, "%s/work/app/src/deep", home);
    CHECK_INT(kb_find_project(dir.ptr, &root, &name), 1);
    CHECK(strstr(root.ptr, "/work/app/.vade/kb") != NULL);
    CHECK_STR(name.ptr, "app");

    buf_reset(&root);
    buf_reset(&name);
    buf_reset(&dir);
    buf_printf(&dir, "%s/work", home);
    CHECK_INT(kb_find_project(dir.ptr, &root, &name), 0);

    /* The global base, $VADE_HOME/kb, is never a project. */
    test_file("proj/.vade/kb/index.tsv", "");
    buf_reset(&dir);
    buf_printf(&dir, "%s/proj/.vade", home);
    setenv("VADE_HOME", dir.ptr, 1);
    buf_reset(&dir);
    buf_printf(&dir, "%s/proj", home);
    CHECK_INT(kb_find_project(dir.ptr, &root, &name), 0);
    setenv("VADE_HOME", home, 1);

    /* Nor is the default one in $HOME/.vade, with VADE_HOME pointed elsewhere. */
    char *saved = getenv("HOME") ? xstrdup(getenv("HOME")) : NULL;
    buf_reset(&dir);
    buf_printf(&dir, "%s/proj", home);
    setenv("HOME", dir.ptr, 1);
    buf_reset(&dir);
    buf_printf(&dir, "%s/proj/sub", home);
    CHECK_INT(mkdir_p(dir.ptr, 0755), 0);
    CHECK_INT(kb_find_project(dir.ptr, &root, &name), 0);
    if (saved)
        setenv("HOME", saved, 1);
    free(saved);

    CHECK_INT(kb_find_project("/", &root, &name), 0);
    CHECK_INT(kb_find_project("relative", &root, &name), 0);
    buf_free(&root);
    buf_free(&name);
    buf_free(&dir);
    test_home_end();
}

static void test_find_shelf(void)
{
    const char *home = test_home_begin();
    struct buf root = BUF_INIT, name = BUF_INIT, err = BUF_INIT;

    /* Outside any git work tree, there is no shelf. */
    CHECK_INT(kb_find_shelf(home, &root, &name, &err), 0);
    CHECK_STR(buf_str(&root), "");

    /* Inside one, the shelf lives under $VADE_HOME/shelf, named for the repository, and the
       directory is there so a later kb_load never fails on it. */
    struct buf repo = BUF_INIT, sub = BUF_INIT;
    buf_printf(&repo, "%s/work/app", home);
    CHECK_INT(mkdir_p(repo.ptr, 0755), 0);
    CHECK_INT(kb_git_init(repo.ptr, &err), 0);
    CHECK_INT(kb_find_shelf(repo.ptr, &root, &name, &err), 1);
    CHECK(strstr(root.ptr, "/shelf/") != NULL);
    CHECK_STR(name.ptr, "app");
    CHECK(access(root.ptr, F_OK) != 0);

    /* The global base's own repository is no project. */
    struct buf global = BUF_INIT, groot = BUF_INIT, gname = BUF_INIT;
    buf_printf(&global, "%s/kb", home);
    CHECK_INT(mkdir_p(global.ptr, 0755), 0);
    CHECK_INT(kb_git_init(global.ptr, &err), 0);
    CHECK_INT(kb_find_shelf(global.ptr, &groot, &gname, &err), 0);
    CHECK_STR(buf_str(&groot), "");
    buf_free(&global);
    buf_free(&groot);
    buf_free(&gname);

    /* A subdirectory of the same repository shares its shelf. */
    struct buf root2 = BUF_INIT, name2 = BUF_INIT;
    buf_printf(&sub, "%s/src/deep", repo.ptr);
    CHECK_INT(mkdir_p(sub.ptr, 0755), 0);
    CHECK_INT(kb_find_shelf(sub.ptr, &root2, &name2, &err), 1);
    CHECK_STR(root2.ptr, root.ptr);

    /* A second, unrelated repository gets a different shelf. */
    struct buf other = BUF_INIT, root3 = BUF_INIT, name3 = BUF_INIT;
    buf_printf(&other, "%s/work/other", home);
    CHECK_INT(mkdir_p(other.ptr, 0755), 0);
    CHECK_INT(kb_git_init(other.ptr, &err), 0);
    CHECK_INT(kb_find_shelf(other.ptr, &root3, &name3, &err), 1);
    CHECK(strcmp(root3.ptr, root.ptr) != 0);
    CHECK_STR(name3.ptr, "other");

    /* The remote names the shelf, not the path, so two checkouts of it share one, whether
       they spell it for ssh or for https, and no credential reaches the path. */
    struct buf checkout_a = BUF_INIT, checkout_b = BUF_INIT;
    buf_printf(&checkout_a, "%s/checkout-a", home);
    buf_printf(&checkout_b, "%s/checkout-b", home);
    CHECK_INT(mkdir_p(checkout_a.ptr, 0755), 0);
    CHECK_INT(mkdir_p(checkout_b.ptr, 0755), 0);
    CHECK_INT(kb_git_init(checkout_a.ptr, &err), 0);
    CHECK_INT(kb_git_init(checkout_b.ptr, &err), 0);
    static const char *const https_origin[] = {
        "remote", "add", "origin", "https://user:s3cr3t@example.test/org/shared.git/", NULL};
    static const char *const ssh_origin[] = {"remote", "add", "origin",
                                             "git@example.test:org/shared.git", NULL};
    int status;
    CHECK_INT(kb_git_run(checkout_a.ptr, https_origin, 0, NULL, &status, &err), 0);
    CHECK_INT(status, 0);
    CHECK_INT(kb_git_run(checkout_b.ptr, ssh_origin, 0, NULL, &status, &err), 0);
    CHECK_INT(status, 0);
    struct buf root4 = BUF_INIT, name4 = BUF_INIT, root5 = BUF_INIT, name5 = BUF_INIT;
    CHECK_INT(kb_find_shelf(checkout_a.ptr, &root4, &name4, &err), 1);
    CHECK_INT(kb_find_shelf(checkout_b.ptr, &root5, &name5, &err), 1);
    CHECK_STR(root4.ptr, root5.ptr);
    CHECK(strcmp(root4.ptr, root.ptr) != 0);
    CHECK(strstr(root4.ptr, "/shelf/example.test_org_shared/kb") != NULL);
    CHECK(strstr(root4.ptr, "s3cr3t") == NULL);

    /* No home to build a shelf under. */
    setenv("VADE_HOME", "", 1);
    char *h = getenv("HOME") ? xstrdup(getenv("HOME")) : NULL;
    unsetenv("HOME");
    buf_reset(&root);
    buf_reset(&name);
    buf_reset(&err);
    CHECK_INT(kb_find_shelf(repo.ptr, &root, &name, &err), -1);
    CHECK(err.len > 0);
    if (h)
        setenv("HOME", h, 1);
    free(h);
    setenv("VADE_HOME", home, 1);

    buf_free(&root);
    buf_free(&name);
    buf_free(&err);
    buf_free(&repo);
    buf_free(&sub);
    buf_free(&root2);
    buf_free(&name2);
    buf_free(&other);
    buf_free(&root3);
    buf_free(&name3);
    buf_free(&checkout_a);
    buf_free(&checkout_b);
    buf_free(&root4);
    buf_free(&name4);
    buf_free(&root5);
    buf_free(&name5);
    test_home_end();
}

static void test_kbset(void)
{
    const char *home = test_home_begin();
    struct kbset s;
    struct view v;
    struct buf err = BUF_INIT, cwd = BUF_INIT;

    CHECK_INT(kbset_open(&s, home, &err), 0);
    CHECK(!s.has_global && !s.has_project);
    kbset_free(&s);

    /* Before vade init, a git repository has no shelf either. */
    struct buf repo = BUF_INIT;
    buf_printf(&repo, "%s/repo", home);
    CHECK_INT(mkdir_p(repo.ptr, 0755), 0);
    CHECK_INT(kb_git_init(repo.ptr, &err), 0);
    CHECK_INT(kbset_open(&s, repo.ptr, &err), 0);
    CHECK(!s.has_global && !s.has_project);
    kbset_free(&s);

    test_file("kb/index.tsv", KB_INDEX_HEADER "\n"
                                              "git/merge-branch\tgit\tglobal alias\tgit:merge\n"
                                              "git/rebase\tgit\t\tgit:rebase\n");

    /* After it, a repository with no .vade/kb has its shelf as the project base, empty and
       still absent from disk until something is written there. */
    CHECK_INT(kbset_open(&s, repo.ptr, &err), 0);
    CHECK(s.has_global && s.has_project);
    CHECK_STR(s.project.scope, "repo");
    CHECK_INT(s.project.n, 0);
    CHECK(access(s.project.root, F_OK) != 0);
    CHECK_INT(kb_reload(&s.project, &err), 0);
    kbset_free(&s);
    buf_free(&repo);
    test_file("app/.vade/kb/index.tsv",
              KB_INDEX_HEADER "\n"
                              "git/merge-branch\tgit\tproject alias\tgit:merge\n"
                              "make/deploy\tmake\t\tmake:deploy\n");
    buf_printf(&cwd, "%s/app", home);
    CHECK_INT(kbset_open(&s, cwd.ptr, &err), 0);
    CHECK(s.has_global && s.has_project);
    CHECK_STR(s.project.scope, "app");
    kbset_view(&s, &v);
    CHECK_INT(v.n, 3);
    CHECK_STR(v.v[0].e->aliases.v[0], "project alias");
    CHECK(v.v[0].kb == &s.project);
    CHECK_STR(v.v[2].e->id, "git/rebase");
    CHECK(v.v[2].kb == &s.global);
    view_free(&v);

    /* Narrowing by tool keeps the order and the shadowing; a lookup by id sees the same. */
    struct view all;
    kbset_view(&s, &all);
    view_involving(&all, "make", &v);
    CHECK_INT(v.n, 1);
    CHECK_STR(v.v[0].e->id, "make/deploy");
    view_free(&v);
    view_involving(&all, NULL, &v);
    CHECK_INT(v.n, 3);
    view_free(&v);
    view_involving(&all, "jq", &v);
    CHECK_INT(v.n, 0);
    view_free(&v);
    CHECK(view_get(&all, "git/merge-branch")->kb == &s.project);
    CHECK(view_get(&all, "git/nope") == NULL);

    /* A view keeps its own copies, so a reload underneath it leaves every item readable. */
    const struct view_item *it = view_get(&all, "git/rebase");
    CHECK_INT(kb_reload(&s.global, &err), 0);
    CHECK_INT(kb_reload(&s.project, &err), 0);
    CHECK_STR(it->e->id, "git/rebase");
    CHECK_STR(it->e->signatures.v[0], "git:rebase");
    CHECK(it->kb == &s.global);
    view_free(&all);
    kbset_free(&s);

    test_file("app/.vade/kb/index.tsv", "broken\n");
    CHECK_INT(kbset_open(&s, cwd.ptr, &err), -1);
    CHECK(!s.has_global);

    setenv("VADE_HOME", "", 1);
    char *h = getenv("HOME") ? xstrdup(getenv("HOME")) : NULL;
    unsetenv("HOME");
    buf_reset(&err);
    CHECK_INT(kbset_open(&s, NULL, &err), -1);
    if (h)
        setenv("HOME", h, 1);
    free(h);
    setenv("VADE_HOME", home, 1);
    buf_free(&err);
    buf_free(&cwd);
    test_home_end();
}

static void test_git(void)
{
    const char *home = test_home_begin();
    struct kb kb;
    struct buf err = BUF_INIT, root = BUF_INIT, warn = BUF_INIT;
    int committed;
    memset(&kb, 0, sizeof kb);
    buf_printf(&root, "%s/kb", home);

    /* Not a repository: nothing to commit, and no error. */
    test_file("kb/git/merge-branch.md", merge);
    kb.root = xstrdup(root.ptr);
    kb.scope = xstrdup("global");
    const char *paths[] = {"git/merge-branch.md", "index.tsv"};
    CHECK_INT(kb_reindex(&kb, &warn, &err), 0);
    CHECK_INT(kb_commit(&kb, paths, 2, "msg", &committed, &err), 0);
    CHECK_INT(committed, 0);

    CHECK_INT(kb_git_init(root.ptr, &err), 0);
    CHECK_INT(kb_commit(&kb, paths, 2, "vade: add git/merge-branch", &committed, &err), 0);
    CHECK_INT(committed, 1);
    CHECK_INT(kb_commit(&kb, paths, 2, "again", &committed, &err), 0);
    CHECK_INT(committed, 0);

    const char *missing[] = {"nope.md"};
    CHECK_INT(kb_commit(&kb, missing, 1, "m", &committed, &err), -1);
    CHECK(strstr(err.ptr, "git add") != NULL);

    /* A clone of that repository has the entry and its history. */
    buf_reset(&err);
    struct buf clone = BUF_INIT;
    buf_printf(&clone, "%s/clone", home);
    CHECK_INT(kb_git_clone(root.ptr, clone.ptr, &err), 0);
    buf_puts(&clone, "/git/merge-branch.md");
    CHECK(access(clone.ptr, F_OK) == 0);
    CHECK_INT(kb_git_clone("/dev/null/nothing", clone.ptr, &err), -1);
    CHECK(strstr(err.ptr, "git clone") != NULL);
    buf_reset(&err);
    CHECK_INT(kb_git_init("/dev/null/x", &err), -1);

    /* git that cannot be found. */
    char *path = xstrdup(getenv("PATH"));
    setenv("PATH", "/dev/null", 1);
    buf_reset(&err);
    CHECK_INT(kb_git_init(root.ptr, &err), -1);
    CHECK_STR(err.ptr, "git is not installed");

    /* A commit with no git to run is an error, not a tree with nothing to commit. */
    buf_reset(&err);
    committed = 1;
    CHECK_INT(kb_commit(&kb, paths, 2, "m", &committed, &err), -1);
    CHECK_INT(committed, 0);
    CHECK_STR(err.ptr, "git is not installed");
    setenv("PATH", path, 1);
    free(path);

    int fd, fd2;
    CHECK_INT(kb_lock(&fd, &err), 0);
    CHECK(fd >= 0);
    kb_unlock(fd);
    CHECK_INT(kb_lock(&fd2, &err), 0);
    kb_unlock(fd2);
    kb_unlock(-1);
    setenv("VADE_HOME", "/dev/null/vade", 1);
    buf_reset(&err);
    CHECK_INT(kb_lock(&fd, &err), -1);
    setenv("VADE_HOME", home, 1);

    kb_free(&kb);
    buf_free(&clone);
    buf_free(&err);
    buf_free(&root);
    buf_free(&warn);
    test_home_end();
}

/* When each entry entered the base, and the order that follows from it. */
static void test_newest(void)
{
    const char *home = test_home_begin();
    struct kbset s;
    struct view v;
    struct buf err = BUF_INIT, root = BUF_INIT;
    long long added[2];
    int committed;
    buf_printf(&root, "%s/kb", home);
    test_file("kb/git/merge-branch.md", merge);
    test_file("kb/tshark/remote-capture.md", capture);
    memset(&s, 0, sizeof s);
    s.has_global = 1;
    CHECK_INT(kb_load(&s.global, root.ptr, "global", 0, &err), 0);
    kbset_view(&s, &v);
    CHECK_INT(v.n, 2);

    /* Outside a repository every entry is as new as its file. */
    added[0] = added[1] = 0;
    CHECK_INT(view_newest(&v, &s, added, &err), 0);
    CHECK(added[0] > 0 && added[1] > 0);
    view_free(&v);

    /* The commit that adds a file dates its entry, and the newest comes first. */
    const char *first[] = {"git/merge-branch.md"};
    const char *second[] = {"tshark/remote-capture.md"};
    CHECK_INT(kb_git_init(root.ptr, &err), 0);
    setenv("GIT_COMMITTER_DATE", "2026-11-01T09:00:00Z", 1);
    CHECK_INT(kb_commit(&s.global, first, 1, "vade: add git/merge-branch", &committed, &err), 0);
    setenv("GIT_COMMITTER_DATE", "2026-11-05T14:30:00Z", 1);
    CHECK_INT(kb_commit(&s.global, second, 1, "vade: add tshark/remote-capture", &committed, &err),
              0);
    kbset_view(&s, &v);
    CHECK_INT(view_newest(&v, &s, added, &err), 0);
    CHECK_STR(v.v[0].e->id, "tshark/remote-capture");
    CHECK_INT(added[0], 1793889000000LL);
    CHECK_STR(v.v[1].e->id, "git/merge-branch");
    CHECK_INT(added[1], 1793523600000LL);
    view_free(&v);

    /* A later commit that changes an entry leaves it where it entered. */
    test_file("kb/git/merge-branch.md",
              "---\nid: git/merge-branch\ntools: [git]\n---\n## Goal\nG.\n");
    setenv("GIT_COMMITTER_DATE", "2026-11-07T11:15:00Z", 1);
    CHECK_INT(kb_commit(&s.global, first, 1, "vade: edit git/merge-branch", &committed, &err), 0);
    CHECK_INT(committed, 1);
    unsetenv("GIT_COMMITTER_DATE");
    kbset_view(&s, &v);
    CHECK_INT(view_newest(&v, &s, added, &err), 0);
    CHECK_STR(v.v[1].e->id, "git/merge-branch");
    CHECK_INT(added[1], 1793523600000LL);

    /* git that cannot be found is an error, not a base with no history. */
    char *path = xstrdup(getenv("PATH"));
    setenv("PATH", "/dev/null", 1);
    buf_reset(&err);
    CHECK_INT(view_newest(&v, &s, added, &err), -1);
    CHECK_STR(err.ptr, "git is not installed");
    setenv("PATH", path, 1);
    free(path);

    view_free(&v);
    kbset_free(&s);
    buf_free(&err);
    buf_free(&root);
    test_home_end();
}

/* Where the global base lives, which repository holds a base, and what vade commits there. */
static void test_placement(void)
{
    const char *home = test_home_begin();
    struct buf root = BUF_INIT, vault = BUF_INIT, err = BUF_INIT, top = BUF_INIT, warn = BUF_INIT;
    char real[PATH_MAX];
    enum kb_repo where;
    int committed;

    /* By default the global base is $VADE_HOME/kb; config.toml's kb moves it. */
    CHECK_INT(kb_global_root(&root, &err), 0);
    buf_printf(&vault, "%s/kb", home);
    CHECK_STR(root.ptr, vault.ptr);
    char *saved = getenv("HOME") ? xstrdup(getenv("HOME")) : NULL;
    setenv("HOME", home, 1);
    test_file("config.toml", "kb = \"~/vault/vade/\"\n");
    buf_reset(&root);
    buf_reset(&vault);
    CHECK_INT(kb_global_root(&root, &err), 0);
    buf_printf(&vault, "%s/vault", home);
    CHECK(strncmp(root.ptr, vault.ptr, vault.len) == 0 &&
          strcmp(root.ptr + vault.len, "/vade") == 0);

    /* A config.toml that does not say where the base is leaves it unknown. */
    struct buf bad = BUF_INIT;
    test_file("config.toml", "kb = \"vault/vade\"\n");
    CHECK_INT(kb_global_root(&bad, &err), -1);
    CHECK_STR(err.ptr, "kb must be an absolute path: vault/vade");
    test_file("config.toml", "kb = 1\n");
    buf_reset(&err);
    CHECK_INT(kb_global_root(&bad, &err), -1);
    CHECK(strstr(err.ptr, "kb must be a string") != NULL);
    buf_free(&bad);
    test_file("config.toml", "kb = \"~/vault/vade\"\n");

    /* A base outside git, then inside a vault's repository, which is no base's own. */
    test_file("vault/vade/git/merge-branch.md", merge);
    test_file("vault/notes/today.md", "# Today\n");
    struct kb kb;
    memset(&kb, 0, sizeof kb);
    kb.root = xstrdup(root.ptr);
    kb.scope = xstrdup("global");
    buf_reset(&err);
    CHECK_INT(kb_repo(kb.root, &where, &top, &err), 0);
    CHECK_INT(where, KB_REPO_NONE);
    CHECK_INT(kb_git_init(vault.ptr, &err), 0);
    CHECK_INT(kb_repo(kb.root, &where, &top, &err), 0);
    CHECK_INT(where, KB_REPO_OUTER);
    CHECK(realpath(vault.ptr, real) != NULL);
    CHECK_STR(top.ptr, real);
    CHECK_INT(kb_repo(vault.ptr, &where, NULL, &err), 0);
    CHECK_INT(where, KB_REPO_OWN);

    /* vade writes and indexes the global base there, and commits nothing to the vault. */
    const char *paths[] = {"git/merge-branch.md", "index.tsv"};
    static const char *const commits[] = {"rev-list", "--all", "--count", NULL};
    struct buf out = BUF_INIT;
    int status;
    CHECK_INT(kb_reindex(&kb, &warn, &err), 0);
    committed = 1;
    CHECK_INT(kb_commit(&kb, paths, 2, "vade: add git/merge-branch", &committed, &err), 0);
    CHECK_INT(committed, 0);
    CHECK_INT(kb_git_run(vault.ptr, commits, 0, &out, &status, &err), 0);
    CHECK_STR(out.ptr, "0\n");

    /* Inside the base there is no project. Elsewhere in the vault there is, on a shelf that
       stays one when it reloads. */
    struct buf dir = BUF_INIT, shelf = BUF_INIT, name = BUF_INIT;
    buf_printf(&dir, "%s/git", root.ptr);
    CHECK_INT(kb_find_shelf(dir.ptr, &shelf, &name, &err), 0);
    buf_reset(&dir);
    buf_printf(&dir, "%s/notes", vault.ptr);
    CHECK_INT(kb_find_shelf(dir.ptr, &shelf, &name, &err), 1);
    CHECK_STR(name.ptr, "vault");
    struct kbset s;
    CHECK_INT(kbset_open(&s, dir.ptr, &err), 0);
    CHECK(s.has_global && s.has_project);
    CHECK_INT(s.project.shelf, 1);
    CHECK_INT(s.global.shelf, 0);
    CHECK_INT(kb_reload(&s.project, &err), 0);
    CHECK_INT(s.project.shelf, 1);
    kbset_free(&s);

    /* A project base belongs to the repository that holds it, so vade commits it there. */
    struct kb project;
    memset(&project, 0, sizeof project);
    test_file("vault/.vade/kb/git/merge-branch.md", merge);
    buf_reset(&dir);
    buf_printf(&dir, "%s/.vade/kb", vault.ptr);
    project.root = xstrdup(dir.ptr);
    project.scope = xstrdup("vault");
    project.project = 1;
    CHECK_INT(kb_reindex(&project, &warn, &err), 0);
    CHECK_INT(kb_commit(&project, paths, 2, "vade: add git/merge-branch", &committed, &err), 0);
    CHECK_INT(committed, 1);

    /* A shelf never is, though a dotfiles repository may hold $VADE_HOME. */
    test_file("vault/.vade/kb/git/merge-branch.md",
              "---\nid: git/merge-branch\ntools: [git]\n---\n## Goal\nG.\n");
    project.shelf = 1;
    committed = 1;
    CHECK_INT(kb_commit(&project, paths, 2, "vade: edit git/merge-branch", &committed, &err), 0);
    CHECK_INT(committed, 0);

    if (saved)
        setenv("HOME", saved, 1);
    free(saved);
    kb_free(&kb);
    kb_free(&project);
    buf_free(&root);
    buf_free(&vault);
    buf_free(&err);
    buf_free(&top);
    buf_free(&warn);
    buf_free(&out);
    buf_free(&dir);
    buf_free(&shelf);
    buf_free(&name);
    test_home_end();
}

static void test_reload(void)
{
    const char *home = test_home_begin();
    struct kb kb;
    struct buf err = BUF_INIT, root = BUF_INIT;
    test_file("kb/index.tsv", KB_INDEX_HEADER "\n");
    buf_printf(&root, "%s/kb", home);
    CHECK_INT(kb_load(&kb, root.ptr, "global", 0, &err), 0);
    CHECK_INT(kb.n, 0);

    test_file("kb/index.tsv", KB_INDEX_HEADER "\ngit/x\tgit\t\tgit:x\n");
    CHECK_INT(kb_reload(&kb, &err), 0);
    CHECK_INT(kb.n, 1);
    CHECK_STR(kb.root, root.ptr);
    CHECK_STR(kb.scope, "global");

    /* An index that does not parse leaves what was loaded. */
    test_file("kb/index.tsv", KB_INDEX_HEADER "\nonly one column\n");
    CHECK_INT(kb_reload(&kb, &err), -1);
    CHECK_INT(kb.n, 1);
    CHECK_STR(kb.ents[0].id, "git/x");

    kb_free(&kb);
    buf_free(&err);
    buf_free(&root);
    test_home_end();
}

void suite_kb(void)
{
    RUN(test_index_text);
    RUN(test_scan_and_reindex);
    RUN(test_read_write);
    RUN(test_find_project);
    RUN(test_find_shelf);
    RUN(test_kbset);
    RUN(test_git);
    RUN(test_newest);
    RUN(test_placement);
    RUN(test_reload);
}
