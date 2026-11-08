#include "hook.h"

#include "author.h"
#include "config.h"
#include "draft.h"
#include "entry.h"
#include "harness.h"
#include "kb.h"
#include "logdb.h"
#include "proc.h"
#include "worth.h"

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define AGENT_MAX_SIGS 20
#define EXAMPLE_MAX    160
#define LOG_TAIL_MAX   400

/* Shells ------------------------------------------------------------------- */

void hook_shell_capture(const char *line, const char *cwd, struct capture *c)
{
    size_t n = strlen(line);
    if (n && line[n - 1] == '\n')
        n--;
    if (n && line[n - 1] == '\r')
        n--;
    memset(c, 0, sizeof *c);
    c->command = xstrndup(line, n);
    c->cwd = cwd ? xstrdup(cwd) : NULL;
    c->agent = xstrdup(LOGDB_AGENT_USER);
    c->ts_ms = now_ms();
}

/* Session-end authoring ---------------------------------------------------- */

static const char agent_intro[] =
    "vade keeps my handbook of shell operations, one Markdown entry per operation,\n"
    "so I can run each one again without help. This session ran these operations,\n"
    "and the handbook has no entry for them yet:\n"
    "\n";

static const char agent_existing[] =
    "\n"
    "The handbook already has these entries for the same tools. A draft that shares\n"
    "a command with one of them joins it as a variation, so name operations by what\n"
    "they do and never reuse one of these ids for something new:\n"
    "\n";

static const char agent_request[] =
    "\n"
    "For each operation worth knowing later, write an entry from what this\n"
    "conversation shows: what I was trying to achieve, why these flags, which\n"
    "approach failed first and what went wrong. Skip operations that are trivial\n"
    "or one-off. Do not run any tools.\n"
    "\n"
    "Reply with the entries alone, back to back, each in exactly this format:\n"
    "\n"
    "---\n"
    "id: <tool>/<slug>\n"
    "tools: [<primary tool>, <other tools involved>]\n"
    "aliases: [<three to six short phrases someone would type to find this>]\n"
    "signatures: [<the signatures above that this entry covers>]\n"
    "---\n"
    "## Goal\n"
    "<one or two sentences on what the operation achieves>\n"
    "\n"
    "## Commands\n"
    "<the command line, generalized with placeholders>\n"
    "\n"
    "## Why these flags\n"
    "<a short paragraph for each flag that carries meaning>\n"
    "\n"
    "## Gotchas\n"
    "<one to three things that go wrong, and how to recover>\n"
    "\n"
    "The slug is two to four lowercase words joined by hyphens and names the\n"
    "operation, not its flags. Quote a signature that contains a comma, as in\n"
    "\"tshark::-Y,-r\". Never include secrets: write placeholders such as <token>,\n"
    "<host> or <branch>. Copy each signature exactly as it appears above. If nothing\n"
    "is worth an entry, reply with only: NONE\n";

static const char agent_note[] =
    "\n"
    "When an existing entry already teaches an operation above, reply for it with the\n"
    "frontmatter alone, and vade records the signature on that entry:\n"
    "\n"
    "---\n"
    "id: <the existing id>\n"
    "signatures: [<the signatures above that it covers>]\n"
    "---\n";

void hook_agent_prompt(const struct strlist *sigs, const struct strlist *examples,
                       const char *existing, int project, struct buf *out)
{
    buf_puts(out, agent_intro);
    for (size_t k = 0; k < sigs->n; k++) {
        buf_printf(out, "  %s    ", sigs->v[k]);
        one_line(k < examples->n ? examples->v[k] : "", EXAMPLE_MAX, out);
        buf_putc(out, '\n');
    }
    if (*existing) {
        buf_puts(out, agent_existing);
        buf_puts(out, existing);
    }
    buf_puts(out, agent_request);
    if (*existing)
        buf_puts(out, agent_note);
    if (project)
        buf_printf(out, "\n%s", author_scope_note);
}

/* The end of text, scrubbed of secret-looking words: it comes from a model and goes to disk. */
static void log_tail(struct term *log, const char *what, const struct buf *text)
{
    struct buf clean = BUF_INIT;
    entry_scrub(buf_str(text), &clean);
    size_t n = clean.len;
    while (n && isspace((unsigned char)clean.ptr[n - 1]))
        n--;
    size_t from = n > LOG_TAIL_MAX ? n - LOG_TAIL_MAX : 0;
    term_line(log, "%s: %.*s", what, (int)(n - from), clean.ptr + from);
    buf_free(&clean);
}

/* Run h's recipe in a scratch directory that does not outlive it. */
static int resume_run(const struct harness *h, const char *binary, const char *session,
                      const char *prompt, struct buf *out, struct buf *errout, int *status,
                      struct buf *err)
{
    struct buf scratch = BUF_INIT;
    const char *tmp = getenv("TMPDIR");
    buf_printf(&scratch, "%s/vade-resume-XXXXXX", tmp && *tmp ? tmp : "/tmp");
    if (!mkdtemp(scratch.ptr)) {
        buf_printf(err, "%s: %s", scratch.ptr, strerror(errno));
        buf_free(&scratch);
        return -1;
    }
    const char *argv[HARNESS_RESUME_ARGV];
    harness_resume_argv(h, binary, prompt, session, scratch.ptr, argv);
    struct proc p = {argv, NULL, 0, HOOK_AGENT_TIMEOUT};

    /* Should the run's own hooks fire anyway, they must not capture or author again. */
    const char *was = getenv("VADE_DISABLE");
    char *saved = was ? xstrdup(was) : NULL;
    setenv("VADE_DISABLE", "1", 1);
    int rc = proc_run(&p, out, errout, status, err);
    if (saved)
        setenv("VADE_DISABLE", saved, 1);
    else
        unsetenv("VADE_DISABLE");
    free(saved);
    remove_tree(scratch.ptr);
    buf_free(&scratch);
    return rc;
}

/* Resume the session headless through h's recipe, and take the entries it writes. */
static void agent_entries(struct author *a, sqlite3 *db, const struct config *cfg,
                          const struct harness *h, const char *session, const struct worth_list *q,
                          struct term *log)
{
    struct buf prompt = BUF_INIT, out = BUF_INIT, errout = BUF_INIT, e = BUF_INIT;
    struct buf existing = BUF_INIT;
    struct strlist sigs = STRLIST_INIT, examples = STRLIST_INIT, tools = STRLIST_INIT;
    struct view v;
    const char *binary = config_binary(cfg, h->binary);
    for (size_t k = 0; k < q->n; k++) {
        strlist_add(&tools, q->v[k].tool);
        if (k < AGENT_MAX_SIGS) {
            strlist_push(&sigs, q->v[k].fine);
            strlist_push(&examples, q->v[k].example);
        }
    }
    kbset_view(a->kbs, &v);
    author_list_entries(&v, &tools, &existing);
    view_free(&v);
    hook_agent_prompt(&sigs, &examples, buf_str(&existing), a->kbs->has_project, &prompt);

    int status = 0;
    int rc = resume_run(h, binary, session, prompt.ptr, &out, &errout, &status, &e);

    term_line(log, "asking %s for entries on %zu signature%s", binary, sigs.n,
              sigs.n == 1 ? "" : "s");
    if (rc != 0) {
        term_say(log, "%s", e.ptr);
    } else if (status != 0) {
        buf_printf(&e, "%s exited with status %d", binary, status);
        log_tail(log, e.ptr, &errout);
    } else if (author_reply(a, db, buf_str(&out), &sigs, log) == 0) {
        log_tail(log, "no entries", &out);
    }
    strlist_free(&sigs);
    strlist_free(&examples);
    strlist_free(&tools);
    buf_free(&existing);
    buf_free(&prompt);
    buf_free(&out);
    buf_free(&errout);
    buf_free(&e);
}

/* Draft what the session still leaves undocumented with the configured model. */
static int model_entries(struct author *a, sqlite3 *db, const char *session, struct term *log)
{
    struct worth_list q = {NULL, 0, 0};
    struct strlist sigs = STRLIST_INIT;
    struct buf e = BUF_INIT;
    int rc = worth_session(db, a->kbs, session, &q, &e);
    if (rc != 0) {
        term_say(log, "%s", e.ptr);
    } else {
        worth_sigs(&q, &sigs);
        rc = author_write(a, db, &sigs, 0, log, log);
    }
    worth_list_free(&q);
    strlist_free(&sigs);
    buf_free(&e);
    return rc;
}

int hook_session_end(const char *session, const char *cwd, const struct harness *h, FILE *f)
{
    struct term t, *log = &t;
    char when[32], today[16];
    term_open(&t, f);
    time_t now = time(NULL);
    struct tm tm;
    int dated = localtime_r(&now, &tm) != NULL;
    if (!dated || strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &tm) == 0)
        snprintf(when, sizeof when, "?");
    if (!dated || strftime(today, sizeof today, "%Y-%m-%d", &tm) == 0)
        snprintf(today, sizeof today, "1970-01-01");
    term_line(log, "== %s session %s", when, session);
    if (cwd && *cwd && chdir(cwd) != 0)
        term_say(log, "cannot enter %s: %s", cwd, strerror(errno));

    struct worth_list q = {NULL, 0, 0};
    struct config cfg;
    struct kbset kbs;
    struct model model;
    sqlite3 *db = NULL;
    struct buf e = BUF_INIT;
    int opened = 0, has_model = 0;
    memset(&kbs, 0, sizeof kbs);
    memset(&model, 0, sizeof model);
    int rc = config_load(&cfg, &e);
    if (rc == 0) {
        rc = kbset_open(&kbs, cwd, &e);
        opened = rc == 0;
    }
    if (rc == 0 && !kbs.has_global && !kbs.has_project) {
        term_say(log, "no knowledge base yet; run 'vade init' to start one");
        rc = 1;
    }
    if (rc == 0 && (capture_open(&db, &e) != 0 || worth_session(db, &kbs, session, &q, &e) != 0))
        rc = -1;
    if (rc < 0)
        term_say(log, "%s", e.ptr);
    else if (rc == 0 && q.n == 0)
        term_line(log, "nothing to write: the session ran nothing new that needs an entry");

    if (rc == 0 && q.n > 0) {
        struct author a = {
            .kbs = &kbs,
            .target = kbs.has_global ? &kbs.global : &kbs.project,
            .today = today,
            .review_global = cfg.review,
            .review_project = cfg.project_review,
            .route = 1,
        };
        if (h && cfg.resume && harness_resumes(h))
            agent_entries(&a, db, &cfg, h, session, &q, log);
        buf_reset(&e);
        int m = model_init(&model, &cfg, &e);
        has_model = m == 0;
        if (has_model) {
            a.model = &model;
            rc = model_entries(&a, db, session, log);
        } else if (m > 0) {
            term_line(log, "no drafts: no model is configured in config.toml");
        } else {
            term_say(log, "config.toml: %s", e.ptr);
            rc = -1;
        }
    }
    fflush(f);
    if (has_model)
        model_free(&model);
    sqlite3_close(db);
    if (opened)
        kbset_free(&kbs);
    config_free(&cfg);
    worth_list_free(&q);
    buf_free(&e);
    return rc < 0 ? -1 : 0;
}
