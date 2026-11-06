#ifndef VADE_ANALYZE_H
#define VADE_ANALYZE_H

#include <stddef.h>

/*
 * One pass over a captured command line: split it into simple commands,
 * redact secrets, and derive a signature for every invocation, including the
 * ones nested in sudo, xargs, bash -c or ssh.
 */

struct invocation {
    char *tool;
    char *coarse;
    char *fine;
    char *text; /* the simple command, redacted */
};

struct analysis {
    char *redacted; /* the whole command line, redacted; NULL when dropped */
    struct invocation *inv;
    size_t ninv;
    size_t capinv;
    int dropped; /* a command matched the denylist, so nothing may be stored */
};

void analyze(const char *cmd, struct analysis *out);
void analysis_free(struct analysis *a);

#endif
