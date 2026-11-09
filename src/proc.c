/* glibc's spawn.h declares POSIX_SPAWN_SETSID only for GNU source. */
#define _GNU_SOURCE

#include "proc.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

/*
 * Nothing here calls fork. On macOS a forked child inherits SQLite's os_log
 * handle but not the log buffer holding the handle's name, so sqlite3_open in
 * the child can fault. Under ASan, libSystem's fork handlers can also abort on
 * a lock the allocator holds across fork. posix_spawn runs no code in a copy of
 * this process, so neither can happen.
 */

extern char **environ;

/* How long a detached worker has to start reading before proc_detach gives up. */
#define DETACH_FEED_MS 2000

/* Set in the environment of a worker's second stage, and removed by it. */
#define WORKER_STAGE_ENV "VADE_WORKER_STAGE"

static void close_fd(int *fd)
{
    if (*fd >= 0)
        close(*fd);
    *fd = -1;
}

/* posix_spawn takes argv without const but does not change it. */
static char *const *spawn_argv(const char *const *argv)
{
    union {
        const char *const *in;
        char *const *out;
    } u = {argv};
    return u.out;
}

/* Start p on the pipes. Returns 0, or the errno from posix_spawnp. */
static int spawn_child(const struct proc *p, const int in[2], const int out[2], const int errp[2],
                       pid_t *pid)
{
    const int fds[] = {in[0], in[1], out[0], out[1], errp[0], errp[1]};
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, in[0], STDIN_FILENO);
    posix_spawn_file_actions_adddup2(&fa, out[1], STDOUT_FILENO);
    posix_spawn_file_actions_adddup2(&fa, errp[1], STDERR_FILENO);
    for (size_t k = 0; k < ARRAY_LEN(fds); k++) {
        if (fds[k] > STDERR_FILENO)
            posix_spawn_file_actions_addclose(&fa, fds[k]);
    }

    /* proc_run ignores SIGPIPE for itself; the child gets the default back. */
    sigset_t dfl;
    sigemptyset(&dfl);
    sigaddset(&dfl, SIGPIPE);
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    posix_spawnattr_setsigdefault(&attr, &dfl);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGDEF);

    int rc = posix_spawnp(pid, p->argv[0], &fa, &attr, spawn_argv(p->argv), environ);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&fa);
    return rc;
}

/* Read what is available on *fd into b, closing it at EOF. */
static int drain(int *fd, struct buf *b)
{
    char chunk[4096];
    ssize_t n = read(*fd, chunk, sizeof chunk);
    if (n > 0) {
        if (b->len + (size_t)n > PROC_MAX_OUTPUT)
            return -1;
        buf_put(b, chunk, (size_t)n);
    } else if (n == 0 || (errno != EINTR && errno != EAGAIN)) {
        close_fd(fd);
    }
    return 0;
}

static int pump(const struct proc *p, int *in, int *out, int *errp, struct buf *bout,
                struct buf *berr, struct buf *err)
{
    size_t sent = 0;
    long long deadline = p->timeout_s > 0 ? now_ms() + (long long)p->timeout_s * 1000 : 0;
    if (!p->input || p->inlen == 0)
        close_fd(in);
    while (*out >= 0 || *errp >= 0) {
        struct pollfd fds[3] = {{*out, POLLIN, 0}, {*errp, POLLIN, 0}, {*in, POLLOUT, 0}};
        int wait = -1;
        if (deadline) {
            long long left = deadline - now_ms();
            if (left <= 0) {
                buf_printf(err, "%s timed out after %d seconds", p->argv[0], p->timeout_s);
                return -1;
            }
            wait = left > 1000 ? 1000 : (int)left;
        }
        if (poll(fds, 3, wait) < 0) {
            if (errno == EINTR)
                continue;
            buf_printf(err, "poll: %s", strerror(errno));
            return -1;
        }
        if (fds[2].revents) {
            ssize_t n = write(*in, p->input + sent, p->inlen - sent);
            if (n > 0)
                sent += (size_t)n;
            if ((n < 0 && errno != EINTR && errno != EAGAIN) || sent == p->inlen)
                close_fd(in);
        }
        if ((fds[0].revents && drain(out, bout) != 0) ||
            (fds[1].revents && drain(errp, berr) != 0)) {
            buf_printf(err, "%s wrote more than %u bytes", p->argv[0], PROC_MAX_OUTPUT);
            return -1;
        }
    }
    return 0;
}

/* A caller that ignores SIGCHLD has its children reaped unseen, so restore the default while one
   runs; its exit status is the answer. */
static void child_waitable(struct sigaction *old)
{
    struct sigaction dfl;
    memset(&dfl, 0, sizeof dfl);
    dfl.sa_handler = SIG_DFL;
    sigaction(SIGCHLD, &dfl, old);
}

int proc_run(const struct proc *p, struct buf *out, struct buf *errout, int *status,
             struct buf *err)
{
    int in[2] = {-1, -1}, o[2] = {-1, -1}, e[2] = {-1, -1};
    *status = -1;
    if (pipe(in) != 0 || pipe(o) != 0 || pipe(e) != 0) {
        buf_printf(err, "pipe: %s", strerror(errno));
        close_fd(&in[0]);
        close_fd(&in[1]);
        close_fd(&o[0]);
        close_fd(&o[1]);
        return -1;
    }

    /* A child that exits without reading its input must not kill vade with SIGPIPE. */
    struct sigaction ign, old, old_chld;
    memset(&ign, 0, sizeof ign);
    ign.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &ign, &old);
    child_waitable(&old_chld);

    pid_t pid = -1;
    int spawned = spawn_child(p, in, o, e, &pid);
    close_fd(&in[0]);
    close_fd(&o[1]);
    close_fd(&e[1]);
    int rc = -1;
    if (spawned == EAGAIN || spawned == ENOMEM) {
        buf_printf(err, "cannot start %s: %s", p->argv[0], strerror(spawned));
    } else if (spawned != 0) {
        buf_printf(errout, "%s: %s\n", p->argv[0], strerror(spawned));
        *status = 127;
        rc = 0;
    } else {
        fcntl(in[1], F_SETFL, O_NONBLOCK);
        rc = pump(p, &in[1], &o[0], &e[0], out, errout, err);
        if (rc != 0)
            kill(pid, SIGKILL);
        int ws = 0;
        pid_t waited;
        while ((waited = waitpid(pid, &ws, 0)) < 0 && errno == EINTR)
            ;
        if (rc == 0 && waited < 0) {
            buf_printf(err, "wait for %s: %s", p->argv[0], strerror(errno));
            rc = -1;
        } else if (rc == 0) {
            *status = WIFEXITED(ws) ? WEXITSTATUS(ws) : 128 + WTERMSIG(ws);
        }
    }
    close_fd(&in[1]);
    close_fd(&o[0]);
    close_fd(&e[0]);
    sigaction(SIGPIPE, &old, NULL);
    sigaction(SIGCHLD, &old_chld, NULL);
    if (!out->ptr)
        buf_put(out, "", 0);
    if (!errout->ptr)
        buf_put(errout, "", 0);
    return rc;
}

/* The child of proc_attach, while it runs. */
static volatile sig_atomic_t attached_pid;

static void pass_on(int sig)
{
    if (attached_pid > 0)
        kill((pid_t)attached_pid, sig);
}

/* Send sig on to the attached child. A signal ignored on the way in stays ignored, as nohup asks.
 */
static void pass_on_install(int sig, struct sigaction *old)
{
    sigaction(sig, NULL, old);
    if (old->sa_handler == SIG_IGN)
        return;
    struct sigaction pass;
    memset(&pass, 0, sizeof pass);
    pass.sa_handler = pass_on;
    sigaction(sig, &pass, NULL);
}

/* proc_attach, and with input the child reads it from a pipe and writes to out_fd. */
static int attach(const char *const *argv, const char *input, int out_fd, int *status,
                  struct buf *err)
{
    struct sigaction ign, old_int, old_quit, old_pipe, old_term, old_hup, old_chld;
    posix_spawnattr_t attr;
    posix_spawn_file_actions_t fa;
    sigset_t dfl, passed, before;
    pid_t pid = -1, waited;
    int ws = 0, in[2] = {-1, -1};
    *status = -1;
    if (input && pipe(in) != 0) {
        buf_printf(err, "pipe: %s", strerror(errno));
        return -1;
    }

    /* The child owns the terminal, so ^C is the child's to handle; vade waits for it. A child
       that stops reading its input must not kill vade with SIGPIPE. */
    memset(&ign, 0, sizeof ign);
    ign.sa_handler = SIG_IGN;
    sigaction(SIGINT, &ign, &old_int);
    sigaction(SIGQUIT, &ign, &old_quit);
    sigaction(SIGPIPE, &ign, &old_pipe);
    sigemptyset(&dfl);
    sigaddset(&dfl, SIGINT);
    sigaddset(&dfl, SIGQUIT);
    sigaddset(&dfl, SIGPIPE);
    pass_on_install(SIGTERM, &old_term);
    pass_on_install(SIGHUP, &old_hup);
    child_waitable(&old_chld);

    posix_spawn_file_actions_init(&fa);
    if (input) {
        posix_spawn_file_actions_adddup2(&fa, in[0], STDIN_FILENO);
        posix_spawn_file_actions_adddup2(&fa, out_fd, STDOUT_FILENO);
        for (size_t k = 0; k < ARRAY_LEN(in); k++)
            if (in[k] > STDERR_FILENO)
                posix_spawn_file_actions_addclose(&fa, in[k]);
    }

    /* These wait until the child's pid is known, and the child starts with the old mask. */
    sigemptyset(&passed);
    sigaddset(&passed, SIGTERM);
    sigaddset(&passed, SIGHUP);
    sigprocmask(SIG_BLOCK, &passed, &before);
    posix_spawnattr_init(&attr);
    posix_spawnattr_setsigdefault(&attr, &dfl);
    posix_spawnattr_setsigmask(&attr, &before);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK);
    int rc = posix_spawnp(&pid, argv[0], &fa, &attr, spawn_argv(argv), environ);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&fa);
    if (rc == 0)
        attached_pid = pid;
    sigprocmask(SIG_SETMASK, &before, NULL);
    close_fd(&in[0]);
    if (rc != 0) {
        buf_printf(err, "cannot run %s: %s", argv[0], strerror(rc));
    } else {
        /* A child that quits early, as a pager does on q, leaves the rest unread. */
        if (input)
            write_all(in[1], input, strlen(input));
        close_fd(&in[1]);
        while ((waited = waitpid(pid, &ws, 0)) < 0 && errno == EINTR)
            ;
        if (waited < 0)
            buf_printf(err, "wait for %s: %s", argv[0], strerror(rc = errno));
        else
            *status = WIFEXITED(ws) ? WEXITSTATUS(ws) : 128 + WTERMSIG(ws);
    }
    close_fd(&in[1]);
    attached_pid = 0;
    sigaction(SIGINT, &old_int, NULL);
    sigaction(SIGQUIT, &old_quit, NULL);
    sigaction(SIGPIPE, &old_pipe, NULL);
    sigaction(SIGTERM, &old_term, NULL);
    sigaction(SIGHUP, &old_hup, NULL);
    sigaction(SIGCHLD, &old_chld, NULL);
    return rc == 0 ? 0 : -1;
}

int proc_attach(const char *const *argv, int *status, struct buf *err)
{
    return attach(argv, NULL, -1, status, err);
}

int proc_attach_input(const char *const *argv, const char *input, int out_fd, int *status,
                      struct buf *err)
{
    return attach(argv, input, out_fd, status, err);
}

/* The caller may wait for EOF on pipes it passed down, so drop every fd above stderr. */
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

static void detach_self(void)
{
    setsid();
    signal(SIGHUP, SIG_IGN);
    signal(SIGINT, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);
    close_inherited_fds();
}

int proc_exe_path(struct buf *out)
{
    char path[PATH_MAX];
#ifdef __APPLE__
    uint32_t size = sizeof path;
    if (_NSGetExecutablePath(path, &size) != 0)
        return -1;
    buf_puts(out, path);
#else
    ssize_t n = readlink("/proc/self/exe", path, sizeof path);
    if (n < 0 || (size_t)n == sizeof path)
        return -1;
    buf_put(out, path, (size_t)n);
#endif
    return 0;
}

/* Write to a pipe whose reader may still be starting up, until the deadline. */
static int feed(int fd, const void *data, size_t len, long long deadline, struct buf *err)
{
    const char *p = data;
    size_t sent = 0;
    while (sent < len) {
        long long left = deadline - now_ms();
        if (left <= 0) {
            buf_printf(err, "detached worker read no input for %d ms", DETACH_FEED_MS);
            return -1;
        }
        struct pollfd pfd = {fd, POLLOUT, 0};
        if (poll(&pfd, 1, (int)left) < 0) {
            if (errno == EINTR)
                continue;
            buf_printf(err, "poll: %s", strerror(errno));
            return -1;
        }
        ssize_t n = pfd.revents ? write(fd, p + sent, len - sent) : 0;
        if (n > 0) {
            sent += (size_t)n;
        } else if (n < 0 && errno != EINTR && errno != EAGAIN) {
            buf_printf(err, "write to detached worker: %s", strerror(errno));
            return -1;
        }
    }
    return 0;
}

int proc_detach(const char *const *argv, const char *input, size_t inlen, struct buf *err)
{
    struct buf exe = BUF_INIT;
    int p[2];
    if (proc_exe_path(&exe) != 0) {
        buf_puts(err, "cannot find the running executable");
        buf_free(&exe);
        return -1;
    }
    if (pipe(p) != 0) {
        buf_printf(err, "pipe: %s", strerror(errno));
        buf_free(&exe);
        return -1;
    }

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    if (p[0] != STDIN_FILENO) {
        posix_spawn_file_actions_adddup2(&fa, p[0], STDIN_FILENO);
        posix_spawn_file_actions_addclose(&fa, p[0]);
    }
    posix_spawn_file_actions_addclose(&fa, p[1]);
    posix_spawn_file_actions_addopen(&fa, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_adddup2(&fa, STDOUT_FILENO, STDERR_FILENO);

    /* Start in a new session, so a signal to the caller's group cannot reach the worker. */
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
#ifdef POSIX_SPAWN_SETSID
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID);
#endif

    pid_t pid = -1;
    int spawned = posix_spawn(&pid, exe.ptr, &fa, &attr, spawn_argv(argv), environ);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&fa);
    close(p[0]);
    buf_free(&exe);
    if (spawned != 0) {
        buf_printf(err, "cannot start a detached worker: %s", strerror(spawned));
        close(p[1]);
        return -1;
    }

    /* A worker that died must not take the caller with it through SIGPIPE. */
    struct sigaction ign, old;
    memset(&ign, 0, sizeof ign);
    ign.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &ign, &old);
    fcntl(p[1], F_SETFL, O_NONBLOCK);
    uint64_t header = inlen;
    long long deadline = now_ms() + DETACH_FEED_MS;
    int rc = feed(p[1], &header, sizeof header, deadline, err);
    if (rc == 0)
        rc = feed(p[1], input, inlen, deadline, err);
    close(p[1]);
    sigaction(SIGPIPE, &old, NULL);

    /* A caller that ignores SIGCHLD has no status to reap, so a failed waitpid is no error. */
    if (rc != 0)
        kill(pid, SIGKILL);
    int ws = 0;
    pid_t w;
    while ((w = waitpid(pid, &ws, 0)) < 0 && errno == EINTR)
        ;
    if (rc == 0 && w == pid && !(WIFEXITED(ws) && WEXITSTATUS(ws) == 0)) {
        buf_puts(err, "the detached worker did not start");
        rc = -1;
    }
    return rc;
}

int proc_worker_begin(char *const argv[], size_t max, struct buf *input, struct buf *err)
{
    /* First stage: start the second on this stdin and exit, which orphans the second. */
    if (!getenv(WORKER_STAGE_ENV)) {
        struct buf exe = BUF_INIT;
        pid_t pid;
        setenv(WORKER_STAGE_ENV, "1", 1);
        int failed =
            proc_exe_path(&exe) != 0 || posix_spawn(&pid, exe.ptr, NULL, NULL, argv, environ) != 0;
        buf_free(&exe);
        exit(failed ? 1 : 0);
    }
    unsetenv(WORKER_STAGE_ENV);
    detach_self();

    uint64_t want;
    if (fread(&want, sizeof want, 1, stdin) != 1) {
        buf_puts(err, "detached worker got no input");
        return -1;
    }
    if (want > max || read_all(stdin, max, input) != 0) {
        buf_printf(err, "detached worker input unreadable or over %zu bytes", max);
        return -1;
    }
    if (input->len != want) {
        buf_printf(err, "detached worker input cut short at %zu of %llu bytes", input->len,
                   (unsigned long long)want);
        return -1;
    }
    return 0;
}
