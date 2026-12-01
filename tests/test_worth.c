#include "test.h"

#include "analyze.h"
#include "sig.h"
#include "worth.h"

#include <stdlib.h>

#define AGENT   "claude-code"
#define SESSION "s1"

struct env {
    struct kbset kbs;
    sqlite3 *db;
};

static void log_as(sqlite3 *db, long long ts, const char *agent, const char *session,
                   const char *cmd, int code)
{
    struct analysis a;
    struct buf err = BUF_INIT;
    analyze(cmd, &a);
    struct log_row row = {ts, agent, session, NULL, a.redacted, 1, code};
    CHECK_INT(logdb_insert(db, &row, &a, &err), 0);
    analysis_free(&a);
    buf_free(&err);
}

static void env_open(struct env *e)
{
    struct buf err = BUF_INIT;
    test_home_begin();
    test_file("kb/index.tsv", KB_INDEX_HEADER "\n");
    CHECK_INT(kbset_open(&e->kbs, NULL, &err), 0);
    CHECK_INT(logdb_open(":memory:", &e->db, &err), 0);
    buf_free(&err);
}

static void env_close(struct env *e)
{
    sqlite3_close(e->db);
    kbset_free(&e->kbs);
    test_home_end();
}

/* The signatures of l, one per line. */
static void lines(const struct worth_list *l, struct buf *out)
{
    buf_reset(out);
    buf_puts(out, "");
    for (size_t k = 0; k < l->n; k++)
        buf_printf(out, "%s\n", l->v[k].fine);
}

/*
 * One realistic working session. Run count alone puts the everyday commands on
 * top and tshark last, which is the failure this module exists to fix.
 */
static const char *const session_commands[] = {
    "git status",
    "git status",
    "rtk git status",
    "git diff --cached --stat",
    "git log --oneline -5",
    "git log --oneline -10",
    "git log --oneline -5",
    "git add -A",
    "git commit -m wip",
    "git push -u origin main",
    "ls -la",
    "ls -al src",
    "cat README.md",
    "cat Makefile",
    "head -50 a.log",
    "head -20 b.log",
    "tail -f c.log",
    "grep -rn TODO src",
    "grep -nr FIXME src",
    "sed -n 1,20p a.c",
    "wc -l a.c",
    "cp a b",
    "mv b c",
    "rm -rf out",
    "mkdir -p out",
    "touch stamp",
    "which tshark",
    "du -sh .",
    "cd /tmp",
    "echo done",
    "make",
    "./genlab 1 0 3",
    "npm test",
    "python3 tool.py",
    "jq -r .name a.json",
    "jq -r .id b.json",
    "jq -r .tag c.json",
    "tar -czf a.tgz src",
    "tar -czf b.tgz src",
    "rsync -a --delete src/ dst/",
    "git rebase -i --autosquash main",
    "tshark -r cap.pcap -Y http.host",
};

/* What the user typed earlier, which the agent's session is measured against. */
static const char *const user_commands[] = {
    "tar -czf mine.tgz docs",
    "rsync -a src/ dst/",
    "git status",
    "ls -l",
};

static void log_golden_session(sqlite3 *db)
{
    long long ts = 1000;
    for (size_t k = 0; k < ARRAY_LEN(user_commands); k++)
        log_as(db, ts++, LOGDB_AGENT_USER, NULL, user_commands[k], 0);
    for (size_t k = 0; k < ARRAY_LEN(session_commands); k++)
        log_as(db, ts++, AGENT, SESSION, session_commands[k], 0);
}

static void test_golden_session(void)
{
    struct env e;
    struct buf err = BUF_INIT, got = BUF_INIT;
    struct worth_list l = {NULL, 0, 0};
    env_open(&e);
    log_golden_session(e.db);

    /* The queue leads with what you never ran, and keeps what you run last. */
    CHECK_INT(worth_queue(e.db, &e.kbs, &l, &err), 0);
    lines(&l, &got);
    CHECK_STR(got.ptr, "jq::-r\n"
                       "tshark::-Y,-r\n"
                       "git:rebase:--autosquash,-i\n"
                       "rsync::--delete,-a\n"
                       "tar::-c,-f,-z\n"
                       "rsync::-a\n");
    worth_list_free(&l);

    /* The session spends nothing on tar, because you already run it. */
    CHECK_INT(worth_session(e.db, &e.kbs, SESSION, &l, &err), 0);
    lines(&l, &got);
    CHECK_STR(got.ptr, "jq::-r\n"
                       "tshark::-Y,-r\n"
                       "git:rebase:--autosquash,-i\n"
                       "rsync::--delete,-a\n");
    worth_list_free(&l);

    /* The digest draws from the same rule. */
    CHECK_INT(worth_digest(e.db, 0, &l, &err), 0);
    lines(&l, &got);
    CHECK_STR(got.ptr, "jq::-r\n"
                       "tshark::-Y,-r\n"
                       "git:rebase:--autosquash,-i\n"
                       "rsync::--delete,-a\n");
    worth_list_free(&l);

    buf_free(&err);
    buf_free(&got);
    env_close(&e);
}

static void test_everyday_only_session(void)
{
    struct env e;
    struct buf err = BUF_INIT;
    struct worth_list l = {NULL, 0, 0};
    env_open(&e);
    log_as(e.db, 1, AGENT, SESSION, "git status", 0);
    log_as(e.db, 2, AGENT, SESSION, "ls -la", 0);
    log_as(e.db, 3, AGENT, SESSION, "cd /tmp", 0);

    /* An empty list is what stops a session end from resuming anything. */
    CHECK_INT(worth_session(e.db, &e.kbs, SESSION, &l, &err), 0);
    CHECK_INT(l.n, 0);
    worth_list_free(&l);
    CHECK_INT(worth_queue(e.db, &e.kbs, &l, &err), 0);
    CHECK_INT(l.n, 0);
    worth_list_free(&l);
    buf_free(&err);
    env_close(&e);
}

static void test_levels(void)
{
    static const struct {
        const char *user;
        int code;
        const char *agent;
        enum worth_level want;
    } cases[] = {
        {NULL, 0, "tar -xzf a", WORTH_NEW},
        {"jq .x", 0, "rsync -a a b", WORTH_NEW},
        {"git rebase --abort", 0, "git cherry-pick -x a", WORTH_NEW}, /* another subcommand */
        {"tar -czf a b", 1, "tar -czf a b", WORTH_NEW},               /* failing proves nothing */
        {"tar -czf a b", 0, "tar -xzf a", WORTH_NEW_FLAGS},
        {"rsync a b", 0, "rsync -a a b", WORTH_NEW_FLAGS},
        {"tar -czf a b", 0, "tar -czf c d", WORTH_KNOWN},
        {"tar -czf a b", 0, "tar -cz c", WORTH_KNOWN},
        {"grep -P x a", 0, "grep -P y b", WORTH_KNOWN},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct env e;
        struct buf err = BUF_INIT;
        struct worth_list l = {NULL, 0, 0};
        env_open(&e);
        if (cases[k].user)
            log_as(e.db, 1, LOGDB_AGENT_USER, NULL, cases[k].user, cases[k].code);
        log_as(e.db, 2, AGENT, SESSION, cases[k].agent, 0);
        CHECK_INT(worth_session(e.db, &e.kbs, SESSION, &l, &err), 0);
        CHECK_INT(l.n, cases[k].want == WORTH_KNOWN ? 0 : 1);
        if (l.n)
            CHECK_INT(l.v[0].level, cases[k].want);
        worth_list_free(&l);

        /* The queue keeps what you already run. */
        CHECK_INT(worth_queue(e.db, &e.kbs, &l, &err), 0);
        if (cases[k].want == WORTH_KNOWN)
            CHECK_INT(l.v[0].level, WORTH_KNOWN);
        worth_list_free(&l);
        buf_free(&err);
        env_close(&e);
    }
}

static void test_local_programs(void)
{
    static const struct {
        const char *cmd;
        size_t kept;
    } cases[] = {
        {"./genlab 1 0 3", 0},
        {"build/san/vade_test parse", 0},
        {"./deploy.sh --prod", 1}, /* its flags are worth writing down */
        {"deploy-tool stage", 1},  /* run by name, from PATH */
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct env e;
        struct buf err = BUF_INIT;
        struct worth_list l = {NULL, 0, 0};
        env_open(&e);
        log_as(e.db, 1, AGENT, SESSION, cases[k].cmd, 0);
        CHECK_INT(worth_queue(e.db, &e.kbs, &l, &err), 0);
        CHECK_INT(l.n, cases[k].kept);
        worth_list_free(&l);
        buf_free(&err);
        env_close(&e);
    }
}

static void test_rank(void)
{
    static const struct {
        long long failed;
        enum worth_level level;
        long long count, last_ms;
    } better[][2] = {
        {{0, WORTH_KNOWN, 1, 1}, {1, WORTH_NEW, 9, 9}},      /* a failed draft sinks */
        {{0, WORTH_NEW, 1, 1}, {0, WORTH_NEW_FLAGS, 99, 9}}, /* new beats frequent */
        {{0, WORTH_NEW_FLAGS, 1, 1}, {0, WORTH_KNOWN, 99, 9}},
        {{0, WORTH_NEW, 2, 1}, {0, WORTH_NEW, 1, 9}}, /* more runs */
        {{0, WORTH_NEW, 1, 2}, {0, WORTH_NEW, 1, 1}}, /* more recent */
        {{0, WORTH_NEW, 1, 1}, {0, WORTH_NEW, 1, 1}}, /* the name settles a tie */
    };
    char first[] = "a", second[] = "b";
    for (size_t k = 0; k < ARRAY_LEN(better); k++) {
        struct worth_item a = {first,
                               NULL,
                               NULL,
                               better[k][0].count,
                               better[k][0].last_ms,
                               better[k][0].failed,
                               better[k][0].level};
        struct worth_item b = {second,
                               NULL,
                               NULL,
                               better[k][1].count,
                               better[k][1].last_ms,
                               better[k][1].failed,
                               better[k][1].level};
        CHECK(worth_compare(&a, &b) < 0);
        CHECK(worth_compare(&b, &a) > 0);
    }
}

static void test_queue_rules(void)
{
    struct env e;
    struct buf err = BUF_INIT, got = BUF_INIT;
    struct worth_list l = {NULL, 0, 0};
    env_open(&e);
    log_as(e.db, 1, AGENT, SESSION, "jq .a", 0);
    log_as(e.db, 2, AGENT, SESSION, "jq .b", 0);
    log_as(e.db, 3, AGENT, SESSION, "rsync -a x y", 0);
    log_as(e.db, 4, AGENT, "s2", "pv big", 0);
    log_as(e.db, 5, AGENT, "s2", "socat a b", 0);

    /* Entries live in a directory per tool, so this one never queues. */
    log_as(e.db, 6, AGENT, "s3", "café --strong", 0);

    /* A failed draft sinks however often it ran, and a declined signature leaves. */
    CHECK_INT(logdb_draft_failed(e.db, "jq", &err), 0);
    CHECK_INT(logdb_decline(e.db, "socat", 500, &err), 0);
    CHECK_INT(worth_queue(e.db, &e.kbs, &l, &err), 0);
    lines(&l, &got);
    CHECK_STR(got.ptr, "pv\nrsync::-a\njq\n");
    CHECK_INT(l.v[2].failed, 1);
    worth_list_free(&l);

    /* A session counts only its own captures. */
    CHECK_INT(worth_session(e.db, &e.kbs, "s2", &l, &err), 0);
    lines(&l, &got);
    CHECK_STR(got.ptr, "pv\n");
    CHECK_INT(l.v[0].count, 1);

    struct strlist sigs = STRLIST_INIT;
    worth_sigs(&l, &sigs);
    CHECK_INT(sigs.n, 1);
    CHECK_STR(sigs.v[0], "pv");
    strlist_free(&sigs);
    worth_list_free(&l);
    CHECK(l.v == NULL && l.n == 0);

    /* An entry takes its signature out of the queue. */
    struct buf warn = BUF_INIT;
    test_file("kb/rsync/mirror.md", "---\nid: rsync/mirror\ntools: [rsync]\n"
                                    "signatures: [\"rsync::-a\"]\n---\n"
                                    "## Goal\nG\n## Commands\nC\n## Why these flags\nW\n"
                                    "## Gotchas\n- X\n");
    CHECK_INT(kb_reindex(&e.kbs.global, &warn, &err), 0);
    CHECK_INT(worth_queue(e.db, &e.kbs, &l, &err), 0);
    lines(&l, &got);
    CHECK_STR(got.ptr, "pv\njq\n");
    worth_list_free(&l);
    buf_free(&warn);
    buf_free(&err);
    buf_free(&got);
    env_close(&e);
}

static void test_digest_rules(void)
{
    struct env e;
    struct buf err = BUF_INIT, got = BUF_INIT;
    struct worth_list l = {NULL, 0, 0};
    env_open(&e);
    log_as(e.db, 50, AGENT, SESSION, "jq -r old", 0);     /* before the window */
    log_as(e.db, 100, AGENT, SESSION, "jq -r a", 0);      /* the last run that worked */
    log_as(e.db, 200, AGENT, SESSION, "jq -r broken", 1); /* never the example, never counted */
    log_as(e.db, 300, AGENT, SESSION, "pv only-failed", 1);
    log_as(e.db, 400, AGENT, SESSION, "git status", 0); /* everyday */
    log_as(e.db, 500, LOGDB_AGENT_USER, NULL, "socat a b", 0);

    /* A decline gives way to the entry the digest needs, so it does not apply here. */
    log_as(e.db, 600, AGENT, SESSION, "rsync -a x y", 0);
    CHECK_INT(logdb_decline(e.db, "rsync::-a", 700, &err), 0);

    CHECK_INT(worth_digest(e.db, 100, &l, &err), 0);
    lines(&l, &got);
    CHECK_STR(got.ptr, "rsync::-a\njq::-r\n");
    CHECK_STR(l.v[1].example, "jq -r a");
    CHECK_INT(l.v[1].count, 1);
    worth_list_free(&l);
    buf_free(&err);
    buf_free(&got);
    env_close(&e);
}

static void test_errors(void)
{
    struct env e;
    struct buf err = BUF_INIT;
    struct worth_list l = {NULL, 0, 0};
    env_open(&e);
    log_as(e.db, 1, AGENT, SESSION, "jq .a", 0);

    /* Each stage reports through err and leaves a list that frees cleanly. */
    sqlite3_exec(e.db, "DROP TABLE queue_marks", NULL, NULL, NULL);
    CHECK_INT(worth_queue(e.db, &e.kbs, &l, &err), -1);
    CHECK(strstr(err.ptr, "prepare queue") != NULL);
    worth_list_free(&l);

    buf_reset(&err);
    sqlite3_exec(e.db, "DROP TABLE invocations", NULL, NULL, NULL);
    CHECK_INT(worth_digest(e.db, 0, &l, &err), -1);
    CHECK(strstr(err.ptr, "prepare user signatures") != NULL);
    worth_list_free(&l);

    buf_reset(&err);
    sqlite3_exec(e.db, "DROP TABLE temp.documented", NULL, NULL, NULL);
    CHECK_INT(worth_session(e.db, &e.kbs, SESSION, &l, &err), -1);
    CHECK(err.len > 0);
    worth_list_free(&l);
    buf_free(&err);
    env_close(&e);
}

void suite_worth(void)
{
    RUN(test_golden_session);
    RUN(test_everyday_only_session);
    RUN(test_levels);
    RUN(test_local_programs);
    RUN(test_rank);
    RUN(test_queue_rules);
    RUN(test_digest_rules);
    RUN(test_errors);
}
