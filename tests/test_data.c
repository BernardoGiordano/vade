#include "test.h"

#include "data.h"

#include <sqlite3.h>
#include <stdlib.h>

#define WEEK "2027-W02"

static const char merge_entry[] =
    "---\n"
    "id: git/merge-branch\n"
    "tools: [git]\n"
    "aliases: [merge two branches, 'say \"hi\"']\n"
    "signatures: [git:merge, 'git:merge:--no-ff']\n"
    "---\n"
    "## Goal\nBring main into a feature branch. Keep the history. A third.\n\n"
    "## Commands\ngit merge --no-ff main\n\n"
    "## Why these flags\n`--no-ff` keeps a merge commit.\n\n"
    "## Gotchas\n- Conflicts.\n";

static const char rebase_entry[] = "---\n"
                                   "id: git/rebase-onto\n"
                                   "tools: [git]\n"
                                   "aliases: [move a branch]\n"
                                   "signatures: [git:rebase]\n"
                                   "---\n"
                                   "## Goal\nReplay a feature branch.\n\n"
                                   "## Commands\ngit rebase main\n\n"
                                   "## Why these flags\nNone carries meaning.\n\n"
                                   "## Gotchas\n- Conflicts.\n";

#define MERGE_OBJECT                                                                               \
    "{\"id\":\"git/merge-branch\",\"scope\":\"global\",\"project\":false,"                         \
    "\"path\":\"@HOME@/kb/git/merge-branch.md\",\"tools\":[\"git\"],"                              \
    "\"aliases\":[\"merge two branches\",\"say \\\"hi\\\"\"],"                                     \
    "\"signatures\":[\"git:merge\",\"git:merge:--no-ff\"]"

#define REBASE_OBJECT                                                                              \
    "{\"id\":\"git/rebase-onto\",\"scope\":\"global\",\"project\":false,"                          \
    "\"path\":\"@HOME@/kb/git/rebase-onto.md\",\"tools\":[\"git\"],"                               \
    "\"aliases\":[\"move a branch\"],\"signatures\":[\"git:rebase\"]"

struct env {
    struct kbset kbs;
    struct view view;
    const char *home;
};

static void env_open(struct env *e)
{
    struct buf err = BUF_INIT, warn = BUF_INIT;
    e->home = test_home_begin();
    test_file("kb/git/merge-branch.md", merge_entry);
    test_file("kb/git/rebase-onto.md", rebase_entry);
    CHECK_INT(kbset_open(&e->kbs, NULL, &err), 0);
    CHECK_INT(kb_reindex(&e->kbs.global, &warn, &err), 0);
    CHECK_STR(buf_str(&warn), "");
    kbset_view(&e->kbs, &e->view);
    buf_free(&err);
    buf_free(&warn);
}

static void env_close(struct env *e)
{
    view_free(&e->view);
    kbset_free(&e->kbs);
    test_home_end();
}

/* Check got against want, where @HOME@ stands for the test's home, and that it is one line of
   valid JSON. */
static void check_json(const struct env *e, const struct buf *got, const char *want, int line)
{
    struct buf w = BUF_INIT;
    sqlite3 *db = NULL;
    sqlite3_stmt *st = NULL;
    buf_replace(want, "@HOME@", e->home, &w);
    if (!got->ptr || strcmp(got->ptr, w.ptr) != 0)
        test_fail(__FILE__, line, "got:  %s\n  want: %s", buf_str(got), w.ptr);
    CHECK(got->len && strchr(got->ptr, '\n') == got->ptr + got->len - 1);
    CHECK_INT(sqlite3_open(":memory:", &db), SQLITE_OK);
    CHECK_INT(sqlite3_prepare_v2(db, "SELECT json_valid(?1)", -1, &st, NULL), SQLITE_OK);
    sqlite3_bind_text(st, 1, buf_str(got), -1, SQLITE_STATIC);
    CHECK_INT(sqlite3_step(st), SQLITE_ROW);
    CHECK_INT(sqlite3_column_int(st, 0), 1);
    sqlite3_finalize(st);
    sqlite3_close(db);
    buf_free(&w);
}

#define CHECK_JSON(e, got, want) check_json(e, got, want, __LINE__)

static void test_lookup(void)
{
    struct env e;
    struct lookup l;
    struct strlist looked = STRLIST_INIT;
    struct buf out = BUF_INIT, err = BUF_INIT;
    env_open(&e);

    /* One hit carries the card that answers the query. */
    lookup_query(&e.view, "git merge --no-ff x", &l);
    CHECK_INT(data_lookup(&l, "git merge --no-ff x", &looked, &out, &err), 0);
    CHECK_JSON(&e, &out,
               "{\"query\":\"git merge --no-ff x\",\"tier\":\"signature\",\"several\":false,"
               "\"note\":null,\"suggest\":null,\"hits\":[" MERGE_OBJECT
               ",\"exact\":true,\"fine\":\"git:merge:--no-ff\","
               "\"card\":\"# git/merge-branch\\n\\nBring main into a feature branch. Keep the "
               "history.\\n\\n```sh\\ngit merge --no-ff main\\n```\\n\\n"
               "- `--no-ff` keeps a merge commit.\\n\\n## Gotchas\\n\\n- Conflicts.\\n\\n"
               "> global\\n\"}]}\n");
    CHECK_INT(looked.n, 1);
    CHECK_STR(looked.v[0], "git/merge-branch");
    lookup_free(&l);
    strlist_free(&looked);

    /* A near hit says what it matched on. */
    buf_reset(&out);
    lookup_query(&e.view, "git merge --squash x", &l);
    CHECK_INT(data_lookup(&l, "git merge --squash x", &looked, &out, &err), 0);
    CHECK(strstr(out.ptr, "\"note\":\"No entry covers 'git merge --squash x' exactly; this only "
                          "matches on git:merge.\",") != NULL);
    lookup_free(&l);
    strlist_free(&looked);

    /* Alternatives come without cards, and none counts as read. */
    buf_reset(&out);
    lookup_query(&e.view, "feature branch", &l);
    CHECK_INT(l.several, 1);
    CHECK_INT(data_lookup(&l, "feature branch", &looked, &out, &err), 0);
    CHECK_JSON(&e, &out,
               "{\"query\":\"feature branch\",\"tier\":\"text\",\"several\":true,\"note\":null,"
               "\"suggest\":null,\"hits\":[" MERGE_OBJECT
               ",\"exact\":false,\"fine\":null,\"card\":null}," REBASE_OBJECT
               ",\"exact\":false,\"fine\":null,\"card\":null}]}\n");
    CHECK_INT(looked.n, 0);
    lookup_free(&l);

    /* A miss keeps the shape, and names the query one typo away. */
    buf_reset(&out);
    lookup_query(&e.view, "gti", &l);
    CHECK_INT(l.n, 0);
    CHECK_INT(data_lookup(&l, "gti", &looked, &out, &err), 0);
    CHECK_JSON(&e, &out,
               "{\"query\":\"gti\",\"tier\":\"none\",\"several\":false,"
               "\"note\":\"No entry matches 'gti'. Did you mean git?\","
               "\"suggest\":\"git\",\"hits\":[]}\n");
    lookup_free(&l);

    /* An entry that cannot be read still lists, with no card. */
    buf_reset(&out);
    CHECK_INT(remove("kb/git/rebase-onto.md"), 0);
    lookup_query(&e.view, "git/rebase-onto", &l);
    CHECK_INT(data_lookup(&l, "git/rebase-onto", &looked, &out, &err), 0);
    CHECK(strstr(out.ptr, "\"fine\":null,\"card\":null}]}") != NULL);
    CHECK_INT(looked.n, 0);
    lookup_free(&l);

    CHECK_STR(buf_str(&err), "");
    buf_free(&out);
    buf_free(&err);
    env_close(&e);
}

static void test_list(void)
{
    struct env e;
    struct buf out = BUF_INIT, err = BUF_INIT;
    env_open(&e);

    CHECK_INT(data_list(&e.view, NULL, 0, &out, &err), 0);
    CHECK_JSON(&e, &out, "{\"entries\":[" MERGE_OBJECT "}," REBASE_OBJECT "}]}\n");

    /* With times, each entry says when it was added, and a limit cuts the list. */
    buf_reset(&out);
    CHECK_INT(data_list(&e.view, (const long long[]){1762437120000LL, 0}, 1, &out, &err), 0);
    CHECK_JSON(&e, &out, "{\"entries\":[" MERGE_OBJECT ",\"added_ms\":1762437120000}]}\n");

    buf_reset(&out);
    struct view none = {NULL, 0, NULL};
    CHECK_INT(data_list(&none, NULL, 0, &out, &err), 0);
    CHECK_STR(out.ptr, "{\"entries\":[]}\n");

    buf_free(&out);
    buf_free(&err);
    env_close(&e);
}

static void test_queue(void)
{
    struct env e;
    struct buf out = BUF_INIT, err = BUF_INIT;
    char gc[] = "git:gc", git[] = "git", run[] = "git gc\t\"now\"", tar[] = "tar::-x",
         tar_tool[] = "tar", untar[] = "tar -x";
    struct worth_item items[] = {
        {gc, git, run, 3, 1762437180000LL, 1, WORTH_NEW},
        {tar, tar_tool, untar, 1, 1762437120000LL, 0, WORTH_KNOWN},
    };
    struct worth_list rows = {items, 2, 2};
    env_open(&e);

    CHECK_INT(data_queue(&rows, 1, &out, &err), 0);
    CHECK_JSON(&e, &out,
               "{\"total\":2,\"queue\":[{\"signature\":\"git:gc\",\"tool\":\"git\","
               "\"example\":\"git gc\\t\\\"now\\\"\",\"count\":3,\"last_ms\":1762437180000,"
               "\"failed\":1,\"reason\":\"new command\"}]}\n");

    buf_reset(&out);
    CHECK_INT(data_queue(&rows, 0, &out, &err), 0);
    CHECK(strstr(out.ptr, "{\"signature\":\"tar::-x\",\"tool\":\"tar\",\"example\":\"tar -x\","
                          "\"count\":1,\"last_ms\":1762437120000,\"failed\":0,"
                          "\"reason\":\"you run it\"}]}\n") != NULL);

    buf_reset(&out);
    rows.n = 0;
    CHECK_INT(data_queue(&rows, 0, &out, &err), 0);
    CHECK_STR(out.ptr, "{\"total\":0,\"queue\":[]}\n");

    buf_free(&out);
    buf_free(&err);
    env_close(&e);
}

static void test_digest(void)
{
    struct env e;
    struct buf out = BUF_INIT, err = BUF_INIT;
    struct digest_picks p = {NULL, 0, 0};
    env_open(&e);

    CHECK_INT(data_digest(&e.view, WEEK, &p, &out, &err), 0);
    CHECK_STR(out.ptr, "{\"week\":\"2027-W02\",\"picks\":[]}\n");

    /* A pick whose entry is gone is left out; one with no flag note has only its goal. */
    buf_reset(&out);
    digest_picks_add(&p, "git/merge-branch", "git:merge:--no-ff", "git merge --no-ff\nmain", 4);
    digest_picks_add(&p, "git/gone", "git:gone", "git gone", 2);
    digest_picks_add(&p, "git/rebase-onto", "git:rebase", "git rebase main", 1);
    CHECK_INT(data_digest(&e.view, WEEK, &p, &out, &err), 0);
    CHECK_JSON(&e, &out,
               "{\"week\":\"2027-W02\",\"picks\":[" MERGE_OBJECT
               ",\"signature\":\"git:merge:--no-ff\",\"example\":\"git merge --no-ff\\nmain\","
               "\"runs\":4,\"flag\":\"--no-ff\",\"why\":\"`--no-ff` keeps a merge commit.\","
               "\"goal\":\"Bring main into a feature branch. Keep the history.\"}," REBASE_OBJECT
               ",\"signature\":\"git:rebase\",\"example\":\"git rebase main\",\"runs\":1,"
               "\"flag\":null,\"why\":null,\"goal\":\"Replay a feature branch.\"}]}\n");

    digest_picks_free(&p);
    buf_free(&out);
    buf_free(&err);
    env_close(&e);
}

void suite_data(void)
{
    RUN(test_lookup);
    RUN(test_list);
    RUN(test_queue);
    RUN(test_digest);
}
