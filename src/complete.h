#ifndef VADE_COMPLETE_H
#define VADE_COMPLETE_H

#include "util.h"

/*
 * Shell completion. The script is generated from one table of subcommands,
 * and asks vade __complete for what only vade knows: entry ids and queued
 * signatures.
 */

/* The script for eval "$(vade completion <shell>)". Returns -1 for a shell vade does not know. */
int complete_script(const char *shell, const char *vade, struct buf *out);

/* Whether a shell can offer word as one candidate: no spaces or control characters. */
int complete_word_ok(const char *word);

#endif
