#include "test.h"

#include "entry.h"

#include <stdlib.h>

static const char good[] = "---\n"
                           "id: git/merge-branch\n"
                           "tools: [git]\n"
                           "aliases: [merge two branches, \"a, b\", 'it''s']\n"
                           "signatures: [git:merge, \"tshark::-Y,-r\"]\n"
                           "verified: 2026-11-06\n"
                           "scope: global\n"
                           "owner: me  # kept as is\n"
                           "---\n"
                           "## Goal\n"
                           "Merge.\n"
                           "\n"
                           "## Commands\n"
                           "git merge --no-ff main\n"
                           "\n"
                           "## Why these flags\n"
                           "`--no-ff` keeps the branch.\n"
                           "\n"
                           "## Gotchas\n"
                           "- Conflicts.\n";

static void join(const struct strlist *l, struct buf *out)
{
    for (size_t k = 0; k < l->n; k++)
        buf_printf(out, "%s%s", k ? "|" : "", l->v[k]);
}

static void test_parse(void)
{
    struct entry e;
    struct buf err = BUF_INIT, got = BUF_INIT;
    CHECK_INT(entry_parse(good, &e, &err), 0);
    CHECK_STR(e.id, "git/merge-branch");
    join(&e.tools, &got);
    buf_putc(&got, ';');
    join(&e.aliases, &got);
    buf_putc(&got, ';');
    join(&e.signatures, &got);
    CHECK_STR(got.ptr, "git;merge two branches|a, b|it's;git:merge|tshark::-Y,-r");
    CHECK_STR(e.verified, "2026-11-06");
    CHECK_STR(e.scope, "global");
    CHECK(strncmp(e.body, "## Goal\n", 8) == 0);
    CHECK_INT(entry_check(&e, &err), 0);
    CHECK_INT(entry_check_body(e.body, &err), 0);

    buf_reset(&got);
    entry_text(&e, &got);
    CHECK_STR(got.ptr, good);
    entry_free(&e);
    buf_free(&err);
    buf_free(&got);
}

static void test_parse_forms(void)
{
    static const struct {
        const char *front;
        const char *want; /* id;tools;aliases;signatures, or "!" and the error */
    } cases[] = {
        {"id: \"a/b\"\ntools:\n  - git\n  - 'ssh'\nsignatures: git\n", "a/b;git|ssh;;git"},
        {"aliases: []\ntools: [ x , ]\n", ";x;;"},
        {"tools: # comment\n- git\n", ";git;;"},
        {"id: x # trailing\n", "x;;;"},
        {"\n# comment line\nid: x\r\n", "x;;;"},
        {"id: \"a\\\"b\"\n", "a\"b;;;"},
        {"tools: [a, b] # note\n", ";a|b;;"},
        {"tools: [a, b\n", "!line 2: malformed value for 'tools'"},
        {"tools: [a] x\n", "!line 2: malformed value for 'tools'"},
        {"id: \"open\n", "!line 2: malformed value for 'id'"},
        {"id: 'x' y\n", "!line 2: malformed value for 'id'"},
        {"tools: ['a]\n", "!line 2: malformed value for 'tools'"},
        {"id: a\nid: b\n", "!line 3: duplicate key 'id'"},
        {"just text\n", "!line 2: expected 'key: value'"},
        {"  indented: x\n", "!line 2: unsupported frontmatter syntax"},
        {"- orphan\n", "!line 2: unsupported frontmatter syntax"},
        {"tools:\n  - \"open\n", "!line 3: unterminated quote"},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct buf text = BUF_INIT, got = BUF_INIT, err = BUF_INIT;
        struct entry e;
        buf_printf(&text, "---\n%s---\nbody\n", cases[k].front);
        if (entry_parse(text.ptr, &e, &err) == 0) {
            buf_printf(&got, "%s;", e.id ? e.id : "");
            join(&e.tools, &got);
            buf_putc(&got, ';');
            join(&e.aliases, &got);
            buf_putc(&got, ';');
            join(&e.signatures, &got);
            entry_free(&e);
        } else {
            buf_printf(&got, "!%s", err.ptr);
        }
        CHECK_STR(got.ptr, cases[k].want);
        buf_free(&text);
        buf_free(&got);
        buf_free(&err);
    }

    static const char *const bad[] = {"", "no frontmatter\n", "---\nid: x\n", "--- x\n"};
    for (size_t k = 0; k < ARRAY_LEN(bad); k++) {
        struct entry e;
        struct buf err = BUF_INIT;
        CHECK_INT(entry_parse(bad[k], &e, &err), -1);
        CHECK(err.len > 0);
        buf_free(&err);
    }
}

static void test_check(void)
{
    static const struct {
        const char *front;
        const char *err; /* NULL when valid */
    } cases[] = {
        {"id: git/x\ntools: [git]\nsignatures: [git]\n", NULL},
        {"tools: [git]\nsignatures: [git]\n", "id '' must look like tool/lowercase-words"},
        {"id: git/X\ntools: [git]\nsignatures: [git]\n",
         "id 'git/X' must look like tool/lowercase-words"},
        {"id: git/x\nsignatures: [git]\n", "tools must list at least the primary tool"},
        {"id: git/x\ntools: [git, 'a b']\nsignatures: [git]\n", "tool 'a b' is not a command name"},
        {"id: git/x\ntools: [ssh, git]\nsignatures: [git]\n",
         "the first tool, 'ssh', must match the id's directory"},
        {"id: git/x\ntools: [gi]\nsignatures: [git]\n",
         "the first tool, 'gi', must match the id's directory"},
        {"id: git/x\ntools: [git]\n", "signatures must list at least one signature"},
        {"id: tshark/x\ntools: [tshark]\nsignatures: [tshark::-Y, -r]\n",
         "signature '-r' is malformed; quote signatures that contain commas, as in "
         "\"tshark::-Y,-r\""},
        {"id: git/x\ntools: [git]\naliases: ['a|b']\nsignatures: [git]\n",
         "alias 'a|b' may not contain '|', tabs or newlines"},
        {"id: git/x\ntools: [git]\nsignatures: [git]\nverified: yesterday\n",
         "verified 'yesterday' must be a date, YYYY-MM-DD"},
        {"id: git/x\ntools: [git]\nsignatures: [git]\nscope: 'my project'\n",
         "scope 'my project' must be global or a project name"},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct buf text = BUF_INIT, err = BUF_INIT;
        struct entry e;
        buf_printf(&text, "---\n%s---\n", cases[k].front);
        CHECK_INT(entry_parse(text.ptr, &e, &err), 0);
        CHECK_INT(entry_check(&e, &err), cases[k].err ? -1 : 0);
        if (cases[k].err)
            CHECK_STR(err.ptr, cases[k].err);
        entry_free(&e);
        buf_free(&text);
        buf_free(&err);
    }
}

static void test_check_body(void)
{
#define FOUR(gotchas) "## Goal\nG\n## Commands\nC\n## Why these flags\nW\n## Gotchas\n" gotchas
    static const char not_bullets[] =
        "section '## Gotchas' is not a bullet list; start each gotcha with '- '";
    static const char names_none[] =
        "section '## Gotchas' names no gotcha; an entry that only explains its flags is not kept";
    static const struct {
        const char *body;
        const char *err;
    } cases[] = {
        {FOUR("- X\n"), NULL},
        {"\n## goal\nG\n## COMMANDS\n```\n## not a heading\n```\n## Why these flags\nW\n"
         "## Gotchas\n- X\n## See also\n- git/x\n\n## Variations\n### v\nt\n",
         NULL},
        /* An item goes on under it, indented or not, and a fence may stand anywhere. */
        {FOUR("* X\nand more.\n\n- Y\n\n  Still Y.\n\n```\nfix\n```\n- Z\n"), NULL},
        {FOUR("- X\n```\nplain line\n\n```\n"), NULL},
        /* Lines that a renderer runs together. */
        {FOUR("X.\nY.\n"), not_bullets},
        {FOUR("- X\n\nY.\n"), not_bullets},
        {FOUR("- X\n```\nfix\n```\nY.\n"), not_bullets},
        {FOUR("**Note**: X.\n"), not_bullets},
        {FOUR("```\nfix\n```\n"), not_bullets},
        /* Nothing past the flags. */
        {FOUR("None.\n"), names_none},
        {FOUR("- n/a\n- Nothing!\n"), names_none},
        {FOUR("- Nothing prints for a missing key.\n"), NULL},
        /* See also names entries, one item each. */
        {FOUR("- X\n## See also\n- [[git/x]]\n- [y](../git/y.md)\n"), NULL},
        {FOUR("- X\n## See also\ngit/x\n"),
         "section '## See also' lists entries, one '- ' item each, as in '- git/merge-branch'; "
         "'git/x' names none"},
        {FOUR("- X\n## See also\n- the manual\n"),
         "section '## See also' lists entries, one '- ' item each, as in '- git/merge-branch'; "
         "'- the manual' names none"},
        {"Intro\n## Goal\nG\n", "text before the first section; the body starts with ## Goal"},
        {"## Goal\nG\n## Notes\nN\n", "unknown section '## Notes'"},
        {"## Goal\nG\n## Goal\nG\n", "section '## Goal' appears twice"},
        {"## Goal\nG\n## Commands\nC\n## Why these flags\nW\n", "section '## Gotchas' is missing"},
        {"## Goal\n\n## Commands\nC\n## Why these flags\nW\n## Gotchas\nX\n",
         "section '## Goal' is empty"},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct buf err = BUF_INIT;
        CHECK_INT(entry_check_body(cases[k].body, &err), cases[k].err ? -1 : 0);
        if (cases[k].err)
            CHECK_STR(err.ptr, cases[k].err);
        buf_free(&err);
    }
#undef FOUR
}

static void test_validators(void)
{
    static const struct {
        const char *s;
        int id, sig;
    } cases[] = {
        {"git/merge-branch", 1, 0},
        {"docker-compose/up-2", 1, 0},
        {"git/Merge", 0, 0},
        {"git/merge--branch", 0, 0},
        {"git/-x", 0, 0},
        {"git/x-", 0, 0},
        {"git/", 0, 0},
        {"/x", 0, 0},
        {".git/x", 0, 0},
        {"git", 0, 1},
        {"git:merge", 0, 1},
        {"git:merge:--no-ff", 0, 1},
        {"tshark::-Y,-r", 0, 1},
        {"docker:compose-up:--build,-d", 0, 1},
        {"git:", 0, 0},
        {"git:Merge", 0, 0},
        {"git:merge:", 0, 0},
        {"git:merge:x", 0, 0},
        {"git:merge:-", 0, 0},
        {"git:merge:--a,", 0, 0},
        {"git:merge:--a,,-b", 0, 0},
        {"git:merge:--a|b", 0, 0},
        {":merge", 0, 0},
        {"a b", 0, 0},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        if (entry_valid_id(cases[k].s) != cases[k].id)
            test_fail(__FILE__, __LINE__, "entry_valid_id(\"%s\") != %d", cases[k].s, cases[k].id);
        if (entry_valid_sig(cases[k].s) != cases[k].sig)
            test_fail(__FILE__, __LINE__, "entry_valid_sig(\"%s\") != %d", cases[k].s,
                      cases[k].sig);
    }
    char longid[80];
    memset(longid, 'a', sizeof longid - 1);
    longid[sizeof longid - 1] = '\0';
    longid[2] = '/';
    CHECK(!entry_valid_id(longid));
    longid[2] = 'a';
    longid[70] = '/';
    CHECK(!entry_valid_id(longid));
    CHECK(!entry_valid_sig(longid));
    CHECK(!entry_valid_tool(""));
    CHECK(!entry_valid_tool("-x"));
    CHECK(entry_valid_tool("g++"));

    static const char *const coarse[][2] = {
        {"git:merge:--no-ff", "git:merge"},
        {"tshark::-Y,-r", "tshark"},
        {"git:status", "git:status"},
        {"make", "make"},
    };
    for (size_t k = 0; k < ARRAY_LEN(coarse); k++) {
        char *c = entry_sig_coarse(coarse[k][0]);
        CHECK_STR(c, coarse[k][1]);
        free(c);
    }

    static const char *const slugs[][2] = {
        {"Merge Two Branches!", "merge-two-branches"},
        {"--no-ff", "no-ff"},
        {"!!!", "entry"},
        {"a very long operation name that keeps going and going past the limit", NULL},
    };
    for (size_t k = 0; k < ARRAY_LEN(slugs); k++) {
        char *s = entry_slug(slugs[k][0]);
        if (slugs[k][1])
            CHECK_STR(s, slugs[k][1]);
        CHECK(strlen(s) <= 48 && s[strlen(s) - 1] != '-');
        free(s);
    }
}

static void test_set(void)
{
    struct entry e;
    struct buf err = BUF_INIT, got = BUF_INIT;
    CHECK_INT(entry_parse("---\nid: x/y\ntools:\n  - x\n# note\naliases: [a]\n---\nB\n", &e, &err),
              0);
    struct strlist l = STRLIST_INIT;
    strlist_push(&l, "x");
    strlist_push(&l, "ssh");
    entry_set_list(&e, "tools", &l);
    strlist_free(&l);
    strlist_push(&l, "a: b");
    strlist_push(&l, "-flag");
    strlist_push(&l, "x,y");
    strlist_push(&l, "q\"\\");
    entry_set_list(&e, "aliases", &l);
    strlist_free(&l);
    strlist_push(&l, "x:y:--z");
    entry_set_list(&e, "signatures", &l);
    entry_set_list(&e, "other", &l);
    strlist_free(&l);
    entry_set(&e, "verified", "2026-01-02");
    entry_set(&e, "id", "x/z");
    entry_set(&e, "scope", "my proj");
    entry_set(&e, "owner", "me");
    entry_text(&e, &got);
    CHECK_STR(got.ptr, "---\n"
                       "id: x/z\n"
                       "tools: [x, ssh]\n"
                       "# note\n"
                       "aliases: [\"a: b\", \"-flag\", \"x,y\", \"q\\\"\\\\\"]\n"
                       "signatures: [x:y:--z]\n"
                       "other: [x:y:--z]\n"
                       "verified: 2026-01-02\n"
                       "scope: my proj\n"
                       "owner: me\n"
                       "---\n"
                       "B\n");
    CHECK_STR(e.id, "x/z");
    CHECK_STR(e.scope, "my proj");
    CHECK_INT(e.tools.n, 2);
    CHECK_STR(e.aliases.v[3], "q\"\\");

    /* What entry_text writes parses back to the same fields. */
    struct entry back;
    CHECK_INT(entry_parse(got.ptr, &back, &err), 0);
    CHECK_STR(back.aliases.v[0], "a: b");
    CHECK_STR(back.aliases.v[3], "q\"\\");
    entry_free(&back);
    entry_free(&e);

    /* A frontmatter without a trailing newline still renders on its own lines. */
    memset(&e, 0, sizeof e);
    e.front = xstrdup("id: a/b");
    e.body = xstrdup("");
    buf_reset(&got);
    entry_text(&e, &got);
    CHECK_STR(got.ptr, "---\nid: a/b\n---\n");
    entry_free(&e);
    buf_free(&err);
    buf_free(&got);
}

static void test_sections(void)
{
    static const char body[] =
        "## Goal\n  Merge.  \n\n## Commands\n```\n## x\n```\n## Gotchas\nG\n";
    char *s = entry_section(body, "goal");
    CHECK_STR(s, "Merge.");
    free(s);
    s = entry_section(body, "Commands");
    CHECK_STR(s, "```\n## x\n```");
    free(s);
    s = entry_section(body, "Gotchas");
    CHECK_STR(s, "G");
    free(s);
    CHECK(entry_section(body, "Variations") == NULL);

    struct entry e;
    memset(&e, 0, sizeof e);
    e.body = xstrdup("## Goal\nG\n\n");
    entry_add_variation(&e, "\n### git merge --squash\nOne commit.\n\n");
    CHECK_STR(e.body, "## Goal\nG\n\n## Variations\n\n### git merge --squash\nOne commit.\n");
    entry_add_variation(&e, "### b\nB.");
    CHECK_STR(e.body, "## Goal\nG\n\n## Variations\n\n### git merge --squash\nOne commit.\n\n"
                      "### b\nB.\n");
    free(e.body);
    e.body = xstrdup("## Variations\n### a\nA.\n\n## See also\ngit/x\n");
    entry_add_variation(&e, "### b\nB.");
    CHECK_STR(e.body, "## Variations\n### a\nA.\n\n### b\nB.\n\n## See also\ngit/x\n");

    /* A variation under a heading the section already has is not added twice. */
    CHECK_INT(entry_add_variation(&e, "\n### a \nSaid again.\n"), 1);
    CHECK_INT(entry_add_variation(&e, "### See also\nNot a variation.\n"), 0);
    CHECK(strstr(e.body, "Said again.") == NULL);
    CHECK(strstr(e.body, "Not a variation.") != NULL);
    free(e.body);
}

static void test_scrub(void)
{
    static const struct {
        const char *in;
        const char *out;
        int changed;
    } cases[] = {
        {"plain prose about --password flags\n", "plain prose about --password flags\n", 0},
        {"## Commands\nmysql --password hunter2 db\n",
         "## Commands\nmysql --password <redacted> db\n", 1},
        {"Run `curl --token=abc123` first", "Run `curl --token=<redacted>` first", 1},
        {"Use `--password <password>` here", "Use `--password <password>` here", 0},
        {"```\nexport GITHUB_TOKEN=ghp_aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n```\n",
         "```\nexport GITHUB_TOKEN=<redacted>\n```\n", 1},
        {"no newline", "no newline", 0},
        {"", "", 0},

        /* Code is judged a command at a time, so tools and keys vouch for values. */
        {"## Commands\ndocker login -u a -p hunter2\n",
         "## Commands\ndocker login -u a -p <redacted>\n", 1},
        {"Run `htpasswd -b f user hunter2` once", "Run `htpasswd -b f user <redacted>` once", 1},
        {"```\ncurl -d '{\"password\": \"hunter2\"}' https://x\n```\n",
         "```\ncurl -d '{\"password\": \"<redacted>\"}' https://x\n```\n", 1},
        {"## Commands\ncurl -H 'Authorization: Bearer abc123' https://x\n",
         "## Commands\ncurl -H 'Authorization: <redacted>' https://x\n", 1},
        {"## Commands\nx --password 'two words'\n", "## Commands\nx --password '<redacted>'\n", 1},
        {"## Commands\necho hunter2 | sudo -S apt update\n",
         "## Commands\necho <redacted> | sudo -S apt update\n", 1},
        {"## Commands\nsudo -S ls <<< 'hunter2'\n", "## Commands\nsudo -S ls <<< '<redacted>'\n",
         1},
        {"## Commands\necho hi && sudo -S ls\n", "## Commands\necho hi && sudo -S ls\n", 0},
        {"## Commands\necho hi | `sudo -S ls`\n", "## Commands\necho hi | `sudo -S ls`\n", 0},

        /* References and placeholders name secrets without holding them. */
        {"## Commands\ncurl -H \"Authorization: Bearer $TOKEN\" x\n",
         "## Commands\ncurl -H \"Authorization: Bearer $TOKEN\" x\n", 0},
        {"## Commands\nexport PGPASSWORD=$PGPASSWORD\npsql --password \"$PW\"\n",
         "## Commands\nexport PGPASSWORD=$PGPASSWORD\npsql --password \"$PW\"\n", 0},
        {"Set `--password <password>`, then `--token=<token>`.",
         "Set `--password <password>`, then `--token=<token>`.", 0},
        {"## Commands\ngit log --author=bob\n", "## Commands\ngit log --author=bob\n", 0},

        /* A quote that never closes, or closes past a backtick, is a plain character. */
        {"## Commands\n# don't use -p here\n", "## Commands\n# don't use -p here\n", 0},
        {"## Commands\nx 'a `b' --token=t1\n", "## Commands\nx 'a `b' --token=<redacted>\n", 1},
        {"line\r\nnext", "line\nnext", 0},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct buf out = BUF_INIT;
        CHECK_INT(entry_scrub(cases[k].in, &out), cases[k].changed);
        CHECK_STR(out.ptr, cases[k].out);
        buf_free(&out);
    }
}

static void test_redact_values(void)
{
    struct strlist values = STRLIST_INIT;
    struct buf out = BUF_INIT;
    strlist_push(&values, "hunter2xyz");
    strlist_push(&values, "other-value");
    CHECK_INT(entry_redact("a hunter2xyz b other-value c hunter2xyz\n", &values, &out), 1);
    CHECK_STR(out.ptr, "a <redacted> b <redacted> c <redacted>\n");
    buf_reset(&out);
    CHECK_INT(entry_redact("## Commands\nmysql -psecret\n", &values, &out), 1);
    CHECK_STR(out.ptr, "## Commands\nmysql -p<redacted>\n");
    buf_reset(&out);
    CHECK_INT(entry_redact("nothing here\n", &values, &out), 0);
    CHECK_STR(out.ptr, "nothing here\n");
    strlist_free(&values);
    buf_free(&out);
}

static void test_flag_notes(void)
{
    static const struct {
        const char *why;
        const char *fine;
        const char *want; /* notes joined by | */
    } cases[] = {
        {"`-c` creates. `-z` gzips. `-f` names the file.", "tar::-f,-x,-z",
         "`-z` gzips.|`-f` names the file."},
        {"`-xzf` extracts a gzipped file. It needs `-C` elsewhere.", "tar::-f,-x,-z",
         "`-xzf` extracts a gzipped file."},
        {"`--no-ff` keeps a merge commit. More.", "git:merge:--no-ff",
         "`--no-ff` keeps a merge commit."},
        {"- `-a` archives.\n- `-v` lists.", "rsync::-a,-v", "`-a` archives.|`-v` lists."},
        {"`-list` prints entries. `-v` adds detail.", "foo::-keystore,-list,-v",
         "`-list` prints entries.|`-v` adds detail."},
        {"Nothing named here.", "git:merge:--no-ff", ""},
        {"`-a` archives.", NULL, ""},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct buf body = BUF_INIT, got = BUF_INIT;
        struct strlist notes = STRLIST_INIT;
        buf_printf(&body, "## Goal\nG\n\n## Why these flags\n%s\n\n## Gotchas\nX\n", cases[k].why);
        entry_flag_notes(body.ptr, cases[k].fine, &notes);
        for (size_t m = 0; m < notes.n; m++)
            buf_printf(&got, "%s%s", m ? "|" : "", notes.v[m]);
        CHECK_STR(buf_str(&got), cases[k].want);
        strlist_free(&notes);
        buf_free(&body);
        buf_free(&got);
    }
    struct strlist none = STRLIST_INIT;
    entry_flag_notes("## Goal\nG\n", "rsync::-a", &none);
    CHECK_INT(none.n, 0);
}

/* Each variation's commands and text, as a card reads them. */
static void read_variations(const char *body, struct buf *out)
{
    struct strlist commands = STRLIST_INIT, texts = STRLIST_INIT;
    entry_variations(body, &commands, &texts);
    join(&commands, out);
    buf_putc(out, ';');
    join(&texts, out);
    strlist_free(&commands);
    strlist_free(&texts);
}

/* Every accepted form maps to the stored one, which maps to itself. */
static void test_body_stored(void)
{
    static const struct {
        const char *body;
        const char *want;
        int same; /* a card reads the variations as before */
    } cases[] = {
        {"", "", 1},
        {"## Goal\nG\n", "## Goal\nG\n", 1},
        {"## Goal\nG\n\n## Commands\ngit x\ngit y\n\n## Gotchas\nZ\n",
         "## Goal\nG\n\n## Commands\n```sh\ngit x\ngit y\n```\n\n## Gotchas\nZ\n", 1},
        {"## Commands\ngit x\n", "## Commands\n```sh\ngit x\n```\n", 1},
        {"## Commands\n```\ngit x\n```\n\n  ```bash\ngit y\n```\n",
         "## Commands\n```sh\ngit x\n```\n\n  ```bash\ngit y\n```\n", 1},
        {"## Commands\n\n## Gotchas\nZ\n", "## Commands\n\n## Gotchas\nZ\n", 1},

        /* A variation headed by its command takes its first sentence as a title. */
        {"## Variations\n\n### git fetch\nMerge it back. Then push.\n\n`-m` sets it.\n\n"
         "- Fails when stale.\n",
         "## Variations\n\n### Merge it back\n\n```sh\ngit fetch\n```\n\nThen push.\n\n"
         "`-m` sets it.\n\n- Fails when stale.\n",
         1},
        {"## Variations\n### tar -x\nWhy unpack?\n### Peek\n```\ntar -t\n```\nLists.\n"
         "```\nnot the command\n```\n## Gotchas\n- Z\n",
         "## Variations\n### Why unpack?\n\n```sh\ntar -x\n```\n\n### Peek\n```sh\ntar -t\n```\n"
         "Lists.\n```\nnot the command\n```\n## Gotchas\n- Z\n",
         1},
        {"## Variations\n### x\nOne\ntwo. Three\nfour.\n",
         "## Variations\n### One two\n\n```sh\nx\n```\n\nThree four.\n", 1},

        /* A title that is all the text drops its period, and with no sentence the command is the
           title. */
        {"## Variations\nBefore.\n```\n### fenced\n```\n### a\nA.\n",
         "## Variations\nBefore.\n```\n### fenced\n```\n### A\n\n```sh\na\n```\n", 0},
        {"## Variations\n### `git log -<n>`\n",
         "## Variations\n### `git log -<n>`\n\n```sh\ngit log -<n>\n```\n", 0},
        {"## Variations\n### a -b\n\n- Watch out.\n",
         "## Variations\n### `a -b`\n\n```sh\na -b\n```\n\n- Watch out.\n", 0},
        {"## Variations\n### \nText.\n", "## Variations\n### \nText.\n", 1},
        {"## Variations\nProse alone.\n", "## Variations\nProse alone.\n", 1},

        /* See also links each entry it names, relative to the entry's directory. */
        {"## See also\n- git/x\n* [[git/y]]\n- [[git/z|Zed]], for z\n- [Merge](../git/merge.md) "
         "too\n- `git/w`.\n- [[git/v]\n- [V](git/v)\n- [V] git/v\n\nNot an item.\n- https://x\n",
         "## See also\n- [git/x](../git/x.md)\n- [git/y](../git/y.md)\n- [Zed](../git/z.md), for "
         "z\n- [Merge](../git/merge.md) too\n- [git/w](../git/w.md).\n- [[git/v]\n"
         "- [V](../git/v.md)\n- [V] git/v\n\nNot an item.\n- https://x\n",
         1},
        {"## See also\r\n- ./git/x.md\r\n- [x](/git/y.md)\r\n- [x](y)\r\n",
         "## See also\r\n- [git/x](../git/x.md)\r\n- [x](../git/y.md)\r\n- [x](y)\r\n", 1},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct buf out = BUF_INIT, again = BUF_INIT, before = BUF_INIT, after = BUF_INIT;
        entry_body_stored(cases[k].body, &out);
        CHECK_STR(buf_str(&out), cases[k].want);
        entry_body_stored(cases[k].want, &again);
        CHECK_STR(buf_str(&again), cases[k].want);
        read_variations(cases[k].body, &before);
        read_variations(cases[k].want, &after);
        if (cases[k].same)
            CHECK_STR(buf_str(&after), buf_str(&before));
        buf_free(&out);
        buf_free(&again);
        buf_free(&before);
        buf_free(&after);
    }
}

static void test_see_also(void)
{
    struct strlist ids = STRLIST_INIT;
    struct buf got = BUF_INIT;
    entry_see_also("## Goal\nG\n## See also\n- git/x\n- [[git/y]]\n- [Y](../git/y.md)\n- prose\n",
                   &ids);
    join(&ids, &got);
    CHECK_STR(got.ptr, "git/x|git/y");
    strlist_free(&ids);
    entry_see_also("## Goal\nG\n", &ids);
    CHECK_INT(ids.n, 0);
    buf_free(&got);
}

/* tags holds each tool as a tag, then the tags a person added. */
static void test_normalize(void)
{
    static const char text[] = "---\n"
                               "id: python3/serve\n"
                               "tools: [python3, http.server, 2]\n"
                               "tags:\n"
                               "  - web\n"
                               "  - python3\n"
                               "signatures: [python3]\n"
                               "---\n"
                               "## Commands\n"
                               "python3 -m http.server\n"
                               "\n"
                               "## Variations\n"
                               "### mysql --password hunter2 -h <host>\n"
                               "Log in first.\n";
    struct entry e;
    struct buf err = BUF_INIT, got = BUF_INIT, first = BUF_INIT, second = BUF_INIT;
    CHECK_INT(entry_parse(text, &e, &err), 0);

    /* A command moved out of a heading is judged as code. */
    CHECK_INT(entry_normalize(&e), 1);
    join(&e.tags, &got);
    CHECK_STR(got.ptr, "python3|http-server|web");
    entry_text(&e, &first);
    CHECK_STR(first.ptr, "---\n"
                         "id: python3/serve\n"
                         "tools: [python3, http.server, 2]\n"
                         "tags: [python3, http-server, web]\n"
                         "signatures: [python3]\n"
                         "---\n"
                         "## Commands\n"
                         "```sh\n"
                         "python3 -m http.server\n"
                         "```\n"
                         "\n"
                         "## Variations\n"
                         "### Log in first\n"
                         "\n"
                         "```sh\n"
                         "mysql --password <redacted> -h <host>\n"
                         "```\n");
    CHECK_INT(entry_normalize(&e), 0);
    entry_text(&e, &second);
    CHECK_STR(second.ptr, first.ptr);
    entry_free(&e);

    /* No tools and no tags add no tags line. */
    CHECK_INT(entry_parse("---\nid: x\n---\n## Goal\nG\n", &e, &err), 0);
    CHECK_INT(entry_normalize(&e), 0);
    CHECK(strstr(e.front, "tags") == NULL);
    entry_free(&e);
    buf_free(&err);
    buf_free(&got);
    buf_free(&first);
    buf_free(&second);
}

static void test_split(void)
{
    static const char one[] = "---\nid: a/b\n---\n## Goal\nx\n";
    static const struct {
        const char *in;
        size_t n;
        const char *first, *last;
    } cases[] = {
        {"", 0, NULL, NULL},
        {"NONE\n", 0, NULL, NULL},
        {one, 1, one, one},
        {"Here they are.\n```markdown\n---\nid: a/b\n---\n## Goal\nx\n---\ntools: [c]\n"
         "id: c/d\n---\n## Goal\ny\n```\n",
         2, "---\nid: a/b\n---\n## Goal\nx\n", "---\ntools: [c]\nid: c/d\n---\n## Goal\ny\n"},
        {"---\nid: a/b\n---\n## Goal\nx\n\n---\n\nmore prose\n", 1, NULL, NULL},
        {"---\nid: a/b\n---\n## Commands\n```\n---\nid: c/d\n```\n", 1, NULL, NULL},
        {"---\r\nid: a/b\r\n---\r\n## Goal\r\n---\r\nid: c/d\r\n", 2,
         "---\r\nid: a/b\r\n---\r\n## Goal\r\n", "---\r\nid: c/d\r\n"},
        {"---\nid: a/b\n", 1, "---\nid: a/b\n", NULL},
        {"---\nid: a/b\n---\nbody\n--- \nscope: x\n", 2, NULL, "--- \nscope: x\n"},
        {"---\nid: a/b\n---\nbody\n---\nId: x\n", 1, NULL, NULL},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct strlist parts = STRLIST_INIT;
        entry_split(cases[k].in, &parts);
        CHECK_INT(parts.n, cases[k].n);
        if (cases[k].first && parts.n)
            CHECK_STR(parts.v[0], cases[k].first);
        if (cases[k].last && parts.n)
            CHECK_STR(parts.v[parts.n - 1], cases[k].last);
        strlist_free(&parts);
    }

    char text[] = "## Goal\n```\ncode\n```\n```\n";
    entry_drop_stray_fence(text);
    CHECK_STR(text, "## Goal\n```\ncode\n```\n");
}

static void test_sentences(void)
{
    static const struct {
        const char *in;
        int count;
        const char *want;
    } cases[] = {
        {"One. Two. Three.", 2, "One. Two."},
        {"One. Two. Three.", 1, "One."},
        {"Only one", 2, "Only one"},
        {"Ask! Why? Now.", 2, "Ask! Why?"},
        {"Use `git log .` here. Next. Last.", 2, "Use `git log .` here. Next."},
        {"Tools, e.g. git, i.e. this. Next. Last.", 2, "Tools, e.g. git, i.e. this. Next."},
        {"Version 1.2 ships. Next. Last.", 2, "Version 1.2 ships. Next."},
        {"", 2, ""},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        char *got = entry_sentences(cases[k].in, cases[k].count);
        CHECK_STR(got, cases[k].want);
        free(got);
    }
}

static void test_flag_note(void)
{
    static const struct {
        const char *why;
        const char *fine;
        const char *flag; /* NULL when no flag qualifies */
        const char *text;
    } cases[] = {
        {"`--no-ff` keeps a merge commit. Without it the feature vanishes. Third.", NULL, "--no-ff",
         "`--no-ff` keeps a merge commit. Without it the feature vanishes."},
        {"First sentence. `-r` drops quotes. Then more. And more.", NULL, "-r",
         "`-r` drops quotes. Then more."},
        {"`-a` archives.\n\n`--delete` removes extras. It is dangerous.", "rsync::--delete,-a",
         "-a", "`-a` archives."},
        {"`-a` archives.\n\n`--delete` removes extras. It is dangerous.", "rsync::--delete",
         "--delete", "`--delete` removes extras. It is dangerous."},
        {"`-a` archives.", "rsync::--delete", "-a", "`-a` archives."},
        {"`-C` unpacks elsewhere.\n\n`-xzf` extracts.", "tar::-f,-x,-z", "-xzf",
         "`-xzf` extracts."},
        {"`-5` prints five lines.", "head::-n", "-5", "`-5` prints five lines."},
        {"Stays visible in `git log --graph` later. Nothing else.", NULL, NULL, NULL},
        {"Stays visible in `git log --graph` later. Nothing else.", "git:log:--graph", "--graph",
         "Stays visible in `git log --graph` later. Nothing else."},
        {"- `--force`: overwrite.\n- `--dry-run`: only report.", "x::--dry-run", "--dry-run",
         "`--dry-run`: only report."},
        {"--bare forces it. **--mirror** implies that.", "git:clone:--mirror", "--mirror",
         "**--mirror** implies that."},
        {"Wrapped over\ntwo lines, `--color=auto` sets it.", NULL, "--color",
         "Wrapped over two lines, `--color=auto` sets it."},
        {"```\n--inside a fence\n```\nNo flag carries meaning.", NULL, NULL, NULL},
        {"None carries meaning.", "git:status", NULL, NULL},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct buf body = BUF_INIT;
        struct flag_note note;
        buf_printf(&body, "## Goal\nG\n\n## Why these flags\n%s\n\n## Gotchas\nX\n", cases[k].why);
        int rc = entry_flag_note(body.ptr, cases[k].fine, &note);
        CHECK_INT(rc, cases[k].flag ? 0 : 1);
        CHECK_STR(note.flag, cases[k].flag);
        CHECK_STR(note.why, cases[k].text);
        flag_note_free(&note);
        buf_free(&body);
    }

    struct flag_note none;
    CHECK_INT(entry_flag_note("## Goal\nG\n", NULL, &none), 1);
    flag_note_free(&none);
}

static void test_command(void)
{
    static const struct {
        const char *commands;
        const char *flag;
        const char *want;
    } cases[] = {
        {"git merge --no-ff main\n", "--no-ff", "git merge --no-ff main"},
        {"git fetch\ngit merge --no-ff main\n", "--no-ff", "git merge --no-ff main"},
        {"git pull --rebase x\ngrep -r y\n", "-r", "grep -r y"},
        {"git pull --rebase x\n", "-r", "git pull --rebase x"},
        {"# a comment\n\n```sh\njq -r .a\n```\n", NULL, "jq -r .a"},
        {"run it --color=auto\n", "--color", "run it --color=auto"},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct buf body = BUF_INIT;
        buf_printf(&body, "## Commands\n%s\n## Gotchas\nX\n", cases[k].commands);
        char *got = entry_command(body.ptr, cases[k].flag);
        CHECK_STR(got, cases[k].want);
        free(got);
        buf_free(&body);
    }
    CHECK(entry_command("## Goal\nG\n", NULL) == NULL);
    CHECK(entry_command("## Commands\n\n## Gotchas\nG\n", "-x") == NULL);
}

/* A variation is headed by its command, or titled with its commands in a fence right under it. */
static void test_variations(void)
{
    static const struct {
        const char *section;
        const char *commands; /* joined by | */
        const char *texts;
    } cases[] = {
        {"### `git merge --squash <b>`\nOne commit.\nNo merge.\n", "git merge --squash <b>",
         "One commit. No merge."},
        {"### Squash a branch\n\n```sh\ngit merge --squash <b>\n\n  git commit\n```\n\nOne.\n",
         "git merge --squash <b>\n  git commit", "Squash a branch. One."},
        {"### Why not?\n```\nx\n```\nBecause.\n", "x", "Why not? Because."},
        {"### Title alone\n```\nx\n```\n", "x", "Title alone"},
        {"### Run a fake `claude`\n```\nx\n```\n", "x", "Run a fake `claude`"},
        {"### `a` then `b`\nT.\n", "`a` then `b`", "T."},
        {"### tar -x\nUnpack:\n```\n### inside a fence\n```\n### tar -t\n", "tar -x|tar -t",
         "Unpack: ``` ### inside a fence ```|"},
        {"Before any.\n```\n### fenced\n```\n### a\nA.\n", "a", "A."},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct strlist commands = STRLIST_INIT, texts = STRLIST_INIT;
        struct buf body = BUF_INIT, got = BUF_INIT, gtexts = BUF_INIT;
        buf_printf(&body, "## Goal\nG\n## Variations\n%s", cases[k].section);
        entry_variations(body.ptr, &commands, &texts);
        join(&commands, &got);
        join(&texts, &gtexts);
        CHECK_STR(got.ptr, cases[k].commands);
        CHECK_STR(gtexts.ptr, cases[k].texts);
        strlist_free(&commands);
        strlist_free(&texts);
        buf_free(&body);
        buf_free(&got);
        buf_free(&gtexts);
    }

    /* Every command a titled variation holds is one of the entry's commands. */
    struct strlist all = STRLIST_INIT;
    struct buf got = BUF_INIT;
    entry_commands("## Commands\ngit merge <b>\n## Variations\n### Squash\n```\n"
                   "git merge --squash <b>\n# then\ngit commit\n```\nOne.\n",
                   &all);
    join(&all, &got);
    CHECK_STR(got.ptr, "git merge <b>|git merge --squash <b>|git commit");
    strlist_free(&all);
    buf_free(&got);
}

void suite_entry(void)
{
    RUN(test_parse);
    RUN(test_parse_forms);
    RUN(test_check);
    RUN(test_check_body);
    RUN(test_validators);
    RUN(test_set);
    RUN(test_sections);
    RUN(test_scrub);
    RUN(test_redact_values);
    RUN(test_split);
    RUN(test_sentences);
    RUN(test_flag_note);
    RUN(test_flag_notes);
    RUN(test_body_stored);
    RUN(test_see_also);
    RUN(test_normalize);
    RUN(test_command);
    RUN(test_variations);
}
