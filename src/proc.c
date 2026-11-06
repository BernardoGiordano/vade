#include "proc.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static void close_fd(int *fd)
{
    if (*fd >= 0)
        close(*fd);
    *fd = -1;
}

static _Noreturn void child(const struct proc *p, int in[2], int out[2], int errp[2])
{
    dup2(in[0], STDIN_FILENO);
    dup2(out[1], STDOUT_FILENO);
    dup2(errp[1], STDERR_FILENO);
    close(in[0]);
    close(in[1]);
    close(out[0]);
    close(out[1]);
    close(errp[0]);
    close(errp[1]);
    signal(SIGPIPE, SIG_DFL);

    size_t n = 0;
    while (p->argv[n])
        n++;
    if (n == 0)
        _exit(127);
    char **argv = xreallocarray(NULL, n + 1, sizeof *argv);
    for (size_t k = 0; k < n; k++)
        argv[k] = xstrdup(p->argv[k]);
    argv[n] = NULL;
    execvp(argv[0], argv);
    dprintf(STDERR_FILENO, "%s: %s\n", p->argv[0], strerror(errno));
    _exit(127);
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
    struct sigaction ign, old;
    memset(&ign, 0, sizeof ign);
    ign.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &ign, &old);

    pid_t pid = fork();
    if (pid == 0)
        child(p, in, o, e);
    close_fd(&in[0]);
    close_fd(&o[1]);
    close_fd(&e[1]);
    int rc = -1;
    if (pid < 0) {
        buf_printf(err, "fork: %s", strerror(errno));
    } else {
        fcntl(in[1], F_SETFL, O_NONBLOCK);
        rc = pump(p, &in[1], &o[0], &e[0], out, errout, err);
        if (rc != 0)
            kill(pid, SIGKILL);
        int ws;
        while (waitpid(pid, &ws, 0) < 0 && errno == EINTR)
            ;
        if (rc == 0)
            *status = WIFEXITED(ws) ? WEXITSTATUS(ws) : 128 + WTERMSIG(ws);
    }
    close_fd(&in[1]);
    close_fd(&o[0]);
    close_fd(&e[0]);
    sigaction(SIGPIPE, &old, NULL);
    if (!out->ptr)
        buf_put(out, "", 0);
    if (!errout->ptr)
        buf_put(errout, "", 0);
    return rc;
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

int proc_detach(void)
{
    /* Buffered output must not be written twice, once by each process. */
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0) {
        /* The grandchild is reparented to init, so nobody has to reap it. */
        pid_t g = fork();
        if (g == 0) {
            detach_self();
            return 0;
        }
        _exit(g < 0 ? 1 : 0);
    }
    int ws = 0;
    pid_t w;
    while ((w = waitpid(pid, &ws, 0)) < 0 && errno == EINTR)
        ;
    return w == pid && WIFEXITED(ws) && WEXITSTATUS(ws) == 0 ? 1 : -1;
}
