#ifndef VADE_CARD_H
#define VADE_CARD_H

#include "entry.h"

/*
 * What a reader sees of an entry, as Markdown, for the CLI and MCP alike:
 *
 *   CARD_QUERY   the gotchas, then under ## Commands the goal, the commands
 *                that fit the query and what their flags do
 *   CARD_FLAGS   the commands that fit and what their flags do, for vade why
 *   CARD_FULL    every section, without the frontmatter
 *
 * Each one opens with the entry's id and closes with a note saying where the
 * entry belongs and when it was last verified. Gotchas that say only None are
 * left out, and so is the ## Commands heading they would stand over.
 *
 * fine is the signature the reader asked about, or NULL. When a variation fits
 * it better than any line of Commands, the variation stands in for the goal
 * and the commands.
 */

enum card_kind { CARD_QUERY, CARD_FLAGS, CARD_FULL };

void card_render(const struct entry *e, enum card_kind kind, const char *fine, struct buf *out);

#endif
