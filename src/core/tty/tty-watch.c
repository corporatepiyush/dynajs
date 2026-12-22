#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#include "../dyn-tty.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

static int read_full(int fd, void* buf, size_t n)
{
    uint8_t* p = (uint8_t*)buf;
    while (n > 0) {
        ssize_t r = read(fd, p, n);
        if (r > 0) {
            p += r;
            n -= (size_t)r;
        } else if (r < 0 && errno == EINTR) {
            continue;
        } else {
            return -1;
        }
    }
    return 0;
}

static void close_all_but(int keep_a, int keep_b)
{
    struct rlimit rl;
    long fd, max = 4096;
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY && (long)rl.rlim_cur < 65536)
        max = (long)rl.rlim_cur;
    else
        max = 65536;
    for (fd = 3; fd < max; fd++)
        if (fd != keep_a && fd != keep_b)
            (void)close((int)fd);
}

static void watcher(int sock, int tty, const char* path)
{
    struct termios saved;
    uint8_t undo[DYN_TTY_UNDO_MAX], type, len;
    size_t undo_n = 0;
    int have = 0, nul, sig;
    if (sock <= 2)
        sock = fcntl(sock, F_DUPFD, 3);
    if (tty <= 2)
        tty = fcntl(tty, F_DUPFD, 3);
    if (sock < 0 || tty < 0)
        _exit(0);
    for (sig = 1; sig < NSIG; sig++)
        if (sig == SIGHUP || sig == SIGINT || sig == SIGTERM || sig == SIGQUIT || sig == SIGTSTP || sig == SIGTTIN || sig == SIGTTOU || sig == SIGPIPE || sig == SIGWINCH || sig == SIGALRM)
            (void)signal(sig, SIG_IGN);
    (void)setsid();
    nul = open("/dev/null", O_RDWR | O_CLOEXEC);
    if (nul >= 0) {
        (void)dup2(nul, 0);
        (void)dup2(nul, 1);
        (void)dup2(nul, 2);
        if (nul > 2)
            (void)close(nul);
    }
    close_all_but(sock, tty);
    for (;;) {
        if (read_full(sock, &type, 1) != 0)
            break;
        if (type == 'D')
            _exit(0);
        if (type == 'S') {
            if (read_full(sock, &saved, sizeof saved) != 0)
                break;
            have = 1;
        } else if (type == 'U') {
            if (read_full(sock, &len, 1) != 0 || len > DYN_TTY_UNDO_MAX || read_full(sock, undo, len) != 0)
                break;
            undo_n = len;
        } else {
            break;
        }
    }
    if (have) {
        int fresh = path[0] ? open(path, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC) : -1;
        int fd = fresh >= 0 ? fresh : tty;
        dyn_tty_write_all(fd, undo, undo_n);
        (void)tcsetattr(fd, TCSANOW, &saved);
    }
    _exit(0);
}

int dyn_tty_watch_start(int tty_fd)
{
    int sv[2], i;
    char path[128];
    pid_t a;
    sigset_t all, old;
    path[0] = 0;
    if (ttyname_r(tty_fd, path, sizeof path) != 0)
        path[0] = 0;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0)
        return -errno;
    for (i = 0; i < 2; i++)
        (void)fcntl(sv[i], F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
    {
        int on = 1;
        (void)setsockopt(sv[0], SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
    }
#endif
    sigfillset(&all);
    (void)sigprocmask(SIG_BLOCK, &all, &old);
    a = fork();
    if (a < 0) {
        int e = errno;
        (void)sigprocmask(SIG_SETMASK, &old, NULL);
        close(sv[0]);
        close(sv[1]);
        return -e;
    }
    if (a == 0) {
        pid_t b;
        (void)setsid();
        b = fork();
        if (b != 0)
            _exit(0);
        (void)sigprocmask(SIG_SETMASK, &old, NULL);
        (void)close(sv[0]);
        watcher(sv[1], tty_fd, path);
        _exit(0);
    }
    (void)sigprocmask(SIG_SETMASK, &old, NULL);
    while (waitpid(a, NULL, 0) < 0 && errno == EINTR) {
    }
    (void)close(sv[1]);
    return sv[0];
}

static int send_all(int fd, const uint8_t* p, size_t n)
{
    while (n > 0) {
        ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w > 0) {
            p += w;
            n -= (size_t)w;
        } else if (w < 0 && errno == EINTR) {
            continue;
        } else {
            return -(errno ? errno : EIO);
        }
    }
    return 0;
}

int dyn_tty_watch_state(int wfd, const struct termios* saved, const uint8_t* undo, size_t n)
{
    uint8_t msg[1 + sizeof(struct termios) + 2 + DYN_TTY_UNDO_MAX];
    size_t k = 0;
    if (wfd < 0)
        return -EBADF;
    if (n > DYN_TTY_UNDO_MAX)
        return -EINVAL;
    if (saved) {
        msg[k++] = 'S';
        memcpy(msg + k, saved, sizeof *saved);
        k += sizeof *saved;
    }
    msg[k++] = 'U';
    msg[k++] = (uint8_t)n;
    if (n)
        memcpy(msg + k, undo, n);
    k += n;
    return send_all(wfd, msg, k);
}

void dyn_tty_watch_stop(int wfd)
{
    if (wfd < 0)
        return;
    (void)send_all(wfd, (const uint8_t*)"D", 1);
    (void)close(wfd);
}
