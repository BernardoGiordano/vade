#include "cli.h"

#include "analyze.h"
#include "capture.h"
#include "logdb.h"
#include "util.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SIG_WIDTH_MAX 48
#define EXAMPLE_MAX   72

static const char usage[] =
    "usage: vade <command> [args]\n"
    "\n"
    "commands:\n"
    "  new [-n N | --all]  operations you run most and have never written up\n"
    "  capture             log one capture, read as a JSON object on stdin\n"
    "  sig <command>       show how vade redacts and signs a command line\n"
    "  help                show this help\n"
    "  version             print the version\n"
    "\n"
    "environment:\n"
    "  VADE_HOME           data directory (default ~/.vade)\n"
    "  VADE_SHELL          shell that vade-sh runs (default /bin/bash)\n"
    "  VADE_AGENT          agent name that vade-sh records (default shim)\n"
    "  VADE_SESSION        session id that vade-sh records\n"
    "  VADE_DISABLE=1      vade-sh runs commands without capturing them\n";

static const char *const ignored[] = {
    ".",     ":",      "[",      "[[",      "alias", "cd",     "clear",   "declare", "echo",
    "exit",  "export", "false",  "history", "local", "printf", "pwd",     "read",    "return",
    "shift", "sleep",  "source", "test",    "true",  "type",   "unalias", "unset",   "wait",
};

struct row {
    char *fine;
    char *example;
    long long count;
    long long last_ms;
};

struct rows {
    struct row *v;
    size_t n;
    size_t cap;
    size_t limit; /* 0 for no limit */
};

int cli_ignored(const char *tool)
{
    for (size_t k = 0; k < ARRAY_LEN(ignored); k++)
        if (strcmp(tool, ignored[k]) == 0)
            return 1;
    return 0;
}

static int collect(const struct queue_item *it, void *ud)
{
    struct rows *rows = ud;
    if (cli_ignored(it->tool))
        return 0;
    struct row r = {xstrdup(it->fine), xstrdup(it->example ? it->example : ""), it->count,
                    it->last_ms};
    VEC_PUSH(rows->v, rows->n, rows->cap, r);
    return rows->limit && rows->n >= rows->limit;
}

/* s on one line, cut to at most max bytes on a UTF-8 boundary. */
static void one_line(const char *s, size_t max, struct buf *out)
{
    size_t n = 0;
    for (; s[n] && out->len < max; n++)
        buf_putc(out, strchr("\n\r\t", s[n]) ? ' ' : s[n]);
    if (!s[n])
        return;

    /* Drop a trailing multibyte character the cut left incomplete. */
    size_t lead = out->len;
    while (lead > 0 && ((unsigned char)out->ptr[lead - 1] & 0xC0) == 0x80)
        lead--;
    if (lead > 0) {
        unsigned char c = (unsigned char)out->ptr[lead - 1];
        size_t want = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
        if (out->len - (lead - 1) < want)
            out->len = lead - 1;
    }
    out->ptr[out->len] = '\0';
    buf_puts(out, "...");
}

static void format_time(long long ms, char *out, size_t cap)
{
    time_t t = (time_t)(ms / 1000);
    struct tm tm;
    if (!localtime_r(&t, &tm) || strftime(out, cap, "%Y-%m-%d %H:%M", &tm) == 0)
        snprintf(out, cap, "?");
}

static int cmd_new(int argc, char *const argv[], FILE *out, FILE *err)
{
    struct rows rows = {NULL, 0, 0, 20};
    for (int i = 2; i < argc; i++) {
        char *end;
        if (strcmp(argv[i], "--all") == 0) {
            rows.limit = 0;
        } else if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) {
            long n = strtol(argv[++i], &end, 10);
            if (*end || n <= 0) {
                fprintf(err, "vade new: -n needs a positive number\n");
                return 2;
            }
            rows.limit = (size_t)n;
        } else {
            fprintf(err, "vade new: unknown argument '%s'\n", argv[i]);
            return 2;
        }
    }

    struct buf e = BUF_INIT;
    sqlite3 *db = NULL;
    int rc = capture_open(&db, &e);
    if (rc == 0)
        rc = logdb_queue(db, collect, &rows, &e);
    sqlite3_close(db);
    if (rc != 0)
        fprintf(err, "vade: %s\n", buf_str(&e));

    if (rc == 0 && rows.n == 0)
        fputs("Nothing queued yet. Point an agent's shell at vade-sh to start capturing.\n", out);
    if (rc == 0 && rows.n > 0) {
        int width = 9;
        for (size_t k = 0; k < rows.n; k++) {
            size_t len = strlen(rows.v[k].fine);
            if (len > (size_t)width)
                width = len > SIG_WIDTH_MAX ? SIG_WIDTH_MAX : (int)len;
        }
        fprintf(out, "%5s  %-16s  %-*s  %s\n", "COUNT", "LAST SEEN", width, "SIGNATURE", "EXAMPLE");
        for (size_t k = 0; k < rows.n; k++) {
            char when[32];
            struct buf ex = BUF_INIT;
            format_time(rows.v[k].last_ms, when, sizeof when);
            one_line(rows.v[k].example, EXAMPLE_MAX, &ex);
            fprintf(out, "%5lld  %-16s  %-*s  %s\n", rows.v[k].count, when, width, rows.v[k].fine,
                    buf_str(&ex));
            buf_free(&ex);
        }
    }

    for (size_t k = 0; k < rows.n; k++) {
        free(rows.v[k].fine);
        free(rows.v[k].example);
    }
    free(rows.v);
    buf_free(&e);
    return rc == 0 ? 0 : 1;
}

static int cmd_capture(FILE *in, FILE *err)
{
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

static int cmd_sig(int argc, char *const argv[], FILE *out, FILE *err)
{
    if (argc < 3) {
        fputs("usage: vade sig <command>\n", err);
        return 2;
    }
    struct buf cmd = BUF_INIT;
    for (int i = 2; i < argc; i++) {
        if (i > 2)
            buf_putc(&cmd, ' ');
        buf_puts(&cmd, argv[i]);
    }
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

int cli_main(int argc, char *const argv[], FILE *in, FILE *out, FILE *err)
{
    const char *cmd = argc > 1 ? argv[1] : "help";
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
        return cmd_capture(in, err);
    if (strcmp(cmd, "sig") == 0)
        return cmd_sig(argc, argv, out, err);
    fprintf(err, "vade: unknown command '%s'\n\n%s", cmd, usage);
    return 2;
}
