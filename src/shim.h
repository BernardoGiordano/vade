#ifndef VADE_SHIM_H
#define VADE_SHIM_H

/*
 * vade-sh: a stand-in for $SHELL. It hands the -c script to a detached
 * capture process and execs the real shell with the same arguments, so the
 * agent waits on nothing and a vade failure cannot break a command.
 */

/* The -c script, or NULL when the shell is not running a command string. */
const char *shim_script(int argc, char *const argv[]);

/* $VADE_SHELL when usable, else /bin/bash, else /bin/sh. Never vade-sh itself. */
const char *shim_real_shell(void);

/* argv for the real shell; a login-shell argv[0] such as -zsh stays a login shell. */
char **shim_argv(int argc, char *const argv[], const char *shell);

/* The argument that makes vade-sh a detached worker instead of a shell. */
#define SHIM_WORKER_ARG "--vade-capture"

/* Log script from a detached worker, in vade-sh run again. Errors go to log_error. */
void shim_capture_async(const char *script);

/* The main function of that worker. It captures the script proc_detach sent. */
int shim_worker(char *const argv[]);

/* The work done by the worker. Returns 0 when the capture was handled. */
int shim_capture(const char *script);

#endif
