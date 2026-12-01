#include "test.h"

#include "author.h"

#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static const char drafted[] = "Here is the entry you asked for.\n"
                              "\n"
                              "```markdown\n"
                              "---\n"
                              "id: git/Merge Branch\n"
                              "tools: [ssh, git, 'bad tool']\n"
                              "aliases: [merge two branches, 'a|b', combine branches]\n"
                              "signatures: [made:up]\n"
                              "---\n"
                              "# Merging branches\n"
                              "\n"
                              "## Goal\n"
                              "Bring main into a feature branch.\n"
                              "\n"
                              "## Commands\n"
                              "git merge --no-ff main\n"
                              "\n"
                              "## Why these flags\n"
                              "`--no-ff` keeps a merge commit.\n"
                              "\n"
                              "## Gotchas\n"
                              "- Use `git merge --abort` to back out.\n"
                              "```\n";

struct env {
    const char *home;
    struct kbset kbs;
    struct fake_model *fake;
    struct model model;
    struct author a;
};

static void env_open(struct env *e, int git)
{
    struct buf err = BUF_INIT, root = BUF_INIT;
    struct config c;
    e->home = test_home_begin();
    e->fake = test_model_begin();
    test_file("kb/index.tsv", KB_INDEX_HEADER "\n");
    buf_printf(&root, "%s/kb", e->home);
    if (git)
        CHECK_INT(kb_git_init(root.ptr, &err), 0);
    CHECK_INT(kbset_open(&e->kbs, e->home, &err), 0);

    config_defaults(&c);
    c.model = xstrdup("exec:fake");
    CHECK_INT(model_init(&e->model, &c, &err), 0);
    config_free(&c);

    memset(&e->a, 0, sizeof e->a);
    e->a.kbs = &e->kbs;
    e->a.target = &e->kbs.global;
    e->a.model = &e->model;
    e->a.today = "2026-11-06";
    buf_free(&err);
    buf_free(&root);
}

static void env_close(struct env *e)
{
    model_free(&e->model);
    kbset_free(&e->kbs);
    test_home_end();
}

static char *entry_file(const struct env *e, const char *id)
{
    struct buf p = BUF_INIT;
    buf_printf(&p, "%s/kb/%s.md", e->home, id);
    char *s = test_slurp(p.ptr);
    buf_free(&p);
    return s;
}

static int sig_run(struct env *e, const char *fine, const char *coarse, const char *tool,
                   const char *reply, struct author_result *r, struct buf *err)
{
    struct sig_context c;
    e->fake->reply = reply;
    author_context_from(fine, coarse, tool, "an example", &c);
    int rc = author_signature(&e->a, &c, r, err);
    sig_context_free(&c);
    return rc;
}

static void test_create_and_enrich(void)
{
    struct env e;
    struct author_result r;
    struct buf err = BUF_INIT;
    env_open(&e, 1);

    CHECK_INT(sig_run(&e, "git:merge:--no-ff", "git:merge", "git", drafted, &r, &err), 0);
    CHECK_INT(r.outcome, AUTHOR_CREATED);
    CHECK_STR(r.id, "git/merge-branch");
    CHECK_INT(r.committed, 1);
    CHECK(r.commit_error == NULL);
    author_result_free(&r);
    char *text = entry_file(&e, "git/merge-branch");
    CHECK_STR(text, "---\n"
                    "id: git/merge-branch\n"
                    "tools: [git, ssh]\n"
                    "aliases: [merge two branches, combine branches]\n"
                    "signatures: [git:merge, git:merge:--no-ff]\n"
                    "verified: 2026-11-06\n"
                    "scope: global\n"
                    "tags: [git, ssh]\n"
                    "---\n"
                    "## Goal\n"
                    "Bring main into a feature branch.\n"
                    "\n"
                    "## Commands\n"
                    "```sh\n"
                    "git merge --no-ff main\n"
                    "```\n"
                    "\n"
                    "## Why these flags\n"
                    "`--no-ff` keeps a merge commit.\n"
                    "\n"
                    "## Gotchas\n"
                    "- Use `git merge --abort` to back out.\n");
    free(text);
    CHECK_INT(e.kbs.global.n, 1);

    /* Already documented: no model call at all. */
    CHECK_INT(sig_run(&e, "git:merge:--no-ff", "git:merge", "git", "unused", &r, &err), 0);
    CHECK_INT(r.outcome, AUTHOR_KNOWN);
    author_result_free(&r);

    /* Below the threshold: the signature joins the entry, the prose does not change. */
    CHECK_INT(sig_run(&e, "git:merge:-q", "git:merge", "git", "NO VARIATION\n", &r, &err), 0);
    CHECK_INT(r.outcome, AUTHOR_NOTED);
    author_result_free(&r);
    CHECK_STR(e.fake->system.ptr, author_enrich_system);
    CHECK(strstr(buf_str(&e.fake->user), "New signature: git:merge:-q\n") != NULL);
    CHECK(strstr(buf_str(&e.fake->user), "The entry:\n\n---\nid: git/merge-branch\n") != NULL);

    /* A meaningful variation is appended, with secrets scrubbed. */
    CHECK_INT(sig_run(&e, "git:merge:--squash", "git:merge", "git",
                      "```\n### Squash into one commit\n\n```sh\ngit merge --squash <branch>\n"
                      "```\n\nOne commit; export "
                      "GITHUB_TOKEN=ghp_aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa first.\n```\n",
                      &r, &err),
              0);
    CHECK_INT(r.outcome, AUTHOR_ENRICHED);
    CHECK_INT(r.scrubbed, 1);
    author_result_free(&r);
    text = entry_file(&e, "git/merge-branch");
    CHECK(strstr(text, "signatures: [git:merge, git:merge:--no-ff, git:merge:-q, "
                       "git:merge:--squash]\n") != NULL);
    CHECK(strstr(text, "## Variations\n\n### Squash into one commit\n\n```sh\n"
                       "git merge --squash <branch>\n```\n\nOne commit; export "
                       "GITHUB_TOKEN=<redacted> first.\n") != NULL);
    free(text);

    CHECK_INT(
        sig_run(&e, "git:merge:--ours", "git:merge", "git", "Sure! It changes things.", &r, &err),
        -1);
    CHECK_STR(err.ptr, "the model's reply is neither NO VARIATION nor a ### variation");
    buf_reset(&err);
    CHECK_INT(sig_run(&e, "git:merge:--ours", "git:merge", "git", "### heading only\n", &r, &err),
              -1);
    author_result_free(&r);

    /* Every change above is its own commit. */
    struct buf log = BUF_INIT, p = BUF_INIT;
    buf_printf(&log, "git -C '%s/kb' log --format=%%s > '%s/log'", e.home, e.home);
    CHECK_INT(system(log.ptr), 0);
    buf_printf(&p, "%s/log", e.home);
    text = test_slurp(p.ptr);
    CHECK_STR(text, "vade: enrich git/merge-branch with git:merge:--squash\n"
                    "vade: note git:merge:-q in git/merge-branch\n"
                    "vade: add git/merge-branch\n");
    free(text);
    buf_free(&log);
    buf_free(&p);
    buf_free(&err);
    env_close(&e);
}

static void test_create_failures(void)
{
    static const struct {
        const char *tool, *fine, *reply, *err;
    } cases[] = {
        {"curl", "curl::-s", "I cannot help with that.", "the model's reply is not an entry"},
        {"curl", "curl::-s", "---\ntools: [unclosed\n---\n", "the drafted entry does not parse"},
        {"curl", "curl::-s",
         "---\nid: curl/get\ntools: [curl]\naliases: []\n---\n## Goal\nG\n## Commands\nC\n",
         "the drafted entry is invalid: section '## Why these flags' is missing"},
        {"curl", "curl::-s", "DUPLICATE git/nothing-here", "which does not exist"},
    };
    struct env e;
    env_open(&e, 0);
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct author_result r;
        struct buf err = BUF_INIT;
        char *coarse = entry_sig_coarse(cases[k].fine);
        CHECK_INT(sig_run(&e, cases[k].fine, coarse, cases[k].tool, cases[k].reply, &r, &err), -1);
        if (!strstr(err.ptr, cases[k].err))
            test_fail(__FILE__, __LINE__, "case %zu: %s", k, err.ptr);
        author_result_free(&r);
        free(coarse);
        buf_free(&err);
    }

    struct author_result r;
    struct buf err = BUF_INIT;

    /* A tool that cannot name a directory never reaches the model, so its draft is not bad. */
    e.fake->calls = 0;
    CHECK_INT(sig_run(&e, "a b", "a b", "a b", "", &r, &err), -1);
    CHECK_STR(err.ptr, "'a b' cannot name a directory; vade does not file entries for it");
    CHECK_INT(r.bad_draft, 0);
    CHECK_INT(e.fake->calls, 0);
    author_result_free(&r);
    buf_reset(&err);

    e.a.model = NULL;
    CHECK_INT(sig_run(&e, "curl::-s", "curl", "curl", "", &r, &err), -1);
    CHECK_STR(err.ptr, "no model is configured; set model in config.toml");
    author_result_free(&r);
    buf_free(&err);
    env_close(&e);
}

static void test_duplicate_and_collision(void)
{
    struct env e;
    struct author_result r;
    struct buf err = BUF_INIT;
    env_open(&e, 0);
    e.a.review_global = 1;
    CHECK_INT(sig_run(&e, "git:merge", "git:merge", "git", drafted, &r, &err), 0);
    CHECK_INT(r.committed, 0);
    author_result_free(&r);

    /* The model recognizes git switch -c as an operation the base already has. */
    CHECK_INT(sig_run(&e, "git:switch:-c", "git:switch", "git", "DUPLICATE git/merge-branch.\n", &r,
                      &err),
              0);
    CHECK_INT(r.outcome, AUTHOR_DUPLICATE);
    CHECK_STR(r.id, "git/merge-branch");
    author_result_free(&r);
    CHECK_STR(e.kbs.global.ents[0].signatures.v[1], "git:switch:-c");

    CHECK_STR(e.fake->system.ptr, author_create_system);
    CHECK(strstr(buf_str(&e.fake->user), "Existing entries for git:\n- git/merge-branch: merge "
                                         "two branches; combine branches\n") != NULL);

    /* A new operation whose slug is taken gets a numbered id. */
    CHECK_INT(sig_run(&e, "git:pull:--rebase", "git:pull", "git", drafted, &r, &err), 0);
    CHECK_STR(r.id, "git/merge-branch-2");
    author_result_free(&r);
    CHECK_INT(e.kbs.global.n, 2);

    /* The model failing is an error for the caller. */
    e.fake->fail = "HTTP 401: invalid x-api-key";
    CHECK_INT(sig_run(&e, "git:fetch", "git:fetch", "git", "", &r, &err), -1);
    CHECK_STR(err.ptr, "HTTP 401: invalid x-api-key");
    author_result_free(&r);
    buf_reset(&err);
    CHECK_INT(sig_run(&e, "git:merge:--abort", "git:merge", "git", "", &r, &err), -1);
    author_result_free(&r);
    buf_free(&err);
    env_close(&e);
}

static const char added[] = "---\n"
                            "id: make/deploy-staging\n"
                            "tools: [make]\n"
                            "aliases: [deploy staging]\n"
                            "signatures: [make]\n"
                            "scope: global\n"
                            "---\n"
                            "## Goal\nDeploy.\n"
                            "## Commands\nmake deploy-staging TOKEN=hunter2hunter2hunter2hunter2\n"
                            "## Why these flags\nNone.\n"
                            "## Gotchas\n- VPN.\n";

static void test_add(void)
{
    struct env e;
    struct author_result r;
    struct buf err = BUF_INIT;
    env_open(&e, 1);
    CHECK_INT(author_add(&e.a, added, &r, &err), 0);
    CHECK_INT(r.outcome, AUTHOR_ADDED);
    CHECK_INT(r.scrubbed, 1);
    CHECK_INT(r.committed, 1);
    author_result_free(&r);
    char *text = entry_file(&e, "make/deploy-staging");
    CHECK(strstr(text, "TOKEN=<redacted>") != NULL);
    CHECK(strstr(text, "verified: 2026-11-06\n") != NULL);
    free(text);

    CHECK_INT(author_add(&e.a, added, &r, &err), 0);
    CHECK_INT(r.outcome, AUTHOR_KNOWN);
    CHECK_INT(r.committed, 0);
    author_result_free(&r);

    CHECK_INT(author_add(&e.a, "not an entry", &r, &err), -1);
    CHECK_STR(err.ptr, "an entry starts with a --- line opening its frontmatter");
    buf_reset(&err);
    CHECK_INT(
        author_add(&e.a, "---\nid: x/y\ntools: [x]\nsignatures: [x]\n---\n## Goal\nG\n", &r, &err),
        -1);
    CHECK_STR(err.ptr, "section '## Commands' is missing");
    buf_reset(&err);

    /* A file the rebuilt index leaves out is named in the report. */
    struct buf broken = BUF_INIT;
    buf_printf(&broken, "%s/kb/bad/broken.md", e.home);
    test_file("kb/bad/broken.md", "no frontmatter\n");
    CHECK_INT(author_add(&e.a,
                         "---\nid: cargo/build\ntools: [cargo]\nsignatures: [cargo]\n---\n"
                         "## Goal\nG\n## Commands\nC\n## Why these flags\nW\n## Gotchas\n- X\n",
                         &r, &err),
              0);
    CHECK_INT(r.skipped.n, 1);
    CHECK(r.skipped.n == 1 && strstr(r.skipped.v[0], "/bad/broken.md: ") != NULL);
    FILE *said = test_tmpfile();
    struct term t;
    term_open(&t, said);
    author_report(&r, "cargo", &t, &t);
    struct buf report = BUF_INIT;
    rewind(said);
    read_all(said, 1u << 16, &report);
    fclose(said);
    CHECK(strstr(buf_str(&report), "vade: skipped ") != NULL);
    CHECK(strstr(buf_str(&report), "/bad/broken.md: ") != NULL);
    buf_free(&report);
    author_result_free(&r);
    unlink(broken.ptr);
    buf_free(&broken);

    /* A hook that refuses the commit: the entry is still written. */
    test_file("kb/.git/hooks/pre-commit", "#!/bin/sh\necho refused >&2\nexit 1\n");
    struct buf hook = BUF_INIT;
    buf_printf(&hook, "%s/kb/.git/hooks/pre-commit", e.home);
    chmod(hook.ptr, 0755);
    CHECK_INT(author_add(&e.a,
                         "---\nid: ninja/build\ntools: [ninja]\nsignatures: [ninja]\n---\n"
                         "## Goal\nG\n## Commands\nC\n## Why these flags\nW\n## Gotchas\n- X\n",
                         &r, &err),
              0);
    CHECK_INT(r.committed, 0);
    CHECK(r.commit_error && strstr(r.commit_error, "refused"));
    author_result_free(&r);
    buf_free(&hook);

    /* Aliases: a new one is written, a known one is left alone. */
    CHECK_INT(author_alias(&e.a, &e.kbs.global, "ninja/build", "build it", &r, &err), 0);
    CHECK(r.path != NULL);
    author_result_free(&r);
    CHECK_INT(author_alias(&e.a, &e.kbs.global, "ninja/build", "build it", &r, &err), 0);
    CHECK(r.path == NULL);
    author_result_free(&r);
    CHECK_INT(author_alias(&e.a, &e.kbs.global, "ninja/build", "a|b", &r, &err), -1);
    CHECK_STR(err.ptr, "'a|b' cannot be an alias");
    author_result_free(&r);
    buf_reset(&err);
    CHECK_INT(author_alias(&e.a, &e.kbs.global, "make/gone", "x", &r, &err), -1);
    author_result_free(&r);
    text = entry_file(&e, "ninja/build");
    CHECK(strstr(text, "aliases: [build it]\n") != NULL);
    free(text);
    buf_free(&err);
    env_close(&e);
}

static const char edit_merge[] = "---\n"
                                 "id: git/merge-branch\n"
                                 "tools: [git]\n"
                                 "aliases: [merge two branches]\n"
                                 "signatures: [git:merge, git:merge:--no-ff]\n"
                                 "verified: 2026-01-01\n"
                                 "scope: global\n"
                                 "---\n"
                                 "## Goal\nBring main in.\n\n"
                                 "## Commands\ngit merge --no-ff main\n\n"
                                 "## Why these flags\n`--no-ff` keeps a merge commit.\n\n"
                                 "## Gotchas\n- Conflicts.\n";

/* before with one piece of it replaced. */
static char *edited(const char *before, const char *from, const char *to)
{
    struct buf b = BUF_INIT;
    buf_replace(before, from, to, &b);
    return buf_detach(&b);
}

static void test_edit(void)
{
    static const struct {
        const char *from, *to; /* NULL from replaces the whole text */
        const char *want;
        int bad_draft;
    } refused[] = {
        {"id: git/merge-branch", "id: git/merge-two",
         "the id must stay git/merge-branch; an edit never renames an entry", 1},
        {"## Gotchas\n- Conflicts.\n", "", "section '## Gotchas' is missing", 1},
        {"- Conflicts.\n", "Conflicts.\nAbort.\n",
         "section '## Gotchas' is not a bullet list; start each gotcha with '- '", 1},
        {NULL, "nope", "an entry starts with a --- line opening its frontmatter", 1},
        {"git:merge:--no-ff]", "git:rebase]",
         "signature 'git:rebase' already belongs to git/rebase-onto", 1},
        {"[merge two branches]", "[a|b]", "alias 'a|b' may not contain '|', tabs or newlines", 1},
        {"git:merge:--no-ff]", "git:merge:--no-ff, git:merge:-ff]",
         "signature 'git:merge:-ff' matches no command; git merge -ff signs as git:merge:-f", 1},
        {"- Conflicts.\n", "- Conflicts.\n\n## See also\n- git/missing\n",
         "See also links to git/missing, which is not an entry in the global base", 1},
    };
    struct env e;
    struct author_result r;
    struct buf err = BUF_INIT, log = BUF_INIT, kb = BUF_INIT;
    int status = 0;
    env_open(&e, 1);
    CHECK_INT(author_add(&e.a, edit_merge, &r, &err), 0);
    author_result_free(&r);
    CHECK_INT(author_add(&e.a,
                         "---\nid: git/rebase-onto\ntools: [git]\nsignatures: [git:rebase]\n---\n"
                         "## Goal\nG\n## Commands\nC\n## Why these flags\nW\n## Gotchas\n- X\n",
                         &r, &err),
              0);
    author_result_free(&r);
    char *before = entry_file(&e, "git/merge-branch");

    for (size_t k = 0; k < ARRAY_LEN(refused); k++) {
        char *text = refused[k].from ? edited(before, refused[k].from, refused[k].to)
                                     : xstrdup(refused[k].to);
        buf_reset(&err);
        CHECK_INT(author_edit(&e.a, &e.kbs.global, "git/merge-branch", before, text, &r, &err), -1);
        CHECK_STR(err.ptr, refused[k].want);
        CHECK_INT(r.bad_draft, refused[k].bad_draft);
        author_result_free(&r);
        free(text);
    }
    char *now = entry_file(&e, "git/merge-branch");
    CHECK_STR(now, before);
    free(now);

    /* An entry that changed since the edit began is left as the other writer made it. */
    char *text = edited(before, "Conflicts.", "Conflicts, and how to back out.");
    buf_reset(&err);
    CHECK_INT(author_edit(&e.a, &e.kbs.global, "git/merge-branch", "older text", text, &r, &err),
              -1);
    CHECK_STR(err.ptr,
              "git/merge-branch changed while it was being edited, so it is left as it is");
    CHECK_INT(r.bad_draft, 0);
    author_result_free(&r);
    free(text);

    /* A good edit is scrubbed, verified today, indexed and committed. */
    text = edited(before, "Conflicts.", "Conflicts. TOKEN=hunter2hunter2hunter2hunter2 helps.");
    buf_reset(&err);
    CHECK_INT(author_edit(&e.a, &e.kbs.global, "git/merge-branch", before, text, &r, &err), 0);
    CHECK_INT(r.outcome, AUTHOR_EDITED);
    CHECK_STR(r.id, "git/merge-branch");
    CHECK_INT(r.scrubbed, 1);
    CHECK_INT(r.committed, 1);
    author_result_free(&r);
    free(text);
    now = entry_file(&e, "git/merge-branch");
    CHECK(strstr(now, "verified: 2026-11-06\n") != NULL);
    CHECK(strstr(now, "TOKEN=<redacted> helps.") != NULL);
    buf_printf(&kb, "%s/kb", e.home);
    CHECK_INT(kb_git_run(kb.ptr, (const char *const[]){"log", "-1", "--format=%s", NULL}, 0, &log,
                         &status, &err),
              0);
    CHECK_STR(log.ptr, "vade: edit git/merge-branch\n");

    /* With review on, the edit is written and left uncommitted. */
    e.a.review_global = 1;
    text = edited(now, "helps.", "helps here.");
    CHECK_INT(author_edit(&e.a, &e.kbs.global, "git/merge-branch", now, text, &r, &err), 0);
    CHECK_INT(r.committed, 0);
    author_result_free(&r);
    free(text);
    free(now);
    free(before);

    /* A signature the entry already lists stays, even one no command signs as. */
    static const char odd[] = "---\nid: make/deploy\ntools: [make]\nsignatures: [make:deploy]\n"
                              "---\n## Goal\nG\n## Commands\nmake deploy\n"
                              "## Why these flags\nW\n## Gotchas\n- X\n";
    test_file("kb/make/deploy.md", odd);
    text = edited(odd, "X\n", "X, and Y.\n");
    CHECK_INT(author_edit(&e.a, &e.kbs.global, "make/deploy", odd, text, &r, &err), 0);
    author_result_free(&r);
    free(text);
    buf_free(&err);
    buf_free(&log);
    buf_free(&kb);
    env_close(&e);
}

static void test_prompts(void)
{
    struct sig_context c;
    struct view v;
    struct buf user = BUF_INIT;
    memset(&v, 0, sizeof v);
    memset(&c, 0, sizeof c);
    c.fine = xstrdup("git:merge:--no-ff");
    c.coarse = xstrdup("git:merge");
    c.tool = xstrdup("git");
    c.count = 12;
    c.failed = 1;
    sig_context_add_use(&c.examples, &c.nexamples, &c.capexamples, "git merge --no-ff main", 12);
    sig_context_add_use(&c.siblings, &c.nsiblings, &c.capsiblings, "git:merge:--no-ff", 12);
    sig_context_add_use(&c.siblings, &c.nsiblings, &c.capsiblings, "git:merge:--squash", 3);
    strlist_push(&c.before, "git switch feature");
    strlist_push(&c.after, "git push");
    strlist_push(&c.dirs, "app");
    strlist_push(&c.dirs, "api");
    author_create_prompt(&c, &v, &user);
    CHECK_STR(user.ptr, "Signature: git:merge:--no-ff\n"
                        "Primary tool: git\n"
                        "Seen 12 times, 1 in commands that failed.\n"
                        "\n"
                        "Invocations, most frequent first:\n"
                        "- (12x) git merge --no-ff main\n"
                        "\n"
                        "Other flag combinations of git:merge:\n"
                        "- (3x) git:merge:--squash\n"
                        "\n"
                        "Commands run just before:\n"
                        "- git switch feature\n"
                        "\n"
                        "Commands run just after:\n"
                        "- git push\n"
                        "\n"
                        "Working directories: app, api\n"
                        "\n"
                        "Existing entries for git:\n"
                        "(none)\n");
    sig_context_free(&c);

    buf_reset(&user);
    author_context_from("ls::-la", "ls", "ls", "ls -la /x", &c);
    author_enrich_prompt(&c, "ENTRY\n", &user);
    CHECK_STR(user.ptr, "New signature: ls::-la\n"
                        "Not in the log yet: the user pasted this command to ask about it.\n"
                        "\n"
                        "Invocations:\n"
                        "- ls -la /x\n"
                        "\n"
                        "The entry:\n"
                        "\n"
                        "ENTRY\n");
    sig_context_free(&c);
    buf_free(&user);

    static const char *const names[] = {"known",     "created", "enriched", "noted",
                                        "duplicate", "added",   "aliased"};
    for (int k = AUTHOR_KNOWN; k <= AUTHOR_ALIASED; k++)
        CHECK_STR(author_outcome_name((enum author_outcome)k), names[k]);
}

/* The intake ---------------------------------------------------------------- */

#define FOUR_SECTIONS(goal, command)                                                               \
    "## Goal\n" goal "\n## Commands\n" command "\n## Why these flags\nWhy " goal "\n"              \
    "## Gotchas\n- Gotcha " goal "\n"

static const char tar_entry[] = "---\nid: tar/create-archive\ntools: [tar]\naliases: [make a tgz]\n"
                                "signatures: [\"tar::-c,-f,-z\"]\n---\n" FOUR_SECTIONS(
                                    "Hand corrected.", "tar -czf <out> <dir>");

static void test_intake_decisions(void)
{
    static const struct {
        const char *name;
        const char *draft;
        int rc;
        enum author_outcome outcome;
        const char *id;
        const char *file_has; /* in the entry file for id */
        const char *err;
    } cases[] = {
        {"the same draft changes nothing", tar_entry, 0, AUTHOR_KNOWN, "tar/create-archive",
         "Hand corrected.", NULL},
        {"a rewrite under the same signature cannot replace the entry",
         "---\nid: tar/create-archive\ntools: [tar]\nsignatures: [\"tar::-c,-f,-z\"]\n---\n"
         "" FOUR_SECTIONS("Rewritten.", "tar"),
         0, AUTHOR_KNOWN, "tar/create-archive", "Hand corrected.", NULL},
        {"another id for a listed signature does not fragment",
         "---\nid: tar/make-tgz\ntools: [tar]\nsignatures: [\"tar::-c,-f,-z\"]\n---\n"
         "" FOUR_SECTIONS("Other.", "tar"),
         0, AUTHOR_KNOWN, "tar/create-archive", "Hand corrected.", NULL},
        {"sharing a program is no reason to join",
         "---\nid: tar/create-gzip-verbose\ntools: [tar, gzip]\naliases: [verbose tgz]\n"
         "signatures: [\"tar::-c,-f,-v,-z\"]\n---\n" FOUR_SECTIONS("Show files.", "tar -cvzf a b"),
         0, AUTHOR_ADDED, "tar/create-gzip-verbose", "Show files.", NULL},
        {"a draft that names an entry joins it, titled by its goal and keeping its commands",
         "---\nid: tar/create-gzip-verbose\ntools: [tar]\nextends: tar/create-archive\n"
         "signatures: [\"tar::-c,-f,-v,-z\"]\n---\n" FOUR_SECTIONS("Show files.", "tar -cvzf a b"),
         0, AUTHOR_ENRICHED, "tar/create-archive",
         "## Variations\n\n### Show files\n\n```sh\ntar -cvzf a b\n```\n\nWhy Show files.\n\n"
         "- Gotcha Show files.\n",
         NULL},
        {"the rest of the goal follows the commands",
         "---\nid: tar/other\ntools: [tar]\nextends: tar/create-archive\n"
         "signatures: [\"tar::-f,-t\"]\n---\n" FOUR_SECTIONS("List it. Nothing is unpacked.",
                                                             "```sh\n# read only\ntar -tf a\n```"),
         0, AUTHOR_ENRICHED, "tar/create-archive",
         "### List it\n\n```sh\n# read only\ntar -tf a\n```\n\nNothing is unpacked.\n\nWhy ", NULL},
        {"a variation keeps the draft's reasons and gotchas",
         "---\nid: tar/other\ntools: [tar]\nextends: tar/create-archive\n"
         "signatures: [\"tar::-t\"]\n---\n" FOUR_SECTIONS("List.", "tar -t"),
         0, AUTHOR_ENRICHED, "tar/create-archive", "Why List.\n\n- Gotcha List.", NULL},
        {"a reason that says None stays out of the variation",
         "---\nid: tar/other\ntools: [tar]\nextends: tar/create-archive\n"
         "signatures: [\"tar::-t\"]\n---\n## Goal\nList.\n## Commands\ntar -t\n"
         "## Why these flags\nNone.\n## Gotchas\n- Gotcha List.\n",
         0, AUTHOR_ENRICHED, "tar/create-archive", "```sh\ntar -t\n```\n\n- Gotcha List.\n", NULL},
        {"naming an entry changes nothing when every signature is listed",
         "---\nid: tar/other\ntools: [tar]\nextends: tar/create-archive\n"
         "signatures: [\"tar::-c,-f,-z\"]\n---\n" FOUR_SECTIONS("Again.", "tar -czf a b"),
         0, AUTHOR_KNOWN, "tar/create-archive", "Hand corrected.", NULL},
        {"a draft can only join an entry in its base",
         "---\nid: tar/other\ntools: [tar]\nextends: tar/missing\n"
         "signatures: [\"tar::-t\"]\n---\n" FOUR_SECTIONS("List.", "tar -t"),
         -1, AUTHOR_KNOWN, NULL, NULL,
         "tar/other extends 'tar/missing', which is not an entry in the global base"},
        {"a draft whose commands run none of its signatures' programs cannot join",
         "---\nid: tar/other\ntools: [tar]\nextends: tar/create-archive\n"
         "signatures: [\"gzip::-d\"]\n---\n" FOUR_SECTIONS("List.", "tar -t"),
         -1, AUTHOR_KNOWN, NULL, NULL,
         "tar/other extends tar/create-archive, but none of its commands runs a program its "
         "signatures name"},
        {"an id in use with another coarse signature gets a number",
         "---\nid: tar/create-archive\ntools: [tar]\nsignatures: [gzip]\n---\n"
         "" FOUR_SECTIONS("Sub.", "tar other"),
         0, AUTHOR_ADDED, "tar/create-archive-2", "Sub.", NULL},
        {"See also links each entry it names",
         "---\nid: jq/pick\ntools: [jq]\nsignatures: [jq]\n---\n" FOUR_SECTIONS(
             "Pick.", "jq .a") "## See also\n- [[tar/create-archive]]\n",
         0, AUTHOR_ADDED, "jq/pick",
         "## See also\n- [tar/create-archive](../tar/create-archive.md)\n", NULL},
        {"a See also link must lead to an entry in its base",
         "---\nid: jq/pick\ntools: [jq]\nsignatures: [jq]\n---\n" FOUR_SECTIONS(
             "Pick.", "jq .a") "## See also\n- tar/missing\n",
         -1, AUTHOR_KNOWN, NULL, NULL,
         "See also links to tar/missing, which is not an entry in the global base"},
        {"nothing shared makes a new entry",
         "---\nid: jq/pick\ntools: [jq]\nsignatures: [jq]\n---\n" FOUR_SECTIONS("Pick.", "jq .a"),
         0, AUTHOR_ADDED, "jq/pick", "scope: global", NULL},
        {"no body adds the signature and no prose",
         "---\nid: tar/create-archive\nsignatures: [\"tar::-c,-f,-v,-z\"]\n---\n", 0, AUTHOR_NOTED,
         "tar/create-archive", "tar::-c,-f,-v,-z", NULL},
        {"no body with listed signatures changes nothing",
         "---\nid: tar/create-archive\nsignatures: [\"tar::-c,-f,-z\"]\n---\n", 0, AUTHOR_KNOWN,
         "tar/create-archive", "Hand corrected.", NULL},
        {"no body needs an existing id", "---\nid: tar/missing\nsignatures: [tar]\n---\n", -1,
         AUTHOR_KNOWN, NULL, NULL, "'tar/missing' names no existing entry"},
        {"no body needs signatures", "---\nid: tar/create-archive\n---\n", -1, AUTHOR_KNOWN, NULL,
         NULL, "tar/create-archive adds no signatures"},
        {"no body needs well-formed signatures",
         "---\nid: tar/create-archive\nsignatures: [\"not a sig\"]\n---\n", -1, AUTHOR_KNOWN, NULL,
         NULL, "signature 'not a sig' is malformed"},
        {"a draft that only explains its flags is declined",
         "---\nid: jq/raw\ntools: [jq]\nsignatures: [jq::-r]\n---\n## Goal\nRaw.\n"
         "## Commands\njq -r .a\n## Why these flags\n`-r` prints strings bare.\n"
         "## Gotchas\nNone.\n",
         -1, AUTHOR_KNOWN, NULL, NULL, "section '## Gotchas' names no gotcha"},
        {"gotchas a renderer would run together are declined",
         "---\nid: jq/raw\ntools: [jq]\nsignatures: [jq::-r]\n---\n## Goal\nRaw.\n"
         "## Commands\njq -r .a\n## Why these flags\nNone.\n"
         "## Gotchas\nA null prints bare.\nSo does false.\n",
         -1, AUTHOR_KNOWN, NULL, NULL, "section '## Gotchas' is not a bullet list"},
        {"a title line before the first section is dropped",
         "---\nid: jq/titled\ntools: [jq]\nsignatures: [jq]\n---\n# Title\n"
         "" FOUR_SECTIONS("Titled.", "jq .a"),
         0, AUTHOR_ADDED, "jq/titled", "Titled.", NULL},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct env e;
        struct author_result r;
        struct buf err = BUF_INIT;
        env_open(&e, 1);
        CHECK_INT(author_add(&e.a, tar_entry, &r, &err), 0);
        CHECK_INT(r.outcome, AUTHOR_ADDED);
        author_result_free(&r);

        int rc = author_add(&e.a, cases[k].draft, &r, &err);
        if (rc != cases[k].rc)
            test_fail(__FILE__, __LINE__, "%s: rc %d: %s", cases[k].name, rc, buf_str(&err));
        if (rc == 0) {
            if (r.outcome != cases[k].outcome)
                test_fail(__FILE__, __LINE__, "%s: outcome %s", cases[k].name,
                          author_outcome_name(r.outcome));
            CHECK_STR(r.id, cases[k].id);
            CHECK(r.path != NULL);
            char *text = entry_file(&e, cases[k].id);
            if (!text || !strstr(text, cases[k].file_has))
                test_fail(__FILE__, __LINE__, "%s: file:\n%s", cases[k].name, text ? text : "");
            free(text);
        } else {
            CHECK(r.bad_draft);
            if (!strstr(buf_str(&err), cases[k].err))
                test_fail(__FILE__, __LINE__, "%s: err: %s", cases[k].name, buf_str(&err));
        }
        author_result_free(&r);

        /* No draft ever replaces what the entry already says. */
        char *kept = entry_file(&e, "tar/create-archive");
        CHECK(kept && strstr(kept, "Hand corrected.") != NULL);
        free(kept);
        buf_free(&err);
        env_close(&e);
    }
}

static void test_intake_fold_details(void)
{
    struct env e;
    struct author_result r;
    struct buf err = BUF_INIT;
    env_open(&e, 1);
    CHECK_INT(author_add(&e.a, tar_entry, &r, &err), 0);
    author_result_free(&r);
    CHECK_INT(author_add(&e.a,
                         "---\nid: tar/other\ntools: [tar, gzip, 'no good']\n"
                         "aliases: [verbose tgz, make a tgz]\nsignatures: [\"tar::-v\"]\n---\n"
                         "" FOUR_SECTIONS("Show.", "tar -v"),
                         &r, &err),
              -1);
    CHECK(r.bad_draft);
    author_result_free(&r);
    buf_reset(&err);

    /* Only the signatures of programs the commands run move, with those programs; aliases stay. */
    static const char extends[] =
        "---\nid: tar/other\ntools: [tar, gzip, strings]\nextends: tar/create-archive\n"
        "aliases: [verbose tgz, make a tgz]\n"
        "signatures: [\"tar::-v\", \"tar::-c,-f,-z\", \"gzip::-d\", \"strings::-a\"]\n---\n"
        "## Goal\nShow.\n## Commands\n```sh\ncd <dir>\ntar -v \\\n  -f x\ngzip -d x\n```\n"
        "## Why these flags\nWhy Show.\n## Gotchas\n- Gotcha Show.\n"
        "## Variations\n### tar -vv\nMore.\n";
    CHECK_INT(author_add(&e.a, extends, &r, &err), 0);
    CHECK_INT(r.outcome, AUTHOR_ENRICHED);
    CHECK_INT(r.committed, 1);
    author_result_free(&r);
    char *text = entry_file(&e, "tar/create-archive");
    CHECK(strstr(text, "tools: [tar, gzip]\n") != NULL);
    CHECK(strstr(text, "aliases: [make a tgz]\n") != NULL);
    CHECK(strstr(text, "signatures: [\"tar::-c,-f,-z\", tar::-v, gzip::-d]\n") != NULL);
    CHECK(strstr(text, "### Show\n\n```sh\ncd <dir>\ntar -v \\\n  -f x\ngzip -d x\n```\n\n"
                       "Why Show.\n\n- Gotcha Show.\n\n### More\n\n```sh\ntar -vv\n```\n") != NULL);

    /* What reads the entry finds the variation's commands under its title. */
    struct entry stored;
    struct strlist commands = STRLIST_INIT, texts = STRLIST_INIT;
    CHECK_INT(entry_parse(text, &stored, &err), 0);
    entry_variations(stored.body, &commands, &texts);
    CHECK_INT(commands.n, 2);
    CHECK_STR(commands.v[0], "cd <dir>\ntar -v \\\n  -f x\ngzip -d x");
    CHECK_STR(texts.v[0], "Show. Why Show. Gotcha Show.");
    CHECK_STR(commands.v[1], "tar -vv");
    entry_free(&stored);
    strlist_free(&commands);
    strlist_free(&texts);
    free(text);

    /* A draft's signature already on the entry does not repeat it, and a new entry drops it too. */
    CHECK_INT(author_add(&e.a,
                         "---\nid: tar/sub\ntools: [tar]\nsignatures: [\"tar::-v\", gzip]\n"
                         "---\n" FOUR_SECTIONS("Sub.", "tar sub"),
                         &r, &err),
              0);
    CHECK_INT(r.outcome, AUTHOR_ADDED);
    author_result_free(&r);
    text = entry_file(&e, "tar/sub");
    CHECK(strstr(text, "signatures: [gzip]\n") != NULL);
    free(text);
    buf_free(&err);
    env_close(&e);
}

/* A second writer changes the base while the first holds a stale copy of it. */
static void test_intake_sees_other_writers(void)
{
    struct env e;
    struct author_result r;
    struct kbset other;
    struct buf err = BUF_INIT;
    env_open(&e, 1);
    CHECK_INT(kbset_open(&other, e.home, &err), 0);
    struct author second = e.a;
    second.kbs = &other;
    second.target = &other.global;
    CHECK_INT(author_add(&second, tar_entry, &r, &err), 0);
    author_result_free(&r);
    CHECK_INT(e.kbs.global.n, 0);

    /* The model drafts for a signature the stale copy has never seen. */
    CHECK_INT(sig_run(&e, "tar::-c,-f,-z", "tar", "tar", drafted, &r, &err), 0);
    CHECK_INT(r.outcome, AUTHOR_KNOWN);
    CHECK_STR(r.id, "tar/create-archive");
    author_result_free(&r);
    CHECK_INT(e.kbs.global.n, 1);

    /* A draft from the stale copy names an entry only the base on disk holds, and joins it. */
    kbset_free(&other);
    CHECK_INT(kbset_open(&other, e.home, &err), 0);
    struct kbset stale;
    CHECK_INT(kbset_open(&stale, e.home, &err), 0);
    second.kbs = &stale;
    second.target = &stale.global;
    CHECK_INT(author_add(&e.a,
                         "---\nid: jq/pick\ntools: [jq]\nsignatures: [\"jq::-r\"]\n---\n"
                         "" FOUR_SECTIONS("Pick.", "jq -r .a"),
                         &r, &err),
              0);
    author_result_free(&r);
    CHECK_INT(stale.global.n, 1);
    CHECK_INT(author_add(&second,
                         "---\nid: jq/compact\ntools: [jq]\nextends: jq/pick\n"
                         "signatures: [\"jq::-c\"]\n---\n" FOUR_SECTIONS("Compact.", "jq -c .a"),
                         &r, &err),
              0);
    CHECK_INT(r.outcome, AUTHOR_ENRICHED);
    CHECK_STR(r.id, "jq/pick");
    author_result_free(&r);

    /* A model's enrichment lost the race to the same signature: nothing repeats. */
    kbset_free(&stale);
    CHECK_INT(kbset_open(&stale, e.home, &err), 0);
    second.kbs = &stale;
    second.target = &stale.global;
    second.model = &e.model;
    struct sig_context c;
    e.fake->reply = "### jq -S .a\nSorts keys.\n";
    author_context_from("jq::-S", "jq", "jq", "jq -S .a", &c);
    CHECK_INT(author_signature(&second, &c, &r, &err), 0);
    CHECK_INT(r.outcome, AUTHOR_ENRICHED);
    author_result_free(&r);
    CHECK_INT(author_signature(&e.a, &c, &r, &err), 0);
    CHECK_INT(r.outcome, AUTHOR_KNOWN);
    author_result_free(&r);
    sig_context_free(&c);

    kbset_free(&stale);
    kbset_free(&other);
    buf_free(&err);
    env_close(&e);
}

static void test_intake_routes(void)
{
    static const struct {
        const char *scope_line;
        int route;
        const char *where;
        const char *scope;
    } cases[] = {
        {"scope: global\n", 1, "kb/", "scope: global"},
        {"scope: project\n", 1, "app/.vade/kb/", "scope: app"},
        {"", 1, "app/.vade/kb/", "scope: app"},
        {"scope: project\n", 0, "kb/", "scope: global"},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct env e;
        struct author_result r;
        struct buf err = BUF_INIT, text = BUF_INIT, cwd = BUF_INIT, path = BUF_INIT;
        env_open(&e, 1);
        test_file("app/.vade/kb/index.tsv", KB_INDEX_HEADER "\n");
        kbset_free(&e.kbs);
        buf_printf(&cwd, "%s/app", e.home);
        CHECK_INT(kbset_open(&e.kbs, cwd.ptr, &err), 0);
        e.a.target = &e.kbs.global;
        e.a.route = cases[k].route;
        e.a.review_project = 1;
        buf_printf(&text,
                   "---\nid: jq/pick\ntools: [jq]\nsignatures: [jq]\n%s---\n"
                   "" FOUR_SECTIONS("Pick.", "jq .a"),
                   cases[k].scope_line);
        CHECK_INT(author_add(&e.a, text.ptr, &r, &err), 0);
        CHECK_INT(r.outcome, AUTHOR_ADDED);
        author_result_free(&r);
        buf_printf(&path, "%s/%sjq/pick.md", e.home, cases[k].where);
        char *file = test_slurp(path.ptr);
        CHECK(file && strstr(file, cases[k].scope) != NULL);
        free(file);

        buf_free(&err);
        buf_free(&text);
        buf_free(&cwd);
        buf_free(&path);
        env_close(&e);
    }
}

static void test_intake_project_stays_out_of_global(void)
{
    struct env e;
    struct author_result r;
    struct buf err = BUF_INIT, cwd = BUF_INIT;
    env_open(&e, 1);
    CHECK_INT(author_add(&e.a, tar_entry, &r, &err), 0);
    author_result_free(&r);
    test_file("app/.vade/kb/index.tsv", KB_INDEX_HEADER "\n");
    kbset_free(&e.kbs);
    buf_printf(&cwd, "%s/app", e.home);
    CHECK_INT(kbset_open(&e.kbs, cwd.ptr, &err), 0);
    e.a.target = &e.kbs.global;
    e.a.route = 1;
    e.a.review_project = 1;

    /* A project draft shares a coarse signature with a global entry, and files on its own. */
    CHECK_INT(author_add(&e.a,
                         "---\nid: tar/release-bundle\ntools: [tar]\nscope: project\n"
                         "signatures: [\"tar::-c,-f\"]\n---\n" FOUR_SECTIONS("Bundle.", "tar -cf"),
                         &r, &err),
              0);
    CHECK_INT(r.outcome, AUTHOR_ADDED);
    CHECK_INT(r.committed, 0);
    author_result_free(&r);
    char *global = entry_file(&e, "tar/create-archive");
    CHECK(strstr(global, "Bundle.") == NULL);
    free(global);

    /* A body-less draft finds its entry in whichever base holds it. */
    CHECK_INT(author_add(&e.a,
                         "---\nid: tar/create-archive\nsignatures: [\"tar::-c,-f,-j\"]\n---\n", &r,
                         &err),
              0);
    CHECK_INT(r.outcome, AUTHOR_NOTED);
    author_result_free(&r);
    global = entry_file(&e, "tar/create-archive");
    CHECK(strstr(global, "tar::-c,-f,-j") != NULL);
    free(global);

    /* A draft with no scope that names a global entry joins it there. */
    CHECK_INT(author_add(&e.a,
                         "---\nid: tar/list-archive\ntools: [tar]\nextends: tar/create-archive\n"
                         "signatures: [\"tar::-f,-t\"]\n---\n" FOUR_SECTIONS("List.", "tar -tf a"),
                         &r, &err),
              0);
    CHECK_INT(r.outcome, AUTHOR_ENRICHED);
    author_result_free(&r);
    global = entry_file(&e, "tar/create-archive");
    CHECK(strstr(global, "### List\n") != NULL);
    free(global);

    /* The same variation again brings only its signature. */
    CHECK_INT(
        author_add(&e.a,
                   "---\nid: tar/list-verbose\ntools: [tar]\nextends: tar/create-archive\n"
                   "signatures: [\"tar::-f,-t,-v\"]\n---\n" FOUR_SECTIONS("List.", "tar -tvf a"),
                   &r, &err),
        0);
    CHECK_INT(r.outcome, AUTHOR_NOTED);
    author_result_free(&r);
    global = entry_file(&e, "tar/create-archive");
    CHECK(strstr(global, "tar::-f,-t,-v") != NULL);
    CHECK(strstr(strstr(global, "### List\n") + 1, "### List\n") == NULL);
    free(global);

    /* One whose scope keeps it in the project becomes a new entry there, naming nothing. */
    CHECK_INT(author_add(&e.a,
                         "---\nid: tar/unpack-release\ntools: [tar]\nscope: project\n"
                         "extends: tar/create-archive\nsignatures: [\"tar::-f,-x\"]\n---\n"
                         "" FOUR_SECTIONS("Unpack.", "tar -xf a"),
                         &r, &err),
              0);
    CHECK_INT(r.outcome, AUTHOR_ADDED);
    author_result_free(&r);
    struct buf path = BUF_INIT;
    buf_printf(&path, "%s/app/.vade/kb/tar/unpack-release.md", e.home);
    char *unpack = test_slurp(path.ptr);
    CHECK(unpack && strstr(unpack, "Unpack.") && !strstr(unpack, "extends:"));
    free(unpack);
    buf_free(&path);
    global = entry_file(&e, "tar/create-archive");
    CHECK(strstr(global, "Unpack.") == NULL);
    free(global);

    /* The model is told it may choose, and its choice routes the same way. */
    CHECK_INT(sig_run(&e, "rsync::-a", "rsync", "rsync",
                      "---\nid: rsync/mirror\ntools: [rsync]\nscope: global\n---\n"
                      "" FOUR_SECTIONS("Mirror.", "rsync -a"),
                      &r, &err),
              0);
    CHECK_INT(r.outcome, AUTHOR_CREATED);
    author_result_free(&r);
    char *mirror = entry_file(&e, "rsync/mirror");
    CHECK(mirror != NULL);
    free(mirror);
    CHECK(strstr(buf_str(&e.fake->user), "its own handbook") != NULL);

    buf_free(&err);
    buf_free(&cwd);
    env_close(&e);
}

/* Nothing gets written when the base or the lock cannot be reached. */
static void test_intake_write_failures(void)
{
    struct env e;
    struct author_result r;
    struct buf err = BUF_INIT;
    env_open(&e, 0);
    CHECK_INT(author_add(&e.a, tar_entry, &r, &err), 0);
    author_result_free(&r);
    const char *drafts[] = {
        "---\nid: jq/pick\ntools: [jq]\nsignatures: [jq]\n---\n" FOUR_SECTIONS("Pick.", "jq .a"),
        "---\nid: tar/create-archive\nsignatures: [\"tar::-v\"]\n---\n",
    };

    /* An index that does not parse. */
    test_file("kb/index.tsv", KB_INDEX_HEADER "\nonly one column\n");
    for (size_t k = 0; k < ARRAY_LEN(drafts); k++) {
        buf_reset(&err);
        CHECK_INT(author_add(&e.a, drafts[k], &r, &err), -1);
        CHECK_INT(r.bad_draft, 0);
        author_result_free(&r);
    }
    buf_reset(&err);
    CHECK_INT(author_alias(&e.a, &e.kbs.global, "tar/create-archive", "new", &r, &err), -1);
    author_result_free(&r);
    struct buf index = BUF_INIT;
    kb_index_text(&e.kbs.global, &index);
    test_file("kb/index.tsv", index.ptr);
    buf_free(&index);

    /* A lock that cannot be taken. */
    char *home = xstrdup(e.home);
    setenv("VADE_HOME", "/dev/null/vade", 1);
    for (size_t k = 0; k < ARRAY_LEN(drafts); k++) {
        buf_reset(&err);
        CHECK_INT(author_add(&e.a, drafts[k], &r, &err), -1);
        CHECK(strstr(err.ptr, "home directory") != NULL);
        author_result_free(&r);
    }
    buf_reset(&err);
    CHECK_INT(sig_run(&e, "tar::-t", "tar", "tar", "NO VARIATION", &r, &err), -1);
    CHECK_INT(r.bad_draft, 0);
    author_result_free(&r);
    buf_reset(&err);
    CHECK_INT(author_alias(&e.a, &e.kbs.global, "tar/create-archive", "new", &r, &err), -1);
    author_result_free(&r);
    setenv("VADE_HOME", home, 1);
    free(home);

    /* An entry that is gone: an alias reports it. */
    buf_reset(&err);
    CHECK_INT(author_alias(&e.a, &e.kbs.global, "tar/nothing", "new", &r, &err), -1);
    author_result_free(&r);
    buf_free(&err);
    env_close(&e);
}

/* The adapters over many signatures ------------------------------------------ */

static void log_command(sqlite3 *db, long long ts, const char *cmd)
{
    struct analysis an;
    struct buf err = BUF_INIT;
    analyze(cmd, &an);
    struct log_row row = {ts, "test", "s1", "/tmp", an.redacted, 1, 0};
    CHECK_INT(logdb_insert(db, &row, &an, &err), 0);
    analysis_free(&an);
    buf_free(&err);
}

struct memlog {
    FILE *f;
    struct term t;
    char *text;
    size_t n;
};

static void memlog_open(struct memlog *m)
{
    m->text = NULL;
    m->n = 0;
    m->f = open_memstream(&m->text, &m->n);
    term_open(&m->t, m->f);
}

static const char *memlog_read(struct memlog *m)
{
    fflush(m->f);
    return m->text ? m->text : "";
}

static void memlog_close(struct memlog *m)
{
    fclose(m->f);
    free(m->text);
}

/* A reply for every tool but jq, which gets one that is no entry and holds a token. */
static const char *answer_but_jq(const struct fake_model *f)
{
    return strstr(buf_str(&f->user), "Primary tool: jq")
               ? "nope ghp_abcdefghijklmnopqrstuvwxyz0123456789"
               : f->reply;
}

/* The reply for each call in turn: script's g is an entry, anything else is NONE. */
static const char *answer_script(const struct fake_model *f)
{
    size_t n = f->calls - 1;
    return n < strlen(f->script) && f->script[n] == 'g' ? f->reply : "NONE\n";
}

static void test_write_walks_past_bad_drafts(void)
{
    struct env e;
    struct memlog out, err;
    struct strlist sigs = STRLIST_INIT;
    struct buf b = BUF_INIT;
    sqlite3 *db = NULL;
    env_open(&e, 1);
    CHECK_INT(logdb_open(":memory:", &db, &b), 0);
    log_command(db, 1, "jq .a");
    log_command(db, 2, "rsync -a x y");
    log_command(db, 3, "tshark -r c");
    strlist_push(&sigs, "jq");
    strlist_push(&sigs, "never:seen");
    strlist_push(&sigs, "rsync::-a");
    strlist_push(&sigs, "tshark::-r");

    /* jq gets an unusable reply; the others are drafted from one that parses. */
    e.fake->reply = "---\nid: x/slug\ntools: [x]\n---\n" FOUR_SECTIONS("G.", "C");
    e.fake->answer = answer_but_jq;
    memlog_open(&out);
    memlog_open(&err);

    /* The limit counts what got stored, so the bad draft does not use it up. */
    CHECK_INT(author_write(&e.a, db, &sigs, 1, &out.t, &err.t), -1);
    CHECK(strstr(memlog_read(&err), "vade: drafting 1 of 1  jq .a\n") != NULL);
    CHECK(strstr(memlog_read(&err), "vade: drafting 1 of 1  rsync -a x y\n") != NULL);
    CHECK(strstr(memlog_read(&err), "stopped") == NULL);
    CHECK(strstr(memlog_read(&out), "created    rsync/slug                    rsync::-a") != NULL);
    CHECK(strstr(memlog_read(&out), "tshark") == NULL);
    CHECK(strstr(memlog_read(&err), "vade: jq: the model's reply is not an entry") != NULL);
    CHECK(strstr(memlog_read(&err), "vade: never:seen is not in the log") != NULL);
    CHECK(strstr(memlog_read(&err), "ghp_abcdef") == NULL);

    /* The bad draft sank, so the next walk starts elsewhere. */
    sqlite3_stmt *st = NULL;
    sqlite3_prepare_v2(db, "SELECT failed FROM queue_marks WHERE sig = 'jq'", -1, &st, NULL);
    CHECK_INT(sqlite3_step(st), SQLITE_ROW);
    CHECK_INT(sqlite3_column_int(st, 0), 1);
    sqlite3_finalize(st);
    memlog_close(&out);
    memlog_close(&err);

    /* A model that cannot answer stops the walk and marks nothing. */
    e.fake->answer = NULL;
    e.fake->fail = "HTTP 529: overloaded";
    e.fake->calls = 0;
    memlog_open(&out);
    memlog_open(&err);
    strlist_free(&sigs);
    strlist_push(&sigs, "tshark::-r");
    strlist_push(&sigs, "jq");
    CHECK_INT(author_write(&e.a, db, &sigs, 0, &out.t, &err.t), -1);
    CHECK_INT(e.fake->calls, 1);
    CHECK(strstr(memlog_read(&err), "HTTP 529: overloaded") != NULL);
    sqlite3_prepare_v2(db, "SELECT count(*) FROM queue_marks WHERE sig = 'tshark::-r'", -1, &st,
                       NULL);
    CHECK_INT(sqlite3_step(st), SQLITE_ROW);
    CHECK_INT(sqlite3_column_int(st, 0), 0);
    sqlite3_finalize(st);
    memlog_close(&out);
    memlog_close(&err);

    /* A log that cannot answer stops the walk too. */
    memlog_open(&out);
    memlog_open(&err);
    sqlite3_exec(db, "DROP TABLE invocations", NULL, NULL, NULL);
    CHECK_INT(author_write(&e.a, db, &sigs, 0, &out.t, &err.t), -1);
    CHECK(strstr(memlog_read(&err), "vade: ") != NULL);
    memlog_close(&out);
    memlog_close(&err);

    sqlite3_close(db);
    strlist_free(&sigs);
    buf_free(&b);
    env_close(&e);
}

/* Log cmd and add its signature to sigs. */
static void log_sig(sqlite3 *db, long long ts, const char *cmd, struct strlist *sigs)
{
    struct analysis an;
    analyze(cmd, &an);
    strlist_push(sigs, an.inv[0].fine);
    analysis_free(&an);
    log_command(db, ts, cmd);
}

static void test_write_stops_after_strikes(void)
{
    static const char *const commands[] = {"jq .a",         "rsync -a x y",   "tshark -r c",
                                           "ffmpeg -i a b", "openssl rand 8", "socat - x"};
    static const struct {
        const char *replies; /* g for an entry, b for a bad draft, one per model call */
        size_t sigs;
        size_t limit;
        int calls;
        int stopped;
        const char *progress; /* the last progress line */
    } cases[] = {
        {"bbbbbb", 6, 1, 3, 1, "vade: drafting 1 of 1  tshark -r c\n"},
        {"bbbbbb", 6, 0, 3, 1, "vade: drafting 1 of 4  tshark -r c\n"},
        {"bbgbbg", 6, 0, 6, 0, "vade: drafting 2 of 2  socat - x\n"},
        {"bbb", 3, 0, 3, 0, "vade: drafting 1 of 1  tshark -r c\n"},
        {"gbbg", 4, 2, 4, 0, "vade: drafting 2 of 2  ffmpeg -i a b\n"},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct env e;
        struct memlog out, err;
        struct strlist sigs = STRLIST_INIT;
        struct buf b = BUF_INIT;
        sqlite3 *db = NULL;
        env_open(&e, 1);
        CHECK_INT(logdb_open(":memory:", &db, &b), 0);
        for (size_t n = 0; n < cases[k].sigs; n++)
            log_sig(db, (long long)n + 1, commands[n], &sigs);
        e.fake->script = cases[k].replies;
        e.fake->reply = "---\nid: x/slug\ntools: [x]\n---\n" FOUR_SECTIONS("G.", "C");
        e.fake->answer = answer_script;
        memlog_open(&out);
        memlog_open(&err);
        author_write(&e.a, db, &sigs, cases[k].limit, &out.t, &err.t);
        const char *log = memlog_read(&err);
        int ncalls = (int)e.fake->calls;
        const char *last = log, *p;
        while ((p = strstr(last + 1, "vade: drafting ")) != NULL)
            last = p;
        int stopped = strstr(log, "vade: stopped after 3 bad drafts in a row") != NULL;
        if (ncalls != cases[k].calls || stopped != cases[k].stopped ||
            strncmp(last, cases[k].progress, strlen(cases[k].progress)) != 0)
            test_fail(__FILE__, __LINE__, "case %zu: %d calls, stopped %d, log '%s'", k, ncalls,
                      stopped, log);

        /* A signature an entry lists costs no draft, so it says nothing is drafting. */
        if (k == ARRAY_LEN(cases) - 1) {
            struct strlist known = STRLIST_INIT;
            strlist_push(&known, sigs.v[0]);
            memlog_close(&err);
            memlog_open(&err);
            CHECK_INT(author_write(&e.a, db, &known, 0, &out.t, &err.t), 0);
            CHECK(strstr(memlog_read(&out), "known      jq/slug") != NULL);
            CHECK(strstr(memlog_read(&err), "drafting") == NULL);
            strlist_free(&known);
        }
        memlog_close(&out);
        memlog_close(&err);
        sqlite3_close(db);
        strlist_free(&sigs);
        buf_free(&b);
        env_close(&e);
    }
}

static void test_write_bad_draft_kinds(void)
{
    static const struct {
        const char *reply;
        const char *fine;
        const char *coarse;
        const char *tool;
        int bad;
    } cases[] = {
        {"nope", "jq", "jq", "jq", 1},
        {"---\ntools: [unclosed\n---\n", "jq", "jq", "jq", 1},
        {"---\nid: j/q\n---\n## Goal\nonly\n", "jq", "jq", "jq", 1},
        {"---\nid: j/q\n---\n", "a b", "a b", "a b", 0},
        {"DUPLICATE jq/none", "jq", "jq", "jq", 1},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct env e;
        struct author_result r;
        struct buf err = BUF_INIT;
        env_open(&e, 0);
        CHECK_INT(
            sig_run(&e, cases[k].fine, cases[k].coarse, cases[k].tool, cases[k].reply, &r, &err),
            -1);
        CHECK_INT(r.bad_draft, cases[k].bad);
        author_result_free(&r);
        buf_free(&err);
        env_close(&e);
    }

    /* A bad reply to an enrichment is the draft's fault as well. */
    struct env e;
    struct author_result r;
    struct buf err = BUF_INIT;
    env_open(&e, 0);
    CHECK_INT(author_add(&e.a, tar_entry, &r, &err), 0);
    author_result_free(&r);
    CHECK_INT(sig_run(&e, "tar::-t", "tar", "tar", "maybe", &r, &err), -1);
    CHECK_INT(r.bad_draft, 1);
    author_result_free(&r);
    buf_reset(&err);

    /* A model that fails is not. */
    e.fake->fail = "HTTP 401: invalid x-api-key";
    CHECK_INT(sig_run(&e, "tar::-t", "tar", "tar", "", &r, &err), -1);
    CHECK_INT(r.bad_draft, 0);
    author_result_free(&r);
    buf_reset(&err);
    CHECK_INT(sig_run(&e, "jq", "jq", "jq", "", &r, &err), -1);
    CHECK_INT(r.bad_draft, 0);
    author_result_free(&r);
    buf_free(&err);
    env_close(&e);
}

static void test_reply(void)
{
    static const char good[] =
        "Here you go.\n---\nid: rsync/mirror\ntools: [rsync]\nsignatures: [\"rsync::-a\"]\n---\n"
        "" FOUR_SECTIONS("Mirror.", "rsync -a a b");
    static const char bad[] =
        "---\nid: rsync/mirror\ntools: [rsync]\nsignatures: [\"rsync::-a\"]\n---\n## Goal\nOnly.\n";
    static const char strays[] =
        "---\nid: rsync/mirror\ntools: [rsync]\nsignatures: [\"rsync::-a\", \"made:up\"]\n---\n"
        "" FOUR_SECTIONS("Mirror.", "rsync -a a b");
    static const char invented[] =
        "---\nid: make/up\ntools: [make]\nsignatures: [\"make:up\"]\n---\n"
        "" FOUR_SECTIONS("Up.", "make up");
    static const struct {
        const char *name;
        const char *reply;
        size_t drafts;
        const char *log_has;
        int stored;   /* rsync/mirror exists */
        int declined; /* cp left the queue */
    } cases[] = {
        {"NONE declines all", "NONE\n", 0, "declined   -                             rsync::-a", 0,
         1},
        {"NONE with a comma is prose", "  NONE, nothing here.\n", 0, "", 0, 0},
        {"NONE then a reason on its own line", "NONE\nNothing worth keeping.\n", 0, "declined", 0,
         1},
        {"prose is no decision", "I cannot find that session.\n", 0, "", 0, 0},
        {"a word starting with NONE is no decision", "NONEXISTENT session\n", 0, "", 0, 0},
        {"an entry declines what it left out", good, 1,
         "declined   -                             cp", 1, 1},
        {"a bad draft keeps everything queued", bad, 1, "rejected a draft", 0, 0},
        {"signatures nobody ran are dropped", strays, 1, "added      rsync/mirror", 1, 1},
        {"a draft for nothing that ran is rejected", invented, 1, "covers none of the signatures",
         0, 0},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct env e;
        struct memlog log;
        struct strlist offered = STRLIST_INIT;
        struct buf b = BUF_INIT;
        sqlite3 *db = NULL;
        env_open(&e, 1);
        CHECK_INT(logdb_open(":memory:", &db, &b), 0);
        log_command(db, 1, "rsync -a x y");
        log_command(db, 2, "cp a b");
        strlist_push(&offered, "rsync::-a");
        strlist_push(&offered, "cp");
        memlog_open(&log);
        size_t drafts = author_reply(&e.a, db, cases[k].reply, &offered, &log.t);
        if (drafts != cases[k].drafts)
            test_fail(__FILE__, __LINE__, "%s: %zu drafts", cases[k].name, drafts);
        const char *text = memlog_read(&log);
        if (!strstr(text, cases[k].log_has))
            test_fail(__FILE__, __LINE__, "%s: log:\n%s", cases[k].name, text);
        char *entry = entry_file(&e, "rsync/mirror");
        CHECK_INT(entry != NULL, cases[k].stored);
        if (entry && cases[k].stored)
            CHECK(strstr(entry, "made:up") == NULL);
        free(entry);
        memlog_close(&log);

        sqlite3_stmt *st = NULL;
        sqlite3_prepare_v2(db, "SELECT count(*) FROM queue_marks WHERE sig = 'cp'", -1, &st, NULL);
        CHECK_INT(sqlite3_step(st), SQLITE_ROW);
        if (sqlite3_column_int(st, 0) != cases[k].declined)
            test_fail(__FILE__, __LINE__, "%s: declined %d", cases[k].name,
                      sqlite3_column_int(st, 0));
        sqlite3_finalize(st);

        /* A log that cannot record the decision reports it. */
        if (k == 0) {
            memlog_open(&log);
            sqlite3_exec(db, "DROP TABLE queue_marks", NULL, NULL, NULL);
            author_reply(&e.a, db, "NONE\n", &offered, &log.t);
            CHECK(strstr(memlog_read(&log), "prepare decline") != NULL);
            memlog_close(&log);
        }
        sqlite3_close(db);
        strlist_free(&offered);
        buf_free(&b);
        env_close(&e);
    }
}

#define REDACT_ENTRY(id, why)                                                                      \
    "---\nid: " id "\ntools: [docker]\nsignatures: [docker:login]\nverified: 2026-11-06\n"         \
    "scope: global\n---\n## Goal\nLog in.\n\n## Commands\ndocker login -u a -p s3cretvalue\n\n"    \
    "## Why these flags\n" why "\n\n## Gotchas\nNone.\n"

static void test_redact(void)
{
    struct env e;
    struct author_redact r;
    struct strlist values = STRLIST_INIT;
    struct buf warn = BUF_INIT, err = BUF_INIT, cmd = BUF_INIT;
    env_open(&e, 1);
    test_file("kb/docker/leak.md", REDACT_ENTRY("docker/leak", "Uses hunter2xyz."));
    test_file("kb/docker/broken.md", "not an entry, but hunter2xyz is in it\n");
    test_file("kb/docker/clean.md", "---\nid: docker/clean\n---\n## Goal\nNothing.\n");
    buf_printf(&cmd, "git -C '%s/kb' add -A && git -C '%s/kb' commit -qm hand", e.home, e.home);
    CHECK_INT(system(cmd.ptr), 0);

    strlist_push(&values, "hunter2xyz");
    CHECK_INT(author_redact(&e.a, &e.kbs.global, &values, &r, &warn, &err), 0);
    CHECK_INT(r.entries, 2);
    CHECK_INT(r.committed, 1);
    CHECK_INT(r.review, 0);
    CHECK_INT(r.in_history, 1);
    char *text = entry_file(&e, "docker/leak");
    CHECK(strstr(text, "docker login -u a -p <redacted>\n") != NULL);
    CHECK(strstr(text, "Uses <redacted>.") != NULL);
    free(text);
    text = entry_file(&e, "docker/broken");
    CHECK_STR(text, "not an entry, but <redacted> is in it\n");
    free(text);
    text = entry_file(&e, "docker/clean");
    CHECK_STR(text, "---\nid: docker/clean\n---\n## Goal\nNothing.\n");
    free(text);
    CHECK(kb_get(&e.kbs.global, "docker/leak") != NULL);

    /* Again: nothing left to rewrite, but history still holds the value. */
    CHECK_INT(author_redact(&e.a, &e.kbs.global, &values, &r, &warn, &err), 0);
    CHECK_INT(r.entries, 0);
    CHECK_INT(r.committed, 0);
    CHECK_INT(r.in_history, 1);

    /* With no value, today's rules run and history is not asked. */
    strlist_free(&values);
    test_file("kb/docker/again.md", REDACT_ENTRY("docker/again", "None."));
    e.a.review_global = 1;
    CHECK_INT(author_redact(&e.a, &e.kbs.global, &values, &r, &warn, &err), 0);
    CHECK_INT(r.entries, 1);
    CHECK_INT(r.committed, 0);
    CHECK_INT(r.review, 1);
    CHECK_INT(r.in_history, 0);
    text = entry_file(&e, "docker/again");
    CHECK(strstr(text, "-p <redacted>") != NULL);
    free(text);

    /* A file it cannot read is described and left alone. */
    test_file("kb/docker/locked.md", "hunter2xyz\n");
    buf_reset(&cmd);
    buf_printf(&cmd, "%s/kb/docker/locked.md", e.home);
    CHECK_INT(chmod(cmd.ptr, 0), 0);
    strlist_push(&values, "hunter2xyz");
    buf_reset(&warn);
    CHECK_INT(author_redact(&e.a, &e.kbs.global, &values, &r, &warn, &err), 0);
    if (getuid() != 0)
        CHECK(strstr(buf_str(&warn), "docker/locked.md: ") != NULL);
    chmod(cmd.ptr, 0644);

    strlist_free(&values);
    buf_free(&warn);
    buf_free(&err);
    buf_free(&cmd);
    env_close(&e);
}

/* A base outside git is rewritten, and has no history to report. */
static void test_redact_no_git(void)
{
    struct env e;
    struct author_redact r;
    struct strlist values = STRLIST_INIT;
    struct buf warn = BUF_INIT, err = BUF_INIT;
    env_open(&e, 0);
    test_file("kb/docker/leak.md", REDACT_ENTRY("docker/leak", "Uses hunter2xyz."));
    strlist_push(&values, "hunter2xyz");
    CHECK_INT(author_redact(&e.a, &e.kbs.global, &values, &r, &warn, &err), 0);
    CHECK_INT(r.entries, 1);
    CHECK_INT(r.committed, 0);
    CHECK_INT(r.in_history, 0);

    /* A base whose directory went away fails. */
    char missing[] = "/nonexistent/vade/kb";
    struct kb gone = e.kbs.global;
    gone.root = missing;
    CHECK_INT(author_redact(&e.a, &gone, &values, &r, &warn, &err), -1);
    CHECK(strstr(buf_str(&err), "/nonexistent/vade/kb: ") != NULL);
    strlist_free(&values);
    buf_free(&warn);
    buf_free(&err);
    env_close(&e);
}

/* Hand-written signatures: read from the commands when left out, refused when no command signs so.
 */
static void test_hand_signatures(void)
{
    static const struct {
        const char *name;
        const char *draft;
        const char *sigs; /* the stored line, or NULL when the draft is refused */
        const char *err;
    } cases[] = {
        {"no signatures signs it from its commands",
         "---\nid: tar/list-archive\ntools: [tar]\n---\n" FOUR_SECTIONS("List.",
                                                                        "tar -tzf <archive>.tgz"),
         "signatures: [tar, \"tar::-f,-t,-z\"]\n", NULL},
        {"only its tools sign, across joined lines and variations",
         "---\nid: tar/pack-dir\ntools: [tar]\n---\n" FOUR_SECTIONS("Pack.",
                                                                    "```sh\n# into the parent\ncd "
                                                                    "<dir> && tar \\\n  -czf <out> "
                                                                    ".\n```") "## Variations\n### "
                                                                              "`tar -xzf "
                                                                              "<out>`\nUnpack.\n",
         "signatures: [tar, \"tar::-c,-f,-z\", \"tar::-f,-x,-z\"]\n", NULL},
        {"a signature no command signs as is refused",
         "---\nid: tar/list-archive\ntools: [tar]\nsignatures: "
         "[\"tar::-tzf\"]\n---\n" FOUR_SECTIONS("List.", "tar -tzf <archive>.tgz"),
         NULL, "signature 'tar::-tzf' matches no command; tar -tzf signs as tar::-f,-t,-z"},
        {"so is one added to an existing entry",
         "---\nid: git/merge-branch\nsignatures: [\"git:merge:-squash\"]\n---\n", NULL,
         "signature 'git:merge:-squash' matches no command; git merge -squash signs as "
         "git:merge:-a,-h,-q,-s,-u"},
        {"a signature another command runs is the author's choice",
         "---\nid: gh/merge-queue\ntools: [gh]\nsignatures: [git:pull:--rebase]\n---\n"
         "" FOUR_SECTIONS("Queue.", "gh pr merge --auto"),
         "signatures: [git:pull:--rebase]\n", NULL},
        {"no signatures and no command of its tools",
         "---\nid: git/merge-queue\ntools: [git, hub]\n---\n" FOUR_SECTIONS("Queue.",
                                                                            "gh pr merge --auto"),
         NULL, "the entry lists no signatures, and none of its commands runs git or hub"},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct env e;
        struct author_result r;
        struct buf err = BUF_INIT;
        env_open(&e, 0);
        CHECK_INT(author_add(&e.a, edit_merge, &r, &err), 0);
        author_result_free(&r);
        int rc = author_add(&e.a, cases[k].draft, &r, &err);
        if (rc != (cases[k].sigs ? 0 : -1))
            test_fail(__FILE__, __LINE__, "%s: rc %d: %s", cases[k].name, rc, buf_str(&err));
        if (rc == 0) {
            char *text = entry_file(&e, r.id);
            if (!text || !strstr(text, cases[k].sigs))
                test_fail(__FILE__, __LINE__, "%s: file:\n%s", cases[k].name, text ? text : "");
            free(text);
        } else {
            CHECK(r.bad_draft);
            CHECK_STR(buf_str(&err), cases[k].err);
        }
        author_result_free(&r);
        buf_free(&err);
        env_close(&e);
    }

    /* The report says what it signed. */
    struct env e;
    struct author_result r;
    struct memlog out, err;
    struct buf why = BUF_INIT;
    env_open(&e, 0);
    CHECK_INT(author_add(&e.a, cases[0].draft, &r, &why), 0);
    CHECK_INT(r.signed_from.n, 2);
    memlog_open(&out);
    memlog_open(&err);
    author_report(&r, "-", &out.t, &err.t);
    CHECK(strstr(memlog_read(&out),
                 "\n           signed tar and tar::-f,-t,-z from its commands\n") != NULL);
    author_result_free(&r);
    memlog_close(&out);
    memlog_close(&err);
    buf_free(&why);
    env_close(&e);
}

void suite_author(void)
{
    RUN(test_redact);
    RUN(test_redact_no_git);
    RUN(test_create_and_enrich);
    RUN(test_create_failures);
    RUN(test_duplicate_and_collision);
    RUN(test_add);
    RUN(test_edit);
    RUN(test_prompts);
    RUN(test_intake_decisions);
    RUN(test_intake_fold_details);
    RUN(test_intake_sees_other_writers);
    RUN(test_intake_routes);
    RUN(test_intake_project_stays_out_of_global);
    RUN(test_intake_write_failures);
    RUN(test_hand_signatures);
    RUN(test_write_walks_past_bad_drafts);
    RUN(test_write_stops_after_strikes);
    RUN(test_write_bad_draft_kinds);
    RUN(test_reply);
}
