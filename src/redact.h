#ifndef VADE_REDACT_H
#define VADE_REDACT_H

#include <stddef.h>

/*
 * Secret redaction at the capture boundary. Words are judged one at a time,
 * with just enough context to know when the previous word was a flag that
 * takes a secret.
 */

#define REDACTED "<redacted>"

struct redact_ctx {
    const char *prev;  /* previous word of the simple command, or NULL */
    const char *stool; /* tool whose short flags carry secrets (mysql, sshpass...), or NULL */
};

/* Redacted copy of word, or NULL when nothing in it looks secret. */
char *redact_word(const char *word, const struct redact_ctx *ctx);

/* Whether tool's attached short flags carry secrets, as in mysql -pSECRET. */
int redact_secret_tool(const char *tool);

/* Whether a command must never be logged at all: password managers and credential helpers. */
int redact_denied(const char *tool, const char *coarse);

/* Shannon entropy of s[0..n) in bits per byte. */
double redact_entropy(const char *s, size_t n);

/* s quoted for display in a shell command line. */
char *redact_quote(const char *s);

#endif
