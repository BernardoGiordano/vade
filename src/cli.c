#include "cli.h"

#include "analyze.h"
#include "author.h"
#include "capture.h"
#include "complete.h"
#include "config.h"
#include "digest.h"
#include "doctor.h"
#include "draft.h"
#include "entry.h"
#include "hook.h"
#include "kb.h"
#include "logdb.h"
#include "lookup.h"
#include "mcp.h"
#include "proc.h"
#include "quiz.h"
#include "redact.h"
#include "sig.h"
#include "sync.h"
#include "util.h"
#include "worth.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define SIG_WIDTH_MAX 48
#define EXAMPLE_MAX   72

static const char usage[] =
    "usage: vade <query>\n"
    "       vade <command> [args]\n"
    "\n"
    "look things up:\n"
    "  <query>                   print the entry for a command, signature or phrase\n"
    "  why [--project] <command> explain a command, drafting entries for what is missing\n"
    "  new [-n N | --all]        operations you run most and have never written up\n"
    "  digest [--once]           this week's picks; --once prints them only the first time\n"
    "  quiz [-n N]               questions on entries you have not read in a month\n"
    "\n"
    "build the knowledge base:\n"
    "  init [<git-url>]          start a knowledge base in $VADE_HOME/kb, or clone yours\n"
    "  init --project            start one in .vade/kb for the current project\n"
    "  write [-n N | --all] [--session ID] [--project] [<signature>...]\n"
    "                            draft entries for the queue, a session, or named signatures\n"
    "  add [--project] [<file>]  store an entry written elsewhere, read from stdin by default\n"
    "  index                     rebuild index.tsv after editing entries by hand\n"
    "  sync                      commit what changed, pull, and push to your remote\n"
    "  redact [--value]          rescrub log.db, logs and entries; --value also removes values\n"
    "                            read on stdin\n"
    "\n"
    "capture:\n"
    "  capture                   log one capture, read as a JSON object on stdin\n"
    "  sig <command>             show how vade redacts and signs a command line\n"
    "\n"
    "integrate:\n"
    "  setup claude-code [--json]\n"
    "                            print the Claude Code hooks and MCP command to install;\n"
    "                            --json prints the hooks alone, to save to a file\n"
    "  doctor                    check that hooks load, captures arrive and session end runs\n"
    "  hook claude-code [--no-agent]\n"
    "                            handle a Claude Code hook payload read on stdin\n"
    "  hook shell [--exit-code N] [--cwd DIR] [--session ID]\n"
    "                            log a command line typed at a shell, read on stdin\n"
    "  shell-init zsh|bash       print the snippet that logs the commands you type\n"
    "  completion zsh|bash       print the snippet that completes vade's commands\n"
    "  mcp [--project DIR]       serve the knowledge base read-only over MCP on stdio\n"
    "\n"
    "  help, version\n"
    "  -- <query>                look up a query that is also a command name\n"
    "\n"
    "environment:\n"
    "  VADE_HOME                 data directory (default ~/.vade)\n"
    "  VADE_SHELL                shell that vade-sh runs (default /bin/bash)\n"
    "  VADE_AGENT                agent name that vade-sh records (default shim)\n"
    "  VADE_SESSION              session id that vade-sh records\n"
    "  VADE_DISABLE=1            vade-sh and vade hook capture nothing; vade digest --once is "
    "silent\n"
    "  NO_COLOR                  print entries without highlighting\n";

static const char kb_readme[] =
    "# vade knowledge base\n"
    "\n"
    "Entries live in `<tool>/<slug>.md`. `index.tsv` is generated: run `vade index`\n"
    "after editing entries by hand.\n";

/* vade new ----------------------------------------------------------------- */

static void format_time(long long ms, char *out, size_t cap)
{
    time_t t = (time_t)(ms / 1000);
    struct tm tm;
    if (!localtime_r(&t, &tm) || strftime(out, cap, "%Y-%m-%d %H:%M", &tm) == 0)
        snprintf(out, cap, "?");
}

static void add_count(const char *agent, long long count, long long last_ms, void *ud)
{
    (void)agent;
    (void)last_ms;
    *(long long *)ud += count;
}

static int cmd_new(int argc, char *const argv[], FILE *out, FILE *err)
{
    struct worth_list rows = {NULL, 0, 0};
    long long captured = 0;
    size_t limit = 20;
    for (int i = 2; i < argc; i++) {
        char *end;
        if (strcmp(argv[i], "--all") == 0) {
            limit = 0;
        } else if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) {
            long n = strtol(argv[++i], &end, 10);
            if (*end || n <= 0) {
                fprintf(err, "vade new: -n needs a positive number\n");
                return 2;
            }
            limit = (size_t)n;
        } else {
            fprintf(err, "vade new: unknown argument '%s'\n", argv[i]);
            return 2;
        }
    }

    struct buf e = BUF_INIT;
    struct kbset kbs;
    sqlite3 *db = NULL;
    char cwd[PATH_MAX];
    int rc = kbset_open(&kbs, getcwd(cwd, sizeof cwd) ? cwd : NULL, &e);
    if (rc == 0) {
        rc = capture_open(&db, &e);
        if (rc == 0)
            rc = worth_queue(db, &kbs, &rows, &e);
        if (rc == 0 && rows.n == 0)
            rc = logdb_agents(db, add_count, &captured, &e);
        kbset_free(&kbs);
    }
    sqlite3_close(db);
    if (rc != 0)
        fprintf(err, "vade: %s\n", buf_str(&e));

    if (rc == 0 && rows.n == 0 && captured == 0)
        fputs("Nothing queued: vade has captured no commands yet. Run 'vade doctor' to see why.\n",
              out);
    else if (rc == 0 && rows.n == 0)
        fprintf(out,
                "Nothing queued: vade has captured %lld command%s, and each has an entry, was "
                "declined or is not worth one.\n",
                captured, captured == 1 ? "" : "s");
    if (rc == 0 && rows.n > 0) {
        size_t shown = limit && limit < rows.n ? limit : rows.n;
        int width = 9;
        for (size_t k = 0; k < shown; k++) {
            size_t len = strlen(rows.v[k].fine);
            if (len > (size_t)width)
                width = len > SIG_WIDTH_MAX ? SIG_WIDTH_MAX : (int)len;
        }
        fprintf(out, "%5s  %-16s  %-*s  %s\n", "COUNT", "LAST SEEN", width, "SIGNATURE", "EXAMPLE");
        for (size_t k = 0; k < shown; k++) {
            char when[32];
            struct buf ex = BUF_INIT;
            format_time(rows.v[k].last_ms, when, sizeof when);
            one_line(rows.v[k].example, EXAMPLE_MAX, &ex);
            fprintf(out, "%5lld  %-16s  %-*s  %s\n", rows.v[k].count, when, width, rows.v[k].fine,
                    buf_str(&ex));
            buf_free(&ex);
        }
    }
    worth_list_free(&rows);
    buf_free(&e);
    return rc == 0 ? 0 : 1;
}

/* vade capture, vade sig --------------------------------------------------- */

static int cmd_capture(int argc, FILE *in, FILE *err)
{
    if (argc != 2) {
        fputs("usage: vade capture\n", err);
        return 2;
    }
    struct buf input = BUF_INIT, e = BUF_INIT;
    struct capture c;
    sqlite3 *db = NULL;
    int stored = 0, rc = 1;

    if (read_all(in, CAPTURE_MAX_INPUT, &input) != 0) {
        fprintf(err, "vade capture: input unreadable or over %u bytes\n", CAPTURE_MAX_INPUT);
    } else if (capture_open(&db, &e) != 0 || capture_parse_json(db, input.ptr, &c, &e) != 0) {
        fprintf(err, "vade: %s\n", buf_str(&e));
    } else {
        rc = capture_store(db, &c, &stored, &e) == 0 ? 0 : 1;
        if (rc != 0)
            fprintf(err, "vade: %s\n", buf_str(&e));
        capture_free(&c);
    }
    sqlite3_close(db);
    buf_free(&input);
    buf_free(&e);
    return rc;
}

static void join_args(int argc, char *const argv[], int from, struct buf *out)
{
    for (int i = from; i < argc; i++) {
        if (i > from)
            buf_putc(out, ' ');
        buf_puts(out, argv[i]);
    }
}

static int cmd_sig(int argc, char *const argv[], FILE *out, FILE *err)
{
    if (argc < 3) {
        fputs("usage: vade sig <command>\n", err);
        return 2;
    }
    struct buf cmd = BUF_INIT;
    join_args(argc, argv, 2, &cmd);
    struct analysis a;
    analyze(cmd.ptr, &a);
    if (a.dropped) {
        fputs("dropped: the command matches the denylist and is never logged\n", out);
    } else {
        int width = 0;
        for (size_t k = 0; k < a.ninv; k++) {
            size_t len = strlen(a.inv[k].fine);
            if (len > (size_t)width)
                width = len > SIG_WIDTH_MAX ? SIG_WIDTH_MAX : (int)len;
        }
        fprintf(out, "%s\n", a.redacted);
        for (size_t k = 0; k < a.ninv; k++)
            fprintf(out, "  %-*s  %s\n", width, a.inv[k].fine, a.inv[k].text);
    }
    analysis_free(&a);
    buf_free(&cmd);
    return 0;
}

/* Knowledge-base commands share this setup ---------------------------------- */

struct ctx {
    struct config cfg;
    struct kbset kbs;
    struct model model;
    struct strlist opened; /* entries printed for the user to read */
    int has_model;
    char today[16];
    char cwd[PATH_MAX];
};

static int ctx_open(struct ctx *c, FILE *err)
{
    struct buf e = BUF_INIT;
    memset(c, 0, sizeof *c);
    if (!getcwd(c->cwd, sizeof c->cwd))
        c->cwd[0] = '\0';
    time_t now = time(NULL);
    struct tm tm;
    if (!localtime_r(&now, &tm) || strftime(c->today, sizeof c->today, "%Y-%m-%d", &tm) == 0)
        snprintf(c->today, sizeof c->today, "1970-01-01");
    int rc = config_load(&c->cfg, &e);
    if (rc == 0)
        rc = kbset_open(&c->kbs, c->cwd[0] ? c->cwd : NULL, &e);
    if (rc != 0)
        fprintf(err, "vade: %s\n", buf_str(&e));
    buf_free(&e);
    return rc;
}

/* Remember what the user read, for vade quiz. Reading still works if this cannot. */
static void ctx_note_opened(struct ctx *c)
{
    struct buf e = BUF_INIT;
    sqlite3 *db = NULL;
    int rc = c->opened.n ? capture_open(&db, &e) : 0;
    for (size_t k = 0; rc == 0 && k < c->opened.n; k++)
        rc = logdb_open_mark(db, c->opened.v[k], now_ms(), &e);
    if (rc != 0)
        log_error("vade", buf_str(&e));
    sqlite3_close(db);
    strlist_free(&c->opened);
    buf_free(&e);
}

static void ctx_close(struct ctx *c)
{
    ctx_note_opened(c);
    config_free(&c->cfg);
    kbset_free(&c->kbs);
    model_free(&c->model);
}

static int ctx_has_kb(const struct ctx *c, FILE *err)
{
    if (c->kbs.has_global || c->kbs.has_project)
        return 1;
    fputs("vade: no knowledge base yet; run 'vade init' to start one\n", err);
    return 0;
}

/* 0 with a model, 1 without one, -1 when the model key is malformed. */
static int ctx_model(struct ctx *c, FILE *err)
{
    struct buf e = BUF_INIT;
    int rc = model_init(&c->model, &c->cfg, &e);
    c->has_model = rc == 0;
    if (rc < 0)
        fprintf(err, "vade: config.toml: %s\n", e.ptr);
    buf_free(&e);
    return rc;
}

static struct kb *ctx_target(struct ctx *c, int project, FILE *err)
{
    if (project && c->kbs.has_project)
        return &c->kbs.project;
    if (project) {
        fputs("vade: no project knowledge base here; run 'vade init --project' at the project "
              "root\n",
              err);
        return NULL;
    }
    if (c->kbs.has_global)
        return &c->kbs.global;
    fputs("vade: no knowledge base yet; run 'vade init' to start one\n", err);
    return NULL;
}

static void ctx_author(struct ctx *c, struct kb *target, struct author *a)
{
    a->kbs = &c->kbs;
    a->target = target;
    a->model = c->has_model ? &c->model : NULL;
    a->today = c->today;
    a->review_global = c->cfg.review;
    a->review_project = c->cfg.project_review;
    a->route = 0;
}

static int use_color(FILE *f)
{
    const char *nc = getenv("NO_COLOR");
    return isatty(fileno(f)) && !(nc && *nc);
}

static void print_entry(struct ctx *c, const struct kb *kb, const char *id, FILE *out, FILE *err)
{
    struct buf path = BUF_INIT, text = BUF_INIT, hl = BUF_INIT;
    kb_entry_path(kb, id, &path);
    if (read_file(path.ptr, ENTRY_MAX_SIZE, &text) != 0) {
        fprintf(err, "vade: %s: %s; run 'vade index' if you moved it\n", path.ptr, strerror(errno));
    } else {
        if (use_color(out)) {
            entry_highlight(text.ptr, &hl);
            fputs(hl.ptr, out);
        } else {
            fputs(text.ptr, out);
        }
        strlist_add(&c->opened, id);
    }
    buf_free(&path);
    buf_free(&text);
    buf_free(&hl);
}

/* Print the visible entry with this id. */
static void print_id(struct ctx *c, const char *id, FILE *out, FILE *err)
{
    const struct kb *kb =
        c->kbs.has_project && kb_get(&c->kbs.project, id) ? &c->kbs.project : &c->kbs.global;
    print_entry(c, kb, id, out, err);
}

/* vade init ---------------------------------------------------------------- */

static int write_new(const char *path, const char *text, FILE *err)
{
    if (write_file(path, text, strlen(text)) == 0)
        return 0;
    fprintf(err, "vade init: write %s: %s\n", path, strerror(errno));
    return -1;
}

static int init_project(const char *cwd, FILE *out, FILE *err)
{
    struct buf root = BUF_INIT, index = BUF_INIT;
    buf_printf(&root, "%s/.vade/kb", cwd);
    buf_printf(&index, "%s/index.tsv", root.ptr);
    int rc = 1;
    struct stat st;
    if (stat(root.ptr, &st) == 0) {
        fprintf(err, "vade init: %s already exists\n", root.ptr);
    } else if (mkdir_p(root.ptr, 0755) != 0) {
        fprintf(err, "vade init: create %s: %s\n", root.ptr, strerror(errno));
    } else if (write_new(index.ptr, KB_INDEX_HEADER "\n", err) == 0) {
        fprintf(out,
                "Project knowledge base ready in %s.\n"
                "vade leaves changes there uncommitted (project_review); commit them with the "
                "project.\n",
                root.ptr);
        rc = 0;
    }
    buf_free(&root);
    buf_free(&index);
    return rc;
}

static int init_global(const char *url, FILE *out, FILE *err)
{
    struct buf home = BUF_INIT, root = BUF_INIT, path = BUF_INIT, e = BUF_INIT;
    struct kb kb;
    struct stat st;
    int rc = 1, committed = 0;
    memset(&kb, 0, sizeof kb);
    if (vade_home(&home) != 0 || kb_global_root(&root, &e) != 0) {
        fputs("vade init: neither VADE_HOME nor HOME is set\n", err);
        goto done;
    }
    if (stat(root.ptr, &st) == 0) {
        fprintf(err, "vade init: %s already exists\n", root.ptr);
        goto done;
    }
    if (mkdir_p(home.ptr, 0700) != 0) {
        fprintf(err, "vade init: create %s: %s\n", home.ptr, strerror(errno));
        goto done;
    }
    if (url) {
        if (kb_git_clone(url, root.ptr, &e) != 0) {
            fprintf(err, "vade init: %s\n", e.ptr);
            goto done;
        }
    } else if (mkdir_p(root.ptr, 0755) != 0 || kb_git_init(root.ptr, &e) != 0) {
        fprintf(err, "vade init: %s\n", e.len ? e.ptr : strerror(errno));
        goto done;
    } else {
        buf_printf(&path, "%s/README.md", root.ptr);
        if (write_new(path.ptr, kb_readme, err) != 0)
            goto done;
    }

    /* A fresh base gets its first commit; a clone only when it had no index yet. */
    buf_reset(&path);
    buf_printf(&path, "%s/index.tsv", root.ptr);
    if (!url || access(path.ptr, F_OK) != 0) {
        kb.root = xstrdup(root.ptr);
        kb.scope = xstrdup("global");
        struct buf warn = BUF_INIT;
        if (kb_reindex(&kb, &warn, &e) != 0) {
            fprintf(err, "vade init: %s\n", e.ptr);
            buf_free(&warn);
            goto done;
        }
        buf_free(&warn);
        const char *paths[] = {"index.tsv", "README.md"};
        if (kb_commit(&kb, paths, url ? 1 : 2, "vade: start a knowledge base", &committed, &e) != 0)
            fprintf(err, "vade init: the knowledge base is ready but not committed: %s\n", e.ptr);
    }

    buf_reset(&path);
    buf_printf(&path, "%s/config.toml", home.ptr);
    if (access(path.ptr, F_OK) != 0 && write_new(path.ptr, config_template, err) != 0)
        goto done;
    fprintf(out, "Knowledge base ready in %s.\nChoose a model in %s to draft entries.\n", root.ptr,
            path.ptr);
    rc = 0;
done:
    kb_free(&kb);
    buf_free(&home);
    buf_free(&root);
    buf_free(&path);
    buf_free(&e);
    return rc;
}

static int cmd_init(int argc, char *const argv[], FILE *out, FILE *err)
{
    int project = 0;
    const char *url = NULL;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--project") == 0) {
            project = 1;
        } else if (argv[i][0] != '-' && !url) {
            url = argv[i];
        } else {
            fprintf(err, "vade init: unexpected argument '%s'\n", argv[i]);
            return 2;
        }
    }
    if (project && url) {
        fputs("vade init: a project knowledge base lives in the project's own repository, so "
              "--project takes no URL\n",
              err);
        return 2;
    }
    if (project) {
        char cwd[PATH_MAX];
        if (!getcwd(cwd, sizeof cwd)) {
            fprintf(err, "vade init: %s\n", strerror(errno));
            return 1;
        }
        return init_project(cwd, out, err);
    }
    return init_global(url, out, err);
}

/* vade index --------------------------------------------------------------- */

static int reindex_one(struct kb *kb, FILE *out, FILE *err)
{
    struct buf warn = BUF_INIT, e = BUF_INIT;
    int rc = kb_reindex(kb, &warn, &e);
    if (warn.len) {
        for (const char *p = warn.ptr; *p;) {
            const char *nl = strchr(p, '\n');
            fprintf(err, "vade: skipped %.*s\n", (int)(nl - p), p);
            p = nl + 1;
        }
    }
    if (rc == 0)
        fprintf(out, "indexed %zu entr%s in %s\n", kb->n, kb->n == 1 ? "y" : "ies", kb->root);
    else
        fprintf(err, "vade: %s\n", e.ptr);
    buf_free(&warn);
    buf_free(&e);
    return rc;
}

static int cmd_index(int argc, FILE *out, FILE *err)
{
    if (argc != 2) {
        fputs("usage: vade index\n", err);
        return 2;
    }
    struct ctx c;
    int rc = ctx_open(&c, err) == 0 && ctx_has_kb(&c, err) ? 0 : 1;
    if (rc == 0 && c.kbs.has_project && reindex_one(&c.kbs.project, out, err) != 0)
        rc = 1;
    if (rc == 0 && c.kbs.has_global && reindex_one(&c.kbs.global, out, err) != 0)
        rc = 1;
    ctx_close(&c);
    return rc;
}

/* vade <query> ------------------------------------------------------------- */

/* The query as an alias: lowercase, single spaces. */
static char *alias_of(const char *q)
{
    struct buf b = BUF_INIT;
    int gap = 0;
    for (; *q; q++) {
        if (isspace((unsigned char)*q)) {
            gap = 1;
            continue;
        }
        if (gap && b.len)
            buf_putc(&b, ' ');
        buf_putc(&b, (char)tolower((unsigned char)*q));
        gap = 0;
    }
    return buf_detach(&b);
}

static void heal(struct ctx *c, const struct kb *kb, const char *id, const char *query, FILE *err)
{
    struct author a;
    struct author_result r;
    struct buf e = BUF_INIT;
    char *alias = alias_of(query);
    ctx_author(c, &c->kbs.global, &a);
    if (author_alias(&a, kb, id, alias, &r, &e) == 0) {
        fprintf(err, "vade: '%s' is now an alias of %s\n", alias, id);
        if (r.commit_error)
            fprintf(err, "vade: %s is written but not committed: %s\n", id, r.commit_error);
    } else {
        fprintf(err, "vade: %s\n", e.ptr);
    }
    author_result_free(&r);
    free(alias);
    buf_free(&e);
}

static int cmd_query(int argc, char *const argv[], int from, FILE *out, FILE *err)
{
    struct buf q = BUF_INIT;
    struct ctx c;
    join_args(argc, argv, from, &q);
    if (q.len == 0) {
        fputs(usage, err);
        buf_free(&q);
        return 2;
    }
    int rc = ctx_open(&c, err) == 0 && ctx_has_kb(&c, err) ? 0 : 1;
    if (rc == 0) {
        struct view v;
        struct lookup l;
        kbset_view(&c.kbs, &v);
        lookup_query(&v, q.ptr, &l);
        struct buf note = BUF_INIT;
        lookup_note(&l, q.ptr, &note);
        fputs(buf_str(&note), err);
        buf_free(&note);

        if (l.n == 0) {
            fprintf(err, "No entry matches '%s'.\n", q.ptr);
            rc = 1;
        } else if (l.several) {
            fprintf(out, "Several entries match '%s':\n", q.ptr);
            for (size_t k = 0; k < l.n; k++) {
                const struct entry *e = l.v[k].item.e;
                fprintf(out, "  %-32s %s\n", e->id, e->aliases.n ? e->aliases.v[0] : "");
            }
        } else {
            for (size_t k = 0; k < l.n; k++) {
                if (k)
                    fputc('\n', out);
                print_entry(&c, l.v[k].item.kb, l.v[k].item.e->id, out, err);
            }
            if (l.learn) {
                char *id = xstrdup(l.v[0].item.e->id);
                heal(&c, l.v[0].item.kb, id, q.ptr, err);
                free(id);
            }
        }
        lookup_free(&l);
        view_free(&v);
    }
    ctx_close(&c);
    buf_free(&q);
    return rc;
}

/* vade why ----------------------------------------------------------------- */

/* Explain one invocation. Returns 0 when an entry covers it. */
static int why_one(struct ctx *c, struct kb *target, sqlite3 *db, const struct invocation *inv,
                   int *printed, FILE *out, FILE *err)
{
    struct view v;
    kbset_view(&c->kbs, &v);
    const struct view_item *it = lookup_sig(&v, inv->fine);
    const struct view_item *near = it ? NULL : lookup_coarse(&v, inv->coarse);
    if (it || !c->has_model) {
        if (it || near) {
            if ((*printed)++)
                fputc('\n', out);
            print_entry(c, (it ? it : near)->kb, (it ? it : near)->e->id, out, err);
        }
        if (!it)
            fprintf(err, "vade: %s has no entry%s%s%s; set model in config.toml to draft one\n",
                    inv->fine, near ? " (" : "", near ? near->e->id : "",
                    near ? " covers its other flags)" : "");
        view_free(&v);
        return it ? 0 : -1;
    }
    view_free(&v);

    struct sig_context sc;
    struct author a;
    struct author_result r;
    struct buf e = BUF_INIT;
    if (!db || logdb_context(db, inv->fine, &sc, &e) != 0)
        author_context_from(inv->fine, inv->coarse, inv->tool, inv->text, &sc);
    buf_reset(&e);
    fprintf(err, "vade: drafting %s with %s\n", inv->fine,
            c->model.kind == MODEL_EXEC ? "the model command" : c->model.spec);
    ctx_author(c, target, &a);
    int rc = author_signature(&a, &sc, &r, &e);
    if (rc == 0) {
        author_report(&r, inv->fine, err, err);
        if ((*printed)++)
            fputc('\n', out);
        print_id(c, r.id, out, err);
    } else {
        fprintf(err, "vade: %s: %s\n", inv->fine, e.ptr);
    }
    author_result_free(&r);
    sig_context_free(&sc);
    buf_free(&e);
    return rc;
}

static int cmd_why(int argc, char *const argv[], FILE *out, FILE *err)
{
    int from = 2, project = 0;
    if (from < argc && strcmp(argv[from], "--project") == 0) {
        project = 1;
        from++;
    }
    struct buf cmd = BUF_INIT;
    join_args(argc, argv, from, &cmd);
    if (cmd.len == 0) {
        fputs("usage: vade why [--project] '<command>'\n", err);
        buf_free(&cmd);
        return 2;
    }

    struct analysis an;
    analyze(cmd.ptr, &an);
    buf_free(&cmd);
    if (an.dropped) {
        fputs("vade why: the command matches the denylist; vade never stores or sends it\n", err);
        analysis_free(&an);
        return 1;
    }

    struct ctx c;
    struct kb *target = NULL;
    sqlite3 *db = NULL;
    int rc = ctx_open(&c, err) == 0 && (target = ctx_target(&c, project, err)) != NULL &&
                     ctx_model(&c, err) >= 0
                 ? 0
                 : 1;
    if (rc == 0) {
        struct buf e = BUF_INIT;
        if (capture_open(&db, &e) != 0)
            db = NULL;
        buf_free(&e);
        struct strlist seen = STRLIST_INIT;
        int printed = 0, missing = 0;
        for (size_t k = 0; k < an.ninv; k++) {
            if (sig_trivial(an.inv[k].tool) || !strlist_add(&seen, an.inv[k].fine))
                continue;
            missing += why_one(&c, target, db, &an.inv[k], &printed, out, err) != 0;
        }
        if (seen.n == 0)
            fputs("vade why: nothing in that command needs explaining\n", err);
        rc = missing ? 1 : 0;
        strlist_free(&seen);
    }
    sqlite3_close(db);
    ctx_close(&c);
    analysis_free(&an);
    return rc;
}

/* vade write --------------------------------------------------------------- */

static int cmd_write(int argc, char *const argv[], FILE *out, FILE *err)
{
    struct strlist sigs = STRLIST_INIT;
    const char *session = NULL;
    size_t limit = 1;
    int project = 0, all = 0;
    for (int i = 2; i < argc; i++) {
        char *end;
        if (strcmp(argv[i], "--all") == 0) {
            all = 1;
        } else if (strcmp(argv[i], "--project") == 0) {
            project = 1;
        } else if (strcmp(argv[i], "--session") == 0 && i + 1 < argc) {
            session = argv[++i];
        } else if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) {
            long n = strtol(argv[++i], &end, 10);
            if (*end || n <= 0) {
                fputs("vade write: -n needs a positive number\n", err);
                strlist_free(&sigs);
                return 2;
            }
            limit = (size_t)n;
        } else if (argv[i][0] != '-') {
            strlist_add(&sigs, argv[i]);
        } else {
            fprintf(err, "vade write: unknown argument '%s'\n", argv[i]);
            strlist_free(&sigs);
            return 2;
        }
    }
    if (all || (session && limit == 1))
        limit = 0;

    struct ctx c;
    struct kb *target = NULL;
    sqlite3 *db = NULL;
    struct buf e = BUF_INIT;
    int rc = ctx_open(&c, err) == 0 ? 0 : 1;

    /* A session's drafts pick their own base; a project with no global base takes them all. */
    int route = session && !project;
    if (rc == 0 && !(target = ctx_target(
                         &c, project || (route && c.kbs.has_project && !c.kbs.has_global), err)))
        rc = 1;
    if (rc == 0) {
        int m = ctx_model(&c, err);
        if (m == 1)
            fputs("vade write: no model is configured; set model in config.toml\n", err);
        rc = m == 0 ? 0 : 1;
    }
    if (rc == 0 && capture_open(&db, &e) != 0) {
        fprintf(err, "vade: %s\n", e.ptr);
        rc = 1;
    }
    size_t want = 0;
    if (rc == 0 && sigs.n == 0) {
        struct worth_list queue = {NULL, 0, 0};
        want = limit;
        if ((session ? worth_session(db, &c.kbs, session, &queue, &e)
                     : worth_queue(db, &c.kbs, &queue, &e)) != 0) {
            fprintf(err, "vade: %s\n", e.ptr);
            rc = 1;
        }
        worth_sigs(&queue, &sigs);
        worth_list_free(&queue);
        if (rc == 0 && sigs.n == 0)
            fputs("Nothing to write: the queue is empty.\n", out);
    }

    if (rc == 0 && sigs.n > 0) {
        struct author a;
        ctx_author(&c, target, &a);
        a.route = route;
        rc = author_write(&a, db, &sigs, want, out, err) == 0 ? 0 : 1;
    }
    sqlite3_close(db);
    ctx_close(&c);
    strlist_free(&sigs);
    buf_free(&e);
    return rc;
}

/* vade add ----------------------------------------------------------------- */

static int cmd_add(int argc, char *const argv[], FILE *in, FILE *out, FILE *err)
{
    const char *file = NULL;
    int project = 0;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--project") == 0) {
            project = 1;
        } else if (!file && (argv[i][0] != '-' || strcmp(argv[i], "-") == 0)) {
            file = argv[i];
        } else {
            fprintf(err, "vade add: unexpected argument '%s'\n", argv[i]);
            return 2;
        }
    }

    struct buf text = BUF_INIT, e = BUF_INIT;
    int rc;
    if (file && strcmp(file, "-") != 0) {
        rc = read_file(file, ENTRY_MAX_SIZE, &text);
    } else {
        rc = read_all(in, ENTRY_MAX_SIZE, &text);
        errno = rc != 0 && !ferror(in) ? EFBIG : errno;
    }
    if (rc != 0) {
        fprintf(err, "vade add: %s: %s\n", file ? file : "stdin",
                errno == EFBIG ? "too large for an entry" : strerror(errno));
        buf_free(&text);
        return 1;
    }

    struct ctx c;
    struct kb *target = NULL;
    int ready = ctx_open(&c, err) == 0 && (target = ctx_target(&c, project, err)) != NULL;
    rc = ready ? 0 : 1;
    /* A stream may hold several entries; a bad one does not stop the rest. */
    struct strlist parts = STRLIST_INIT;
    entry_split(text.ptr, &parts);
    if (parts.n == 0)
        strlist_push(&parts, text.ptr);
    for (size_t k = 0; ready && k < parts.n; k++) {
        struct author a;
        struct author_result r;
        buf_reset(&e);
        ctx_author(&c, target, &a);
        if (author_add(&a, parts.v[k], &r, &e) == 0) {
            author_report(&r, r.path, out, err);
        } else {
            if (parts.n > 1)
                fprintf(err, "vade add: entry %zu: %s\n", k + 1, e.ptr);
            else
                fprintf(err, "vade add: %s\n", e.ptr);
            rc = 1;
        }
        author_result_free(&r);
    }
    strlist_free(&parts);
    ctx_close(&c);
    buf_free(&text);
    buf_free(&e);
    return rc;
}

/* vade digest -------------------------------------------------------------- */

static int disabled(void)
{
    const char *off = getenv("VADE_DISABLE");
    return off && *off && strcmp(off, "0") != 0;
}

/* Write the digest to digest_file, whose ~/ means the home directory. */
static int digest_deliver(const char *file, const char *text, FILE *err)
{
    struct buf path = BUF_INIT;
    const char *home = getenv("HOME");
    if (strncmp(file, "~/", 2) == 0 && home)
        buf_printf(&path, "%s/%s", home, file + 2);
    else
        buf_puts(&path, file);
    int rc = -1;
    if (path.ptr[0] != '/')
        fprintf(err, "vade digest: digest_file must be an absolute path: %s\n", file);
    else if ((rc = write_file(path.ptr, text, strlen(text))) != 0)
        fprintf(err, "vade digest: write %s: %s\n", path.ptr, strerror(errno));
    buf_free(&path);
    return rc;
}

static int cmd_digest(int argc, char *const argv[], FILE *out, FILE *err)
{
    int once = argc == 3 && strcmp(argv[2], "--once") == 0;
    if (argc > 2 && !once) {
        fputs("usage: vade digest [--once]\n", err);
        return 2;
    }
    if (once && disabled())
        return 0;

    struct ctx c;
    struct view v;
    struct digest_picks picks = {NULL, 0, 0};
    struct buf e = BUF_INIT, text = BUF_INIT;
    sqlite3 *db = NULL;
    char week[DIGEST_WEEK_SIZE];
    int claimed = 0;
    int rc = ctx_open(&c, err);
    memset(&v, 0, sizeof v);
    if (rc == 0 && once && !c.kbs.has_global && !c.kbs.has_project) {
        ctx_close(&c);
        return 0;
    }
    if (rc == 0 && !ctx_has_kb(&c, err))
        rc = 1;
    if (rc == 0) {
        long long now = now_ms();
        digest_week(now, week, sizeof week);
        kbset_view(&c.kbs, &v);
        rc = capture_open(&db, &e);
        if (rc == 0)
            rc = digest_get(db, &v, now, week, &picks, &e);
        if (rc == 0 && picks.n)
            rc = logdb_digest_claim(db, week, now, &claimed, &e);
        if (rc == 0)
            digest_render(&v, week, &picks, &text);
        if (rc != 0)
            fprintf(err, "vade: %s\n", buf_str(&e));
    }
    if (rc == 0 && !text.len && !once)
        fputs("Nothing for this week: agents ran nothing new that has an entry and has not been "
              "in a digest.\n",
              out);
    if (rc == 0 && text.len && (claimed || !once)) {
        fputs(text.ptr, out);
        if (c.cfg.digest_file && digest_deliver(c.cfg.digest_file, text.ptr, err) != 0)
            rc = 1;
        for (size_t k = 0; k < picks.n; k++)
            strlist_add(&c.opened, picks.v[k].id);
    }
    sqlite3_close(db);
    view_free(&v);
    digest_picks_free(&picks);
    ctx_close(&c);
    buf_free(&e);
    buf_free(&text);
    return rc == 0 ? 0 : 1;
}

/* vade quiz ---------------------------------------------------------------- */

/* Wait for a line. Returns 1 when it starts with q, and 0 on anything else, EOF included. */
static int quiz_wait(FILE *in)
{
    int c = getc(in), quit = c == 'q' || c == 'Q';
    while (c != EOF && c != '\n')
        c = getc(in);
    return quit;
}

static int cmd_quiz(int argc, char *const argv[], FILE *in, FILE *out, FILE *err)
{
    size_t limit = QUIZ_COUNT;
    if (argc == 4 && strcmp(argv[2], "-n") == 0) {
        char *end;
        long n = strtol(argv[3], &end, 10);
        if (*end || n <= 0) {
            fputs("vade quiz: -n needs a positive number\n", err);
            return 2;
        }
        limit = (size_t)n;
    } else if (argc != 2) {
        fputs("usage: vade quiz [-n N]\n", err);
        return 2;
    }

    struct ctx c;
    struct view v;
    struct quiz q = {NULL, 0, 0};
    struct buf e = BUF_INIT;
    sqlite3 *db = NULL;
    int rc = ctx_open(&c, err) == 0 && ctx_has_kb(&c, err) ? 0 : 1;
    memset(&v, 0, sizeof v);
    if (rc == 0) {
        kbset_view(&c.kbs, &v);
        rc = capture_open(&db, &e);
        if (rc == 0)
            rc = quiz_build(db, &v, now_ms(), limit, &q, &e);
        if (rc != 0)
            fprintf(err, "vade: %s\n", buf_str(&e));
    }
    sqlite3_close(db);
    if (rc == 0 && q.n == 0)
        fprintf(out, "Nothing to ask: you read or wrote every entry in the last %d days.\n",
                QUIZ_STALE_DAYS);
    for (size_t k = 0; rc == 0 && k < q.n; k++) {
        const struct quiz_card *card = &q.v[k];
        fprintf(out, "%s%zu of %zu  %s\n", k ? "\n" : "", k + 1, q.n, card->id);
        if (card->command)
            fprintf(out, "  %s\n", card->command);
        fprintf(out, "%s\n[Enter for the answer, q to stop] ", card->question);
        fflush(out);
        if (quiz_wait(in))
            break;
        fprintf(out, "\n%s\n", card->answer);
        strlist_add(&c.opened, card->id);
    }
    quiz_free(&q);
    view_free(&v);
    ctx_close(&c);
    buf_free(&e);
    return rc == 0 ? 0 : 1;
}

/* vade sync ---------------------------------------------------------------- */

static void sync_report(const struct sync_result *r, const char *root, int ok, FILE *out, FILE *err)
{
    const struct author_sweep *s = &r->sweep;
    if (s->scrubbed)
        fprintf(err, "vade sync: redacted %d secret-looking word%s\n", s->scrubbed,
                s->scrubbed == 1 ? "" : "s");
    if (s->committed && s->entries)
        fprintf(out, "committed  %d entr%s\n", s->entries, s->entries == 1 ? "y" : "ies");
    if (s->review && s->entries)
        fprintf(out, "review     %d entr%s left uncommitted; review is on\n", s->entries,
                s->entries == 1 ? "y" : "ies");
    for (size_t k = 0; k < s->left.n; k++)
        fprintf(out, "left       %s; it is not an entry, so commit it yourself\n", s->left.v[k]);
    if (r->pulled)
        fprintf(out, "pulled     %lld commit%s from %s/%s\n", r->pulled, r->pulled == 1 ? "" : "s",
                r->remote, r->branch);
    if (r->pushed)
        fprintf(out, "pushed     %lld commit%s to %s/%s\n", r->pushed, r->pushed == 1 ? "" : "s",
                r->remote, r->branch);
    if (ok && r->remote && !r->pulled && !r->pushed)
        fprintf(out, "up to date with %s/%s\n", r->remote, r->branch);
    if (ok && !r->remote)
        fprintf(out,
                "no remote: commits stay here. Add one with git -C %s remote add origin <url>\n",
                root);
}

static int cmd_sync(int argc, FILE *out, FILE *err)
{
    if (argc != 2) {
        fputs("usage: vade sync\n", err);
        return 2;
    }
    struct ctx c;
    struct kb *target = NULL;
    int rc = ctx_open(&c, err) == 0 && (target = ctx_target(&c, 0, err)) != NULL ? 0 : 1;
    if (rc == 0) {
        struct author a;
        struct sync_result r;
        struct buf warn = BUF_INIT, e = BUF_INIT;
        ctx_author(&c, target, &a);
        rc = sync_run(&a, &r, &warn, &e) == 0 ? 0 : 1;
        for (const char *p = buf_str(&warn); *p;) {
            const char *nl = strchr(p, '\n');
            fprintf(err, "vade: skipped %.*s\n", (int)(nl - p), p);
            p = nl + 1;
        }
        sync_report(&r, target->root, rc == 0, out, err);
        if (rc != 0)
            fprintf(err, "vade sync: %s\n", buf_str(&e));
        sync_result_free(&r);
        buf_free(&warn);
        buf_free(&e);
    }
    ctx_close(&c);
    return rc;
}

/* vade redact -------------------------------------------------------------- */

#define REDACT_MIN 4

/* vade's own logs, beside log.db in $VADE_HOME. */
static const char *const text_logs[] = {"errors.log", "authoring.log"};

/* Values to remove, one a line. A terminal gets a prompt and no echo. */
static int read_values(FILE *in, FILE *err, struct strlist *values)
{
    struct buf all = BUF_INIT;
    struct termios old;
    int fd = fileno(in), rc = 0;
    if (isatty(fd) && tcgetattr(fd, &old) == 0) {
        struct termios quiet = old;
        char line[4096];
        quiet.c_lflag &= ~(tcflag_t)ECHO;
        fputs("value to remove (not echoed): ", err);
        fflush(err);
        tcsetattr(fd, TCSAFLUSH, &quiet);
        if (fgets(line, sizeof line, in))
            buf_puts(&all, line);
        tcsetattr(fd, TCSAFLUSH, &old);
        fputc('\n', err);
    } else if (read_all(in, 1u << 20, &all) != 0) {
        fputs("vade redact: input unreadable or over 1 MiB\n", err);
        rc = -1;
    }
    char *nl = NULL;
    for (char *p = all.ptr; rc == 0 && p && *p; p = nl ? nl + 1 : p + strlen(p)) {
        size_t n = (nl = strchr(p, '\n')) != NULL ? (size_t)(nl - p) : strlen(p);
        p[n] = '\0';
        if (n && p[n - 1] == '\r')
            p[--n] = '\0';
        if (n > 0 && n < REDACT_MIN) {
            fprintf(err,
                    "vade redact: a value shorter than %d characters would redact ordinary text\n",
                    REDACT_MIN);
            rc = -1;
        } else if (n > 0) {
            strlist_add(values, p);
        }
    }
    if (rc == 0 && values->n == 0) {
        fputs("vade redact: no value on stdin\n", err);
        rc = -1;
    }
    buf_free(&all);
    return rc;
}

/* A stored command with the values taken out and today's rules applied, or NULL when it stays. */
static char *redact_stored(const char *text, void *ud)
{
    const struct strlist *values = ud;
    struct buf cur = BUF_INIT;
    struct analysis a;
    buf_replace_all(text, values, REDACTED, &cur);
    analyze(cur.ptr, &a);
    char *r = xstrdup(a.redacted ? a.redacted : REDACTED);
    analysis_free(&a);
    buf_free(&cur);
    if (strcmp(r, text) == 0) {
        free(r);
        return NULL;
    }
    return r;
}

/*
 * Take values out of vade's text logs. Model output in them was scrubbed when
 * it was written, and today's rules stay away, because session ids look random
 * to them. Returns how many changed, or -1.
 */
static int redact_logs(const struct strlist *values, FILE *err)
{
    struct buf home = BUF_INIT;
    int changed = 0;
    if (values->n == 0 || vade_home(&home) != 0)
        return 0;
    for (size_t k = 0; k < ARRAY_LEN(text_logs) && changed >= 0; k++) {
        struct buf path = BUF_INIT, text = BUF_INIT, clean = BUF_INIT;
        buf_printf(&path, "%s/%s", home.ptr, text_logs[k]);
        if (read_file(path.ptr, 1u << 26, &text) != 0) {
            if (errno != ENOENT) {
                fprintf(err, "vade redact: %s: %s\n", path.ptr, strerror(errno));
                changed = -1;
            }
        } else {
            buf_replace_all(buf_str(&text), values, REDACTED, &clean);
            int hit = strcmp(clean.ptr, buf_str(&text)) != 0;
            if (hit && write_file(path.ptr, clean.ptr, clean.len) != 0) {
                fprintf(err, "vade redact: %s: %s\n", path.ptr, strerror(errno));
                changed = -1;
            } else {
                changed += hit;
            }
        }
        buf_free(&path);
        buf_free(&text);
        buf_free(&clean);
    }
    buf_free(&home);
    return changed;
}

static void redact_report(const char *label, long long n, const char *one, const char *many,
                          const char *after, FILE *out)
{
    if (n)
        fprintf(out, "%-10s %lld %s rewritten%s\n", label, n, n == 1 ? one : many, after);
    else
        fprintf(out, "%-10s nothing to rewrite\n", label);
}

/* Rescrub one knowledge base, and say what history keeps. */
static int redact_kb(struct ctx *c, struct kb *kb, const struct strlist *values, FILE *out,
                     FILE *err)
{
    struct author a;
    struct author_redact r;
    struct buf warn = BUF_INIT, e = BUF_INIT;
    ctx_author(c, kb, &a);
    int rc = author_redact(&a, kb, values, &r, &warn, &e);
    for (const char *p = buf_str(&warn); *p;) {
        const char *nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) : strlen(p);
        fprintf(err, "vade: skipped %.*s\n", (int)n, p);
        p += nl ? n + 1 : n;
    }
    if (rc != 0) {
        fprintf(err, "vade redact: %s: %s\n", kb->root, buf_str(&e));
    } else {
        const char *after = r.committed ? " and committed"
                            : r.review  ? " and left uncommitted; review is on"
                                        : "";
        redact_report(kb->scope, r.entries, "entry", "entries", after, out);
    }
    if (rc == 0 && r.in_history)
        fprintf(err,
                "vade redact: the git history of %s still holds the value, and vade does not "
                "rewrite history. To rewrite it, put the value on a line of its own in a file "
                "outside the repository and run\n"
                "  git -C %s filter-repo --replace-text <file>\n"
                "then force-push. Rotate the secret too, since anyone who fetched it has it.\n",
                kb->root, kb->root);
    buf_free(&warn);
    buf_free(&e);
    return rc;
}

static int cmd_redact(int argc, char *const argv[], FILE *in, FILE *out, FILE *err)
{
    int with_value = 0;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--value") == 0 && !with_value) {
            with_value = 1;
        } else if (argv[i][0] != '-') {
            fputs("vade redact: give values on stdin with --value, never as arguments, which your "
                  "shell's history keeps. Remove this line from that history, then run vade "
                  "redact --value and type the value there; that takes it out of log.db too.\n",
                  err);
            return 2;
        } else {
            fputs("usage: vade redact [--value]\n", err);
            return 2;
        }
    }
    struct strlist values = STRLIST_INIT;
    if (with_value && read_values(in, err, &values) != 0) {
        strlist_free(&values);
        return 2;
    }

    struct buf e = BUF_INIT;
    sqlite3 *db = NULL;
    long long rows = 0;
    int rc = 0;
    if (capture_open(&db, &e) != 0 || logdb_rewrite(db, redact_stored, &values, &rows, &e) != 0) {
        fprintf(err, "vade redact: log.db: %s\n", buf_str(&e));
        rc = 1;
    } else {
        redact_report("log.db", rows, "stored command", "stored commands", "", out);
    }
    sqlite3_close(db);
    int logs = redact_logs(&values, err);
    if (logs < 0)
        rc = 1;
    else
        redact_report("logs", logs, "file", "files", "", out);

    struct ctx c;
    if (ctx_open(&c, err) != 0)
        rc = 1;
    if (rc == 0 && c.kbs.has_global && redact_kb(&c, &c.kbs.global, &values, out, err) != 0)
        rc = 1;
    if (rc == 0 && c.kbs.has_project && redact_kb(&c, &c.kbs.project, &values, out, err) != 0)
        rc = 1;
    ctx_close(&c);
    strlist_free(&values);
    buf_free(&e);
    return rc;
}

/* vade completion, vade __complete ----------------------------------------- */

static int cmd_completion(int argc, char *const argv[], FILE *out, FILE *err)
{
    if (argc != 3) {
        fputs("usage: vade completion zsh|bash\n", err);
        return 2;
    }
    struct buf self = BUF_INIT, text = BUF_INIT;
    self_path(argv[0], &self);
    int rc = complete_script(argv[2], self.ptr, &text);
    if (rc == 0)
        fputs(text.ptr, out);
    else
        fprintf(err, "vade completion: no snippet for '%s'; use zsh or bash\n", argv[2]);
    buf_free(&self);
    buf_free(&text);
    return rc == 0 ? 0 : 2;
}

/* Candidates for the completion scripts. Stays quiet: a shell is reading its output. */
static int cmd_complete(int argc, char *const argv[], FILE *out)
{
    const char *kind = argc == 3 ? argv[2] : "";
    struct buf e = BUF_INIT;
    struct kbset kbs;
    char cwd[PATH_MAX];
    if (kbset_open(&kbs, getcwd(cwd, sizeof cwd) ? cwd : NULL, &e) == 0) {
        if (strcmp(kind, "ids") == 0) {
            struct view v;
            kbset_view(&kbs, &v);
            for (size_t k = 0; k < v.n; k++)
                if (complete_word_ok(v.v[k].e->id))
                    fprintf(out, "%s\n", v.v[k].e->id);
            view_free(&v);
        } else if (strcmp(kind, "sigs") == 0) {
            struct worth_list rows = {NULL, 0, 0};
            sqlite3 *db = NULL;
            if (capture_open(&db, &e) == 0 && worth_queue(db, &kbs, &rows, &e) == 0) {
                for (size_t k = 0; k < rows.n && k < 200; k++)
                    if (complete_word_ok(rows.v[k].fine))
                        fprintf(out, "%s\n", rows.v[k].fine);
            }
            sqlite3_close(db);
            worth_list_free(&rows);
        }
        kbset_free(&kbs);
    }
    buf_free(&e);
    return 0;
}

/* vade hook ---------------------------------------------------------------- */

static FILE *authoring_log(void)
{
    struct buf path = BUF_INIT;
    FILE *f = NULL;
    if (vade_home(&path) == 0 && mkdir_p(path.ptr, 0700) == 0) {
        buf_puts(&path, "/authoring.log");
        int fd = open(path.ptr, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
        if (fd >= 0 && !(f = fdopen(fd, "a")))
            close(fd);
    }
    buf_free(&path);
    return f;
}

/* The detached half of vade hook claude-code. */
static int hook_claude_work(const char *payload, int agent)
{
    struct hook_action a;
    struct buf e = BUF_INIT;
    sqlite3 *db = NULL;
    int stored = 0;
    memset(&a, 0, sizeof a);
    int rc = capture_open(&db, &e);
    if (rc == 0)
        rc = hook_claude_code(db, payload, &a, &e);
    if (rc == 0 && a.kind == HOOK_CAPTURE)
        rc = capture_store(db, &a.capture, &stored, &e);
    sqlite3_close(db);
    if (rc == 0 && a.kind == HOOK_SESSION_END) {
        FILE *log = authoring_log();
        rc = hook_session_end(a.session_id, a.cwd, agent, log ? log : stderr);
        if (log)
            fclose(log);
        if (rc != 0)
            buf_puts(&e, "session-end authoring failed; see authoring.log");
    }
    if (rc != 0)
        log_error("vade hook claude-code", buf_str(&e));
    hook_action_free(&a);
    buf_free(&e);
    return rc;
}

/* The worker half of vade hook shell. */
static int hook_shell_work(const char *line, const char *cwd, const char *session, int has_exit,
                           int code)
{
    struct capture c;
    struct buf e = BUF_INIT;
    sqlite3 *db = NULL;
    char here[PATH_MAX];
    int stored = 0;
    hook_shell_capture(line, cwd ? cwd : getcwd(here, sizeof here), &c);
    c.session_id = session ? xstrdup(session) : NULL;
    c.has_exit = has_exit;
    c.exit_code = code;
    int rc = capture_open(&db, &e);
    if (rc == 0)
        rc = capture_store(db, &c, &stored, &e);
    if (rc != 0)
        log_error("vade hook shell", buf_str(&e));
    sqlite3_close(db);
    capture_free(&c);
    buf_free(&e);
    return rc;
}

/*
 * vade hook exits 0 whatever happens: Claude Code shows a hook's stderr to
 * the model on exit 2, and a shell prompt must never stall or complain. It
 * hands its input to a worker, which is vade again under CLI_HOOK_WORKER.
 */
static int cmd_hook(int argc, char *const argv[], FILE *in, FILE *err)
{
    const char *adapter = argc > 2 ? argv[2] : "";
    int claude = strcmp(adapter, "claude-code") == 0, shell = strcmp(adapter, "shell") == 0;
    int agent = 1, has_exit = 0, code = 0, bad = !claude && !shell;
    const char *cwd = NULL, *session = NULL;
    for (int i = 3; i < argc && !bad; i++) {
        char *end;
        if (claude && strcmp(argv[i], "--no-agent") == 0) {
            agent = 0;
        } else if (shell && strcmp(argv[i], "--exit-code") == 0 && i + 1 < argc) {
            long v = strtol(argv[++i], &end, 10);
            bad = *end || end == argv[i] || v < 0 || v > INT_MAX;
            has_exit = 1;
            code = (int)v;
        } else if (shell && strcmp(argv[i], "--cwd") == 0 && i + 1 < argc) {
            cwd = argv[++i];
        } else if (shell && strcmp(argv[i], "--session") == 0 && i + 1 < argc) {
            session = argv[++i];
        } else {
            bad = 1;
        }
    }
    if (bad) {
        fputs("usage: vade hook claude-code [--no-agent]\n"
              "       vade hook shell [--exit-code N] [--cwd DIR] [--session ID]\n",
              err);
        log_error("vade hook", "unknown adapter or argument");
        return 0;
    }

    struct buf input = BUF_INIT, e = BUF_INIT;
    int rc = 0;
    if (strcmp(argv[1], CLI_HOOK_WORKER) == 0) {
        rc = proc_worker_begin(argv, HOOK_MAX_INPUT, &input, &e);
        if (rc != 0)
            log_error("vade hook", buf_str(&e));
        else
            rc = claude ? hook_claude_work(input.ptr, agent)
                        : hook_shell_work(input.ptr, cwd, session, has_exit, code);
    } else if (read_all(in, HOOK_MAX_INPUT, &input) != 0) {
        log_error("vade hook", "input unreadable or over 16 MiB");
    } else if (!disabled()) {
        const char **worker = xreallocarray(NULL, (size_t)argc + 1, sizeof *worker);
        memcpy(worker, argv, ((size_t)argc + 1) * sizeof *worker);
        worker[1] = CLI_HOOK_WORKER;
        if (proc_detach(worker, input.ptr, input.len, &e) != 0)
            log_error("vade hook", buf_str(&e));
        free(worker);
    }
    buf_free(&input);
    buf_free(&e);
    return rc == 0 ? 0 : 1;
}

/* vade shell-init, vade setup, vade mcp --------------------------------------- */

static int cmd_shell_init(int argc, char *const argv[], FILE *out, FILE *err)
{
    if (argc != 3) {
        fputs("usage: vade shell-init zsh|bash\n", err);
        return 2;
    }
    struct buf self = BUF_INIT, text = BUF_INIT, e = BUF_INIT;
    struct config cfg;
    memset(&cfg, 0, sizeof cfg);
    self_path(argv[0], &self);
    int rc = hook_shell_init(argv[2], self.ptr, &text);

    /* A broken config.toml must not stop a shell from starting up. */
    if (rc == 0 && config_load(&cfg, &e) == 0 && cfg.digest_shell)
        hook_shell_digest(self.ptr, &text);
    config_free(&cfg);
    if (rc == 0)
        fputs(text.ptr, out);
    else
        fprintf(err, "vade shell-init: no snippet for '%s'; use zsh or bash\n", argv[2]);
    buf_free(&self);
    buf_free(&text);
    buf_free(&e);
    return rc == 0 ? 0 : 2;
}

static int cmd_setup(int argc, char *const argv[], FILE *out, FILE *err)
{
    int agent = 0, json = 0;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "claude-code") == 0 && !agent)
            agent = 1;
        else if (strcmp(argv[i], "--json") == 0 && !json)
            json = 1;
        else
            agent = -1;
    }
    if (agent != 1) {
        fputs("usage: vade setup claude-code [--json]\n", err);
        return 2;
    }
    struct buf self = BUF_INIT, text = BUF_INIT, e = BUF_INIT;
    sqlite3 *db = NULL;
    self_path(argv[0], &self);
    int rc = sqlite3_open(":memory:", &db) == SQLITE_OK ? 0 : -1;
    if (rc == 0)
        rc = hook_claude_setup(db, self.ptr, json, &text, &e);
    if (rc == 0)
        fputs(text.ptr, out);
    else
        fprintf(err, "vade setup: %s\n", e.len ? e.ptr : "cannot open SQLite");
    sqlite3_close(db);
    buf_free(&self);
    buf_free(&text);
    buf_free(&e);
    return rc == 0 ? 0 : 1;
}

static int cmd_doctor(int argc, char *const argv[], FILE *out, FILE *err)
{
    if (argc != 2) {
        fputs("usage: vade doctor\n", err);
        return 2;
    }
    struct buf self = BUF_INIT, claude = BUF_INIT;
    char cwd[PATH_MAX];
    const char *dir = getenv("CLAUDE_CONFIG_DIR"), *home = getenv("HOME");
    self_path(argv[0], &self);
    if (dir && *dir)
        buf_puts(&claude, dir);
    else if (home && *home)
        buf_printf(&claude, "%s/.claude", home);
    struct doctor_env env = {
        self.ptr, claude.len ? claude.ptr : NULL, getcwd(cwd, sizeof cwd), now_ms(), disabled(),
    };
    enum doctor_level lv = doctor_run(&env, out);
    buf_free(&self);
    buf_free(&claude);
    return lv == DOCTOR_FAIL ? 1 : 0;
}

static int cmd_mcp(int argc, char *const argv[], FILE *in, FILE *out, FILE *err)
{
    const char *project = NULL;
    char cwd[PATH_MAX];
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--project") == 0 && i + 1 < argc && !project) {
            project = argv[++i];
        } else {
            fputs("usage: vade mcp [--project DIR]\n", err);
            return 2;
        }
    }

    /* Claude Code names the project in the server's environment. */
    const char *env = getenv("CLAUDE_PROJECT_DIR");
    if (!project)
        project = env && *env ? env : getcwd(cwd, sizeof cwd);

    struct mcp m;
    struct buf e = BUF_INIT;
    if (mcp_open(&m, project, &e) != 0) {
        fprintf(err, "vade mcp: %s\n", e.ptr);
        buf_free(&e);
        return 1;
    }
    struct sigaction ign, old;
    memset(&ign, 0, sizeof ign);
    ign.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &ign, &old);
    int rc = mcp_serve(&m, in, out);
    sigaction(SIGPIPE, &old, NULL);
    mcp_close(&m);
    buf_free(&e);
    return rc == 0 ? 0 : 1;
}

/* Dispatch ----------------------------------------------------------------- */

/* Tests for a command's bare words: which of how many this one is. */
static int word_none(const char *w, int nth, int bare)
{
    (void)w;
    (void)nth;
    (void)bare;
    return 0;
}

static int word_one(const char *w, int nth, int bare)
{
    (void)w;
    (void)nth;
    return bare == 1;
}

static int word_url(const char *w, int nth, int bare)
{
    (void)nth;
    return bare == 1 && strpbrk(w, "/:.") != NULL;
}

static int word_file(const char *w, int nth, int bare)
{
    (void)nth;
    return bare == 1 && (strcmp(w, "-") == 0 || strpbrk(w, "/.") || access(w, F_OK) == 0);
}

/* Any bare word, so a value typed as an argument reaches the command that refuses it. */
static int word_any(const char *w, int nth, int bare)
{
    (void)w;
    (void)nth;
    (void)bare;
    return 1;
}

static int word_signature(const char *w, int nth, int bare)
{
    (void)nth;
    return strchr(w, ':') || (bare == 1 && !lookup_stopword(w));
}

/* Any line can be a command, unless it opens the way a sentence does. */
static int word_command(const char *w, int nth, int bare)
{
    (void)bare;
    return nth > 0 || !lookup_stopword(w);
}

static const struct {
    const char *name;
    const char *valued[3]; /* options that can follow a bare word and take the next one */
    int (*word)(const char *w, int nth, int bare);
} command_args[] = {
    {"help", {NULL}, word_none},
    {"version", {NULL}, word_none},
    {"new", {NULL}, word_none},
    {"capture", {NULL}, word_none},
    {"sig", {NULL}, word_command},
    {"init", {NULL}, word_url},
    {"index", {NULL}, word_none},
    {"why", {NULL}, word_command},
    {"write", {"-n", "--session"}, word_signature},
    {"add", {NULL}, word_file},
    {"digest", {NULL}, word_none},
    {"quiz", {NULL}, word_none},
    {"sync", {NULL}, word_none},
    {"redact", {NULL}, word_any},
    {"completion", {NULL}, word_one},
    {"shell-init", {NULL}, word_one},
    {"setup", {NULL}, word_one},
    {"doctor", {NULL}, word_none},
    {"hook", {"--exit-code", "--cwd", "--session"}, word_one},
    {"mcp", {NULL}, word_none},
};

/* The index of the next bare word at or after i, or argc. Options belong to the command. */
static int next_bare(int argc, char *const argv[], const char *const valued[3], int i)
{
    for (; i < argc; i++) {
        const char *w = argv[i];
        if (w[0] != '-' || !w[1])
            return i;
        for (size_t k = 0; k < 3 && valued[k]; k++)
            i += strcmp(w, valued[k]) == 0;
    }
    return argc;
}

/*
 * A word that names a command claims the line only when the arguments fit that
 * command. An option right after it shows the command was meant, so the command
 * gets to report whatever is wrong with the rest.
 */
static int command_fits(int argc, char *const argv[])
{
    size_t row = 0;
    while (row < ARRAY_LEN(command_args) && strcmp(argv[1], command_args[row].name) != 0)
        row++;
    if (row == ARRAY_LEN(command_args) || (argc > 2 && argv[2][0] == '-' && argv[2][1]))
        return 1;

    const char *const *valued = command_args[row].valued;
    int bare = 0, nth = 0;
    for (int i = next_bare(argc, argv, valued, 2); i < argc;
         i = next_bare(argc, argv, valued, i + 1))
        bare++;
    for (int i = next_bare(argc, argv, valued, 2); i < argc;
         i = next_bare(argc, argv, valued, i + 1))
        if (!command_args[row].word(argv[i], nth++, bare))
            return 0;
    return 1;
}

int cli_main(int argc, char *const argv[], FILE *in, FILE *out, FILE *err)
{
    const char *cmd = argc > 1 ? argv[1] : "help";
    if (argc > 1 && !command_fits(argc, argv))
        return cmd_query(argc, argv, 1, out, err);
    if (strcmp(cmd, "help") == 0 || strcmp(cmd, "-h") == 0 || strcmp(cmd, "--help") == 0) {
        fputs(usage, out);
        return 0;
    }
    if (strcmp(cmd, "version") == 0 || strcmp(cmd, "--version") == 0) {
        fprintf(out, "vade %s\n", VADE_VERSION);
        return 0;
    }
    if (strcmp(cmd, "new") == 0)
        return cmd_new(argc, argv, out, err);
    if (strcmp(cmd, "capture") == 0)
        return cmd_capture(argc, in, err);
    if (strcmp(cmd, "sig") == 0)
        return cmd_sig(argc, argv, out, err);
    if (strcmp(cmd, "init") == 0)
        return cmd_init(argc, argv, out, err);
    if (strcmp(cmd, "index") == 0)
        return cmd_index(argc, out, err);
    if (strcmp(cmd, "why") == 0)
        return cmd_why(argc, argv, out, err);
    if (strcmp(cmd, "write") == 0)
        return cmd_write(argc, argv, out, err);
    if (strcmp(cmd, "add") == 0)
        return cmd_add(argc, argv, in, out, err);
    if (strcmp(cmd, "digest") == 0)
        return cmd_digest(argc, argv, out, err);
    if (strcmp(cmd, "quiz") == 0)
        return cmd_quiz(argc, argv, in, out, err);
    if (strcmp(cmd, "sync") == 0)
        return cmd_sync(argc, out, err);
    if (strcmp(cmd, "redact") == 0)
        return cmd_redact(argc, argv, in, out, err);
    if (strcmp(cmd, "completion") == 0)
        return cmd_completion(argc, argv, out, err);
    if (strcmp(cmd, "__complete") == 0)
        return cmd_complete(argc, argv, out);
    if (strcmp(cmd, "hook") == 0 || strcmp(cmd, CLI_HOOK_WORKER) == 0)
        return cmd_hook(argc, argv, in, err);
    if (strcmp(cmd, "shell-init") == 0)
        return cmd_shell_init(argc, argv, out, err);
    if (strcmp(cmd, "setup") == 0)
        return cmd_setup(argc, argv, out, err);
    if (strcmp(cmd, "doctor") == 0)
        return cmd_doctor(argc, argv, out, err);
    if (strcmp(cmd, "mcp") == 0)
        return cmd_mcp(argc, argv, in, out, err);
    if (strcmp(cmd, "--") == 0)
        return cmd_query(argc, argv, 2, out, err);
    if (cmd[0] == '-') {
        fprintf(err, "vade: unknown option '%s'\n\n%s", cmd, usage);
        return 2;
    }
    return cmd_query(argc, argv, 1, out, err);
}
