#include "test.h"

#include "capture.h"
#include "config.h"
#include "digest.h"
#include "harness.h"
#include "install.h"
#include "kb.h"
#include "logdb.h"
#include "status.h"

#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#define HOUR_MS 3600000LL
#define NOW_MS  1762437600000LL /* 2025-11-06 14:00 UTC, in 2025-W45 */

static const char merge[] = "---\n"
                            "id: git/merge-branch\n"
                            "tools: [git]\n"
                            "aliases: [merge two branches]\n"
                            "signatures: [git:merge, git:merge:--no-ff]\n"
                            "verified: 2025-01-01\n"
                            "---\n"
                            "## Goal\nBring main in.\n\n"
                            "## Commands\ngit merge --no-ff main\n\n"
                            "## Why these flags\n`--no-ff` keeps a merge commit.\n\n"
                            "## Gotchas\n- Conflicts.\n";

/* A fresh home with an executable that stands in for this vade. */
struct fixture {
    char home[1024];
    char vade[1024];
    char claude[1024 + sizeof "/claude"]; /* home and its suffix always fit */
    char cwd[1024 + sizeof "/app"];
};

static void fixture_begin(struct fixture *f)
{
    snprintf(f->home, sizeof f->home, "%s", test_home_begin());
    snprintf(f->vade, sizeof f->vade, "%s", test_file("bin/vade", "#!/bin/sh\n"));
    snprintf(f->claude, sizeof f->claude, "%s/claude", f->home);
    snprintf(f->cwd, sizeof f->cwd, "%s", f->home);
    chmod(f->vade, 0755);
    setenv("CLAUDE_CONFIG_DIR", f->claude, 1);
}

/* Settings that hook this vade, and a session end on record, so doctor finds the chain sound. */
static void sound_chain(const struct fixture *f)
{
    sqlite3 *db = NULL;
    struct buf json = BUF_INIT, err = BUF_INIT;
    sqlite3_open(":memory:", &db);
    CHECK_INT(install_json(harness_named("claude-code"), f->vade, &json, &err), 0);
    sqlite3_close(db);
    test_file("claude/settings.json", json.ptr);
    test_file("claude/.claude.json", "{\"mcpServers\": {\"vade\": {\"command\": \"vade\"}}}");
    test_file("authoring.log",
              "== 2025-11-06 13:00:00 session s1\n"
              "nothing to write: the session ran nothing new that needs an entry\n");
    buf_free(&json);
    buf_free(&err);
}

static void capture_at(const char *agent, const char *command, long long ts_ms)
{
    struct buf e = BUF_INIT;
    sqlite3 *db = NULL;
    int stored = 0;
    char *cmd = xstrdup(command), *who = xstrdup(agent);
    struct capture c = {cmd, NULL, who, NULL, ts_ms, 1, 0};
    CHECK_INT(capture_open(&db, &e), 0);
    CHECK_INT(capture_store(db, &c, &stored, &e), 0);
    sqlite3_close(db);
    free(cmd);
    free(who);
    buf_free(&e);
}

/* What bare vade prints to a terminal without colour. */
static char *render(const struct fixture *f)
{
    struct doctor_env env = {f->vade, f->cwd, NOW_MS, 0};
    struct term t;
    struct buf b = BUF_INIT;
    FILE *out = test_tmpfile();
    term_open(&t, out);
    t.tty = 1;
    status_print(&env, &t);
    rewind(out);
    read_all(out, 1u << 20, &b);
    fclose(out);
    return buf_detach(&b);
}

static void test_start(void)
{
    struct fixture f;
    fixture_begin(&f);
    test_file("claude/.keep", "");
    char *out = render(&f);
    CHECK_STR(out, "vade has nothing yet. Two commands start it:\n"
                   "  vade init               start a knowledge base\n"
                   "  vade setup claude-code  capture the commands Claude Code runs\n"
                   "  vade help  lists every command\n");
    free(out);
    CHECK(access("log.db", F_OK) != 0);

    /* Captures with nowhere to write them: start a base. */
    capture_at("claude-code", "git merge --no-ff main", NOW_MS - HOUR_MS);
    out = render(&f);
    CHECK(strstr(out, "\nbase     no knowledge base yet\n") != NULL);
    CHECK(strstr(out, "  vade init  starts a knowledge base\n") != NULL);
    free(out);

    /* A base with nothing captured and no hooks: set them up. */
    unlink("log.db");
    unlink("log.db-wal");
    unlink("log.db-shm");
    test_file("kb/index.tsv", KB_INDEX_HEADER "\n");
    out = render(&f);
    CHECK_STR(out, "capture  nothing captured yet; vade doctor finds a failure\n"
                   "base     no entries yet\n"
                   "queue    nothing to write\n"
                   "digest   nothing for 2025-W45 yet\n"
                   "quiz     nothing due\n"
                   "  vade setup claude-code  captures the commands Claude Code runs\n"
                   "  vade help  lists every command\n");
    free(out);
    test_home_end();
}

/* The start screen and the next step name only what is on this machine. */
static void test_start_by_harness(void)
{
    static const struct {
        const char *claude, *codex; /* a file in that harness's home; NULL when it is not here */
        const char *start_has, *start_hasnt;
        const char *next_has, *next_hasnt;
    } cases[] = {
        {NULL, NULL,
         "Two commands start it:\n"
         "  vade init                 start a knowledge base\n"
         "  vade shell-init zsh|bash  print the snippet that logs the commands you type\n",
         "vade setup", "  vade doctor  says which link of the capture chain fails\n", "vade setup"},
        {NULL, "codex/.keep",
         "Two commands start it:\n"
         "  vade init         start a knowledge base\n"
         "  vade setup codex  capture the commands Codex runs\n",
         "vade doctor", "  vade setup codex  captures the commands Codex runs\n", "  vade doctor"},
        {"claude/.keep", "codex/.keep",
         "  vade setup claude-code  capture the commands Claude Code runs\n", "vade doctor",
         "  vade setup claude-code  captures the commands Claude Code runs\n", "  vade doctor"},
        {"claude/.keep", NULL, "  vade setup claude-code  capture the commands Claude Code runs\n",
         "shell-init", "  vade setup claude-code  captures the commands Claude Code runs\n",
         "  vade doctor"},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct fixture f;
        fixture_begin(&f);
        if (cases[k].claude)
            test_file(cases[k].claude, "");
        if (cases[k].codex)
            test_file(cases[k].codex, "");
        char *out = render(&f);
        if (!strstr(out, cases[k].start_has) || strstr(out, cases[k].start_hasnt))
            test_fail(__FILE__, __LINE__, "case %zu start:\n%s", k, out);
        free(out);
        test_file("kb/index.tsv", KB_INDEX_HEADER "\n");
        out = render(&f);
        if (!strstr(out, cases[k].next_has) || strstr(out, cases[k].next_hasnt))
            test_fail(__FILE__, __LINE__, "case %zu next:\n%s", k, out);
        free(out);
        test_home_end();
    }

    /* Hooks already in place leave only the base to start. */
    struct fixture f;
    fixture_begin(&f);
    sound_chain(&f);
    char *out = render(&f);
    CHECK_STR(out, "vade has nothing yet. One command starts it:\n"
                   "  vade init  start a knowledge base\n"
                   "  vade help  lists every command\n");
    free(out);
    test_home_end();

    /* Captures from agents not found here are no failure, and name nothing to set up. */
    fixture_begin(&f);
    test_file("kb/index.tsv", KB_INDEX_HEADER "\n");
    capture_at("codex", "git status", NOW_MS - HOUR_MS);
    capture_at("pi", "ls -la", NOW_MS - 2 * HOUR_MS);
    out = render(&f);
    CHECK(strstr(out, "vade doctor finds a failure") == NULL);
    CHECK(strstr(out, "vade setup") == NULL);
    free(out);
    test_home_end();
}

static void test_stages(void)
{
    struct fixture f;
    struct buf e = BUF_INIT;
    struct digest_picks picks = {NULL, 0, 0};
    struct kbset kbs;
    struct view v;
    sqlite3 *db = NULL;
    int claimed = 0;
    fixture_begin(&f);
    sound_chain(&f);
    test_file("kb/git/merge-branch.md", merge);
    capture_at("claude-code", "git merge --no-ff main", NOW_MS - HOUR_MS);
    capture_at("claude-code", "curl -fsSL https://example.com", NOW_MS - 2 * HOUR_MS);
    capture_at(LOGDB_AGENT_USER, "ls -la", NOW_MS - 3 * HOUR_MS);

    /* Everything waits; the digest comes first. */
    char *out = render(&f);
    CHECK_STR(out, "capture  3 commands, 1 of them yours, the last on 2025-11-06 13:00\n"
                   "base     1 entry\n"
                   "queue    1 to write, the first curl -fsSL https://example.com\n"
                   "digest   2025-W45 is ready\n"
                   "quiz     1 entry due\n"
                   "  vade digest  this week's picks\n"
                   "  vade help  lists every command\n");
    free(out);

    /* Looking left the week unpinned. */
    CHECK_INT(capture_open(&db, &e), 0);
    CHECK_INT(logdb_digest_load(db, "2025-W45", &picks, &e), 0);
    CHECK_INT(picks.n, 0);

    /* Once shown, the quiz is next, then the queue. */
    CHECK_INT(kbset_open(&kbs, f.home, &e), 0);
    kbset_view(&kbs, &v);
    CHECK_INT(digest_get(db, &v, NOW_MS, "2025-W45", &picks, &e), 0);
    CHECK_INT(logdb_digest_claim(db, "2025-W45", NOW_MS, &claimed, &e), 0);
    view_free(&v);
    kbset_free(&kbs);
    out = render(&f);
    CHECK(strstr(out, "\ndigest   2025-W45 was shown\n") != NULL);
    CHECK(strstr(out, "  vade quiz  questions on the entries that are due\n") != NULL);
    free(out);
    CHECK_INT(logdb_open_mark(db, "git/merge-branch", NOW_MS, &e), 0);
    out = render(&f);
    CHECK(strstr(out, "\nquiz     nothing due\n") != NULL);
    CHECK(strstr(out, "  vade new  the whole queue\n") != NULL);
    free(out);
    test_file("config.toml", "model = \"exec:true\"\n");
    out = render(&f);
    CHECK(strstr(out, "  vade write  drafts an entry for the top of the queue\n") != NULL);
    free(out);

    /* An empty queue leaves only help. */
    CHECK_INT(logdb_decline(db, "curl::-L,-S,-f,-s", NOW_MS, &e), 0);
    out = render(&f);
    CHECK(strstr(out, "\nqueue    nothing to write\n") != NULL);
    CHECK(strstr(out, "\nquiz     nothing due\n  vade help  lists every command\n") != NULL);
    free(out);
    sqlite3_close(db);

    /* A broken chain shows on the capture line, and doctor is next. */
    unlink("claude/settings.json");
    out = render(&f);
    CHECK(strncmp(out,
                  "capture  3 commands, 1 of them yours, the last on 2025-11-06 13:00; vade "
                  "doctor finds a failure\n",
                  strlen("capture  3 commands, 1 of them yours, the last on 2025-11-06 13:00; "
                         "vade doctor finds a failure\n")) == 0);
    CHECK(strstr(out, "  vade doctor  says which link of the capture chain fails\n") != NULL);
    free(out);

    digest_picks_free(&picks);
    buf_free(&e);
    test_home_end();
}

static void test_project_and_broken_log(void)
{
    struct fixture f;
    fixture_begin(&f);
    sound_chain(&f);
    test_file("kb/git/merge-branch.md", merge);
    test_file("app/.vade/kb/make/build.md",
              "---\nid: make/build\ntools: [make]\nsignatures: [make]\n---\n"
              "## Goal\nG\n## Commands\nmake\n## Why these flags\nW\n## Gotchas\n- X\n");
    snprintf(f.cwd, sizeof f.cwd, "%s/app", f.home);
    test_file("log.db", "not a database at all, just text that is long enough to read\n");
    char *out = render(&f);
    CHECK(strstr(out, "\nbase     2 entries, 1 of them in project app\n") != NULL);
    CHECK(strstr(out, "\nqueue    log.db: ") != NULL);
    CHECK(strstr(out, "digest") == NULL);
    free(out);
    test_home_end();
}

void suite_status(void)
{
    RUN(test_start);
    RUN(test_start_by_harness);
    RUN(test_stages);
    RUN(test_project_and_broken_log);
}
