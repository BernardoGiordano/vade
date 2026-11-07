#ifndef VADE_WORTH_H
#define VADE_WORTH_H

#include "kb.h"
#include "logdb.h"

/*
 * What is worth knowing. The write queue, the session-end gate and the digest
 * all ask here, so one rule decides what vade spends a model on and what it
 * teaches:
 *
 *   everyday commands   never, as sig_everyday holds them
 *   local programs      never when run by path with no flags: ./build/app 3
 *   declined            out of the queue while no entry lists the signature
 *   what you run        compared at command and flag level, from your own
 *                       captures that did not fail
 *
 * New or unfamiliar ranks above merely frequent, and within a level the most
 * used and then the most recent come first. A signature whose drafts failed
 * sinks below everything else.
 */

/* Higher is worth more. */
enum worth_level {
    WORTH_KNOWN,     /* you ran this command with each of these flags */
    WORTH_NEW_FLAGS, /* you ran this command, but not with all of these flags */
    WORTH_NEW,       /* you never ran this command */
};

struct worth_item {
    char *fine;
    char *tool;
    char *example;
    long long count;
    long long last_ms;
    long long failed;
    enum worth_level level;
};

struct worth_list {
    struct worth_item *v;
    size_t n;
    size_t cap;
};

void worth_list_free(struct worth_list *l);

/* Why a level ranks where it does: new command, new flags, you run it. */
const char *worth_reason(enum worth_level level);

/* Add the signatures of l to out, best first. */
void worth_sigs(const struct worth_list *l, struct strlist *out);

/* Negative when a is worth more than b. */
int worth_compare(const struct worth_item *a, const struct worth_item *b);

/* The write queue, best first. What you already run stays in, last. */
int worth_queue(sqlite3 *db, const struct kbset *kbs, struct worth_list *out, struct buf *err);

/*
 * What one agent session left to write, best first, counting only its captures.
 * What you already run stays out, so an empty list means the session needs no
 * resume and no draft.
 */
int worth_session(sqlite3 *db, const struct kbset *kbs, const char *session, struct worth_list *out,
                  struct buf *err);

/*
 * What agents ran without failing since since_ms that you could learn from, best
 * first. What you already run stays out. A decline does not apply, because the
 * digest teaches only from an entry, and an entry overrides a decline.
 */
int worth_digest(sqlite3 *db, long long since_ms, struct worth_list *out, struct buf *err);

#endif
