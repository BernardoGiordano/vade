#ifndef VADE_CLI_H
#define VADE_CLI_H

#include <stddef.h>
#include <stdio.h>

#define VADE_VERSION "0.1.0"

/* The hidden command that makes vade the detached worker of vade hook. */
#define CLI_HOOK_WORKER "__hook-worker"

struct buf;
struct term;

/*
 * The command table. Each row is one command, and dispatch, the check that a
 * line fits a command, vade help, vade <command> --help, usage errors and
 * shell completion all read it.
 */

/* Where vade help lists a command. */
enum cli_group { CLI_LOOKUP, CLI_BUILD, CLI_SETUP, CLI_PLUMBING, CLI_HIDDEN };

/* An option a command takes. */
struct cli_flag {
    const char *name; /* -n */
    const char *arg;  /* what it takes, N; NULL for nothing */
    const char *what; /* one line for vade <command> --help */
};

#define CLI_FLAGS 5

struct cli_command {
    const char *name; /* NULL for the query, which takes every line no command claims */
    const char *also; /* other spellings, space-separated */
    enum cli_group group;
    const char *usage;   /* each form after "vade ", one a line */
    const char *summary; /* one line for vade help */
    struct cli_flag flags[CLI_FLAGS];
    const char *words;   /* bare words a shell can offer, space-separated */
    const char *dynamic; /* what vade __complete adds for a shell; NULL for nothing */

    /* Whether w, the nth of bare words after the name, fits. NULL claims every line. */
    int (*fits)(const char *w, int nth, int bare);
    int (*run)(int argc, char *const argv[], FILE *in, struct term *out, struct term *err);
};

/* The kth row of the command table, or NULL past the last. */
const struct cli_command *cli_command(size_t k);

/* c's usage forms as a person reads them, with <harness> spelled out from the harness table. */
void cli_usage(const struct cli_command *c, struct buf *out);

/* The vade command line, with its streams injectable for tests. */
int cli_main(int argc, char *const argv[], FILE *in, FILE *out, FILE *err);

#endif
