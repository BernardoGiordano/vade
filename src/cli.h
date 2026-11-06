#ifndef VADE_CLI_H
#define VADE_CLI_H

#include <stdio.h>

#define VADE_VERSION "0.1.0"

/* The vade command line, with its streams injectable for tests. */
int cli_main(int argc, char *const argv[], FILE *in, FILE *out, FILE *err);

/* Whether tool is too basic to ever appear in the write queue. */
int cli_ignored(const char *tool);

#endif
