#include "test.h"

#include "card.h"

static const char tar_entry[] =
    "---\n"
    "id: tar/create-archive\n"
    "tools: [tar]\n"
    "signatures: [\"tar::-c,-f,-z\", \"tar::-f,-x,-z\"]\n"
    "verified: 2026-11-07\n"
    "---\n"
    "## Goal\nPack a directory. Keep paths relative. Third.\n\n"
    "## Commands\ntar -czf <archive>.tgz <dir>\n\n"
    "## Why these flags\n"
    "`-c` creates. `-z` gzips. `-f` names the archive. `-x` extracts.\n\n"
    "## Gotchas\nIt overwrites.\n\n"
    "## Variations\n\n"
    "### `tar -xzf <archive>.tgz`\nExtracts\ninstead.\n\n"
    "### tar -tzf <archive>.tgz\n";

static const char make_entry[] = "---\n"
                                 "id: make/build\n"
                                 "tools: [make]\n"
                                 "signatures: [\"make::-j\"]\n"
                                 "scope: app\n"
                                 "---\n"
                                 "## Goal\nBuild it.\n\n"
                                 "## Commands\n```sh\nmake -j8\n```\n\n"
                                 "## Why these flags\nNothing special.\n\n"
                                 "## Gotchas\nNone.\n";

static const char titled_entry[] =
    "---\nid: tar/create-archive\ntools: [tar]\n---\n"
    "## Goal\nPack.\n\n## Commands\ntar -czf a d\n\n## Why these flags\n`-t` lists.\n\n"
    "## Gotchas\nNone.\n\n## Variations\n\n### List an archive\n\n```\ncd <dir>\ntar -tzf "
    "a\n```\n\n"
    "Nothing unpacks.\n";

#define TAR_HEAD      "# tar/create-archive\n"
#define TAR_NOTES_CZF "\n- `-c` creates.\n- `-z` gzips.\n- `-f` names the archive.\n"
#define TAR_GOTCHAS   "\n## Gotchas\n\nIt overwrites.\n"
#define TAR_FOOT      "\n> global, verified 2026-11-07\n"

static void test_views(void)
{
    static const struct {
        const char *entry;
        enum card_kind kind;
        const char *fine;
        const char *want;
    } cases[] = {
        /* No signature: the goal, the commands, the notes for their flags, the gotchas. */
        {tar_entry, CARD_QUERY, NULL,
         TAR_HEAD "\nPack a directory. Keep paths relative.\n\n```\ntar -czf <archive>.tgz <dir>\n"
                  "```\n" TAR_NOTES_CZF TAR_GOTCHAS TAR_FOOT},
        /* A variation that fits the signature stands in for the goal and the commands. */
        {tar_entry, CARD_QUERY, "tar::-f,-x,-z",
         TAR_HEAD
         "\nVariation: Extracts instead.\n\n```\ntar -xzf <archive>.tgz\n```\n\n"
         "- `-z` gzips.\n- `-f` names the archive.\n- `-x` extracts.\n" TAR_GOTCHAS TAR_FOOT},
        /* One with no text keeps the goal. */
        {tar_entry, CARD_QUERY, "tar::-f,-t,-z",
         TAR_HEAD "\nPack a directory. Keep paths relative.\n\n```\ntar -tzf <archive>.tgz\n```\n\n"
                  "- `-z` gzips.\n- `-f` names the archive.\n" TAR_GOTCHAS TAR_FOOT},
        /* An extra flag still fits Commands better than a variation missing one. */
        {tar_entry, CARD_FLAGS, "tar::-c,-f,-v,-z",
         TAR_HEAD "\n```\ntar -czf <archive>.tgz <dir>\n```\n" TAR_NOTES_CZF TAR_FOOT},
        /* A signature of another tool fits nothing, so the notes are the commands' own. */
        {tar_entry, CARD_FLAGS, "git:merge",
         TAR_HEAD "\n```\ntar -czf <archive>.tgz <dir>\n```\n" TAR_NOTES_CZF TAR_FOOT},
        /* Without a note to give, why gives the goal; fenced commands keep their fence. */
        {make_entry, CARD_FLAGS, "make::-j",
         "# make/build\n\n```sh\nmake -j8\n```\n\nBuild it.\n\n> project app\n"},
        {make_entry, CARD_FULL, NULL,
         "# make/build\n\n## Goal\nBuild it.\n\n## Commands\n```sh\nmake -j8\n```\n\n"
         "## Why these flags\nNothing special.\n\n## Gotchas\nNone.\n\n> project app\n"},
        /* A titled variation shows its title and every command its fence holds. */
        {titled_entry, CARD_QUERY, "tar::-f,-t,-z",
         TAR_HEAD "\nVariation: List an archive. Nothing unpacks.\n\n```\ncd <dir>\ntar -tzf a\n"
                  "```\n\n- `-t` lists.\n\n## Gotchas\n\nNone.\n\n> global\n"},
        {"---\nid: a/b\ntools: [a]\n---\n## Goal\nG.\n", CARD_QUERY, "a::-x",
         "# a/b\n\nG.\n\n> global\n"},
    };
    for (size_t k = 0; k < ARRAY_LEN(cases); k++) {
        struct entry e;
        struct buf out = BUF_INIT, err = BUF_INIT;
        CHECK_INT(entry_parse(cases[k].entry, &e, &err), 0);
        card_render(&e, cases[k].kind, cases[k].fine, &out);
        if (strcmp(buf_str(&out), cases[k].want) != 0)
            test_fail(__FILE__, __LINE__, "case %zu:\n%s\nwant:\n%s", k, buf_str(&out),
                      cases[k].want);
        entry_free(&e);
        buf_free(&out);
        buf_free(&err);
    }
}

void suite_card(void)
{
    RUN(test_views);
}
