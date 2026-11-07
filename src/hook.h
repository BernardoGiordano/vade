#ifndef VADE_HOOK_H
#define VADE_HOOK_H

#include "capture.h"
#include "doctor.h"

#include <stdio.h>

/*
 * Agent and shell integrations. An adapter maps what a hook receives onto
 * the capture contract, or onto authoring when an agent session ends:
 *
 *   vade hook claude-code   a Claude Code hook payload on stdin
 *   vade hook shell         a command line typed at an interactive shell
 *
 * vade hook never fails its caller. It reads its input, hands the work to a
 * detached process and exits 0; problems go to $VADE_HOME/errors.log.
 */

#define HOOK_MAX_INPUT     (1u << 24)
#define HOOK_AGENT_TIMEOUT 600

enum hook_kind {
    HOOK_IGNORE, /* an event or tool vade has no use for */
    HOOK_CAPTURE,
    HOOK_SESSION_END,
};

struct hook_action {
    enum hook_kind kind;
    struct capture capture; /* HOOK_CAPTURE */
    char *session_id;       /* HOOK_SESSION_END */
    char *cwd;              /* HOOK_SESSION_END; NULL when the payload has none */
};

void hook_action_free(struct hook_action *a);

/*
 * Map a Claude Code payload. PostToolUse and PostToolUseFailure on the Bash
 * tool become captures; SessionEnd becomes session-end authoring. db only
 * provides SQLite's JSON functions.
 */
int hook_claude_code(sqlite3 *db, const char *payload, struct hook_action *a, struct buf *err);

/* The exit code from a PostToolUseFailure error, whose first line reads "Exit code N". */
int hook_exit_code(const char *error, int *code);

/* A Claude Code session id: letters, digits, '.', '_' and '-', not starting with '-'. */
int hook_valid_session(const char *id);

/* A command line typed at a shell, without the newline a here-string adds, as a capture. */
void hook_shell_capture(const char *line, const char *cwd, struct capture *c);

/* The snippet for eval "$(vade shell-init <shell>)". Returns -1 for a shell vade does not know. */
int hook_shell_init(const char *shell, const char *vade, struct buf *out);

/* The line for that snippet that prints the digest in the first interactive shell of the week. */
void hook_shell_digest(const char *vade, struct buf *out);

/*
 * What to add to Claude Code's settings.json, and the MCP command, for the vade
 * at path vade. json prints the hooks alone, as a settings object to save to a file.
 */
int hook_claude_setup(sqlite3 *db, const char *vade, int json, struct buf *out, struct buf *err);

/* What vade setup does to the vade hook on one event. */
enum hook_step { HOOK_KEEP, HOOK_ADD, HOOK_UPDATE };

struct hook_plan {
    enum hook_step step[DOCTOR_EVENTS];
    char *runs[DOCTOR_EVENTS]; /* the program a kept hook runs, or an updated one ran */
    size_t others;             /* hooks that are not vade's, left as they are */
    char *text;                /* the merged settings; NULL when nothing changes */
};

/*
 * Merge vade's hooks into settings, the text of a Claude Code settings file,
 * or NULL when there is none. An event keeps a Bash hook that runs the vade at
 * path vade, or a program only a shell can resolve. A hook that runs another
 * program is pointed at this vade, and an event with neither gets a new group.
 * Everything else stays as it is. Returns -1 with err set when settings is
 * not a JSON object whose hooks Claude Code can read.
 */
int hook_claude_merge(sqlite3 *db, const char *settings, const char *vade, struct hook_plan *plan,
                      struct buf *err);
void hook_plan_free(struct hook_plan *plan);

/*
 * The request for entries that the session-end Claude Code run receives.
 * existing lists the entries it must not repeat and may be empty; project says
 * the session's repository has a base of its own.
 */
void hook_agent_prompt(const struct strlist *sigs, const struct strlist *examples,
                       const char *existing, int project, struct buf *out);

/*
 * Author what one finished session left undocumented: first a headless Claude
 * Code run that resumes the conversation, when agent is set, then the drafting
 * model for what the agent neither wrote nor declined. Both go through the
 * intake in author.c, and each draft's scope picks its base. Reports go to log.
 */
int hook_session_end(const char *session, const char *cwd, int agent, FILE *log);

#endif
