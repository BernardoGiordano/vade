#include "test.h"

#include "lookup.h"

#include <stdlib.h>

static void test_words(void)
{
    static const char *const cases[][2] = {
        {"How do I merge two branches?", "merge two branch"},
        {"Capturing packets on remote hosts", "captur packet remote host"},
        {"the a an", ""},
        {"libraries boxes wishes classes", "library box wish class"},
        {"merged pass", "merg pass"},
        {"git-rebase --onto", "git rebase onto"},
        {"files files", "file"},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct strlist w = STRLIST_INIT;
        struct buf got = BUF_INIT;
        lookup_words(cases[k][0], &w);
        for (size_t m = 0; m < w.n; m++)
            buf_printf(&got, "%s%s", m ? " " : "", w.v[m]);
        CHECK_STR(buf_str(&got), cases[k][1]);
        strlist_free(&w);
        buf_free(&got);
    }

    static const struct {
        const char *a, *b;
        int match;
    } m[] = {
        {"merg", "merge", 1}, {"branch", "branch", 1}, {"git", "gitk", 0},
        {"log", "logs", 0},   {"capt", "captur", 1},   {"rebase", "reset", 0},
    };
    for (size_t k = 0; k < ARRAY_LEN(m); k++)
        if (lookup_word_match(m[k].a, m[k].b) != m[k].match)
            test_fail(__FILE__, __LINE__, "lookup_word_match(%s, %s) != %d", m[k].a, m[k].b,
                      m[k].match);
}

static const char merge[] = "---\n"
                            "id: git/merge-branch\n"
                            "tools: [git]\n"
                            "aliases: [merge two branches, combine branches]\n"
                            "signatures: [git:merge, git:merge:--no-ff]\n"
                            "---\n"
                            "## Goal\nBring main into a feature branch without losing its shape.\n"
                            "## Commands\n```sh\ngit merge --no-ff main\n```\n";
static const char rebase[] = "---\n"
                             "id: git/rebase-onto\n"
                             "tools: [git]\n"
                             "aliases: [move a branch]\n"
                             "signatures: [git:rebase:--onto]\n"
                             "---\n"
                             "## Goal\nReplay a feature branch onto another base.\n";
static const char capture[] = "---\n"
                              "id: tshark/remote-capture\n"
                              "tools: [tshark, ssh]\n"
                              "aliases: [capture on a remote host]\n"
                              "signatures: [\"tshark::-Y,-r\", tshark:]\n"
                              "---\n"
                              "## Goal\nCapture packets on a server and read them locally.\n";

struct fixture {
    struct kbset kbs;
    struct view v;
};

struct lookup_case {
    const char *query;
    enum tier tier;
    const char *ids; /* hit ids, '*' after exact hits */
    int several;
    int learn;
    const char *near;
};

static void fixture_open(struct fixture *f)
{
    const char *home = test_home_begin();
    struct buf err = BUF_INIT;
    test_file("kb/git/merge-branch.md", merge);
    test_file("kb/git/rebase-onto.md", rebase);
    test_file("kb/tshark/remote-capture.md", capture);
    CHECK_INT(kbset_open(&f->kbs, home, &err), 0);
    kbset_view(&f->kbs, &f->v);
    buf_free(&err);
}

static void fixture_close(struct fixture *f)
{
    view_free(&f->v);
    kbset_free(&f->kbs);
    test_home_end();
}

static void test_sig(void)
{
    struct fixture f;
    fixture_open(&f);
    CHECK_INT(f.v.n, 2); /* the capture entry's "tshark:" is malformed, so it is skipped */
    CHECK_STR(lookup_sig(&f.v, "git:merge:--no-ff")->e->id, "git/merge-branch");
    CHECK(lookup_sig(&f.v, "git:merge:--squash") == NULL);
    CHECK_STR(lookup_coarse(&f.v, "git:merge")->e->id, "git/merge-branch");
    CHECK_STR(lookup_coarse(&f.v, "git:rebase")->e->id, "git/rebase-onto");
    CHECK(lookup_coarse(&f.v, "git:status") == NULL);
    fixture_close(&f);
}

static void check_cases(const struct fixture *f, const struct lookup_case *cases, size_t n)
{
    for (size_t k = 0; k < n; k++) {
        struct lookup l;
        struct buf ids = BUF_INIT;
        lookup_query(&f->v, cases[k].query, &l);
        for (size_t m = 0; m < l.n; m++)
            buf_printf(&ids, "%s%s%s", m ? " " : "", l.v[m].item.e->id, l.v[m].exact ? "*" : "");
        if ((int)l.tier != (int)cases[k].tier || strcmp(buf_str(&ids), cases[k].ids) != 0 ||
            l.several != cases[k].several || l.learn != cases[k].learn ||
            strcmp(l.near ? l.near : "", cases[k].near) != 0)
            test_fail(__FILE__, __LINE__, "'%s': tier %d [%s] several %d learn %d near '%s'",
                      cases[k].query, (int)l.tier, buf_str(&ids), l.several, l.learn,
                      l.near ? l.near : "");
        lookup_free(&l);
        buf_free(&ids);
    }
}

static void test_tiers(void)
{
    static const struct lookup_case cases[] = {
        {"git merge --no-ff topic", TIER_SIG, "git/merge-branch*", 0, 0, ""},
        {"git merge --squash topic", TIER_SIG, "git/merge-branch", 0, 0, "git:merge"},
        {"  git:rebase:--onto ", TIER_SIG, "git/rebase-onto*", 0, 0, ""},
        {"git/rebase-onto", TIER_SIG, "git/rebase-onto*", 0, 0, ""},
        {"git rebase -i && git merge x", TIER_SIG, "git/merge-branch*", 0, 0, ""},
        {"git rebase -i && git merge --squash x", TIER_SIG, "git/rebase-onto git/merge-branch", 0,
         0, "git:rebase, git:merge"},
        {"cd /x && echo hi", TIER_NONE, "", 0, 0, ""},
        {"combine branches", TIER_ALIAS, "git/merge-branch", 0, 0, ""},
        {"how do I combine branches safely", TIER_ALIAS, "git/merge-branch", 0, 0, ""},
        {"rebase onto", TIER_ALIAS, "git/rebase-onto", 0, 0, ""},
        {"feature branch shape", TIER_TEXT, "git/merge-branch", 0, 1, ""},
        {"feature branch", TIER_TEXT, "git/merge-branch git/rebase-onto", 1, 0, ""},
        {"replaying commits", TIER_TEXT, "git/rebase-onto", 0, 0, ""},
        {"frobnicate widgets", TIER_NONE, "", 0, 0, ""},

        /* A fence's language is no word of the entry. */
        {"widgets sh", TIER_NONE, "", 0, 0, ""},
        {"the", TIER_NONE, "", 0, 0, ""},
    };
    struct fixture f;
    fixture_open(&f);
    check_cases(&f, cases, ARRAY_LEN(cases));
    fixture_close(&f);
}

/* Each of these reached the wrong entry, or the right one without saying how, before. */
static void test_query_kinds(void)
{
    static const struct {
        const char *path, *text;
    } entries[] = {
        {"kb/find/large-files.md", "---\nid: find/large-files\ntools: [find]\n"
                                   "aliases: [find big files]\n"
                                   "signatures: [\"find::-size,-type\"]\n---\n"
                                   "## Goal\nList files above a size in a directory.\n"},
        {"kb/find/delete-empty-dirs.md", "---\nid: find/delete-empty-dirs\ntools: [find]\n"
                                         "aliases: [remove hollow folders]\n"
                                         "signatures: [\"find::-delete,-empty,-type\"]\n---\n"
                                         "## Goal\nDelete empty directories under a path.\n"},
        {"kb/tar/create-archive.md", "---\nid: tar/create-archive\ntools: [tar]\n"
                                     "signatures: [\"tar::-c,-f,-z\"]\n---\n"
                                     "## Goal\nPack a directory.\n"},
        {"kb/tar/list-gzip-archive.md", "---\nid: tar/list-gzip-archive\ntools: [tar]\n"
                                        "signatures: [\"tar::-f,-t,-z\"]\n---\n"
                                        "## Goal\nList a gzip archive without extracting it.\n"},
        {"kb/git/merge-branch.md", "---\nid: git/merge-branch\ntools: [git]\n"
                                   "aliases: [branch, merge two branches]\n"
                                   "signatures: [git:merge]\n---\n"
                                   "## Goal\nMerge one branch into another.\n"},
        {"kb/git/rename-branch.md", "---\nid: git/rename-branch\ntools: [git]\n"
                                    "aliases: [rename a branch]\n"
                                    "signatures: [\"git:branch:-m\"]\n---\n"
                                    "## Goal\nGive a branch a new name.\n"},
        {"kb/git/stage-parts.md", "---\nid: git/stage-parts\ntools: [git]\n"
                                  "signatures: [\"git:add:-p\"]\n---\n"
                                  "## Goal\nStage parts of a file in the index.\n"},
        {"kb/sed/print-lines.md", "---\nid: sed/print-lines\ntools: [sed]\n"
                                  "signatures: [\"sed::-n\"]\n---\n"
                                  "## Goal\nPrint a few lines.\n"
                                  "## Commands\ngit status | sed -n 1p\n"},
        {"kb/rsync/mirror.md", "---\nid: rsync/mirror\ntools: [rsync]\n"
                               "signatures: [\"rsync::-a,-z\"]\n---\n"
                               "## Goal\nCopy a tree to a host.\n"
                               "## Variations\n\n### rsync -an src dst\nPreview the changes.\n"},
    };
    static const struct lookup_case cases[] = {
        /* English that opens with a tool. */
        {"find empty directories", TIER_TEXT, "find/delete-empty-dirs", 0, 0, ""},
        {"find delete empty directories", TIER_TEXT, "find/delete-empty-dirs", 0, 1, ""},
        {"find big files", TIER_ALIAS, "find/large-files", 0, 0, ""},
        {"find frobnicated widgets", TIER_SIG, "find/delete-empty-dirs find/large-files", 1, 0,
         "find"},
        {"find", TIER_TEXT, "find/delete-empty-dirs find/large-files", 1, 0, ""},
        {"how do I find big files?", TIER_ALIAS, "find/large-files", 0, 0, ""},
        {"Find empty directories", TIER_TEXT, "find/delete-empty-dirs", 0, 0, ""},

        {"rsync preview changes", TIER_TEXT, "rsync/mirror", 0, 0, ""},

        /* The same words with a tool's grammar stay commands. */
        {"git merge topic", TIER_SIG, "git/merge-branch*", 0, 0, ""},
        {"sudo git merge topic", TIER_SIG, "git/merge-branch*", 0, 0, ""},
        {"git branch", TIER_SIG, "git/rename-branch", 0, 0, ""},
        {"tar czf a b", TIER_SIG, "tar/create-archive*", 0, 0, ""},
        {"git rename branch", TIER_TEXT, "git/rename-branch", 0, 0, ""},
        {"git stash pop", TIER_NONE, "", 0, 0, ""},

        /* A query that opens with a tool reads that tool's entries first. */
        {"git status", TIER_NONE, "", 0, 0, ""},
        {"sed", TIER_TEXT, "sed/print-lines", 0, 0, ""},
        {"git", TIER_TEXT, "git/merge-branch git/rename-branch git/stage-parts", 1, 0, ""},
        {"find git status lines", TIER_TEXT, "sed/print-lines", 0, 0, ""},

        /* Flags name a command, so a miss stays a miss and a near hit says so. */
        {"tar -czf a b", TIER_SIG, "tar/create-archive*", 0, 0, ""},
        {"tar -xzf a", TIER_SIG, "tar/create-archive tar/list-gzip-archive", 1, 0, "tar"},
        {"tar xzf a", TIER_SIG, "tar/create-archive tar/list-gzip-archive", 1, 0, "tar"},
        {"git merge --squash x", TIER_SIG, "git/merge-branch", 0, 0, "git:merge"},
        {"git stash --keep-index", TIER_NONE, "", 0, 0, ""},
        {"find . -type d", TIER_SIG, "find/delete-empty-dirs find/large-files", 1, 0, "find"},
        {"rebase-tool --onto", TIER_NONE, "", 0, 0, ""},
        {"delete empty directories --now", TIER_TEXT, "find/delete-empty-dirs", 0, 0, "its words"},
        {"status --short", TIER_TEXT, "sed/print-lines", 0, 0, "its words"},

        /* One generic word answers only for itself, so it cannot capture a longer query. */
        {"how do I rename a branch", TIER_ALIAS, "git/rename-branch", 0, 0, ""},
        {"branch", TIER_ALIAS, "git/merge-branch", 0, 0, ""},
        {"merge", TIER_TEXT, "git/merge-branch", 0, 0, ""},

        /* Reads learn only a phrase that means one thing beyond the tool's name. */
        {"extract tar", TIER_TEXT, "tar/list-gzip-archive", 0, 0, ""},
        {"extract gzip tar", TIER_TEXT, "tar/list-gzip-archive", 0, 0, ""},
        {"list gzip archive extracting", TIER_TEXT, "tar/list-gzip-archive", 0, 1, ""},
        {"archive", TIER_TEXT, "tar/create-archive tar/list-gzip-archive", 1, 0, ""},
    };
    struct fixture f;
    struct buf err = BUF_INIT;
    const char *home = test_home_begin();
    for (size_t k = 0; k < ARRAY_LEN(entries); k++)
        test_file(entries[k].path, entries[k].text);
    CHECK_INT(kbset_open(&f.kbs, home, &err), 0);
    kbset_view(&f.kbs, &f.v);
    check_cases(&f, cases, ARRAY_LEN(cases));

    struct lookup l;
    struct buf note = BUF_INIT;
    lookup_query(&f.v, "git merge --squash x", &l);
    lookup_note(&l, "git merge --squash x", &note);
    CHECK_STR(buf_str(&note),
              "No entry covers 'git merge --squash x' exactly; this only matches on git:merge.\n");
    lookup_free(&l);
    buf_reset(&note);
    lookup_query(&f.v, "tar -xzf a", &l);
    lookup_note(&l, "tar -xzf a", &note);
    CHECK_STR(buf_str(&note), "No entry covers 'tar -xzf a' exactly; these only match on tar.\n");
    lookup_free(&l);
    buf_reset(&note);
    lookup_query(&f.v, "git merge topic", &l);
    lookup_note(&l, "git merge topic", &note);
    CHECK_STR(buf_str(&note), "");
    lookup_free(&l);

    buf_free(&note);
    buf_free(&err);
    fixture_close(&f);
}

/* What each hit answers, and the query a miss is one typo from. */
static void test_answers(void)
{
    static const struct {
        const char *path, *text;
    } entries[] = {
        {"kb/tar/create-archive.md", "---\nid: tar/create-archive\ntools: [tar]\n"
                                     "aliases: [pack a directory]\n"
                                     "signatures: [\"tar::-c,-f,-z\", \"tar::-f,-x,-z\"]\n---\n"
                                     "## Goal\nPack a directory.\n\n"
                                     "## Commands\ntar -czf <a> <dir>\n\n"
                                     "## Variations\n\n### tar -xzf <a>\nUnpack it again.\n"},
        {"kb/tshark/http-hosts.md", "---\nid: tshark/http-hosts\ntools: [tshark]\n"
                                    "signatures: [\"tshark::-Y,-r\"]\n---\n## Goal\nList hosts.\n"},
        {"kb/git/merge-branch.md", "---\nid: git/merge-branch\ntools: [git]\n"
                                   "signatures: [git:merge]\n---\n## Goal\nMerge.\n"},
    };
    static const struct {
        const char *query;
        const char *fine;    /* what v[0] answers; NULL for nothing */
        const char *suggest; /* on a miss */
        const char *note;
    } cases[] = {
        {"tar -xzf x.tgz", "tar::-f,-x,-z", NULL, ""},
        {"tar::-c,-f,-z", "tar::-c,-f,-z", NULL, ""},
        {"tar/create-archive", NULL, NULL, ""},
        {"git merge --squash x", "git:merge:--squash", NULL,
         "No entry covers 'git merge --squash x' exactly; this only matches on git:merge.\n"},
        {"pack a directory", NULL, NULL, ""},
        {"unpack it again", "tar::-f,-x,-z", NULL, ""},
        {"tshrak -r x", NULL, "tshark -r x",
         "No entry matches 'tshrak -r x'. Did you mean tshark?\n"},
        {"tra", NULL, "tar", "No entry matches 'tra'. Did you mean tar?\n"},
        {"gti stash --keep-index", NULL, NULL, "No entry matches 'gti stash --keep-index'.\n"},
        {"tarball", NULL, NULL, "No entry matches 'tarball'.\n"},
        {"zebra quartz", NULL, NULL, "No entry matches 'zebra quartz'.\n"},
    };
    struct kbset kbs;
    struct view v;
    struct buf err = BUF_INIT;
    const char *home = test_home_begin();
    for (size_t k = 0; k < ARRAY_LEN(entries); k++)
        test_file(entries[k].path, entries[k].text);
    CHECK_INT(kbset_open(&kbs, home, &err), 0);
    kbset_view(&kbs, &v);
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct lookup l;
        struct buf note = BUF_INIT;
        lookup_query(&v, cases[k].query, &l);
        lookup_note(&l, cases[k].query, &note);
        const char *fine = l.n ? l.v[0].fine : NULL;
        if ((fine ? !cases[k].fine || strcmp(fine, cases[k].fine) : cases[k].fine != NULL) ||
            (l.suggest ? !cases[k].suggest || strcmp(l.suggest, cases[k].suggest)
                       : cases[k].suggest != NULL) ||
            strcmp(buf_str(&note), cases[k].note) != 0)
            test_fail(__FILE__, __LINE__, "'%s': fine %s suggest %s note '%s'", cases[k].query,
                      fine ? fine : "-", l.suggest ? l.suggest : "-", buf_str(&note));
        lookup_free(&l);
        buf_free(&note);
    }
    view_free(&v);
    kbset_free(&kbs);
    buf_free(&err);
    test_home_end();
}

void suite_lookup(void)
{
    RUN(test_words);
    RUN(test_sig);
    RUN(test_tiers);
    RUN(test_query_kinds);
    RUN(test_answers);
}
