#ifndef VADE_DOCTOR_H
#define VADE_DOCTOR_H

#include "term.h"

#include <sqlite3.h>

/*
 * vade doctor walks the capture chain and says what each link shows:
 *
 *   settings   each harness on this machine: its hook files parse and run this vade
 *   mcp        each harness with hooks, and each reader set up here: it runs this vade's server
 *   captures   log.db holds captures, from which agents, and how recently
 *   base       a knowledge base exists for authoring to write to
 *   config     config.toml parses, and which model drafts
 *   resume     each hooked harness: which promises keep it from resuming a session
 *   session    what the last session end wrote to authoring.log
 *   errors     what errors.log recorded in the last week
 *
 * A harness not on this machine says nothing. One whose files are broken fails.
 * One that lacks vade's hooks fails only when no other harness captures, and
 * otherwise warns. With no harness and no capture at all, the chain fails. A
 * reader says nothing until its MCP file names a server called vade.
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

/* One harness's settings, where a hook it lacks fails, or a reader's server, where a missing
   one fails. vade setup checks its work with this. */
enum doctor_level doctor_settings(const struct doctor_env *env, const struct harness *h,
                                  struct term *out);

/* Whether a harness is on this machine, and whether any hook there runs vade. For a
   reader, whether its MCP file holds a server called vade. */
enum doctor_presence { DOCTOR_ABSENT, DOCTOR_UNHOOKED, DOCTOR_HOOKED };
enum doctor_presence doctor_harness(const struct doctor_env *env, const struct harness *h);

#endif
