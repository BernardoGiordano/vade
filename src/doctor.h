#ifndef VADE_DOCTOR_H
#define VADE_DOCTOR_H

#include "term.h"

#include <sqlite3.h>

/*
 * vade doctor walks the capture chain and says what each link shows:
 *
 *   settings   each harness on this machine: its hook files parse and run this vade
 *   captures   log.db holds captures, from which agents, and how recently
 *   base       a knowledge base exists for authoring to write to
 *   config     config.toml parses, and which model drafts
 *   session    what the last session end wrote to authoring.log
 *   errors     what errors.log recorded in the last week
 *
 * A harness not on this machine says nothing. One whose files are broken fails.
 * One that lacks vade's hooks fails only when no other harness captures, and
 * otherwise warns. With no harness and no capture at all, the chain fails.
 *
 * It writes nothing. log.db opens read-only, and a missing file is a finding.
 */

enum doctor_level { DOCTOR_OK, DOCTOR_WARN, DOCTOR_FAIL };

struct harness;

struct doctor_env {
    const char *vade; /* this vade's absolute path */
    const char *cwd;  /* where project settings and a project base live; may be NULL */
    long long now_ms;
    int disabled; /* VADE_DISABLE is set where vade doctor runs */
};

/* Print one line per finding to out, or none when out is NULL. Returns the worst level found. */
enum doctor_level doctor_run(const struct doctor_env *env, struct term *out);

/* One harness's settings, where a hook it lacks fails. vade setup checks its work with this. */
enum doctor_level doctor_settings(const struct doctor_env *env, const struct harness *h,
                                  struct term *out);

/* Whether a harness is on this machine, and whether any hook there runs vade. */
enum doctor_presence { DOCTOR_ABSENT, DOCTOR_UNHOOKED, DOCTOR_HOOKED };
enum doctor_presence doctor_harness(const struct doctor_env *env, const struct harness *h);

/* Line and column of the first syntax error in text. Returns -1 when it cannot be placed. */
int doctor_json_error(sqlite3 *db, const char *text, long long *line, long long *column);

/* The events vade hooks: a row's after, failed and end. doctor_events names Claude Code's. */
enum doctor_event { DOCTOR_POST, DOCTOR_FAILURE, DOCTOR_END, DOCTOR_EVENTS };
extern const char *const doctor_events[DOCTOR_EVENTS];

enum doctor_runs { DOCTOR_RUNS_THIS, DOCTOR_RUNS_OTHER, DOCTOR_RUNS_MISSING, DOCTOR_RUNS_UNKNOWN };

/* A hook on one of a row's events whose command reads "<program> hook <harness> ...". */
struct doctor_hook {
    enum doctor_event event;
    int bash; /* its group's matcher selects the shell tool; always set for the end event */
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
 * The vade hooks for one harness in settings, the text of a settings file
 * holding a JSON object, compared with this vade at path vade. Returns -1 with
 * err set when SQLite cannot read it.
 */
int doctor_hooks_read(sqlite3 *db, const struct harness *harness, const char *settings,
                      const char *vade, struct doctor_hooks *h, struct buf *err);
void doctor_hooks_free(struct doctor_hooks *h);

#endif
