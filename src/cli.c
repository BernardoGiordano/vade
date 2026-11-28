#include "cli.h"

#include "analyze.h"
#include "author.h"
#include "capture.h"
#include "card.h"
#include "complete.h"
#include "config.h"
#include "data.h"
#include "digest.h"
#include "doctor.h"
#include "draft.h"
#include "entry.h"
#include "harness.h"
#include "hook.h"
#include "install.h"
#include "kb.h"
#include "logdb.h"
#include "lookup.h"
#include "mcp.h"
#include "proc.h"
#include "quiz.h"
#include "redact.h"
#include "shim.h"
#include "sig.h"
#include "status.h"
#include "sync.h"
#include "term.h"
#include "util.h"
#include "worth.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define SIG_WIDTH_MAX 48
#define EXAMPLE_MAX   72

/* The rows vade new shows by default. */
#define QUEUE_SHOWN 20

/* The entries vade list --recent shows by default. */
#define RECENT_SHOWN 10

/* How long the last captures of a vade wrap may trail the agent's exit, and how often to look. */
#define WRAP_SETTLE_MS 1000
#define WRAP_POLL_MS   100

#define STR_(x) #x
#define STR(x)  STR_(x)

/* Print c's usage. Returns 2, its exit status. */
static int usage(const struct cli_command *c, struct term *t);

static const char kb_readme[] =
    "# vade knowledge base\n"
    "\n"
    "Entries live in `<tool>/<slug>.md`. `index.tsv` is generated: run `vade index`\n"
    "after editing entries by hand.\n";

/* What a Markdown viewer or an editor leaves in a base, which is no entry. */
static const char kb_gitignore[] = ".obsidian/\n"
                                   ".trash/\n"
                                   ".vscode/\n"
                                   ".idea/\n"
                                   ".DS_Store\n"
                                   "*.swp\n"
                                   "*~\n";

/* A count such as -n takes: a decimal number from 1 up, in range. Returns -1 for anything else. */
static int parse_count(const char *s, size_t *out)
{
    char *end;
    errno = 0;
    long n = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end || n <= 0)
        return -1;
    *out = (size_t)n;
    return 0;
}

/* Read the count option name took into *out, which keeps its default when the option is absent. */
static int count_opt(const struct cli_args *a, const char *name, size_t *out, struct term *err)
{
    const char *v = cli_opt(a, name);
    if (v && parse_count(v, out) != 0) {
        term_say(err, "%s needs a positive number", name);
        return -1;
    }
    return 0;
}

/* The words after the options, one space between each. */
static void join_words(const struct cli_args *a, struct buf *out)
{
    for (int k = 0; k < a->n; k++)
        buf_printf(out, "%s%s", k ? " " : "", a->words[k]);
}

/* vade new ----------------------------------------------------------------- */

/* A time a person reads, or ? when it is unknown. */
static void format_time(long long ms, char *out, size_t cap)
{
    time_t t = (time_t)(ms / 1000);
    struct tm tm;
    if (ms == 0 || !localtime_r(&t, &tm) || strftime(out, cap, "%Y-%m-%d %H:%M", &tm) == 0)
        snprintf(out, cap, "?");
}

static void add_count(const char *agent, long long count, long long last_ms, void *ud)
{
    (void)agent;
    (void)last_ms;
    *(long long *)ud += count;
}

/* The first limit rows of a queue, or all when limit is 0, with the reason each ranks there. */
static void queue_table(const struct worth_list *rows, size_t limit, struct term *out)
{
    size_t shown = limit && limit < rows->n ? limit : rows->n;
    struct term_table tb;
    term_table_init(&tb, 5);
    tb.head = 1;
    tb.right = 1;
    tb.cap[3] = SIG_WIDTH_MAX;
    term_table_add(&tb,
                   (const char *const[]){"COUNT", "LAST SEEN", "REASON", "SIGNATURE", "EXAMPLE"});
    for (size_t k = 0; k < shown; k++) {
        char when[32], count[24];
        struct buf ex = BUF_INIT;
        format_time(rows->v[k].last_ms, when, sizeof when);
        snprintf(count, sizeof count, "%lld", rows->v[k].count);
        one_line(rows->v[k].example, EXAMPLE_MAX, &ex);
        term_table_add(&tb, (const char *const[]){count, when, worth_reason(rows->v[k].level),
                                                  rows->v[k].fine, buf_str(&ex)});
        buf_free(&ex);
    }
    term_table_print(out, &tb);
    term_table_free(&tb);
}

static int cmd_new(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    (void)in;
    struct worth_list rows = {NULL, 0, 0};
    long long captured = 0;
    size_t limit = QUEUE_SHOWN;
    if (count_opt(args, "-n", &limit, err) != 0)
        return 2;
    if (cli_opt(args, "--all"))
        limit = 0;
    int json = cli_opt(args, "--json") != NULL;

    struct buf e = BUF_INIT, text = BUF_INIT;
    struct kbset kbs;
    sqlite3 *db = NULL;
    char cwd[PATH_MAX];
    int rc = kbset_open(&kbs, getcwd(cwd, sizeof cwd) ? cwd : NULL, &e);
    if (rc == 0) {
        rc = capture_open(&db, &e);
        if (rc == 0)
            rc = worth_queue(db, &kbs, &rows, &e);
        if (rc == 0 && rows.n == 0 && !json)
            rc = logdb_agents(db, add_count, &captured, &e);
        kbset_free(&kbs);
    }
    sqlite3_close(db);
    if (rc == 0 && json)
        rc = data_queue(&rows, limit, &text, &e);
    if (rc != 0)
        term_say(err, "%s", buf_str(&e));

    if (rc == 0 && json)
        term_raw(out, text.ptr);
    else if (rc == 0 && rows.n == 0 && captured == 0)
        term_line(
            out,
            "Nothing queued: vade has captured no commands yet. Run 'vade doctor' to see why.");
    else if (rc == 0 && rows.n == 0)
        term_line(out,
                  "Nothing queued: vade has captured %lld command%s, and each has an entry, was "
                  "declined or is not worth one.",
                  captured, captured == 1 ? "" : "s");
    if (rc == 0 && rows.n > 0 && !json)
        queue_table(&rows, limit, out);
    worth_list_free(&rows);
    buf_free(&e);
    buf_free(&text);
    return rc == 0 ? 0 : 1;
}

/* vade capture, vade sig --------------------------------------------------- */

static int cmd_capture(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    (void)args;
    (void)out;
    struct buf input = BUF_INIT, e = BUF_INIT;
    struct capture c;
    sqlite3 *db = NULL;
    int stored = 0, rc = 1;

    if (read_all(in, CAPTURE_MAX_INPUT, &input) != 0) {
        term_say(err, "input unreadable or over %u bytes", CAPTURE_MAX_INPUT);
    } else if (capture_open(&db, &e) != 0 || capture_parse_json(db, input.ptr, &c, &e) != 0) {
        term_say(err, "%s", buf_str(&e));
    } else {
        rc = capture_store(db, &c, &stored, &e) == 0 ? 0 : 1;
        if (rc != 0)
            term_say(err, "%s", buf_str(&e));
        capture_free(&c);
    }
    sqlite3_close(db);
    buf_free(&input);
    buf_free(&e);
    return rc;
}

static int cmd_sig(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    (void)in;
    (void)err;
    struct buf cmd = BUF_INIT;
    join_words(args, &cmd);
    struct analysis a;
    analyze(cmd.ptr, &a);
    if (a.dropped) {
        term_line(out, "dropped: the command matches the denylist and is never logged");
    } else {
        struct term_table tb;
        term_table_init(&tb, 2);
        tb.indent = 2;
        tb.cap[0] = SIG_WIDTH_MAX;
        for (size_t k = 0; k < a.ninv; k++)
            term_table_add(&tb, (const char *const[]){a.inv[k].fine, a.inv[k].text});
        term_line(out, "%s", a.redacted);
        term_table_print(out, &tb);
        term_table_free(&tb);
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
    struct strlist looked; /* entries a script read as JSON */
    int has_model;
    char today[16];
    char cwd[PATH_MAX];
};

static int ctx_open(struct ctx *c, struct term *err)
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
        term_say(err, "%s", buf_str(&e));
    buf_free(&e);
    return rc;
}

/*
 * Remember what the user read, for vade quiz, and count what a script read
 * apart from it, as a lookup. Reading still works if this cannot.
 */
static void ctx_note_opened(struct ctx *c)
{
    struct buf e = BUF_INIT;
    sqlite3 *db = NULL;
    int rc = c->opened.n || c->looked.n ? capture_open(&db, &e) : 0;
    for (size_t k = 0; rc == 0 && k < c->opened.n; k++)
        rc = logdb_open_mark(db, c->opened.v[k], now_ms(), &e);
    for (size_t k = 0; rc == 0 && k < c->looked.n; k++)
        rc = logdb_lookup_mark(db, c->looked.v[k], now_ms(), &e);
    if (rc != 0)
        log_error("vade", buf_str(&e));
    sqlite3_close(db);
    strlist_free(&c->opened);
    strlist_free(&c->looked);
    buf_free(&e);
}

static void ctx_close(struct ctx *c)
{
    ctx_note_opened(c);
    config_free(&c->cfg);
    kbset_free(&c->kbs);
    model_free(&c->model);
}

static int ctx_has_kb(const struct ctx *c, struct term *err)
{
    if (c->kbs.has_global || c->kbs.has_project)
        return 1;
    term_say(err, "no knowledge base yet; run 'vade init' to start one");
    return 0;
}

/* 0 with a model, 1 without one, -1 when the model key is malformed. */
static int ctx_model(struct ctx *c, struct term *err)
{
    struct buf e = BUF_INIT;
    int rc = model_init(&c->model, &c->cfg, &e);
    c->has_model = rc == 0;
    if (rc < 0)
        term_say(err, "config.toml: %s", e.ptr);
    buf_free(&e);
    return rc;
}

static struct kb *ctx_target(struct ctx *c, int project, struct term *err)
{
    if (project && c->kbs.has_project)
        return &c->kbs.project;
    if (project) {
        term_say(err, "no project knowledge base here; run 'vade init --project' at the project "
                      "root");
        return NULL;
    }
    if (c->kbs.has_global)
        return &c->kbs.global;
    term_say(err, "no knowledge base yet; run 'vade init' to start one");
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

/* How a read shows an entry. SHOW_RAW, last, prints the file and renders no card. */
enum show { SHOW_CARD, SHOW_FLAGS, SHOW_FULL, SHOW_RAW };

/* Print the entry with this id in kb as how asks, about the signature fine. */
static int show_entry(struct ctx *c, const struct kb *kb, const char *id, enum show how,
                      const char *fine, struct term *out, struct term *err)
{
    static const enum card_kind kinds[] = {
        [SHOW_CARD] = CARD_QUERY,
        [SHOW_FLAGS] = CARD_FLAGS,
        [SHOW_FULL] = CARD_FULL,
    };
    _Static_assert(ARRAY_LEN(kinds) == SHOW_RAW, "every show but SHOW_RAW renders a card");
    struct buf path = BUF_INIT, text = BUF_INIT, md = BUF_INIT, e = BUF_INIT, hint = BUF_INIT;
    struct entry en;
    int rc = -1;
    kb_entry_path(kb, id, &path);
    if (read_file(path.ptr, ENTRY_MAX_SIZE, &text) != 0) {
        term_say(err, "%s: %s; run 'vade index' if you moved it", path.ptr, strerror(errno));
    } else if (how == SHOW_RAW) {
        term_raw(out, text.ptr);
        rc = 0;
    } else if (entry_parse(text.ptr, &en, &e) != 0) {
        term_say(err, "%s: %s", path.ptr, e.ptr);
    } else {
        card_render(&en, kinds[how], fine, &md);
        term_markdown(out, md.ptr);
        if (how != SHOW_FULL) {
            buf_printf(&hint, "vade --full %s", id);
            term_hint(out, hint.ptr, "the whole entry");
        }
        entry_free(&en);
        rc = 0;
    }
    if (rc == 0)
        strlist_add(&c->opened, id);
    buf_free(&path);
    buf_free(&text);
    buf_free(&md);
    buf_free(&e);
    buf_free(&hint);
    return rc;
}

/* Print the visible entry with this id. */
static void show_id(struct ctx *c, const char *id, enum show how, const char *fine,
                    struct term *out, struct term *err)
{
    const struct kb *kb =
        c->kbs.has_project && kb_get(&c->kbs.project, id) ? &c->kbs.project : &c->kbs.global;
    show_entry(c, kb, id, how, fine, out, err);
}

/* vade init ---------------------------------------------------------------- */

static int write_new(const char *path, const char *text, struct term *err)
{
    if (write_file(path, text, strlen(text)) == 0)
        return 0;
    term_say(err, "write %s: %s", path, strerror(errno));
    return -1;
}

static void say_skipped(const char *warn, struct term *err);

/* Copy every entry on the shelf at shelf_root into dst and rebuild dst's index. dst->root
   must already exist. Leaves the shelf itself alone; the caller removes it once this
   succeeds. */
static int promote_shelf(const char *shelf_root, struct kb *dst, struct term *err)
{
    struct kb shelf;
    struct buf warn = BUF_INIT, e = BUF_INIT;
    memset(&shelf, 0, sizeof shelf);
    int rc = kb_scan(shelf_root, &shelf, &warn, &e);
    say_skipped(buf_str(&warn), err);
    for (size_t k = 0; rc == 0 && k < shelf.n; k++)
        rc = kb_write_entry(dst, &shelf.ents[k], &e);
    buf_reset(&warn);
    if (rc == 0)
        rc = kb_reindex(dst, &warn, &e);
    say_skipped(buf_str(&warn), err);
    if (rc != 0)
        term_say(err, "%s", e.ptr);
    kb_free(&shelf);
    buf_free(&warn);
    buf_free(&e);
    return rc;
}

static int init_project(const char *cwd, struct term *out, struct term *err)
{
    struct buf root = BUF_INIT, index = BUF_INIT, shelf_root = BUF_INIT, shelf_name = BUF_INIT,
               e = BUF_INIT;
    buf_printf(&root, "%s/.vade/kb", cwd);
    buf_printf(&index, "%s/index.tsv", root.ptr);
    int rc = 1;
    struct stat st;
    if (stat(root.ptr, &st) == 0) {
        term_say(err, "%s already exists", root.ptr);
        goto done;
    }

    int found = kb_find_shelf(cwd, &shelf_root, &shelf_name, &e);
    if (found < 0) {
        term_say(err, "%s", e.ptr);
        goto done;
    }
    found = found && stat(shelf_root.ptr, &st) == 0 && S_ISDIR(st.st_mode);
    if (mkdir_p(root.ptr, 0755) != 0) {
        term_say(err, "create %s: %s", root.ptr, strerror(errno));
        goto done;
    }

    size_t promoted = 0;
    if (found) {
        struct kb dst;
        memset(&dst, 0, sizeof dst);
        dst.root = xstrdup(root.ptr);
        dst.scope = xstrdup(shelf_name.ptr);
        int ok = promote_shelf(shelf_root.ptr, &dst, err) == 0;
        promoted = dst.n;
        kb_free(&dst);
        if (!ok)
            goto done;

        /* The shelf's own directory holds nothing but its kb. */
        *strrchr(shelf_root.ptr, '/') = '\0';
        if (remove_tree(shelf_root.ptr) != 0)
            term_say(out, "the shelf at %s could not be removed: %s; remove it by hand",
                     shelf_root.ptr, strerror(errno));
    } else if (write_new(index.ptr, KB_INDEX_HEADER "\n", err) != 0) {
        goto done;
    }

    if (promoted)
        term_line(out,
                  "Project knowledge base ready in %s, with %zu entr%s promoted from the shelf.\n"
                  "vade leaves changes there uncommitted (project_review); commit them with the "
                  "project.",
                  root.ptr, promoted, promoted == 1 ? "y" : "ies");
    else
        term_line(out,
                  "Project knowledge base ready in %s.\n"
                  "vade leaves changes there uncommitted (project_review); commit them with the "
                  "project.",
                  root.ptr);
    rc = 0;
done:
    buf_free(&root);
    buf_free(&index);
    buf_free(&shelf_root);
    buf_free(&shelf_name);
    buf_free(&e);
    return rc;
}

/* Whether path is missing, or a directory with nothing in it, such as a folder a notes app
   just made. */
static int vacant(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0)
        return errno == ENOENT;
    DIR *d = S_ISDIR(st.st_mode) ? opendir(path) : NULL;
    if (!d)
        return 0;
    const struct dirent *de;
    int empty = 1;
    while (empty && (de = readdir(d)) != NULL)
        empty = strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0;
    closedir(d);
    return empty;
}

/* A file a fresh base starts with, in root. */
static int init_file(const char *root, const char *name, const char *text, struct term *err)
{
    struct buf path = BUF_INIT;
    buf_printf(&path, "%s/%s", root, name);
    int rc = write_new(path.ptr, text, err);
    buf_free(&path);
    return rc;
}

static int init_global(const char *url, struct term *out, struct term *err)
{
    struct buf home = BUF_INIT, root = BUF_INIT, path = BUF_INIT, top = BUF_INIT, e = BUF_INIT;
    struct kb kb;
    enum kb_repo where = KB_REPO_OWN;
    int rc = 1, committed = 0;
    memset(&kb, 0, sizeof kb);
    if (kb_global_root(&root, &e) != 0 || vade_home(&home) != 0) {
        term_say(err, "%s", buf_str(&e));
        goto done;
    }
    if (!vacant(root.ptr)) {
        term_say(err, "%s already exists", root.ptr);
        goto done;
    }
    if (mkdir_p(home.ptr, 0700) != 0) {
        term_say(err, "create %s: %s", home.ptr, strerror(errno));
        goto done;
    }
    if (url) {
        if (kb_git_clone(url, root.ptr, &e) != 0) {
            term_say(err, "%s", e.ptr);
            goto done;
        }
    } else if (mkdir_p(root.ptr, 0755) != 0 || kb_repo(root.ptr, &where, &top, &e) != 0 ||
               (where == KB_REPO_NONE && kb_git_init(root.ptr, &e) != 0)) {
        term_say(err, "%s", e.len ? e.ptr : strerror(errno));
        goto done;
    } else if (init_file(root.ptr, "README.md", kb_readme, err) != 0 ||
               (where != KB_REPO_OUTER &&
                init_file(root.ptr, ".gitignore", kb_gitignore, err) != 0)) {
        goto done;
    }

    /* A fresh base gets its first commit; a clone only when it had no index yet. Inside a
       larger repository, kb_commit leaves it to that repository's owner. */
    buf_printf(&path, "%s/index.tsv", root.ptr);
    if (!url || access(path.ptr, F_OK) != 0) {
        kb.root = xstrdup(root.ptr);
        kb.scope = xstrdup("global");
        struct buf warn = BUF_INIT;
        if (kb_reindex(&kb, &warn, &e) != 0) {
            term_say(err, "%s", e.ptr);
            buf_free(&warn);
            goto done;
        }
        buf_free(&warn);
        const char *paths[] = {"index.tsv", "README.md", ".gitignore"};
        if (kb_commit(&kb, paths, url ? 1 : 3, "vade: start a knowledge base", &committed, &e) != 0)
            term_say(err, "the knowledge base is ready but not committed: %s", e.ptr);
    }

    buf_reset(&path);
    buf_printf(&path, "%s/config.toml", home.ptr);
    if (access(path.ptr, F_OK) != 0 && write_new(path.ptr, config_template, err) != 0)
        goto done;
    if (where == KB_REPO_OUTER)
        term_line(out,
                  "Knowledge base ready in %s, inside the repository at %s. vade writes entries "
                  "there and leaves committing them to you.\nChoose a model in %s to draft "
                  "entries.",
                  root.ptr, top.ptr, path.ptr);
    else
        term_line(out, "Knowledge base ready in %s.\nChoose a model in %s to draft entries.",
                  root.ptr, path.ptr);
    rc = 0;
done:
    kb_free(&kb);
    buf_free(&home);
    buf_free(&root);
    buf_free(&path);
    buf_free(&top);
    buf_free(&e);
    return rc;
}

static int cmd_init(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    (void)in;
    int project = cli_opt(args, "--project") != NULL;
    const char *url = args->n ? args->words[0] : NULL;
    if (project && url) {
        term_say(err, "a project knowledge base lives in the project's own repository, so "
                      "--project takes no URL");
        return 2;
    }
    if (project) {
        char cwd[PATH_MAX];
        if (!getcwd(cwd, sizeof cwd)) {
            term_say(err, "%s", strerror(errno));
            return 1;
        }
        return init_project(cwd, out, err);
    }
    return init_global(url, out, err);
}

/* vade index --------------------------------------------------------------- */

/* Each line of warn on err, as a file left alone. The last line may lack its newline. */
static void say_skipped(const char *warn, struct term *err)
{
    for (const char *p = warn; *p;) {
        size_t n = strcspn(p, "\n");
        term_say(err, "skipped %.*s", (int)n, p);
        p += n + (p[n] == '\n');
    }
}

static int reindex_one(struct kb *kb, struct term *out, struct term *err)
{
    struct buf warn = BUF_INIT, e = BUF_INIT;
    int rc = kb_reindex(kb, &warn, &e);
    say_skipped(buf_str(&warn), err);
    if (rc == 0)
        term_line(out, "indexed %zu entr%s in %s", kb->n, kb->n == 1 ? "y" : "ies", kb->root);
    else
        term_say(err, "%s", e.ptr);
    buf_free(&warn);
    buf_free(&e);
    return rc;
}

static int cmd_index(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    (void)args;
    (void)in;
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

static void heal(struct ctx *c, const struct kb *kb, const char *id, const char *query,
                 struct term *err)
{
    struct author a;
    struct author_result r;
    struct buf e = BUF_INIT;
    char *alias = alias_of(query);
    ctx_author(c, &c->kbs.global, &a);
    if (author_alias(&a, kb, id, alias, &r, &e) == 0) {
        term_say(err, "'%s' is now an alias of %s", alias, id);
        if (r.commit_error)
            term_say(err, "%s is written but not committed: %s", id, r.commit_error);
    } else {
        term_say(err, "%s", e.ptr);
    }
    author_result_free(&r);
    free(alias);
    buf_free(&e);
}

/* vade and a query, quoted for a shell when it needs it. */
static void query_command(const char *query, struct buf *out)
{
    buf_puts(out, "vade ");
    if (strpbrk(query, "|&;<>()$`\\\"'*?[]#~!{}"))
        shell_quote(query, out);
    else
        buf_puts(out, query);
}

/* List the hits, and on a terminal ask which to read. Returns the pick, or -1. */
static int list_hits(const struct lookup *l, const char *query, FILE *in, struct term *out)
{
    struct term_table tb;
    term_table_init(&tb, 3);
    tb.indent = 2;
    tb.right = 1;
    for (size_t k = 0; k < l->n; k++) {
        const struct entry *e = l->v[k].item.e;
        char num[24];
        snprintf(num, sizeof num, "%zu", k + 1);
        term_table_add(&tb, (const char *const[]){num, e->id, e->aliases.n ? e->aliases.v[0] : ""});
    }
    term_line(out, "Several entries match '%s':", query);
    term_table_print(out, &tb);
    term_table_free(&tb);
    if (out->tty && isatty(fileno(in)))
        return term_pick(out, in, l->n);
    term_hint(out, "vade <id>", "reads one");
    return -1;
}

static int cmd_query(const struct cli_args *args, enum show how, FILE *in, struct term *out,
                     struct term *err)
{
    struct buf q = BUF_INIT;
    struct ctx c;
    join_words(args, &q);
    if (q.len == 0) {
        buf_free(&q);
        return usage(args->cmd, err);
    }
    int rc = ctx_open(&c, err) == 0 && ctx_has_kb(&c, err) ? 0 : 1;
    if (rc == 0) {
        struct view v;
        struct lookup l;
        kbset_view(&c.kbs, &v);
        lookup_query(&v, q.ptr, &l);
        struct buf note = BUF_INIT, hint = BUF_INIT;
        lookup_note(&l, q.ptr, &note);
        if (note.len)
            term_line(err, "%s", note.ptr);
        buf_free(&note);

        if (l.n == 0) {
            if (l.suggest) {
                query_command(l.suggest, &hint);
                term_hint(err, hint.ptr, "looks that up");
            }
            rc = 1;
        } else if (l.several) {
            int k = list_hits(&l, q.ptr, in, out);
            if (k >= 0)
                show_entry(&c, l.v[k].item.kb, l.v[k].item.e->id, how, l.v[k].fine, out, err);
        } else {
            for (size_t k = 0; k < l.n; k++) {
                if (k)
                    term_raw(out, "\n");
                show_entry(&c, l.v[k].item.kb, l.v[k].item.e->id, how, l.v[k].fine, out, err);
            }
            if (l.learn) {
                char *id = xstrdup(l.v[0].item.e->id);
                heal(&c, l.v[0].item.kb, id, q.ptr, err);
                free(id);
            }
        }
        buf_free(&hint);
        lookup_free(&l);
        view_free(&v);
    }
    ctx_close(&c);
    buf_free(&q);
    return rc;
}

/* vade <query>, and vade -- <query>, where everything after -- is the query. */
static int cmd_lookup(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    return cmd_query(args, SHOW_CARD, in, out, err);
}

static int cmd_full(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    return cmd_query(args, SHOW_FULL, in, out, err);
}

static int cmd_raw(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    return cmd_query(args, SHOW_RAW, in, out, err);
}

/*
 * vade --json <query>: what lookup_query returns, for a script. It lists
 * alternatives and never asks, and it teaches no alias, since a script may send
 * a query as it is typed.
 */
static int cmd_json(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    (void)in;
    struct buf q = BUF_INIT;
    struct ctx c;
    join_words(args, &q);
    if (q.len == 0) {
        buf_free(&q);
        return usage(args->cmd, err);
    }
    int rc = ctx_open(&c, err) == 0 && ctx_has_kb(&c, err) ? 0 : 1;
    if (rc == 0) {
        struct view v;
        struct lookup l;
        struct buf text = BUF_INIT, e = BUF_INIT;
        kbset_view(&c.kbs, &v);
        lookup_query(&v, q.ptr, &l);
        if (data_lookup(&l, q.ptr, &c.looked, &text, &e) == 0)
            term_raw(out, text.ptr);
        else
            term_say(err, "%s", buf_str(&e));
        rc = text.len && l.n ? 0 : 1;
        buf_free(&text);
        buf_free(&e);
        lookup_free(&l);
        view_free(&v);
    }
    ctx_close(&c);
    buf_free(&q);
    return rc;
}

/* vade list ---------------------------------------------------------------- */

/* An entry's aliases, "; " between them. */
static void aliases_line(const struct entry *e, struct buf *out)
{
    for (size_t k = 0; k < e->aliases.n; k++)
        buf_printf(out, "%s%s", k ? "; " : "", e->aliases.v[k]);
}

/* The entries of v, under a title per base when both bases have some. */
static void list_table(const struct view *v, struct term *out)
{
    struct term_table tb;
    const struct kb *section = NULL;
    int titled = v->v[0].kb->project && !v->v[v->n - 1].kb->project;
    term_table_init(&tb, 2);
    tb.indent = titled ? 2 : 0;
    for (size_t k = 0; k < v->n; k++) {
        const struct entry *e = v->v[k].e;
        struct buf aliases = BUF_INIT;
        if (titled && v->v[k].kb != section) {
            struct buf title = BUF_INIT;
            section = v->v[k].kb;
            buf_printf(&title, section->project ? "project %s:" : "%s:", section->scope);
            term_table_title(&tb, title.ptr);
            buf_free(&title);
        }
        aliases_line(e, &aliases);
        term_table_add(&tb, (const char *const[]){e->id, buf_str(&aliases)});
        buf_free(&aliases);
    }
    term_table_print(out, &tb);
    term_table_free(&tb);
}

/* The first limit entries of v, newest first, with when each entered its base. */
static void recent_table(const struct view *v, const long long *added, size_t limit,
                         struct term *out)
{
    size_t shown = limit && limit < v->n ? limit : v->n;
    struct term_table tb;
    term_table_init(&tb, 3);
    tb.head = 1;
    term_table_add(&tb, (const char *const[]){"ADDED", "ID", "ALIASES"});
    for (size_t k = 0; k < shown; k++) {
        char when[32];
        struct buf aliases = BUF_INIT;
        format_time(added[k], when, sizeof when);
        aliases_line(v->v[k].e, &aliases);
        term_table_add(&tb, (const char *const[]){when, v->v[k].e->id, buf_str(&aliases)});
        buf_free(&aliases);
    }
    term_table_print(out, &tb);
    term_table_free(&tb);
}

/* Print v, newest first when recent is set, as a table or as JSON. Returns 0, or 1 with what
   went wrong said. */
static int list_print(struct ctx *c, struct view *v, int recent, size_t limit, int json,
                      struct term *out, struct term *err)
{
    long long *added = recent ? xreallocarray(NULL, v->n + 1, sizeof *added) : NULL;
    struct buf e = BUF_INIT, text = BUF_INIT;
    int rc = recent ? view_newest(v, &c->kbs, added, &e) : 0;
    if (rc == 0 && json)
        rc = data_list(v, added, recent ? limit : 0, &text, &e);
    if (rc != 0)
        term_say(err, "%s", buf_str(&e));
    else if (json)
        term_raw(out, text.ptr);
    else if (recent)
        recent_table(v, added, limit, out);
    else
        list_table(v, out);
    free(added);
    buf_free(&e);
    buf_free(&text);
    return rc == 0 ? 0 : 1;
}

static int cmd_list(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    (void)in;
    const char *tool = args->n ? args->words[0] : NULL;
    int recent = cli_opt(args, "--recent") != NULL, json = cli_opt(args, "--json") != NULL;
    size_t limit = RECENT_SHOWN;
    if (count_opt(args, "-n", &limit, err) != 0)
        return 2;
    if (!recent && cli_opt(args, "-n")) {
        term_say(err, "-n needs --recent");
        return usage(args->cmd, err);
    }
    struct ctx c;
    int rc = ctx_open(&c, err) == 0 && ctx_has_kb(&c, err) ? 0 : 1;
    if (rc == 0) {
        struct view all, v;
        kbset_view(&c.kbs, &all);
        view_involving(&all, tool, &v);
        if (v.n || json) {
            rc = list_print(&c, &v, recent, limit, json, out, err);
            if (rc == 0 && !json)
                term_hint(out, "vade <id>", "reads one");
        } else if (tool) {
            term_line(out, "No entry involves '%s'.", tool);
        } else {
            term_line(out, "The knowledge base has no entries yet.");
            term_hint(out, "vade new", "shows what is worth writing up");
        }
        view_free(&v);
        view_free(&all);
    }
    ctx_close(&c);
    return rc;
}

/* vade why ----------------------------------------------------------------- */

/* Explain one invocation. Returns 0 when an entry covers it. */
static int why_one(struct ctx *c, struct kb *target, sqlite3 *db, const struct invocation *inv,
                   int *printed, struct term *out, struct term *err)
{
    struct view v;
    kbset_view(&c->kbs, &v);
    const struct view_item *it = lookup_sig(&v, inv->fine);
    const struct view_item *near = it ? NULL : lookup_coarse(&v, inv->coarse);
    if (it || !c->has_model) {
        if (it || near) {
            if ((*printed)++)
                term_raw(out, "\n");
            show_entry(c, (it ? it : near)->kb, (it ? it : near)->e->id, SHOW_FLAGS, inv->fine, out,
                       err);
        }
        if (!it)
            term_say(err, "%s has no entry%s%s%s; set model in config.toml to draft one", inv->fine,
                     near ? " (" : "", near ? near->e->id : "",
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
    term_say(err, "drafting %s with %s", inv->fine,
             c->model.kind == MODEL_EXEC ? "the model command" : c->model.spec);
    ctx_author(c, target, &a);
    int rc = author_signature(&a, &sc, &r, &e);
    if (rc == 0) {
        author_report(&r, inv->fine, err, err);
        if ((*printed)++)
            term_raw(out, "\n");
        show_id(c, r.id, SHOW_FLAGS, inv->fine, out, err);
    } else {
        term_say(err, "%s: %s", inv->fine, e.ptr);
    }
    author_result_free(&r);
    sig_context_free(&sc);
    buf_free(&e);
    return rc;
}

static int cmd_why(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    (void)in;
    int project = cli_opt(args, "--project") != NULL;
    struct buf cmd = BUF_INIT;
    join_words(args, &cmd);
    if (cmd.len == 0) {
        buf_free(&cmd);
        return usage(args->cmd, err);
    }

    struct analysis an;
    analyze(cmd.ptr, &an);
    buf_free(&cmd);
    if (an.dropped) {
        term_say(err, "the command matches the denylist; vade never stores or sends it");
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
            term_say(err, "nothing in that command needs explaining");
        rc = missing ? 1 : 0;
        strlist_free(&seen);
    }
    sqlite3_close(db);
    ctx_close(&c);
    analysis_free(&an);
    return rc;
}

/* vade write --------------------------------------------------------------- */

/* The run a dry run stands for, and how far it goes. */
static void dry_run_hint(const struct cli_args *a, size_t want, struct term *out)
{
    struct buf cmd = BUF_INIT, what = BUF_INIT;
    buf_puts(&cmd, "vade");
    for (int i = 1; i < a->argc; i++)
        if (strcmp(a->argv[i], "--dry-run") != 0)
            buf_printf(&cmd, " %s", a->argv[i]);
    if (want)
        buf_printf(&what, "drafts in this order until %zu %s stored", want,
                   want == 1 ? "is" : "are");
    else
        buf_puts(&what, "drafts each in this order");
    buf_printf(&what, "; %d bad drafts in a row end the run", AUTHOR_STRIKES);
    term_hint(out, cmd.ptr, what.ptr);
    buf_free(&cmd);
    buf_free(&what);
}

static int cmd_write(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    (void)in;
    const char *session = cli_opt(args, "--session");
    size_t limit = 1;
    int project = cli_opt(args, "--project") != NULL, dry = cli_opt(args, "--dry-run") != NULL;
    if (count_opt(args, "-n", &limit, err) != 0)
        return 2;
    if (dry && args->n) {
        term_say(err, "--dry-run shows what the queue would draft; name no signatures");
        return 2;
    }
    if (cli_opt(args, "--all") || (session && limit == 1))
        limit = 0;
    struct strlist sigs = STRLIST_INIT;
    for (int k = 0; k < args->n; k++)
        strlist_add(&sigs, args->words[k]);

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
            term_say(err, "no model is configured; set model in config.toml");
        rc = m == 0 ? 0 : 1;
    }
    if (rc == 0 && capture_open(&db, &e) != 0) {
        term_say(err, "%s", e.ptr);
        rc = 1;
    }
    size_t want = 0;
    struct worth_list queue = {NULL, 0, 0};
    if (rc == 0 && sigs.n == 0) {
        want = limit;
        if ((session ? worth_session(db, &c.kbs, session, &queue, &e)
                     : worth_queue(db, &c.kbs, &queue, &e)) != 0) {
            term_say(err, "%s", e.ptr);
            rc = 1;
        }
        worth_sigs(&queue, &sigs);
        if (rc == 0 && sigs.n == 0)
            term_line(out, "Nothing to write: the queue is empty.");
    }

    if (rc == 0 && dry && sigs.n > 0) {
        queue_table(&queue, want, out);
        dry_run_hint(args, want, out);
    } else if (rc == 0 && sigs.n > 0) {
        struct author a;
        ctx_author(&c, target, &a);
        a.route = route;
        rc = author_write(&a, db, &sigs, want, out, err) == 0 ? 0 : 1;
    }
    worth_list_free(&queue);
    sqlite3_close(db);
    ctx_close(&c);
    strlist_free(&sigs);
    buf_free(&e);
    return rc;
}

/* vade add ----------------------------------------------------------------- */

static int cmd_add(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    const char *file = args->n ? args->words[0] : NULL;
    int project = cli_opt(args, "--project") != NULL;

    struct buf text = BUF_INIT, e = BUF_INIT;
    int rc;
    if (file && strcmp(file, "-") != 0) {
        rc = read_file(file, ENTRY_MAX_SIZE, &text);
    } else {
        rc = read_all(in, ENTRY_MAX_SIZE, &text);
        errno = rc != 0 && !ferror(in) ? EFBIG : errno;
    }
    if (rc != 0) {
        term_say(err, "%s: %s", file ? file : "stdin",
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
                term_say(err, "entry %zu: %s", k + 1, e.ptr);
            else
                term_say(err, "%s", e.ptr);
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

/* vade edit ---------------------------------------------------------------- */

/* Put text in a file named after entry id, in a new directory of its own. */
static int edit_file(const char *id, const char *text, struct buf *dir, struct buf *file,
                     struct term *err)
{
    const char *tmp = getenv("TMPDIR");
    buf_printf(dir, "%s/vade-edit-XXXXXX", tmp && *tmp ? tmp : "/tmp");
    if (!mkdtemp(dir->ptr)) {
        term_say(err, "%s: %s", dir->ptr, strerror(errno));
        buf_reset(dir);
        return -1;
    }
    buf_printf(file, "%s/%s.md", dir->ptr, strchr(id, '/') + 1);
    if (write_file_mode(file->ptr, text, strlen(text), 0600) == 0)
        return 0;
    term_say(err, "%s: %s", file->ptr, strerror(errno));
    rmdir(dir->ptr);
    buf_reset(dir);
    buf_reset(file);
    return -1;
}

/* Open path in $VISUAL, else $EDITOR, else vi, run by sh so it may take arguments. */
static int run_editor(const char *path, struct term *out, struct term *err)
{
    const char *editor = getenv("VISUAL");
    if (!editor || !*editor)
        editor = getenv("EDITOR");
    if (!editor || !*editor)
        editor = "vi";
    struct buf cmd = BUF_INIT, e = BUF_INIT;
    buf_printf(&cmd, "%s \"$1\"", editor);
    const char *argv[] = {"/bin/sh", "-c", cmd.ptr, "sh", path, NULL};
    int status = 0;
    fflush(out->f);
    fflush(err->f);
    int rc = proc_attach(argv, &status, &e);
    if (rc != 0)
        term_say(err, "%s", e.ptr);
    else if (status != 0)
        term_say(err, "%s exited with status %d", editor, status);
    buf_free(&cmd);
    buf_free(&e);
    return rc == 0 && status == 0 ? 0 : -1;
}

/*
 * Edit entry id in a copy, and hand each saved version to the author. A version
 * at fault opens again when the person asks; otherwise the copy stays for them.
 */
static int edit_loop(struct ctx *c, const struct kb *kb, const char *id, const char *before,
                     const char *file, FILE *in, struct term *out, struct term *err)
{
    struct buf text = BUF_INIT, e = BUF_INIT, hint = BUF_INIT;
    int rc = -1, again = 1;
    while (again && run_editor(file, out, err) == 0) {
        struct author a;
        struct author_result r;
        again = 0;
        buf_reset(&text);
        buf_reset(&e);
        if (read_file(file, ENTRY_MAX_SIZE, &text) != 0) {
            term_say(err, "%s: %s", file, strerror(errno));
        } else if (strcmp(text.ptr, before) == 0) {
            term_status(out, TONE_PLAIN, TERM_WORD, "unchanged", "%s", id);
            rc = 0;
        } else {
            ctx_author(c, &c->kbs.global, &a);
            if (author_edit(&a, kb, id, before, text.ptr, &r, &e) == 0) {
                author_report(&r, r.path, out, err);
                strlist_add(&c->opened, id);
                buf_printf(&hint, "vade %s", id);
                term_hint(out, hint.ptr, "reads it");
                rc = 0;
            } else {
                term_say(err, "%s", e.ptr);
                again = r.bad_draft && term_confirm(err, in, "Edit it again?");
                rc = again ? -1 : 1;
            }
            author_result_free(&r);
        }
    }
    buf_free(&text);
    buf_free(&e);
    buf_free(&hint);
    return rc;
}

static int cmd_edit(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    struct ctx c;
    struct view v;
    struct buf path = BUF_INIT, before = BUF_INIT, dir = BUF_INIT, file = BUF_INIT;
    const struct view_item *it = NULL;
    const char *id = args->words[0];
    int rc = ctx_open(&c, err) == 0 && ctx_has_kb(&c, err) ? 0 : 1;
    memset(&v, 0, sizeof v);
    if (rc == 0) {
        kbset_view(&c.kbs, &v);
        if (!(it = view_get(&v, id))) {
            term_say(err, "no entry has the id %s; vade list shows them", id);
            rc = 1;
        }
    }
    if (rc == 0) {
        kb_entry_path(it->kb, id, &path);
        if (read_file(path.ptr, ENTRY_MAX_SIZE, &before) != 0) {
            term_say(err, "%s: %s; run 'vade index' if you moved it", path.ptr, strerror(errno));
            rc = 1;
        } else if (edit_file(id, before.ptr, &dir, &file, err) != 0) {
            rc = 1;
        }
    }

    /* The author reloads the bases, so only the kb, not the view, outlives the first edit. */
    int keep = 0;
    if (rc == 0) {
        int done = edit_loop(&c, it->kb, id, before.ptr, file.ptr, in, out, err);
        rc = done == 0 ? 0 : 1;
        keep = done > 0;
        if (keep)
            term_say(err, "%s is unchanged; the edit is kept in %s", id, file.ptr);
    }
    if (dir.len && !keep && remove_tree(dir.ptr) != 0)
        term_say(err, "cannot remove %s: %s", dir.ptr, strerror(errno));
    view_free(&v);
    ctx_close(&c);
    buf_free(&path);
    buf_free(&before);
    buf_free(&dir);
    buf_free(&file);
    return rc;
}

/* vade skip ---------------------------------------------------------------- */

/* Why sig, which the queue does not hold, cannot be skipped. */
static void not_queued(const struct view *v, sqlite3 *db, const char *sig, struct term *err)
{
    const struct view_item *it = lookup_sig(v, sig);
    struct buf e = BUF_INIT;
    int seen = it ? 1 : logdb_seen(db, sig, &e);
    if (it)
        term_say(err, "%s has an entry, %s, so it is not queued", sig, it->e->id);
    else if (seen < 0)
        term_say(err, "%s", e.ptr);
    else if (seen == 0)
        term_say(err, "%s was never captured; vade new lists the queue", sig);
    else
        term_say(err, "%s is not in the queue; it was skipped already, or is not worth an entry",
                 sig);
    buf_free(&e);
}

static int cmd_skip(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    (void)in;
    struct buf e = BUF_INIT;
    struct kbset kbs;
    struct view v;
    struct worth_list queue = {NULL, 0, 0};
    struct strlist queued = STRLIST_INIT;
    sqlite3 *db = NULL;
    char cwd[PATH_MAX];
    memset(&v, 0, sizeof v);
    int rc = kbset_open(&kbs, getcwd(cwd, sizeof cwd) ? cwd : NULL, &e);
    if (rc == 0) {
        kbset_view(&kbs, &v);
        rc = capture_open(&db, &e);
        if (rc == 0)
            rc = worth_queue(db, &kbs, &queue, &e);
        worth_sigs(&queue, &queued);
    }
    if (rc != 0)
        term_say(err, "%s", buf_str(&e));
    int missed = 0;
    for (int k = 0; rc == 0 && k < args->n; k++) {
        const char *sig = args->words[k];
        if (!strlist_has(&queued, sig)) {
            not_queued(&v, db, sig, err);
            missed = 1;
        } else if (logdb_decline(db, sig, now_ms(), &e) == 0) {
            term_status(out, TONE_PLAIN, TERM_WORD, "skipped", "%s", sig);
        } else {
            term_say(err, "%s", e.ptr);
            rc = -1;
        }
    }
    if (rc == 0 && !missed)
        term_hint(out, "vade write <signature>", "still drafts one you skipped");
    sqlite3_close(db);
    kbset_free(&kbs);
    view_free(&v);
    worth_list_free(&queue);
    strlist_free(&queued);
    buf_free(&e);
    return rc == 0 && !missed ? 0 : 1;
}

/* vade digest -------------------------------------------------------------- */

static int disabled(void)
{
    const char *off = getenv("VADE_DISABLE");
    return off && *off && strcmp(off, "0") != 0;
}

/* The pattern comes from config.toml, so no compiler can check it. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
static size_t stamp(char *out, size_t n, const char *pattern, const struct tm *tm)
{
    return strftime(out, n, pattern, tm);
}
#pragma GCC diagnostic pop

/* Write the digest to digest_file, whose strftime patterns take the time now, so %G-W%V names
   one file a week. */
static int digest_deliver(const char *file, const char *text, long long now, struct term *err)
{
    struct buf path = BUF_INIT, e = BUF_INIT;
    char named[PATH_MAX] = "";
    time_t t = (time_t)(now / 1000);
    struct tm tm;
    int rc = -1;
    if (*file && (!localtime_r(&t, &tm) || stamp(named, sizeof named, file, &tm) == 0))
        term_say(err, "digest_file is longer than a path can be: %s", file);
    else if (config_path("digest_file", named, &path, &e) != 0)
        term_say(err, "%s", e.ptr);
    else if ((rc = write_file(path.ptr, text, strlen(text))) != 0)
        term_say(err, "write %s: %s", path.ptr, strerror(errno));
    buf_free(&path);
    buf_free(&e);
    return rc;
}

static int cmd_digest(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    (void)in;
    int once = cli_opt(args, "--once") != NULL, json = cli_opt(args, "--json") != NULL;
    if (once && disabled())
        return 0;

    struct ctx c;
    struct view v;
    struct digest_picks picks = {NULL, 0, 0};
    struct buf e = BUF_INIT, text = BUF_INIT;
    sqlite3 *db = NULL;
    char week[DIGEST_WEEK_SIZE];
    long long now = now_ms();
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
        digest_week(now, week, sizeof week);
        kbset_view(&c.kbs, &v);
        rc = capture_open(&db, &e);
        if (rc == 0)
            rc = digest_get(db, &v, now, week, &picks, &e);
        if (rc == 0 && picks.n)
            rc = logdb_digest_claim(db, week, now, &claimed, &e);
        if (rc == 0 && json)
            rc = data_digest(&v, week, &picks, &text, &e);
        else if (rc == 0)
            digest_render(&v, week, &picks, &text);
        if (rc != 0)
            term_say(err, "%s", buf_str(&e));
    }

    /* A script gets the week as data, and its reads count as lookups. The file is the
       person's copy, so only a digest a person reads lands there. */
    if (rc == 0 && json && (claimed || !once)) {
        term_raw(out, text.ptr);
        for (size_t k = 0; k < picks.n; k++)
            strlist_add(&c.looked, picks.v[k].id);
    }
    if (rc == 0 && !json && !text.len && !once)
        term_line(
            out, "Nothing for this week: agents ran nothing new that has an entry and has not been "
                 "in a digest.");
    if (rc == 0 && !json && text.len && (claimed || !once)) {
        term_markdown(out, text.ptr);
        if (c.cfg.digest_file && digest_deliver(c.cfg.digest_file, text.ptr, now, err) != 0)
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

static void format_day(long long ms, char *out, size_t cap)
{
    time_t t = (time_t)(ms / 1000);
    struct tm tm;
    if (!localtime_r(&t, &tm) || strftime(out, cap, "%Y-%m-%d", &tm) == 0)
        snprintf(out, cap, "?");
}

/* Ask whether the user knew the answer and record it. Returns 1 when they stop, -1 on error. */
static int quiz_ask_grade(sqlite3 *db, const char *id, FILE *in, struct term *out, struct buf *e)
{
    int key = term_key(out, in, "Did you know it? [y/n, q to stop] ", "ynq");
    long long next = 0;
    char day[16];
    if (key == 'q')
        return 1;
    if (!key)
        return 0;
    if (quiz_grade(db, id, key == 'y', now_ms(), &next, e) != 0)
        return -1;
    format_day(next, day, sizeof day);
    term_detail(out, 0, "Asked again on %s.", day);
    return 0;
}

static int cmd_quiz(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    size_t limit = QUIZ_COUNT;
    if (count_opt(args, "-n", &limit, err) != 0)
        return 2;

    struct ctx c;
    struct view v;
    struct quiz q = {NULL, 0, 0, 0};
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
            term_say(err, "%s", buf_str(&e));
    }
    if (rc == 0 && q.n == 0) {
        char day[16];
        format_day(q.next_ms, day, sizeof day);
        if (v.n == 0)
            term_line(out, "Nothing to ask: the knowledge base has no entries yet.");
        else if (q.next_ms)
            term_line(out, "Nothing due. The next question comes on %s.", day);
        else
            term_line(out, "Nothing to ask: no entry has a flag or a goal to ask about.");
    }
    for (size_t k = 0; rc == 0 && k < q.n; k++) {
        const struct quiz_card *card = &q.v[k];
        struct buf md = BUF_INIT;
        if (k)
            term_raw(out, "\n");
        term_line(out, "%zu of %zu  %s", k + 1, q.n, card->id);
        if (card->command)
            buf_printf(&md, "```\n%s\n```\n", card->command);
        buf_printf(&md, "%s\n", card->question);
        term_markdown(out, md.ptr);
        term_ask(out, "[Enter for the answer, q to stop] ");
        buf_free(&md);
        if (quiz_wait(in))
            break;

        /* A terminal echoes the answer's newline; the card opens with a blank line of its own. */
        if (!isatty(fileno(in)))
            term_raw(out, "\n");
        term_markdown(out, card->answer);
        strlist_add(&c.opened, card->id);
        int graded = quiz_ask_grade(db, card->id, in, out, &e);
        if (graded < 0) {
            term_say(err, "%s", buf_str(&e));
            rc = 1;
        } else if (graded) {
            break;
        }
    }
    sqlite3_close(db);
    quiz_free(&q);
    view_free(&v);
    ctx_close(&c);
    buf_free(&e);
    return rc == 0 ? 0 : 1;
}

/* vade sync ---------------------------------------------------------------- */

static void sync_report(const struct sync_result *r, const char *root, int ok, struct term *out,
                        struct term *err)
{
    const struct author_sweep *s = &r->sweep;
    if (s->scrubbed)
        term_say(err, "redacted %d secret-looking word%s", s->scrubbed,
                 s->scrubbed == 1 ? "" : "s");
    if (s->committed && s->entries)
        term_status(out, TONE_GOOD, TERM_WORD, "committed", "%d entr%s", s->entries,
                    s->entries == 1 ? "y" : "ies");
    if (s->review && s->entries)
        term_status(out, TONE_WARN, TERM_WORD, "review", "%d entr%s left uncommitted; review is on",
                    s->entries, s->entries == 1 ? "y" : "ies");
    for (size_t k = 0; k < s->left.n; k++)
        term_status(out, TONE_WARN, TERM_WORD, "left",
                    "%s; it is not an entry, so commit it yourself", s->left.v[k]);
    if (r->pulled)
        term_status(out, TONE_GOOD, TERM_WORD, "pulled", "%lld commit%s from %s/%s", r->pulled,
                    r->pulled == 1 ? "" : "s", r->remote, r->branch);
    if (r->pushed)
        term_status(out, TONE_GOOD, TERM_WORD, "pushed", "%lld commit%s to %s/%s", r->pushed,
                    r->pushed == 1 ? "" : "s", r->remote, r->branch);
    if (ok && r->remote && !r->pulled && !r->pushed)
        term_line(out, "up to date with %s/%s", r->remote, r->branch);
    if (ok && !r->remote)
        term_line(out,
                  "no remote: commits stay here. Add one with git -C %s remote add origin <url>",
                  root);
}

static int cmd_sync(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    (void)args;
    (void)in;
    struct ctx c;
    struct kb *target = NULL;
    int rc = ctx_open(&c, err) == 0 && (target = ctx_target(&c, 0, err)) != NULL ? 0 : 1;
    if (rc == 0) {
        struct author a;
        struct sync_result r;
        struct buf warn = BUF_INIT, e = BUF_INIT;
        ctx_author(&c, target, &a);
        rc = sync_run(&a, &r, &warn, &e) == 0 ? 0 : 1;
        say_skipped(buf_str(&warn), err);
        sync_report(&r, target->root, rc == 0, out, err);
        if (rc != 0)
            term_say(err, "%s", buf_str(&e));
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
static int read_values(FILE *in, struct term *err, struct strlist *values)
{
    struct buf all = BUF_INIT;
    int rc = 0;
    if (term_secret(err, in, "value to remove (not echoed): ", &all) != 0 &&
        read_all(in, 1u << 20, &all) != 0) {
        term_say(err, "input unreadable or over 1 MiB");
        rc = -1;
    }
    char *nl = NULL;
    for (char *p = all.ptr; rc == 0 && p && *p; p = nl ? nl + 1 : p + strlen(p)) {
        size_t n = (nl = strchr(p, '\n')) != NULL ? (size_t)(nl - p) : strlen(p);
        p[n] = '\0';
        if (n && p[n - 1] == '\r')
            p[--n] = '\0';
        if (n > 0 && n < REDACT_MIN) {
            term_say(err, "a value shorter than %d characters would redact ordinary text",
                     REDACT_MIN);
            rc = -1;
        } else if (n > 0) {
            strlist_add(values, p);
        }
    }
    if (rc == 0 && values->n == 0) {
        term_say(err, "no value on stdin");
        rc = -1;
    }
    buf_free(&all);
    return rc;
}

/* Stored text with the values taken out, and a command under today's rules too, or NULL when it
   stays. */
static char *redact_stored(const char *text, int command, void *ud)
{
    const struct strlist *values = ud;
    struct buf cur = BUF_INIT;
    char *r;
    buf_replace_all(text, values, REDACTED, &cur);
    if (command) {
        struct analysis a;
        analyze(cur.ptr, &a);
        r = xstrdup(a.redacted ? a.redacted : REDACTED);
        analysis_free(&a);
    } else {
        r = xstrdup(buf_str(&cur));
    }
    buf_free(&cur);
    if (strcmp(r, text) == 0) {
        free(r);
        return NULL;
    }
    return r;
}

/*
 * Take values out of the text log at path, in place: a detached worker may
 * hold it open with O_APPEND, and a file renamed over it would take its later
 * lines nowhere. A line written during the rewrite itself can be lost. Returns
 * 1 when the log changed, 0 when it did not or does not exist, or -1.
 */
static int redact_log(const char *path, const struct strlist *values, struct term *err)
{
    struct buf text = BUF_INIT, clean = BUF_INIT;
    FILE *f = fopen(path, "r+");
    int rc = 0;
    if (!f) {
        if (errno == ENOENT)
            return 0;
        term_say(err, "%s: %s", path, strerror(errno));
        return -1;
    }
    if (read_all(f, 1u << 26, &text) != 0) {
        term_say(err, "%s: unreadable or over 64 MiB", path);
        rc = -1;
    } else {
        buf_replace_all(buf_str(&text), values, REDACTED, &clean);
        rc = strcmp(clean.ptr, buf_str(&text)) != 0;
    }
    if (rc > 0 &&
        (fseek(f, 0, SEEK_SET) != 0 || fwrite(clean.ptr, 1, clean.len, f) != clean.len ||
         fflush(f) != 0 || ftruncate(fileno(f), (off_t)clean.len) != 0 || fsync(fileno(f)) != 0)) {
        term_say(err, "%s: %s", path, strerror(errno));
        rc = -1;
    }
    fclose(f);
    buf_free(&text);
    buf_free(&clean);
    return rc;
}

/*
 * Take values out of vade's text logs. Model output in them was scrubbed when
 * it was written, and today's rules stay away, because session ids look random
 * to them. Returns how many changed, or -1.
 */
static int redact_logs(const struct strlist *values, struct term *err)
{
    struct buf home = BUF_INIT;
    int changed = 0;
    if (values->n == 0 || vade_home(&home) != 0)
        return 0;
    for (size_t k = 0; k < ARRAY_LEN(text_logs) && changed >= 0; k++) {
        struct buf path = BUF_INIT;
        buf_printf(&path, "%s/%s", home.ptr, text_logs[k]);
        int hit = redact_log(path.ptr, values, err);
        changed = hit < 0 ? -1 : changed + hit;
        buf_free(&path);
    }
    buf_free(&home);
    return changed;
}

static void redact_report(const char *label, long long n, const char *one, const char *many,
                          const char *after, struct term *out)
{
    if (n)
        term_status(out, TONE_GOOD, TERM_WORD, label, "%lld %s rewritten%s", n, n == 1 ? one : many,
                    after);
    else
        term_status(out, TONE_PLAIN, TERM_WORD, label, "nothing to rewrite");
}

/* Rescrub one knowledge base, and say what history keeps. */
static int redact_kb(struct ctx *c, struct kb *kb, const struct strlist *values, struct term *out,
                     struct term *err)
{
    struct author a;
    struct author_redact r;
    struct buf warn = BUF_INIT, e = BUF_INIT;
    ctx_author(c, kb, &a);
    int rc = author_redact(&a, kb, values, &r, &warn, &e);
    say_skipped(buf_str(&warn), err);
    if (rc != 0) {
        term_say(err, "%s: %s", kb->root, buf_str(&e));
    } else {
        const char *after = r.committed ? " and committed"
                            : r.review  ? " and left uncommitted; review is on"
                                        : "";
        redact_report(kb->scope, r.entries, "entry", "entries", after, out);
    }
    if (rc == 0 && r.in_history)
        term_say(err,
                 "the git history of %s still holds the value, and vade does not "
                 "rewrite history. To rewrite it, put the value on a line of its own in a file "
                 "outside the repository and run\n"
                 "  git -C %s filter-repo --replace-text <file>\n"
                 "then force-push. Rotate the secret too, since anyone who fetched it has it.",
                 kb->root, kb->root);
    buf_free(&warn);
    buf_free(&e);
    return rc;
}

static int cmd_redact(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    int with_value = cli_opt(args, "--value") != NULL;
    if (args->n) {
        term_say(err, "give values on stdin with --value, never as arguments, which your "
                      "shell's history keeps. Remove this line from that history, then run vade "
                      "redact --value and type the value there; that takes it out of log.db too.");
        return 2;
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
    int stored =
        capture_open(&db, &e) == 0 ? logdb_rewrite(db, redact_stored, &values, &rows, &e) : -1;
    if (stored >= 0)
        redact_report("log.db", rows, "stored field", "stored fields", "", out);
    if (stored > 0)
        term_say(err,
                 "log.db: %s, so the old text stays in its free pages; run vade redact again "
                 "when nothing else uses the log",
                 buf_str(&e));
    else if (stored < 0)
        term_say(err, "log.db: %s", buf_str(&e));
    if (stored < 0)
        rc = 1;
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
    if (stored > 0)
        rc = 1;
    ctx_close(&c);
    strlist_free(&values);
    buf_free(&e);
    return rc;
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

/* Author what session ran, into authoring.log. */
static int session_end(const char *session, const char *cwd, const struct harness *h, struct buf *e)
{
    FILE *log = authoring_log();
    int rc = hook_session_end(session, cwd, h, log ? log : stderr);
    if (log)
        fclose(log);
    if (rc != 0)
        buf_puts(e, "session-end authoring failed; see authoring.log");
    return rc;
}

/*
 * The detached half of vade hook <harness> and of vade hook contract. A NULL h
 * is the contract, which names no harness, so the drafting model authors.
 */
static int hook_payload_work(const struct harness *h, const char *payload, int agent)
{
    struct harness_action a;
    struct buf e = BUF_INIT, who = BUF_INIT;
    sqlite3 *db = NULL;
    int stored = 0;
    memset(&a, 0, sizeof a);
    buf_printf(&who, "vade hook %s", h ? h->name : "contract");
    int rc = capture_open(&db, &e);
    if (rc == 0)
        rc = h ? harness_map(db, h, payload, &a, &e) : hook_contract_parse(db, payload, &a, &e);
    if (rc == 0 && a.kind == HARNESS_CAPTURE)
        rc = capture_store(db, &a.capture, &stored, &e);
    sqlite3_close(db);
    if (rc == 0 && a.kind == HARNESS_SESSION_END)
        rc = session_end(a.session_id, a.cwd, agent ? h : NULL, &e);
    if (rc != 0)
        log_error(who.ptr, buf_str(&e));
    harness_action_free(&a);
    buf_free(&who);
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

static void nap_ms(long ms)
{
    struct timespec ts = {ms / 1000, (ms % 1000) * 1000000};
    nanosleep(&ts, NULL);
}

/*
 * The detached half of vade wrap. No row describes the agent, so the drafting
 * model writes. Captures land out of band, so the last ones get a moment first.
 */
static int hook_wrap_work(const char *session, const char *cwd)
{
    struct buf e = BUF_INIT;
    nap_ms(WRAP_SETTLE_MS);
    int rc = session_end(session, cwd, NULL, &e);
    if (rc != 0)
        log_error("vade hook wrap", buf_str(&e));
    buf_free(&e);
    return rc;
}

/*
 * vade hook exits 0 whatever happens: an agent may show a hook's stderr to its
 * model on exit 2, and a shell prompt must never stall or complain. It hands
 * its input to a worker, which is vade again under CLI_HOOK_WORKER.
 */
static int cmd_hook(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    (void)out;
    const char *adapter = args->words[0];
    const struct harness *h = harness_hooked(adapter);
    int shell = strcmp(adapter, "shell") == 0, wrap = strcmp(adapter, "wrap") == 0;
    int contract = strcmp(adapter, "contract") == 0;
    int agent = !cli_opt(args, "--no-agent"), code = 0;
    const char *exit_code = cli_opt(args, "--exit-code"), *cwd = cli_opt(args, "--cwd"),
               *session = cli_opt(args, "--session");

    /* Each option belongs to the adapters its usage form names. */
    int bad = (!h && !shell && !wrap && !contract) || (!h && !agent) || (!shell && exit_code) ||
              (!shell && !wrap && (cwd || session)) ||
              (wrap && (!session || !harness_valid_session(session)));
    if (exit_code) {
        char *end;
        long v = strtol(exit_code, &end, 10);
        bad |= *end || end == exit_code || v < 0 || v > INT_MAX;
        code = (int)v;
    }
    if (bad) {
        usage(args->cmd, err);
        log_error("vade hook", "unknown adapter or argument");
        return 0;
    }

    struct buf input = BUF_INIT, e = BUF_INIT;
    int rc = 0;
    if (strcmp(args->cmd->name, CLI_HOOK_WORKER) == 0) {
        rc = proc_worker_begin(args->argv, HOOK_MAX_INPUT, &input, &e);
        if (rc != 0)
            log_error("vade hook", buf_str(&e));
        else
            rc = h || contract ? hook_payload_work(h, input.ptr, agent)
                 : wrap        ? hook_wrap_work(session, cwd)
                               : hook_shell_work(input.ptr, cwd, session, exit_code != NULL, code);
    } else if (read_all(in, HOOK_MAX_INPUT, &input) != 0) {
        log_error("vade hook", "input unreadable or over 16 MiB");
    } else if (!disabled()) {
        const char **worker = xreallocarray(NULL, (size_t)args->argc + 1, sizeof *worker);
        memcpy(worker, args->argv, ((size_t)args->argc + 1) * sizeof *worker);
        worker[1] = CLI_HOOK_WORKER;
        if (proc_detach(worker, input.ptr, input.len, &e) != 0)
            log_error("vade hook", buf_str(&e));
        free(worker);
    }
    buf_free(&input);
    buf_free(&e);
    return rc == 0 ? 0 : 1;
}

/* vade wrap ---------------------------------------------------------------- */

/* The row that already captures this program or this agent name, or NULL. A reader captures
 * nothing. */
static const struct harness *wrap_has_row(const char *program, const char *agent)
{
    struct config cfg;
    struct buf e = BUF_INIT;
    const char *base = sig_basename(program);
    const struct harness *found = NULL;

    /* A broken config.toml must not stop an agent from starting. */
    config_load(&cfg, &e);
    for (size_t k = 0; !found && harness_at(k); k++) {
        const struct harness *h = harness_at(k);
        if (!harness_captures(h))
            continue;
        if (strcmp(base, h->binary) == 0 || strcmp(agent, h->agent) == 0 ||
            strcmp(base, sig_basename(config_binary(&cfg, h->binary))) == 0)
            found = h;
    }
    config_free(&cfg);
    buf_free(&e);
    return found;
}

/*
 * The agent has exited. Record it, say so when nothing reached vade-sh, and
 * author in a detached worker, so the agent's status comes back at once.
 */
static void wrap_end(const char *vade, const char *agent, const char *session, struct term *err)
{
    struct buf e = BUF_INIT;
    sqlite3 *db = NULL;
    char cwd[PATH_MAX];
    int seen = -1;
    if (capture_open(&db, &e) == 0 && logdb_wrap_end(db, agent, session, now_ms(), &e) == 0) {
        for (long waited = 0;
             (seen = logdb_session_seen(db, session, &e)) == 0 && waited < WRAP_SETTLE_MS;
             waited += WRAP_POLL_MS)
            nap_ms(WRAP_POLL_MS);
    }
    sqlite3_close(db);
    if (seen < 0)
        log_error("vade wrap", buf_str(&e));
    if (seen == 0)
        term_say(err,
                 "captured nothing from %s; if it ran commands, it does not read $SHELL, so vade "
                 "wrap cannot see them",
                 agent);

    const char *here = getcwd(cwd, sizeof cwd);
    const char *worker[] = {vade,    CLI_HOOK_WORKER, "wrap", "--session",
                            session, "--cwd",         here,   NULL};
    if (!here)
        worker[5] = NULL;
    buf_reset(&e);
    if (proc_detach(worker, "", 0, &e) != 0)
        log_error("vade wrap", buf_str(&e));
    buf_free(&e);
}

/* Exits with the agent's own status, so a script around it sees no difference. */
static int cmd_wrap(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    (void)in;
    const char *agent = cli_opt(args, "--agent");
    if (agent && !*agent)
        return usage(args->cmd, err);
    const char *program = args->words[0];
    if (!agent)
        agent = sig_basename(program);

    if (strcmp(agent, LOGDB_AGENT_USER) == 0) {
        term_say(err, "the agent name %s means the commands you type; choose another",
                 LOGDB_AGENT_USER);
        return 2;
    }
    const struct harness *h = wrap_has_row(program, agent);
    if (h) {
        term_say(err, "%s reports through its hooks; run 'vade setup %s' and start it as usual",
                 h->label, h->name);
        return 2;
    }

    struct buf self = BUF_INIT, shim = BUF_INIT, session = BUF_INIT, e = BUF_INIT;
    int status = 1;
    self_path(args->argv[0], &self);
    if (shim_path(self.ptr, &shim) != 0) {
        term_say(err, "no vade-sh beside %s or on PATH, so nothing would capture %s", self.ptr,
                 agent);
    } else {
        buf_printf(&session, "wrap-%lld-%ld", now_ms(), (long)getpid());
        fflush(out->f);
        fflush(err->f);
        if (shim_wrap(shim.ptr, agent, session.ptr, (const char *const *)args->words, &status,
                      &e) != 0) {
            term_say(err, "%s", e.ptr);
            status = 127;
        } else if (!disabled()) {
            wrap_end(self.ptr, agent, session.ptr, err);
        }
    }
    buf_free(&self);
    buf_free(&shim);
    buf_free(&session);
    buf_free(&e);
    return status;
}

/* vade shell-init, vade setup, vade mcp --------------------------------------- */

static int cmd_shell_init(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    (void)in;
    struct buf self = BUF_INIT, text = BUF_INIT, e = BUF_INIT;
    struct config cfg;
    memset(&cfg, 0, sizeof cfg);
    self_path(args->argv[0], &self);
    int rc = install_shell_init(args->words[0], self.ptr, &text);

    /* A broken config.toml must not stop a shell from starting up. */
    if (rc == 0 && config_load(&cfg, &e) == 0 && cfg.digest_shell)
        install_shell_digest(self.ptr, &text);
    config_free(&cfg);
    if (rc == 0)
        term_raw(out, text.ptr);
    else
        term_say(err, "no snippet for '%s'; use zsh or bash", args->words[0]);
    buf_free(&self);
    buf_free(&text);
    buf_free(&e);
    return rc == 0 ? 0 : 2;
}

/* What to do after setup: the shell's own commands, and the rest of the chain. */
static void setup_hints(struct term *out)
{
    const char *sh = getenv("SHELL"), *base = sh ? strrchr(sh, '/') : NULL;
    base = base ? base + 1 : sh;
    if (base && (strcmp(base, "zsh") == 0 || strcmp(base, "bash") == 0)) {
        struct buf cmd = BUF_INIT, what = BUF_INIT;
        buf_printf(&cmd, "eval \"$(vade shell-init %s)\"", base);
        buf_printf(&what, "in ~/.%src, logs the commands you type too", base);
        term_hint(out, cmd.ptr, what.ptr);
        buf_free(&cmd);
        buf_free(&what);
    }
    term_hint(out, "vade doctor", "checks the rest of the capture chain");
}

/* What to do after setting up a reader: start it again when it reads its servers only then. */
static void setup_reader_hints(const struct install_plan *plan, struct term *out)
{
    if (plan->h->mcp_restart && plan->mcp_text)
        term_line(out, "%s reads its MCP servers only as it starts, so quit and reopen it.",
                  plan->h->label);
}

/* Plan h's setup, show it, and with a yes write its hooks, set up its read path and check both. */
static int setup_harness(const struct harness *h, const char *self, int yes, FILE *in,
                         struct term *out, struct term *err)
{
    struct install_plan plan;
    struct buf e = BUF_INIT, ask = BUF_INIT;
    char cwd[PATH_MAX];
    int rc = 1;
    if (install_plan_open(h, self, &plan, &e) != 0) {
        term_say(err, "%s", e.ptr);
        buf_free(&e);
        return 1;
    }
    install_plan_show(&plan, out, err);
    install_plan_ask(&plan, &ask);
    if (ask.len && !yes && !term_confirm(out, in, ask.ptr)) {
        term_say(err, "setup changed nothing");
    } else if (install_write(&plan, out, err) == 0) {
        rc = install_register(&plan, out, err) == 0 ? 0 : 1;
        struct doctor_env env = {self, getcwd(cwd, sizeof cwd), now_ms(), disabled()};
        if (doctor_settings(&env, h, out) == DOCTOR_FAIL)
            rc = 1;
        if (rc == 0 && harness_captures(h))
            setup_hints(out);
        else if (rc == 0)
            setup_reader_hints(&plan, out);
    }
    install_plan_free(&plan);
    buf_free(&e);
    buf_free(&ask);
    return rc;
}

/* With no agent, --print and --json show the server for an MCP client vade has no row for. */
static int cmd_setup(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    const char *name = args->words[0];
    const struct harness *h = name ? harness_named(name) : NULL;
    int json = cli_opt(args, "--json") != NULL, print = cli_opt(args, "--print") != NULL;
    int yes = cli_opt(args, "--yes") != NULL;
    if ((name && !h) || (!name && !json && !print) || json + print + yes > 1)
        return usage(args->cmd, err);
    struct buf self = BUF_INIT, text = BUF_INIT, e = BUF_INIT;
    int rc = 0;
    self_path(args->argv[0], &self);
    if (!json && !print) {
        rc = setup_harness(h, self.ptr, yes, in, out, err);
    } else {
        rc = print ? install_steps(h, self.ptr, &text, &e) : install_json(h, self.ptr, &text, &e);
        if (rc == 0)
            term_raw(out, text.ptr);
        else
            term_say(err, "%s", e.ptr);
        rc = rc == 0 ? 0 : 1;
    }
    buf_free(&self);
    buf_free(&text);
    buf_free(&e);
    return rc;
}

/* What doctor checks against: this vade and the working directory. */
struct checkup {
    struct buf self;
    char cwd[PATH_MAX];
    struct doctor_env env;
};

static void checkup_open(struct checkup *k, const char *argv0)
{
    memset(k, 0, sizeof *k);
    self_path(argv0, &k->self);
    k->env = (struct doctor_env){k->self.ptr, getcwd(k->cwd, sizeof k->cwd), now_ms(), disabled()};
}

static void checkup_close(struct checkup *k)
{
    buf_free(&k->self);
}

static int cmd_doctor(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    (void)in;
    (void)err;
    struct checkup k;
    checkup_open(&k, args->argv[0]);
    enum doctor_level lv = doctor_run(&k.env, out);
    checkup_close(&k);
    return lv == DOCTOR_FAIL ? 1 : 0;
}

/* vade alone: where you stand. */
static int cmd_status(char *const argv[], struct term *out)
{
    struct checkup k;
    checkup_open(&k, argv[0]);
    status_print(&k.env, out);
    checkup_close(&k);
    return 0;
}

static int cmd_mcp(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    const char *project = cli_opt(args, "--project");
    char cwd[PATH_MAX];

    /* Claude Code names the project in the server's environment. */
    const char *env = getenv("CLAUDE_PROJECT_DIR");
    if (!project)
        project = env && *env ? env : getcwd(cwd, sizeof cwd);

    struct mcp m;
    struct buf e = BUF_INIT;
    if (mcp_open(&m, project, &e) != 0) {
        term_say(err, "%s", e.ptr);
        buf_free(&e);
        return 1;
    }
    struct sigaction ign, old;
    memset(&ign, 0, sizeof ign);
    ign.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &ign, &old);
    int rc = mcp_serve(&m, in, out->f);
    sigaction(SIGPIPE, &old, NULL);
    mcp_close(&m);
    buf_free(&e);
    return rc == 0 ? 0 : 1;
}

/* The command table -------------------------------------------------------- */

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

/* A program to start, on PATH or by path. Any other first word stays a query: vade wrap the tests.
 */
static int word_program(const char *w, int nth, int bare)
{
    (void)bare;
    if (nth > 0)
        return 1;
    struct buf path = BUF_INIT;
    struct stat st;
    self_path(w, &path);
    int found = strchr(buf_str(&path), '/') && stat(path.ptr, &st) == 0 && S_ISREG(st.st_mode) &&
                access(path.ptr, X_OK) == 0;
    buf_free(&path);
    return found;
}

/* Spelled like an id, so a mistyped one reaches edit and hears that no entry has it. */
static int word_id(const char *w, int nth, int bare)
{
    (void)nth;
    return bare == 1 && entry_valid_id(w);
}

/* A tool some visible entry involves. Any other word stays a query: vade list files. */
static int word_tool(const char *w, int nth, int bare)
{
    struct kbset kbs;
    struct view all, v;
    struct buf e = BUF_INIT;
    char cwd[PATH_MAX];
    int found = 0;
    (void)nth;
    if (bare == 1 && kbset_open(&kbs, getcwd(cwd, sizeof cwd) ? cwd : NULL, &e) == 0) {
        kbset_view(&kbs, &all);
        view_involving(&all, w, &v);
        found = v.n > 0;
        view_free(&v);
        view_free(&all);
        kbset_free(&kbs);
    }
    buf_free(&e);
    return found;
}

/* A signature vade has captured, or a word spelled like one, so a mistyped one reaches skip. */
static int word_captured(const char *w, int nth, int bare)
{
    (void)nth;
    (void)bare;
    struct buf path = BUF_INIT, e = BUF_INIT;
    sqlite3 *db = NULL;
    int seen = strchr(w, ':') != NULL;
    if (!seen && vade_home(&path) == 0) {
        buf_puts(&path, "/log.db");
        if (access(path.ptr, F_OK) == 0 && logdb_open_readonly(path.ptr, &db, &e) == 0)
            seen = logdb_seen(db, w, &e) == 1;
    }
    sqlite3_close(db);
    buf_free(&path);
    buf_free(&e);
    return seen;
}

static int word_help(const char *w, int nth, int bare);
static int helps(const char *w);

static int cmd_help(const struct cli_args *args, FILE *in, struct term *out, struct term *err);
static int cmd_version(const struct cli_args *args, FILE *in, struct term *out, struct term *err);
static int cmd_completion(const struct cli_args *args, FILE *in, struct term *out,
                          struct term *err);
static int cmd_complete(const struct cli_args *args, FILE *in, struct term *out, struct term *err);

/* vade hook's options, which its detached worker reads as well. */
#define HOOK_FLAGS                                                                                 \
    {{"--no-agent", NULL, "skip the agent's own run at session end"},                              \
     {"--exit-code", "N", "the status the line exited with"},                                      \
     {"--cwd", "DIR", "the directory it ran in"},                                                  \
     {"--session", "ID", "the shell session it ran in, or the vade wrap that ended"}}

/* In the order vade help lists them. */
static const struct cli_command commands[] = {
    {
        .group = CLI_LOOKUP,
        .usage = "<query>",
        .summary = "the entry for a command, signature, id or phrase",
        .read = CLI_TEXT,
        .least = 1,
        .most = CLI_MANY,
        .run = cmd_lookup,
    },
    {
        .name = "--full",
        .group = CLI_LOOKUP,
        .usage = "--full <query>",
        .summary = "every section of the entry",
        .read = CLI_TEXT,
        .least = 1,
        .most = CLI_MANY,
        .dynamic = "ids",
        .run = cmd_full,
    },
    {
        .name = "--raw",
        .group = CLI_LOOKUP,
        .usage = "--raw <query>",
        .summary = "the entry's file as it is",
        .read = CLI_TEXT,
        .least = 1,
        .most = CLI_MANY,
        .dynamic = "ids",
        .run = cmd_raw,
    },
    {
        .name = "--json",
        .group = CLI_LOOKUP,
        .usage = "--json <query>",
        .summary = "what a query finds, as JSON for a script",
        .read = CLI_TEXT,
        .least = 1,
        .most = CLI_MANY,
        .dynamic = "ids",
        .run = cmd_json,
    },
    {
        .name = "list",
        .group = CLI_LOOKUP,
        .usage = "list [--json] [<tool>]\nlist --recent [-n N] [--json] [<tool>]",
        .summary = "the entries, or those that involve a tool",
        .flags = {{"--recent", NULL, "newest first, with when each entry was added"},
                  {"-n", "N", "with --recent, show the newest N (default " STR(RECENT_SHOWN) ")"},
                  {"--json", NULL, "print the entries as JSON for a script"}},
        .most = 1,
        .dynamic = "tools",
        .fits = word_tool,
        .run = cmd_list,
    },
    {
        .name = "why",
        .group = CLI_LOOKUP,
        .usage = "why [--project] '<command>'",
        .summary = "what a command's flags do, drafting what is missing",
        .flags = {{"--project", NULL, "draft into the project knowledge base"}},
        .read = CLI_TEXT,
        .least = 1,
        .most = CLI_MANY,
        .fits = word_command,
        .run = cmd_why,
    },
    {
        .name = "new",
        .group = CLI_LOOKUP,
        .usage = "new [-n N | --all] [--json]",
        .summary = "operations you run most and have never written up",
        .flags = {{"-n", "N", "show the first N (default " STR(QUEUE_SHOWN) ")"},
                  {"--all", NULL, "show the whole queue"},
                  {"--json", NULL, "print the queue as JSON for a script"}},
        .fits = word_none,
        .run = cmd_new,
    },
    {
        .name = "digest",
        .group = CLI_LOOKUP,
        .usage = "digest [--once] [--json]",
        .summary = "this week's picks",
        .flags = {{"--once", NULL, "print them only the first time they are asked for"},
                  {"--json", NULL, "print them as JSON for a script"}},
        .fits = word_none,
        .run = cmd_digest,
    },
    {
        .name = "quiz",
        .group = CLI_LOOKUP,
        .usage = "quiz [-n N]",
        .summary = "questions on the entries that are due, on a schedule your answers set",
        .flags = {{"-n", "N", "ask up to N questions (default " STR(QUIZ_COUNT) ")"}},
        .fits = word_none,
        .run = cmd_quiz,
    },
    {
        .name = "--",
        .group = CLI_LOOKUP,
        .usage = "-- <query>",
        .summary = "look up a query that is also a command name",
        .read = CLI_RAW,
        .least = 1,
        .most = CLI_MANY,
        .dynamic = "ids",
        .run = cmd_lookup,
    },

    {
        .name = "init",
        .group = CLI_BUILD,
        .usage = "init [<git-url>]\ninit --project",
        .summary = "start the global knowledge base, or clone yours",
        .flags = {{"--project", NULL, "start one in .vade/kb for the current project"}},
        .most = 1,
        .fits = word_url,
        .run = cmd_init,
    },
    {
        .name = "write",
        .group = CLI_BUILD,
        .usage = "write [-n N | --all] [--session ID] [--project] [--dry-run] [<signature>...]",
        .summary = "draft entries for the queue, a session or signatures",
        .flags = {{"-n", "N", "store up to N entries (default 1)"},
                  {"--all", NULL, "draft for the whole queue"},
                  {"--session", "ID", "draft for what one agent session ran"},
                  {"--project", NULL, "store drafts in the project knowledge base"},
                  {"--dry-run", NULL, "show what the queue would draft, and call no model"}},
        .most = CLI_MANY,
        .dynamic = "sigs",
        .fits = word_signature,
        .run = cmd_write,
    },
    {
        .name = "add",
        .group = CLI_BUILD,
        .usage = "add [--project] [<file>]",
        .summary = "store an entry written elsewhere, from a file or stdin",
        .flags = {{"--project", NULL, "store it in the project knowledge base"}},
        .most = 1,
        .fits = word_file,
        .run = cmd_add,
    },
    {
        .name = "edit",
        .group = CLI_BUILD,
        .usage = "edit <id>",
        .summary = "change an entry in $EDITOR, stored once it validates",
        .least = 1,
        .most = 1,
        .dynamic = "ids",
        .fits = word_id,
        .run = cmd_edit,
    },
    {
        .name = "skip",
        .group = CLI_BUILD,
        .usage = "skip <signature>...",
        .summary = "take signatures off the write queue",
        .least = 1,
        .most = CLI_MANY,
        .dynamic = "sigs",
        .fits = word_captured,
        .run = cmd_skip,
    },
    {
        .name = "index",
        .group = CLI_BUILD,
        .usage = "index",
        .summary = "rebuild index.tsv after editing entries by hand",
        .fits = word_none,
        .run = cmd_index,
    },
    {
        .name = "sync",
        .group = CLI_BUILD,
        .usage = "sync",
        .summary = "commit what changed, pull, and push to your remote",
        .fits = word_none,
        .run = cmd_sync,
    },
    {
        .name = "redact",
        .group = CLI_BUILD,
        .usage = "redact [--value]",
        .summary = "rescrub log.db, logs and entries with today's rules",
        .flags = {{"--value", NULL, "also remove values read on stdin"}},
        .most = CLI_MANY,
        .fits = word_any,
        .run = cmd_redact,
    },

    {
        .name = "setup",
        .group = CLI_SETUP,
        .usage = "setup <agent> [--yes | --print | --json]\n"
                 "setup --print | --json",
        .summary = "let an agent read the knowledge base, and log its commands where vade can",
        .flags = {{"--yes", NULL, "change the settings without asking"},
                  {"--print", NULL,
                   "show how to set it up by hand, or any MCP client with no agent"},
                  {"--json", NULL, "print what setup merges into a shared file, alone"}},
        .most = 1,
        .dynamic = "agents",
        .fits = word_one,
        .run = cmd_setup,
    },
    {
        .name = "wrap",
        .group = CLI_SETUP,
        .usage = "wrap [--agent NAME] <program> [<arg>...]",
        .summary = "start an agent that has no hooks, and write entries when it exits",
        .flags = {{"--agent", "NAME",
                   "the name to log its commands under (default the program's)"}},
        .read = CLI_TEXT,
        .least = 1,
        .most = CLI_MANY,
        .fits = word_program,
        .run = cmd_wrap,
    },
    {
        .name = "shell-init",
        .group = CLI_SETUP,
        .usage = "shell-init zsh|bash",
        .summary = "print the snippet that logs the commands you type",
        .least = 1,
        .most = 1,
        .words = "zsh bash",
        .fits = word_one,
        .run = cmd_shell_init,
    },
    {
        .name = "completion",
        .group = CLI_SETUP,
        .usage = "completion zsh|bash",
        .summary = "print the snippet that completes vade's commands",
        .least = 1,
        .most = 1,
        .words = "zsh bash",
        .fits = word_one,
        .run = cmd_completion,
    },
    {
        .name = "doctor",
        .group = CLI_SETUP,
        .usage = "doctor",
        .summary = "check each link of the capture chain",
        .fits = word_none,
        .run = cmd_doctor,
    },
    {
        .name = "sig",
        .group = CLI_SETUP,
        .usage = "sig '<command>'",
        .summary = "show how vade redacts and signs a command line",
        .read = CLI_TEXT,
        .least = 1,
        .most = CLI_MANY,
        .fits = word_command,
        .run = cmd_sig,
    },
    {
        .name = "help",
        .also = "-h --help",
        .group = CLI_SETUP,
        .usage = "help [<command>]\nhelp --all",
        .summary = "list the commands, or one command's options",
        .flags = {{"--all", NULL, "list plumbing too"}},
        .most = 1,
        .dynamic = "commands",
        .fits = word_help,
        .dashed = helps,
        .run = cmd_help,
    },
    {
        .name = "version",
        .also = "--version",
        .group = CLI_SETUP,
        .usage = "version",
        .summary = "print vade's version",
        .fits = word_none,
        .run = cmd_version,
    },

    {
        .name = "capture",
        .group = CLI_PLUMBING,
        .usage = "capture",
        .summary = "log one capture, read as a JSON object on stdin",
        .fits = word_none,
        .run = cmd_capture,
    },
    {
        .name = "hook",
        .group = CLI_PLUMBING,
        .usage = "hook <harness> [--no-agent]\n"
                 "hook contract\n"
                 "hook shell [--exit-code N] [--cwd DIR] [--session ID]\n"
                 "hook wrap --session ID [--cwd DIR]",
        .summary = "handle an agent's or a shell's hook, read on stdin",
        .flags = HOOK_FLAGS,
        .least = 1,
        .most = 1,
        .exits_zero = 1,
        .words = "shell wrap contract",
        .dynamic = "harnesses",
        .fits = word_one,
        .run = cmd_hook,
    },
    {
        .name = "mcp",
        .group = CLI_PLUMBING,
        .usage = "mcp [--project DIR]",
        .summary = "serve the knowledge base read-only over MCP on stdio",
        .flags = {{"--project", "DIR", "find the project knowledge base in DIR"}},
        .fits = word_none,
        .run = cmd_mcp,
    },

    {.name = "__complete",
     .group = CLI_HIDDEN,
     .read = CLI_RAW,
     .most = CLI_MANY,
     .run = cmd_complete},
    {.name = CLI_HOOK_WORKER,
     .group = CLI_HIDDEN,
     .flags = HOOK_FLAGS,
     .least = 1,
     .most = 1,
     .exits_zero = 1,
     .run = cmd_hook},
};

static const char *const group_titles[] = {
    "look things up:", "build the knowledge base:", "set up and check:", "plumbing:"};

static const struct {
    const char *name;
    const char *what;
} environment[] = {
    {"VADE_HOME", "data directory (default ~/.vade)"},
    {"VADE_SHELL", "shell that vade-sh runs (default $SHELL under vade wrap, else /bin/bash)"},
    {"VADE_AGENT", "agent name that vade-sh records (default shim; vade wrap sets it)"},
    {"VADE_SESSION", "session id that vade-sh records (vade wrap sets it)"},
    {"VADE_DISABLE=1", "capture nothing; vade digest --once stays silent"},
    {"NO_COLOR", "print to a terminal without colour"},
    {"PAGER", "pager for long text (default less)"},
};

const struct cli_command *cli_command(size_t k)
{
    return k < ARRAY_LEN(commands) ? &commands[k] : NULL;
}

/* <harness> stands for the rows that hook their agent, and <agent> for every row. */
void cli_usage(const struct cli_command *c, struct buf *out)
{
    struct buf hooked = BUF_INIT, all = BUF_INIT, half = BUF_INIT;
    for (size_t k = 0; harness_at(k); k++) {
        const char *name = harness_at(k)->name;
        if (harness_captures(harness_at(k)))
            buf_printf(&hooked, "%s%s", hooked.len ? "|" : "", name);
        buf_printf(&all, "%s%s", all.len ? "|" : "", name);
    }
    buf_replace(c->usage, "<harness>", hooked.ptr, &half);
    buf_replace(half.ptr, "<agent>", all.ptr, out);
    buf_free(&hooked);
    buf_free(&all);
    buf_free(&half);
}

/* Whether word is one of the space-separated words in list. */
static int listed(const char *list, const char *word)
{
    size_t n = strlen(word);
    for (const char *p = list; p && *p; p += strcspn(p, " "), p += *p == ' ')
        if (strncmp(p, word, n) == 0 && (p[n] == ' ' || !p[n]))
            return 1;
    return 0;
}

/* The command spelled word, the query for NULL, or NULL when no command is. */
static const struct cli_command *command_named(const char *word)
{
    for (size_t k = 0; k < ARRAY_LEN(commands); k++) {
        const struct cli_command *c = &commands[k];
        if (word ? c->name && (strcmp(word, c->name) == 0 || listed(c->also, word)) : !c->name)
            return c;
    }
    return NULL;
}

/* A command vade help can describe. */
static int helps(const char *w)
{
    const struct cli_command *c = command_named(w);
    return c && c->group != CLI_HIDDEN;
}

/* Exactly one bare word, and it names a command vade help can describe. */
static int word_help(const char *w, int nth, int bare)
{
    (void)nth;
    return bare == 1 && helps(w);
}

/* usage: vade and the first form, then each further form under it. */
static void put_usage(const struct cli_command *c, struct term *t)
{
    struct buf forms = BUF_INIT, b = BUF_INIT;
    cli_usage(c, &forms);
    for (const char *p = forms.ptr; *p;) {
        size_t n = strcspn(p, "\n");
        buf_printf(&b, "%s%.*s\n", p == forms.ptr ? "usage: vade " : "       vade ", (int)n, p);
        p += n + (p[n] == '\n');
    }
    term_line(t, "%s", b.ptr);
    buf_free(&forms);
    buf_free(&b);
}

static int usage(const struct cli_command *c, struct term *t)
{
    if (c->usage)
        put_usage(c, t);
    return 2;
}

/* A usage form's first line without its options: write [<signature>...]. */
static void brief(const char *form, struct buf *out)
{
    size_t n = strcspn(form, "\n");
    for (size_t k = 0; k < n; k++) {
        const char *close = NULL;
        if (form[k] == ' ' && form[k + 1] == '[' && form[k + 2] == '-')
            close = memchr(form + k, ']', n - k);
        if (close)
            k = (size_t)(close - form);
        else
            buf_putc(out, form[k]);
    }
}

/*
 * The commands by group, the environment, and where to read more. A form keeps
 * <agent> and <harness>, which a command's own usage spells out.
 */
static void overview(int all, struct term *out)
{
    struct term_table tb;
    term_table_init(&tb, 2);
    tb.indent = 2;
    for (int g = CLI_LOOKUP; g <= (all ? CLI_PLUMBING : CLI_SETUP); g++) {
        term_table_title(&tb, group_titles[g]);
        for (size_t k = 0; k < ARRAY_LEN(commands); k++) {
            if ((int)commands[k].group != g)
                continue;
            struct buf b = BUF_INIT;
            brief(commands[k].usage, &b);
            term_table_add(&tb, (const char *const[]){b.ptr, commands[k].summary});
            buf_free(&b);
        }
    }
    term_table_title(&tb, "environment:");
    for (size_t k = 0; k < ARRAY_LEN(environment); k++)
        term_table_add(&tb, (const char *const[]){environment[k].name, environment[k].what});

    term_line(out, "usage: vade [<query>]\n       vade <command> [args]\n");
    term_raw(out, "\n");
    term_table_print(out, &tb);
    term_table_free(&tb);
    term_raw(out, "\n");
    term_line(out, "vade alone shows where you stand. vade <command> --help shows its options%s",
              all ? "." : ", and vade help --all adds plumbing.");
}

/* What vade <command> --help says: its usage, what it does, and its options. */
static void command_help(const struct cli_command *c, struct term *out)
{
    struct term_table tb;
    term_table_init(&tb, 2);
    tb.indent = 2;
    for (size_t k = 0; k < CLI_FLAGS && c->flags[k].name; k++) {
        struct buf f = BUF_INIT;
        buf_printf(&f, "%s%s%s", c->flags[k].name, c->flags[k].arg ? " " : "",
                   c->flags[k].arg ? c->flags[k].arg : "");
        term_table_add(&tb, (const char *const[]){f.ptr, c->flags[k].what});
        buf_free(&f);
    }
    put_usage(c, out);
    term_raw(out, "\n");
    term_line(out, "%s", c->summary);
    if (c->flags[0].name) {
        term_raw(out, "\n");
        term_table_print(out, &tb);
    }
    term_table_free(&tb);
}

static int cmd_help(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    (void)in;
    int all = cli_opt(args, "--all") != NULL;
    const struct cli_command *c = args->n ? command_named(args->words[0]) : NULL;
    if ((all && args->n) || (args->n && !helps(args->words[0])))
        return usage(args->cmd, err);
    if (c)
        command_help(c, out);
    else
        overview(all, out);
    return 0;
}

static int cmd_version(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    (void)args;
    (void)in;
    (void)err;
    term_line(out, "vade %s", VADE_VERSION);
    return 0;
}

/* vade completion, vade __complete ----------------------------------------- */

static int cmd_completion(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    (void)in;
    struct buf self = BUF_INIT, text = BUF_INIT;
    self_path(args->argv[0], &self);
    int rc = complete_script(args->words[0], self.ptr, commands, ARRAY_LEN(commands), &text);
    if (rc == 0)
        term_raw(out, text.ptr);
    else
        term_say(err, "no snippet for '%s'; use zsh or bash", args->words[0]);
    buf_free(&self);
    buf_free(&text);
    return rc == 0 ? 0 : 2;
}

/* Candidates for the completion scripts. Stays quiet: a shell is reading its output. */
static int cmd_complete(const struct cli_args *args, FILE *in, struct term *out, struct term *err)
{
    (void)in;
    (void)err;
    const char *kind = args->n == 1 ? args->words[0] : "";
    struct buf e = BUF_INIT;
    struct kbset kbs;
    char cwd[PATH_MAX];
    struct buf words = BUF_INIT;
    if (strcmp(kind, "commands") == 0) {
        for (size_t k = 0; k < ARRAY_LEN(commands); k++)
            if (complete_offered(&commands[k]))
                buf_printf(&words, "%s\n", commands[k].name);
    } else if (strcmp(kind, "harnesses") == 0 || strcmp(kind, "agents") == 0) {
        for (size_t k = 0; harness_at(k); k++)
            if (kind[0] == 'a' || harness_captures(harness_at(k)))
                buf_printf(&words, "%s\n", harness_at(k)->name);
    } else if (kbset_open(&kbs, getcwd(cwd, sizeof cwd) ? cwd : NULL, &e) == 0) {
        if (strcmp(kind, "ids") == 0) {
            struct view v;
            kbset_view(&kbs, &v);
            for (size_t k = 0; k < v.n; k++)
                if (complete_word_ok(v.v[k].e->id))
                    buf_printf(&words, "%s\n", v.v[k].e->id);
            view_free(&v);
        } else if (strcmp(kind, "tools") == 0) {
            struct view v;
            struct strlist tools = STRLIST_INIT;
            kbset_view(&kbs, &v);
            for (size_t k = 0; k < v.n; k++)
                for (size_t t = 0; t < v.v[k].e->tools.n; t++)
                    if (complete_word_ok(v.v[k].e->tools.v[t]) &&
                        strlist_add(&tools, v.v[k].e->tools.v[t]))
                        buf_printf(&words, "%s\n", v.v[k].e->tools.v[t]);
            strlist_free(&tools);
            view_free(&v);
        } else if (strcmp(kind, "sigs") == 0) {
            struct worth_list rows = {NULL, 0, 0};
            sqlite3 *db = NULL;
            if (capture_open(&db, &e) == 0 && worth_queue(db, &kbs, &rows, &e) == 0) {
                for (size_t k = 0; k < rows.n && k < 200; k++)
                    if (complete_word_ok(rows.v[k].fine))
                        buf_printf(&words, "%s\n", rows.v[k].fine);
            }
            sqlite3_close(db);
            worth_list_free(&rows);
        }
        kbset_free(&kbs);
    }
    term_raw(out, buf_str(&words));
    buf_free(&words);
    buf_free(&e);
    return 0;
}

/* Reading a line ------------------------------------------------------------ */

/* The index of c's option spelled w, or -1. */
static int flag_index(const struct cli_command *c, const char *w)
{
    for (int k = 0; k < CLI_FLAGS && c->flags[k].name; k++)
        if (strcmp(c->flags[k].name, w) == 0)
            return k;
    return -1;
}

static void refuse(struct buf *err, int *bad, const char *fmt, ...) VADE_PRINTF(3, 4);

/* Say only the first thing wrong with a line. */
static void refuse(struct buf *err, int *bad, const char *fmt, ...)
{
    va_list ap;
    if ((*bad)++)
        return;
    va_start(ap, fmt);
    buf_vprintf(err, fmt, ap);
    va_end(ap);
}

int cli_parse(const struct cli_command *c, int argc, char *const argv[], struct cli_args *a,
              struct buf *err)
{
    int options = c->read != CLI_RAW, bad = 0;
    memset(a, 0, sizeof *a);
    a->cmd = c;
    a->argc = argc;
    a->argv = argv;
    a->words = xcalloc((size_t)argc + 1, sizeof *a->words);
    for (int i = c->name ? 2 : 1; i < argc; i++) {
        const char *w = argv[i];
        if (options && strcmp(w, "--") == 0) {
            options = 0;
            continue;
        }
        int k = options ? flag_index(c, w) : -1;
        if (!options || w[0] != '-' || !w[1] || (k < 0 && c->dashed && c->dashed(w))) {
            a->words[a->n++] = argv[i];
            options = options && c->read == CLI_WORDS;
            continue;
        }
        const char *v = k < 0 ? NULL : !c->flags[k].arg ? "" : i + 1 < argc ? argv[++i] : NULL;
        if (k < 0)
            refuse(err, &bad, "unknown option '%s'", w);
        else if (!v)
            refuse(err, &bad, "%s needs %s", w, c->flags[k].arg);
        else if (a->opt[k])
            refuse(err, &bad, "%s is given twice", w);
        else
            a->opt[k] = v;
    }
    if (a->n < c->least || (c->most != CLI_MANY && a->n > c->most))
        bad++;
    return bad ? -1 : 0;
}

void cli_args_free(struct cli_args *a)
{
    free(a->words);
    memset(a, 0, sizeof *a);
}

const char *cli_opt(const struct cli_args *a, const char *name)
{
    int k = flag_index(a->cmd, name);

    /* A command asked for an option its row does not list. */
    if (k < 0)
        abort();
    return a->opt[k];
}

/* Dispatch ----------------------------------------------------------------- */

/*
 * A word that names a command claims the line only when the arguments fit that
 * command. An option right after it shows the command was meant, so the command
 * gets to report whatever is wrong with the rest.
 */
static int command_fits(const struct cli_command *c, int argc, char *const argv[])
{
    if (!c->fits || (argc > 2 && argv[2][0] == '-' && argv[2][1]))
        return 1;
    struct cli_args a;
    struct buf e = BUF_INIT;
    cli_parse(c, argc, argv, &a, &e);
    int fits = 1;
    for (int k = 0; k < a.n && fits; k++)
        fits = c->fits(a.words[k], k, a.n);
    cli_args_free(&a);
    buf_free(&e);
    return fits;
}

/* --help or -h right after a command asks for its help, except after --, which passes it on. */
static int wants_help(const struct cli_command *c, int argc, char *const argv[])
{
    return argc > 2 && (strcmp(argv[2], "--help") == 0 || strcmp(argv[2], "-h") == 0) && c->name &&
           c->group != CLI_HIDDEN && strcmp(c->name, "--") != 0;
}

/* Run c on the line, or say what is wrong with it. */
static int run(const struct cli_command *c, int argc, char *const argv[], FILE *in,
               struct term *out, struct term *err)
{
    struct cli_args a;
    struct buf e = BUF_INIT;
    int rc;
    if (cli_parse(c, argc, argv, &a, &e) == 0) {
        rc = c->run(&a, in, out, err);
    } else {
        if (e.len)
            term_say(err, "%s", e.ptr);
        rc = usage(c, err);
        if (c->exits_zero) {
            log_error("vade hook", e.len ? e.ptr : "wrong number of arguments");
            rc = 0;
        }
    }
    cli_args_free(&a);
    buf_free(&e);
    return rc;
}

static int dispatch(int argc, char *const argv[], FILE *in, struct term *out, struct term *err)
{
    if (argc < 2)
        return cmd_status(argv, out);

    /* No query starts with '-', so an option-shaped word always claims the line. */
    const struct cli_command *c = command_named(argv[1]);
    if (c && argv[1][0] != '-' && !command_fits(c, argc, argv))
        c = NULL;
    if (!c && argv[1][0] == '-') {
        term_say(err, "unknown option '%s'; vade help lists the commands", argv[1]);
        return 2;
    }
    if (!c)
        c = command_named(NULL);
    if (wants_help(c, argc, argv)) {
        command_help(c, out);
        return 0;
    }
    return run(c, argc, argv, in, out, err);
}

int cli_main(int argc, char *const argv[], FILE *in, FILE *out, FILE *err)
{
    struct term o, e;
    term_open(&o, out);
    term_open(&e, err);
    return dispatch(argc, argv, in, &o, &e);
}
