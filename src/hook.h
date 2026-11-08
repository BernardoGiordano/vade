#ifndef VADE_HOOK_H
#define VADE_HOOK_H

#include "capture.h"
#include "harness.h"

#include <stdio.h>

/*
 * Agent and shell integrations. What a hook receives becomes a capture, or
 * authoring when an agent session ends:
 *
 *   vade hook <harness>   a hook payload on stdin, mapped through a row of harness.h
 *   vade hook contract    a payload already shaped like the capture contract
 *   vade hook shell       a command line typed at an interactive shell
 *
 * vade hook never fails its caller. It reads its input, hands the work to a
 * detached process and exits 0; problems go to $VADE_HOME/errors.log.
 */

#define HOOK_MAX_INPUT     (1u << 24)
#define HOOK_AGENT_TIMEOUT 600

/* A command line typed at a shell, without the newline a here-string adds, as a capture. */
void hook_shell_capture(const char *line, const char *cwd, struct capture *c);

/*
 * Read a payload that an integration vade has no row for already wrote in the
 * capture contract. Its optional event names what the object is. "command" is
 * the default and makes it a capture, and "session_end" asks for authoring of
 * the session_id it carries, in its cwd. db only provides SQLite's JSON
 * functions.
 */
int hook_contract_parse(sqlite3 *db, const char *payload, struct harness_action *a,
                        struct buf *err);

/*
 * The request for entries that a resumed session receives. existing lists the
 * entries it must not repeat and may be empty; project says the session's
 * repository has a base of its own.
 */
void hook_agent_prompt(const struct strlist *sigs, const struct strlist *examples,
                       const char *existing, int project, struct buf *out);

/*
 * Author what one finished session left undocumented: first a headless run of
 * h's recipe that resumes the conversation, then the drafting model for what
 * that run neither wrote nor declined. Both go through the intake in author.c,
 * and each draft's scope picks its base. Reports go to log.
 *
 * The recipe runs only when every promise in h's row holds and config.toml
 * allows it. A NULL h leaves it out, and the model alone drafts.
 */
int hook_session_end(const char *session, const char *cwd, const struct harness *h, FILE *log);

#endif
