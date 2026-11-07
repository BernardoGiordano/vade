#ifndef VADE_SYNC_H
#define VADE_SYNC_H

#include "author.h"

/*
 * vade sync: commit what changed in the global knowledge base, rebase it onto
 * the remote and push. Only the global base syncs; a project base travels with
 * its project's repository.
 *
 * Nothing leaves this machine until every outgoing commit passes the same
 * secret rules that entries pass. The write lock is held only while the work
 * tree changes, never during network calls.
 */

#define SYNC_NET_TIMEOUT 300

struct sync_result {
    struct author_sweep sweep;
    char *remote;      /* NULL when none is configured */
    char *branch;      /* the remote branch */
    long long pulled;  /* commits the remote had */
    long long pushed;  /* commits it received */
    int index_rebuilt; /* the pull changed the index, and vade committed the new one */
};

void sync_result_free(struct sync_result *r);

/* What it did so far stays in r on failure. Entries the index skipped are described in warn. */
int sync_run(struct author *a, struct sync_result *r, struct buf *warn, struct buf *err);

/*
 * Files whose added lines in git log -p output look secret, by the rules for
 * one line of prose. Returns how many.
 */
int sync_scan_diff(const char *diff, struct strlist *files);

/*
 * Commits whose messages look secret, read from git log output in the format
 * SYNC_MESSAGE_FORMAT. Each adds "the message of <hash>" to where. Returns how
 * many it added.
 */
#define SYNC_MESSAGE_FORMAT "--format=%x1e%h%n%B"
int sync_scan_messages(const char *log, struct strlist *where);

#endif
