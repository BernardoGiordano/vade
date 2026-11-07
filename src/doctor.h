#ifndef VADE_DOCTOR_H
#define VADE_DOCTOR_H

#include "term.h"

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

/* Print one line per finding to out. Returns the worst level found. */
enum doctor_level doctor_run(const struct doctor_env *env, struct term *out);

#endif
