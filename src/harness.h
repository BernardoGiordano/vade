#ifndef VADE_HARNESS_H
#define VADE_HARNESS_H

#include "capture.h"

/*
 * The harness table. Each row holds what varies between the agents vade hooks
 * into, and one mapping turns a row and a payload into a capture or a session
 * end. vade hook, its worker, its usage, its completion, vade doctor and bare
 * vade all read the table, and src/install.c takes from it how to set a row up,
 * so a new harness is one row and any text it installs.
 */

/* How a row learns the exit code of a command it captures. */
enum harness_exit {
    HARNESS_EXIT_NONE,       /* the payload does not say */
    HARNESS_EXIT_EVENT_TEXT, /* the after event means 0; the failed event's text gives the code */
    HARNESS_EXIT_FLAG_TEXT,  /* a false flag means 0; when true, the text's last line gives it */
    HARNESS_EXIT_FIELD,      /* a field holds the code; anything but a code there means unknown */
};

/* How a row holds vade's hooks. */
enum harness_install {
    HARNESS_MERGE_JSON, /* beside other hooks, in a JSON file it shares */
    HARNESS_OWN_FILE,   /* a plugin that vade writes, alone in its file */
};

#define HARNESS_NO_EXIT       3
#define HARNESS_PROJECT_FILES 2

/* A source is a JSON path into the payload. An event the harness lacks is NULL. */
struct harness {
    const char *name;  /* the word after vade hook */
    const char *label; /* how a person knows it */
    const char *agent; /* the agent column of the log */

    const char *event;  /* source of the event name */
    const char *after;  /* the event after a command */
    const char *failed; /* the event after a failed command */
    const char *end;    /* the event at session end */

    const char *tool;       /* source of the tool name */
    const char *shell_tool; /* the tool that runs commands */

    const char *command; /* sources of the capture's fields */
    const char *cwd;
    const char *session;

    enum harness_exit exit_rule;
    const char *exit_flag;                /* source of the flag that says the command failed */
    const char *exit_from;                /* source of the text or field that gives the code */
    const char *exit_prefix;              /* what comes before the code in that text */
    const char *no_exit[HARNESS_NO_EXIT]; /* sources that, when true, rule out a code */

    int resumes; /* vade can resume a session headless when it ends */

    const char *home_env;                             /* the variable that moves its home */
    const char *home;                                 /* its home under $HOME otherwise */
    const char *xdg_name;                             /* its home under a set $XDG_CONFIG_HOME */
    const char *hooks_file;                           /* the file in its home that holds hooks */
    const char *project_files[HARNESS_PROJECT_FILES]; /* such files under a project */
    const char *disable_key; /* the setting in that file that turns every hook off */

    const char *trust; /* where a person trusts a hook it otherwise skips; NULL for no such step */

    enum harness_install install;
    const char *plugin; /* HARNESS_OWN_FILE: the text of that file */

    /* It reads over MCP when binary is set, and through a skill otherwise. */
    const char *binary;     /* the program whose mcp commands register vade's server */
    const char *mcp_scope;  /* the scope it registers at; NULL for its default */
    int binary_in_config;   /* config.toml's claude setting replaces binary */
    int mcp_replaces;       /* its mcp add replaces a server, and it has no mcp remove */
    const char *skill_file; /* the file in its home that holds the skill */
    const char *skill;      /* the text of that file */
};

/* The kth row of the table, or NULL past the last. */
const struct harness *harness_at(size_t k);

/* The row called name, or NULL. */
const struct harness *harness_named(const char *name);

/* The directory that holds h's files. Returns -1 when neither its variable nor HOME is set. */
int harness_home(const struct harness *h, struct buf *out);

enum harness_kind {
    HARNESS_IGNORE, /* an event or tool vade has no use for */
    HARNESS_CAPTURE,
    HARNESS_SESSION_END,
};

struct harness_action {
    enum harness_kind kind;
    struct capture capture; /* HARNESS_CAPTURE */
    char *session_id;       /* HARNESS_SESSION_END */
    char *cwd;              /* HARNESS_SESSION_END; NULL when the payload has none */
};

void harness_action_free(struct harness_action *a);

/*
 * Map a payload through row h. The after and failed events on the shell tool
 * become captures, and the end event becomes session-end authoring. db only
 * provides SQLite's JSON functions.
 */
int harness_map(sqlite3 *db, const struct harness *h, const char *payload, struct harness_action *a,
                struct buf *err);

/* The exit code from text whose first line reads prefix and then the code. */
int harness_exit_text(const char *text, const char *prefix, int *code);

/* A session id vade accepts: letters, digits, '.', '_' and '-', not starting with '-'. */
int harness_valid_session(const char *id);

#endif
