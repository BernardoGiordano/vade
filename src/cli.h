#ifndef VADE_CLI_H
#define VADE_CLI_H

#include <stdio.h>

#define VADE_VERSION "0.1.0"

/* The hidden command that makes vade the detached worker of vade hook. */
#define CLI_HOOK_WORKER "__hook-worker"

/* The vade command line, with its streams injectable for tests. */
int cli_main(int argc, char *const argv[], FILE *in, FILE *out, FILE *err);

#endif
