#ifndef VADE_INSTALL_H
#define VADE_INSTALL_H

#include "term.h"

#include <sqlite3.h>

/*
 * What vade puts in other programs' configuration: a harness's hooks, the way
 * it reads the knowledge base, and the snippet for a shell. vade setup plans and
 * writes through this module and vade doctor reads through it, so the two agree
 * on what a file holds.
 *
 * A row of harness.h picks how it holds its hooks and how it reads:
 *
 *   HARNESS_MERGE_JSON  vade's hooks join a JSON file the harness shares with others
 *   HARNESS_OWN_FILE    vade writes a plugin into a file of its own
 *   binary              the harness's own command registers vade's MCP server
 *   skill               vade writes a skill that tells the harness to call vade
 *   mcp_file            vade's MCP server joins a JSON file the agent shares with others
 *
 * A reader row has no hooks, so setup only merges its MCP server.
 */

struct harness;

/* The events vade hooks. */
enum install_event { INSTALL_AFTER, INSTALL_FAILED, INSTALL_END, INSTALL_EVENTS };

/* What row h calls one of those events, or NULL when it has no such event. */
const char *install_event_name(const struct harness *h, enum install_event ev);

/* Reading a harness's hooks ------------------------------------------------ */

enum install_runs {
    INSTALL_RUNS_THIS,
    INSTALL_RUNS_OTHER,
    INSTALL_RUNS_MISSING,
    INSTALL_RUNS_UNKNOWN,
};

/* A hook on one of a row's events whose command reads "<program> hook <harness> ...". */
struct install_hook {
    enum install_event event;
    int on_shell; /* it fires for the shell tool; always set for the end event */
    char *at;     /* JSON path of the hook object */
    char *command;
    char *matcher;     /* as written, or its JSON type when it is not a string */
    char *program;     /* as written */
    char *resolved;    /* its absolute path; as written when it expands */
    size_t start, end; /* the program's bytes in command */
    enum install_runs runs;
};

struct install_hooks {
    struct install_hook *v;
    size_t n, cap;
    size_t others; /* hooks that do not run vade; 1 for a file of its own that vade did not write */
    int disabled;  /* the file sets the row's off switch */
    int stale;     /* a file of its own holds other text than vade writes */
};

/*
 * The vade hooks in text, one hooks file of row h, compared with this vade at
 * path vade. Returns 0; 1 when the text is not JSON, so the harness ignores all of
 * it; 2 when its shape keeps the harness from reading its hooks; or -1 when SQLite
 * fails. why says how, and past a nonzero return there is nothing to free.
 */
int install_read(sqlite3 *db, const struct harness *h, const char *text, const char *vade,
                 struct install_hooks *hs, struct buf *why);
void install_hooks_free(struct install_hooks *hs);

/* Reading a merged MCP server ---------------------------------------------- */

/* Whether row h reads through vade's entry, which setup merges into its MCP file. */
int install_merges_mcp(const struct harness *h);

/* The path of h's MCP file. Returns -1 with err set when its home is unknown. */
int install_mcp_path(const struct harness *h, struct buf *out, struct buf *err);

/* vade's entry in an MCP file. */
struct install_server {
    int found;     /* the file holds an entry at the row's path */
    int serves;    /* its args start with mcp */
    char *program; /* its command as written; NULL when it names none */
    char *resolved;
    enum install_runs runs;
};

/*
 * vade's entry in text, the MCP file of row h, compared with this vade at path
 * vade. Returns 0; 1 when the text is not JSON; 2 when its shape keeps the agent
 * from reading its servers; or -1 when SQLite fails. why says how.
 */
int install_server_read(sqlite3 *db, const struct harness *h, const char *text, const char *vade,
                        struct install_server *s, struct buf *why);
void install_server_free(struct install_server *s);

/* Setting a harness up ----------------------------------------------------- */

/* What setup does to the vade hook on one event, to a skill, or to a merged MCP server. */
enum install_step { INSTALL_NONE, INSTALL_KEEP, INSTALL_ADD, INSTALL_UPDATE };

struct install_plan {
    const struct harness *h;
    char *vade;
    enum install_step step[INSTALL_EVENTS];
    char *runs[INSTALL_EVENTS]; /* the program a kept hook runs, or an updated one ran */
    size_t others;              /* hooks that are not vade's, left as they are */
    char *text;                 /* the hooks file as setup leaves it; NULL when nothing changes */

    char *path; /* the hooks file */
    char *old;  /* what it holds now; NULL when there is none */

    enum install_step skill_step;
    char *skill_path; /* where the skill goes; NULL for a harness that reads over MCP */
    char *skill_text; /* the skill; NULL when nothing changes */

    char *binary;       /* the program that registers the server; NULL for a skill */
    char *remove, *add; /* the commands it runs, as a person would type them; remove may be NULL */
    char *note;         /* a warning that does not stop setup */

    enum install_step mcp_step;
    struct install_server server; /* vade's entry as setup found it */
    char *mcp_path;               /* the MCP file setup merges into; NULL for other read paths */
    char *mcp_old;                /* what it holds now; NULL when there is none */
    char *mcp_text;               /* the file as setup leaves it; NULL when nothing changes */
};

/*
 * Plan hooks only, from current, the text of h's hooks file or NULL when there is
 * none. A merge keeps a hook on an event that runs the vade at path vade, or a
 * program only a shell can resolve. A hook that runs another program is pointed
 * at this vade, an event with neither gets a new group, and all else stays. Returns
 * -1 with err set when current is a file setup must not touch.
 */
int install_plan_hooks(sqlite3 *db, const struct harness *h, const char *current, const char *vade,
                       struct install_plan *plan, struct buf *err);

/* Plan all of setup for h, from its files and config. A reader's plan has only its MCP
   server. Returns -1 with err set. */
int install_plan_open(const struct harness *h, const char *vade, struct install_plan *plan,
                      struct buf *err);
void install_plan_free(struct install_plan *plan);

/* Say what the plan will do. */
void install_plan_show(const struct install_plan *plan, struct term *out, struct term *err);

/* The question to ask before acting on the plan. Leaves out empty when it changes nothing. */
void install_plan_ask(const struct install_plan *plan, struct buf *out);

/* Write the hooks file when the plan changes it. */
int install_write(const struct install_plan *plan, struct term *out, struct term *err);

/* Set up the harness's read path: run its MCP commands, write its skill, or merge its server. */
int install_register(const struct install_plan *plan, struct term *out, struct term *err);

enum install_mcp_status { INSTALL_MCP_REGISTERED, INSTALL_MCP_MISSING };

/*
 * Whether vade's MCP server is already registered with h, read from h's own
 * mcp_file under harness_mcp_home. db only provides SQLite's JSON functions.
 * Returns -1 with err set when that file cannot be read, or cannot be parsed
 * as the JSON or TOML it is expected to hold.
 */
int install_mcp_status(sqlite3 *db, const struct harness *h, enum install_mcp_status *status,
                       struct buf *err);

/* How to set h up by hand, for the vade at path vade. NULL for an MCP client with no row. */
int install_steps(const struct harness *h, const char *vade, struct buf *out, struct buf *err);

/*
 * What setup merges, alone, as an object to save to a file: the hooks, or a reader's
 * MCP server. NULL for the server under mcpServers. Returns -1 for a row with no JSON.
 */
int install_json(const struct harness *h, const char *vade, struct buf *out, struct buf *err);

/* Text a row points at. @VADE@ stands for vade's path. */
extern const char install_pi_extension[];
extern const char install_pi_skill[];
extern const char install_opencode_plugin[];

/* Shells ------------------------------------------------------------------- */

/* The snippet for eval "$(vade shell-init <shell>)". Returns -1 for a shell vade does not know. */
int install_shell_init(const char *shell, const char *vade, struct buf *out);

/* The line for that snippet that prints the digest in the first interactive shell of the week. */
void install_shell_digest(const char *vade, struct buf *out);

#endif
