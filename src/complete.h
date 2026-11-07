#ifndef VADE_COMPLETE_H
#define VADE_COMPLETE_H

#include "cli.h"
#include "util.h"

/*
 * Shell completion. The script is generated from the command table, and asks
 * vade __complete for what only vade knows: entry ids, the tools entries
 * involve, queued signatures and the commands vade help takes.
 */

/*
 * The script for eval "$(vade completion <shell>)", offering the n commands in
 * cmds. Returns -1 for a shell vade does not know.
 */
int complete_script(const char *shell, const char *vade, const struct cli_command *cmds, size_t n,
                    struct buf *out);

/* Whether a shell is offered c: every command that has a name and is not hidden. */
int complete_offered(const struct cli_command *c);

/* Whether a shell can offer word as one candidate: no spaces or control characters. */
int complete_word_ok(const char *word);

#endif
