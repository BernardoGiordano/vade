#include "test.h"

#include "capture.h"
#include "kb.h"
#include "logdb.h"
#include "mcp.h"

#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#define META                                                                                       \
    "\"_meta\": {\"io.modelcontextprotocol/protocolVersion\": \"2026-07-28\","                     \
    " \"io.modelcontextprotocol/clientCapabilities\": {}}"

#define ERR(id, code, msg)                                                                         \
    "{\"jsonrpc\":\"2.0\",\"id\":" id ",\"error\":{\"code\":" code ",\"message\":\"" msg "\"}}"

struct exchange {
    const char *in;
    const char *want; /* the whole reply; "" for none */
    const char *has;  /* or a part of it */
};

static void run(struct mcp *m, const struct exchange *cases, size_t n)
{
    struct buf reply = BUF_INIT;
    for (size_t k = 0; k < n; k++) {
        mcp_handle(m, cases[k].in, &reply);
        if (cases[k].want)
            CHECK_STR(buf_str(&reply), cases[k].want);
        if (cases[k].has && !strstr(buf_str(&reply), cases[k].has))
            test_fail(__FILE__, __LINE__, "case %zu: '%s' not in %s", k, cases[k].has,
                      buf_str(&reply));
    }
    buf_free(&reply);
}

static void test_protocol(void)
{
    static const struct exchange cases[] = {
        {"nope", ERR("null", "-32700", "Parse error"), NULL},
        {"[{\"jsonrpc\": \"2.0\", \"id\": 1, \"method\": \"ping\"}]",
         ERR("null", "-32600", "Invalid Request: batches are not supported"), NULL},
        {"{\"jsonrpc\": \"2.0\", \"method\": \"notifications/initialized\"}", "", NULL},
        {"{\"jsonrpc\": \"2.0\", \"id\": null, \"method\": \"ping\"}", "", NULL},
        {"{\"jsonrpc\": \"2.0\", \"id\": 5, \"result\": {}}", "", NULL},
        {"{\"jsonrpc\": \"2.0\", \"id\": 5}", ERR("5", "-32600", "Invalid Request: no method"),
         NULL},
        {"{\"jsonrpc\": \"1.0\", \"id\": 5, \"method\": \"ping\"}",
         ERR("5", "-32600", "Invalid Request"), NULL},
        {"{\"id\": 5, \"method\": \"ping\"}", ERR("5", "-32600", "Invalid Request"), NULL},
        {"{\"jsonrpc\": \"2.0\", \"id\": {\"a\": 1}, \"method\": \"ping\"}",
         ERR("null", "-32600", "Invalid Request"), NULL},
        {"{\"jsonrpc\": \"2.0\", \"id\": 1.5, \"method\": \"ping\"}",
         ERR("null", "-32600", "Invalid Request"), NULL},
        {"{\"jsonrpc\": \"2.0\", \"id\": 5, \"method\": 3}", ERR("5", "-32600", "Invalid Request"),
         NULL},
        {"{\"jsonrpc\": \"2.0\", \"id\": \"x\\\"y\", \"method\": \"ping\"}",
         "{\"jsonrpc\":\"2.0\",\"id\":\"x\\\"y\",\"result\":{}}", NULL},
        {"{\"jsonrpc\": \"2.0\", \"id\": 1, \"method\": \"tools/list\", \"params\": [1]}",
         ERR("1", "-32602", "params must be an object"), NULL},
        {"{\"jsonrpc\": \"2.0\", \"id\": 1, \"method\": \"resources/list\"}",
         ERR("1", "-32601", "Method not found: resources/list"), NULL},

        /* The handshake of the revisions before 2026-07-28. */
        {"{\"jsonrpc\": \"2.0\", \"id\": 1, \"method\": \"initialize\", \"params\":"
         " {\"protocolVersion\": \"2025-06-18\", \"capabilities\": {},"
         " \"clientInfo\": {\"name\": \"t\", \"version\": \"1\"}}}",
         NULL,
         "\"result\":{\"protocolVersion\":\"2025-06-18\","
         "\"capabilities\":{\"tools\":{\"listChanged\":false}},"
         "\"serverInfo\":{\"name\":\"vade\",\"title\":\"vade\",\"version\":\"0.1.0\"},"
         "\"instructions\":\"vade is the user's handbook"},
        {"{\"jsonrpc\": \"2.0\", \"id\": 1, \"method\": \"initialize\", \"params\":"
         " {\"protocolVersion\": \"2099-01-01\"}}",
         NULL, "\"protocolVersion\":\"2025-11-25\""},
        {"{\"jsonrpc\": \"2.0\", \"id\": 1, \"method\": \"initialize\", \"params\":"
         " {\"protocolVersion\": \"2026-07-28\"}}",
         NULL, "\"protocolVersion\":\"2025-11-25\""},
        {"{\"jsonrpc\": \"2.0\", \"id\": 1, \"method\": \"initialize\"}", NULL,
         "\"protocolVersion\":\"2025-11-25\""},
        {"{\"jsonrpc\": \"2.0\", \"id\": 2, \"method\": \"tools/list\"}", NULL,
         "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":[{\"name\":\"vade_lookup\""},
        {"{\"jsonrpc\": \"2.0\", \"id\": 2, \"method\": \"tools/list\"}", NULL,
         "\"name\":\"vade_list\""},
        {"{\"jsonrpc\": \"2.0\", \"id\": 2, \"method\": \"tools/list\", \"params\":"
         " {\"cursor\": \"x\"}}",
         ERR("2", "-32602", "invalid cursor"), NULL},

        /* The stateless revision. */
        {"{\"jsonrpc\": \"2.0\", \"id\": 3, \"method\": \"server/discover\", \"params\": {" META
         "}}",
         NULL,
         "\"result\":{\"resultType\":\"complete\",\"supportedVersions\":[\"2026-07-28\","
         "\"2025-11-25\",\"2025-06-18\",\"2025-03-26\",\"2024-11-05\"],"
         "\"capabilities\":{\"tools\":{\"listChanged\":false}}"},
        {"{\"jsonrpc\": \"2.0\", \"id\": 3, \"method\": \"server/discover\", \"params\": {" META
         "}}",
         NULL,
         "\"ttlMs\":3600000,\"cacheScope\":\"private\",\"_meta\":{"
         "\"io.modelcontextprotocol/serverInfo\":{\"name\":\"vade\""},
        {"{\"jsonrpc\": \"2.0\", \"id\": 3, \"method\": \"server/discover\"}",
         ERR("3", "-32602", "server/discover needs _meta io.modelcontextprotocol/protocolVersion"),
         NULL},
        {"{\"jsonrpc\": \"2.0\", \"id\": 4, \"method\": \"tools/list\", \"params\": {" META "}}",
         NULL, "\"resultType\":\"complete\",\"ttlMs\":3600000,\"cacheScope\":\"private\"}}"},
        {"{\"jsonrpc\": \"2.0\", \"id\": 4, \"method\": \"tools/list\", \"params\": {\"_meta\":"
         " {\"io.modelcontextprotocol/protocolVersion\": \"2026-07-28\"}}}",
         ERR("4", "-32602", "_meta needs io.modelcontextprotocol/clientCapabilities, an object"),
         NULL},
        {"{\"jsonrpc\": \"2.0\", \"id\": 5, \"method\": \"tools/list\", \"params\": {\"_meta\":"
         " {\"io.modelcontextprotocol/protocolVersion\": \"1900-01-01\"}}}",
         "{\"jsonrpc\":\"2.0\",\"id\":5,\"error\":{\"code\":-32022,"
         "\"message\":\"Unsupported protocol version\",\"data\":{\"supported\":[\"2026-07-28\","
         "\"2025-11-25\",\"2025-06-18\",\"2025-03-26\",\"2024-11-05\"],"
         "\"requested\":\"1900-01-01\"}}}",
         NULL},
        {"{\"jsonrpc\": \"2.0\", \"id\": 5, \"method\": \"ping\", \"params\": {\"_meta\":"
         " {\"io.modelcontextprotocol/protocolVersion\": 7}}}",
         NULL, "\"requested\":\"7\""},

        /* tools/call shapes. */
        {"{\"jsonrpc\": \"2.0\", \"id\": 6, \"method\": \"tools/call\"}",
         ERR("6", "-32602", "tools/call needs params.name, a string"), NULL},
        {"{\"jsonrpc\": \"2.0\", \"id\": 6, \"method\": \"tools/call\", \"params\":"
         " {\"name\": \"vade_lookup\", \"arguments\": [\"git\"]}}",
         ERR("6", "-32602", "params.arguments must be an object"), NULL},
        {"{\"jsonrpc\": \"2.0\", \"id\": 6, \"method\": \"tools/call\", \"params\":"
         " {\"name\": \"rm_rf\"}}",
         ERR("6", "-32602", "Unknown tool: rm_rf"), NULL},
        {"{\"jsonrpc\": \"2.0\", \"id\": 6, \"method\": \"tools/call\", \"params\":"
         " {\"name\": \"vade_lookup\", \"arguments\": {\"query\": \"  \"}}}",
         "{\"jsonrpc\":\"2.0\",\"id\":6,\"result\":{\"content\":[{\"type\":\"text\","
         "\"text\":\"vade_lookup needs query, a non-empty string, and takes full, a "
         "boolean.\"}],\"isError\":true}}",
         NULL},
        {"{\"jsonrpc\": \"2.0\", \"id\": 6, \"method\": \"tools/call\", \"params\":"
         " {\"name\": \"vade_lookup\", \"arguments\": null}}",
         NULL, "needs query, a non-empty string, and"},
        {"{\"jsonrpc\": \"2.0\", \"id\": 6, \"method\": \"tools/call\", \"params\":"
         " {\"name\": \"vade_list\", \"arguments\": {\"tool\": 3}}, \"x\": 1}",
         NULL, "vade_list takes tool, a string, or no arguments.\"}],\"isError\":true}"},
        {"{\"jsonrpc\": \"2.0\", \"id\": 6, \"method\": \"tools/call\", \"params\":"
         " {\"name\": \"vade_list\", " META "}}",
         NULL, "\"isError\":true,\"resultType\":\"complete\"}}"},
    };
    struct mcp m;
    struct buf err = BUF_INIT;
    test_home_begin();
    CHECK_INT(mcp_open(&m, NULL, &err), 0);
    run(&m, cases, ARRAY_LEN(cases));
    mcp_close(&m);
    buf_free(&err);
    test_home_end();
}

#define LOOKUP(q)                                                                                  \
    "{\"jsonrpc\": \"2.0\", \"id\": 1, \"method\": \"tools/call\", \"params\": {\"name\":"         \
    " \"vade_lookup\", \"arguments\": {\"query\": \"" q "\"}}}"
#define LOOKUP_FULL(q, full)                                                                       \
    "{\"jsonrpc\": \"2.0\", \"id\": 1, \"method\": \"tools/call\", \"params\": {\"name\":"         \
    " \"vade_lookup\", \"arguments\": {\"query\": \"" q "\", \"full\": " full "}}}"
#define LIST(args)                                                                                 \
    "{\"jsonrpc\": \"2.0\", \"id\": 1, \"method\": \"tools/call\", \"params\": {\"name\":"         \
    " \"vade_list\", \"arguments\": {" args "}}}"

static const char merge_entry[] = "---\n"
                                  "id: git/merge-branch\n"
                                  "tools: [git]\n"
                                  "aliases: [merge two branches, combine branches]\n"
                                  "signatures: [git:merge, git:merge:--no-ff]\n"
                                  "---\n"
                                  "## Goal\nKeep the branch's shape.\n\n"
                                  "## Commands\ngit merge --no-ff main\n\n"
                                  "## Why these flags\n`--no-ff` forces a merge commit.\n\n"
                                  "## Gotchas\n- `git merge --abort` backs out.\n";

static const char rebase_entry[] = "---\n"
                                   "id: git/rebase-autosquash\n"
                                   "tools: [git]\n"
                                   "aliases: [squash fixup commits]\n"
                                   "signatures: [\"git:rebase:--autosquash,-i\"]\n"
                                   "---\n"
                                   "## Goal\nFold fixups.\n\n"
                                   "## Commands\ngit rebase -i --autosquash main\n\n"
                                   "## Why these flags\n`--autosquash` orders them.\n\n"
                                   "## Gotchas\n`git rebase --abort`.\n";

static const char capture_entry[] = "---\n"
                                    "id: tshark/remote-capture\n"
                                    "tools: [tshark, ssh]\n"
                                    "signatures: [\"tshark::-Y,-r\"]\n"
                                    "---\n"
                                    "## Goal\nCapture remotely, read locally.\n\n"
                                    "## Commands\nssh host tcpdump -w - | tshark -r -\n\n"
                                    "## Why these flags\n`-w -` streams.\n\n"
                                    "## Gotchas\nFilter on the remote side.\n";

/* The index also lists an entry whose file is gone. */
static const char index_tsv[] = KB_INDEX_HEADER
    "\n"
    "git/ghost\tgit\t\tgit:ghost\n"
    "git/merge-branch\tgit\tmerge two branches|combine branches\tgit:merge|git:merge:--no-ff\n"
    "git/rebase-autosquash\tgit\tsquash fixup commits\tgit:rebase:--autosquash,-i\n"
    "tshark/remote-capture\ttshark|ssh\t\ttshark::-Y,-r\n";

static void test_tools(void)
{
    static const struct exchange none[] = {
        {LOOKUP("git merge"), NULL,
         "\"text\":\"There is no vade knowledge base yet; the user can start one with 'vade "
         "init'.\"}],\"isError\":true}"},
        {LIST(""), NULL, "There is no vade knowledge base yet"},
    };
    static const struct exchange empty[] = {
        {LIST(""), NULL, "\"text\":\"The knowledge base has no entries yet.\"}],\"isError\":false"},
    };
    static const struct exchange cases[] = {
        {LOOKUP("git merge --no-ff topic"), NULL,
         "\"text\":\"# git/merge-branch\\n\\n## Gotchas\\n\\n- `git merge --abort` backs out.\\n\\n"
         "## Commands\\n\\nKeep the branch's shape.\\n\\n```\\ngit merge --no-ff main\\n```\\n\\n"
         "- `--no-ff` forces a merge commit.\\n\\n> global\\n\""},
        {LOOKUP_FULL("git merge --no-ff topic", "true"), NULL,
         "\\n## Why these flags\\n`--no-ff` forces a merge commit.\\n"},
        {LOOKUP_FULL("git merge", "false"), NULL, "\\n## Gotchas\\n\\n- `git merge --abort`"},
        {LOOKUP_FULL("git merge", "\"yes\""), NULL, "takes full, a boolean."},
        {LOOKUP("git merge --squash topic"), NULL,
         "\"text\":\"No entry covers 'git merge --squash topic' exactly; this only matches on "
         "git:merge.\\n\\n# git/merge-branch"},
        {LOOKUP("git stash --keep-index"), NULL,
         "\"text\":\"No entry matches 'git stash --keep-index'.\\n\""},
        {LOOKUP("tshrak -r x"), NULL,
         "\"text\":\"No entry matches 'tshrak -r x'. Did you mean tshark?\\n\""},
        {LOOKUP("tshark capture remotely"), NULL, "\"text\":\"# tshark/remote-capture"},
        {LOOKUP("git:rebase:--autosquash,-i"), NULL, "# git/rebase-autosquash"},
        {LOOKUP("combine branches"), NULL, "# git/merge-branch"},
        {LOOKUP("fixups"), NULL, "# git/rebase-autosquash"},
        {LOOKUP("git"), NULL,
         "\"text\":\"Several entries match 'git':\\n  git/ghost  \\n"
         "  git/merge-branch  merge two branches\\n"
         "  git/rebase-autosquash  squash fixup commits\\nLook one up by its id to read it.\""},
        {LOOKUP("zebra quartz"), NULL,
         "\"text\":\"No entry matches 'zebra quartz'.\\n\"}],\"isError\":false"},
        {LOOKUP("git/ghost"), NULL, "git/ghost: cannot read "},
        {LIST(""), NULL,
         "\"text\":\"4 entries:\\n  git/ghost:\\n  git/merge-branch: merge two branches;"
         " combine branches\\n  git/rebase-autosquash: squash fixup commits\\n"
         "  tshark/remote-capture:\\n\""},
        {LIST("\"tool\": \"ssh\""), NULL,
         "\"text\":\"1 entry involves 'ssh':\\n  tshark/remote-capture:\\n\""},
        {LIST("\"tool\": \"git\""), NULL, "\"text\":\"3 entries involve 'git':\\n"},
        {LIST("\"tool\": \"\""), NULL, "4 entries:"},
        {LIST("\"tool\": \"nope\""), NULL, "\"text\":\"No entry involves 'nope'.\""},
    };
    static const struct exchange project[] = {
        {LOOKUP("git merge --no-ff topic"), NULL, "This project merges through a queue."},
        {LIST("\"tool\": \"git\""), NULL, "  git/merge-branch (project): merge in this repo\\n"},
    };
    struct mcp m;
    struct buf err = BUF_INIT, dir = BUF_INIT;
    const char *home = test_home_begin();

    CHECK_INT(mcp_open(&m, home, &err), 0);
    run(&m, none, ARRAY_LEN(none));
    mkdir("kb", 0755);
    run(&m, empty, ARRAY_LEN(empty));

    test_file("kb/git/merge-branch.md", merge_entry);
    test_file("kb/git/rebase-autosquash.md", rebase_entry);
    test_file("kb/tshark/remote-capture.md", capture_entry);
    test_file("kb/index.tsv", index_tsv);
    run(&m, cases, ARRAY_LEN(cases));
    mcp_close(&m);

    /* A project base shadows the global entry of the same id. */
    buf_printf(&dir, "%s/app", home);
    test_file("app/.vade/kb/git/merge-branch.md",
              "---\nid: git/merge-branch\ntools: [git]\naliases: [merge in this repo]\n"
              "signatures: [git:merge]\n---\n## Goal\nThis project merges through a queue.\n\n"
              "## Commands\ngh pr merge --auto\n\n## Why these flags\n`--auto` waits.\n\n"
              "## Gotchas\nNone.\n");
    CHECK_INT(mcp_open(&m, dir.ptr, &err), 0);
    run(&m, project, ARRAY_LEN(project));
    mcp_close(&m);

    /* A broken index is reported as a tool error. */
    test_file("kb/index.tsv", "garbage\n");
    CHECK_INT(mcp_open(&m, home, &err), 0);
    static const struct exchange broken[] = {{LIST(""), NULL, "\"text\":\"vade: "}};
    run(&m, broken, ARRAY_LEN(broken));
    mcp_close(&m);

    buf_free(&err);
    buf_free(&dir);
    test_home_end();
}

/*
 * A lookup that renders a card counts a lookup of that entry in log.db, and
 * leaves opened, the person's own reading, alone. Several matches and an id it
 * cannot read count nothing.
 */
static void test_counts_lookups(void)
{
    struct mcp m;
    struct buf err = BUF_INIT, reply = BUF_INIT;
    test_home_begin();
    mkdir("kb", 0755);
    test_file("kb/git/merge-branch.md", merge_entry);
    test_file("kb/git/rebase-autosquash.md", rebase_entry);
    test_file("kb/index.tsv", index_tsv);
    CHECK_INT(mcp_open(&m, NULL, &err), 0);

    mcp_handle(&m, LOOKUP("git merge --no-ff topic"), &reply);
    mcp_handle(&m, LOOKUP("git/merge-branch"), &reply);
    mcp_handle(&m, LOOKUP("git"), &reply);       /* several matches */
    mcp_handle(&m, LOOKUP("git/ghost"), &reply); /* its file is gone */
    mcp_close(&m);

    sqlite3 *db = NULL;
    long long n = 0, ts = 0;
    CHECK_INT(capture_open(&db, &err), 0);
    CHECK_INT(logdb_lookup_last(db, "git/merge-branch", &n, &ts, &err), 0);
    CHECK_INT(n, 2);
    CHECK(ts > 0);
    CHECK_INT(logdb_lookup_last(db, "git/rebase-autosquash", &n, &ts, &err), 1);
    CHECK_INT(logdb_lookup_last(db, "git/ghost", &n, &ts, &err), 1);
    CHECK_INT(logdb_open_last(db, "git/merge-branch", &ts, &err), 1);
    sqlite3_close(db);

    buf_free(&err);
    buf_free(&reply);
    test_home_end();
}

static void test_serve(void)
{
    struct mcp m;
    struct buf err = BUF_INIT;
    test_home_begin();
    CHECK_INT(mcp_open(&m, NULL, &err), 0);

    FILE *in = test_tmpfile(), *out = test_tmpfile();
    fputs("\n   \n{\"jsonrpc\": \"2.0\", \"id\": 1, \"method\": \"ping\"}\r\n", in);
    fputs("{\"jsonrpc\": \"2.0\", \"method\": \"notifications/initialized\"}\n", in);
    for (size_t k = 0; k < MCP_MAX_MESSAGE + 10; k++)
        fputc('x', in);
    fputs("\n{\"jsonrpc\": \"2.0\", \"id\": 2, \"method\": \"ping\"}", in);
    rewind(in);
    CHECK_INT(mcp_serve(&m, in, out), 0);
    struct buf got = BUF_INIT;
    rewind(out);
    read_all(out, 1u << 20, &got);
    CHECK_STR(got.ptr, "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{}}\n"
                       "{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32600,"
                       "\"message\":\"Invalid Request: message too large\"}}\n"
                       "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{}}\n");
    fclose(in);
    fclose(out);

    /* A reply that cannot be written ends the session. */
    in = test_tmpfile();
    fputs("{\"jsonrpc\": \"2.0\", \"id\": 1, \"method\": \"ping\"}\n", in);
    rewind(in);
    out = fopen("/dev/null", "r");
    CHECK_INT(mcp_serve(&m, in, out), -1);
    fclose(in);
    fclose(out);

    /* So does input that cannot be read. */
    in = fopen(".", "r");
    out = test_tmpfile();
    if (in) {
        CHECK_INT(mcp_serve(&m, in, out), -1);
        fclose(in);
    }
    fclose(out);

    buf_free(&got);
    buf_free(&err);
    mcp_close(&m);
    test_home_end();
}

void suite_mcp(void)
{
    RUN(test_protocol);
    RUN(test_tools);
    RUN(test_counts_lookups);
    RUN(test_serve);
}
