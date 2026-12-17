#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#include "pty-int.h"
#include "../dyn-childreg.h"

#include <pthread.h>
#include <stdatomic.h>
#include <sys/ioctl.h>
#include <termios.h>
#if defined(__APPLE__)
#include <sys/ttycom.h>
#endif

static _Atomic int pty_regs[DYN_PTY_MAX_LIVE];
static atomic_int pty_hwm;
static atomic_int pty_live;
static _Atomic unsigned pty_gen;
static pthread_once_t pty_once = PTHREAD_ONCE_INIT;

static void pty_atfork_child(void)
{
    dyn_pty_orphan_reset();
    atomic_fetch_add_explicit(&pty_gen, 1, memory_order_relaxed);
}

static int pty_redirect(int z, int fd)
{
    int r = dup2(z, fd);
    if (r < 0)
        return -1;
    return r == fd ? 0 : -1;
}

static void pty_prekill(void)
{
    int i, n = atomic_load(&pty_hwm), z = -1;
    for (i = 0; i < n; i++) {
        int v = atomic_load(&pty_regs[i]);
        if (v <= 0)
            continue;
        if (z < 0) {
            z = open("/dev/null", O_RDWR | O_CLOEXEC);
            if (z < 0)
                return;
        }
        if (pty_redirect(z, v - 1) == 0)
            atomic_store(&pty_regs[i], 0);
    }
    if (z >= 0)
        close(z);
}

static void pty_init(void)
{
    pthread_atfork(NULL, NULL, pty_atfork_child);
    dyn_childreg_set_prekill(pty_prekill);
}

unsigned dyn_pty_generation(void)
{
    pthread_once(&pty_once, pty_init);
    return atomic_load_explicit(&pty_gen, memory_order_relaxed);
}

int dyn_pty_reg_add(int fd)
{
    int i, got = -1, h;
    for (i = 0; i < DYN_PTY_MAX_LIVE; i++) {
        int z = 0;
        if (atomic_load_explicit(&pty_regs[i], memory_order_relaxed) == 0
            && atomic_compare_exchange_strong(&pty_regs[i], &z, fd + 1)) {
            got = i;
            break;
        }
    }
    if (got < 0)
        return -1;
    h = atomic_load(&pty_hwm);
    while (h < got + 1 && !atomic_compare_exchange_weak(&pty_hwm, &h, got + 1)) {
    }
    atomic_fetch_add(&pty_live, 1);
    return got;
}

void dyn_pty_reg_del(int slot, int fd)
{
    int v = fd + 1;
    if (slot < 0)
        return;
    if (atomic_compare_exchange_strong(&pty_regs[slot], &v, 0))
        atomic_fetch_sub(&pty_live, 1);
}

int dyn_pty_live(void)
{
    return atomic_load(&pty_live);
}

static int pty_slave_name(int m, char* buf, size_t cap)
{
#if defined(TIOCPTYGNAME)
    char tmp[128];
    if (ioctl(m, TIOCPTYGNAME, tmp) < 0)
        return -1;
    if (strlen(tmp) >= cap) {
        errno = ENAMETOOLONG;
        return -1;
    }
    memcpy(buf, tmp, strlen(tmp) + 1);
    return 0;
#elif defined(__linux__)
    return ptsname_r(m, buf, cap) == 0 ? 0 : -1;
#else
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    const char* n;
    int r = -1;
    pthread_mutex_lock(&mu);
    n = ptsname(m);
    if (n && strlen(n) < cap) {
        memcpy(buf, n, strlen(n) + 1);
        r = 0;
    }
    pthread_mutex_unlock(&mu);
    return r;
#endif
}

static int pty_move_high(int fd)
{
    int h;
    if (fd > 2)
        return fd;
    h = fcntl(fd, F_DUPFD_CLOEXEC, 3);
    close(fd);
    return h;
}

int dyn_pty_open_pair(int* master, int* slave)
{
    char name[256];
    int m, s, e;
    m = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (m < 0 && errno == EINVAL) {
        m = posix_openpt(O_RDWR | O_NOCTTY);
        if (m >= 0)
            fcntl(m, F_SETFD, FD_CLOEXEC);
    }
    if (m < 0)
        return -errno;
    if (grantpt(m) < 0 || unlockpt(m) < 0 || pty_slave_name(m, name, sizeof name) < 0)
        goto fail;
    s = open(name, O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (s < 0)
        goto fail;
    m = pty_move_high(m);
    if (m < 0) {
        close(s);
        return -errno;
    }
    s = pty_move_high(s);
    if (s < 0) {
        close(m);
        return -errno;
    }
    fcntl(m, F_SETFD, FD_CLOEXEC);
    fcntl(s, F_SETFD, FD_CLOEXEC);
    {
        int fl = fcntl(m, F_GETFL, 0);
        if (fl < 0 || fcntl(m, F_SETFL, fl | O_NONBLOCK) < 0) {
            e = errno;
            close(m);
            close(s);
            return -e;
        }
    }
    *master = m;
    *slave = s;
    return 0;
fail:
    e = errno;
    close(m);
    return -e;
}

int dyn_pty_fd(const dyn_pty_t* p)
{
    return p->mfd;
}

pid_t dyn_pty_pid(const dyn_pty_t* p)
{
    return p->pid;
}

int dyn_pty_resize(dyn_pty_t* p, uint32_t rows, uint32_t cols, uint32_t xpix, uint32_t ypix)
{
    struct winsize ws;
    if (rows < 1 || rows > DYN_PTY_MAX_DIM || cols < 1 || cols > DYN_PTY_MAX_DIM
        || xpix > DYN_PTY_MAX_DIM || ypix > DYN_PTY_MAX_DIM)
        return -EINVAL;
    if (p->mfd < 0)
        return -EBADF;
    memset(&ws, 0, sizeof ws);
    ws.ws_row = (unsigned short)rows;
    ws.ws_col = (unsigned short)cols;
    ws.ws_xpixel = (unsigned short)xpix;
    ws.ws_ypixel = (unsigned short)ypix;
    return ioctl(p->mfd, TIOCSWINSZ, &ws) < 0 ? -errno : 0;
}

int dyn_pty_size(dyn_pty_t* p, uint32_t* rows, uint32_t* cols, uint32_t* xpix, uint32_t* ypix)
{
    struct winsize ws;
    if (p->mfd < 0)
        return -EBADF;
    if (ioctl(p->mfd, TIOCGWINSZ, &ws) < 0)
        return -errno;
    *rows = ws.ws_row;
    *cols = ws.ws_col;
    *xpix = ws.ws_xpixel;
    *ypix = ws.ws_ypixel;
    return 0;
}

int dyn_pty_mode(dyn_pty_t* p, unsigned* bits)
{
    struct termios t;
    unsigned b = 0;
    if (p->mfd < 0)
        return -EBADF;
    if (tcgetattr(p->mfd, &t) < 0)
        return -errno;
    if (t.c_lflag & ICANON)
        b |= DYN_PTY_MODE_CANON;
    if (t.c_lflag & ECHO)
        b |= DYN_PTY_MODE_ECHO;
    if (t.c_lflag & ISIG)
        b |= DYN_PTY_MODE_ISIG;
    if (t.c_oflag & OPOST)
        b |= DYN_PTY_MODE_OPOST;
    *bits = b;
    return 0;
}
