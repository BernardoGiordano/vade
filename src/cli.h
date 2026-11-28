#ifndef VADE_CLI_H
#define VADE_CLI_H

#include <stddef.h>
#include <stdio.h>

#define VADE_VERSION "1.0.0"

/* The hidden command that makes vade the detached worker of vade hook. */
#define CLI_HOOK_WORKER "__hook-worker"

struct buf;
struct term;

/*
 * The command table. Each row is one command and its grammar: dispatch, the
 * check that a line fits a command, the parse of its arguments, vade help,
 * vade <command> --help, usage errors and shell completion all read it.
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

/* How a command reads the words after its name. */
enum cli_words {
    CLI_WORDS, /* options and words in any order */
    CLI_TEXT,  /* options, then text from the first word on, whatever it holds */
    CLI_RAW,   /* text from the first word on, with no options */
};

#define CLI_MANY (-1) /* no most words */

struct cli_args;

struct cli_command {
    const char *name; /* NULL for the query, which takes every line no command claims */
    const char *also; /* other spellings, space-separated */
    enum cli_group group;
    const char *usage;   /* each form after "vade ", one a line */
    const char *summary; /* one line for vade help */
    struct cli_flag flags[CLI_FLAGS];
    enum cli_words read;
    int least, most;     /* how many words it takes; most is CLI_MANY for no limit */
    int exits_zero;      /* a usage error goes to errors.log, and the command still exits 0 */
    const char *words;   /* bare words a shell can offer, space-separated */
    const char *dynamic; /* what vade __complete adds for a shell; NULL for nothing */

    /* Whether w, the nth of bare words after the name, fits. NULL claims every line. */
    int (*fits)(const char *w, int nth, int bare);

    /* Whether a word spelled like an option that it does not take is a word, as help reads
       --full. NULL for none. */
    int (*dashed)(const char *w);
    int (*run)(const struct cli_args *a, FILE *in, struct term *out, struct term *err);
};

/* A command line read against its command's row. */
struct cli_args {
    const struct cli_command *cmd;
    const char *opt[CLI_FLAGS]; /* each flag's value, "" for one that takes none; NULL if absent */
    char **words;               /* the words after the options, NULL-terminated */
    int n;
    int argc; /* the line as typed, for a command that passes it on */
    char *const *argv;
};

/*
 * Read argv against c: options into a->opt, the rest into a->words. Returns 0,
 * or -1 with what does not fit in err, which stays empty when only the count of
 * words is wrong. The walk always finishes, so a->words is whole either way.
 * a points into argv; cli_args_free releases the rest.
 */
int cli_parse(const struct cli_command *c, int argc, char *const argv[], struct cli_args *a,
              struct buf *err);
void cli_args_free(struct cli_args *a);

/* The value of c's option name, "" for one that takes none, or NULL when absent. */
const char *cli_opt(const struct cli_args *a, const char *name);

/* The kth row of the command table, or NULL past the last. */
const struct cli_command *cli_command(size_t k);

/* c's usage forms as a person reads them, with <harness> spelled out from the harness table. */
void cli_usage(const struct cli_command *c, struct buf *out);

/* The vade command line, with its streams injectable for tests. */
int cli_main(int argc, char *const argv[], FILE *in, FILE *out, FILE *err);

#endif
