#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#include "pty-int.h"
#include "../dyn-common.h"
#include "../dyn-childreg.h"

#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdatomic.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#if defined(__APPLE__)
#include <libproc.h>
#include <sys/proc_info.h>
#endif

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define PTY_DEFAULT_PATH "/usr/bin:/bin"
#define PTY_FD_SCAN_CAP 65536

static pthread_mutex_t pty_orph_mu = PTHREAD_MUTEX_INITIALIZER;
static pid_t* pty_orph;
static size_t pty_orph_n, pty_orph_cap;
static atomic_int pty_orph_count;
static int pty_orph_running;

static const char* pty_in_cwd(const char* cwd, const char* path, char* buf, size_t cap)
{
    struct stat st;
    int n;
    if (!cwd || path[0] == '/' || stat(cwd, &st) < 0)
        return path;
    n = snprintf(buf, cap, "%s/%s", cwd, path);
    return n < 0 || (size_t)n >= cap ? NULL : buf;
}

static int pty_resolve(const char* file, char* const* envp, const char* cwd, char* out, size_t cap)
{
    const char *path = NULL, *s, *at;
    char probe[PATH_MAX];
    size_t i, fl = strlen(file);
    int denied = 0;
    if (fl == 0)
        return -ENOENT;
    if (memchr(file, '/', fl)) {
        struct stat st;
        at = pty_in_cwd(cwd, file, probe, sizeof probe);
        if (fl >= cap || !at)
            return -ENAMETOOLONG;
        if (stat(at, &st) < 0)
            return -errno;
        if (S_ISDIR(st.st_mode))
            return -EISDIR;
        if (!S_ISREG(st.st_mode) || faccessat(AT_FDCWD, at, X_OK, AT_EACCESS) < 0)
            return -EACCES;
        memcpy(out, file, fl + 1);
        return 0;
    }
    if (envp) {
        for (i = 0; envp[i]; i++)
            if (strncmp(envp[i], "PATH=", 5) == 0) {
                path = envp[i] + 5;
                break;
            }
    } else {
        path = getenv("PATH");
    }
    if (!path)
        path = PTY_DEFAULT_PATH;
    for (s = path;;) {
        const char* e = strchr(s, ':');
        size_t dl = e ? (size_t)(e - s) : strlen(s);
        if (dl > 0 && dl + 1 + fl < cap) {
            struct stat st;
            memcpy(out, s, dl);
            out[dl] = '/';
            memcpy(out + dl + 1, file, fl + 1);
            at = pty_in_cwd(cwd, out, probe, sizeof probe);
            if (at && stat(at, &st) == 0 && S_ISREG(st.st_mode)) {
                if (faccessat(AT_FDCWD, at, X_OK, AT_EACCESS) == 0)
                    return 0;
                denied = 1;
            }
        }
        if (!e)
            break;
        s = e + 1;
    }
    return denied ? -EACCES : -ENOENT;
}

static int pty_vec_check(char* const* v, unsigned max_n, size_t* bytes)
{
    size_t n = 0;
    for (; v[n]; n++) {
        size_t l;
        if (n >= max_n)
            return -E2BIG;
        l = strlen(v[n]) + 1 + sizeof(char*);
        if (l > DYN_PTY_MAX_ARGBYTES || *bytes + l > DYN_PTY_MAX_ARGBYTES)
            return -E2BIG;
        *bytes += l;
    }
    return (int)n;
}

static int pty_fd_limit(void)
{
#if defined(__APPLE__)
    int sz = proc_pidinfo(getpid(), PROC_PIDLISTFDS, 0, NULL, 0);
    struct proc_fdinfo* fi;
    int n, i, mx = 2;
    if (sz > 0 && (fi = (struct proc_fdinfo*)malloc((size_t)sz + 64 * sizeof *fi)) != NULL) {
        n = proc_pidinfo(getpid(), PROC_PIDLISTFDS, 0, fi, sz + (int)(64 * sizeof *fi));
        if (n > 0) {
            for (i = 0; i < n / (int)sizeof *fi; i++)
                if (fi[i].proc_fd > mx)
                    mx = fi[i].proc_fd;
            free(fi);
            return mx + 65;
        }
        free(fi);
    }
#endif
    {
        struct rlimit rl;
        long top = sysconf(_SC_OPEN_MAX);
        if (getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY && (long)rl.rlim_cur > top)
            top = (long)rl.rlim_cur;
        if (top < 4 || top > PTY_FD_SCAN_CAP)
            top = PTY_FD_SCAN_CAP;
        return (int)top;
    }
}

static void pty_child_close_from(int low, int limit)
{
    int fd;
#if defined(__linux__) && defined(SYS_close_range)
    if (syscall(SYS_close_range, (unsigned)low, ~0u, 0u) == 0)
        return;
#endif
    for (fd = low; fd < limit; fd++)
        close(fd);
}

static void pty_child_fail(int ew, int e)
{
    ssize_t r = write(ew, &e, sizeof e);
    (void)r;
    _exit(127);
}

static void pty_child(int slave, int ew, int mfd, int efd, int limit, const char* path, char* const* argv,
    char* const* envp, const char* cwd)
{
    sigset_t none;
    int s;
    close(mfd);
    close(efd);
    for (s = 1; s < 32; s++) {
        struct sigaction sa;
        if (s == SIGKILL || s == SIGSTOP)
            continue;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = SIG_DFL;
        sigaction(s, &sa, NULL);
    }
    sigemptyset(&none);
    pthread_sigmask(SIG_SETMASK, &none, NULL);
    if (setsid() < 0)
        pty_child_fail(ew, errno);
    if (ioctl(slave, TIOCSCTTY, 0) < 0)
        pty_child_fail(ew, errno);
    if (dup2(slave, 0) < 0 || dup2(slave, 1) < 0 || dup2(slave, 2) < 0)
        pty_child_fail(ew, errno);
    close(slave);
    if (ew != 3) {
        if (dup2(ew, 3) < 0)
            pty_child_fail(ew, errno);
        close(ew);
        ew = 3;
    }
    fcntl(3, F_SETFD, FD_CLOEXEC);
    pty_child_close_from(4, limit);
    if (cwd && chdir(cwd) < 0)
        pty_child_fail(ew, errno);
    execve(path, argv, envp);
    pty_child_fail(ew, errno);
}

static int pty_high(int fd)
{
    int h;
    if (fd > 3)
        return fd;
    h = fcntl(fd, F_DUPFD_CLOEXEC, 4);
    if (h < 0)
        return -1;
    close(fd);
    return h;
}

extern char** environ;

int dyn_pty_spawn(dyn_pty_t** out, const dyn_pty_spawn_t* o)
{
    dyn_pty_t* p;
    char path[PATH_MAX];
    int slave = -1, ep[2] = { -1, -1 }, rc, limit, sl;
    size_t bytes = 0;
    int argc;
    struct winsize ws;
    sigset_t old;
    pid_t pid;
    char* const* envp;

    *out = NULL;
    if (!o || !o->file || !o->argv || !o->argv[0])
        return -EINVAL;
    argc = pty_vec_check(o->argv, DYN_PTY_MAX_ARGC, &bytes);
    if (argc < 0)
        return argc;
    if (o->envp) {
        rc = pty_vec_check(o->envp, DYN_PTY_MAX_ENVC, &bytes);
        if (rc < 0)
            return rc;
    }
    if ((o->rows > DYN_PTY_MAX_DIM) || (o->cols > DYN_PTY_MAX_DIM) || o->xpix > DYN_PTY_MAX_DIM
        || o->ypix > DYN_PTY_MAX_DIM || o->rbuf_max > DYN_PTY_MAX_BUF || o->wbuf_max > DYN_PTY_MAX_BUF)
        return -EINVAL;
    rc = pty_resolve(o->file, o->envp, o->cwd, path, sizeof path);
    if (rc < 0)
        return rc;
    envp = o->envp ? o->envp : environ;
    p = (dyn_pty_t*)calloc(1, sizeof *p);
    if (!p)
        return -ENOMEM;
    p->gen = dyn_pty_generation();
    p->mfd = p->efd = -1;
    p->slot = -1;
    p->rmax = o->rbuf_max ? o->rbuf_max : DYN_PTY_DEFAULT_BUF;
    p->wmax = o->wbuf_max ? o->wbuf_max : DYN_PTY_DEFAULT_BUF;
    rc = dyn_pty_open_pair(&p->mfd, &slave);
    if (rc < 0)
        goto fail;
    p->slot = dyn_pty_reg_add(p->mfd);
    if (p->slot < 0) {
        rc = -EMFILE;
        goto fail;
    }
    memset(&ws, 0, sizeof ws);
    ws.ws_row = (unsigned short)(o->rows ? o->rows : 24);
    ws.ws_col = (unsigned short)(o->cols ? o->cols : 80);
    ws.ws_xpixel = (unsigned short)o->xpix;
    ws.ws_ypixel = (unsigned short)o->ypix;
    if (ioctl(p->mfd, TIOCSWINSZ, &ws) < 0) {
        rc = -errno;
        goto fail;
    }
    if (o->flags & DYN_PTY_F_RAW) {
        struct termios t;
        if (tcgetattr(slave, &t) < 0) {
            rc = -errno;
            goto fail;
        }
        cfmakeraw(&t);
        if (tcsetattr(slave, TCSANOW, &t) < 0) {
            rc = -errno;
            goto fail;
        }
    }
    if (dyn_pipe_cloexec(ep) < 0) {
        rc = -errno;
        goto fail;
    }
    sl = pty_high(ep[1]);
    if (sl < 0) {
        rc = -errno;
        goto fail;
    }
    ep[1] = sl;
    sl = pty_high(ep[0]);
    if (sl < 0) {
        rc = -errno;
        goto fail;
    }
    ep[0] = sl;
    {
        int fl = fcntl(ep[0], F_GETFL, 0);
        if (fl < 0 || fcntl(ep[0], F_SETFL, fl | O_NONBLOCK) < 0) {
            rc = -errno;
            goto fail;
        }
    }
    limit = pty_fd_limit();
    dyn_childreg_block(&old);
    pid = fork();
    if (pid == 0)
        pty_child(slave, ep[1], p->mfd, ep[0], limit, path, o->argv, envp, o->cwd);
    if (pid > 0)
        dyn_childreg_add(pid);
    dyn_childreg_unblock(&old);
    if (pid < 0) {
        rc = -errno;
        goto fail;
    }
    close(slave);
    close(ep[1]);
    p->pid = pid;
    p->efd = ep[0];
    *out = p;
    return 0;
fail:
    if (slave >= 0)
        close(slave);
    if (ep[0] >= 0)
        close(ep[0]);
    if (ep[1] >= 0)
        close(ep[1]);
    if (p->mfd >= 0) {
        dyn_pty_reg_del(p->slot, p->mfd);
        close(p->mfd);
    }
    free(p);
    return rc;
}

int dyn_pty_exec_fd(const dyn_pty_t* p)
{
    return p->efd;
}

int dyn_pty_exec_done(dyn_pty_t* p)
{
    int e = 0;
    ssize_t r;
    if (p->exec_state)
        return p->exec_state;
    if (p->efd < 0)
        return 0;
    do
        r = read(p->efd, &e, sizeof e);
    while (r < 0 && errno == EINTR);
    if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
        return 0;
    if (r == (ssize_t)sizeof e)
        p->exec_state = e > 0 ? -e : -EIO;
    else
        p->exec_state = r == 0 ? 1 : -EIO;
    close(p->efd);
    p->efd = -1;
    return p->exec_state;
}

int dyn_pty_kill(dyn_pty_t* p, int sig)
{
    if (p->reaped || p->pid <= 0 || p->gen != dyn_pty_generation())
        return -ESRCH;
    if (kill(-p->pid, sig) == 0)
        return 0;
    return kill(p->pid, sig) == 0 ? 0 : -errno;
}

int dyn_pty_reap(dyn_pty_t* p, int* code, int* sig)
{
    int st = 0;
    pid_t r;
    if (!p->reaped) {
        if (p->pid <= 0 || p->gen != dyn_pty_generation())
            return -ESRCH;
        do
            r = waitpid(p->pid, &st, WNOHANG);
        while (r < 0 && errno == EINTR);
        if (r == 0)
            return 0;
        if (r < 0 && errno != ECHILD)
            return -errno;
        p->reaped = 1;
        p->code = -1;
        p->sig = 0;
        if (r == p->pid) {
            if (WIFEXITED(st))
                p->code = WEXITSTATUS(st);
            else if (WIFSIGNALED(st))
                p->sig = WTERMSIG(st);
        }
        dyn_childreg_del(p->pid);
    }
    *code = p->code;
    *sig = p->sig;
    return 1;
}

void dyn_pty_close_master(dyn_pty_t* p)
{
    if (p->mfd >= 0) {
        dyn_pty_reg_del(p->slot, p->mfd);
        close(p->mfd);
        p->mfd = -1;
        p->hup = 1;
    }
}

static void* pty_orph_main(void* arg)
{
    (void)arg;
    for (;;) {
        pid_t pid;
        int st;
        size_t i;
        pthread_mutex_lock(&pty_orph_mu);
        if (pty_orph_n == 0) {
            pty_orph_running = 0;
            pthread_mutex_unlock(&pty_orph_mu);
            return NULL;
        }
        pid = pty_orph[0];
        pthread_mutex_unlock(&pty_orph_mu);
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
        }
        dyn_childreg_del(pid);
        pthread_mutex_lock(&pty_orph_mu);
        for (i = 0; i < pty_orph_n; i++)
            if (pty_orph[i] == pid) {
                pty_orph[i] = pty_orph[--pty_orph_n];
                break;
            }
        atomic_store(&pty_orph_count, (int)pty_orph_n);
        pthread_mutex_unlock(&pty_orph_mu);
    }
}

int dyn_pty_orphan_add(pid_t pid)
{
    pthread_mutex_lock(&pty_orph_mu);
    if (pty_orph_n == pty_orph_cap) {
        size_t nc = pty_orph_cap ? pty_orph_cap * 2 : 16;
        pid_t* n = (pid_t*)realloc(pty_orph, nc * sizeof *n);
        if (!n) {
            pthread_mutex_unlock(&pty_orph_mu);
            return -ENOMEM;
        }
        pty_orph = n;
        pty_orph_cap = nc;
    }
    pty_orph[pty_orph_n++] = pid;
    atomic_store(&pty_orph_count, (int)pty_orph_n);
    if (!pty_orph_running) {
        pthread_t th;
        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&th, &at, pty_orph_main, NULL) == 0) {
            pty_orph_running = 1;
        } else {
            pty_orph_n--;
            atomic_store(&pty_orph_count, (int)pty_orph_n);
            pthread_attr_destroy(&at);
            pthread_mutex_unlock(&pty_orph_mu);
            return -EAGAIN;
        }
        pthread_attr_destroy(&at);
    }
    pthread_mutex_unlock(&pty_orph_mu);
    return 0;
}

void dyn_pty_orphan_reset(void)
{
    pthread_mutex_init(&pty_orph_mu, NULL);
    pty_orph = NULL;
    pty_orph_n = pty_orph_cap = 0;
    pty_orph_running = 0;
    atomic_store(&pty_orph_count, 0);
}

int dyn_pty_orphans(void)
{
    return atomic_load(&pty_orph_count);
}

void dyn_pty_reap_later(pid_t pid)
{
    if (dyn_pty_orphan_add(pid) < 0) {
        int st;
        pid_t r;
        do
            r = waitpid(pid, &st, 0);
        while (r < 0 && errno == EINTR);
        dyn_childreg_del(pid);
    }
}

void dyn_pty_free(dyn_pty_t* p)
{
    int own;
    if (!p)
        return;
    own = p->gen == dyn_pty_generation();
    if (p->mfd >= 0) {
        if (own)
            dyn_pty_reg_del(p->slot, p->mfd);
        close(p->mfd);
        p->mfd = -1;
    }
    if (own && p->pid > 0 && !p->reaped) {
        int st;
        pid_t r;
        kill(-p->pid, SIGKILL);
        kill(p->pid, SIGKILL);
        do
            r = waitpid(p->pid, &st, WNOHANG);
        while (r < 0 && errno == EINTR);
        if (r == p->pid || (r < 0 && errno == ECHILD))
            dyn_childreg_del(p->pid);
        else
            dyn_pty_reap_later(p->pid);
    }
    if (p->efd >= 0)
        close(p->efd);
    free(p->rbuf);
    free(p->wbuf);
    free(p);
}
