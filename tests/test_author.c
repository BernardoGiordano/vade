#include "test.h"

#include "author.h"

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
                              "Use `git merge --abort` to back out.\n"
                              "```\n";

struct env {
    const char *home;
    struct kbset kbs;
    struct model model;
    struct author a;
};

static void env_open(struct env *e, int git)
{
    struct buf err = BUF_INIT, root = BUF_INIT, cmd = BUF_INIT;
    struct config c;
    e->home = test_home_begin();
    test_file("kb/index.tsv", KB_INDEX_HEADER "\n");
    buf_printf(&root, "%s/kb", e->home);
    if (git)
        CHECK_INT(kb_git_init(root.ptr, &err), 0);
    CHECK_INT(kbset_open(&e->kbs, e->home, &err), 0);

    config_defaults(&c);
    buf_printf(&cmd, "exec:cat > '%s/prompt'; cat '%s/reply'", e->home, e->home);
    c.model = buf_detach(&cmd);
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
    test_file("reply", reply);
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
                    "---\n"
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
                    "Use `git merge --abort` to back out.\n");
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
    struct buf p = BUF_INIT;
    buf_printf(&p, "%s/prompt", e.home);
    char *prompt = test_slurp(p.ptr);
    CHECK(strncmp(prompt, author_enrich_system, strlen(author_enrich_system)) == 0);
    CHECK(strstr(prompt, "New signature: git:merge:-q\n") != NULL);
    CHECK(strstr(prompt, "The entry:\n\n---\nid: git/merge-branch\n") != NULL);
    free(prompt);

    /* A meaningful variation is appended, with secrets scrubbed. */
    CHECK_INT(sig_run(&e, "git:merge:--squash", "git:merge", "git",
                      "```\n### git merge --squash <branch>\nOne commit; export "
                      "GITHUB_TOKEN=ghp_aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa first.\n```\n",
                      &r, &err),
              0);
    CHECK_INT(r.outcome, AUTHOR_ENRICHED);
    CHECK_INT(r.scrubbed, 1);
    author_result_free(&r);
    text = entry_file(&e, "git/merge-branch");
    CHECK(strstr(text, "signatures: [git:merge, git:merge:--no-ff, git:merge:-q, "
                       "git:merge:--squash]\n") != NULL);
    CHECK(strstr(text, "## Variations\n\n### git merge --squash <branch>\nOne commit; export "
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
    struct buf log = BUF_INIT;
    buf_printf(&log, "git -C '%s/kb' log --format=%%s > '%s/log'", e.home, e.home);
    CHECK_INT(system(log.ptr), 0);
    buf_reset(&p);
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
        {"a b", "a b", "---\nid: x/y\n---\n", "'a b' cannot name a directory"},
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

    struct buf p = BUF_INIT;
    buf_printf(&p, "%s/prompt", e.home);
    char *prompt = test_slurp(p.ptr);
    CHECK(strstr(prompt, "Existing entries for git:\n- git/merge-branch: merge two branches; "
                         "combine branches\n") != NULL);
    free(prompt);

    /* A new operation whose slug is taken gets a numbered id. */
    CHECK_INT(sig_run(&e, "git:pull:--rebase", "git:pull", "git", drafted, &r, &err), 0);
    CHECK_STR(r.id, "git/merge-branch-2");
    author_result_free(&r);
    CHECK_INT(e.kbs.global.n, 2);

    /* The model failing is an error for the caller. */
    free(e.model.name);
    e.model.name = xstrdup("exit 3");
    CHECK_INT(sig_run(&e, "git:fetch", "git:fetch", "git", "", &r, &err), -1);
    CHECK(strstr(err.ptr, "status 3") != NULL);
    author_result_free(&r);
    buf_reset(&err);
    CHECK_INT(sig_run(&e, "git:merge:--abort", "git:merge", "git", "", &r, &err), -1);
    author_result_free(&r);
    buf_free(&p);
    buf_free(&err);
    env_close(&e);
}

static const char added[] = "---\n"
                            "id: make/deploy-staging\n"
                            "tools: [make]\n"
                            "aliases: [deploy staging]\n"
                            "signatures: [make:deploy-staging]\n"
                            "scope: global\n"
                            "---\n"
                            "## Goal\nDeploy.\n"
                            "## Commands\nmake deploy-staging TOKEN=hunter2hunter2hunter2hunter2\n"
                            "## Why these flags\nNone.\n"
                            "## Gotchas\nVPN.\n";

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
    CHECK_INT(r.outcome, AUTHOR_UPDATED);
    CHECK_INT(r.committed, 0); /* the same content: nothing to commit */
    author_result_free(&r);

    CHECK_INT(author_add(&e.a, "not an entry", &r, &err), -1);
    CHECK_STR(err.ptr, "an entry starts with a --- line opening its frontmatter");
    buf_reset(&err);
    CHECK_INT(
        author_add(&e.a, "---\nid: x/y\ntools: [x]\nsignatures: [x]\n---\n## Goal\nG\n", &r, &err),
        -1);
    CHECK_STR(err.ptr, "section '## Commands' is missing");
    buf_reset(&err);

    /* A hook that refuses the commit: the entry is still written. */
    test_file("kb/.git/hooks/pre-commit", "#!/bin/sh\necho refused >&2\nexit 1\n");
    struct buf hook = BUF_INIT;
    buf_printf(&hook, "%s/kb/.git/hooks/pre-commit", e.home);
    chmod(hook.ptr, 0755);
    CHECK_INT(author_add(&e.a,
                         "---\nid: make/build\ntools: [make]\nsignatures: [make]\n---\n"
                         "## Goal\nG\n## Commands\nC\n## Why these flags\nW\n## Gotchas\nX\n",
                         &r, &err),
              0);
    CHECK_INT(r.committed, 0);
    CHECK(r.commit_error && strstr(r.commit_error, "refused"));
    author_result_free(&r);
    buf_free(&hook);

    /* Aliases: a new one is written, a known one is left alone. */
    CHECK_INT(author_alias(&e.a, &e.kbs.global, "make/build", "build it", &r, &err), 0);
    CHECK(r.path != NULL);
    author_result_free(&r);
    CHECK_INT(author_alias(&e.a, &e.kbs.global, "make/build", "build it", &r, &err), 0);
    CHECK(r.path == NULL);
    author_result_free(&r);
    CHECK_INT(author_alias(&e.a, &e.kbs.global, "make/build", "a|b", &r, &err), -1);
    CHECK_STR(err.ptr, "'a|b' cannot be an alias");
    author_result_free(&r);
    buf_reset(&err);
    CHECK_INT(author_alias(&e.a, &e.kbs.global, "make/gone", "x", &r, &err), -1);
    author_result_free(&r);
    text = entry_file(&e, "make/build");
    CHECK(strstr(text, "aliases: [build it]\n") != NULL);
    free(text);
    buf_free(&err);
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
                                        "duplicate", "added",   "updated",  "aliased"};
    for (int k = AUTHOR_KNOWN; k <= AUTHOR_ALIASED; k++)
        CHECK_STR(author_outcome_name((enum author_outcome)k), names[k]);
}

void suite_author(void)
{
    RUN(test_create_and_enrich);
    RUN(test_create_failures);
    RUN(test_duplicate_and_collision);
    RUN(test_add);
    RUN(test_prompts);
}
