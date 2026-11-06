#ifndef VADE_PROC_H
#define VADE_PROC_H

#include "util.h"

/*
 * Run a child process to completion: write input to its stdin, collect its
 * stdout and stderr, and kill it when it outlives the timeout.
 */

#define PROC_MAX_OUTPUT (1u << 22)

struct proc {
    const char *const *argv; /* argv[0] is looked up in PATH */
    const char *input;       /* NULL for no input */
    size_t inlen;
    int timeout_s; /* 0 for no limit */
};

/*
 * *status is the exit code, or 128 + signal. 127 means the program could
 * not be run. Returns -1 only when vade itself failed: no fork, a timeout,
 * or output over PROC_MAX_OUTPUT.
 */
int proc_run(const struct proc *p, struct buf *out, struct buf *errout, int *status,
             struct buf *err);

/*
 * Fork a detached grandchild for work the caller must not wait on. It runs
 * in its own session with /dev/null as stdin, stdout and stderr and no other
 * inherited descriptors, so a caller waiting for EOF on a pipe sees it at
 * once. Returns 0 in the grandchild, 1 in the caller and -1 when fork fails.
 */
int proc_detach(void);

#endif
