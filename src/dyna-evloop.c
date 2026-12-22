#include "dyna-evloop.h"
#include "core/dyn-common.h"
#include "dyna-io.h"
#include "core/dyn-timer.h"

#ifdef CONFIG_NATIVE_MODULES

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || defined(__DragonFly__)
#define DYN_EV_KQUEUE 1
#include <sys/event.h>
#include <sys/types.h>
#elif defined(__linux__)
#define DYN_EV_EPOLL 1
#include <sys/epoll.h>
#include <sys/timerfd.h>
#include <sys/syscall.h>
#include <time.h>
#else
#define DYN_EV_POLL 1
#include <poll.h>
#endif

typedef struct {
    dyn_ev_cb cb;
    void* udata;
    int interest;
    uint32_t gen;
#ifdef DYN_EV_KQUEUE
    uint32_t kern_gen[2];
    int32_t pend[2];
    uint8_t inkern[2];
#endif
#ifdef DYN_EV_EPOLL
    int kern_interest;
    uint32_t kern_gen;
    uint8_t dirty;
#endif
} dyn_ev_reg;

struct dyn_evloop {
    int backend_fd;
    dyn_ev_reg* regs;
    int cap;
    size_t nreg;
    int timer_fired;
#ifdef DYN_EV_KQUEUE
    struct kevent* chg;
    int nchg;
    int chg_cap;
    int nested;
    int linked;
    int deadline_armed;
    struct dyn_evloop* pend_next;
    dyn_ev_cb user_cb;
    void* user_ud;
#endif
#ifdef DYN_EV_POLL
    struct pollfd* pfds;
    uint32_t* pgens;
    int pfds_cap;
    int hi_fd;
#endif
#ifdef DYN_EV_EPOLL
    int timer_fd;
    int* dirty_fds;
    int ndirty;
    int dirty_cap;
    int nested;
    int linked;
    struct dyn_evloop* pend_next;
#endif
};

#ifdef DYN_EV_KQUEUE
static void kq_unlink(dyn_evloop_t* lp);
#elif defined(DYN_EV_EPOLL)
static void ep_unlink(dyn_evloop_t* lp);
#endif

static int reg_ensure(dyn_evloop_t* lp, int fd)
{
    int nc;
    dyn_ev_reg* nr;

    if (fd < 0 || (unsigned)fd >= (1u << 20))
        return -1;
    if (fd < lp->cap)
        return 0;
    nc = lp->cap ? lp->cap * 2 : 128;
    while (nc <= fd)
        nc *= 2;
    nr = (dyn_ev_reg*)realloc(lp->regs, (size_t)nc * sizeof(*nr));
    if (!nr)
        return -1;
    memset(nr + lp->cap, 0, (size_t)(nc - lp->cap) * sizeof(*nr));
    lp->regs = nr;
    lp->cap = nc;
    return 0;
}

dyn_evloop_t* dyn_evloop_new(void)
{
    dyn_evloop_t* lp = (dyn_evloop_t*)calloc(1, sizeof(*lp));
    if (!lp)
        return NULL;
    lp->backend_fd = -1;
#if defined(DYN_EV_KQUEUE)
    lp->backend_fd = kqueue();
    if (lp->backend_fd < 0) {
        free(lp);
        return NULL;
    }
    dyn_fd_set_cloexec(lp->backend_fd);
#elif defined(DYN_EV_EPOLL)
    lp->backend_fd = epoll_create1(EPOLL_CLOEXEC);
    if (lp->backend_fd < 0) {
        free(lp);
        return NULL;
    }
    lp->timer_fd = -1;
#endif
    return lp;
}

void dyn_evloop_free(dyn_evloop_t* lp)
{
    if (!lp)
        return;
#ifdef DYN_EV_EPOLL
    ep_unlink(lp);
    free(lp->dirty_fds);
    if (lp->timer_fd >= 0)
        close(lp->timer_fd);
#endif
#ifdef DYN_EV_KQUEUE
    kq_unlink(lp);
    free(lp->chg);
#endif
    if (lp->backend_fd >= 0)
        close(lp->backend_fd);
    free(lp->regs);
#ifdef DYN_EV_POLL
    free(lp->pfds);
    free(lp->pgens);
#endif
    free(lp);
}

size_t dyn_evloop_count(const dyn_evloop_t* lp)
{
    return lp->nreg;
}

#define DYN_EV_USER_IDENT 0x7ffffffc


int dyn_evloop_user_set(dyn_evloop_t* lp, dyn_ev_cb cb, void* udata)
{
#ifdef DYN_EV_KQUEUE
    struct kevent kev;
    int r;
    EV_SET(&kev, DYN_EV_USER_IDENT, EVFILT_USER, cb ? EV_ADD | EV_CLEAR : EV_DELETE, 0, 0, NULL);
    do {
        r = kevent(lp->backend_fd, &kev, 1, NULL, 0, NULL);
    } while (r < 0 && errno == EINTR);
    if (r < 0 && cb)
        return -1;
    lp->user_cb = cb;
    lp->user_ud = udata;
    return 0;
#else
    (void)lp;
    (void)cb;
    (void)udata;
    errno = ENOTSUP;
    return -1;
#endif
}

void dyn_evloop_user_trigger(dyn_evloop_t* lp)
{
#ifdef DYN_EV_KQUEUE
    struct kevent kev;
    int r;
    EV_SET(&kev, DYN_EV_USER_IDENT, EVFILT_USER, 0, NOTE_TRIGGER, 0, NULL);
    do {
        r = kevent(lp->backend_fd, &kev, 1, NULL, 0, NULL);
    } while (r < 0 && errno == EINTR);
#else
    (void)lp;
#endif
}

int dyn_evloop_timer_fired(const dyn_evloop_t* lp)
{
    return lp ? lp->timer_fired : 0;
}


#define DYN_EV_CHG_CHUNK 256
#define DYN_EV_CHG_WAIT 256

static _Thread_local uint64_t ev_stat_calls, ev_stat_changes;

void dyn_evloop_thread_stats(uint64_t* calls, uint64_t* changes)
{
    *calls = ev_stat_calls;
    *changes = ev_stat_changes;
}

#define DYN_EV_TIMER_IDENT 0x7ffffffe
#define DYN_EV_DEADLINE_IDENT 0x7ffffffd
#define DYN_EV_PRECISE_MAX_US 50000

int dyn_evloop_set_timer(dyn_evloop_t* lp, unsigned period_ms)
{
#if defined(DYN_EV_KQUEUE)
    struct kevent kev;
    int r;
    ev_stat_calls++;
    if (!period_ms) {
        EV_SET(&kev, DYN_EV_TIMER_IDENT, EVFILT_TIMER, EV_DELETE, 0, 0, NULL);
        do {
            r = kevent(lp->backend_fd, &kev, 1, NULL, 0, NULL);
        } while (r < 0 && errno == EINTR);
        return 0;
    }
    EV_SET(&kev, DYN_EV_TIMER_IDENT, EVFILT_TIMER, EV_ADD | EV_ENABLE,
        0, (int64_t)period_ms, NULL);
    do {
        r = kevent(lp->backend_fd, &kev, 1, NULL, 0, NULL);
    } while (r < 0 && errno == EINTR);
    return r < 0 ? -1 : 0;
#elif defined(DYN_EV_EPOLL)
    struct itimerspec its;
    struct epoll_event ev;
    if (!period_ms) {
        if (lp->timer_fd >= 0) {
            epoll_ctl(lp->backend_fd, EPOLL_CTL_DEL, lp->timer_fd, NULL);
            close(lp->timer_fd);
            lp->timer_fd = -1;
        }
        return 0;
    }
    if (lp->timer_fd < 0) {
        lp->timer_fd = timerfd_create(CLOCK_MONOTONIC,
            TFD_NONBLOCK | TFD_CLOEXEC);
        if (lp->timer_fd < 0)
            return -1;
        memset(&ev, 0, sizeof(ev));
        ev.events = EPOLLIN;
        ev.data.u64 = (uint32_t)lp->timer_fd;
        if (epoll_ctl(lp->backend_fd, EPOLL_CTL_ADD, lp->timer_fd, &ev) < 0) {
            close(lp->timer_fd);
            lp->timer_fd = -1;
            return -1;
        }
    }
    its.it_interval.tv_sec = period_ms / 1000u;
    its.it_interval.tv_nsec = (long)(period_ms % 1000u) * 1000000L;
    its.it_value = its.it_interval;
    return timerfd_settime(lp->timer_fd, 0, &its, NULL) < 0 ? -1 : 0;
#else
    (void)lp;
    (void)period_ms;
    errno = ENOTSUP;
    return -1;
#endif
}

#if defined(DYN_EV_KQUEUE) || defined(DYN_EV_EPOLL)
static _Thread_local dyn_evloop_t* ev_pend_head;
#endif

#if defined(DYN_EV_KQUEUE)
static int kq_filter(int kq, int fd, int filter, int add, void* udata)
{
    struct kevent kev;
    int r;
    ev_stat_calls++;
    ev_stat_changes++;
    EV_SET(&kev, (uintptr_t)fd, (int16_t)filter,
        add ? (EV_ADD | EV_ENABLE) : EV_DELETE, 0, 0, udata);
    do {
        r = kevent(kq, &kev, 1, NULL, 0, NULL);
    } while (r < 0 && errno == EINTR);
    if (r < 0) {
        if (!add && errno == ENOENT)
            return 0;
        return -1;
    }
    return 0;
}

static int kq_vnode(int kq, int fd, int add, void* udata)
{
    struct kevent kev;
    int r;
    ev_stat_calls++;
    ev_stat_changes++;
    unsigned ff = NOTE_WRITE | NOTE_DELETE | NOTE_RENAME | NOTE_EXTEND | NOTE_ATTRIB | NOTE_LINK;
    EV_SET(&kev, (uintptr_t)fd, EVFILT_VNODE,
        add ? (EV_ADD | EV_ENABLE | EV_CLEAR) : EV_DELETE, ff, 0, udata);
    do {
        r = kevent(kq, &kev, 1, NULL, 0, NULL);
    } while (r < 0 && errno == EINTR);
    if (r < 0) {
        if (!add && errno == ENOENT)
            return 0;
        return -1;
    }
    return 0;
}

static void kq_unlink(dyn_evloop_t* lp)
{
    dyn_evloop_t** pp = &ev_pend_head;
    if (!lp->linked)
        return;
    while (*pp && *pp != lp)
        pp = &(*pp)->pend_next;
    if (*pp)
        *pp = lp->pend_next;
    lp->pend_next = NULL;
    lp->linked = 0;
}

static void kq_failed(dyn_evloop_t* lp, const struct kevent* e)
{
    int fd = (int)e->ident;
    dyn_ev_reg* r;
    if ((e->flags & EV_ADD) && fd >= 0 && fd < lp->cap && (e->filter == EVFILT_READ || e->filter == EVFILT_WRITE))
        lp->regs[fd].inkern[e->filter == EVFILT_WRITE] = 0;
    if ((e->flags & EV_DELETE) || e->data == EBADF || e->data == ENOENT || fd < 0 || fd >= lp->cap)
        return;
    if (e->filter != EVFILT_READ && e->filter != EVFILT_WRITE)
        return;
    r = &lp->regs[fd];
    if (!r->interest || !r->cb || (uint32_t)(uintptr_t)e->udata != r->gen)
        return;
    r->cb(lp, fd, DYN_EV_ERROR | (e->filter == EVFILT_WRITE ? DYN_EV_WRITE : DYN_EV_READ), r->udata);
}

static int kq_room(dyn_evloop_t* lp, int need)
{
    int nc = lp->chg_cap ? lp->chg_cap : 64;
    struct kevent* c;
    if (need <= lp->chg_cap)
        return 1;
    while (nc < need)
        nc *= 2;
    c = (struct kevent*)realloc(lp->chg, (size_t)nc * sizeof(*c));
    if (!c)
        return 0;
    lp->chg = c;
    lp->chg_cap = nc;
    return 1;
}

static int kq_take(dyn_evloop_t* lp)
{
    int i, n = lp->nchg;
    if (!n)
        return 0;
    for (i = 0; i < n; i++) {
        int fd = (int)lp->chg[i].ident, w = lp->chg[i].filter == EVFILT_WRITE;
        int is_add = (lp->chg[i].flags & EV_ADD) != 0;
        lp->regs[fd].pend[w] = 0;
        lp->regs[fd].inkern[w] = (uint8_t)is_add;
        if (is_add)
            lp->regs[fd].kern_gen[w] = (uint32_t)(uintptr_t)lp->chg[i].udata;
    }
    lp->nchg = 0;
    kq_unlink(lp);
    return n;
}

static void kq_flush(dyn_evloop_t* lp)
{
    struct kevent out[DYN_EV_CHG_CHUNK];
    struct timespec zero = { 0, 0 };
    struct kevent* c = lp->chg;
    int cap = lp->chg_cap, n = kq_take(lp), off, i;
    if (!n)
        return;
    lp->chg = NULL;
    lp->chg_cap = 0;
    for (i = 0; i < n; i++)
        c[i].flags |= EV_RECEIPT;
    for (off = 0; off < n; off += DYN_EV_CHG_CHUNK) {
        int k = n - off < DYN_EV_CHG_CHUNK ? n - off : DYN_EV_CHG_CHUNK, r, j;
        ev_stat_calls++;
        ev_stat_changes += (uint64_t)k;
        do {
            r = kevent(lp->backend_fd, c + off, k, out, k, &zero);
        } while (r < 0 && errno == EINTR);
        for (j = 0; j < r; j++)
            if ((out[j].flags & EV_ERROR) && out[j].data)
                kq_failed(lp, &out[j]);
    }
    if (!lp->chg) {
        lp->chg = c;
        lp->chg_cap = cap;
    } else {
        free(c);
    }
}

static void kq_drop(dyn_evloop_t* lp, int fd, int w)
{
    int32_t p = lp->regs[fd].pend[w];
    struct kevent* e = &lp->chg[p - 1];
    struct kevent* last = &lp->chg[--lp->nchg];
    lp->regs[fd].pend[w] = 0;
    if (e != last) {
        *e = *last;
        lp->regs[(int)e->ident].pend[e->filter == EVFILT_WRITE] = p;
    }
    if (lp->nchg == 0)
        kq_unlink(lp);
}

static int kq_queue(dyn_evloop_t* lp, int fd, int w, int add)
{
    dyn_ev_reg* r = &lp->regs[fd];
    int32_t p = r->pend[w];
    int16_t filt = w ? EVFILT_WRITE : EVFILT_READ;
    void* tag = (void*)(uintptr_t)r->gen;
    if (p) {
        struct kevent* e = &lp->chg[p - 1];
        if (!add && (e->flags & EV_ADD) && !r->inkern[w]) {
            kq_drop(lp, fd, w);
            return 0;
        }
        if (add && (e->flags & EV_DELETE) && r->inkern[w] && r->kern_gen[w] == r->gen) {
            kq_drop(lp, fd, w);
            return 0;
        }
        EV_SET(e, (uintptr_t)fd, filt, add ? (EV_ADD | EV_ENABLE) : EV_DELETE, 0, 0, tag);
        return 0;
    }
    if (!add && !r->inkern[w])
        return 0;
    if (!kq_room(lp, lp->nchg + 1))
        {
            int rc = kq_filter(lp->backend_fd, fd, filt, add, tag);
            if (rc == 0) {
                r->inkern[w] = add ? 1 : 0;
                if (add)
                    r->kern_gen[w] = r->gen;
            }
            return rc;
        }
    EV_SET(&lp->chg[lp->nchg], (uintptr_t)fd, filt, add ? (EV_ADD | EV_ENABLE) : EV_DELETE, 0, 0, tag);
    r->pend[w] = ++lp->nchg;
    if (lp->nested && !lp->linked) {
        lp->pend_next = ev_pend_head;
        ev_pend_head = lp;
        lp->linked = 1;
    }
    return 0;
}

static int backend_apply(dyn_evloop_t* lp, int fd, int old, int neu, int retag)
{
    int rc = 0;
    void* tag = (void*)(uintptr_t)lp->regs[fd].gen;
    if ((neu & DYN_EV_READ) != (old & DYN_EV_READ) || (retag && (neu & DYN_EV_READ)))
        rc |= kq_queue(lp, fd, 0, neu & DYN_EV_READ);
    if ((neu & DYN_EV_WRITE) != (old & DYN_EV_WRITE) || (retag && (neu & DYN_EV_WRITE)))
        rc |= kq_queue(lp, fd, 1, neu & DYN_EV_WRITE);
    if ((neu & DYN_EV_VNODE) != (old & DYN_EV_VNODE) || (retag && (neu & DYN_EV_VNODE)))
        rc |= kq_vnode(lp->backend_fd, fd, neu & DYN_EV_VNODE, tag);
    return rc;
}
#elif defined(DYN_EV_EPOLL)
static void ep_unlink(dyn_evloop_t* lp)
{
    dyn_evloop_t** pp = &ev_pend_head;
    if (!lp->linked)
        return;
    while (*pp && *pp != lp)
        pp = &(*pp)->pend_next;
    if (*pp)
        *pp = lp->pend_next;
    lp->pend_next = NULL;
    lp->linked = 0;
}

static int ep_room(dyn_evloop_t* lp, int need)
{
    int nc = lp->dirty_cap ? lp->dirty_cap : 64;
    int* d;
    if (need <= lp->dirty_cap)
        return 1;
    while (nc < need)
        nc *= 2;
    d = (int*)realloc(lp->dirty_fds, (size_t)nc * sizeof(*d));
    if (!d)
        return 0;
    lp->dirty_fds = d;
    lp->dirty_cap = nc;
    return 1;
}

static int ep_apply_now(dyn_evloop_t* lp, int fd)
{
    dyn_ev_reg* r = &lp->regs[fd];
    int old = r->kern_interest;
    int neu = r->interest;
    uint32_t gen = r->gen;
    struct epoll_event ev;
    int op;
    if (old == neu && (neu == 0 || r->kern_gen == gen))
        return 0;
    memset(&ev, 0, sizeof(ev));
    ev.data.u64 = ((uint64_t)gen << 32) | (uint32_t)fd;
    if (neu & DYN_EV_READ)
        ev.events |= EPOLLIN;
    if (neu & DYN_EV_WRITE)
        ev.events |= EPOLLOUT;
    if (!old && neu)
        op = EPOLL_CTL_ADD;
    else if (old && !neu)
        op = EPOLL_CTL_DEL;
    else
        op = EPOLL_CTL_MOD;
    ev_stat_calls++;
    ev_stat_changes++;
    if (epoll_ctl(lp->backend_fd, op, fd, &ev) < 0) {
        if (op == EPOLL_CTL_DEL && (errno == ENOENT || errno == EBADF)) {
            r->kern_interest = 0;
            r->kern_gen = 0;
            return 0;
        }
        if (op == EPOLL_CTL_ADD && errno == EEXIST) {
            if (epoll_ctl(lp->backend_fd, EPOLL_CTL_MOD, fd, &ev) == 0) {
                r->kern_interest = neu;
                r->kern_gen = gen;
                return 0;
            }
        } else if (op == EPOLL_CTL_MOD && errno == ENOENT) {
            if (epoll_ctl(lp->backend_fd, EPOLL_CTL_ADD, fd, &ev) == 0) {
                r->kern_interest = neu;
                r->kern_gen = gen;
                return 0;
            }
        }
        return -1;
    }
    r->kern_interest = neu;
    r->kern_gen = gen;
    return 0;
}

static void ep_flush(dyn_evloop_t* lp)
{
    int i, n = lp->ndirty;
    lp->ndirty = 0;
    ep_unlink(lp);
    for (i = 0; i < n; i++) {
        int fd = lp->dirty_fds[i];
        if (fd >= 0 && fd < lp->cap) {
            lp->regs[fd].dirty = 0;
            (void)ep_apply_now(lp, fd);
        }
    }
}

static int backend_apply(dyn_evloop_t* lp, int fd, int old, int neu, int retag)
{
    dyn_ev_reg* r = &lp->regs[fd];
    (void)old;
    (void)neu;
    (void)retag;
    if (r->dirty)
        return 0;
    if (r->kern_interest == r->interest && (r->interest == 0 || r->kern_gen == r->gen))
        return 0;
    if (!ep_room(lp, lp->ndirty + 1))
        return ep_apply_now(lp, fd);
    lp->dirty_fds[lp->ndirty++] = fd;
    r->dirty = 1;
    if (lp->nested && !lp->linked) {
        lp->pend_next = ev_pend_head;
        ev_pend_head = lp;
        lp->linked = 1;
    }
    return 0;
}
#else
static int backend_apply(dyn_evloop_t* lp, int fd, int old, int neu, int retag)
{
    (void)lp;
    (void)fd;
    (void)old;
    (void)neu;
    (void)retag;
    return 0;
}
#endif

int dyn_evloop_backend_fd(dyn_evloop_t* lp)
{
#ifdef DYN_EV_KQUEUE
    lp->nested = 1;
    if (lp->nchg && !lp->linked) {
        lp->pend_next = ev_pend_head;
        ev_pend_head = lp;
        lp->linked = 1;
    }
#elif defined(DYN_EV_EPOLL)
    lp->nested = 1;
    if (lp->ndirty && !lp->linked) {
        lp->pend_next = ev_pend_head;
        ev_pend_head = lp;
        lp->linked = 1;
    }
#endif
    return lp->backend_fd;
}

static _Thread_local void (*ev_preblock_fn)(void*);
static _Thread_local void* ev_preblock_ud;

void dyn_evloop_set_preblock(void (*fn)(void*), void* ud)
{
    ev_preblock_fn = fn;
    ev_preblock_ud = ud;
}

void dyn_evloop_clear_preblock(void* ud)
{
    if (ev_preblock_ud == ud) {
        ev_preblock_fn = NULL;
        ev_preblock_ud = NULL;
    }
}

void dyn_evloop_flush(dyn_evloop_t* lp)
{
    if (!lp)
        return;
#ifdef DYN_EV_KQUEUE
    if (lp->nchg)
        kq_flush(lp);
#elif defined(DYN_EV_EPOLL)
    if (lp->ndirty)
        ep_flush(lp);
#endif
}

void dyn_evloop_flush_pending(void)
{
    if (ev_preblock_fn)
        ev_preblock_fn(ev_preblock_ud);
#ifdef DYN_EV_KQUEUE
    while (ev_pend_head)
        kq_flush(ev_pend_head);
#elif defined(DYN_EV_EPOLL)
    while (ev_pend_head)
        ep_flush(ev_pend_head);
#endif
}

int dyn_evloop_add(dyn_evloop_t* lp, int fd, int interest, dyn_ev_cb cb,
    void* udata)
{
    int old;
    dyn_ev_cb old_cb;
    void* old_udata;
    uint32_t old_gen;
    if (fd < 0 || reg_ensure(lp, fd) < 0)
        return -1;
#if !defined(DYN_EV_KQUEUE)
    if (interest & DYN_EV_VNODE) {
        errno = ENOTSUP;
        return -1;
    }
#endif
    old = lp->regs[fd].interest;
    old_cb = lp->regs[fd].cb;
    old_udata = lp->regs[fd].udata;
    old_gen = lp->regs[fd].gen;
    lp->regs[fd].cb = cb;
    lp->regs[fd].udata = udata;
    lp->regs[fd].interest = interest;
    if (old || interest)
        lp->regs[fd].gen++;
    if (backend_apply(lp, fd, old, interest, old != 0 && interest != 0) < 0) {
        lp->regs[fd].interest = old;
        lp->regs[fd].cb = old_cb;
        lp->regs[fd].udata = old_udata;
        lp->regs[fd].gen = old_gen;
        return -1;
    }
    if (!old && interest)
        lp->nreg++;
    else if (old && !interest)
        lp->nreg--;
#ifdef DYN_EV_POLL
    if (interest && fd + 1 > lp->hi_fd)
        lp->hi_fd = fd + 1;
    else if (!interest && fd + 1 == lp->hi_fd) {
        while (lp->hi_fd > 0 && !lp->regs[lp->hi_fd - 1].interest)
            lp->hi_fd--;
    }
#endif
    return 0;
}

int dyn_evloop_mod(dyn_evloop_t* lp, int fd, int interest)
{
    int old;
    uint32_t old_gen;
    if (fd < 0 || fd >= lp->cap)
        return -1;
    old = lp->regs[fd].interest;
    if (old == interest)
        return 0;
    old_gen = lp->regs[fd].gen;
    lp->regs[fd].interest = interest;
    if ((old == 0) != (interest == 0))
        lp->regs[fd].gen++;
    if (backend_apply(lp, fd, old, interest, 0) < 0) {
        lp->regs[fd].interest = old;
        lp->regs[fd].gen = old_gen;
        return -1;
    }
    if (!old && interest)
        lp->nreg++;
    else if (old && !interest)
        lp->nreg--;
#ifdef DYN_EV_POLL
    if (interest && fd + 1 > lp->hi_fd)
        lp->hi_fd = fd + 1;
    else if (!interest && fd + 1 == lp->hi_fd) {
        while (lp->hi_fd > 0 && !lp->regs[lp->hi_fd - 1].interest)
            lp->hi_fd--;
    }
#endif
    return 0;
}

int dyn_evloop_del(dyn_evloop_t* lp, int fd)
{
    if (fd < 0 || fd >= lp->cap || !lp->regs[fd].interest)
        return 0;
    return dyn_evloop_mod(lp, fd, 0);
}

int dyn_evloop_forget(dyn_evloop_t* lp, int fd)
{
#ifdef DYN_EV_KQUEUE
    dyn_ev_reg* r;
    if (fd < 0 || fd >= lp->cap)
        return 0;
    r = &lp->regs[fd];
    if (r->interest & DYN_EV_VNODE)
        return dyn_evloop_del(lp, fd);
    if (r->pend[0])
        kq_drop(lp, fd, 0);
    if (r->pend[1])
        kq_drop(lp, fd, 1);
    r->inkern[0] = r->inkern[1] = 0;
    if (r->interest) {
        r->interest = 0;
        r->gen++;
        lp->nreg--;
    }
    return 0;
#elif defined(DYN_EV_EPOLL)
    dyn_ev_reg* r;
    if (fd < 0 || fd >= lp->cap)
        return 0;
    r = &lp->regs[fd];
    r->kern_interest = 0;
    r->kern_gen = 0;
    if (r->interest) {
        r->interest = 0;
        r->gen++;
        lp->nreg--;
    }
    return 0;
#else
    return dyn_evloop_del(lp, fd);
#endif
}

#define DYN_EV_BATCH 512

#if defined(DYN_EV_KQUEUE)
int dyn_evloop_poll(dyn_evloop_t* lp, int timeout_ms)
{
    return dyn_evloop_poll_us(lp, timeout_ms < 0 ? -1 : (int64_t)timeout_ms * 1000);
}

int dyn_evloop_poll_us(dyn_evloop_t* lp, int64_t timeout_us)
{
    struct kevent evs[DYN_EV_BATCH] DYN_IO_SCRATCH;
    struct timespec ts, *pts = NULL;
    int n, i, nch, dispatched = 0;
    int precise;

    lp->timer_fired = 0;
    if (timeout_us >= 0) {
        int64_t sec = timeout_us / 1000000;
        if (sec > 86400LL * 365) {
            ts.tv_sec = (time_t)(86400LL * 365);
            ts.tv_nsec = 0;
        } else {
            ts.tv_sec = (time_t)sec;
            ts.tv_nsec = (long)(timeout_us % 1000000) * 1000L;
        }
        pts = &ts;
    }
    if (__builtin_expect(lp->nchg > DYN_EV_CHG_WAIT, 0))
        kq_flush(lp);
    nch = kq_take(lp);
    precise = timeout_us > 0 && timeout_us < DYN_EV_PRECISE_MAX_US;
    if (__builtin_expect(precise || lp->deadline_armed, 0) && kq_room(lp, nch + 1)) {
        if (precise) {
            EV_SET(&lp->chg[nch], DYN_EV_DEADLINE_IDENT, EVFILT_TIMER, EV_ADD | EV_ENABLE | EV_ONESHOT,
                NOTE_USECONDS | NOTE_CRITICAL, timeout_us, NULL);
            pts = NULL;
        } else {
            EV_SET(&lp->chg[nch], DYN_EV_DEADLINE_IDENT, EVFILT_TIMER, EV_DELETE, 0, 0, NULL);
        }
        nch++;
        lp->deadline_armed = precise;
    }
    ev_stat_calls++;
    ev_stat_changes += (uint64_t)nch;
    n = kevent(lp->backend_fd, lp->chg, nch, evs, DYN_EV_BATCH, pts);
    dyn_wall_tick();
    if (__builtin_expect(n < 0, 0))
        return errno == EINTR ? 0 : -1;
    for (i = 0; i < n; i++) {
        int fd = (int)evs[i].ident;
        int mask = 0;
        uint32_t evgen;
        dyn_ev_reg* r;
        int16_t filt = evs[i].filter;
        uint16_t flags = evs[i].flags;
        if (__builtin_expect(filt == EVFILT_USER, 0)) {
            if (lp->user_cb) {
                lp->user_cb(lp, -1, DYN_EV_READ, lp->user_ud);
                dispatched++;
            }
            continue;
        }
        if (__builtin_expect(filt == EVFILT_TIMER && fd == DYN_EV_DEADLINE_IDENT, 0)) {
            lp->deadline_armed = 0;
            continue;
        }
        if (__builtin_expect((flags & EV_ERROR) != 0, 0)) {
            if (evs[i].data)
                kq_failed(lp, &evs[i]);
            continue;
        }
        if (__builtin_expect(fd == DYN_EV_TIMER_IDENT, 0)) {
            lp->timer_fired = 1;
            continue;
        }
        if (__builtin_expect(fd < 0 || fd >= lp->cap, 0))
            continue;
        r = &lp->regs[fd];
        evgen = (uint32_t)(uintptr_t)evs[i].udata;
        if (__builtin_expect(!r->interest || !r->cb || evgen != r->gen, 0))
            continue;
        if (filt == EVFILT_READ)
            mask = DYN_EV_READ;
        else if (filt == EVFILT_WRITE)
            mask = DYN_EV_WRITE;
        else if (filt == EVFILT_VNODE)
            mask = DYN_EV_VNODE;
        if (__builtin_expect((flags & EV_EOF) && filt != EVFILT_VNODE, 0))
            mask |= DYN_EV_ERROR;
        r->cb(lp, fd, mask, r->udata);
        dispatched++;
    }
    return dispatched;
}
#elif defined(DYN_EV_EPOLL)
static _Thread_local int ep_no_pwait2;

static int ep_wait_us(int efd, struct epoll_event* evs, int64_t us)
{
#ifdef SYS_epoll_pwait2
    if (us > 0 && us % 1000 && !ep_no_pwait2) {
        struct timespec ts;
        int n;
        ts.tv_sec = (time_t)(us / 1000000);
        ts.tv_nsec = (long)(us % 1000000) * 1000L;
        n = (int)syscall(SYS_epoll_pwait2, efd, evs, DYN_EV_BATCH, &ts, NULL, (size_t)8);
        if (n >= 0 || (errno != ENOSYS && errno != EPERM))
            return n;
        ep_no_pwait2 = 1;
    }
#endif
    return epoll_wait(efd, evs, DYN_EV_BATCH, us < 0 ? -1 : us >= (int64_t)INT_MAX * 1000 ? INT_MAX : (int)((us + 999) / 1000));
}

int dyn_evloop_poll(dyn_evloop_t* lp, int timeout_ms)
{
    return dyn_evloop_poll_us(lp, timeout_ms < 0 ? -1 : (int64_t)timeout_ms * 1000);
}

int dyn_evloop_poll_us(dyn_evloop_t* lp, int64_t timeout_us)
{
    struct epoll_event evs[DYN_EV_BATCH] DYN_IO_SCRATCH;
    int n, i, dispatched = 0;

    lp->timer_fired = 0;
    if (lp->ndirty)
        ep_flush(lp);
    ev_stat_calls++;
    n = ep_wait_us(lp->backend_fd, evs, timeout_us);
    dyn_wall_tick();
    if (n < 0)
        return errno == EINTR ? 0 : -1;
    for (i = 0; i < n; i++) {
        int fd = (int)(uint32_t)evs[i].data.u64;
        uint32_t evgen = (uint32_t)(evs[i].data.u64 >> 32);
        int mask = 0;
        dyn_ev_reg* r;
        if (__builtin_expect(fd >= 0 && fd == lp->timer_fd, 0)) {
            uint64_t ticks;
            ssize_t rr;
            lp->timer_fired = 1;
            do {
                rr = read(lp->timer_fd, &ticks, sizeof(ticks));
            } while (rr == (ssize_t)sizeof(ticks) || (rr < 0 && errno == EINTR));
            continue;
        }
        if (__builtin_expect(fd < 0 || fd >= lp->cap, 0))
            continue;
        r = &lp->regs[fd];
        if (__builtin_expect(!r->interest || !r->cb || evgen != r->gen, 0))
            continue;
        if (evs[i].events & (EPOLLIN | EPOLLHUP))
            mask |= DYN_EV_READ;
        if (evs[i].events & EPOLLOUT)
            mask |= DYN_EV_WRITE;
        if (evs[i].events & (EPOLLERR | EPOLLHUP))
            mask |= DYN_EV_ERROR;
        r->cb(lp, fd, mask, r->udata);
        dispatched++;
    }
    return dispatched;
}
#else
int dyn_evloop_poll_us(dyn_evloop_t* lp, int64_t timeout_us)
{
    return dyn_evloop_poll(lp, timeout_us < 0 ? -1 : timeout_us >= (int64_t)INT_MAX * 1000 ? INT_MAX : (int)((timeout_us + 999) / 1000));
}

int dyn_evloop_poll(dyn_evloop_t* lp, int timeout_ms)
{
    int i, nfds = 0, n, dispatched = 0;

    lp->timer_fired = 0;
    if (lp->pfds_cap < lp->hi_fd) {
        struct pollfd* np = (struct pollfd*)realloc(lp->pfds, (size_t)lp->hi_fd * sizeof(*np));
        uint32_t* ng;
        if (np)
            lp->pfds = np;
        ng = (uint32_t*)realloc(lp->pgens, (size_t)lp->hi_fd * sizeof(*ng));
        if (ng)
            lp->pgens = ng;
        if (!np || !ng)
            return -1;
        lp->pfds_cap = lp->hi_fd;
    }
    for (i = 0; i < lp->hi_fd; i++) {
        if (!lp->regs[i].interest)
            continue;
        lp->pfds[nfds].fd = i;
        lp->pfds[nfds].events = 0;
        lp->pfds[nfds].revents = 0;
        lp->pgens[nfds] = lp->regs[i].gen;
        if (lp->regs[i].interest & DYN_EV_READ)
            lp->pfds[nfds].events |= POLLIN;
        if (lp->regs[i].interest & DYN_EV_WRITE)
            lp->pfds[nfds].events |= POLLOUT;
        nfds++;
    }
    ev_stat_calls++;
    n = poll(lp->pfds, (nfds_t)nfds, timeout_ms);
    dyn_wall_tick();
    if (n < 0)
        return errno == EINTR ? 0 : -1;
    for (i = 0; i < nfds && dispatched < n; i++) {
        int fd = lp->pfds[i].fd;
        short re = lp->pfds[i].revents;
        int mask = 0;
        dyn_ev_reg* r;
        if (!re)
            continue;
        if (fd < 0 || fd >= lp->cap)
            continue;
        r = &lp->regs[fd];
        if (!r->interest || !r->cb || lp->pgens[i] != r->gen)
            continue;
        if (re & (POLLIN | POLLHUP))
            mask |= DYN_EV_READ;
        if (re & POLLOUT)
            mask |= DYN_EV_WRITE;
        if (re & (POLLERR | POLLHUP | POLLNVAL))
            mask |= DYN_EV_ERROR;
        r->cb(lp, fd, mask, r->udata);
        dispatched++;
    }
    return dispatched;
}
#endif

#endif
