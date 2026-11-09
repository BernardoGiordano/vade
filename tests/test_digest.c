#include "test.h"

#include "analyze.h"
#include "digest.h"

#include <stdlib.h>

#define NOW  1800000000000LL /* a fixed moment; the window reaches seven days back from it */
#define WEEK "2027-W02"

#define ENTRY_FORMAT                                                                               \
    "---\n"                                                                                        \
    "id: %s\n"                                                                                     \
    "tools: [%s]\n"                                                                                \
    "signatures: [%s]\n"                                                                           \
    "---\n"                                                                                        \
    "## Goal\nReach the goal of %s. A second sentence. A third.\n\n"                               \
    "## Commands\nrun it\n\n"                                                                      \
    "## Why these flags\n%s\n\n"                                                                   \
    "## Gotchas\nNone.\n"

struct env {
    struct kbset kbs;
    struct view view;
    sqlite3 *db;
};

static void add_entry(const char *id, const char *tool, const char *sigs, const char *why)
{
    struct buf rel = BUF_INIT, text = BUF_INIT;
    buf_printf(&rel, "kb/%s.md", id);
    buf_printf(&text, ENTRY_FORMAT, id, tool, sigs, id, why);
    test_file(rel.ptr, text.ptr);
    buf_free(&rel);
    buf_free(&text);
}

static void env_open(struct env *e)
{
    struct buf err = BUF_INIT, root = BUF_INIT, warn = BUF_INIT;
    const char *home = test_home_begin();
    add_entry("git/merge-branch", "git", "git:merge, 'git:merge:--no-ff', 'git:merge:--squash'",
              "`--squash` folds the branch. `--no-ff` keeps a merge commit. It stays visible.");
    add_entry("jq/raw-output", "jq", "'jq::-r'", "`-r` drops the quotes.");
    add_entry("rg/list-files", "rg", "'rg::-l'", "`-l` prints only names.");
    add_entry("make/parallel", "make", "'make::-j'", "`-j` runs jobs at once.");
    add_entry("git/status", "git", "git:status", "None carries meaning.");
    add_entry("cd/change-dir", "cd", "cd", "None.");
    buf_printf(&root, "%s/kb", home);
    CHECK_INT(mkdir_p(root.ptr, 0755), 0);
    CHECK_INT(kbset_open(&e->kbs, NULL, &err), 0);
    CHECK_INT(kb_reindex(&e->kbs.global, &warn, &err), 0);
    CHECK_STR(buf_str(&warn), "");
    kbset_view(&e->kbs, &e->view);
    CHECK_INT(logdb_open(":memory:", &e->db, &err), 0);
    buf_free(&err);
    buf_free(&root);
    buf_free(&warn);
}

static void env_close(struct env *e)
{
    sqlite3_close(e->db);
    view_free(&e->view);
    kbset_free(&e->kbs);
    test_home_end();
}

static void log_use(sqlite3 *db, long long ago_ms, const char *agent, const char *cmd, int code)
{
    struct analysis a;
    struct buf err = BUF_INIT;
    analyze(cmd, &a);
    struct log_row row = {NOW - ago_ms, agent, NULL, NULL, a.redacted, 1, code};
    CHECK_INT(logdb_insert(db, &row, &a, &err), 0);
    analysis_free(&a);
    buf_free(&err);
}

static void test_week(void)
{
    static const struct {
        long long ms;
        const char *want;
    } cases[] = {
        {1767225600000LL, "2026-W01"}, /* Thursday 1 January 2026 */
        {1798761600000LL, "2026-W53"}, /* Friday 1 January 2027 belongs to 2026's last week */
        {1730851200000LL, "2024-W45"},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        char week[DIGEST_WEEK_SIZE];
        digest_week(cases[k].ms, week, sizeof week);
        CHECK_STR(week, cases[k].want);
    }
}

static void test_selection(void)
{
    static const long long day = 86400000LL;
    struct env e;
    struct buf err = BUF_INIT;
    env_open(&e);

    /* Most used first, with an entry's signatures added together. */
    log_use(e.db, day, "claude-code", "jq -r .a", 0);
    log_use(e.db, day, "claude-code", "jq -r .b", 0);
    log_use(e.db, day, "claude-code", "jq -r .c", 0);
    log_use(e.db, day, "claude-code", "git merge --no-ff a", 0);
    log_use(e.db, day, "claude-code", "git merge --no-ff b", 0);
    log_use(e.db, 2 * day, "claude-code", "git merge --squash c", 0);
    log_use(e.db, 2 * day, "claude-code", "git merge --squash d", 0);
    log_use(e.db, day, "shim", "rg -l x", 0);

    /* None of these belongs in a digest. */
    log_use(e.db, 8 * day, "claude-code", "make -j4", 0);  /* older than the window */
    log_use(e.db, day, "claude-code", "git rebase -i", 0); /* no entry */
    log_use(e.db, day, "claude-code", "cd /tmp", 0);       /* a builtin */
    log_use(e.db, day, "claude-code", "git status", 0);    /* everyday, though it has an entry */
    log_use(e.db, day, "claude-code", "jq -r .bad", 1);    /* it failed */
    log_use(e.db, day, LOGDB_AGENT_USER, "make -j8", 0);   /* only the user ran it */

    struct digest_picks p = {NULL, 0, 0};
    CHECK_INT(digest_get(e.db, &e.view, NOW, WEEK, &p, &err), 0);
    CHECK_INT(p.n, 3);
    CHECK_STR(p.v[0].id, "git/merge-branch");
    CHECK_STR(p.v[0].fine, "git:merge:--no-ff");
    CHECK_STR(p.v[0].example, "git merge --no-ff b");
    CHECK_INT(p.v[0].runs, 4);
    CHECK_STR(p.v[1].id, "jq/raw-output");
    CHECK_INT(p.v[1].runs, 3);
    CHECK_STR(p.v[2].id, "rg/list-files");
    digest_picks_free(&p);

    /* The week stays pinned, even when the log moves on. */
    for (int k = 0; k < 9; k++)
        log_use(e.db, day, "claude-code", "make -j8", 0);
    CHECK_INT(digest_get(e.db, &e.view, NOW, WEEK, &p, &err), 0);
    CHECK_STR(p.v[0].id, "git/merge-branch");
    digest_picks_free(&p);

    /* A later week never repeats an entry, and make waits on the flag the user already ran. */
    CHECK_INT(digest_get(e.db, &e.view, NOW, "2027-W03", &p, &err), 0);
    CHECK_INT(p.n, 0);
    digest_picks_free(&p);

    /* Nothing left: no picks, and nothing pinned. */
    CHECK_INT(digest_get(e.db, &e.view, NOW, "2027-W04", &p, &err), 0);
    CHECK_INT(p.n, 0);
    buf_free(&err);
    env_close(&e);
}

static void test_user_ran_it(void)
{
    static const struct {
        const char *cmd;
        int code;
        size_t picks;
    } cases[] = {
        {"jq -r .b", 0, 0},    /* the user can already do it */
        {"jq -r .b", 1, 1},    /* the user tried and failed, which is no proof */
        {"jq .b", 0, 1},       /* the user runs the tool, but not this flag */
        {"jq -S -r .b", 0, 0}, /* the user runs this flag among others */
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct env e;
        struct buf err = BUF_INIT;
        struct digest_picks p = {NULL, 0, 0};
        env_open(&e);
        log_use(e.db, 1000, "claude-code", "jq -r .a", 0);
        log_use(e.db, 1000, LOGDB_AGENT_USER, cases[k].cmd, cases[k].code);
        CHECK_INT(digest_get(e.db, &e.view, NOW, WEEK, &p, &err), 0);
        CHECK_INT(p.n, cases[k].picks);
        digest_picks_free(&p);
        buf_free(&err);
        env_close(&e);
    }
}

static void test_new_tool_beats_frequent(void)
{
    struct env e;
    struct buf err = BUF_INIT;
    struct digest_picks p = {NULL, 0, 0};
    env_open(&e);

    /* The user runs git, so a merge flag is only new flags, and jq is a new tool. */
    log_use(e.db, 1000, LOGDB_AGENT_USER, "git merge main", 0);
    for (int k = 0; k < 5; k++)
        log_use(e.db, 1000, "claude-code", "git merge --no-ff a", 0);
    log_use(e.db, 1000, "claude-code", "jq -r .a", 0);
    CHECK_INT(digest_get(e.db, &e.view, NOW, WEEK, &p, &err), 0);
    CHECK_INT(p.n, 2);
    CHECK_STR(p.v[0].id, "jq/raw-output");
    CHECK_STR(p.v[1].id, "git/merge-branch");
    digest_picks_free(&p);
    buf_free(&err);
    env_close(&e);
}

static void test_render(void)
{
    struct env e;
    struct buf out = BUF_INIT;
    struct digest_picks p = {NULL, 0, 0};
    env_open(&e);

    digest_render(&e.view, WEEK, &p, &out);
    CHECK(out.ptr == NULL);

    digest_picks_add(&p, "git/merge-branch", "git:merge:--no-ff", "git merge --no-ff\nmain", 4);
    digest_picks_add(&p, "git/gone", "git:gone", "git gone", 2);
    digest_picks_add(&p, "git/status", "git:status", "git status", 1);
    digest_render(&e.view, WEEK, &p, &out);
    CHECK_STR(out.ptr, "# vade digest 2027-W02\n"
                       "\n"
                       "Two operations agents ran lately that vade has not seen you run.\n"
                       "`vade --full <id>` prints the whole entry.\n"
                       "\n"
                       "## git/merge-branch\n"
                       "\n"
                       "- Command: `git merge --no-ff main`, run 4 times\n"
                       "- Flag: `--no-ff`\n"
                       "- Why: `--no-ff` keeps a merge commit. It stays visible.\n"
                       "\n"
                       "## git/status\n"
                       "\n"
                       "- Command: `git status`, run 1 time\n"
                       "- Goal: Reach the goal of git/status. A second sentence.\n");
    digest_picks_free(&p);

    /* A stored week holding more picks than a digest shows renders only DIGEST_PICKS. */
    static const char *const ids[] = {"jq/raw-output", "rg/list-files", "make/parallel",
                                      "git/status"};
    for (size_t k = 0; k < ARRAY_LEN(ids); k++)
        digest_picks_add(&p, ids[k], "x", "x", 1);
    buf_reset(&out);
    digest_render(&e.view, WEEK, &p, &out);
    CHECK(strstr(out.ptr, "Three operations agents ran lately") != NULL);
    CHECK(strstr(out.ptr, "## make/parallel\n") != NULL);
    CHECK(strstr(out.ptr, "## git/status\n") == NULL);
    digest_picks_free(&p);
    buf_free(&out);
    env_close(&e);
}

void suite_digest(void)
{
    RUN(test_week);
    RUN(test_selection);
    RUN(test_user_ran_it);
    RUN(test_new_tool_beats_frequent);
    RUN(test_render);
}
