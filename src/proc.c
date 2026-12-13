#include "proc.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "util.h"

void run_result_free(run_result *r)
{
    free(r->out);
    free(r->err);
    r->out = r->err = NULL;
}

static void set_cloexec(int fd)
{
    fcntl(fd, F_SETFD, FD_CLOEXEC);
}

// forks and execs, stdin always comes from /dev/null so adb can't eat the keyboard
static pid_t spawn_proc(char *const argv[], int out_fd, int err_fd, int *err)
{
    int px[2];
    if (pipe(px) < 0) {
        *err = errno;
        return -1;
    }
    set_cloexec(px[0]);
    set_cloexec(px[1]);

    pid_t pid = fork();
    if (pid < 0) {
        *err = errno;
        close(px[0]);
        close(px[1]);
        return -1;
    }
    if (pid == 0) {
        int nul = open("/dev/null", O_RDWR);
        dup2(nul, 0);
        dup2(out_fd >= 0 ? out_fd : nul, 1);
        dup2(err_fd >= 0 ? err_fd : nul, 2);
        execvp(argv[0], argv);
        int e = errno;
        ssize_t w = write(px[1], &e, sizeof e);
        (void)w;
        _exit(127);
    }

    close(px[1]);
    int e = 0;
    ssize_t n;
    do {
        n = read(px[0], &e, sizeof e);
    } while (n < 0 && errno == EINTR);
    close(px[0]);
    if (n == (ssize_t)sizeof e) {
        waitpid(pid, NULL, 0);
        *err = e;
        return -1;
    }
    return pid;
}

static void drain_fd(struct pollfd *pf, sbuf *sb, bool *got)
{
    char buf[4096];
    ssize_t n = read(pf->fd, buf, sizeof buf - 1);
    if (n > 0) {
        buf[n] = 0;
        sb_put(sb, buf);
        *got = true;
    } else if (n == 0 || (errno != EINTR && errno != EAGAIN)) {
        close(pf->fd);
        pf->fd = -1;
    }
}

run_result proc_run(char *const argv[], double timeout)
{
    run_result r = {0, NULL, NULL};
    int po[2], pe[2];
    if (pipe(po) < 0) {
        r.code = -1;
        r.out = xstrdup("");
        r.err = xstrdup("pipe failed");
        return r;
    }
    if (pipe(pe) < 0) {
        close(po[0]);
        close(po[1]);
        r.code = -1;
        r.out = xstrdup("");
        r.err = xstrdup("pipe failed");
        return r;
    }
    set_cloexec(po[0]);
    set_cloexec(po[1]);
    set_cloexec(pe[0]);
    set_cloexec(pe[1]);

    int spawn_err = 0;
    pid_t pid = spawn_proc(argv, po[1], pe[1], &spawn_err);
    close(po[1]);
    close(pe[1]);
    if (pid < 0) {
        close(po[0]);
        close(pe[0]);
        r.code = -1;
        r.out = xstrdup("");
        r.err = spawn_err == ENOENT ? xfmt("%s not found", argv[0]) : xfmt("%s failed to start", argv[0]);
        return r;
    }

    sbuf so, se;
    sb_init(&so);
    sb_init(&se);
    struct pollfd pf[2] = {{po[0], POLLIN, 0}, {pe[0], POLLIN, 0}};
    double deadline = now_mono() + timeout;
    bool exited = false, timed_out = false;
    int status = 0;

    for (;;) {
        if (pf[0].fd < 0 && pf[1].fd < 0)
            break;
        double left = deadline - now_mono();
        if (left <= 0 && !exited) {
            timed_out = true;
            break;
        }
        int ms = exited ? 0 : (int)(fmin(left, 0.1) * 1000.0) + 1;
        int n = poll(pf, 2, ms);
        bool got = false;
        if (n > 0) {
            if (pf[0].fd >= 0 && pf[0].revents)
                drain_fd(&pf[0], &so, &got);
            if (pf[1].fd >= 0 && pf[1].revents)
                drain_fd(&pf[1], &se, &got);
        }
        if (exited && !got)
            break;
        if (!exited && waitpid(pid, &status, WNOHANG) == pid)
            exited = true;
    }

    if (pf[0].fd >= 0)
        close(pf[0].fd);
    if (pf[1].fd >= 0)
        close(pf[1].fd);

    if (!exited && !timed_out) {
        // pipes closed but the child is still around, give it the rest of the budget
        while (now_mono() < deadline) {
            if (waitpid(pid, &status, WNOHANG) == pid) {
                exited = true;
                break;
            }
            sleep_sec(0.01);
        }
        if (!exited)
            timed_out = true;
    }

    if (timed_out) {
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        r.code = -1;
        r.out = xstrdup("");
        r.err = xfmt("%s timed out", argv[0]);
    } else {
        r.code = WIFEXITED(status) ? WEXITSTATUS(status) : -(int)WTERMSIG(status);
        r.out = sb_free_take(&so);
        r.err = sb_free_take(&se);
        trim_inplace(r.out);
        trim_inplace(r.err);
    }
    sb_free(&so);
    sb_free(&se);
    return r;
}

bool proc_stream_open(proc_stream *ps, char *const argv[])
{
    int po[2];
    if (pipe(po) < 0)
        return false;
    set_cloexec(po[0]);
    set_cloexec(po[1]);
    int e = 0;
    pid_t pid = spawn_proc(argv, po[1], -1, &e);
    close(po[1]);
    if (pid < 0) {
        close(po[0]);
        return false;
    }
    ps->pid = pid;
    ps->fd = po[0];
    return true;
}

void proc_stream_terminate(proc_stream *ps)
{
    if (ps->pid > 0) {
        kill(ps->pid, SIGTERM);
        double end = now_mono() + 1.0;
        bool reaped = false;
        while (now_mono() < end) {
            if (waitpid(ps->pid, NULL, WNOHANG) == ps->pid) {
                reaped = true;
                break;
            }
            sleep_sec(0.01);
        }
        if (!reaped) {
            kill(ps->pid, SIGKILL);
            waitpid(ps->pid, NULL, 0);
        }
        ps->pid = 0;
    }
}

void proc_stream_close(proc_stream *ps)
{
    proc_stream_terminate(ps);
    if (ps->fd >= 0) {
        close(ps->fd);
        ps->fd = -1;
    }
}
