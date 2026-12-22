#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#include "../dyn-tty.h"
#include "../dyn-childreg.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { SL_FREE = 0, SL_ARMED = 1, SL_BUSY = 2 };

typedef struct {
    atomic_int state;
    int fd, winch_fd;
    pid_t owner;
    struct termios saved;
    uint8_t undo[2][DYN_TTY_UNDO_MAX];
    size_t undo_n[2];
    atomic_int cur;
} slot_t;

static slot_t slots[DYN_TTY_SLOTS];
static pthread_once_t once = PTHREAD_ONCE_INIT;
static pthread_once_t winch_once = PTHREAD_ONCE_INIT;
static struct sigaction old_sa[NSIG];
static unsigned char hooked[NSIG];
static unsigned char altstack_mem[65536];

static const int TERM_SIGS[] = { SIGTERM, SIGHUP, SIGINT, SIGQUIT };
static const int FATAL_SIGS[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT };

void dyn_tty_write_all(int fd, const uint8_t* p, size_t n)
{
    int stalls = 0;
    while (n > 0) {
        ssize_t w = write(fd, p, n);
        if (w > 0) {
            p += w;
            n -= (size_t)w;
            stalls = 0;
            continue;
        }
        if (w < 0 && errno == EINTR)
            continue;
        if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) && stalls++ < 20) {
            struct pollfd pf;
            pf.fd = fd;
            pf.events = POLLOUT;
            pf.revents = 0;
            (void)poll(&pf, 1, 50);
            continue;
        }
        return;
    }
}

int dyn_tty_arm(int fd, const struct termios* saved, int winch_fd)
{
    int i;
    for (i = 0; i < DYN_TTY_SLOTS; i++) {
        int z = SL_FREE;
        slot_t* s = &slots[i];
        if (!atomic_compare_exchange_strong(&s->state, &z, SL_BUSY))
            continue;
        s->fd = fd;
        s->winch_fd = winch_fd;
        s->owner = getpid();
        s->saved = *saved;
        s->undo_n[0] = s->undo_n[1] = 0;
        atomic_store(&s->cur, 0);
        atomic_store(&s->state, SL_ARMED);
        return i;
    }
    return -ENOSPC;
}

void dyn_tty_set_undo(int slot, const uint8_t* undo, size_t n)
{
    slot_t* s;
    int next;
    if (slot < 0 || slot >= DYN_TTY_SLOTS)
        return;
    s = &slots[slot];
    if (atomic_load(&s->state) != SL_ARMED)
        return;
    if (n > DYN_TTY_UNDO_MAX)
        n = DYN_TTY_UNDO_MAX;
    next = !atomic_load(&s->cur);
    if (n)
        memcpy(s->undo[next], undo, n);
    s->undo_n[next] = n;
    atomic_store(&s->cur, next);
}

void dyn_tty_disarm(int slot)
{
    int a = SL_ARMED;
    if (slot < 0 || slot >= DYN_TTY_SLOTS)
        return;
    atomic_compare_exchange_strong(&slots[slot].state, &a, SL_FREE);
}

void dyn_tty_restore(int slot)
{
    slot_t* s;
    int a = SL_ARMED, saved = errno, c;
    if (slot < 0 || slot >= DYN_TTY_SLOTS)
        return;
    s = &slots[slot];
    if (!atomic_compare_exchange_strong(&s->state, &a, SL_BUSY))
        return;
    if (s->owner == getpid()) {
        c = atomic_load(&s->cur);
        dyn_tty_write_all(s->fd, s->undo[c], s->undo_n[c]);
        (void)tcsetattr(s->fd, TCSANOW, &s->saved);
    }
    atomic_store(&s->state, SL_FREE);
    errno = saved;
}

void dyn_tty_restore_all(void)
{
    int i;
    for (i = 0; i < DYN_TTY_SLOTS; i++)
        dyn_tty_restore(i);
}

static void on_winch(int sig)
{
    int i, saved = errno;
    for (i = 0; i < DYN_TTY_SLOTS; i++) {
        slot_t* s = &slots[i];
        if (atomic_load(&s->state) == SL_ARMED && s->winch_fd >= 0 && s->owner == getpid()) {
            ssize_t w = write(s->winch_fd, "w", 1);
            (void)w;
        }
    }
    if (old_sa[sig].sa_handler != SIG_DFL && old_sa[sig].sa_handler != SIG_IGN && !(old_sa[sig].sa_flags & SA_SIGINFO))
        old_sa[sig].sa_handler(sig);
    errno = saved;
}

static void on_term(int sig)
{
    dyn_tty_restore_all();
    if (hooked[sig])
        (void)sigaction(sig, &old_sa[sig], NULL);
    else
        signal(sig, SIG_DFL);
    raise(sig);
}

static void on_fatal(int sig)
{
    dyn_tty_restore_all();
    signal(sig, SIG_DFL);
    raise(sig);
}

static void at_exit(void)
{
    dyn_tty_restore_all();
}

static int hook_if_default(int sig, void (*fn)(int), int flags)
{
    struct sigaction cur, sa;
    if (sigaction(sig, NULL, &cur) != 0)
        return -1;
    if ((cur.sa_flags & SA_SIGINFO) || (cur.sa_handler != SIG_DFL && !dyn_childreg_is_handler(&cur)))
        return -1;
    old_sa[sig] = cur;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = fn;
    sa.sa_flags = flags;
    sigemptyset(&sa.sa_mask);
    if (sigaction(sig, &sa, NULL) != 0)
        return -1;
    hooked[sig] = 1;
    return 0;
}

static void install_once(void)
{
    size_t i;
    stack_t st;
    atexit(at_exit);
    dyn_childreg_set_exit_hook(dyn_tty_restore_all);
    dyn_childreg_set_chain(on_term);
    if (sigaltstack(NULL, &st) == 0 && (st.ss_flags & SS_DISABLE)) {
        st.ss_sp = altstack_mem;
        st.ss_size = sizeof altstack_mem;
        st.ss_flags = 0;
        (void)sigaltstack(&st, NULL);
    }
    for (i = 0; i < sizeof TERM_SIGS / sizeof TERM_SIGS[0]; i++)
        (void)hook_if_default(TERM_SIGS[i], on_term, 0);
    for (i = 0; i < sizeof FATAL_SIGS / sizeof FATAL_SIGS[0]; i++)
        (void)hook_if_default(FATAL_SIGS[i], on_fatal, SA_ONSTACK | SA_NODEFER);
}

static void winch_install_once(void)
{
    struct sigaction cur, sa;
    if (sigaction(SIGWINCH, NULL, &cur) != 0)
        return;
    old_sa[SIGWINCH] = cur;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_winch;
    sa.sa_flags = SA_RESTART;
    sigemptyset(&sa.sa_mask);
    (void)sigaction(SIGWINCH, &sa, NULL);
}

int dyn_tty_install(void)
{
    pthread_once(&once, install_once);
    pthread_once(&winch_once, winch_install_once);
    return 0;
}
