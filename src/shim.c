#include "shim.h"

#include "capture.h"
#include "sig.h"
#include "util.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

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

/* The agent may wait for EOF on pipes it passed down, so drop every fd above stderr. */
static void close_inherited_fds(void)
{
    int fds[1024];
    size_t n = 0;
    DIR *d = opendir("/dev/fd");
    if (d) {
        int self = dirfd(d);
        struct dirent *e;
        while ((e = readdir(d)) != NULL && n < ARRAY_LEN(fds)) {
            long fd = strtol(e->d_name, NULL, 10);
            if (fd > 2 && fd != self && fd < INT_MAX)
                fds[n++] = (int)fd;
        }
        closedir(d);
        for (size_t k = 0; k < n; k++)
            close(fds[k]);
        if (n < ARRAY_LEN(fds))
            return;
    }
    long max = sysconf(_SC_OPEN_MAX);
    if (max < 0 || max > 65536)
        max = 65536;
    for (int fd = 3; fd < max; fd++)
        close(fd);
}

static void detach(void)
{
    setsid();
    signal(SIGHUP, SIG_IGN);
    signal(SIGINT, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);
    int fd = open("/dev/null", O_RDWR);
    if (fd >= 0) {
        dup2(fd, STDIN_FILENO);
        dup2(fd, STDOUT_FILENO);
        dup2(fd, STDERR_FILENO);
        if (fd > STDERR_FILENO)
            close(fd);
    }
    close_inherited_fds();
}

static void log_error(const char *msg)
{
    struct buf path = BUF_INIT, line = BUF_INIT;
    if (vade_home(&path) == 0) {
        buf_puts(&path, "/errors.log");
        int fd = open(path.ptr, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
        if (fd >= 0) {
            buf_printf(&line, "%lld vade-sh: %s\n", now_ms(), msg);
            ssize_t w = write(fd, line.ptr, line.len);
            (void)w;
            close(fd);
        }
    }
    buf_free(&path);
    buf_free(&line);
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
        log_error(buf_str(&err));
    sqlite3_close(db);
    capture_free(&c);
    buf_free(&err);
    return rc;
}

void shim_capture_async(const char *script)
{
    pid_t pid = fork();
    if (pid < 0)
        return;
    if (pid == 0) {
        /* The grandchild is reparented to init, so nobody has to reap it. */
        if (fork() == 0) {
            detach();
            exit(shim_capture(script) == 0 ? 0 : 1);
        }
        _exit(0);
    }
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
        ;
}
