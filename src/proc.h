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
 * not be run. Returns -1 only when vade itself failed: no process to spare,
 * a timeout, or output over PROC_MAX_OUTPUT.
 */
int proc_run(const struct proc *p, struct buf *out, struct buf *errout, int *status,
             struct buf *err);

/*
 * Run argv on this process's own stdin, stdout and stderr, as an editor needs,
 * and wait for it. vade ignores SIGINT and SIGQUIT meanwhile, so they reach
 * only the child, and passes SIGTERM and SIGHUP on, so it outlives the child.
 * *status is as for proc_run. Returns -1 when argv[0] cannot be started.
 */
int proc_attach(const char *const *argv, int *status, struct buf *err);

/*
 * proc_attach, with input on the child's stdin through a pipe and out_fd as its
 * stdout, as a pager needs. A child that exits before it reads all of input is
 * no error.
 */
int proc_attach_input(const char *const *argv, const char *input, int out_fd, int *status,
                      struct buf *err);

/* Path of the running executable, whatever argv[0] claims. Returns -1 when unknown. */
int proc_exe_path(struct buf *out);

/*
 * Run this executable again with argv, as a worker nobody has to wait on or
 * reap. It starts in a fresh process image, so nothing the caller did can
 * affect it, and main must pass argv to proc_worker_begin. The caller waits
 * only for the worker's first stage to exit, plus the worker's reading of any
 * input a pipe cannot hold. Returns 0, or -1 with err set.
 */
int proc_detach(const char *const *argv, const char *input, size_t inlen, struct buf *err);

/*
 * The first thing a worker does. The first stage starts the second and exits
 * here, so this call returns only in the second, which runs in its own session
 * with SIGHUP, SIGINT and SIGPIPE ignored, /dev/null as stdout and stderr, and
 * no descriptors above stderr. Fills input with what proc_detach sent, or
 * returns -1 with err set when more than max bytes or fewer than sent arrived.
 */
int proc_worker_begin(char *const argv[], size_t max, struct buf *input, struct buf *err);

#endif
