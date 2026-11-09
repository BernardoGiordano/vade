#ifndef VADE_TERM_H
#define VADE_TERM_H

#include "util.h"

/*
 * How vade talks to a person. Commands hand over outcomes, rows and Markdown,
 * and the stream they go to decides how those look:
 *
 *              terminal                              pipe or file
 *   colour     unless NO_COLOR is set                never
 *   Markdown   styled, wrapped to the width but      as written
 *              never past 80 columns, a blank line
 *              above and below, paged through $PAGER
 *              when longer than a screen
 *   tables     the last column cut to the width      as laid out
 *   paths      $HOME/ reads ~/                       as given
 *   hints      printed                               left out
 *
 * A line about vade itself, an error or a side effect, starts with "vade: ".
 * A line that answers the question asked has no prefix.
 */

enum term_tone { TONE_PLAIN, TONE_GOOD, TONE_WARN, TONE_BAD };

struct term {
    FILE *f;
    int tty;          /* a person reads it */
    int color;        /* ANSI styles */
    int width;        /* columns to wrap and cut to; 0 for no limit */
    int height;       /* rows; longer Markdown pages; 0 never pages */
    const char *home; /* shown as ~; NULL shows paths as given */
};

/* The width of an outcome word: created, committed, duplicate. */
#define TERM_WORD 9

/* f as it is: a terminal or not, its size, NO_COLOR and $HOME. */
void term_open(struct term *t, FILE *f);

/* A line about vade itself. A trailing newline in the message is dropped. */
void term_say(struct term *t, const char *fmt, ...) VADE_PRINTF(2, 3);

/* A line that answers the question. */
void term_line(struct term *t, const char *fmt, ...) VADE_PRINTF(2, 3);

/* An outcome: word, padded to width and coloured by tone, then the rest. */
void term_status(struct term *t, enum term_tone tone, int width, const char *word, const char *fmt,
                 ...) VADE_PRINTF(5, 6);

/* A line that belongs to the status above it, indented by indent columns. */
void term_detail(struct term *t, int indent, const char *fmt, ...) VADE_PRINTF(3, 4);

/* The command to run next and what it gives. Printed on a terminal only. */
void term_hint(struct term *t, const char *command, const char *what);

/* Markdown, ending in a newline. */
void term_markdown(struct term *t, const char *md);

/* Text exactly as given: a script, JSON, a file read back. */
void term_raw(struct term *t, const char *text);

/* A prompt with no newline after it, flushed. */
void term_ask(struct term *t, const char *prompt);

/* Ask for one of 1 to n and read the answer from in. Returns it from 0, or -1. */
int term_pick(struct term *t, FILE *in, size_t n);

/* Ask prompt and read a line from in. Returns its first letter, lowercased, when keys holds it. */
int term_key(struct term *t, FILE *in, const char *prompt, const char *keys);

/* Ask a yes-or-no question and read the answer from in. Returns 1 for y or yes. */
int term_confirm(struct term *t, FILE *in, const char *question);

/*
 * Ask prompt on the terminal in, read one line without echoing it, and append
 * the line to out. A signal that ends vade meanwhile turns echo back on first.
 * Returns 1, asking nothing, when in is not a terminal.
 */
int term_secret(struct term *t, FILE *in, const char *prompt, struct buf *out);

/*
 * Columns padded to their widest cell, two spaces apart. The last column is
 * never padded, and a terminal cuts it to fit. Titles split the rows into
 * sections that share one set of columns.
 */

#define TERM_COLS 6

struct term_table {
    size_t cols;
    int indent;         /* spaces before each row */
    int head;           /* the first row names the columns */
    unsigned right;     /* bit k right-aligns column k */
    int cap[TERM_COLS]; /* the widest column k pads to; 0 for no cap */
    struct strlist cells;
    size_t *titles; /* the rows that hold a title */
    size_t ntitles, captitles;
};

void term_table_init(struct term_table *tb, size_t cols);
void term_table_add(struct term_table *tb, const char *const *row);

/* A title over the rows after it: flush left, after a blank line unless it comes first. */
void term_table_title(struct term_table *tb, const char *title);

void term_table_print(struct term *t, const struct term_table *tb);
void term_table_free(struct term_table *tb);

#endif
