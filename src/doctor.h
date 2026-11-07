#ifndef VADE_DOCTOR_H
#define VADE_DOCTOR_H

#include "term.h"

#include <sqlite3.h>

/*
 * vade doctor walks the capture chain and says what each link shows:
 *
 *   settings   Claude Code's settings files parse and hook this vade
 *   captures   log.db holds captures, from which agents, and how recently
 *   base       a knowledge base exists for authoring to write to
 *   config     config.toml parses, and which model drafts
 *   session    what the last session end wrote to authoring.log
 *   errors     what errors.log recorded in the last week
 *
 * It writes nothing. log.db opens read-only, and a missing file is a finding.
 */

enum doctor_level { DOCTOR_OK, DOCTOR_WARN, DOCTOR_FAIL };

struct doctor_env {
    const char *vade;       /* this vade's absolute path */
    const char *claude_dir; /* $CLAUDE_CONFIG_DIR or ~/.claude; NULL when neither is known */
    const char *cwd;        /* where project settings and a project base live; may be NULL */
    long long now_ms;
    int disabled; /* VADE_DISABLE is set where vade doctor runs */
};

/* Print one line per finding to out, or none when out is NULL. Returns the worst level found. */
enum doctor_level doctor_run(const struct doctor_env *env, struct term *out);

/* The settings link alone, which vade setup checks its work with. */
enum doctor_level doctor_settings(const struct doctor_env *env, struct term *out);

/* Line and column of the first syntax error in text. Returns -1 when it cannot be placed. */
int doctor_json_error(sqlite3 *db, const char *text, long long *line, long long *column);

/* The Claude Code events vade hooks, named by doctor_events. */
enum doctor_event { DOCTOR_POST, DOCTOR_FAILURE, DOCTOR_END, DOCTOR_EVENTS };
extern const char *const doctor_events[DOCTOR_EVENTS];

enum doctor_runs { DOCTOR_RUNS_THIS, DOCTOR_RUNS_OTHER, DOCTOR_RUNS_MISSING, DOCTOR_RUNS_UNKNOWN };

/* A hook on one of doctor_events whose command reads "<program> hook claude-code ...". */
struct doctor_hook {
    enum doctor_event event;
    int bash; /* its group's matcher selects Bash; always set for SessionEnd */
    char *at; /* JSON path of the hook object */
    char *command;
    char *matcher;     /* as written, or its JSON type when it is not a string */
    char *program;     /* as written */
    char *resolved;    /* its absolute path; as written when it expands */
    size_t start, end; /* the program's bytes in command */
    enum doctor_runs runs;
};

struct doctor_hooks {
    struct doctor_hook *v;
    size_t n, cap;
    size_t others; /* hooks that do not run vade */
};

/*
 * The vade hooks in settings, the text of a settings file holding a JSON
 * object, compared with this vade at path vade. Returns -1 with err set when
 * SQLite cannot read it.
 */
int doctor_hooks_read(sqlite3 *db, const char *settings, const char *vade, struct doctor_hooks *h,
                      struct buf *err);
void doctor_hooks_free(struct doctor_hooks *h);

#endif
