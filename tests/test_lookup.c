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
                            "## Commands\ngit merge --no-ff main\n";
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

static void test_tiers(void)
{
    static const struct {
        const char *query;
        enum tier tier;
        const char *ids; /* hit ids, '*' after exact tier-1 hits */
        int confident;
    } cases[] = {
        {"git merge --no-ff topic", TIER_SIG, "git/merge-branch*", 0},
        {"git merge --squash topic", TIER_SIG, "git/merge-branch", 0},
        {"  git:rebase:--onto ", TIER_SIG, "git/rebase-onto*", 0},
        {"git/rebase-onto", TIER_SIG, "git/rebase-onto*", 0},
        {"git rebase -i && git merge x", TIER_SIG, "git/rebase-onto git/merge-branch*", 0},
        {"cd /x && echo hi", TIER_NONE, "", 0},
        {"combine branches", TIER_ALIAS, "git/merge-branch", 0},
        {"how do I combine branches safely", TIER_ALIAS, "git/merge-branch", 0},
        {"rebase onto", TIER_ALIAS, "git/rebase-onto", 0},
        {"feature branch shape", TIER_TEXT, "git/merge-branch git/rebase-onto", 1},
        {"feature branch", TIER_TEXT, "git/merge-branch git/rebase-onto", 0},
        {"replaying commits", TIER_TEXT, "git/rebase-onto", 0},
        {"frobnicate widgets", TIER_NONE, "", 0},
        {"the", TIER_NONE, "", 0},
    };
    struct fixture f;
    fixture_open(&f);
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct lookup l;
        struct buf ids = BUF_INIT;
        lookup_query(&f.v, cases[k].query, &l);
        for (size_t m = 0; m < l.n; m++)
            buf_printf(&ids, "%s%s%s", m ? " " : "", l.v[m].item.e->id, l.v[m].exact ? "*" : "");
        if ((int)l.tier != (int)cases[k].tier || strcmp(buf_str(&ids), cases[k].ids) != 0 ||
            l.confident != cases[k].confident)
            test_fail(__FILE__, __LINE__, "'%s': tier %d [%s] confident %d", cases[k].query,
                      (int)l.tier, buf_str(&ids), l.confident);
        lookup_free(&l);
        buf_free(&ids);
    }
    fixture_close(&f);
}

void suite_lookup(void)
{
    RUN(test_words);
    RUN(test_sig);
    RUN(test_tiers);
}
