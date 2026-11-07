#include "shim.h"

#include "capture.h"
#include "proc.h"
#include "sig.h"
#include "util.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SHIM_MAX_SCRIPT (1u << 24)

const char *shim_script(int argc, char *const argv[])
{
    int has_c = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--") == 0 || strcmp(a, "-") == 0)
            return has_c && i + 1 < argc ? argv[i + 1] : NULL;
        if ((a[0] != '-' && a[0] != '+') || a[1] == '\0')
            return has_c ? a : NULL;
        if (a[0] == '-' && a[1] == '-') {
            if (strcmp(a, "--rcfile") == 0 || strcmp(a, "--init-file") == 0)
                i++;
            continue;
        }
        if (a[0] == '-' && strchr(a + 1, 'c'))
            has_c = 1;
        if (strpbrk(a + 1, "oO"))
            i++;
    }
    return NULL;
}

static int is_shim(const char *path)
{
    char resolved[PATH_MAX];
    const char *p = realpath(path, resolved) ? resolved : path;
    return strcmp(sig_basename(p), "vade-sh") == 0;
}

const char *shim_real_shell(void)
{
    const char *s = getenv("VADE_SHELL");
    if (s && s[0] == '/' && access(s, X_OK) == 0 && !is_shim(s))
        return s;
    if (access("/bin/bash", X_OK) == 0)
        return "/bin/bash";
    return "/bin/sh";
}

char **shim_argv(int argc, char *const argv[], const char *shell)
{
    size_t n = argc > 0 ? (size_t)argc : 1;
    char **out = xreallocarray(NULL, n + 1, sizeof *out);
    if (argc > 0 && argv[0][0] == '-') {
        struct buf b = BUF_INIT;
        buf_printf(&b, "-%s", sig_basename(shell));
        out[0] = buf_detach(&b);
    } else {
        out[0] = xstrdup(shell);
    }
    for (size_t i = 1; i < n; i++)
        out[i] = xstrdup(argv[i]);
    out[n] = NULL;
    return out;
}

int shim_capture(const char *script)
{
    struct capture c;
    struct buf err = BUF_INIT;
    sqlite3 *db = NULL;
    char cwd[PATH_MAX];
    const char *agent = getenv("VADE_AGENT"), *session = getenv("VADE_SESSION");
    int stored = 0;

    memset(&c, 0, sizeof c);
    c.command = xstrdup(script);
    c.cwd = getcwd(cwd, sizeof cwd) ? xstrdup(cwd) : NULL;
    c.agent = xstrdup(agent && *agent ? agent : "shim");
    c.session_id = session && *session ? xstrdup(session) : NULL;
    c.ts_ms = now_ms();

    int rc = capture_open(&db, &err);
    if (rc == 0)
        rc = capture_store(db, &c, &stored, &err);
    if (rc != 0)
        log_error("vade-sh", buf_str(&err));
    sqlite3_close(db);
    capture_free(&c);
    buf_free(&err);
    return rc;
}

void shim_capture_async(const char *script)
{
    const char *const argv[] = {"vade-sh", SHIM_WORKER_ARG, NULL};
    struct buf err = BUF_INIT;
    if (proc_detach(argv, script, strlen(script), &err) != 0)
        log_error("vade-sh", buf_str(&err));
    buf_free(&err);
}

int shim_worker(char *const argv[])
{
    struct buf script = BUF_INIT, err = BUF_INIT;
    int rc = proc_worker_begin(argv, SHIM_MAX_SCRIPT, &script, &err);
    if (rc == 0)
        rc = shim_capture(script.ptr);
    else
        log_error("vade-sh", buf_str(&err));
    buf_free(&script);
    buf_free(&err);
    return rc == 0 ? 0 : 1;
}
