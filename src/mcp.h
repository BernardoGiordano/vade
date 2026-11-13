#ifndef VADE_MCP_H
#define VADE_MCP_H

#include "util.h"

#include <sqlite3.h>
#include <stdio.h>

/*
 * vade mcp: a Model Context Protocol server on stdio, read-only toward every
 * knowledge base. Each input line is one JSON-RPC message; each reply is one
 * output line. It speaks the stateless 2026-07-28 revision, where every
 * request names its version in _meta, and the earlier revisions that open
 * with initialize.
 *
 *   vade_lookup(query)  the entry for a command, signature, id or phrase
 *   vade_list(tool)     the entries that involve a tool, or all of them
 *
 * A vade_lookup that renders an entry's card counts a lookup of it in log.db,
 * the disposable state the CLI's own reads already write to. That count stays
 * apart from what the person opened, which schedules vade quiz.
 */

#define MCP_MAX_MESSAGE (1u << 20)
#define MCP_VERSION     "2026-07-28"
#define MCP_LEGACY      "2025-11-25"

struct mcp {
    sqlite3 *db;         /* in memory; provides the JSON functions */
    char *versions;      /* the supported versions as a JSON array */
    const char *project; /* where to look for a project knowledge base; may be NULL */
};

int mcp_open(struct mcp *m, const char *project, struct buf *err);
void mcp_close(struct mcp *m);

/* Answer one message. reply stays empty when the message needs no answer. */
void mcp_handle(struct mcp *m, const char *msg, struct buf *reply);

/* Serve until in reaches end of file. Returns 0, or -1 when reading or writing fails. */
int mcp_serve(struct mcp *m, FILE *in, FILE *out);

#endif
