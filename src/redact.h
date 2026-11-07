#ifndef VADE_REDACT_H
#define VADE_REDACT_H

#include "util.h"

#include <stddef.h>

/*
 * The one secret check. Capture, entry scrubbing and the outgoing sync scan
 * all judge text here, so a rule added once holds at every exit. Words are
 * judged one simple command at a time, so a value can be known for a secret
 * by the flag, key or tool before it.
 */

#define REDACTED "<redacted>"

/*
 * Redact the words of one simple command, argv first, with no assignments.
 * out[k] gets a redacted copy of w[k], or NULL when it stays as it is.
 * Returns how many words changed.
 */
size_t redact_command(const char *const *w, size_t n, char **out);

/* Redacted copy of a word with no command around it, or NULL when nothing in it looks secret. */
char *redact_word(const char *word);

/* Whether the command w reads a secret on stdin, as sudo -S does. */
int redact_reads_secret(const char *const *w, size_t n);

/*
 * Redact what the command w writes to a pipe whose reader takes it as a
 * secret, as echo does in echo pw | sudo -S. out as for redact_command.
 */
size_t redact_piped(const char *const *w, size_t n, char **out);

/*
 * Copy text to out with the values of "key": "value" pairs redacted when the
 * key names a secret, as in a JSON request body. Returns how many it redacted.
 */
size_t redact_pairs(const char *text, struct buf *out);

/* Whether a command must never be logged at all: password managers and credential helpers. */
int redact_denied(const char *tool, const char *coarse);

/* Shannon entropy of s[0..n) in bits per byte. */
double redact_entropy(const char *s, size_t n);

/* s quoted for display in a shell command line. */
char *redact_quote(const char *s);

#endif
