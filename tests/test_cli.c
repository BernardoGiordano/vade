#include "test.h"

#include "capture.h"
#include "cli.h"
#include "config.h"
#include "digest.h"
#include "entry.h"
#include "harness.h"
#include "hook.h"
#include "install.h"
#include "kb.h"
#include "quiz.h"
#include "sig.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

struct result {
    int rc;
    char *out;
    char *err;
};

static char *slurp(FILE *f)
{
    struct buf b = BUF_INIT;
    rewind(f);
    read_all(f, 1u << 24, &b);
    fclose(f);
    return buf_detach(&b);
}

static struct result cli(const char *input, const char *const *args)
{
    struct result r;
    int argc = 0;
    while (args[argc])
        argc++;
    char **argv = xreallocarray(NULL, (size_t)argc + 1, sizeof *argv);
    for (int k = 0; k < argc; k++)
        argv[k] = xstrdup(args[k]);
    argv[argc] = NULL;

    FILE *in = test_tmpfile(), *out = test_tmpfile(), *err = test_tmpfile();
    if (input)
        fputs(input, in);
    rewind(in);
    r.rc = cli_main(argc, argv, in, out, err);
    fclose(in);
    r.out = slurp(out);
    r.err = slurp(err);
    for (int k = 0; k < argc; k++)
        free(argv[k]);
    free(argv);
    return r;
}

#define CLI(input, ...) cli(input, (const char *const[]){"vade", __VA_ARGS__, NULL})

static void result_free(struct result *r)
{
    free(r->out);
    free(r->err);
}

static void test_help_version(void)
{
    /* vade alone says where things stand; on a fresh home, how to start. */
    const char *home = test_home_begin();
    setenv("CLAUDE_CONFIG_DIR", "cc", 1);
    test_file("cc/.keep", "");
    struct result r = cli(NULL, (const char *const[]){"vade", NULL});
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "vade has nothing yet. Two commands start it:\n"
                     "  vade init               start a knowledge base\n"
                     "  vade setup claude-code  capture the commands Claude Code runs\n");
    CHECK_STR(r.err, "");
    result_free(&r);
    struct buf log = BUF_INIT;
    buf_printf(&log, "%s/log.db", home);
    CHECK(access(log.ptr, F_OK) != 0);
    buf_free(&log);

    r = CLI(NULL, "init");
    result_free(&r);
    r = cli(NULL, (const char *const[]){"vade", NULL});
    CHECK_INT(r.rc, 0);
    CHECK(strncmp(r.out,
                  "capture  nothing captured yet; vade doctor finds a failure\n"
                  "base     no entries yet\n"
                  "queue    nothing to write\n",
                  strlen("capture  nothing captured yet; vade doctor finds a failure\n"
                         "base     no entries yet\n"
                         "queue    nothing to write\n")) == 0);
    CHECK(strstr(r.out, "\ndigest   nothing for ") != NULL);
    CHECK(strstr(r.out, " yet\nquiz     nothing due\n") != NULL);
    result_free(&r);
    unsetenv("CLAUDE_CONFIG_DIR");
    test_home_end();

    static const char *const help[] = {"help", "-h", "--help"};
    for (size_t k = 0; k < ARRAY_LEN(help); k++) {
        r = CLI(NULL, help[k]);
        CHECK_INT(r.rc, 0);
        CHECK(strstr(r.out, "look things up:") != NULL);
        result_free(&r);
    }

    r = CLI(NULL, "--version");
    CHECK_STR(r.out, "vade " VADE_VERSION "\n");
    result_free(&r);

    r = CLI(NULL, "--frob");
    CHECK_INT(r.rc, 2);
    CHECK(strstr(r.err, "unknown option '--frob'") != NULL);
    result_free(&r);
}

static void test_sig(void)
{
    struct result r = CLI(NULL, "sig", "git", "merge", "--no-ff", "main");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "git merge --no-ff main\n  git:merge:--no-ff  git merge --no-ff main\n");
    result_free(&r);

    r = CLI(NULL, "sig", "pass show github");
    CHECK_STR(r.out, "dropped: the command matches the denylist and is never logged\n");
    result_free(&r);

    r = CLI(NULL, "sig");
    CHECK_INT(r.rc, 2);
    result_free(&r);
}

static void test_capture_and_new(void)
{
    test_home_begin();
    struct result r = CLI(NULL, "new");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "Nothing queued: vade has captured no commands yet. Run 'vade doctor' to see "
                     "why.\n");
    result_free(&r);

    /* A log that holds only what is not worth an entry says so. */
    r = CLI("{\"command\": \"cd /tmp\"}", "capture");
    result_free(&r);
    r = CLI(NULL, "new");
    CHECK_STR(r.out, "Nothing queued: vade has captured 1 command, and each has an entry, was "
                     "declined or is not worth one.\n");
    result_free(&r);

    r = CLI("{\"command\": \"git merge --no-ff main\", \"timestamp\": 1762437120}", "capture");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.err, "");
    result_free(&r);
    r = CLI("{\"command\": \"cd /x && git gc && ls -la\", \"timestamp\": 1762437180}", "capture");
    CHECK_INT(r.rc, 0);
    result_free(&r);

    r = CLI(NULL, "new");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out,
              "COUNT  LAST SEEN         REASON       SIGNATURE          EXAMPLE\n"
              "    1  2025-11-06 13:53  new command  git:gc             git gc\n"
              "    1  2025-11-06 13:52  new command  git:merge:--no-ff  git merge --no-ff main\n");
    result_free(&r);

    r = CLI(NULL, "new", "-n", "1");
    CHECK(strstr(r.out, "git:gc") != NULL);
    CHECK(strstr(r.out, "git:merge") == NULL);
    result_free(&r);

    r = CLI(NULL, "new", "--all");
    CHECK(strstr(r.out, "git:merge") != NULL);
    result_free(&r);

    static const char *const bad[][2] = {
        {"-n", "0"}, {"-n", "x"}, {"-n", "99999999999999999999"}, {"--bogus", NULL}};
    for (size_t k = 0; k < ARRAY_LEN(bad); k++) {
        r = cli(NULL, (const char *const[]){"vade", "new", bad[k][0], bad[k][1], NULL});
        CHECK_INT(r.rc, 2);
        result_free(&r);
    }
    test_home_end();
}

static void test_examples(void)
{
    struct buf cmd = BUF_INIT, json = BUF_INIT;
    test_home_begin();

    /* "pcre " then two-byte characters: the 72-byte cut lands inside one. */
    buf_puts(&cmd, "pcre ");
    for (int i = 0; i < 60; i++)
        buf_puts(&cmd, "\xc3\xa9");
    buf_printf(&json, "{\"command\": \"%s\"}", cmd.ptr);
    struct result r = CLI(json.ptr, "capture");
    CHECK_INT(r.rc, 0);
    result_free(&r);

    r = CLI("{\"command\": \"grepx 'a\\nb'\"}", "capture");
    result_free(&r);

    r = CLI(NULL, "new");
    CHECK(strstr(r.out, "\xc3\xa9...\n") != NULL);
    CHECK(strstr(r.out, "grepx 'a b'") != NULL);
    result_free(&r);

    buf_free(&cmd);
    buf_free(&json);
    test_home_end();
}

static void test_error_paths(void)
{
    test_home_begin();
    struct result r = CLI("not json", "capture");
    CHECK_INT(r.rc, 1);
    CHECK_STR(r.err, "vade: capture: input is not valid JSON\n");
    result_free(&r);

    char *big = xmalloc(CAPTURE_MAX_INPUT + 2);
    memset(big, ' ', CAPTURE_MAX_INPUT + 1);
    big[CAPTURE_MAX_INPUT + 1] = '\0';
    r = CLI(big, "capture");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "over") != NULL);
    result_free(&r);
    free(big);

    sqlite3 *db;
    struct buf err = BUF_INIT;
    capture_open(&db, &err);

    /* A view named invocations opens cleanly, then refuses writes and the queue's query. */
    sqlite3_exec(db,
                 "DROP TABLE invocations; CREATE TABLE elsewhere (fine, coarse);"
                 " CREATE INDEX invocations_fine ON elsewhere (fine);"
                 " CREATE INDEX invocations_coarse ON elsewhere (coarse);"
                 " CREATE VIEW invocations AS SELECT 1 AS x",
                 NULL, NULL, NULL);
    sqlite3_close(db);
    r = CLI("{\"command\": \"ls\"}", "capture");
    CHECK_INT(r.rc, 1);
    result_free(&r);
    r = CLI(NULL, "new");
    CHECK_INT(r.rc, 1);
    result_free(&r);
    buf_free(&err);
    test_home_end();

    setenv("VADE_HOME", "/dev/null/vade", 1);
    r = CLI(NULL, "new");
    CHECK_INT(r.rc, 1);
    result_free(&r);
    unsetenv("VADE_HOME");
}

static void test_ignored(void)
{
    CHECK(sig_trivial("cd"));
    CHECK(sig_trivial("echo"));
    CHECK(!sig_trivial("git"));
}

static const char merge_entry[] = "---\n"
                                  "id: git/merge-branch\n"
                                  "tools: [git]\n"
                                  "aliases: [merge two branches]\n"
                                  "signatures: [git:merge, git:merge:--no-ff]\n"
                                  "---\n"
                                  "## Goal\nBring main into a feature branch.\n\n"
                                  "## Commands\ngit merge --no-ff main\n\n"
                                  "## Why these flags\n`--no-ff` keeps a merge commit.\n\n"
                                  "## Gotchas\n- Conflicts.\n";

static const char drafted[] = "---\n"
                              "id: git/push-branch\n"
                              "tools: [git]\n"
                              "aliases: [publish a branch]\n"
                              "---\n"
                              "## Goal\nPublish.\n\n"
                              "## Commands\ngit push -u origin <branch>\n\n"
                              "## Why these flags\n`-u` sets the upstream.\n\n"
                              "## Gotchas\n- Rejected pushes.\n";

/* Name a model in config.toml, and answer for it with the in-memory one. */
static struct fake_model *use_model(void)
{
    test_file("config.toml", "model = \"exec:fake\"\n");
    return test_model_begin();
}

static void test_init_and_index(void)
{
    const char *home = test_home_begin();
    struct result r = CLI(NULL, "index");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "run 'vade init'") != NULL);
    result_free(&r);

    r = CLI(NULL, "init");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "Knowledge base ready in") != NULL);
    result_free(&r);
    struct buf p = BUF_INIT;
    buf_printf(&p, "%s/config.toml", home);
    char *cfg = test_slurp(p.ptr);
    CHECK_STR(cfg, config_template);
    free(cfg);

    /* A fresh repository ignores what a Markdown viewer or an editor leaves in it. */
    struct buf files = BUF_INIT, gerr = BUF_INIT;
    static const char *const ls_files[] = {"ls-files", NULL};
    int status;
    buf_reset(&p);
    buf_printf(&p, "%s/kb", home);
    CHECK_INT(kb_git_run(p.ptr, ls_files, 0, &files, &status, &gerr), 0);
    CHECK_STR(files.ptr, ".gitignore\nREADME.md\nindex.tsv\n");
    buf_puts(&p, "/.gitignore");
    char *ignore = test_slurp(p.ptr);
    CHECK(ignore && strstr(ignore, ".obsidian/\n") != NULL);
    free(ignore);
    buf_free(&files);
    buf_free(&gerr);

    r = CLI(NULL, "init");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "already exists") != NULL);
    result_free(&r);

    static const char *const bad[][3] = {{"init", "--project", "url"}, {"init", "--bogus", NULL}};
    for (size_t k = 0; k < ARRAY_LEN(bad); k++) {
        r = cli(NULL, (const char *const[]){"vade", bad[k][0], bad[k][1], bad[k][2], NULL});
        CHECK_INT(r.rc, 2);
        result_free(&r);
    }

    test_file("kb/git/merge-branch.md", merge_entry);
    test_file("kb/git/broken.md", "nope\n");
    r = CLI(NULL, "index");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "indexed 1 entry in") != NULL);
    CHECK(strstr(r.err, "skipped") != NULL);
    result_free(&r);

    r = CLI(NULL, "init", "--project");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "Project knowledge base ready") != NULL);
    result_free(&r);
    r = CLI(NULL, "init", "--project");
    CHECK_INT(r.rc, 1);
    result_free(&r);
    r = CLI(NULL, "index");
    CHECK(strstr(r.out, "indexed 0 entries in") != NULL);
    result_free(&r);

    /* Cloning: the base just built is a repository with one commit. */
    struct buf src = BUF_INIT;
    buf_printf(&src, "%s/kb", home);
    setenv("VADE_HOME", "", 1);
    char *h = getenv("HOME") ? xstrdup(getenv("HOME")) : NULL;
    unsetenv("HOME");
    r = CLI(NULL, "init");
    CHECK_INT(r.rc, 1);
    result_free(&r);
    if (h)
        setenv("HOME", h, 1);
    free(h);
    buf_reset(&p);
    buf_printf(&p, "%s/second", home);
    setenv("VADE_HOME", p.ptr, 1);
    r = CLI(NULL, "init", src.ptr);
    CHECK_INT(r.rc, 0);
    result_free(&r);
    buf_puts(&p, "/kb/README.md");
    CHECK(access(p.ptr, F_OK) == 0);
    buf_reset(&p);
    buf_printf(&p, "%s/third", home);
    setenv("VADE_HOME", p.ptr, 1);
    r = CLI(NULL, "init", "/dev/null/no-repo");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "git clone") != NULL);
    result_free(&r);
    setenv("VADE_HOME", "/dev/null/vade", 1);
    r = CLI(NULL, "init");
    CHECK_INT(r.rc, 1);
    result_free(&r);
    setenv("VADE_HOME", home, 1);

    buf_free(&src);
    buf_free(&p);
    test_home_end();
}

/* config.toml's kb puts the global base in a notes vault, which vade writes and never commits. */
static void test_init_in_vault(void)
{
    const char *home = test_home_begin();
    char *saved = getenv("HOME") ? xstrdup(getenv("HOME")) : NULL;
    struct buf vault = BUF_INIT, p = BUF_INIT, e = BUF_INIT, out = BUF_INIT;
    static const char *const commits[] = {"rev-list", "--all", "--count", NULL};
    int status;
    setenv("HOME", home, 1);
    buf_printf(&vault, "%s/Notes", home);
    buf_printf(&p, "%s/vade", vault.ptr);
    CHECK_INT(mkdir_p(p.ptr, 0755), 0);
    CHECK_INT(kb_git_init(vault.ptr, &e), 0);
    test_file("config.toml", "kb = \"~/Notes/vade\"\n");

    /* The folder may exist already, empty, as a notes app makes it. */
    struct result r = CLI(NULL, "init");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "inside the repository at ") != NULL);
    CHECK(strstr(r.out, "leaves committing them to you") != NULL);
    result_free(&r);
    buf_puts(&p, "/index.tsv");
    CHECK(access(p.ptr, F_OK) == 0);
    buf_reset(&p);
    buf_printf(&p, "%s/vade/.git", vault.ptr);
    CHECK(access(p.ptr, F_OK) != 0);
    buf_reset(&p);
    buf_printf(&p, "%s/vade/.gitignore", vault.ptr);
    CHECK(access(p.ptr, F_OK) != 0);
    CHECK_INT(kb_git_run(vault.ptr, commits, 0, &out, &status, &e), 0);
    CHECK_STR(out.ptr, "0\n");

    /* Entries land there and are looked up from anywhere, and the vault's history stays its
       owner's. */
    test_file("Notes/vade/git/merge-branch.md", merge_entry);
    r = CLI(NULL, "index");
    CHECK_INT(r.rc, 0);
    result_free(&r);
    r = CLI(NULL, "merge", "two", "branches");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "git/merge-branch") != NULL);
    result_free(&r);
    buf_reset(&out);
    CHECK_INT(kb_git_run(vault.ptr, commits, 0, &out, &status, &e), 0);
    CHECK_STR(out.ptr, "0\n");

    /* A folder with something in it is not taken over. */
    r = CLI(NULL, "init");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "/Notes/vade already exists") != NULL);
    result_free(&r);

    /* Nor is one that is not a folder, or one config.toml cannot name. */
    test_file("config.toml", "kb = \"~/Notes/today.md\"\n");
    test_file("Notes/today.md", "# Today\n");
    r = CLI(NULL, "init");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "already exists") != NULL);
    result_free(&r);
    test_file("config.toml", "kb = \"Notes/vade\"\n");
    r = CLI(NULL, "init");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "kb must be an absolute path: Notes/vade") != NULL);
    result_free(&r);

    if (saved)
        setenv("HOME", saved, 1);
    free(saved);
    buf_free(&vault);
    buf_free(&p);
    buf_free(&e);
    buf_free(&out);
    test_home_end();
}

static void test_words_that_name_commands(void)
{
    const struct {
        const char *const *args;
        const char *query;
    } queries[] = {
        {(const char *const[]){"vade", "index", "a", "file", NULL}, "index a file"},
        {(const char *const[]){"vade", "sync", "a", "fork", NULL}, "sync a fork"},
        {(const char *const[]){"vade", "capture", "traffic", NULL}, "capture traffic"},
        {(const char *const[]){"vade", "version", "bump", NULL}, "version bump"},
        {(const char *const[]){"vade", "help", "wanted", NULL}, "help wanted"},
        {(const char *const[]){"vade", "add", "a", "remote", NULL}, "add a remote"},
        {(const char *const[]){"vade", "add", "remote", NULL}, "add remote"},
        {(const char *const[]){"vade", "init", "a", "repo", NULL}, "init a repo"},
        {(const char *const[]){"vade", "init", "repo", NULL}, "init repo"},
        {(const char *const[]){"vade", "new", "widget", NULL}, "new widget"},
        {(const char *const[]){"vade", "write", "a", "test", NULL}, "write a test"},
        {(const char *const[]){"vade", "write", "unit", "tests", NULL}, "write unit tests"},
        {(const char *const[]){"vade", "digest", "a", "file", NULL}, "digest a file"},
        {(const char *const[]){"vade", "quiz", "me", NULL}, "quiz me"},
        {(const char *const[]){"vade", "mcp", "server", NULL}, "mcp server"},
        {(const char *const[]){"vade", "setup", "a", "server", NULL}, "setup a server"},
        {(const char *const[]){"vade", "hook", "a", "script", NULL}, "hook a script"},
        {(const char *const[]){"vade", "completion", "of", "words", NULL}, "completion of words"},
        {(const char *const[]){"vade", "shell-init", "a", "file", NULL}, "shell-init a file"},
        {(const char *const[]){"vade", "why", "does", "it", "fail", NULL}, "why does it fail"},
        {(const char *const[]){"vade", "sig", "of", "a", "process", NULL}, "sig of a process"},
        {(const char *const[]){"vade", "--", "index", NULL}, "index"},
    };
    test_home_begin();
    struct result r = CLI(NULL, "init");
    result_free(&r);
    r = CLI(merge_entry, "add");
    result_free(&r);
    for (size_t k = 0; k < ARRAY_LEN(queries); k++) {
        struct buf want = BUF_INIT;
        buf_printf(&want, "No entry matches '%s'.\n", queries[k].query);
        r = cli(NULL, queries[k].args);
        if (r.rc != 1 || strcmp(r.out, "") != 0 || strcmp(r.err, want.ptr) != 0)
            test_fail(__FILE__, __LINE__, "'%s': rc %d out '%s' err '%s'", queries[k].query, r.rc,
                      r.out, r.err);
        result_free(&r);
        buf_free(&want);
    }

    /* A query that holds entry words finds them. */
    r = CLI(NULL, "new", "branch");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "# git/merge-branch") != NULL);
    result_free(&r);

    /* Arguments that fit a command still reach it. */
    test_file("plain", "---\nid: git/rebase-onto\ntools: [git]\nsignatures: [git:rebase]\n---\n"
                       "## Goal\nG\n## Commands\nC\n## Why these flags\nW\n## Gotchas\n- G\n");
    r = CLI(NULL, "add", "plain");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "added      git/rebase-onto") != NULL);
    result_free(&r);
    r = CLI(NULL, "write", "jq");
    CHECK(strstr(r.err, "vade: no model is configured") != NULL);
    result_free(&r);

    /* An option right after the word shows the command was meant. */
    static const char *const usage[][3] = {
        {"index", "--frob", NULL},   {"capture", "--frob", NULL}, {"new", "-n", "x"},
        {"version", "--frob", NULL}, {"add", "--frob", NULL},
    };
    for (size_t k = 0; k < ARRAY_LEN(usage); k++) {
        r = cli(NULL, (const char *const[]){"vade", usage[k][0], usage[k][1], usage[k][2], NULL});
        if (strstr(r.err, "No entry matches"))
            test_fail(__FILE__, __LINE__, "%s %s: read as a query", usage[k][0], usage[k][1]);
        result_free(&r);
    }
    r = CLI(NULL, "index", "--frob");
    CHECK_INT(r.rc, 2);
    CHECK_STR(r.err, "vade: unknown option '--frob'\nusage: vade index\n");
    result_free(&r);
    r = CLI(NULL, "capture", "--frob");
    CHECK_INT(r.rc, 2);
    CHECK_STR(r.err, "vade: unknown option '--frob'\nusage: vade capture\n");
    result_free(&r);
    test_home_end();
}

static void test_query(void)
{
    test_home_begin();
    struct result r = CLI(NULL, "merge", "branches");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "no knowledge base yet") != NULL);
    result_free(&r);

    r = CLI(NULL, "init");
    result_free(&r);
    r = CLI(merge_entry, "add");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "added      git/merge-branch") != NULL);
    result_free(&r);
    r = CLI("---\nid: git/rebase-onto\ntools: [git]\naliases: [move a branch]\n"
            "signatures: [git:rebase]\n---\n## Goal\nReplay a feature branch.\n"
            "## Commands\ngit rebase --onto <base>\n## Why these flags\nW\n## Gotchas\n- G\n",
            "add", "-");
    CHECK_INT(r.rc, 0);
    result_free(&r);

    const struct {
        const char *const *args;
        int rc;
        const char *out; /* substring of stdout */
    } cases[] = {
        {(const char *const[]){"vade", "git", "merge", "--no-ff", "x", NULL}, 0,
         "\n\nBring main into a feature branch.\n\n```sh\ngit merge --no-ff main\n```\n\n"
         "- `--no-ff` keeps a merge commit.\n\n## Gotchas\n\n- Conflicts.\n"},
        {(const char *const[]){"vade", "git merge x && git rebase y", NULL}, 0,
         "\n\n# git/rebase-onto\n"},
        {(const char *const[]){"vade", "merge two branches", NULL}, 0,
         "Bring main into a feature branch."},
        {(const char *const[]){"vade", "feature", "branch", NULL}, 0,
         "Several entries match 'feature branch':\n  1  git/merge-branch  merge two branches\n"
         "  2  git/rebase-onto   move a branch\n"},
        {(const char *const[]){"vade", "--full", "git/merge-branch", NULL}, 0,
         "\n\n## Goal\nBring main into a feature branch.\n\n## Commands\n```sh\n"
         "git merge --no-ff main\n```\n\n## Why these flags\n"},
        {(const char *const[]){"vade", "--raw", "--", "git/merge-branch", NULL}, 0,
         "---\nid: git/merge-branch\ntools: [git]\n"},
        {(const char *const[]){"vade", "--full", NULL}, 2, ""},
        {(const char *const[]){"vade", "--", "new", NULL}, 1, ""},
        {(const char *const[]){"vade", "--", NULL}, 2, ""},
        {(const char *const[]){"vade", "frobnicate", NULL}, 1, ""},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        r = cli(NULL, cases[k].args);
        if (r.rc != cases[k].rc || !strstr(r.out, cases[k].out))
            test_fail(__FILE__, __LINE__, "case %zu: rc %d out '%s' err '%s'", k, r.rc, r.out,
                      r.err);
        result_free(&r);
    }

    /* A short phrase answers without teaching the entry anything. */
    r = CLI(NULL, "replay", "feature");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "# git/rebase-onto") != NULL);
    CHECK_STR(r.err, "");
    result_free(&r);

    /* A tier-3 hit on every word of a longer phrase teaches the entry that phrasing. */
    r = CLI(NULL, "replay", "feature", "branch");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "# git/rebase-onto") != NULL);
    CHECK(strstr(r.err, "'replay feature branch' is now an alias of git/rebase-onto") != NULL);
    result_free(&r);
    r = CLI(NULL, "index");
    result_free(&r);
    r = CLI(NULL, "replay", "feature", "branch");
    CHECK_STR(r.err, "");
    result_free(&r);

    /* A near hit says what it matched on before it prints. */
    r = CLI(NULL, "git", "merge", "--squash", "x");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "# git/merge-branch") != NULL);
    CHECK_STR(r.err,
              "No entry covers 'git merge --squash x' exactly; this only matches on git:merge.\n");
    result_free(&r);

    /* A project entry shadows the global one with the same id. */
    r = CLI(NULL, "init", "--project");
    result_free(&r);
    r = CLI("---\nid: git/merge-branch\ntools: [git]\nsignatures: [git:merge]\n---\n"
            "## Goal\nProject way.\n## Commands\nC\n## Why these flags\nW\n## Gotchas\n- G\n",
            "add", "--project");
    CHECK_INT(r.rc, 0);
    result_free(&r);
    r = CLI(NULL, "git", "merge");
    CHECK(strstr(r.out, "Project way.") != NULL);
    CHECK(strstr(r.out, "project vade-test-") != NULL);
    result_free(&r);

    r = CLI(NULL, "add", "/dev/null/missing.md");
    CHECK_INT(r.rc, 1);
    result_free(&r);
    r = CLI("garbage", "add");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "vade: an entry starts with") != NULL);
    result_free(&r);
    r = CLI(NULL, "add", "--frob");
    CHECK_INT(r.rc, 2);
    result_free(&r);
    char *big = xmalloc(ENTRY_MAX_SIZE + 2);
    memset(big, 'x', ENTRY_MAX_SIZE + 1);
    big[ENTRY_MAX_SIZE + 1] = '\0';
    r = CLI(big, "add");
    CHECK(strstr(r.err, "too large") != NULL);
    result_free(&r);
    free(big);
    test_home_end();
}

static void test_write_and_why(void)
{
    test_home_begin();
    struct result r = CLI(NULL, "init");
    result_free(&r);
    r = CLI(merge_entry, "add");
    result_free(&r);
    r = CLI("{\"command\": \"git push --force-with-lease origin topic\", \"session_id\": \"s1\"}",
            "capture");
    result_free(&r);
    r = CLI("{\"command\": \"git merge --no-ff topic && git gc\", \"session_id\": \"s2\"}",
            "capture");
    result_free(&r);

    /* The documented signature has left the queue. */
    r = CLI(NULL, "new");
    CHECK(strstr(r.out, "git:push:--force-with-lease") != NULL);
    CHECK(strstr(r.out, "git:merge:--no-ff") == NULL);
    result_free(&r);

    r = CLI(NULL, "write");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "no model is configured") != NULL);
    result_free(&r);

    /* why without a model: what is documented prints, the rest is named. */
    r = CLI(NULL, "why", "git merge --no-ff x; git merge --squash y; git log --oneline; cd /");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.out, "# git/merge-branch\n\n") != NULL);
    CHECK(strstr(r.out, "\n> global, verified ") != NULL);
    CHECK(strstr(r.out, "\n\n```sh\ngit merge --no-ff main\n```\n\n- `--no-ff` keeps a merge "
                        "commit.\n") != NULL);
    CHECK(strstr(r.out, "## Gotchas") == NULL);
    CHECK(strstr(r.err, "git:merge:--squash has no entry (git/merge-branch covers its other "
                        "flags)") != NULL);
    CHECK(strstr(r.err, "git:log:--oneline has no entry; set model") != NULL);
    result_free(&r);

    struct fake_model *model = use_model();
    model->reply = drafted;
    r = CLI(NULL, "write", "--session", "s1");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "created    git/push-branch               git:push:--force-with-lease\n");
    result_free(&r);
    r = CLI(NULL, "write");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "git:gc") != NULL);
    result_free(&r);
    r = CLI(NULL, "write", "--all");
    CHECK_STR(r.out, "Nothing to write: the queue is empty.\n");
    result_free(&r);
    r = CLI(NULL, "write", "git:merge:--no-ff");
    CHECK_STR(r.out, "known      git/merge-branch              git:merge:--no-ff\n");
    result_free(&r);
    r = CLI(NULL, "write", "never:seen");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "never:seen is not in the log") != NULL);
    result_free(&r);

    /* why drafts what is missing, then prints it. */
    model->reply = "NO VARIATION\n";
    r = CLI(NULL, "why", "git merge --squash y");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.err, "drafting git:merge:--squash with the model command") != NULL);
    CHECK(strstr(r.err, "noted      git/merge-branch              git:merge:--squash") != NULL);
    CHECK(strstr(r.out, "# git/merge-branch") != NULL);
    result_free(&r);
    r = CLI(NULL, "--raw", "git/merge-branch");
    CHECK(strstr(r.out, "git:merge:--squash]") != NULL);
    result_free(&r);

    model->reply = "not an entry";
    r = CLI(NULL, "why", "tar xzf a.tgz");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "the model's reply is not an entry") != NULL);
    result_free(&r);
    r = CLI("{\"command\": \"tar xzf a.tgz\"}", "capture");
    result_free(&r);
    r = CLI(NULL, "write", "-n", "5");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "vade: tar::-f,-x,-z: the model's reply is not an entry") != NULL);
    result_free(&r);

    const struct {
        const char *const *args;
        int rc;
        const char *err;
    } cases[] = {
        {(const char *const[]){"vade", "why", NULL}, 2, "usage: vade why"},
        {(const char *const[]){"vade", "why", "pass show github", NULL}, 1, "denylist"},
        {(const char *const[]){"vade", "why", "cd /tmp", NULL}, 0, "nothing in that command"},
        {(const char *const[]){"vade", "why", "--project", "ls", NULL}, 1,
         "no project knowledge base here"},
        {(const char *const[]){"vade", "write", "-n", "0", NULL}, 2, "-n needs a positive"},
        {(const char *const[]){"vade", "write", "-n", "99999999999999999999", NULL}, 2,
         "-n needs a positive"},
        {(const char *const[]){"vade", "write", "--bogus", NULL}, 2, "unknown option '--bogus'"},
        {(const char *const[]){"vade", "write", "--project", NULL}, 1,
         "no project knowledge base here"},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        r = cli(NULL, cases[k].args);
        if (r.rc != cases[k].rc || !strstr(r.err, cases[k].err))
            test_fail(__FILE__, __LINE__, "case %zu: rc %d err '%s'", k, r.rc, r.err);
        result_free(&r);
    }

    test_file("config.toml", "model = \"nonsense\"\n");
    r = CLI(NULL, "write");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "config.toml: model 'nonsense' must start with") != NULL);
    result_free(&r);
    test_file("config.toml", "model = 3\n");
    r = CLI(NULL, "git", "merge");
    CHECK_INT(r.rc, 1);
    result_free(&r);
    test_home_end();
}

/* Integrations ---------------------------------------------------------------- */

static long long count(const char *sql)
{
    sqlite3 *db = NULL;
    sqlite3_stmt *st = NULL;
    struct buf err = BUF_INIT;
    long long n = -1;
    if (capture_open(&db, &err) == 0 && sqlite3_prepare_v2(db, sql, -1, &st, NULL) == SQLITE_OK &&
        sqlite3_step(st) == SQLITE_ROW)
        n = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    sqlite3_close(db);
    buf_free(&err);
    return n;
}

/* Detached hooks land asynchronously; give one up to 15 seconds on a busy machine. */
static long long wait_count(const char *sql, long long want)
{
    long long n = 0;
    for (int i = 0; i < 300 && n != want; i++) {
        struct timespec ts = {0, 50 * 1000 * 1000};
        nanosleep(&ts, NULL);
        n = count(sql);
    }
    return n;
}

static char *wait_file(const char *path, const char *needle)
{
    char *text = NULL;
    for (int i = 0; i < 300; i++) {
        free(text);
        text = test_slurp(path);
        if (text && strstr(text, needle))
            break;
        struct timespec ts = {0, 50 * 1000 * 1000};
        nanosleep(&ts, NULL);
    }
    return text;
}

/* A script that stands in for a program, executable, in the fixture home. */
static void script(const char *rel, const char *text)
{
    chmod(test_file(rel, text), 0755);
}

/* vade wrap, from a vade whose vade-sh is the fixture's. */
#define WRAP(vade, ...) cli(NULL, (const char *const[]){vade, "wrap", __VA_ARGS__, NULL})

static void test_wrap(void)
{
    const char *home = test_home_begin();
    char *path_was = xstrdup(getenv("PATH"));
    char *shell_was = xstrdup(getenv("SHELL") ? getenv("SHELL") : "/bin/sh");
    struct buf vade = BUF_INIT, lonely = BUF_INIT, path = BUF_INIT;
    buf_printf(&vade, "%s/bin/vade", home);
    buf_printf(&lonely, "%s/elsewhere/vade", home);
    buf_printf(&path, "%s/bin:/usr/bin:/bin", home);
    setenv("PATH", path.ptr, 1);
    setenv("SHELL", "/bin/sh", 1);
    script("bin/vade-sh", "#!/bin/sh\nexec /bin/sh \"$@\"\n");
    script("bin/goose", "#!/bin/sh\nprintf '%s %s' \"$VADE_AGENT\" \"$*\" > seen\nexit 7\n");

    static const char *const bad[][3] = {
        {"--agent", NULL},
        {"--bogus", "goose", NULL},
        {"--agent", "", "goose"},
        {"--", NULL},
    };
    for (size_t k = 0; k < ARRAY_LEN(bad); k++) {
        struct result r = WRAP(vade.ptr, bad[k][0], bad[k][1], bad[k][2]);
        CHECK_INT(r.rc, 2);
        CHECK(strstr(r.err, "usage: vade wrap [--agent NAME] <program>") != NULL);
        result_free(&r);
    }
    struct result r = cli(NULL, (const char *const[]){vade.ptr, "wrap", NULL});
    CHECK_INT(r.rc, 2);
    result_free(&r);
    r = WRAP(vade.ptr, "--help");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "--agent NAME") != NULL);
    result_free(&r);

    /* An agent with a row captures through its hooks, so a wrap would log it twice. */
    test_file("config.toml", "codex = \"/opt/my-codex\"\n");
    static const struct {
        const char *args[3];
        const char *want;
    } refused[] = {
        {{"--", "claude", NULL},
         "Claude Code reports through its hooks; run 'vade setup "
         "claude-code'"},
        {{"--agent", "pi", "goose"}, "vade setup pi"},
        {{"--", "my-codex", NULL}, "vade setup codex"},
        {{"--agent", "user", "goose"}, "the agent name user means the commands you type"},
    };
    for (size_t k = 0; k < ARRAY_LEN(refused); k++) {
        r = WRAP(vade.ptr, refused[k].args[0], refused[k].args[1], refused[k].args[2]);
        CHECK_INT(r.rc, 2);
        CHECK(strstr(r.err, refused[k].want) != NULL);
        result_free(&r);
    }
    unlink("config.toml");
    CHECK(access("seen", F_OK) != 0);

    /* No shim means nothing could capture, so the agent does not start. */
    setenv("PATH", "/nonexistent", 1);
    r = WRAP(lonely.ptr, "--", "goose");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "no vade-sh beside ") != NULL);
    result_free(&r);
    setenv("PATH", path.ptr, 1);
    CHECK(access("seen", F_OK) != 0);

    r = WRAP(vade.ptr, "--", "vade-test-no-such-program");
    CHECK_INT(r.rc, 127);
    result_free(&r);

    /* The first word must be a program; anything else is a lookup, and starts nothing. */
    r = CLI(NULL, "wrap", "the", "tests");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "vade init") != NULL);
    result_free(&r);
    r = CLI(NULL, "wrap", "bin");
    CHECK(strstr(r.err, "usage:") == NULL);
    CHECK(strstr(r.err, "vade init") != NULL);
    result_free(&r);

    setenv("VADE_DISABLE", "1", 1);
    r = WRAP(vade.ptr, "--agent", "gander", "--", "goose", "quiet");
    CHECK_INT(r.rc, 7);
    CHECK_STR(r.err, "");
    char *seen = test_slurp("seen");
    CHECK_STR(seen, "gander quiet");
    free(seen);
    result_free(&r);
    CHECK_INT(count("SELECT COUNT(*) FROM wraps"), 0);
    unsetenv("VADE_DISABLE");

    /* The agent's arguments and status pass through, and nothing reaching vade-sh is reported. */
    r = WRAP(vade.ptr, "goose", "now", "--fast");
    CHECK_INT(r.rc, 7);
    CHECK_STR(r.out, "");
    CHECK(strstr(r.err, "vade: captured nothing from goose; if it ran commands, it does not read "
                        "$SHELL") != NULL);
    result_free(&r);
    seen = test_slurp("seen");
    CHECK_STR(seen, "goose now --fast");
    free(seen);
    CHECK(getenv("VADE_AGENT") == NULL);
    CHECK_STR(getenv("SHELL"), "/bin/sh");
    CHECK_INT(
        count("SELECT COUNT(*) FROM wraps WHERE agent = 'goose' AND session_id LIKE 'wrap-%'"), 1);
    char *log = wait_file("authoring.log", "vade: no knowledge base yet");
    CHECK(log && strstr(log, " session wrap-"));
    free(log);

    /* The worker's own door, which vade wrap uses. */
    r = CLI("", "hook", "wrap", "--session", "w1", "--cwd", home);
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.err, "");
    result_free(&r);
    log = wait_file("authoring.log", " session w1\nvade: no knowledge base yet");
    CHECK(log && strstr(log, " session w1\n"));
    free(log);
    test_home_end();

    /* A log that cannot open costs the agent nothing, and doctor finds it in errors.log. */
    home = test_home_begin();
    buf_reset(&vade);
    buf_reset(&path);
    buf_printf(&vade, "%s/bin/vade", home);
    buf_printf(&path, "%s/bin:/usr/bin:/bin", home);
    setenv("PATH", path.ptr, 1);
    script("bin/vade-sh", "#!/bin/sh\nexec /bin/sh \"$@\"\n");
    script("bin/goose", "#!/bin/sh\nexit 7\n");
    test_file("kb/index.tsv", KB_INDEX_HEADER "\n");
    mkdir("log.db", 0700);
    r = WRAP(vade.ptr, "goose");
    CHECK_INT(r.rc, 7);
    CHECK(strstr(r.err, "captured nothing") == NULL);
    result_free(&r);
    log = wait_file("errors.log", "vade hook wrap: session-end authoring failed");
    CHECK(log && strstr(log, "vade hook wrap: session-end authoring failed"));
    CHECK(log && strstr(log, "vade wrap: "));
    free(log);

    setenv("PATH", path_was, 1);
    setenv("SHELL", shell_was, 1);
    free(path_was);
    free(shell_was);
    buf_free(&vade);
    buf_free(&lonely);
    buf_free(&path);
    test_home_end();
}

static void test_hook(void)
{
    test_home_begin();
    static const char *const bad[][4] = {
        {"hook", NULL},
        {"hook", "cursor", NULL},
        {"hook", "claude-code", "--exit-code", "1"},
        {"hook", "shell", "--exit-code", "x"},
        {"hook", "shell", "--no-agent", NULL},
        {"hook", "wrap", NULL},
        {"hook", "wrap", "--session", "../x"},
        {"hook", "wrap", "--exit-code", "1"},
        {"hook", "contract", "--no-agent", NULL},
        {"hook", "contract", "--session", "s1"},
    };
    for (size_t k = 0; k < ARRAY_LEN(bad); k++) {
        struct result r = cli(
            NULL, (const char *const[]){"vade", bad[k][0], bad[k][1], bad[k][2], bad[k][3], NULL});
        CHECK_INT(r.rc, 0);
        CHECK(strstr(r.err, "usage: vade hook claude-code") != NULL);
        result_free(&r);
    }
    char *log = test_slurp("errors.log");
    CHECK(log && strstr(log, "vade hook: unknown adapter or argument"));
    free(log);

    setenv("VADE_DISABLE", "1", 1);
    struct result r = CLI("ls -1 /disabled\n", "hook", "shell");
    CHECK_INT(r.rc, 0);
    result_free(&r);
    unsetenv("VADE_DISABLE");

    r = CLI(
        "{\"session_id\": \"s1\", \"cwd\": \"/src\", \"hook_event_name\": \"PostToolUseFailure\","
        " \"tool_name\": \"Bash\", \"tool_input\": {\"command\": \"make -j4 test\"},"
        " \"error\": \"Exit code 2\\nfailed\"}",
        "hook", "claude-code");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "");
    CHECK_STR(r.err, "");
    result_free(&r);
    CHECK_INT(wait_count("SELECT COUNT(*) FROM captures WHERE agent = 'claude-code' AND"
                         " session_id = 's1' AND cwd = '/src' AND exit_code = 2",
                         1),
              1);

    r = CLI("git log --oneline -3\n", "hook", "shell", "--exit-code", "141", "--cwd", "/w",
            "--session", "tty1");
    CHECK_INT(r.rc, 0);
    result_free(&r);
    CHECK_INT(wait_count("SELECT COUNT(*) FROM captures WHERE agent = 'user' AND exit_code = 141"
                         " AND cwd = '/w' AND session_id = 'tty1' AND"
                         " command = 'git log --oneline -3'",
                         1),
              1);
    r = CLI("uname -m\n", "hook", "shell");
    result_free(&r);
    CHECK_INT(wait_count("SELECT COUNT(*) FROM captures WHERE command = 'uname -m' AND"
                         " exit_code IS NULL AND cwd IS NOT NULL",
                         1),
              1);
    CHECK_INT(count("SELECT COUNT(*) FROM captures WHERE command LIKE '%disabled%'"), 0);

    /* Bad payloads and session ends report to the logs, never to the agent. */
    r = CLI("{\"hook_event_name\": \"SessionEnd\"}", "hook", "claude-code");
    CHECK_INT(r.rc, 0);
    result_free(&r);
    log = wait_file("errors.log", "SessionEnd carries no usable session_id");
    CHECK(log && strstr(log, "vade hook claude-code: claude-code: SessionEnd"));
    free(log);

    r = CLI("{\"hook_event_name\": \"SessionEnd\", \"session_id\": \"s1\"}", "hook", "claude-code",
            "--no-agent");
    CHECK_INT(r.rc, 0);
    result_free(&r);
    log = wait_file("authoring.log", "no knowledge base yet");
    CHECK(log && strstr(log, " session s1\n"));
    free(log);

    char *big = xmalloc(HOOK_MAX_INPUT + 2);
    memset(big, ' ', HOOK_MAX_INPUT + 1);
    big[HOOK_MAX_INPUT + 1] = '\0';
    r = CLI(big, "hook", "claude-code");
    CHECK_INT(r.rc, 0);
    result_free(&r);
    free(big);
    log = test_slurp("errors.log");
    CHECK(log && strstr(log, "vade hook: input unreadable or over 16 MiB"));
    free(log);

    /* Codex payloads, shaped like a captured run: a command lands with no exit code. */
    r = CLI("{\"session_id\": \"cx1\", \"transcript_path\": null, \"cwd\": \"/src\","
            " \"hook_event_name\": \"PostToolUse\", \"tool_name\": \"Bash\","
            " \"tool_input\": {\"command\": \"make -j8 check\"}, \"tool_response\": \"failed\"}",
            "hook", "codex");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "");
    CHECK_STR(r.err, "");
    result_free(&r);
    CHECK_INT(wait_count("SELECT COUNT(*) FROM captures WHERE agent = 'codex' AND"
                         " session_id = 'cx1' AND cwd = '/src' AND exit_code IS NULL",
                         1),
              1);
    r = CLI("{\"session_id\": \"cx1\", \"hook_event_name\": \"SessionEnd\", \"reason\": \"other\"}",
            "hook", "codex", "--no-agent");
    CHECK_INT(r.rc, 0);
    result_free(&r);
    log = wait_file("authoring.log", " session cx1\n");
    free(log);
    r = CLI("not json", "hook", "codex");
    CHECK_INT(r.rc, 0);
    result_free(&r);
    log = wait_file("errors.log", "vade hook codex: codex: the payload is not valid JSON");
    free(log);

    /* The contract adapter: an integration with no row gets a capture and an ending. */
    r = CLI("{\"command\": \"tar -czf out.tgz src\", \"cwd\": \"/src\","
            " \"exit_code\": 0, \"agent\": \"goose\", \"session_id\": \"g1\"}",
            "hook", "contract");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "");
    CHECK_STR(r.err, "");
    result_free(&r);
    CHECK_INT(wait_count("SELECT COUNT(*) FROM captures WHERE agent = 'goose' AND"
                         " session_id = 'g1' AND cwd = '/src' AND exit_code = 0",
                         1),
              1);

    r = CLI("{\"event\": \"session_end\", \"session_id\": \"g1\"}", "hook", "contract");
    CHECK_INT(r.rc, 0);
    result_free(&r);
    log = wait_file("authoring.log", " session g1\n");
    CHECK(log && strstr(log, " session g1\n"));
    free(log);

    r = CLI("{\"event\": \"tool.start\"}", "hook", "contract");
    CHECK_INT(r.rc, 0);
    result_free(&r);
    log = wait_file("errors.log", "vade hook contract: contract: unknown event 'tool.start'");
    CHECK(log && strstr(log, "vade hook contract: contract: unknown event 'tool.start'"));
    free(log);

    /* Usage and completion name every row that hooks its agent, and setup's every row. */
    r = CLI(NULL, "hook", "--help");
    struct result words = CLI(NULL, "__complete", "harnesses");
    struct result setup = CLI(NULL, "setup", "--help");
    struct result agents = CLI(NULL, "__complete", "agents");
    CHECK_INT(words.rc, 0);
    for (size_t k = 0; harness_at(k); k++) {
        const char *name = harness_at(k)->name;
        int hooked = harness_captures(harness_at(k));
        CHECK(!strstr(r.out, name) == !hooked);
        CHECK(!strstr(words.out, name) == !hooked);
        CHECK(strstr(setup.out, name) != NULL);
        CHECK(strstr(agents.out, name) != NULL);
    }
    CHECK(strstr(r.out, "<harness>") == NULL);
    CHECK(strstr(setup.out, "<agent>") == NULL);
    result_free(&r);
    result_free(&words);
    result_free(&setup);
    result_free(&agents);
    test_home_end();
}

static void test_shell_init_setup(void)
{
    struct result r = CLI(NULL, "shell-init", "zsh");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "add-zsh-hook preexec _vade_preexec") != NULL);
    CHECK(strstr(r.out, " hook shell --exit-code $rc") != NULL);
    result_free(&r);
    r = CLI(NULL, "shell-init", "bash");
    CHECK(strstr(r.out, "PROMPT_COMMAND=") != NULL);
    result_free(&r);
    r = CLI(NULL, "shell-init", "fish");
    CHECK_INT(r.rc, 2);
    CHECK_STR(r.err, "vade: no snippet for 'fish'; use zsh or bash\n");
    result_free(&r);
    r = CLI(NULL, "shell-init");
    CHECK_INT(r.rc, 2);
    result_free(&r);

    r = CLI(NULL, "setup", "claude-code", "--print");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, " hook claude-code\"\n") != NULL);
    CHECK(strstr(r.out, "claude mcp add --scope user vade -- ") != NULL);
    CHECK(strstr(r.out, " doctor\n") != NULL);
    result_free(&r);
    r = CLI(NULL, "setup", "--json", "claude-code");
    CHECK_INT(r.rc, 0);
    CHECK(strncmp(r.out, "{\n  \"hooks\": {\n", 15) == 0);
    CHECK(strstr(r.out, "claude mcp") == NULL);
    result_free(&r);

    /* With no agent, the server for any MCP client. */
    r = CLI(NULL, "setup", "--json");
    CHECK_INT(r.rc, 0);
    static const char any[] = "{\n  \"mcpServers\": {\n    \"vade\": {\n      \"command\": ";
    CHECK(strncmp(r.out, any, strlen(any)) == 0);
    CHECK(strstr(r.out, "\"args\": [\n        \"mcp\"\n      ]\n") != NULL);
    result_free(&r);
    r = CLI(NULL, "setup", "--print");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "\"mcpServers\": {\n") != NULL);
    CHECK(strstr(r.out, "\"--project\"") != NULL);
    CHECK(strstr(r.out, "vade setup <agent> sets these agents up itself: claude-code, codex, pi, "
                        "opencode, claude-desktop, cursor.\n") != NULL);
    result_free(&r);

    static const struct {
        const char *args[3];
        const char *say; /* the line before the usage */
    } bad[] = {
        {{NULL, NULL, NULL}, ""},
        {{"zed", NULL, NULL}, ""},
        {{"zed", "--print", NULL}, ""},
        {{"claude-code", "--json", "--json"}, "vade: --json is given twice\n"},
        {{"--yes", NULL, NULL}, ""},
        {{"claude-code", "--yes", "--print"}, ""},
        {{"--print", "--json", NULL}, ""},
    };
    for (size_t k = 0; k < ARRAY_LEN(bad); k++) {
        struct buf want = BUF_INIT;
        buf_printf(&want,
                   "%susage: vade setup claude-code|codex|pi|opencode|claude-desktop|cursor "
                   "[--yes | --print | --json]\n"
                   "       vade setup --print | --json\n",
                   bad[k].say);
        r = cli(NULL, (const char *const[]){"vade", "setup", bad[k].args[0], bad[k].args[1],
                                            bad[k].args[2], NULL});
        CHECK_INT(r.rc, 2);
        CHECK_STR(r.err, want.ptr);
        result_free(&r);
        buf_free(&want);
    }
}

/* What vade setup claude-code leaves in a fixture Claude Code directory. */
static void test_setup(void)
{
    const char *home = test_home_begin();
    struct buf vade = BUF_INIT, cfg = BUF_INIT, settings = BUF_INIT, want = BUF_INIT;
    struct stat st;
    const char *file = test_file("bin/vade", "#!/bin/sh\n");
    chmod(file, 0755);
    self_path(file, &vade);
    chmod(test_file("bin/claude", "#!/bin/sh\n"
                                  "echo \"$@\" >> \"$VADE_HOME/claude.log\"\n"
                                  "case \"$2:$CLAUDE_FAIL\" in\n"
                                  "remove:*) echo 'No MCP server found' >&2; exit 1 ;;\n"
                                  "add:1) echo 'scope is read-only' >&2; exit 1 ;;\n"
                                  "esac\n"),
          0755);
    buf_printf(&cfg, "claude = \"%s/bin/claude\"\n", home);
    test_file("config.toml", cfg.ptr);
    buf_printf(&settings, "%s/cc/settings.json", home);
    setenv("CLAUDE_CONFIG_DIR", test_file("cc/.keep", ""), 1);
    *strrchr(getenv("CLAUDE_CONFIG_DIR"), '/') = '\0';

    static const char before[] = "{\"model\": \"opus\", \"hooks\": {\"Stop\": [{\"hooks\": "
                                 "[{\"type\": \"command\", \"command\": \"say done\"}]}]}}";
    test_file("cc/settings.json", before);
    chmod(settings.ptr, 0600);
    const char *const ask[] = {vade.ptr, "setup", "claude-code", NULL};
    const char *const yes[] = {vade.ptr, "setup", "claude-code", "--yes", NULL};

    /* No changes nothing and runs nothing. */
    struct result r = cli("n\n", ask);
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.out, "add     PostToolUse hook, for Bash\nadd     PostToolUseFailure hook, "
                        "for Bash\nadd     SessionEnd hook\nkeep    1 other hook\n") != NULL);
    CHECK(strstr(r.out, "/bin/claude mcp add --scope user vade -- ") != NULL);
    CHECK(strstr(r.out, "/cc/settings.json and run claude? [y/N] ") != NULL);
    CHECK_STR(r.err, "vade: setup changed nothing\n");
    char *got = test_slurp(settings.ptr);
    CHECK_STR(got, before);
    free(got);
    CHECK(access("claude.log", F_OK) != 0);
    result_free(&r);

    /* Yes merges, keeps the old file and its permissions, registers the server and checks. */
    r = cli("y\n", ask);
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.err, "");
    CHECK(strstr(r.out, "/cc/settings.json, keeping the old file as ") != NULL);
    CHECK(strstr(r.out, "/cc/settings.json.vade-backup\nadded   MCP server vade, at user scope\n"));
    CHECK(strstr(r.out, "runs this vade on PostToolUse, PostToolUseFailure, SessionEnd\n"));
    got = test_slurp("cc/settings.json.vade-backup");
    CHECK_STR(got, before);
    free(got);
    CHECK(stat(settings.ptr, &st) == 0 && (st.st_mode & 0777) == 0600);
    got = test_slurp(settings.ptr);
    CHECK(got && strstr(got, "{\n  \"model\": \"opus\",\n") && strstr(got, "\"say done\""));
    free(got);
    buf_printf(&want, "mcp remove --scope user vade\nmcp add --scope user vade -- %s mcp\n",
               vade.ptr);
    got = test_slurp("claude.log");
    CHECK_STR(got, want.ptr);
    free(got);
    result_free(&r);

    /* A second run keeps every hook and writes nothing. */
    r = cli(NULL, yes);
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "keep    SessionEnd hook, which runs ") != NULL);
    CHECK(strstr(r.out, "wrote") == NULL);
    result_free(&r);
    r = cli("", ask);
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.out, "\nRun claude? [y/N] \n") != NULL);
    result_free(&r);

    /* A claude that fails, or is missing, leaves the command to run by hand. */
    setenv("CLAUDE_FAIL", "1", 1);
    r = cli(NULL, yes);
    unsetenv("CLAUDE_FAIL");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "vade: claude mcp add exited with status 1: scope is read-only, so "
                        "vade's MCP server is not registered; run '") != NULL);
    CHECK(strstr(r.err, " mcp' yourself\n") != NULL);
    CHECK(strstr(r.out, "ok    settings  ") != NULL);
    result_free(&r);
    buf_reset(&cfg);
    buf_printf(&cfg, "claude = \"%s/bin/none\"\n", home);
    test_file("config.toml", cfg.ptr);
    r = cli(NULL, yes);
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "vade: cannot run ") && strstr(r.err, "/bin/none, so vade's MCP server"));
    result_free(&r);

    /* A config.toml that does not parse falls back to claude from PATH. */
    test_file("config.toml", "model = \n");
    r = cli("n\n", ask);
    CHECK(strstr(r.err, "vade: config.toml: ") && strstr(r.err, "; running claude from PATH\n"));
    CHECK(strstr(r.out, "run     claude mcp remove --scope user vade\n") != NULL);
    result_free(&r);
    buf_reset(&cfg);
    buf_printf(&cfg, "claude = \"%s/bin/claude\"\n", home);
    test_file("config.toml", cfg.ptr);

    /* A project file that turns hooks off fails the check. */
    test_file(".claude/settings.local.json", "{\"disableAllHooks\": true}");
    r = cli(NULL, yes);
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.out, "settings.local.json sets disableAllHooks") != NULL);
    result_free(&r);
    unlink(".claude/settings.local.json");

    /* Settings Claude Code cannot read are left alone. */
    test_file("cc/settings.json", "{\"hooks\": {},}");
    r = cli(NULL, yes);
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "/cc/settings.json is not valid JSON, which allows no comments or "
                        "trailing commas, so setup leaves it alone\n") != NULL);
    CHECK_STR(r.out, "");
    got = test_slurp(settings.ptr);
    CHECK_STR(got, "{\"hooks\": {},}");
    free(got);
    result_free(&r);
    unlink(settings.ptr);
    test_file("cc/settings.json/x", "");
    r = cli(NULL, yes);
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "/cc/settings.json: ") != NULL);
    result_free(&r);

    /* A settings file that is a symlink stays one, and its target changes. */
    test_file("dots/settings.json", "{}");
    buf_reset(&want);
    buf_printf(&want, "%s/dots/settings.json", home);
    buf_reset(&settings);
    buf_printf(&settings, "%s/linked/settings.json", home);
    test_file("linked/.keep", "");
    CHECK_INT(symlink(want.ptr, settings.ptr), 0);
    setenv("CLAUDE_CONFIG_DIR", "linked", 1);
    r = cli(NULL, yes);
    CHECK_INT(r.rc, 0);
    CHECK(lstat(settings.ptr, &st) == 0 && S_ISLNK(st.st_mode));
    got = test_slurp(want.ptr);
    CHECK(got && strstr(got, "\"SessionEnd\": [") != NULL);
    free(got);
    result_free(&r);

    /* A new Claude Code directory and its settings are private. */
    setenv("CLAUDE_CONFIG_DIR", "fresh/cc", 1);
    r = cli(NULL, yes);
    CHECK_INT(r.rc, 0);
    CHECK(stat("fresh/cc", &st) == 0 && (st.st_mode & 0777) == 0700);
    CHECK(stat("fresh/cc/settings.json", &st) == 0 && (st.st_mode & 0777) == 0600);
    CHECK(strstr(r.out, "wrote   fresh/cc/settings.json\n") != NULL);
    result_free(&r);
    chmod("fresh", 0500);
    setenv("CLAUDE_CONFIG_DIR", "fresh/other", 1);
    r = cli(NULL, yes);
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "vade: fresh/other: ") != NULL);
    result_free(&r);
    chmod("fresh", 0700);

    /* With no way to find Claude Code's directory, setup says so. */
    char *saved = xstrdup(getenv("HOME"));
    unsetenv("CLAUDE_CONFIG_DIR");
    unsetenv("HOME");
    r = cli(NULL, yes);
    setenv("HOME", saved, 1);
    free(saved);
    CHECK_INT(r.rc, 1);
    CHECK_STR(r.err, "vade: neither CLAUDE_CONFIG_DIR nor HOME is set, so Claude Code's settings "
                     "cannot be found\n");
    result_free(&r);

    buf_free(&vade);
    buf_free(&cfg);
    buf_free(&settings);
    buf_free(&want);
    test_home_end();
}

/* vade setup codex merges through the same steps, with Codex's own names and no scope. */
static void test_setup_codex(void)
{
    const char *home = test_home_begin();
    struct buf vade = BUF_INIT, path = BUF_INIT, want = BUF_INIT;
    const char *file = test_file("bin/vade", "#!/bin/sh\n");
    chmod(file, 0755);
    self_path(file, &vade);
    chmod(test_file("bin/codex", "#!/bin/sh\necho \"$@\" >> \"$VADE_HOME/codex.log\"\n"), 0755);

    /* A real codex on this machine must not run. */
    char *saved = xstrdup(getenv("PATH"));
    buf_printf(&path, "%s/bin:/usr/bin:/bin", home);
    setenv("PATH", path.ptr, 1);
    const char *const yes[] = {vade.ptr, "setup", "codex", "--yes", NULL};

    struct result r = cli(NULL, yes);
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "add     PostToolUse hook, for Bash\nadd     SessionEnd hook\n") != NULL);
    CHECK(strstr(r.out, "run     codex mcp remove vade\n") != NULL);
    CHECK(strstr(r.out, "added   MCP server vade\n") != NULL);
    CHECK(strstr(r.out, "runs this vade on PostToolUse, SessionEnd\n") != NULL);

    /* Nothing has run yet, so doctor asks for the trust step. */
    CHECK(strstr(r.out, "run /hooks in Codex to trust them") != NULL);
    result_free(&r);
    buf_printf(&want, "mcp remove vade\nmcp add vade -- %s mcp\n", vade.ptr);
    char *got = test_slurp("codex.log");
    CHECK_STR(got, want.ptr);
    free(got);
    got = test_slurp("codex/hooks.json");
    CHECK(got && strstr(got, "\"matcher\": \"Bash\"") && strstr(got, " hook codex\""));
    free(got);

    /* A second run keeps its hooks. */
    r = cli(NULL, yes);
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "keep    SessionEnd hook, which runs ") != NULL);
    CHECK(strstr(r.out, "wrote") == NULL);
    result_free(&r);

    /* No binary leaves the command to run by hand, and the hooks in place. */
    chmod("bin/codex", 0644);
    r = cli(NULL, yes);
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "so vade's MCP server is not registered; run 'codex mcp add vade -- ") !=
          NULL);
    result_free(&r);

    r = CLI(NULL, "setup", "codex", "--json");
    CHECK_INT(r.rc, 0);
    CHECK(strncmp(r.out, "{\n  \"hooks\": {\n", 15) == 0);
    CHECK(strstr(r.out, "PostToolUseFailure") == NULL);
    result_free(&r);

    setenv("PATH", saved, 1);
    free(saved);
    buf_free(&vade);
    buf_free(&path);
    buf_free(&want);
    test_home_end();
}

/* vade setup opencode writes a file of its own and registers its server, with nothing to remove. */
static void test_setup_opencode(void)
{
    const char *home = test_home_begin();
    struct buf vade = BUF_INIT, path = BUF_INIT, want = BUF_INIT;
    const char *file = test_file("bin/vade", "#!/bin/sh\n");
    chmod(file, 0755);
    self_path(file, &vade);
    chmod(test_file("bin/opencode", "#!/bin/sh\necho \"$@\" >> \"$VADE_HOME/opencode.log\"\n"),
          0755);

    /* A real opencode on this machine must not run. */
    char *saved = xstrdup(getenv("PATH"));
    buf_printf(&path, "%s/bin:/usr/bin:/bin", home);
    setenv("PATH", path.ptr, 1);
    const char *const yes[] = {vade.ptr, "setup", "opencode", "--yes", NULL};

    struct result r = cli(NULL, yes);
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "add     tool.execute.after hook, for bash\nadd     dispose hook\n") !=
          NULL);
    CHECK(strstr(r.out, "mcp remove") == NULL);
    CHECK(strstr(r.out, "run     opencode mcp add vade -- ") != NULL);
    CHECK(strstr(r.out, "/plugins/vade.ts\n") != NULL);
    CHECK(strstr(r.out, "added   MCP server vade\n") != NULL);
    CHECK(strstr(r.out, "runs this vade on tool.execute.after, dispose\n") != NULL);
    result_free(&r);
    buf_printf(&want, "mcp add vade -- %s mcp\n", vade.ptr);
    char *got = test_slurp("opencode.log");
    CHECK_STR(got, want.ptr);
    free(got);
    buf_reset(&want);
    buf_printf(&want, "const vade = \"%s\";\n", vade.ptr);
    got = test_slurp("opencode/plugins/vade.ts");
    CHECK(got && strstr(got, want.ptr) != NULL);
    free(got);

    /* A second run keeps the plugin, and registers again because add replaces the server. */
    r = cli(NULL, yes);
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "keep    dispose hook, which runs ") != NULL);
    CHECK(strstr(r.out, "wrote") == NULL);
    result_free(&r);
    buf_reset(&want);
    buf_printf(&want, "mcp add vade -- %s mcp\nmcp add vade -- %s mcp\n", vade.ptr, vade.ptr);
    got = test_slurp("opencode.log");
    CHECK_STR(got, want.ptr);
    free(got);

    /* No binary leaves the command to run by hand, and the plugin in place. */
    chmod("bin/opencode", 0644);
    r = cli(NULL, yes);
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "cannot run opencode, so vade's MCP server is not registered; run "
                        "'opencode mcp add vade -- ") != NULL);
    CHECK(access("opencode/plugins/vade.ts", F_OK) == 0);
    result_free(&r);

    r = CLI(NULL, "setup", "opencode", "--json");
    CHECK_INT(r.rc, 1);
    CHECK_STR(
        r.err,
        "vade: OpenCode keeps vade's hooks in a file of their own, so there is no JSON to merge\n");
    result_free(&r);

    setenv("PATH", saved, 1);
    free(saved);
    buf_free(&vade);
    buf_free(&path);
    buf_free(&want);
    test_home_end();
}

/* vade setup cursor merges its server into a file Cursor shares, and runs nothing. */
static void test_setup_reader(void)
{
    const char *home = test_home_begin();
    struct buf vade = BUF_INIT, mcp = BUF_INIT, want = BUF_INIT, e = BUF_INIT;
    struct stat st;
    const char *file = test_file("bin/vade", "#!/bin/sh\n");
    chmod(file, 0755);
    self_path(file, &vade);
    buf_printf(&mcp, "%s/home/.cursor/mcp.json", home);
    const char *const ask[] = {vade.ptr, "setup", "cursor", NULL};
    const char *const yes[] = {vade.ptr, "setup", "cursor", "--yes", NULL};

    static const char before[] = "{\"mcpServers\": {\"other\": {\"command\": \"other\"}}, "
                                 "\"theme\": \"dark\"}";
    test_file("home/.cursor/mcp.json", before);
    chmod(mcp.ptr, 0600);

    /* No changes nothing. */
    struct result r = cli("n\n", ask);
    CHECK_INT(r.rc, 1);
    buf_printf(&want, "add     MCP server vade, in %s\nWrite %s? [y/N] ", mcp.ptr, mcp.ptr);
    CHECK(strstr(r.out, want.ptr) != NULL);
    CHECK_STR(r.err, "vade: setup changed nothing\n");
    char *got = test_slurp(mcp.ptr);
    CHECK_STR(got, before);
    free(got);
    result_free(&r);

    /* Yes adds vade beside the other server, keeps the old file and its mode, and checks. */
    r = cli("y\n", ask);
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.err, "");
    CHECK(strstr(r.out, "/mcp.json, keeping the old file as ") != NULL);
    CHECK(strstr(r.out, "Cursor runs this vade's MCP server, as ") != NULL);
    CHECK(strstr(r.out, "shell-init") == NULL);
    CHECK(strstr(r.out, "quit and reopen") == NULL);
    result_free(&r);
    buf_reset(&want);
    buf_printf(
        &want,
        "{\n  \"mcpServers\": {\n    \"other\": {\n      \"command\": \"other\"\n    },\n"
        "    \"vade\": {\n      \"type\": \"stdio\",\n      \"command\": \"%s\",\n"
        "      \"args\": [\n        \"mcp\"\n      ]\n    }\n  },\n  \"theme\": \"dark\"\n}\n",
        vade.ptr);
    got = test_slurp(mcp.ptr);
    CHECK_STR(got, want.ptr);
    free(got);
    got = test_slurp("home/.cursor/mcp.json.vade-backup");
    CHECK_STR(got, before);
    free(got);
    CHECK(stat(mcp.ptr, &st) == 0 && (st.st_mode & 0777) == 0600);

    /* A second run keeps it and writes nothing. */
    r = cli(NULL, yes);
    CHECK_INT(r.rc, 0);
    buf_reset(&want);
    buf_printf(&want, "keep    MCP server vade in %s, which runs %s\n", mcp.ptr, vade.ptr);
    CHECK(strstr(r.out, want.ptr) != NULL);
    CHECK(strstr(r.out, "wrote") == NULL);
    result_free(&r);

    /* A server that runs another vade is replaced, whatever its arguments. */
    test_file("home/.cursor/mcp.json", "{\"mcpServers\": {\"vade\": {\"command\": \"/gone/vade\", "
                                       "\"args\": [\"mcp\", \"--project\", \"/p\"]}}}");
    r = cli(NULL, yes);
    CHECK_INT(r.rc, 0);
    buf_reset(&want);
    buf_printf(&want, "update  MCP server vade in %s, from /gone/vade to this vade\n", mcp.ptr);
    CHECK(strstr(r.out, want.ptr) != NULL);
    result_free(&r);
    got = test_slurp(mcp.ptr);
    CHECK(got && strstr(got, "/gone/vade") == NULL && strstr(got, "--project") == NULL);
    free(got);

    /* A file that is not strict JSON stays as it is. */
    test_file("home/.cursor/mcp.json", "{\n  // mine\n}\n");
    r = cli(NULL, yes);
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "/mcp.json is not valid JSON") != NULL);
    CHECK(strstr(r.err, ", so setup leaves it alone\n") != NULL);
    result_free(&r);

    /* Claude Desktop gets no type, and reads its servers only as it starts. */
    const char *const desktop[] = {vade.ptr, "setup", "claude-desktop", "--yes", NULL};
    buf_reset(&mcp);
    CHECK_INT(install_mcp_path(harness_named("claude-desktop"), &mcp, &e), 0);
    r = cli(NULL, desktop);
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out,
                 "Claude Desktop reads its MCP servers only as it starts, so quit and reopen "
                 "it.\n") != NULL);
    result_free(&r);
    got = test_slurp(mcp.ptr);
    CHECK(got && strstr(got, "\"vade\": {\n      \"command\": ") != NULL);
    free(got);
    r = cli(NULL, desktop);
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "quit and reopen") == NULL);
    result_free(&r);

    /* By hand: the server alone, and where it goes. */
    r = CLI(NULL, "setup", "cursor", "--json");
    CHECK_INT(r.rc, 0);
    static const char typed[] =
        "{\n  \"mcpServers\": {\n    \"vade\": {\n      \"type\": \"stdio\",\n";
    CHECK(strncmp(r.out, typed, strlen(typed)) == 0);
    result_free(&r);
    r = CLI(NULL, "setup", "claude-desktop", "--print");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "/claude_desktop_config.json:\n") != NULL);
    CHECK(strstr(r.out, "setup claude-desktop --json > vade-mcp.json\n") != NULL);
    CHECK(strstr(r.out, "Claude Desktop reads its servers only as it starts") != NULL);
    CHECK(strstr(r.out, "captures none of the commands Claude Desktop runs.\n") != NULL);
    result_free(&r);

    buf_free(&vade);
    buf_free(&mcp);
    buf_free(&want);
    buf_free(&e);
    test_home_end();
}

/* vade setup pi writes a file of its own and a skill, and runs nothing. */
static void test_setup_pi(void)
{
    test_home_begin();
    struct buf vade = BUF_INIT, want = BUF_INIT;
    struct stat st;
    const char *file = test_file("bin/vade", "#!/bin/sh\n");
    chmod(file, 0755);
    self_path(file, &vade);
    const char *const ask[] = {vade.ptr, "setup", "pi", NULL};
    const char *const yes[] = {vade.ptr, "setup", "pi", "--yes", NULL};

    struct result r = cli("n\n", ask);
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.out, "add     tool_result hook, for bash\nadd     session_shutdown hook\n"));
    CHECK(strstr(r.out, "add     skill vade, at ") && strstr(r.out, "/skills/vade/SKILL.md\n"));
    CHECK(strstr(r.out, "run  ") == NULL);
    CHECK_STR(r.err, "vade: setup changed nothing\n");
    CHECK(access("pi/extensions/vade.ts", F_OK) != 0);
    result_free(&r);

    r = cli("y\n", ask);
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.err, "");
    CHECK(strstr(r.out, "/extensions/vade.ts\n") != NULL);
    CHECK(strstr(r.out, "runs this vade on tool_result, session_shutdown\n") != NULL);
    CHECK(strstr(r.out, "vade-backup") == NULL);
    CHECK(stat("pi/extensions/vade.ts", &st) == 0 && (st.st_mode & 0777) == 0600);
    CHECK(stat("pi/skills/vade/SKILL.md", &st) == 0);
    buf_printf(&want, "const vade = \"%s\";\n", vade.ptr);
    char *got = test_slurp("pi/extensions/vade.ts");
    CHECK(got && strstr(got, want.ptr) != NULL);
    free(got);
    result_free(&r);

    /* With everything in place it has nothing to ask. */
    r = cli("", ask);
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "keep    session_shutdown hook, which runs ") != NULL);
    CHECK(strstr(r.out, "keep    skill vade, at ") != NULL);
    CHECK(strstr(r.out, "[y/N]") == NULL);
    CHECK(strstr(r.out, "wrote") == NULL);
    result_free(&r);

    /* A stale skill is rewritten in place, and a file of someone else's stays. */
    test_file("pi/skills/vade/SKILL.md", "<!-- written by vade setup pi -->\nold\n");
    r = cli(NULL, yes);
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "update  skill vade, at ") != NULL);
    result_free(&r);
    got = test_slurp("pi/skills/vade/SKILL.md");
    CHECK(got && strstr(got, "name: vade\n") != NULL);
    free(got);

    test_file("pi/extensions/vade.ts", "export default function () {}\n");
    r = cli(NULL, yes);
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "/extensions/vade.ts was not written by vade, so setup leaves it alone\n"));
    CHECK_STR(r.out, "");
    got = test_slurp("pi/extensions/vade.ts");
    CHECK_STR(got, "export default function () {}\n");
    free(got);
    result_free(&r);

    r = CLI(NULL, "setup", "pi", "--print");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "vade setup pi writes this file itself") != NULL);
    result_free(&r);
    r = CLI(NULL, "setup", "pi", "--json");
    CHECK_INT(r.rc, 1);
    CHECK_STR(r.err, "vade: pi keeps vade's hooks in a file of their own, so there is no JSON to "
                     "merge\n");
    result_free(&r);

    buf_free(&vade);
    buf_free(&want);
    test_home_end();
}

static void test_doctor(void)
{
    const char *home = test_home_begin();
    const char *was = getenv("HOME");
    char *saved = was ? xstrdup(was) : NULL;
    struct buf claude = BUF_INIT;
    buf_printf(&claude, "%s/claude", home);
    setenv("HOME", home, 1);
    test_file(".claude/.keep", "");

    /* Claude Code here and nothing set up: no settings, no log, no base. */
    struct result r = CLI(NULL, "doctor");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.out, "fail  settings  no settings file runs vade hook claude-code") != NULL);
    CHECK(strstr(r.out, "/.claude/settings.json\n") != NULL);
    CHECK(strstr(r.out, "fail  base      no knowledge base") != NULL);
    CHECK_STR(r.err, "");
    result_free(&r);

    /* CLAUDE_CONFIG_DIR moves the settings, and warnings alone exit 0. */
    setenv("CLAUDE_CONFIG_DIR", claude.ptr, 1);
    setenv("VADE_DISABLE", "1", 1);
    test_file("claude/settings.json",
              "{\"hooks\": {\"PostToolUse\": [{\"hooks\": [{\"type\": "
              "\"command\", \"command\": \"/bin/sh hook claude-code\"}]}]}}");
    test_file("claude/.claude.json", "{\"mcpServers\": {\"vade\": {\"command\": \"vade\"}}}");
    test_file("kb/index.tsv", KB_INDEX_HEADER "\n");
    r = CLI(NULL, "doctor");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "/claude/settings.json: PostToolUse runs ") != NULL);
    CHECK(strstr(r.out, "warn  captures  VADE_DISABLE is set here") != NULL);
    CHECK(strstr(r.out, "fail  ") == NULL);
    result_free(&r);
    unsetenv("VADE_DISABLE");
    unsetenv("CLAUDE_CONFIG_DIR");

    r = CLI(NULL, "doctor", "--verbose");
    CHECK_INT(r.rc, 2);
    CHECK_STR(r.err, "vade: unknown option '--verbose'\nusage: vade doctor\n");
    result_free(&r);

    if (saved)
        setenv("HOME", saved, 1);
    else
        unsetenv("HOME");
    free(saved);
    buf_free(&claude);
    test_home_end();
}

static void test_mcp(void)
{
    const char *home = test_home_begin();
    struct result r = CLI(NULL, "init");
    result_free(&r);
    r = CLI(merge_entry, "add");
    result_free(&r);

    static const char session[] =
        "{\"jsonrpc\": \"2.0\", \"id\": 1, \"method\": \"initialize\","
        " \"params\": {\"protocolVersion\": \"2025-11-25\"}}\n"
        "{\"jsonrpc\": \"2.0\", \"method\": \"notifications/initialized\"}\n"
        "{\"jsonrpc\": \"2.0\", \"id\": 2, \"method\": \"tools/call\", \"params\": {\"name\":"
        " \"vade_lookup\", \"arguments\": {\"query\": \"git merge --no-ff x\"}}}\n";
    r = CLI(session, "mcp");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"protocolVersion\":"
                        "\"2025-11-25\"") != NULL);
    CHECK(strstr(r.out, "\"id\":2,\"result\":{\"content\":[{\"type\":\"text\",\"text\":\"# "
                        "git/merge-branch") != NULL);
    result_free(&r);

    /* The project comes from --project, then $CLAUDE_PROJECT_DIR, then the working directory. */
    test_file("app/.vade/kb/git/merge-branch.md",
              "---\nid: git/merge-branch\ntools: [git]\nsignatures: [git:merge]\n---\n"
              "## Goal\nProject way.\n## Commands\nC\n## Why these flags\nW\n## Gotchas\n- G\n");
    static const char lookup[] =
        "{\"jsonrpc\": \"2.0\", \"id\": 1, \"method\": \"tools/call\", \"params\": {\"name\":"
        " \"vade_lookup\", \"arguments\": {\"query\": \"git:merge\"}}}\n";
    struct buf app = BUF_INIT;
    buf_printf(&app, "%s/app", home);
    r = CLI(lookup, "mcp", "--project", app.ptr);
    CHECK(strstr(r.out, "Project way.") != NULL);
    result_free(&r);
    setenv("CLAUDE_PROJECT_DIR", app.ptr, 1);
    r = CLI(lookup, "mcp");
    CHECK(strstr(r.out, "Project way.") != NULL);
    result_free(&r);
    unsetenv("CLAUDE_PROJECT_DIR");
    r = CLI(lookup, "mcp");
    CHECK(strstr(r.out, "Project way.") == NULL);
    result_free(&r);

    r = CLI(NULL, "mcp", "--frob");
    CHECK_INT(r.rc, 2);
    CHECK_STR(r.err, "vade: unknown option '--frob'\nusage: vade mcp [--project DIR]\n");
    result_free(&r);
    buf_free(&app);
    test_home_end();
}

static void test_add_stream(void)
{
    test_home_begin();
    struct result r = CLI(NULL, "init");
    result_free(&r);
    static const char stream[] =
        "Two entries follow.\n"
        "---\nid: jq/select-field\ntools: [jq]\nsignatures: [jq]\n---\n"
        "## Goal\nPick a field.\n## Commands\njq .a\n"
        "## Why these flags\nNone.\n## Gotchas\n- Quote the filter.\n"
        "---\nid: Bad Id\ntools: [jq]\nsignatures: [jq]\n---\n## Goal\nx\n"
        "---\nid: jq/raw-output\ntools: [jq]\nsignatures: [jq::-r]\n"
        "extends: jq/select-field\n---\n"
        "## Goal\nPrint strings bare.\n## Commands\njq -r .a\n"
        "## Why these flags\n`-r` drops quotes.\n## Gotchas\n- A null prints bare too.\n";
    r = CLI(stream, "add");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.out, "added      jq/select-field") != NULL);
    CHECK(strstr(r.out, "enriched   jq/select-field") != NULL);
    CHECK(strstr(r.err, "vade: entry 2: id 'Bad Id'") != NULL);
    result_free(&r);
    test_home_end();
}

static void test_add_never_replaces(void)
{
    test_home_begin();
    struct result r = CLI(NULL, "init");
    result_free(&r);
    r = CLI(merge_entry, "add");
    CHECK_INT(r.rc, 0);
    result_free(&r);

    /* Someone corrects the entry by hand, then adds the old text again. */
    char *text = test_slurp("kb/git/merge-branch.md");
    struct buf fixed = BUF_INIT;
    buf_printf(&fixed, "%sA hand correction.\n", text);
    free(text);
    test_file("kb/git/merge-branch.md", fixed.ptr);
    buf_free(&fixed);
    r = CLI(merge_entry, "add");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "known      git/merge-branch") != NULL);
    result_free(&r);
    text = test_slurp("kb/git/merge-branch.md");
    CHECK(strstr(text, "A hand correction.") != NULL);
    free(text);
    test_home_end();
}

static const char jq_reply[] = "---\nid: jq/pick\ntools: [jq]\nscope: project\n---\n"
                               "## Goal\nPick.\n## Commands\njq .a\n"
                               "## Why these flags\nNone.\n## Gotchas\n- Quote it.\n";

static void test_write_session_routes(void)
{
    test_home_begin();
    struct result r = CLI(NULL, "init", "--project");
    result_free(&r);
    r = CLI("{\"command\": \"jq .a\", \"session_id\": \"s1\"}", "capture");
    CHECK_INT(r.rc, 0);
    result_free(&r);
    struct fake_model *model = use_model();
    model->reply = jq_reply;

    /* With a project base and no global one, the session's drafts go to the project. */
    r = CLI(NULL, "write");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "no knowledge base yet") != NULL);
    result_free(&r);
    r = CLI(NULL, "write", "--session", "s1");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "created    jq/pick") != NULL);
    result_free(&r);
    CHECK(access(".vade/kb/jq/pick.md", F_OK) == 0);

    /* With both, the draft's scope decides; --project overrides it. */
    r = CLI(NULL, "init");
    result_free(&r);
    r = CLI("{\"command\": \"rg foo\", \"session_id\": \"s2\"}", "capture");
    result_free(&r);
    model->reply = "---\nid: rg/find\ntools: [rg]\nscope: global\n---\n"
                   "## Goal\nFind.\n## Commands\nrg <text>\n"
                   "## Why these flags\nNone.\n## Gotchas\n- Hidden files.\n";
    r = CLI(NULL, "write", "--session", "s2");
    CHECK_INT(r.rc, 0);
    result_free(&r);
    CHECK(access("kb/rg/find.md", F_OK) == 0);
    r = CLI("{\"command\": \"fd foo\", \"session_id\": \"s3\"}", "capture");
    result_free(&r);
    model->reply = "---\nid: fd/find\ntools: [fd]\nscope: global\n---\n"
                   "## Goal\nFind.\n## Commands\nfd <text>\n"
                   "## Why these flags\nNone.\n## Gotchas\n- Hidden files.\n";
    r = CLI(NULL, "write", "--session", "s3", "--project");
    CHECK_INT(r.rc, 0);
    result_free(&r);
    CHECK(access(".vade/kb/fd/find.md", F_OK) == 0);
    test_home_end();
}

static void test_project_shelf(void)
{
    const char *home = test_home_begin();
    struct buf repo = BUF_INIT, other = BUF_INIT, err = BUF_INIT;
    struct buf shelf_root = BUF_INIT, shelf_name = BUF_INIT;
    buf_printf(&repo, "%s/repo", home);
    buf_printf(&other, "%s/other", home);
    CHECK_INT(mkdir_p(repo.ptr, 0755), 0);
    CHECK_INT(mkdir_p(other.ptr, 0755), 0);
    CHECK_INT(kb_git_init(repo.ptr, &err), 0);
    CHECK_INT(kb_git_init(other.ptr, &err), 0);
    test_file("kb/index.tsv", KB_INDEX_HEADER "\n");
    CHECK_INT(chdir(repo.ptr), 0);

    /* No .vade/kb and no --project: an unscoped draft still lands on the repository's own
       shelf, not in the global base. */
    struct result r = CLI("{\"command\": \"jq .a\", \"session_id\": \"s1\"}", "capture");
    result_free(&r);
    struct fake_model *model = use_model();
    model->reply = "---\nid: jq/pick\ntools: [jq]\n---\n"
                   "## Goal\nPick.\n## Commands\njq .a\n"
                   "## Why these flags\nNone.\n## Gotchas\n- Quote it.\n";
    r = CLI(NULL, "write", "--session", "s1");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "created    jq/pick") != NULL);
    result_free(&r);

    CHECK_INT(kb_find_shelf(repo.ptr, &shelf_root, &shelf_name, &err), 1);
    CHECK_STR(shelf_name.ptr, "repo");
    struct buf entry_path = BUF_INIT;
    buf_printf(&entry_path, "%s/jq/pick.md", shelf_root.ptr);
    CHECK(access(entry_path.ptr, F_OK) == 0);
    CHECK(access(".vade/kb/jq/pick.md", F_OK) != 0);

    /* A second, unrelated repository has its own shelf, and init --project there promotes
       nothing, since its shelf holds nothing. */
    CHECK_INT(chdir(other.ptr), 0);
    struct buf other_shelf = BUF_INIT, other_name = BUF_INIT;
    CHECK_INT(kb_find_shelf(other.ptr, &other_shelf, &other_name, &err), 1);
    CHECK(strcmp(other_shelf.ptr, shelf_root.ptr) != 0);
    CHECK_STR(other_name.ptr, "other");
    CHECK(access(other_shelf.ptr, F_OK) != 0);
    struct result ro = CLI(NULL, "init", "--project");
    CHECK_INT(ro.rc, 0);
    CHECK(strstr(ro.out, "promoted") == NULL);
    result_free(&ro);

    /* Back in the first repository, init --project promotes the shelf's entry and retires it. */
    CHECK_INT(chdir(repo.ptr), 0);
    r = CLI(NULL, "init", "--project");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "with 1 entry promoted from the shelf") != NULL);
    result_free(&r);
    CHECK(access(".vade/kb/jq/pick.md", F_OK) == 0);
    *strrchr(shelf_root.ptr, '/') = '\0';
    CHECK(access(shelf_root.ptr, F_OK) != 0);

    buf_free(&repo);
    buf_free(&other);
    buf_free(&err);
    buf_free(&shelf_root);
    buf_free(&shelf_name);
    buf_free(&entry_path);
    buf_free(&other_shelf);
    buf_free(&other_name);
    test_home_end();
}

/* The reply for every tool but jq, which gets one that is no entry. */
static const char *answer_but_jq(const struct fake_model *f)
{
    return strstr(buf_str(&f->user), "Primary tool: jq") ? "not an entry" : f->reply;
}

static void test_write_passes_a_bad_draft(void)
{
    test_home_begin();
    struct result r = CLI(NULL, "init");
    result_free(&r);
    for (int k = 0; k < 2; k++) {
        r = CLI("{\"command\": \"jq .a\"}", "capture");
        result_free(&r);
    }
    r = CLI("{\"command\": \"rsync -a x y\"}", "capture");
    result_free(&r);
    struct fake_model *model = use_model();
    model->reply = "---\nid: rsync/mirror\ntools: [rsync]\n---\n"
                   "## Goal\nMirror.\n## Commands\nrsync -a <a> <b>\n"
                   "## Why these flags\nNone.\n## Gotchas\n- Slashes.\n";
    model->answer = answer_but_jq;

    /* jq tops the queue and fails, and one run still produces one entry. */
    r = CLI(NULL, "write");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.out, "created    rsync/mirror") != NULL);
    CHECK(strstr(r.err, "vade: jq: the model's reply is not an entry") != NULL);
    result_free(&r);

    /* The failure stays visible at the end of the queue, and no run keeps retrying first. */
    test_file("other", "");
    r = CLI("{\"command\": \"tshark -r c\"}", "capture");
    result_free(&r);
    model->reply = "---\nid: tshark/read\ntools: [tshark]\n---\n"
                   "## Goal\nRead.\n## Commands\ntshark -r <f>\n"
                   "## Why these flags\nNone.\n## Gotchas\n- Big files.\n";
    model->calls = 0;
    r = CLI(NULL, "write");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "created    tshark/read") != NULL);
    result_free(&r);
    CHECK_INT(model->calls, 1);
    r = CLI(NULL, "new", "--all");
    CHECK(strstr(r.out, "jq") != NULL);
    result_free(&r);
    test_home_end();
}

static void test_write_dry_run(void)
{
    test_home_begin();
    struct result r = CLI(NULL, "init");
    result_free(&r);
    struct fake_model *model = use_model();
    model->reply = "NONE\n";

    r = CLI(NULL, "write", "--dry-run");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "Nothing to write: the queue is empty.\n");
    result_free(&r);

    for (int k = 0; k < 2; k++) {
        r = CLI("{\"command\": \"jq .a\", \"session_id\": \"s1\"}", "capture");
        result_free(&r);
    }
    r = CLI("{\"command\": \"rsync -a x y\", \"session_id\": \"s2\"}", "capture");
    result_free(&r);

    /* The rows a run would draft, ranked as vade new ranks them, and no model call. */
    r = CLI(NULL, "write", "--dry-run");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "COUNT") != NULL && strstr(r.out, "REASON") != NULL);
    CHECK(strstr(r.out, "new command  jq") != NULL);
    CHECK(strstr(r.out, "rsync") == NULL);
    CHECK_STR(r.err, "");
    result_free(&r);
    r = CLI(NULL, "write", "--all", "--dry-run");
    CHECK(strstr(r.out, "jq") != NULL && strstr(r.out, "rsync::-a") != NULL);
    result_free(&r);
    r = CLI(NULL, "write", "--dry-run", "--session", "s2");
    CHECK(strstr(r.out, "rsync::-a") != NULL && strstr(r.out, "jq") == NULL);
    result_free(&r);
    CHECK_INT(model->calls, 0);

    r = CLI(NULL, "write", "--dry-run", "jq");
    CHECK_INT(r.rc, 2);
    CHECK(strstr(r.err, "--dry-run shows what the queue would draft") != NULL);
    result_free(&r);
    CHECK_INT(model->calls, 0);
    test_home_end();
}

/* A capture one hour ago, in the digest's window. */
static void capture_recent(const char *agent, const char *command, int code)
{
    struct buf json = BUF_INIT;
    buf_printf(&json,
               "{\"command\": \"%s\", \"agent\": \"%s\", \"exit_code\": %d, \"timestamp\": %lld}",
               command, agent, code, (long long)time(NULL) - 3600);
    struct result r = CLI(json.ptr, "capture");
    CHECK_INT(r.rc, 0);
    result_free(&r);
    buf_free(&json);
}

static void test_digest_command(void)
{
    const char *home = test_home_begin();
    struct result r = CLI(NULL, "digest");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "run 'vade init'") != NULL);
    result_free(&r);
    r = CLI(NULL, "digest", "--once");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "");
    CHECK_STR(r.err, "");
    result_free(&r);
    r = CLI(NULL, "digest", "--frob");
    CHECK_INT(r.rc, 2);
    CHECK_STR(r.err, "vade: unknown option '--frob'\nusage: vade digest [--once] [--json]\n");
    result_free(&r);

    r = CLI(NULL, "init");
    result_free(&r);
    r = CLI(merge_entry, "add");
    result_free(&r);
    r = CLI(NULL, "digest");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "Nothing for this week") != NULL);
    result_free(&r);
    r = CLI(NULL, "digest", "--once");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "");
    result_free(&r);

    capture_recent("claude-code", "git merge --no-ff main", 0);

    /* VADE_DISABLE silences the shell's call, and consumes nothing. */
    setenv("VADE_DISABLE", "1", 1);
    r = CLI(NULL, "digest", "--once");
    CHECK_STR(r.out, "");
    result_free(&r);
    unsetenv("VADE_DISABLE");

    r = CLI(NULL, "digest", "--once");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "One operation agents ran lately") != NULL);
    CHECK(strstr(r.out, "## git/merge-branch\n") != NULL);
    CHECK(strstr(r.out, "- Command: `git merge --no-ff main`, run 1 time\n") != NULL);
    CHECK(strstr(r.out, "- Flag: `--no-ff`\n") != NULL);
    CHECK(strstr(r.out, "- Why: `--no-ff` keeps a merge commit.\n") != NULL);
    result_free(&r);
    r = CLI(NULL, "digest", "--once");
    CHECK_STR(r.out, "");
    result_free(&r);

    /* The week stays pinned: asking again shows the same picks, without rework. */
    capture_recent("claude-code", "git merge --no-ff other", 0);
    r = CLI(NULL, "digest");
    CHECK(strstr(r.out, "run 1 time") != NULL);
    result_free(&r);

    /* digest_file receives the same text. */
    struct buf cfg = BUF_INIT, want = BUF_INIT;
    buf_printf(&cfg, "digest_file = \"%s/picks.md\"\n", home);
    test_file("config.toml", cfg.ptr);
    r = CLI(NULL, "digest");
    CHECK_INT(r.rc, 0);
    buf_printf(&want, "%s/picks.md", home);
    char *written = test_slurp(want.ptr);
    CHECK_STR(written, r.out);
    free(written);
    result_free(&r);

    test_file("config.toml", "digest_file = \"relative.md\"\n");
    r = CLI(NULL, "digest");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "digest_file must be an absolute path: relative.md") != NULL);
    result_free(&r);

    char *saved = getenv("HOME") ? xstrdup(getenv("HOME")) : NULL;
    setenv("HOME", home, 1);
    test_file("config.toml", "digest_file = \"~/tilde.md\"\n");
    r = CLI(NULL, "digest");
    CHECK_INT(r.rc, 0);
    result_free(&r);
    buf_reset(&want);
    buf_printf(&want, "%s/tilde.md", home);
    written = test_slurp(want.ptr);
    CHECK(written && strstr(written, "## git/merge-branch"));
    free(written);

    /* strftime patterns name one file a week, such as a note in a vault. */
    char week[DIGEST_WEEK_SIZE];
    digest_week(now_ms(), week, sizeof week);
    test_file("config.toml", "digest_file = \"~/%G-W%V.md\"\n");
    r = CLI(NULL, "digest");
    CHECK_INT(r.rc, 0);
    result_free(&r);
    buf_reset(&want);
    buf_printf(&want, "%s/%s.md", home, week);
    written = test_slurp(want.ptr);
    CHECK(written && strstr(written, "## git/merge-branch"));
    free(written);
    struct buf longer = BUF_INIT;
    buf_puts(&longer, "digest_file = \"/");
    for (int k = 0; k < 5000; k++)
        buf_putc(&longer, 'x');
    buf_puts(&longer, "\"\n");
    test_file("config.toml", longer.ptr);
    r = CLI(NULL, "digest");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "digest_file is longer than a path can be: /xxx") != NULL);
    result_free(&r);
    buf_free(&longer);

    test_file("config.toml", "digest_file = \"~/missing/dir/x.md\"\n");
    r = CLI(NULL, "digest");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "vade: write ") != NULL);
    result_free(&r);
    if (saved)
        setenv("HOME", saved, 1);
    else
        unsetenv("HOME");
    free(saved);

    buf_free(&cfg);
    buf_free(&want);
    test_home_end();
}

static const char stale_entry[] = "---\n"
                                  "id: jq/raw-output\n"
                                  "tools: [jq]\n"
                                  "aliases: [print strings bare]\n"
                                  "signatures: [jq::-r]\n"
                                  "verified: 2020-01-01\n"
                                  "---\n"
                                  "## Goal\nPrint strings without quotes.\n\n"
                                  "## Commands\njq -r .name\n\n"
                                  "## Why these flags\n`-r` drops the quotes. Handy in pipes.\n\n"
                                  "## Gotchas\n- A null prints bare too.\n";

/* The local date days from now, as vade quiz prints it. */
static void day_from_now(int days, char *out, size_t cap)
{
    time_t t = time(NULL) + (time_t)days * 86400;
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(out, cap, "%Y-%m-%d", &tm);
}

/* Make every entry due again, as if the user last saw them long ago. */
static void quiz_rewind(void)
{
    struct buf e = BUF_INIT;
    sqlite3 *db = NULL;
    CHECK_INT(capture_open(&db, &e), 0);
    CHECK_INT(
        sqlite3_exec(db, "UPDATE opened SET ts = 0; UPDATE quiz SET ts = 0", NULL, NULL, NULL),
        SQLITE_OK);
    sqlite3_close(db);
    buf_free(&e);
}

static void test_quiz_command(void)
{
    static const struct {
        const char *in;
        int days; /* until it is asked again; 0 when the answer sets nothing */
    } grades[] = {
        {"\ny\n", 14},   /* the first yes */
        {"\nyes\n", 28}, /* a second doubles the gap */
        {"\nn\n", 3},    /* a no brings it back soon */
        {"\nY\n", 14},   /* and the streak starts over */
        {"\nq\n", 0},    /* q at the grade stops without one */
        {"\nmaybe\n", 0},
    };
    char day[16];
    struct buf want = BUF_INIT;
    test_home_begin();
    struct result r = CLI(NULL, "quiz");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "run 'vade init'") != NULL);
    result_free(&r);
    static const char *const bad[][3] = {{"quiz", "-n", "0"},
                                         {"quiz", "-n", "x"},
                                         {"quiz", "-n", "99999999999999999999"},
                                         {"quiz", "-x", NULL}};
    for (size_t k = 0; k < ARRAY_LEN(bad); k++) {
        r = cli(NULL, (const char *const[]){"vade", bad[k][0], bad[k][1], bad[k][2], NULL});
        CHECK_INT(r.rc, 2);
        result_free(&r);
    }

    r = CLI(NULL, "init");
    result_free(&r);
    r = CLI(NULL, "quiz");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "Nothing to ask: the knowledge base has no entries yet.\n");
    result_free(&r);
    r = CLI(stale_entry, "add");
    CHECK_INT(r.rc, 0);
    result_free(&r);

    /* q stops before the answer and leaves the entry due. */
    r = CLI("q\n", "quiz");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "1 of 1  jq/raw-output\n```\njq -r .name\n```\nWhat does `-r` do here?\n"
                        "[Enter for the answer, q to stop] ") != NULL);
    CHECK(strstr(r.out, "drops the quotes") == NULL);
    result_free(&r);

    /* Without a grade, the answer still counts as reading the entry. */
    r = CLI("\n", "quiz", "-n", "2");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "\n`-r` drops the quotes. Handy in pipes.\n"
                        "Did you know it? [y/n, q to stop] \n") != NULL);
    CHECK(strstr(r.out, "Asked again") == NULL);
    result_free(&r);
    r = CLI(NULL, "quiz");
    CHECK_INT(r.rc, 0);
    day_from_now(QUIZ_FIRST_DAYS, day, sizeof day);
    buf_printf(&want, "Nothing due. The next question comes on %s.\n", day);
    CHECK_STR(r.out, want.ptr);
    result_free(&r);

    /* Each grade sets when the entry is asked again. */
    for (size_t k = 0; k < ARRAY_LEN(grades); k++) {
        quiz_rewind();
        r = CLI(grades[k].in, "quiz");
        CHECK_INT(r.rc, 0);
        buf_reset(&want);
        if (grades[k].days) {
            day_from_now(grades[k].days, day, sizeof day);
            buf_printf(&want, "[y/n, q to stop] \nAsked again on %s.\n", day);
        }
        if (grades[k].days ? !strstr(r.out, want.ptr) : strstr(r.out, "Asked again") != NULL)
            test_fail(__FILE__, __LINE__, "grade %zu: %s", k, r.out);
        result_free(&r);
    }

    /* A grade the log cannot take ends the quiz with an error. */
    quiz_rewind();
    struct buf e = BUF_INIT;
    sqlite3 *db = NULL;
    CHECK_INT(capture_open(&db, &e), 0);
    CHECK_INT(sqlite3_exec(db,
                           "CREATE TRIGGER closed_insert BEFORE INSERT ON quiz"
                           " BEGIN SELECT RAISE(ABORT, 'closed'); END;"
                           "CREATE TRIGGER closed_update BEFORE UPDATE ON quiz"
                           " BEGIN SELECT RAISE(ABORT, 'closed'); END",
                           NULL, NULL, NULL),
              SQLITE_OK);
    sqlite3_close(db);
    r = CLI("\ny\n", "quiz");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.out, "drops the quotes") != NULL);
    CHECK_STR(r.err, "vade: record quiz answer: closed\n");
    result_free(&r);
    buf_free(&e);
    buf_free(&want);
    test_home_end();
}

static void test_lookup_marks_opened(void)
{
    test_home_begin();
    struct result r = CLI(NULL, "init");
    result_free(&r);
    r = CLI(stale_entry, "add");
    result_free(&r);
    r = CLI(NULL, "print", "strings", "bare");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "jq -r .name") != NULL);
    result_free(&r);
    r = CLI(NULL, "quiz");
    CHECK(strstr(r.out, "Nothing due.") != NULL);
    result_free(&r);
    test_home_end();
}

/* Each read has a JSON form, which a script gets on one line whatever the read found. */
static void test_json_reads(void)
{
    const char *home = test_home_begin();
    struct result r = CLI(NULL, "--json", "git", "merge");
    CHECK_INT(r.rc, 1);
    CHECK_STR(r.out, "");
    CHECK(strstr(r.err, "run 'vade init'") != NULL);
    result_free(&r);
    r = CLI(NULL, "--json");
    CHECK_INT(r.rc, 2);
    CHECK_STR(r.err, "usage: vade --json <query>\n");
    result_free(&r);

    r = CLI(NULL, "init");
    result_free(&r);
    r = CLI(NULL, "list", "--json");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "{\"entries\":[]}\n");
    result_free(&r);
    r = CLI(NULL, "new", "--json");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "{\"total\":0,\"queue\":[]}\n");
    result_free(&r);

    setenv("GIT_COMMITTER_DATE", "2026-11-01T09:00:00Z", 1);
    r = CLI(merge_entry, "add");
    result_free(&r);
    setenv("GIT_COMMITTER_DATE", "2026-11-05T14:30:00Z", 1);
    r = CLI(stale_entry, "add");
    result_free(&r);
    unsetenv("GIT_COMMITTER_DATE");

    struct buf merge = BUF_INIT, jq = BUF_INIT, want = BUF_INIT;
    buf_printf(&merge,
               "{\"id\":\"git/merge-branch\",\"scope\":\"global\",\"project\":false,"
               "\"path\":\"%s/kb/git/merge-branch.md\",\"tools\":[\"git\"],"
               "\"aliases\":[\"merge two branches\"],"
               "\"signatures\":[\"git:merge\",\"git:merge:--no-ff\"]",
               home);
    buf_printf(&jq,
               "{\"id\":\"jq/raw-output\",\"scope\":\"global\",\"project\":false,"
               "\"path\":\"%s/kb/jq/raw-output.md\",\"tools\":[\"jq\"],"
               "\"aliases\":[\"print strings bare\"],\"signatures\":[\"jq::-r\"]",
               home);

    /* A lookup carries the card, and the words after --json are the query whatever they hold. */
    r = CLI(NULL, "--json", "git", "merge", "--no-ff", "x");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.err, "");
    buf_printf(&want,
               "{\"query\":\"git merge --no-ff x\",\"tier\":\"signature\","
               "\"several\":false,\"note\":null,\"suggest\":null,\"hits\":[%s,"
               "\"exact\":true,\"fine\":\"git:merge:--no-ff\",\"card\":\"# git/merge-branch",
               merge.ptr);
    CHECK(strncmp(r.out, want.ptr, want.len) == 0);
    CHECK(strstr(r.out, "- `--no-ff` keeps a merge commit.\\n") != NULL);
    result_free(&r);

    /* A miss exits 1 and still answers in JSON, with nothing on stderr. */
    r = CLI(NULL, "--json", "frobnicate");
    CHECK_INT(r.rc, 1);
    CHECK_STR(r.err, "");
    CHECK_STR(r.out, "{\"query\":\"frobnicate\",\"tier\":\"none\",\"several\":false,"
                     "\"note\":\"No entry matches 'frobnicate'.\",\"suggest\":null,"
                     "\"hits\":[]}\n");
    result_free(&r);

    /* A script's read teaches no alias, and counts as a lookup, never as the person's reading. */
    r = CLI(NULL, "--json", "print", "strings", "without", "quotes");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.err, "");
    CHECK(strstr(r.out, "\"id\":\"jq/raw-output\"") != NULL);
    result_free(&r);
    r = CLI(NULL, "list", "jq");
    CHECK_STR(r.out, "jq/raw-output  print strings bare\n");
    result_free(&r);
    CHECK_INT(count("SELECT count(*) FROM lookups"), 2);
    CHECK_INT(count("SELECT count(*) FROM opened"), 0);

    /* list keeps its order and its filter, and --recent adds when each entry came. */
    r = CLI(NULL, "list", "--json");
    CHECK_INT(r.rc, 0);
    buf_reset(&want);
    buf_printf(&want, "{\"entries\":[%s},%s}]}\n", merge.ptr, jq.ptr);
    CHECK_STR(r.out, want.ptr);
    result_free(&r);
    r = CLI(NULL, "list", "--json", "jq");
    buf_reset(&want);
    buf_printf(&want, "{\"entries\":[%s}]}\n", jq.ptr);
    CHECK_STR(r.out, want.ptr);
    result_free(&r);
    r = CLI(NULL, "list", "--recent", "--json", "-n", "1");
    CHECK_INT(r.rc, 0);
    buf_reset(&want);
    buf_printf(&want, "{\"entries\":[%s,\"added_ms\":1793889000000}]}\n", jq.ptr);
    CHECK_STR(r.out, want.ptr);
    result_free(&r);
    r = CLI(NULL, "list", "--json", "-n", "1");
    CHECK_INT(r.rc, 2);
    result_free(&r);

    /* new gives the queue whole, and -n cuts it while total still counts every row. */
    r = CLI("{\"command\": \"tar -xzf a.tgz\", \"timestamp\": 1762437120}", "capture");
    result_free(&r);
    r = CLI("{\"command\": \"git gc\", \"timestamp\": 1762437180}", "capture");
    result_free(&r);
    r = CLI(NULL, "new", "--json", "-n", "1");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "{\"total\":2,\"queue\":[{\"signature\":\"git:gc\",\"tool\":\"git\","
                     "\"example\":\"git gc\",\"count\":1,\"last_ms\":1762437180000,"
                     "\"failed\":0,\"reason\":\"new command\"}]}\n");
    result_free(&r);
    r = CLI(NULL, "new", "--json", "--all");
    CHECK(strstr(r.out, "\"signature\":\"tar::-f,-x,-z\"") != NULL);
    result_free(&r);

    /* digest answers with the week even when it holds nothing, except under --once. */
    char week[DIGEST_WEEK_SIZE];
    digest_week(now_ms(), week, sizeof week);
    r = CLI(NULL, "digest", "--json");
    CHECK_INT(r.rc, 0);
    buf_reset(&want);
    buf_printf(&want, "{\"week\":\"%s\",\"picks\":[]}\n", week);
    CHECK_STR(r.out, want.ptr);
    result_free(&r);
    r = CLI(NULL, "digest", "--once", "--json");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "");
    result_free(&r);

    /* A pick is its entry and what the digest says of it. No file gets the JSON. */
    buf_reset(&want);
    buf_printf(&want, "digest_file = \"%s/picks.md\"\n", home);
    test_file("config.toml", want.ptr);
    capture_recent("claude-code", "git merge --no-ff main", 0);
    r = CLI(NULL, "digest", "--once", "--json");
    CHECK_INT(r.rc, 0);
    buf_reset(&want);
    buf_printf(&want,
               "{\"week\":\"%s\",\"picks\":[%s,\"signature\":\"git:merge:--no-ff\","
               "\"example\":\"git merge --no-ff main\",\"runs\":1,\"flag\":\"--no-ff\","
               "\"why\":\"`--no-ff` keeps a merge commit.\","
               "\"goal\":\"Bring main into a feature branch.\"}]}\n",
               week, merge.ptr);
    CHECK_STR(r.out, want.ptr);
    result_free(&r);
    r = CLI(NULL, "digest", "--once", "--json");
    CHECK_STR(r.out, "");
    result_free(&r);
    r = CLI(NULL, "digest", "--json");
    CHECK_STR(r.out, want.ptr);
    result_free(&r);
    buf_reset(&want);
    buf_printf(&want, "%s/picks.md", home);
    CHECK(access(want.ptr, F_OK) != 0);
    CHECK_INT(count("SELECT count(*) FROM opened"), 0);

    buf_free(&merge);
    buf_free(&jq);
    buf_free(&want);
    test_home_end();
}

static void test_sync_command(void)
{
    const char *home = test_home_begin();
    struct result r = CLI(NULL, "sync");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "run 'vade init'") != NULL);
    result_free(&r);
    r = CLI(NULL, "sync", "--frob");
    CHECK_INT(r.rc, 2);
    CHECK_STR(r.err, "vade: unknown option '--frob'\nusage: vade sync\n");
    result_free(&r);

    r = CLI(NULL, "init");
    result_free(&r);
    r = CLI(NULL, "sync");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "no remote: commits stay here") != NULL);
    result_free(&r);

    struct buf cmd = BUF_INIT;
    buf_printf(
        &cmd,
        "git init -q --bare '%s/remote.git' && git -C '%s/kb' remote add origin '%s/remote.git'",
        home, home, home);
    CHECK_INT(system(cmd.ptr), 0);
    test_file("kb/notes.txt", "scratch\n");
    test_file("kb/jq/raw-output.md", stale_entry);
    r = CLI(NULL, "sync");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "committed  1 entry\n") != NULL);
    CHECK(strstr(r.out, "left       notes.txt;") != NULL);
    CHECK(strstr(r.out, "pushed     3 commits to origin/") == NULL);
    CHECK(strstr(r.out, "pushed     2 commits to origin/") != NULL);
    result_free(&r);

    r = CLI(NULL, "sync");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "up to date with origin/") != NULL);
    result_free(&r);

    test_file("config.toml", "review = true\n");
    test_file("kb/jq/select-field.md",
              "---\nid: jq/select-field\ntools: [jq]\nsignatures: [jq]\n---\n## Goal\nG\n");
    r = CLI(NULL, "sync");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "review     1 entry left uncommitted") != NULL);
    result_free(&r);
    test_file("config.toml", "");

    /* A secret in an edit is scrubbed and reported; a broken entry stops the sync. */
    test_file("kb/jq/select-field.md",
              "---\nid: jq/select-field\ntools: [jq]\nsignatures: [jq]\n---\n## Goal\n"
              "curl -H 'Authorization: Bearer ghp_abcdefghijklmnopqrstuvwxyz0123456789'\n");
    r = CLI(NULL, "sync");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.err, "vade: redacted ") != NULL);
    result_free(&r);

    test_file("kb/jq/bad.md", "not an entry\n");
    r = CLI(NULL, "sync");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "vade: jq/bad.md: ") != NULL);
    result_free(&r);
    buf_free(&cmd);
    test_home_end();
}

/* Whether the file at path holds s anywhere, as raw bytes. */
static int file_holds(const char *path, const char *s)
{
    struct buf b = BUF_INIT;
    size_t n = strlen(s);
    int found = 0;
    if (read_file(path, 1u << 24, &b) == 0)
        for (size_t k = 0; !found && k + n <= b.len; k++)
            found = memcmp(b.ptr + k, s, n) == 0;
    buf_free(&b);
    return found;
}

static void test_redact_command(void)
{
    const char *home = test_home_begin();
    struct buf cmd = BUF_INIT, path = BUF_INIT;
    sqlite3 *db = NULL;

    /* A value belongs on stdin, never in argv. */
    struct result r = CLI(NULL, "redact", "hunter2xyz");
    CHECK_INT(r.rc, 2);
    CHECK(strstr(r.err, "give values on stdin with --value") != NULL);
    result_free(&r);
    r = CLI(NULL, "redact", "--frob");
    CHECK_INT(r.rc, 2);
    CHECK_STR(r.err, "vade: unknown option '--frob'\nusage: vade redact [--value]\n");
    result_free(&r);
    r = CLI("abc\nlonger-value\n", "redact", "--value");
    CHECK_INT(r.rc, 2);
    CHECK(strstr(r.err, "shorter than 4 characters") != NULL);
    result_free(&r);
    r = CLI("\n\r\n", "redact", "--value");
    CHECK_INT(r.rc, 2);
    CHECK_STR(r.err, "vade: no value on stdin\n");
    result_free(&r);

    r = CLI(NULL, "redact");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "log.db     nothing to rewrite\nlogs       nothing to rewrite\n");
    result_free(&r);

    /* Commands logged before today's rules, a value in a log, an entry and history. */
    r = CLI(NULL, "init");
    result_free(&r);
    struct buf e = BUF_INIT;
    CHECK_INT(capture_open(&db, &e), 0);
    CHECK_INT(sqlite3_exec(
                  db,
                  "INSERT INTO captures (ts, agent, command) VALUES (1, 't', "
                  "'docker login -u a -p s3cretvalue');"
                  "INSERT INTO invocations VALUES (last_insert_rowid(), 0, 'docker', "
                  "'docker:login', 'docker:login:-p,-u', 'docker login -u a -p s3cretvalue');"
                  "INSERT INTO captures (ts, agent, command) VALUES (2, 't', 'echo hunter2xyz');"
                  "INSERT INTO invocations VALUES (last_insert_rowid(), 0, 'echo', 'echo', 'echo', "
                  "'echo hunter2xyz');",
                  NULL, NULL, NULL),
              SQLITE_OK);
    sqlite3_close(db);
    buf_free(&e);
    test_file("authoring.log", "a draft said hunter2xyz\n== session 550e8400-e29b-41d4-a716-"
                               "446655440000\n");
    test_file("kb/docker/login.md",
              "---\nid: docker/login\ntools: [docker]\nsignatures: [docker:login]\n"
              "verified: 2026-11-06\nscope: global\n---\n## Goal\nLog in with hunter2xyz.\n\n"
              "## Commands\ndocker login -u a -p s3cretvalue\n\n## Why these flags\nNone.\n\n"
              "## Gotchas\nNone.\n");
    buf_printf(&cmd, "git -C '%s/kb' add -A && git -C '%s/kb' commit -qm hand", home, home);
    CHECK_INT(system(cmd.ptr), 0);

    /* A detached worker holding authoring.log open goes on writing into the redacted file. */
    buf_printf(&path, "%s/authoring.log", home);
    int held = open(path.ptr, O_WRONLY | O_APPEND);
    CHECK(held >= 0);
    r = CLI("hunter2xyz\n", "redact", "--value");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "log.db     4 stored fields rewritten\n"
                     "logs       1 file rewritten\n"
                     "global     1 entry rewritten and committed\n");
    CHECK(strstr(r.err, "still holds the value, and vade does not rewrite history") != NULL);
    CHECK(strstr(r.err, "filter-repo --replace-text <file>") != NULL);
    result_free(&r);
    CHECK_INT(write(held, "later\n", 6), 6);
    close(held);

    char *log = test_slurp(path.ptr);
    CHECK_STR(log, "a draft said <redacted>\n== session 550e8400-e29b-41d4-a716-446655440000\n"
                   "later\n");
    free(log);
    buf_reset(&path);
    buf_printf(&path, "%s/kb/docker/login.md", home);
    char *text = test_slurp(path.ptr);
    CHECK(strstr(text, "Log in with <redacted>.") && strstr(text, "-p <redacted>\n"));
    free(text);
    static const char *const files[] = {"log.db", "log.db-wal"};
    for (size_t k = 0; k < ARRAY_LEN(files); k++) {
        buf_reset(&path);
        buf_printf(&path, "%s/%s", home, files[k]);
        CHECK(!file_holds(path.ptr, "hunter2xyz") && !file_holds(path.ptr, "s3cretvalue"));
    }

    r = CLI(NULL, "redact");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "log.db     nothing to rewrite\nlogs       nothing to rewrite\n"
                     "global     nothing to rewrite\n");
    CHECK_STR(r.err, "");
    result_free(&r);

    /* A broken config.toml stops the bases, after the log is clean. */
    test_file("config.toml", "frob = 1\n");
    r = CLI(NULL, "redact");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.out, "log.db     nothing to rewrite\n") != NULL);
    result_free(&r);
    buf_free(&cmd);
    buf_free(&path);
    test_home_end();
}

static void test_completion_command(void)
{
    test_home_begin();
    struct result r = CLI(NULL, "completion", "bash");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "complete -o default -F _vade vade") != NULL);
    result_free(&r);
    r = CLI(NULL, "completion", "fish");
    CHECK_INT(r.rc, 2);
    CHECK_STR(r.err, "vade: no snippet for 'fish'; use zsh or bash\n");
    result_free(&r);
    r = CLI(NULL, "completion");
    CHECK_INT(r.rc, 2);
    result_free(&r);

    r = CLI(NULL, "__complete", "ids");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "");
    result_free(&r);
    r = CLI(NULL, "init");
    result_free(&r);
    r = CLI(merge_entry, "add");
    result_free(&r);
    capture_recent("claude-code", "rg -l foo", 0);
    capture_recent("claude-code", "git merge --no-ff main", 0);
    r = CLI(NULL, "__complete", "ids");
    CHECK_STR(r.out, "git/merge-branch\n");
    result_free(&r);
    r = CLI(NULL, "__complete", "sigs");
    CHECK_STR(r.out, "rg::-l\n");
    result_free(&r);
    r = CLI(NULL, "__complete", "tools");
    CHECK_STR(r.out, "git\n");
    result_free(&r);
    r = CLI(NULL, "__complete", "other");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "");
    result_free(&r);

    /* vade help completes the commands it can describe, hidden ones left out. */
    r = CLI(NULL, "__complete", "commands");
    CHECK(strncmp(r.out, "--full\n--raw\n--json\nlist\nwhy\n", 29) == 0);
    CHECK(strstr(r.out, "\nhelp\n") != NULL);
    CHECK(strstr(r.out, "\nmcp\n") != NULL);
    CHECK(strstr(r.out, "__") == NULL);
    result_free(&r);
    r = CLI(NULL, "completion", "zsh");
    CHECK(strstr(r.out, "help)\n    printf '%s\\n' --all\n") != NULL);
    CHECK(strstr(r.out, " __complete commands\n") != NULL);
    CHECK(strstr(r.out, "--full)\n") != NULL);
    CHECK(strstr(r.out, "hook)\n    printf '%s\\n' shell wrap contract --no-agent --exit-code "
                        "--cwd --session\n") != NULL);
    CHECK(strstr(r.out, " __complete harnesses\n") != NULL);
    result_free(&r);
    test_home_end();
}

static const char tar_entry[] = "---\n"
                                "id: tar/create-archive\n"
                                "tools: [tar, gzip]\n"
                                "aliases: [make a tarball, pack a directory]\n"
                                "signatures: [\"tar::-c,-f,-z\"]\n"
                                "---\n"
                                "## Goal\nPack a directory.\n\n"
                                "## Commands\ntar -czf <archive>.tgz <dir>\n\n"
                                "## Why these flags\n`-z` compresses.\n\n"
                                "## Gotchas\n- Paths are relative.\n";

static const char jq_entry[] = "---\n"
                               "id: jq/select-keys\n"
                               "tools: [jq]\n"
                               "signatures: [jq]\n"
                               "---\n"
                               "## Goal\nPick keys.\n\n"
                               "## Commands\njq '{a, b}' f.json\n\n"
                               "## Why these flags\nNone.\n\n"
                               "## Gotchas\n- Quote the filter.\n";

static void test_list_command(void)
{
    test_home_begin();
    struct result r = CLI(NULL, "list");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "run 'vade init'") != NULL);
    result_free(&r);
    r = CLI(NULL, "init");
    result_free(&r);
    r = CLI(NULL, "list");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "The knowledge base has no entries yet.\n");
    result_free(&r);

    setenv("GIT_COMMITTER_DATE", "2026-11-01T09:00:00Z", 1);
    r = CLI(merge_entry, "add");
    result_free(&r);
    setenv("GIT_COMMITTER_DATE", "2026-11-05T14:30:00Z", 1);
    r = CLI(tar_entry, "add");
    result_free(&r);
    unsetenv("GIT_COMMITTER_DATE");
    r = CLI(NULL, "list");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "git/merge-branch    merge two branches\n"
                     "tar/create-archive  make a tarball; pack a directory\n");
    result_free(&r);

    /* --recent orders by the commit that added each entry, newest first. */
    r = CLI(NULL, "list", "--recent");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "ADDED             ID                  ALIASES\n"
                     "2026-11-05 14:30  tar/create-archive  make a tarball; pack a directory\n"
                     "2026-11-01 09:00  git/merge-branch    merge two branches\n");
    result_free(&r);
    r = CLI(NULL, "list", "--recent", "-n", "1");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "ADDED             ID                  ALIASES\n"
                     "2026-11-05 14:30  tar/create-archive  make a tarball; pack a directory\n");
    result_free(&r);
    r = CLI(NULL, "list", "--recent", "git");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "ADDED             ID                ALIASES\n"
                     "2026-11-01 09:00  git/merge-branch  merge two branches\n");
    result_free(&r);

    /* An entry no commit holds yet is as new as its file. */
    test_file("kb/jq/select-keys.md", jq_entry);
    r = CLI(NULL, "index");
    result_free(&r);
    r = CLI(NULL, "list", "--recent", "-n", "1");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "jq/select-keys") != NULL);
    CHECK(strstr(r.out, "tar/create-archive") == NULL);
    result_free(&r);

    /* A git that cannot run is said, not passed off as a base with no history. */
    char *path = xstrdup(getenv("PATH"));
    setenv("PATH", "/dev/null", 1);
    r = CLI(NULL, "list", "--recent");
    CHECK_INT(r.rc, 1);
    CHECK_STR(r.err, "vade: git is not installed\n");
    result_free(&r);
    setenv("PATH", path, 1);
    free(path);

    /* -n says nothing without --recent. */
    r = CLI(NULL, "list", "-n", "2");
    CHECK_INT(r.rc, 2);
    CHECK_STR(r.err, "vade: -n needs --recent\n"
                     "usage: vade list [--json] [<tool>]\n"
                     "       vade list --recent [-n N] [--json] [<tool>]\n");
    result_free(&r);
    r = CLI(NULL, "list", "--recent", "-n", "0");
    CHECK_INT(r.rc, 2);
    CHECK_STR(r.err, "vade: -n needs a positive number\n");
    result_free(&r);

    /* Any tool an entry lists narrows the list; a word none lists stays a query. */
    r = CLI(NULL, "list", "gzip");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "tar/create-archive  make a tarball; pack a directory\n");
    result_free(&r);
    r = CLI(NULL, "list", "files");
    CHECK_INT(r.rc, 1);
    CHECK_STR(r.err, "No entry matches 'list files'.\n");
    result_free(&r);
    r = CLI(NULL, "list", "--all");
    CHECK_INT(r.rc, 2);
    CHECK_STR(r.err, "vade: unknown option '--all'\n"
                     "usage: vade list [--json] [<tool>]\n"
                     "       vade list --recent [-n N] [--json] [<tool>]\n");
    result_free(&r);

    /* Entries from a project base come first, under titles that tell the bases apart. */
    r = CLI(NULL, "init", "--project");
    result_free(&r);
    r = CLI("---\nid: make/build\ntools: [make]\nsignatures: [make]\n---\n"
            "## Goal\nG\n## Commands\nmake\n## Why these flags\nW\n## Gotchas\n- X\n",
            "add", "--project");
    result_free(&r);
    r = CLI(NULL, "list");
    CHECK(strncmp(r.out, "project ", 8) == 0);
    CHECK(strstr(r.out, ":\n  make/build\n\nglobal:\n  git/merge-branch    merge two branches\n") !=
          NULL);
    result_free(&r);
    test_home_end();
}

/* An executable script at rel in the home, for EDITOR. Returns its path, which the caller frees. */
static char *editor_script(const char *rel, const char *body)
{
    struct buf text = BUF_INIT;
    buf_printf(&text, "#!/bin/sh\n%s", body);
    char *path = xstrdup(test_file(rel, text.ptr));
    chmod(path, 0755);
    buf_free(&text);
    return path;
}

static size_t dir_count(const char *path)
{
    DIR *d = opendir(path);
    struct dirent *de;
    size_t n = 0;
    while (d && (de = readdir(d)) != NULL)
        n += strcmp(de->d_name, ".") != 0 && strcmp(de->d_name, "..") != 0;
    if (d)
        closedir(d);
    return n;
}

static void test_edit_command(void)
{
    const char *home = test_home_begin();
    const char *was = getenv("TMPDIR");
    char *saved = was ? xstrdup(was) : NULL;
    struct buf tmp = BUF_INIT, good = BUF_INIT, bad = BUF_INIT, path = BUF_INIT;
    buf_printf(&tmp, "%s/tmp", home);
    buf_printf(&path, "%s/kb/git/merge-branch.md", home);
    mkdir_p(tmp.ptr, 0700);
    setenv("TMPDIR", tmp.ptr, 1);
    unsetenv("VISUAL");
    struct result r = CLI(NULL, "init");
    result_free(&r);
    r = CLI(merge_entry, "add");
    result_free(&r);
    char *before = test_slurp(path.ptr);
    buf_replace(before, "Conflicts.", "Conflicts; git merge --abort backs out.", &good);
    buf_replace(before, "## Gotchas\n- Conflicts.\n", "", &bad);
    test_file("good.md", good.ptr);
    test_file("bad.md", bad.ptr);

    /* Saving nothing changes nothing, and the copy goes. */
    setenv("EDITOR", "true", 1);
    r = CLI(NULL, "edit", "git/merge-branch");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "unchanged  git/merge-branch\n");
    CHECK_INT(dir_count(tmp.ptr), 0);
    result_free(&r);

    /* A good edit is stored, and the copy goes with the editor's backup beside it. */
    struct buf body = BUF_INIT;
    buf_printf(&body, "cp \"$1\" \"$1~\"\ncp '%s/good.md' \"$1\"\n", home);
    char *ed = editor_script("ed-good", body.ptr);
    setenv("EDITOR", ed, 1);
    r = CLI(NULL, "edit", "git/merge-branch");
    CHECK_INT(r.rc, 0);
    CHECK(strncmp(r.out, "edited     git/merge-branch ", 28) == 0);
    CHECK_STR(r.err, "");
    CHECK_INT(dir_count(tmp.ptr), 0);
    result_free(&r);
    char *now = test_slurp(path.ptr);
    CHECK(now && strstr(now, "git merge --abort backs out.") != NULL);
    free(now);
    free(ed);

    /* A version at fault opens again on yes. */
    buf_reset(&body);
    buf_printf(&body,
               "cd '%s'\nif [ -f tried ]; then cp good.md \"$1\"; else touch tried; cp bad.md "
               "\"$1\"; fi\n",
               home);
    ed = editor_script("ed-twice", body.ptr);
    setenv("EDITOR", ed, 1);
    test_file("good.md", before);
    r = CLI("y\n", "edit", "git/merge-branch");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.err, "vade: section '## Gotchas' is missing\nEdit it again? [y/N] \n");
    CHECK(strncmp(r.out, "edited     git/merge-branch ", 28) == 0);
    result_free(&r);
    free(ed);

    /* On no it stays in its copy, and the entry as it was. */
    now = test_slurp(path.ptr);
    struct buf cmd = BUF_INIT;
    buf_printf(&cmd, "cp '%s/bad.md'", home);
    setenv("EDITOR", cmd.ptr, 1);
    r = CLI("n\n", "edit", "git/merge-branch");
    CHECK_INT(r.rc, 1);
    CHECK(strstr(r.err, "vade: git/merge-branch is unchanged; the edit is kept in ") != NULL);
    CHECK(strstr(r.err, "/tmp/vade-edit-") != NULL);
    CHECK_INT(dir_count(tmp.ptr), 1);
    result_free(&r);
    char *after = test_slurp(path.ptr);
    CHECK_STR(after, now);
    free(after);
    free(now);

    /* An editor that fails, and an id no entry has, change nothing. */
    setenv("EDITOR", "false", 1);
    r = CLI(NULL, "edit", "git/merge-branch");
    CHECK_INT(r.rc, 1);
    CHECK_STR(r.err, "vade: false exited with status 1\n");
    CHECK_INT(dir_count(tmp.ptr), 1);
    result_free(&r);
    r = CLI(NULL, "edit", "git/nope");
    CHECK_INT(r.rc, 1);
    CHECK_STR(r.err, "vade: no entry has the id git/nope; vade list shows them\n");
    result_free(&r);

    /* Words that are not an id stay a query, and edit alone is a usage error. */
    r = CLI(NULL, "edit", "a", "file");
    CHECK_STR(r.err, "No entry matches 'edit a file'.\n");
    result_free(&r);
    r = CLI(NULL, "edit");
    CHECK_INT(r.rc, 2);
    CHECK_STR(r.err, "usage: vade edit <id>\n");
    result_free(&r);

    unsetenv("EDITOR");
    if (saved)
        setenv("TMPDIR", saved, 1);
    else
        unsetenv("TMPDIR");
    free(saved);
    free(before);
    buf_free(&tmp);
    buf_free(&good);
    buf_free(&bad);
    buf_free(&path);
    buf_free(&cmd);
    buf_free(&body);
    test_home_end();
}

static void test_skip_command(void)
{
    static const struct {
        const char *sig;
        const char *want;
    } refused[] = {
        {"curl::-L,-S,-f,-s",
         "vade: curl::-L,-S,-f,-s is not in the queue; it was skipped already, or is not worth an "
         "entry\n"},
        {"git:merge:--no-ff",
         "vade: git:merge:--no-ff has an entry, git/merge-branch, so it is not "
         "queued\n"},
        {"jq:-r", "vade: jq:-r was never captured; vade new lists the queue\n"},
    };
    test_home_begin();
    struct result r = CLI(NULL, "init");
    result_free(&r);
    r = CLI(merge_entry, "add");
    result_free(&r);
    capture_recent("claude-code", "curl -fsSL https://example.com", 0);
    capture_recent("claude-code", "git gc", 0);
    capture_recent("claude-code", "git merge --no-ff main", 0);

    r = CLI(NULL, "skip", "curl::-L,-S,-f,-s");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "skipped    curl::-L,-S,-f,-s\n");
    result_free(&r);
    r = CLI(NULL, "new");
    CHECK(strstr(r.out, "curl") == NULL);
    CHECK(strstr(r.out, "git:gc") != NULL);
    result_free(&r);

    for (size_t k = 0; k < ARRAY_LEN(refused); k++) {
        r = CLI(NULL, "skip", refused[k].sig);
        CHECK_INT(r.rc, 1);
        CHECK_STR(r.out, "");
        CHECK_STR(r.err, refused[k].want);
        result_free(&r);
    }

    /* One that cannot be skipped does not stop the rest. */
    r = CLI(NULL, "skip", "jq:-r", "git:gc");
    CHECK_INT(r.rc, 1);
    CHECK_STR(r.out, "skipped    git:gc\n");
    result_free(&r);

    /* A word vade never captured stays a query; options and nothing are usage errors. */
    r = CLI(NULL, "skip", "lunch");
    CHECK_STR(r.err, "No entry matches 'skip lunch'.\n");
    result_free(&r);
    r = CLI(NULL, "skip");
    CHECK_INT(r.rc, 2);
    CHECK_STR(r.err, "usage: vade skip <signature>...\n");
    result_free(&r);
    r = CLI(NULL, "skip", "--undo", "git:gc");
    CHECK_INT(r.rc, 2);
    CHECK_STR(r.err, "vade: unknown option '--undo'\nusage: vade skip <signature>...\n");
    result_free(&r);
    test_home_end();
}

static void test_shell_init_digest(void)
{
    test_home_begin();
    struct result r = CLI(NULL, "shell-init", "zsh");
    CHECK(strstr(r.out, "digest --once") == NULL);
    result_free(&r);
    test_file("config.toml", "digest_shell = true\n");
    r = CLI(NULL, "shell-init", "zsh");
    CHECK(strstr(r.out, "if [ -t 1 ]; then ") != NULL);
    CHECK(strstr(r.out, " digest --once 2>/dev/null; fi\n") != NULL);
    result_free(&r);

    /* A broken config never stops the shell's own snippet. */
    test_file("config.toml", "nonsense\n");
    r = CLI(NULL, "shell-init", "bash");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "PROMPT_COMMAND=") != NULL);
    result_free(&r);
    test_home_end();
}

static void test_help(void)
{
    test_home_begin();
    struct result r = CLI(NULL, "init");
    result_free(&r);

    /* Plumbing waits for --all. */
    r = CLI(NULL, "help");
    CHECK(strstr(r.out, "\nbuild the knowledge base:\n  init [<git-url>]") != NULL);
    CHECK(strstr(r.out, "  write [<signature>...]     draft entries") != NULL);
    CHECK(strstr(r.out, "  setup <agent>              let an agent read the knowledge base") !=
          NULL);
    CHECK(strstr(r.out, "\nenvironment:\n  VADE_HOME") != NULL);
    CHECK(strstr(r.out, "plumbing:") == NULL);
    CHECK(strstr(r.out, "\n  capture ") == NULL);
    CHECK(strstr(r.out, "vade help --all adds plumbing.\n") != NULL);
    result_free(&r);
    r = CLI(NULL, "help", "--all");
    CHECK_INT(r.rc, 0);
    CHECK(strstr(r.out, "\nplumbing:\n  capture ") != NULL);
    CHECK(strstr(r.out, "\n  hook <harness>") != NULL);
    CHECK(strstr(r.out, "__") == NULL);
    result_free(&r);

    r = CLI(NULL, "write", "--help");
    CHECK_INT(r.rc, 0);
    CHECK_STR(r.out, "usage: vade write [-n N | --all] [--session ID] [--project] [--dry-run] "
                     "[<signature>...]\n"
                     "\n"
                     "draft entries for the queue, a session or signatures\n"
                     "\n"
                     "  -n N          store up to N entries (default 1)\n"
                     "  --all         draft for the whole queue\n"
                     "  --session ID  draft for what one agent session ran\n"
                     "  --project     store drafts in the project knowledge base\n"
                     "  --dry-run     show what the queue would draft, and call no model\n");
    CHECK_STR(r.err, "");
    result_free(&r);
    r = CLI(NULL, "index", "-h");
    CHECK_STR(r.out, "usage: vade index\n\nrebuild index.tsv after editing entries by hand\n");
    result_free(&r);

    /* Every command a person can name answers --help, the same as vade help names it. */
    for (size_t k = 0; cli_command(k); k++) {
        const struct cli_command *c = cli_command(k);
        if (!c->name || c->group == CLI_HIDDEN || strcmp(c->name, "--") == 0)
            continue;
        struct buf want = BUF_INIT, forms = BUF_INIT;
        cli_usage(c, &forms);
        buf_printf(&want, "usage: vade %.*s\n", (int)strcspn(forms.ptr, "\n"), forms.ptr);
        buf_free(&forms);
        r = cli(NULL, (const char *const[]){"vade", c->name, "--help", NULL});
        struct result named = cli(NULL, (const char *const[]){"vade", "help", c->name, NULL});
        if (r.rc != 0 || strncmp(r.out, want.ptr, want.len) != 0 || strcmp(r.err, "") != 0)
            test_fail(__FILE__, __LINE__, "%s --help: rc %d out '%s' err '%s'", c->name, r.rc,
                      r.out, r.err);
        CHECK_STR(named.out, r.out);
        result_free(&r);
        result_free(&named);
        buf_free(&want);
    }

    /* -h and --help spell help, and hand it the command. */
    r = CLI(NULL, "-h", "sync");
    CHECK_STR(r.out, "usage: vade sync\n\ncommit what changed, pull, and push to your remote\n");
    result_free(&r);
    r = CLI(NULL, "--help", "--all");
    CHECK(strstr(r.out, "\nplumbing:\n") != NULL);
    result_free(&r);
    r = CLI(NULL, "--help", "nope");
    CHECK_INT(r.rc, 2);
    CHECK_STR(r.err, "usage: vade help [<command>]\n       vade help --all\n");
    result_free(&r);
    r = CLI(NULL, "help", "__complete");
    CHECK_INT(r.rc, 1);
    CHECK_STR(r.err, "No entry matches 'help __complete'.\n");
    result_free(&r);
    r = CLI(NULL, "help", "--all", "write");
    CHECK_INT(r.rc, 2);
    result_free(&r);

    /* Only right after the command: later, --help belongs to the command line. */
    r = CLI(NULL, "sig", "git", "--help");
    CHECK_INT(r.rc, 0);
    CHECK(strncmp(r.out, "git --help\n", 11) == 0);
    result_free(&r);

    /* After --, --help is the query. */
    r = CLI(NULL, "--", "--help");
    CHECK_INT(r.rc, 1);
    CHECK_STR(r.err, "No entry matches '--help'.\n");
    result_free(&r);
    r = CLI(NULL, "--full");
    CHECK_INT(r.rc, 2);
    CHECK_STR(r.err, "usage: vade --full <query>\n");
    result_free(&r);
    r = CLI(NULL, "");
    CHECK_INT(r.rc, 2);
    CHECK_STR(r.err, "usage: vade <query>\n");
    result_free(&r);
    test_home_end();
}

/* The row a line names after vade, the query's when none does. */
static const struct cli_command *row_for(const char *word)
{
    const struct cli_command *query = NULL;
    for (size_t k = 0; cli_command(k); k++) {
        const struct cli_command *c = cli_command(k);
        if (c->name && strcmp(c->name, word) == 0)
            return c;
        if (!c->name)
            query = c;
    }
    return query;
}

/* What a line reads as against its row: options with their values, then words, or the error. */
static void parse_line(const char *const *line, struct buf *out)
{
    int argc = 0;
    while (line[argc])
        argc++;
    char **argv = xcalloc((size_t)argc + 1, sizeof *argv);
    for (int k = 0; k < argc; k++)
        argv[k] = xstrdup(line[k]);
    struct cli_args a;
    struct buf err = BUF_INIT;
    const struct cli_command *c = row_for(argv[1]);
    if (cli_parse(c, argc, argv, &a, &err) != 0) {
        buf_printf(out, "error: %s", buf_str(&err));
    } else {
        for (int k = 0; k < CLI_FLAGS; k++)
            if (a.opt[k])
                buf_printf(out, "%s%s%s ", c->flags[k].name, *a.opt[k] ? "=" : "", a.opt[k]);
        for (int k = 0; k < a.n; k++)
            buf_printf(out, "[%s]", a.words[k]);
    }
    CHECK(a.words[a.n] == NULL);
    cli_args_free(&a);
    buf_free(&err);
    for (int k = 0; k < argc; k++)
        free(argv[k]);
    free(argv);
}

#define LINE(...) ((const char *const[]){"vade", __VA_ARGS__, NULL})

/* The row reads a line, so no command parses its own arguments. */
static void test_parse(void)
{
    const struct {
        const char *const *argv;
        const char *want;
    } cases[] = {
        /* Options and words in any order. */
        {LINE("write", "-n", "3", "git:gc", "--project"), "-n=3 --project [git:gc]"},
        {LINE("write", "--", "--odd"), "[--odd]"},
        {LINE("add", "-"), "[-]"},
        {LINE("write", "--session"), "error: --session needs ID"},
        {LINE("write", "--bogus", "x"), "error: unknown option '--bogus'"},
        {LINE("write", "-n", "1", "-n", "2"), "error: -n is given twice"},
        {LINE("edit"), "error: "},
        {LINE("edit", "a/b", "c/d"), "error: "},
        {LINE("index", "x"), "error: "},

        /* Options, then text that may hold anything. */
        {LINE("why", "--project", "git", "merge", "--no-ff"), "--project [git][merge][--no-ff]"},
        {LINE("why", "--bogus", "git"), "error: unknown option '--bogus'"},
        {LINE("wrap", "--agent", "bot", "--", "prog", "--flag"), "--agent=bot [prog][--flag]"},
        {LINE("wrap", "prog", "--agent", "x"), "[prog][--agent][x]"},
        {LINE("--full", "--", "git"), "[git]"},
        {LINE("git", "log", "-1"), "[git][log][-1]"},

        /* Text alone, with no options. */
        {LINE("--", "--full"), "[--full]"},
        {LINE("--"), "error: "},

        /* help names a command, and some commands are spelled like options. */
        {LINE("help", "--full"), "[--full]"},
        {LINE("help", "--all"), "--all "},
        {LINE("help", "--nope"), "error: unknown option '--nope'"},

        {LINE("hook", "shell", "--exit-code", "0", "--cwd", "/"), "--exit-code=0 --cwd=/ [shell]"},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct buf got = BUF_INIT;
        parse_line(cases[k].argv, &got);
        if (strcmp(got.ptr, cases[k].want) != 0)
            test_fail(__FILE__, __LINE__, "case %zu: got '%s', want '%s'", k, got.ptr,
                      cases[k].want);
        buf_free(&got);
    }
}

/* Each usage form shows only options its row lists, with what they take, and shows every one. */
static void test_command_table(void)
{
    for (size_t k = 0; cli_command(k); k++) {
        const struct cli_command *c = cli_command(k);
        const char *name = c->name ? c->name : "query";
        if (c->group != CLI_HIDDEN && (!c->usage || !c->summary))
            test_fail(__FILE__, __LINE__, "%s: no usage or summary", name);
        if (c->most != CLI_MANY && c->least > c->most)
            test_fail(__FILE__, __LINE__, "%s: takes at least %d words and at most %d", name,
                      c->least, c->most);
        if (c->read == CLI_RAW && c->flags[0].name)
            test_fail(__FILE__, __LINE__, "%s: reads no options, so it lists none", name);
        if (!c->usage)
            continue;

        int shown[CLI_FLAGS] = {0};
        struct buf forms = BUF_INIT;
        cli_usage(c, &forms);
        for (char *line = forms.ptr, *next; line && *line; line = next) {
            next = strchr(line, '\n');
            if (next)
                *next++ = '\0';
            char *save = NULL, *tok = strtok_r(line, " []|", &save);
            for (tok = strtok_r(NULL, " []|", &save); tok; tok = strtok_r(NULL, " []|", &save)) {
                if (tok[0] != '-' || !tok[1])
                    continue;
                int f = 0;
                while (f < CLI_FLAGS && c->flags[f].name && strcmp(c->flags[f].name, tok) != 0)
                    f++;
                if (f == CLI_FLAGS || !c->flags[f].name) {
                    test_fail(__FILE__, __LINE__, "%s: usage shows %s, which it does not list",
                              name, tok);
                    continue;
                }
                shown[f] = 1;
                const char *arg = c->flags[f].arg;
                if (arg && (tok = strtok_r(NULL, " []|", &save)) != NULL && strcmp(tok, arg) != 0)
                    test_fail(__FILE__, __LINE__, "%s: usage shows %s %s, not %s", name,
                              c->flags[f].name, tok, arg);
            }
        }
        for (int f = 0; f < CLI_FLAGS && c->flags[f].name; f++)
            if (!shown[f])
                test_fail(__FILE__, __LINE__, "%s %s: in no usage form", name, c->flags[f].name);
        buf_free(&forms);
    }
}

void suite_cli(void)
{
    RUN(test_redact_command);
    RUN(test_init_and_index);
    RUN(test_init_in_vault);
    RUN(test_query);
    RUN(test_words_that_name_commands);
    RUN(test_write_and_why);
    RUN(test_ignored);
    RUN(test_help_version);
    RUN(test_help);
    RUN(test_command_table);
    RUN(test_parse);
    RUN(test_sig);
    RUN(test_capture_and_new);
    RUN(test_examples);
    RUN(test_error_paths);
    RUN(test_hook);
    RUN(test_wrap);
    RUN(test_shell_init_setup);
    RUN(test_setup);
    RUN(test_setup_codex);
    RUN(test_setup_pi);
    RUN(test_setup_opencode);
    RUN(test_setup_reader);
    RUN(test_doctor);
    RUN(test_mcp);
    RUN(test_add_stream);
    RUN(test_add_never_replaces);
    RUN(test_write_session_routes);
    RUN(test_project_shelf);
    RUN(test_write_passes_a_bad_draft);
    RUN(test_write_dry_run);
    RUN(test_digest_command);
    RUN(test_quiz_command);
    RUN(test_lookup_marks_opened);
    RUN(test_json_reads);
    RUN(test_sync_command);
    RUN(test_completion_command);
    RUN(test_list_command);
    RUN(test_edit_command);
    RUN(test_skip_command);
    RUN(test_shell_init_digest);
}
