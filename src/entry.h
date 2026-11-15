#ifndef VADE_ENTRY_H
#define VADE_ENTRY_H

#include "util.h"

/*
 * One knowledge-base entry: YAML-style frontmatter, then four Markdown
 * sections.
 *
 *   ---
 *   id: git/merge-branch
 *   tools: [git]
 *   aliases: [merge two branches, combine branches]
 *   signatures: [git:merge, git:merge:--no-ff]
 *   verified: 2026-11-06
 *   scope: global
 *   tags: [git]
 *   ---
 *   ## Goal / ## Commands / ## Why these flags / ## Gotchas
 *
 * See also and Variations are optional extra sections. Frontmatter lines
 * vade does not know are kept as they are.
 *
 * vade stores an entry as plain Markdown, so any Markdown tool reads it as
 * vade does. Commands sit in an sh fence. Each variation has a ### title
 * with its commands in an sh fence right under it. See also lists entries as
 * relative links, and tags holds every tool. Reads also accept bare command
 * lines, a variation headed by its command, and See also items that name an
 * entry by bare id or [[wikilink]].
 */

#define ENTRY_MAX_SIZE (1u << 18)

struct entry {
    char *id;
    struct strlist tools; /* the first is primary and names the directory */
    struct strlist aliases;
    struct strlist signatures;
    struct strlist tags; /* the tools as tags, then any a person added */
    char *verified;      /* YYYY-MM-DD */
    char *scope;         /* "global" or a project name */
    char *extends;       /* in a draft, the id of the entry it varies */
    char *front;         /* frontmatter lines between the --- delimiters */
    char *body;
};

/* Split text into frontmatter and body and read the known keys. */
int entry_parse(const char *text, struct entry *e, struct buf *err);
void entry_free(struct entry *e);

/* The frontmatter rules every indexed entry meets. */
int entry_check(const struct entry *e, struct buf *err);

/*
 * The body rules for entries vade writes or accepts: the four sections, each
 * non-empty, Gotchas a bullet list that names at least one gotcha, and See
 * also a list of entries.
 */
int entry_check_body(const char *body, struct buf *err);

/* The ids See also links to, in order. */
void entry_see_also(const char *body, struct strlist *ids);

/* Whether a section says no more than None, Nothing or N/A, as a list item or not. */
int entry_says_none(const char *section);

/* Set a frontmatter key, replacing its line or adding one. A NULL value drops the key. */
void entry_set(struct entry *e, const char *key, const char *value);
void entry_set_list(struct entry *e, const char *key, const struct strlist *items);

/* The whole entry as file text. */
void entry_text(const struct entry *e, struct buf *out);

/* Text of the section with this heading, trimmed, or NULL. */
char *entry_section(const char *body, const char *name);

/*
 * Append text as the last item of the Variations section, creating it when
 * missing. Returns 1, changing nothing, when a variation already has the
 * ### heading text opens with.
 */
int entry_add_variation(struct entry *e, const char *text);

/*
 * Split a stream of entries written back to back, as an agent replies. Each
 * starts at a --- line; inside a body, a --- line followed by a "key:" line
 * starts the next. Text before the first entry is dropped, and so is a
 * closing ``` left by a fence wrapped around the stream.
 */
void entry_split(const char *text, struct strlist *out);

/* Cut a trailing ``` line that closes no fence opened in text. */
void entry_drop_stray_fence(char *text);

/* Redact secret-looking words in text. Returns how many were replaced. */
int entry_scrub(const char *text, struct buf *out);

/* Copy text to out with each of values replaced by REDACTED, then scrubbed. Returns 1 when out
 * differs from text. */
int entry_redact(const char *text, const struct strlist *values, struct buf *out);

/* The first count sentences of text. Dots inside backticks and in e.g. end no sentence. */
char *entry_sentences(const char *text, int count);

/* What an entry's Why these flags section says about one flag. */
struct flag_note {
    char *flag;
    char *why; /* at most two sentences on one line, from the one that names the flag */
};

void flag_note_free(struct flag_note *note);

/*
 * Find the flag that carries the meaning: the first flag the section names
 * that fine lists, else the section's first flag. The --graph in `git log
 * --graph` counts only when fine lists it. Returns 1 when no flag qualifies.
 */
int entry_flag_note(const char *body, const char *fine, struct flag_note *note);

/*
 * What Why these flags says about each flag of fine: every sentence that names
 * one, once, in the order the section gives them.
 */
void entry_flag_notes(const char *body, const char *fine, struct strlist *out);

/*
 * The body in the stored form. A variation headed by its command takes the
 * first sentence of its text as its title, so a card reads it as before.
 */
void entry_body_stored(const char *body, struct buf *out);

/*
 * Bring e to the stored form, with tags mirroring tools. The body is scrubbed
 * again, since a command moved out of a heading is judged as code. Returns how
 * many words that replaced.
 */
int entry_normalize(struct entry *e);

/*
 * Each variation's commands and the text under it, on one line without list
 * markers. A ### heading names the command, without a backtick span that wraps
 * it, unless a code fence right under it holds the commands. Then the heading
 * is a title, and it opens the text as a sentence.
 */
void entry_variations(const char *body, struct strlist *commands, struct strlist *texts);

/* The first line of the Commands section that uses flag, else its first line, or NULL. */
char *entry_command(const char *body, const char *flag);

/*
 * Every command the entry shows: each command line of Commands, with lines
 * that end in a backslash joined, then each variation's command.
 */
void entry_commands(const char *body, struct strlist *out);

/* tool/slug, with a lowercase hyphenated slug. */
int entry_valid_id(const char *id);
int entry_valid_tool(const char *tool);
int entry_valid_sig(const char *sig);

/* Coarse signature of a fine one: "git:merge:--no-ff" -> "git:merge". */
char *entry_sig_coarse(const char *sig);

/* Lowercase hyphenated slug of text, at most 48 bytes; "entry" when text has no letters. */
char *entry_slug(const char *text);

#endif
