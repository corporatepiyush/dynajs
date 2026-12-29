#include <stdio.h>
#include "core/dyn-common.h"
#include "dyna-aio.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_IO_URING) && defined(__linux__)

#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <sys/un.h>
#include <fcntl.h>
#include <sys/timerfd.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <liburing.h>
#include "core/dyn-pool.h"
#include "core/dyn-timer.h"
#include "dyna-evloop.h"
#include "dyna-aio-hold.h"
#include "core/dyn-sat.h"
#ifdef CONFIG_TLS
#include "dyna-tls.h"
#endif

#define URING_ENTRIES 8192
#ifndef URING_NBUFS
#define URING_NBUFS 256
#endif
#ifndef URING_BUFSZ
#define URING_BUFSZ 65536
#endif
#define URING_BGID 1

enum { UOP_ACCEPT = 0,
    UOP_RECV = 1,
    UOP_SEND = 2,
    UOP_CLOSE = 3,
    UOP_TIMER = 4,
    UOP_RECVFROM = 5,
    UOP_WATCH = 6,
    UOP_CONNECT = 7 };
#define UD_GEN_MASK 0x1fffffffu
#define UD(fd, op, gen) (((uint64_t)(unsigned)(fd) << 10) | ((uint64_t)((gen) & UD_GEN_MASK) << 30) | (unsigned)(op))
#define UD_FD(ud) ((int)(((ud) >> 10) & 0xfffffu))
#define UD_OP(ud) ((int)((ud) & 7))
#define UD_BACKOFF (1ULL << 3)
// a NOP completion that drains held input instead of a socket read
#define UD_KICK (1ULL << 4)
// cap held bytes per cancelled socket independently of the provided-buffer ring size
#ifndef URING_HELD_MAX
#define URING_HELD_MAX (1024u * 1024u)
#endif
#define URING_ACCEPT_BACKOFF_MS 250
#define UD_GEN(ud) ((uint32_t)(((ud) >> 30) & UD_GEN_MASK))

// input a cancelled recv had already taken from the socket; owned by the fd slot until popped by the kick
typedef struct uaio_held {
    struct uaio_held* next;
    size_t n;
    uint8_t d[];
} uaio_held_t;

static void uaio_held_free(uaio_held_t* h);

typedef struct {
    dyn_aio_cb r_cb;
    void* r_udata;
    uint8_t r_op;
    uint8_t r_multishot;
    uint8_t r_kick;
    uint32_t r_gen;
    uint32_t r_gen0;
    int held_err;
    size_t held_n;
    ino_t keep_ino;
    uaio_held_t *held, *held_tail;
    void* r_msg;
    struct uaio_wnode* w_cur;
    struct uaio_wnode *w_qhead, *w_qtail;
    size_t w_queued;
    dyn_aio_hold_t hold;
    uint32_t life;
#ifdef CONFIG_TLS
    dyn_tls_conn_t* tls;
    dyn_aio_cb tls_hs_cb;
    void* tls_hs_udata;
    uint8_t tls_up;
#endif
} uaio_fd_t;

typedef struct {
    struct msghdr mh;
    struct iovec iov;
    struct sockaddr_storage ss;
} uaio_dgram_t;

#define WNODE_BIT (1ULL << 63)

enum { UW_SEND = 1,
    UW_FILE = 2 };
enum { US_NONE = 0,
    US_IN = 1,
    US_OUT = 2 };

// Queued or in-flight write op (calloc): freed by uaio_wnode_done, or by the CQE handler when dead is set
typedef struct uaio_wnode {
    struct uaio_wnode* next;
    uint8_t kind;
    uint8_t step;
    uint8_t eof;
    // dead: fd closed while the op was in the ring; cb is NULLed and called once with -ECONNRESET, the CQE handler frees w
    uint8_t dead;
    int fd;
    dyn_aio_cb cb;
    void* udata;
    // buf: owned for UW_SEND; in_fd and pp are owned by file ops; uaio_wnode_free_res releases them
    uint8_t* buf;
    size_t len, off;
    int in_fd;
    int pp[2];
    off_t rem;
    size_t pipe_cap;
    size_t in_pipe;
    size_t sent;
} uaio_wnode_t;
#define DISK_BIT (1ULL << 62)

#define POOL_BIT (1ULL << 61)
#define CONN_BIT (1ULL << 60)
#define EVL_BIT (1ULL << 59)
#define URING_TASK_WORK_PASSES 8u
typedef struct {
    dyn_aio_cb cb;
    void* udata;
    char* path;
    char path_buf[128];
} uaio_disk_t;

static void uaio_disk_free(uaio_disk_t* dc)
{
    if (dc->path && dc->path != dc->path_buf)
        free(dc->path);
    free(dc);
}
typedef struct uaio_conn {
    struct sockaddr_storage sa;
    socklen_t salen;
    int fd;
    uint32_t gen;
    dyn_aio_cb cb;
    void* udata;
    // every pending connect is on a->conns until its completion frees it: the ring alone does not keep it reachable
    struct uaio_conn *next, *prev;
} uaio_conn_t;

struct dyn_aio {
    struct io_uring ring;
    struct io_uring_buf_ring* br;
    unsigned char* buf_base;
    unsigned nbufs, bufsz;
    int evfd;
    int tfd;
    unsigned tick_ms;
    uint8_t timer_armed;
    uint64_t tick_buf;
    struct uaio_conn* conns;
    struct dyn_evloop* evl;
    struct dyn_evloop* outer;
    uaio_fd_t* fds;
    int cap;
    size_t inflight;
    size_t total_w_queued;
    size_t max_total_w_queued;
    dyn_pool_t* pool;
    dyn_pool_chan_t* chan;
    int hold_head;
    void (*after_fn)(dyn_aio_t* a);
    uint8_t corked;
    uint8_t ring_wait;
    uint8_t evl_hot;
    uint8_t evfd_sticky;
    struct __kernel_timespec accept_backoff;
};

static int uaio_fd_ensure(dyn_aio_t* a, int fd)
{
    int nc;
    uaio_fd_t* nf;
    if (fd < 0 || (unsigned)fd >= (1u << 20))
        return -1;
    if (fd < a->cap)
        return 0;
    nc = a->cap ? a->cap * 2 : 256;
    while (nc <= fd)
        nc *= 2;
    nf = (uaio_fd_t*)realloc(a->fds, (size_t)nc * sizeof(*nf));
    if (!nf)
        return -1;
    memset(nf + a->cap, 0, (size_t)(nc - a->cap) * sizeof(*nf));
    a->fds = nf;
    a->cap = nc;
    return 0;
}

static int uaio_pool_ready(dyn_aio_t* a);
static int uaio_arm_timer(dyn_aio_t* a);
static void uaio_keep_ticking(dyn_aio_t* a);
static void uaio_cand_done(dyn_aio_t* a, int res, const uint8_t* buf,
    unsigned n, void* ud);

static void uaio_preblock(void* ud);

static struct io_uring_sqe* uaio_sqe(dyn_aio_t* a)
{
    struct io_uring_sqe* sqe = io_uring_get_sqe(&a->ring);
    if (!sqe) {
        io_uring_submit(&a->ring);
        sqe = io_uring_get_sqe(&a->ring);
    }
    return sqe;
}

static void uaio_recycle(dyn_aio_t* a, int bid)
{
    io_uring_buf_ring_add(a->br, a->buf_base + (size_t)bid * a->bufsz, a->bufsz,
        bid, io_uring_buf_ring_mask(a->nbufs), 0);
    io_uring_buf_ring_advance(a->br, 1);
}

static void uaio_wnode_free_res(uaio_wnode_t* w)
{
    if (w->kind == UW_SEND) {
        free(w->buf);
        w->buf = NULL;
    } else {
        if (w->in_fd >= 0) {
            close(w->in_fd);
            w->in_fd = -1;
        }
        if (w->pp[0] >= 0) {
            close(w->pp[0]);
            w->pp[0] = -1;
        }
        if (w->pp[1] >= 0) {
            close(w->pp[1]);
            w->pp[1] = -1;
        }
    }
}

static int uaio_pipe_open(uaio_wnode_t* w)
{
    int fds[2];

    if (dyn_pipe_cloexec(fds) < 0)
        return -1;
    dyn_fd_set_nonblock(fds[0]);
    dyn_fd_set_nonblock(fds[1]);
    w->pp[0] = fds[0];
    w->pp[1] = fds[1];
    w->pipe_cap = 64 * 1024;
#ifdef F_SETPIPE_SZ
    {
        long cap;
        (void)fcntl(fds[1], F_SETPIPE_SZ, 1 << 20);
        cap = fcntl(fds[1], F_GETPIPE_SZ);
        if (cap > 0)
            w->pipe_cap = (size_t)cap;
    }
#endif
    if (w->pipe_cap > (1u << 20))
        w->pipe_cap = 1u << 20;
    return 0;
}

static inline void uaio_queued_add(dyn_aio_t* a, uaio_fd_t* s, size_t n)
{
    s->w_queued += n;
    a->total_w_queued += n;
}

static inline void uaio_queued_sub(dyn_aio_t* a, uaio_fd_t* s, size_t n)
{
    s->w_queued = s->w_queued >= n ? s->w_queued - n : 0;
    a->total_w_queued = a->total_w_queued >= n ? a->total_w_queued - n : 0;
}

#define DYN_AIO_DEFAULT_MAX_QUEUED (256u * 1024u * 1024u)

static inline int uaio_would_exceed_cap(const dyn_aio_t* a, size_t add)
{
    return a->max_total_w_queued > 0 && a->total_w_queued > 0
        && (a->total_w_queued > a->max_total_w_queued
            || add > a->max_total_w_queued - a->total_w_queued);
}

static inline int uaio_would_exceed_cap2(const dyn_aio_t* a, size_t h, size_t b)
{
    if (a->max_total_w_queued == 0 || a->total_w_queued == 0)
        return 0;
    if (a->total_w_queued > a->max_total_w_queued)
        return 1;
    size_t rem = a->max_total_w_queued - a->total_w_queued;
    return h > rem || b > rem - h;
}

static void uaio_wnode_done(dyn_aio_t* a, int fd, uaio_wnode_t* w, int result)
{
    dyn_aio_cb cb = w->cb;
    void* u = w->udata;

    if (fd >= 0 && fd < a->cap && a->fds[fd].w_cur == w) {
        size_t rem = w->kind == UW_SEND ? w->len - w->off : (size_t)w->rem + w->in_pipe;
        if (rem)
            uaio_queued_sub(a, &a->fds[fd], rem);
        a->fds[fd].w_cur = NULL;
    }
    uaio_wnode_free_res(w);
    free(w);
    if (a->inflight)
        a->inflight--;
    if (cb)
        cb(a, result, NULL, 0, u);
}

static void uaio_wq_pump(dyn_aio_t* a, int fd)
{
    for (;;) {
        uaio_fd_t* s;
        uaio_wnode_t* w;
        struct io_uring_sqe* sqe;

        if (fd < 0 || fd >= a->cap)
            return;
        s = &a->fds[fd];
        if (s->w_cur || !s->w_qhead)
            return;
        w = s->w_qhead;
        s->w_qhead = w->next;
        if (!s->w_qhead)
            s->w_qtail = NULL;
        w->next = NULL;
        s->w_cur = w;
        sqe = uaio_sqe(a);
        if (!sqe) {
            uaio_wnode_done(a, fd, w, -EAGAIN);
            continue;
        }
        if (w->kind == UW_SEND)
            io_uring_prep_send(sqe, fd, w->buf + w->off, w->len - w->off,
                MSG_NOSIGNAL);
        else {
            w->step = US_IN;
            io_uring_prep_splice(sqe, w->in_fd, w->off, w->pp[1], -1,
                w->rem < (off_t)w->pipe_cap
                    ? (unsigned)w->rem
                    : (unsigned)w->pipe_cap,
                SPLICE_F_MOVE);
        }
        io_uring_sqe_set_data64(sqe, (uint64_t)(uintptr_t)w | WNODE_BIT);
        return;
    }
}

static void uaio_evl_service(dyn_aio_t* a)
{
    a->evl_hot = dyn_evloop_poll(a->evl, 0) > 0;
}

static void uaio_on_user_loop(dyn_evloop_t* lp, int fd, int events, void* udata)
{
    (void)lp;
    (void)fd;
    (void)events;
    uaio_evl_service((dyn_aio_t*)udata);
}

static void uaio_evl_arm(dyn_aio_t* a)
{
    struct io_uring_sqe* sqe = uaio_sqe(a);
    if (!sqe)
        return;
    io_uring_prep_poll_multishot(sqe, dyn_evloop_backend_fd(a->evl), POLLIN);
    io_uring_sqe_set_data64(sqe, EVL_BIT);
}

static void uaio_on_ring_signal(dyn_evloop_t* lp, int fd, int events, void* udata)
{
    uint64_t v;
    ssize_t rd = read(fd, &v, sizeof(v));
    (void)rd;
    (void)lp;
    (void)events;
    (void)udata;
}

#define URING_MIN_ENTRIES 64u
#define URING_RECLAIM_TRIES 40

int dyn_uring_ring_open(struct io_uring* ring, unsigned want_entries,
    const unsigned* flag_sets, unsigned n_flag_sets)
{
    unsigned entries, f, wait;
    int rc = -EINVAL;
    for (wait = 0; wait <= URING_RECLAIM_TRIES; wait++) {
        for (entries = want_entries; entries >= URING_MIN_ENTRIES; entries /= 2) {
            for (f = 0; f < n_flag_sets; f++) {
                struct io_uring_params p;
                memset(&p, 0, sizeof(p));
                p.flags = flag_sets[f];
                rc = io_uring_queue_init_params(entries, ring, &p);
                if (rc == 0)
                    return 0;
                if (rc == -ENOMEM)
                    break;
            }
            if (rc != -ENOMEM)
                return rc;
        }
        poll(NULL, 0, 5);
    }
    return rc;
}

/* Probe for kernels missing 04fe9aeb4f3c (sticky IO_EVENTFD_OP_SIGNAL_BIT under DEFER_TASKRUN). */
static int uaio_evfd_sticky_state;

static int uaio_poll_eintr(struct pollfd* pfd, int timeout_ms)
{
    int pr;
    do {
        pr = poll(pfd, 1, timeout_ms);
    } while (pr < 0 && errno == EINTR);
    return pr;
}

static int uaio_probe_evfd_sticky(void)
{
    int st = __atomic_load_n(&uaio_evfd_sticky_state, __ATOMIC_ACQUIRE);
    struct io_uring r;
    struct io_uring_params p;
    int efd = -1, pp[2] = { -1, -1 }, ring_ok = 0, detected = 0;

    if (st != 0)
        return st == 2;
    memset(&p, 0, sizeof(p));
    p.flags = IORING_SETUP_SINGLE_ISSUER | IORING_SETUP_DEFER_TASKRUN | IORING_SETUP_TASKRUN_FLAG;
    if (io_uring_queue_init_params(8, &r, &p) < 0)
        return 0;
    ring_ok = 1;
    efd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (efd < 0 || dyn_pipe_cloexec(pp) < 0)
        goto out;
    dyn_fd_set_nonblock(pp[0]);
    dyn_fd_set_nonblock(pp[1]);
    if (io_uring_register_eventfd(&r, efd) < 0)
        goto out;

    {
        struct io_uring_sqe* sqe = io_uring_get_sqe(&r);
        struct pollfd pfd;
        uint64_t v = 0;
        char b = 'x';
        int pr;

        if (!sqe)
            goto out;
        io_uring_prep_poll_add(sqe, pp[0], POLLIN);
        if (io_uring_submit(&r) < 0 || write(pp[1], &b, 1) != 1)
            goto out;
        pfd.fd = efd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (uaio_poll_eintr(&pfd, 100) != 1)
            goto out;
        while (read(efd, &v, sizeof(v)) > 0) {
        }
        (void)io_uring_get_events(&r);
        io_uring_cq_advance(&r, io_uring_cq_ready(&r));
        if (read(pp[0], &b, 1) != 1)
            goto out;
        while (read(efd, &v, sizeof(v)) > 0) {
        }

        sqe = io_uring_get_sqe(&r);
        if (!sqe)
            goto out;
        io_uring_prep_poll_add(sqe, pp[0], POLLIN);
        if (io_uring_submit(&r) < 0 || write(pp[1], &b, 1) != 1)
            goto out;
        pfd.revents = 0;
        pr = uaio_poll_eintr(&pfd, 100);
        if (pr == 1)
            detected = 1;
        else if (pr == 0 && (IO_URING_READ_ONCE(*r.sq.kflags) & IORING_SQ_TASKRUN))
            detected = 2;
    }

out:
    if (pp[0] >= 0)
        close(pp[0]);
    if (pp[1] >= 0)
        close(pp[1]);
    if (efd >= 0)
        close(efd);
    if (ring_ok)
        io_uring_queue_exit(&r);
    if (detected != 0)
        __atomic_store_n(&uaio_evfd_sticky_state, detected, __ATOMIC_RELEASE);
    return detected == 2;
}

static void uaio_rearm_evfd(dyn_aio_t* a)
{
    if (!a->evfd_sticky || a->evfd < 0)
        return;
    (void)io_uring_unregister_eventfd(&a->ring);
    if (io_uring_register_eventfd(&a->ring, a->evfd) < 0)
        return;
    if (io_uring_cq_ready(&a->ring)
        || (IO_URING_READ_ONCE(*a->ring.sq.kflags) & IORING_SQ_TASKRUN)) {
        uint64_t one = 1;
        ssize_t wr = write(a->evfd, &one, sizeof(one));
        (void)wr;
    }
}

dyn_aio_t* dyn_aio_new(unsigned entries, unsigned disk_workers)
{
    static const unsigned ring_flag_sets[] = { IORING_SETUP_SINGLE_ISSUER | IORING_SETUP_DEFER_TASKRUN | IORING_SETUP_TASKRUN_FLAG, IORING_SETUP_SINGLE_ISSUER, 0 };
    dyn_aio_t* a = (dyn_aio_t*)calloc(1, sizeof(*a));
    unsigned i, attempt;
    int ret = 0;
    (void)entries;
    (void)disk_workers;
    if (!a)
        return NULL;
    a->nbufs = URING_NBUFS;
    a->bufsz = URING_BUFSZ;
    a->max_total_w_queued = DYN_AIO_DEFAULT_MAX_QUEUED;

    a->buf_base = (unsigned char*)malloc((size_t)a->nbufs * a->bufsz);
    for (attempt = 0;; attempt++) {
        if (dyn_uring_ring_open(&a->ring, URING_ENTRIES, ring_flag_sets,
                (unsigned)(sizeof(ring_flag_sets) / sizeof(ring_flag_sets[0])))
            < 0) {
            free(a->buf_base);
            free(a);
            return NULL;
        }
        ret = 0;
        a->br = a->buf_base ? io_uring_setup_buf_ring(&a->ring, a->nbufs, URING_BGID, 0, &ret)
                            : NULL;
        if (a->br || !a->buf_base || ret != -ENOMEM || attempt >= URING_RECLAIM_TRIES)
            break;
        io_uring_queue_exit(&a->ring);
        poll(NULL, 0, 5);
    }
    a->evl = dyn_evloop_new();
    a->outer = dyn_evloop_new();
    a->tfd = -1;
    a->hold_head = -1;
    a->evfd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (!a->buf_base || !a->br || !a->evl || !a->outer || a->evfd < 0 || io_uring_register_eventfd(&a->ring, a->evfd) < 0) {
        if (a->br)
            io_uring_free_buf_ring(&a->ring, a->br, a->nbufs, URING_BGID);
        if (a->tfd >= 0)
            close(a->tfd);
        if (a->evfd >= 0)
            close(a->evfd);
        if (a->outer)
            dyn_evloop_free(a->outer);
        if (a->evl)
            dyn_evloop_free(a->evl);
        free(a->buf_base);
        io_uring_queue_exit(&a->ring);
        free(a);
        return NULL;
    }
    for (i = 0; i < a->nbufs; i++)
        io_uring_buf_ring_add(a->br, a->buf_base + (size_t)i * a->bufsz, a->bufsz,
            (int)i, io_uring_buf_ring_mask(a->nbufs), (int)i);
    io_uring_buf_ring_advance(a->br, a->nbufs);
    a->ring_wait = (a->ring.flags & IORING_SETUP_DEFER_TASKRUN) && (a->ring.features & IORING_FEAT_EXT_ARG);
    if (a->ring.flags & IORING_SETUP_DEFER_TASKRUN)
        a->evfd_sticky = (uint8_t)uaio_probe_evfd_sticky();
    if (a->ring_wait)
        uaio_evl_arm(a);
    if (dyn_evloop_add(a->outer, a->evfd, DYN_EV_READ, uaio_on_ring_signal, a) < 0
        || dyn_evloop_add(a->outer, dyn_evloop_backend_fd(a->evl), DYN_EV_READ, uaio_on_user_loop, a) < 0) {
        dyn_aio_free(a);
        return NULL;
    }
    dyn_evloop_flush(a->outer);
    dyn_evloop_set_preblock(uaio_preblock, a);
    return a;
}

static void uaio_wq_destroy(dyn_aio_t* a)
{
    int fd;
    if (!a->fds)
        return;
    for (fd = 0; fd < a->cap; fd++) {
        uaio_wnode_t *q = a->fds[fd].w_qhead, *n;
        if (a->fds[fd].w_cur) {
            uaio_wnode_free_res(a->fds[fd].w_cur);
            free(a->fds[fd].w_cur);
        }
        while (q) {
            n = q->next;
            uaio_wnode_free_res(q);
            free(q);
            q = n;
        }
        free(a->fds[fd].r_msg);
        a->fds[fd].r_msg = NULL;
        dyn_aio_hold_release(&a->fds[fd].hold);
    }
}

// At teardown no completion will be dispatched again: cancel everything, then free what only a completion frees
static void uaio_reap_at_free(dyn_aio_t* a)
{
    struct io_uring_sqe* sqe = io_uring_get_sqe(&a->ring);
    struct io_uring_cqe* cqe;
    unsigned head;

    if (sqe) {
        io_uring_prep_cancel64(sqe, 0, IORING_ASYNC_CANCEL_ANY);
        io_uring_sqe_set_data64(sqe, UD(0, UOP_CLOSE, 0));
    }
    io_uring_submit_and_get_events(&a->ring);
    io_uring_for_each_cqe(&a->ring, head, cqe)
    {
        uint64_t ud = io_uring_cqe_get_data64(cqe);
        if ((ud & (EVL_BIT | POOL_BIT | DISK_BIT | CONN_BIT)) || !(ud & WNODE_BIT))
            continue;
        uaio_wnode_t* w = (uaio_wnode_t*)(uintptr_t)(ud & ~WNODE_BIT);
        if (w->dead) {
            uaio_wnode_free_res(w);
            free(w);
        }
    }
    while (a->conns) {
        uaio_conn_t* cc = a->conns;
        a->conns = cc->next;
        if (cc->cb == uaio_cand_done)
            free(cc->udata);
        free(cc);
    }
}

static void uaio_job_drop(dyn_pool_fn done, void* arg);

void dyn_aio_free(dyn_aio_t* a)
{
    if (!a)
        return;
    dyn_evloop_clear_preblock(a);
    if (io_uring_sq_ready(&a->ring))
        io_uring_submit(&a->ring);
    if (a->chan)
        dyn_pool_chan_free_drop(a->chan, uaio_job_drop);
    if (a->pool)
        dyn_pool_shared_release(a->pool);
    uaio_reap_at_free(a);
    if (a->br)
        io_uring_free_buf_ring(&a->ring, a->br, a->nbufs, URING_BGID);
    if (a->tfd >= 0)
        close(a->tfd);
    if (a->evfd >= 0)
        close(a->evfd);
    free(a->buf_base);
    io_uring_queue_exit(&a->ring);
    if (a->outer)
        dyn_evloop_free(a->outer);
    if (a->evl)
        dyn_evloop_free(a->evl);
    uaio_wq_destroy(a);
    dyn_aio_hold_pool_drain();
    for (int fd = 0; fd < a->cap; fd++)
        uaio_held_free(a->fds[fd].held);
    free(a->fds);
    free(a);
}

typedef struct {
    dyn_aio_t* aio;
    void (*work)(void*);
    void (*done)(void*);
    void* arg;
} uaio_offload_t;

static void uaio_offload_work(void* p)
{
    uaio_offload_t* j = (uaio_offload_t*)p;
    if (j->work)
        j->work(j->arg);
}

static void uaio_offload_done(void* p)
{
    uaio_offload_t* j = (uaio_offload_t*)p;
    if (j->aio->inflight)
        j->aio->inflight--;
    if (j->done)
        j->done(j->arg);
    free(j);
}

static void uaio_job_drop(dyn_pool_fn done, void* arg)
{
    if (done == uaio_offload_done)
        free(arg);
}

int dyn_aio_offload_cpu(dyn_aio_t* a, void (*work)(void*), void (*done)(void*),
    void* arg)
{
    uaio_offload_t* j;
    if (!a || uaio_pool_ready(a) != 0)
        return -1;
    j = (uaio_offload_t*)calloc(1, sizeof(*j));
    if (!j)
        return -1;
    j->aio = a;
    j->work = work;
    j->done = done;
    j->arg = arg;
    if (dyn_pool_submit_cpu(a->chan, uaio_offload_work, uaio_offload_done, j) != 0) {
        free(j);
        return -1;
    }
    a->inflight++;
    return 0;
}

int dyn_aio_offload(dyn_aio_t* a, void (*work)(void*), void (*done)(void*),
    void* arg)
{
    uaio_offload_t* j;
    if (!a)
        return -1;
    j = (uaio_offload_t*)calloc(1, sizeof(*j));
    if (!j) {
        if (work)
            work(arg);
        if (done)
            done(arg);
        return 1;
    }
    j->aio = a;
    j->work = work;
    j->done = done;
    j->arg = arg;
    a->inflight++;
    if (uaio_pool_ready(a) == 0 && dyn_pool_submit(a->chan, uaio_offload_work, uaio_offload_done, j) == 0)
        return 0;
    uaio_offload_work(j);
    uaio_offload_done(j);
    return 1;
}

int dyn_aio_backend_fd(const dyn_aio_t* a) { return dyn_evloop_backend_fd(a->outer); }
size_t dyn_aio_inflight(const dyn_aio_t* a) { return a->inflight; }

static void uaio_held_free(uaio_held_t* h)
{
    while (h) {
        uaio_held_t* n = h->next;
        free(h);
        h = n;
    }
}

static int uaio_held_any(const uaio_fd_t* s)
{
    if (s->held || s->held_err)
        return 1;
#ifdef CONFIG_TLS
    return s->tls && s->tls_up && dyn_tls_pending(s->tls);
#else
    return 0;
#endif
}

static void uaio_arm_socket(struct io_uring_sqe* sqe, const uaio_fd_t* s, int fd)
{
    if (s->r_multishot)
        io_uring_prep_recv_multishot(sqe, fd, NULL, 0, 0);
    else
        io_uring_prep_recv(sqe, fd, NULL, 0, 0);
    sqe->flags |= IOSQE_BUFFER_SELECT;
    sqe->buf_group = URING_BGID;
    io_uring_sqe_set_data64(sqe, UD(fd, UOP_RECV, s->r_gen));
}

static void uaio_prep_recv(struct io_uring_sqe* sqe, uaio_fd_t* s, int fd)
{
    s->r_kick = (uint8_t)uaio_held_any(s);
    if (s->r_kick) {
        io_uring_prep_nop(sqe);
        io_uring_sqe_set_data64(sqe, UD(fd, UOP_RECV, s->r_gen) | UD_KICK);
        return;
    }
    uaio_arm_socket(sqe, s, fd);
}

static void uaio_rearm_recv(dyn_aio_t* a, int fd, int multishot)
{
    struct io_uring_sqe* sqe = uaio_sqe(a);
    uaio_fd_t* s;
    if (!sqe)
        return;
    s = &a->fds[fd];
    s->r_gen = (s->r_gen + 1) & UD_GEN_MASK;
    s->r_multishot = (uint8_t)multishot;
    uaio_prep_recv(sqe, s, fd);
}

// the socket a cancelled recv was reading; what that recv already took is kept only for it
static void uaio_keep_mark(uaio_fd_t* s, int fd)
{
    struct stat st;
    s->keep_ino = fstat(fd, &st) ? 0 : st.st_ino;
}

// Keeps what a cancelled recv took from a socket that is still the same one, so a later reader gets it
static void uaio_keep(dyn_aio_t* a, int fd, const struct io_uring_cqe* cqe)
{
    uaio_fd_t* s = &a->fds[fd];
    uint32_t age = (s->r_gen - UD_GEN(io_uring_cqe_get_data64(cqe))) & UD_GEN_MASK;
    struct stat st;
    uaio_held_t* h;
    int res = cqe->res;
    if (s->held_err || !s->keep_ino || age > ((s->r_gen - s->r_gen0) & UD_GEN_MASK) || fstat(fd, &st) || st.st_ino != s->keep_ino)
        return;
    if (res <= 0) {
        if (res < 0 && res != -ECANCELED && res != -ENOBUFS && res != -EAGAIN && res != -EINTR)
            s->held_err = res;
        return;
    }
    if (!(cqe->flags & IORING_CQE_F_BUFFER))
        return;
    if ((size_t)res > URING_HELD_MAX - s->held_n) {
        s->held_err = -ENOBUFS;
        return;
    }
    h = (uaio_held_t*)malloc(sizeof *h + (size_t)res);
    if (!h) {
        s->held_err = -ENOMEM;
        return;
    }
    h->next = NULL;
    h->n = (size_t)res;
    memcpy(h->d, a->buf_base + (size_t)(cqe->flags >> IORING_CQE_BUFFER_SHIFT) * a->bufsz, (size_t)res);
    if (s->held)
        s->held_tail->next = h;
    else
        s->held = h;
    s->held_tail = h;
    s->held_n += (size_t)res;
}

static void uaio_cancel_recv_op(dyn_aio_t* a, int fd, uint64_t ud)
{
    struct io_uring_sqe* sqe = uaio_sqe(a);
    if (sqe) {
        io_uring_prep_cancel64(sqe, ud, 0);
        io_uring_sqe_set_data64(sqe, UD(fd, UOP_CLOSE, 0));
    }
}

static int uaio_arm_recvfrom(dyn_aio_t* a, int fd)
{
    struct io_uring_sqe* sqe;
    uaio_fd_t* s;
    uaio_dgram_t* dg;

    if (fd < 0 || fd >= a->cap)
        return -1;
    s = &a->fds[fd];
    dg = (uaio_dgram_t*)s->r_msg;
    if (s->r_op != UOP_RECVFROM || !dg)
        return -1;
    sqe = uaio_sqe(a);
    if (!sqe)
        return -1;
    s->r_gen = (s->r_gen + 1) & UD_GEN_MASK;
    io_uring_prep_recvmsg_multishot(sqe, fd, &dg->mh, 0);
    sqe->flags |= IOSQE_BUFFER_SELECT;
    sqe->buf_group = URING_BGID;
    io_uring_sqe_set_data64(sqe, UD(fd, UOP_RECVFROM, s->r_gen));
    return 0;
}

static int uaio_recvfrom_still(const dyn_aio_t* a, int fd, uint64_t ud)
{
    return fd < a->cap && a->fds[fd].r_op == UOP_RECVFROM
        && a->fds[fd].r_gen == UD_GEN(ud);
}

static void uaio_disarm_recvfrom(dyn_aio_t* a, int fd)
{
    uaio_fd_t* s = &a->fds[fd];
    free(s->r_msg);
    s->r_msg = NULL;
    s->r_cb = NULL;
    s->r_udata = NULL;
    s->r_op = 0;
    s->r_multishot = 0;
    if (a->inflight)
        a->inflight--;
    s->r_gen = (s->r_gen + 1) & UD_GEN_MASK;
}

static void uaio_pool_arm(dyn_aio_t* a)
{
    struct io_uring_sqe* sqe;
    int wfd = a->chan ? dyn_pool_wake_fd(a->chan) : -1;
    if (wfd < 0)
        return;
    sqe = uaio_sqe(a);
    if (!sqe)
        return;
    io_uring_prep_poll_multishot(sqe, wfd, POLLIN);
    io_uring_sqe_set_data64(sqe, POOL_BIT);
}

static int uaio_pool_ready(dyn_aio_t* a)
{
    if (a->chan)
        return 0;
    if (!a->pool) {
        a->pool = dyn_pool_shared_acquire();
        if (!a->pool)
            return -1;
    }
    a->chan = dyn_pool_chan_new(a->pool);
    if (!a->chan)
        return -1;
    uaio_pool_arm(a);
    return 0;
}

int dyn_aio_pool_warm(dyn_aio_t* a)
{
    return a ? uaio_pool_ready(a) : -1;
}

int dyn_aio_cpu_room(dyn_aio_t* a)
{
    if (!a || uaio_pool_ready(a) != 0)
        return 0;
    return dyn_pool_cpu_room(a->chan);
}

#ifdef CONFIG_TLS
static int uaio_tls_input(dyn_aio_t* a, int fd, const uint8_t* data, size_t n);
#endif
static void uaio_kick(dyn_aio_t* a, int fd);

static void uaio_conn_unlink(dyn_aio_t* a, uaio_conn_t* cc)
{
    if (cc->prev)
        cc->prev->next = cc->next;
    else
        a->conns = cc->next;
    if (cc->next)
        cc->next->prev = cc->prev;
}

static void uaio_dispatch(dyn_aio_t* a, struct io_uring_cqe* cqe)
{
    uint64_t ud = io_uring_cqe_get_data64(cqe);
    int fd, op, res = cqe->res;
    uaio_fd_t* s;

    if (ud & EVL_BIT) {
        uaio_evl_service(a);
        if (!(cqe->flags & IORING_CQE_F_MORE) && res != -ECANCELED)
            uaio_evl_arm(a);
        return;
    }
    if (ud & POOL_BIT) {
        if (a->chan)
            dyn_pool_drain(a->chan);
        if (!(cqe->flags & IORING_CQE_F_MORE))
            uaio_pool_arm(a);
        return;
    }
    if (ud & DISK_BIT) {
        uaio_disk_t* dc = (uaio_disk_t*)(uintptr_t)(ud & ~DISK_BIT);
        if (a->inflight)
            a->inflight--;
        if (dc->cb)
            dc->cb(a, res, NULL, 0, dc->udata);
        uaio_disk_free(dc);
        return;
    }
    if (ud & CONN_BIT) {
        uaio_conn_t* cc = (uaio_conn_t*)(uintptr_t)(ud & ~CONN_BIT);
        int cfd = cc->fd;
        uaio_conn_unlink(a, cc);
        if (cfd < 0 || cfd >= a->cap || a->fds[cfd].r_op != UOP_CONNECT || a->fds[cfd].r_gen != cc->gen) {
            if (cc->cb == uaio_cand_done)
                free(cc->udata);
            free(cc);
            return;
        }
        if (a->inflight)
            a->inflight--;
        a->fds[cfd].r_op = 0;
        a->fds[cfd].r_cb = NULL;
        if (cc->cb)
            cc->cb(a, res, NULL, 0, cc->udata);
        free(cc);
        return;
    }
    if (ud & WNODE_BIT) {
        uaio_wnode_t* w = (uaio_wnode_t*)(uintptr_t)(ud & ~WNODE_BIT);
        int wfd = w->fd;

        if (w->dead) {
            uaio_wnode_free_res(w);
            free(w);
            if (a->inflight)
                a->inflight--;
            return;
        }
        if (w->kind == UW_SEND) {
            if (res > 0) {
                w->off += (size_t)res;
                if (wfd >= 0 && wfd < a->cap)
                    uaio_queued_sub(a, &a->fds[wfd], (size_t)res);
            }
            if ((res > 0 || res == -EAGAIN) && w->off < w->len) {
                struct io_uring_sqe* sqe = uaio_sqe(a);
                if (sqe) {
                    io_uring_prep_send(sqe, wfd, w->buf + w->off,
                        w->len - w->off, MSG_NOSIGNAL);
                    io_uring_sqe_set_data64(sqe, (uint64_t)(uintptr_t)w | WNODE_BIT);
                    return;
                }
            }
            uaio_wnode_done(a, wfd, w, res < 0 ? res : (int)(w->sent + w->off));
            uaio_wq_pump(a, wfd);
            return;
        }
        if (w->step == US_IN) {
            if (res > 0) {
                w->off += res;
                w->rem -= res;
                w->in_pipe += (size_t)res;
            } else if (res == 0) {
                w->eof = 1;
            } else if (res != -EAGAIN) {
                uaio_wnode_done(a, wfd, w, res);
                uaio_wq_pump(a, wfd);
                return;
            }
            if (w->in_pipe > 0)
                w->step = US_OUT;
            else if (w->eof) {
                uaio_wnode_done(a, wfd, w, (int)w->sent);
                uaio_wq_pump(a, wfd);
                return;
            } else {
                w->step = US_IN;
            }
        } else {
            if (res > 0) {
                w->in_pipe -= (size_t)res;
                w->sent += (size_t)res;
                if (wfd >= 0 && wfd < a->cap)
                    uaio_queued_sub(a, &a->fds[wfd], (size_t)res);
            }
            if (res < 0 && res != -EAGAIN) {
                uaio_wnode_done(a, wfd, w, res);
                uaio_wq_pump(a, wfd);
                return;
            }
            if (w->in_pipe > 0)
                w->step = US_OUT;
            else if (w->rem > 0 && !w->eof)
                w->step = US_IN;
            else {
                uaio_wnode_done(a, wfd, w, (int)w->sent);
                uaio_wq_pump(a, wfd);
                return;
            }
        }
        {
            struct io_uring_sqe* sqe = uaio_sqe(a);
            if (!sqe) {
                uaio_wnode_done(a, wfd, w, -EAGAIN);
                uaio_wq_pump(a, wfd);
                return;
            }
            if (w->step == US_OUT)
                io_uring_prep_splice(sqe, w->pp[0], -1, wfd, -1,
                    (unsigned)w->in_pipe, SPLICE_F_MOVE);
            else
                io_uring_prep_splice(sqe, w->in_fd, w->off, w->pp[1], -1,
                    w->rem < (off_t)w->pipe_cap
                        ? (unsigned)w->rem
                        : (unsigned)w->pipe_cap,
                    SPLICE_F_MOVE);
            io_uring_sqe_set_data64(sqe, (uint64_t)(uintptr_t)w | WNODE_BIT);
        }
        return;
    }
    fd = UD_FD(ud);
    op = UD_OP(ud);
    if (op == UOP_TIMER) {
        a->timer_armed = 0;
        uaio_keep_ticking(a);
        return;
    }
    if (fd < 0 || fd >= a->cap)
        return;
    s = &a->fds[fd];

    if (UD_GEN(ud) != s->r_gen) {
        // a connection accepted for a listener that is gone has no other owner
        if (op == UOP_ACCEPT && !(ud & UD_BACKOFF) && res >= 0)
            close(res);
        if (op == UOP_RECV && !(ud & UD_KICK))
            uaio_keep(a, fd, cqe);
        if (cqe->flags & IORING_CQE_F_BUFFER)
            uaio_recycle(a, (int)(cqe->flags >> IORING_CQE_BUFFER_SHIFT));
        if (op == UOP_RECV && s->r_op == UOP_RECV && !s->r_kick && (s->held || s->held_err)) {
            uaio_cancel_recv_op(a, fd, UD(fd, UOP_RECV, s->r_gen));
            uaio_rearm_recv(a, fd, s->r_multishot);
        }
        return;
    }
    if (op == UOP_ACCEPT) {
        dyn_aio_cb cb = s->r_cb;
        void* u = s->r_udata;
        if (res >= 0) {
            int on = 1;
            setsockopt(res, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
            if (cb)
                cb(a, res, NULL, 0, u);
            s = &a->fds[fd];
            if (UD_GEN(ud) != s->r_gen || s->r_op != UOP_ACCEPT)
                return;
        }
        if (!(ud & UD_BACKOFF) && (res == -EMFILE || res == -ENFILE || res == -ENOBUFS || res == -ENOMEM)
            && !(cqe->flags & IORING_CQE_F_MORE)) {
            struct io_uring_sqe* sqe = uaio_sqe(a);
            if (sqe) {
                a->accept_backoff.tv_sec = URING_ACCEPT_BACKOFF_MS / 1000;
                a->accept_backoff.tv_nsec = (long long)(URING_ACCEPT_BACKOFF_MS % 1000) * 1000000LL;
                io_uring_prep_timeout(sqe, &a->accept_backoff, 0, 0);
                io_uring_sqe_set_data64(sqe, UD(fd, UOP_ACCEPT, s->r_gen) | UD_BACKOFF);
            }
            return;
        }
        if (!(cqe->flags & IORING_CQE_F_MORE) && res != -ECANCELED) {
            struct io_uring_sqe* sqe = uaio_sqe(a);
            if (sqe) {
                s->r_gen = (s->r_gen + 1) & UD_GEN_MASK;
                io_uring_prep_multishot_accept(sqe, fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
                io_uring_sqe_set_data64(sqe, UD(fd, UOP_ACCEPT, s->r_gen));
            }
        }
        return;
    }
    if (op == UOP_RECV && (ud & UD_KICK)) {
        uaio_kick(a, fd);
        return;
    }
    if (op == UOP_RECV) {
        dyn_aio_cb cb = s->r_cb;
        void* u = s->r_udata;
        int bid = (cqe->flags & IORING_CQE_F_BUFFER)
            ? (int)(cqe->flags >> IORING_CQE_BUFFER_SHIFT)
            : -1;
        if (res == -ENOBUFS) {
            uaio_rearm_recv(a, fd, s->r_multishot);
            return;
        }
        if (res > 0 && bid >= 0) {
            int single = !s->r_multishot;
            int raw = 1;
#ifdef CONFIG_TLS
            raw = !s->tls;
#endif
            if (single && raw) {
                s->r_op = 0;
                s->r_gen = (s->r_gen + 1) & UD_GEN_MASK;
                if (a->inflight)
                    a->inflight--;
            }
#ifdef CONFIG_TLS
            if (s->tls) {
                int alive = uaio_tls_input(a, fd, a->buf_base + (size_t)bid * a->bufsz, (size_t)res);
                uaio_recycle(a, bid);
                if (!alive)
                    return;
            } else
#endif
            {
                if (cb)
                    cb(a, res, a->buf_base + (size_t)bid * a->bufsz, (unsigned)res, u);
                uaio_recycle(a, bid);
                if (single)
                    return;
            }
        } else {
            int out_res = res <= 0 ? (res == 0 ? 0 : res) : 0;
#ifdef CONFIG_TLS
            if (s->tls && res == 0 && !s->tls_up)
                out_res = -ECONNRESET;
#endif
            if (bid >= 0)
                uaio_recycle(a, bid);
            if (a->inflight)
                a->inflight--;
            s->r_op = 0;
            s->r_gen = (s->r_gen + 1) & UD_GEN_MASK;
            if (cb)
                cb(a, out_res, NULL, 0, u);
            return;
        }
        if (fd >= a->cap)
            return;
        s = &a->fds[fd];
        if (s->r_op != UOP_RECV || s->r_gen != UD_GEN(ud))
            return;
        if (!(cqe->flags & IORING_CQE_F_MORE))
            uaio_rearm_recv(a, fd, s->r_multishot);
        return;
    }
    if (op == UOP_RECVFROM) {
        dyn_aio_dgram_cb dcb = (dyn_aio_dgram_cb)(void*)s->r_cb;
        void* u = s->r_udata;
        int bid = (cqe->flags & IORING_CQE_F_BUFFER)
            ? (int)(cqe->flags >> IORING_CQE_BUFFER_SHIFT)
            : -1;
        if (res == -ENOBUFS) {
            uaio_arm_recvfrom(a, fd);
            return;
        }
        if (res > 0 && bid >= 0) {
            unsigned char* b = a->buf_base + (size_t)bid * a->bufsz;
            struct msghdr* mh = &((uaio_dgram_t*)s->r_msg)->mh;
            struct io_uring_recvmsg_out* o = io_uring_recvmsg_validate(b, res, mh);
            if (o) {
                if (dcb)
                    dcb(a, (int)o->payloadlen,
                        (const uint8_t*)io_uring_recvmsg_payload(o, mh),
                        o->payloadlen,
                        (const struct sockaddr*)io_uring_recvmsg_name(o),
                        o->namelen, u);
            } else if (dcb) {
                dcb(a, -EPROTO, NULL, 0, NULL, 0, u);
            }
            uaio_recycle(a, bid);
        } else {
            if (bid >= 0)
                uaio_recycle(a, bid);
            if (dcb)
                dcb(a, res < 0 ? res : -EIO, NULL, 0, NULL, 0, u);
            if (uaio_recvfrom_still(a, fd, ud))
                uaio_disarm_recvfrom(a, fd);
            return;
        }
        if (!(cqe->flags & IORING_CQE_F_MORE) && uaio_recvfrom_still(a, fd, ud))
            uaio_arm_recvfrom(a, fd);
        return;
    }
    if (op == UOP_WATCH) {
        void (*wcb)(dyn_aio_t*, int, void*) = (void (*)(dyn_aio_t*, int, void*))(void*)s->r_cb;
        void* u = s->r_udata;
        if (res < 0) {
            if (a->inflight)
                a->inflight--;
            s->r_op = 0;
            s->r_cb = NULL;
            s->r_udata = NULL;
            s->r_gen = (s->r_gen + 1) & UD_GEN_MASK;
            return;
        }
        if (wcb)
            wcb(a, fd, u);
        if (!(cqe->flags & IORING_CQE_F_MORE)) {
            struct io_uring_sqe* sqe;
            if (fd >= a->cap || a->fds[fd].r_op != UOP_WATCH)
                return;
            sqe = uaio_sqe(a);
            if (sqe) {
                s = &a->fds[fd];
                s->r_gen = (s->r_gen + 1) & UD_GEN_MASK;
                io_uring_prep_poll_multishot(sqe, fd, POLLIN);
                io_uring_sqe_set_data64(sqe, UD(fd, UOP_WATCH, s->r_gen));
            }
        }
        return;
    }
    (void)op;
}

static int uaio_send_raw_ex(dyn_aio_t* a, int fd, const void* buf, size_t len, int flags,
    dyn_aio_cb cb, void* udata, int* sync_done);
static int uaio_send_raw(dyn_aio_t* a, int fd, const void* buf, size_t len, int flags,
    dyn_aio_cb cb, void* udata);

static dyn_aio_hold_t* uaio_hold_get(dyn_aio_t* a, int fd, uint32_t life)
{
    if (fd < 0 || fd >= a->cap || a->fds[fd].life != life)
        return NULL;
    return &a->fds[fd].hold;
}

static void uaio_hold_flush_now(dyn_aio_t* a, int fd)
{
    uint8_t corked = a->corked;
    uaio_fd_t* s = &a->fds[fd];
    if (s->hold.len > 0)
        uaio_queued_sub(a, s, s->hold.len);
    a->corked = 0;
    dyn_aio_hold_flush(a, fd, s->life, MSG_NOSIGNAL, uaio_hold_get, uaio_send_raw);
    a->corked = corked;
}

static void uaio_hold_flush_all(dyn_aio_t* a)
{
    while (a->hold_head >= 0) {
        int fd = a->hold_head;
        uaio_fd_t* s = &a->fds[fd];
        a->hold_head = s->hold.next;
        s->hold.listed = 0;
        s->hold.next = -1;
        if (s->hold.len > 0)
            uaio_queued_sub(a, s, s->hold.len);
        dyn_aio_hold_flush(a, fd, s->life, MSG_NOSIGNAL, uaio_hold_get, uaio_send_raw);
    }
}

static void uaio_dispatch_held(dyn_aio_t* a, struct io_uring_cqe* cqe)
{
    int outer = !a->corked;
    a->corked = 1;
    // pool completions leave their jobs to the loop, as on the other backends: it stops at a pending interrupt
    int pool = !!(io_uring_cqe_get_data64(cqe) & POOL_BIT);
    uaio_dispatch(a, cqe);
    if (outer) {
        if (a->after_fn && !pool)
            a->after_fn(a);
        a->corked = 0;
        if (a->hold_head >= 0)
            uaio_hold_flush_all(a);
    }
}

static unsigned uaio_reap_closes_before_accepts(dyn_aio_t* a)
{
    struct io_uring_cqe* cqe;
    unsigned head, n = 0, seen = 0, accepts = 0, lim = io_uring_cq_ready(&a->ring);
    io_uring_for_each_cqe(&a->ring, head, cqe)
    {
        if (n == lim)
            break;
        if (UD_OP(io_uring_cqe_get_data64(cqe)) == UOP_ACCEPT)
            accepts++;
        else
            uaio_dispatch_held(a, cqe);
        n++;
    }
    if (accepts) {
        io_uring_for_each_cqe(&a->ring, head, cqe)
        {
            if (seen++ == n)
                break;
            if (UD_OP(io_uring_cqe_get_data64(cqe)) == UOP_ACCEPT)
                uaio_dispatch_held(a, cqe);
        }
    }
    io_uring_cq_advance(&a->ring, n);
    return n;
}

static void uaio_run_task_work(dyn_aio_t* a)
{
    if (IO_URING_READ_ONCE(*a->ring.sq.kflags) & IORING_SQ_TASKRUN)
        io_uring_get_events(&a->ring);
}

void dyn_aio_drain(void* aio)
{
    dyn_aio_t* a = (dyn_aio_t*)aio;
    uaio_keep_ticking(a);
    io_uring_submit(&a->ring);
    dyn_evloop_poll(a->outer, 0);
    uaio_reap_closes_before_accepts(a);
    io_uring_submit(&a->ring);
    uaio_rearm_evfd(a);
}

static void uaio_finish_task_work(dyn_aio_t* a)
{
    unsigned i;
    for (i = 0; i < URING_TASK_WORK_PASSES && (IO_URING_READ_ONCE(*a->ring.sq.kflags) & IORING_SQ_TASKRUN); i++)
        io_uring_get_events(&a->ring);
}

static void uaio_ring_wait(dyn_aio_t* a, int64_t timeout_us)
{
    struct io_uring_cqe* cqe;
    struct __kernel_timespec ts;
    dyn_evloop_flush(a->evl);
    if (a->evl_hot)
        uaio_evl_service(a);
    if (timeout_us == 0 || a->evl_hot || io_uring_cq_ready(&a->ring)) {
        if (io_uring_sq_ready(&a->ring) || (IO_URING_READ_ONCE(*a->ring.sq.kflags) & (IORING_SQ_TASKRUN | IORING_SQ_CQ_OVERFLOW)))
            io_uring_submit(&a->ring);
        return;
    }
    if (timeout_us < 0) {
        io_uring_submit_and_wait_timeout(&a->ring, &cqe, 1, NULL, NULL);
        dyn_wall_tick();
        uaio_finish_task_work(a);
        return;
    }
    ts.tv_sec = timeout_us / 1000000;
    ts.tv_nsec = (long long)(timeout_us % 1000000) * 1000LL;
    io_uring_submit_and_wait_timeout(&a->ring, &cqe, 1, &ts, NULL);
    dyn_wall_tick();
    uaio_finish_task_work(a);
}

void dyn_aio_set_after_dispatch(dyn_aio_t* a, void (*fn)(dyn_aio_t* a))
{
    a->after_fn = fn;
}

int dyn_aio_run(dyn_aio_t* a, int timeout_ms)
{
    return dyn_aio_run_us(a, timeout_ms < 0 ? -1 : (int64_t)timeout_ms * 1000);
}

int dyn_aio_run_us(dyn_aio_t* a, int64_t timeout_us)
{
    unsigned n;
    if (a->hold_head >= 0)
        uaio_hold_flush_all(a);
    uaio_keep_ticking(a);
    if (a->ring_wait) {
        uaio_ring_wait(a, timeout_us);
        return (int)uaio_reap_closes_before_accepts(a);
    }
    dyn_evloop_flush(a->evl);
    io_uring_submit(&a->ring);
    dyn_evloop_poll_us(a->outer, io_uring_cq_ready(&a->ring) ? 0 : timeout_us);
    uaio_run_task_work(a);
    n = uaio_reap_closes_before_accepts(a);
    io_uring_submit(&a->ring);
    uaio_rearm_evfd(a);
    return (int)n;
}

static void uaio_preblock(void* ud)
{
    dyn_aio_t* a = (dyn_aio_t*)ud;
    if (io_uring_sq_ready(&a->ring))
        io_uring_submit(&a->ring);
}

int dyn_aio_listen(dyn_aio_t* a, const char* host, uint16_t port, int backlog)
{
    int fd, on = 1;
    struct sockaddr_in sa;
    (void)a;
    if (host && strchr(host, ':')) {
        struct sockaddr_in6 sa6;
        char hbuf[64];
        int v6only = 0;
        fd = dyn_net_socket_cloexec(AF_INET6, SOCK_STREAM, 0);
        if (fd < 0)
            return -1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
        setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof(v6only));
        {
            const char* h = host;
            size_t hl = strlen(host);
            if (hl >= sizeof(hbuf))
                hl = sizeof(hbuf) - 1;
            if (h[0] == '[') {
                h++;
                if (hl > 0)
                    hl--;
                if (hl > 0 && h[hl - 1] == ']')
                    hl--;
            }
            memcpy(hbuf, h, hl);
            hbuf[hl] = '\0';
        }
        memset(&sa6, 0, sizeof(sa6));
        sa6.sin6_family = AF_INET6;
        sa6.sin6_port = htons(port);
        if (inet_pton(AF_INET6, hbuf, &sa6.sin6_addr) != 1) {
            close(fd);
            return -1;
        }
        if (bind(fd, (struct sockaddr*)&sa6, sizeof(sa6)) < 0 || listen(fd, backlog > 0 ? backlog : 1024) < 0) {
            close(fd);
            return -1;
        }
        return fd;
    }
    fd = dyn_net_socket_cloexec(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = (host && *host) ? inet_addr(host) : htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr*)&sa, sizeof(sa)) < 0 || listen(fd, backlog > 0 ? backlog : 1024) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

int dyn_aio_accept(dyn_aio_t* a, int listen_fd, dyn_aio_cb cb, void* udata)
{
    struct io_uring_sqe* sqe;
    uaio_fd_t* s;
    if (!a || listen_fd < 0) {
        errno = EINVAL;
        return -1;
    }
    if (uaio_fd_ensure(a, listen_fd) < 0)
        return -1;
    s = &a->fds[listen_fd];
    s->r_cb = cb;
    s->r_udata = udata;
    s->r_op = UOP_ACCEPT;
    s->r_multishot = 1;
    s->r_gen = (s->r_gen + 1) & UD_GEN_MASK;
    a->inflight++;
    sqe = uaio_sqe(a);
    if (!sqe) {
        if (a->inflight)
            a->inflight--;
        s->r_op = 0;
        s->r_multishot = 0;
        s->r_cb = NULL;
        s->r_udata = NULL;
        return -1;
    }
    io_uring_prep_multishot_accept(sqe, listen_fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
    io_uring_sqe_set_data64(sqe, UD(listen_fd, UOP_ACCEPT, s->r_gen));
    return 0;
}

int dyn_aio_recv_retarget(dyn_aio_t* a, int fd, dyn_aio_cb cb, void* udata)
{
    uaio_fd_t* s;
    if (!a || !cb || fd < 0 || fd >= a->cap) {
        errno = EINVAL;
        return -1;
    }
    s = &a->fds[fd];
    if (s->r_op != UOP_RECV) {
        errno = EINVAL;
        return -1;
    }
    s->r_cb = cb;
    s->r_udata = udata;
    return 0;
}

int dyn_aio_recv(dyn_aio_t* a, int fd, int pool, int multishot,
    dyn_aio_cb cb, void* udata)
{
    struct io_uring_sqe* sqe;
    uaio_fd_t* s;
    (void)pool;
    if (!a || !cb || fd < 0) {
        errno = EINVAL;
        return -1;
    }
    if (uaio_fd_ensure(a, fd) < 0)
        return -1;
    s = &a->fds[fd];
    // held bytes belong to one socket: a descriptor closed behind the reactor and reused gets none of them
    if (s->held || s->held_err) {
        struct stat st;
        if (fstat(fd, &st) || st.st_ino != s->keep_ino) {
            uaio_held_free(s->held);
            s->held = NULL;
            s->held_n = 0;
            s->held_err = 0;
        }
    }
    if (s->r_op == UOP_RECV && !s->r_kick) {
        uaio_keep_mark(s, fd);
        uaio_cancel_recv_op(a, fd, UD(fd, UOP_RECV, s->r_gen));
    }
    s->r_cb = cb;
    s->r_udata = udata;
    s->r_op = UOP_RECV;
    s->r_multishot = multishot ? 1 : 0;
    s->r_gen = (s->r_gen + 1) & UD_GEN_MASK;
    a->inflight++;
    sqe = uaio_sqe(a);
    if (!sqe) {
        if (a->inflight)
            a->inflight--;
        s->r_op = 0;
        s->r_multishot = 0;
        s->r_cb = NULL;
        s->r_udata = NULL;
        return -1;
    }
    uaio_prep_recv(sqe, s, fd);
    return 0;
}

static int uaio_send_raw_ex(dyn_aio_t* a, int fd, const void* buf, size_t len, int flags,
    dyn_aio_cb cb, void* udata, int* sync_done)
{
    uaio_fd_t* s;
    uaio_wnode_t* w;
    size_t off = 0;

    if (sync_done)
        *sync_done = 0;
    if (!a || fd < 0) {
        errno = EINVAL;
        return -1;
    }
    if (len == 0) {
        if (sync_done)
            *sync_done = 1;
        else if (cb)
            cb(a, 0, NULL, 0, udata);
        return 0;
    }
    if (!buf) {
        errno = EINVAL;
        return -1;
    }
    if (uaio_fd_ensure(a, fd) < 0)
        return -1;
    s = &a->fds[fd];

    if (s->hold.len > 0 || ((flags & DYN_AIO_HOLD) && a->corked && !s->w_cur && !s->w_qhead)) {
        int can_hold = len <= DYN_AIO_HOLD_MAX && ((flags & DYN_AIO_HOLD) || len < DYN_AIO_HOLD_DIRECT);
        if (can_hold && s->hold.len <= DYN_AIO_HOLD_MAX - len) {
            if (dyn_aio_hold_append(&s->hold, buf, len, cb, udata) < 0) {
                errno = ENOMEM;
                return -1;
            }
            uaio_queued_add(a, s, len);
            if (!s->hold.listed) {
                s->hold.listed = 1;
                s->hold.next = a->hold_head;
                a->hold_head = fd;
            }
            return 0;
        }
        if (s->hold.len > 0) {
            uint32_t life0 = s->life;
            uaio_hold_flush_now(a, fd);
            s = &a->fds[fd];
            if (s->life != life0) {
                errno = ECONNRESET;
                return -1;
            }
            if (can_hold && (flags & DYN_AIO_HOLD) && a->corked && !s->w_cur && !s->w_qhead) {
                if (dyn_aio_hold_append(&s->hold, buf, len, cb, udata) < 0) {
                    errno = ENOMEM;
                    return -1;
                }
                uaio_queued_add(a, s, len);
                if (!s->hold.listed) {
                    s->hold.listed = 1;
                    s->hold.next = a->hold_head;
                    a->hold_head = fd;
                }
                return 0;
            }
        }
    }

    if (!(flags & DYN_AIO_NOSEND) && !s->w_cur && !s->w_qhead) {
        for (;;) {
            ssize_t n = send(fd, (const uint8_t*)buf + off, len - off,
                MSG_NOSIGNAL);
            if (n > 0) {
                off += (size_t)n;
                if (off >= len)
                    break;
                continue;
            }
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                break;
            return -1;
        }
        if (off >= len) {
            if (sync_done)
                *sync_done = 1;
            else if (cb)
                cb(a, (int)len, NULL, 0, udata);
            return 0;
        }
    }

    w = (uaio_wnode_t*)calloc(1, sizeof(*w));
    if (!w) {
        errno = ENOMEM;
        return -1;
    }
    w->buf = (uint8_t*)malloc(len - off);
    if (!w->buf) {
        free(w);
        errno = ENOMEM;
        return -1;
    }
    memcpy(w->buf, (const uint8_t*)buf + off, len - off);
    w->kind = UW_SEND;
    w->fd = fd;
    w->len = len - off;
    // bytes the direct send above already took: the callback reports them with the queued rest
    w->sent = off;
    w->cb = cb;
    w->udata = udata;
    a->inflight++;
    if (s->w_qtail)
        s->w_qtail->next = w;
    else
        s->w_qhead = w;
    s->w_qtail = w;
    uaio_queued_add(a, s, w->len);
    uaio_wq_pump(a, fd);
    return 0;
}

static int uaio_send_raw(dyn_aio_t* a, int fd, const void* buf, size_t len, int flags,
    dyn_aio_cb cb, void* udata)
{
    return uaio_send_raw_ex(a, fd, buf, len, flags, cb, udata, NULL);
}

static void uaio_recv_stop(dyn_aio_t* a, int fd)
{
    uaio_fd_t* s = &a->fds[fd];
    if (s->r_op != UOP_RECV)
        return;
    // a multishot op outlives the reader unless cancelled, and would go on taking bytes from the socket
    if (s->r_multishot && !s->r_kick)
        uaio_cancel_recv_op(a, fd, UD(fd, UOP_RECV, s->r_gen));
    s->r_op = 0;
    s->r_gen = (s->r_gen + 1) & UD_GEN_MASK;
    if (a->inflight)
        a->inflight--;
}

#ifdef CONFIG_TLS
static int uaio_tls_flush_wbio(dyn_aio_t* a, int fd, dyn_tls_conn_t* t,
    int flags, dyn_aio_cb cb, void* udata, int require_data);
#endif

static void uaio_kick(dyn_aio_t* a, int fd)
{
    uint32_t gen = a->fds[fd].r_gen;
    struct io_uring_sqe* sqe;
    a->fds[fd].r_kick = 0;
    while (a->fds[fd].r_op == UOP_RECV && a->fds[fd].r_gen == gen) {
        uaio_fd_t* s = &a->fds[fd];
        dyn_aio_cb cb = s->r_cb;
        void* ud = s->r_udata;
        uaio_held_t* h = s->held;
        int err = s->held_err;
#ifdef CONFIG_TLS
        if (s->tls && s->tls_up && dyn_tls_pending(s->tls)) {
            uint8_t pt[16384] DYN_IO_SCRATCH;
            size_t wbio_n = 0;
            int got = dyn_tls_read(s->tls, pt, sizeof pt);
            if (dyn_tls_wbio_peek(s->tls, &wbio_n) && wbio_n > 0)
                (void)uaio_tls_flush_wbio(a, fd, s->tls, 0, NULL, NULL, 0);
            if (fd >= a->cap || a->fds[fd].r_op != UOP_RECV || a->fds[fd].r_gen != gen)
                return;
            s = &a->fds[fd];
            if (got != 0) {
                if (got < 0 || !s->r_multishot)
                    uaio_recv_stop(a, fd);
                if (cb)
                    cb(a, got < 0 ? -EPROTO : got, got < 0 ? NULL : pt, got < 0 ? 0 : (unsigned)got, ud);
                if (got < 0)
                    return;
                continue;
            }
        }
#endif
        if (!h) {
            if (!err)
                break;
            uaio_recv_stop(a, fd);
            if (cb)
                cb(a, err, NULL, 0, ud);
            return;
        }
        s->held = h->next;
        s->held_n -= h->n;
#ifdef CONFIG_TLS
        if (s->tls) {
            int alive = uaio_tls_input(a, fd, h->d, h->n);
            free(h);
            if (!alive)
                return;
            continue;
        }
#endif
        if (!s->r_multishot)
            uaio_recv_stop(a, fd);
        if (cb)
            cb(a, (int)h->n, h->d, (unsigned)h->n, ud);
        free(h);
    }
    if (a->fds[fd].r_op != UOP_RECV || a->fds[fd].r_gen != gen || !(sqe = uaio_sqe(a)))
        return;
    a->fds[fd].r_gen = (gen + 1) & UD_GEN_MASK;
    uaio_arm_socket(sqe, &a->fds[fd], fd);
}

#ifdef CONFIG_TLS
static int uaio_tls_flush_wbio(dyn_aio_t* a, int fd, dyn_tls_conn_t* t,
    int flags, dyn_aio_cb cb, void* udata, int require_data)
{
    const uint8_t* ptr;
    size_t ctn = 0;
    int rc, sync_done = 0;
    uint32_t life0 = a->fds[fd].life;

    ptr = dyn_tls_wbio_peek(t, &ctn);
    if (!ptr || !ctn)
        return require_data ? -1 : 0;
    // flush any held bytes before holding a non-owning wbio view across send
    if (a->fds[fd].hold.len > 0 && (!(flags & DYN_AIO_HOLD) || ctn > DYN_AIO_HOLD_MAX - a->fds[fd].hold.len)) {
        uaio_hold_flush_now(a, fd);
        if (a->fds[fd].life != life0 || a->fds[fd].tls != t) {
            errno = ECONNRESET;
            return -1;
        }
        ptr = dyn_tls_wbio_peek(t, &ctn);
        if (!ptr || !ctn)
            return require_data ? -1 : 0;
    }
    rc = uaio_send_raw_ex(a, fd, ptr, ctn, flags, cb, udata, &sync_done);
    dyn_tls_wbio_reset(t);
    if (rc == 0 && sync_done && cb)
        cb(a, (int)ctn, NULL, 0, udata);
    return rc;
}

static int uaio_tls_still(const dyn_aio_t* a, int fd, const dyn_tls_conn_t* t, uint32_t gen)
{
    return fd < a->cap && a->fds[fd].tls == t && a->fds[fd].r_gen == gen
        && a->fds[fd].r_op == UOP_RECV;
}

static int uaio_tls_input(dyn_aio_t* a, int fd, const uint8_t* data, size_t n)
{
    uaio_fd_t* s = &a->fds[fd];
    dyn_tls_conn_t* t = s->tls;
    uint32_t gen = s->r_gen;
    dyn_aio_cb cb = s->r_cb;
    void* ud = s->r_udata;
    uint8_t pt[16384] DYN_IO_SCRATCH;
    int got;

    if (dyn_tls_feed(t, data, n) != 0) {
        uaio_recv_stop(a, fd);
        if (cb)
            cb(a, -EPROTO, NULL, 0, ud);
        return 0;
    }
    if (!s->tls_up) {
        int st = dyn_tls_handshake(t);
        if (uaio_tls_flush_wbio(a, fd, t, 0, NULL, NULL, 0) < 0)
            st = -1;
        if (!uaio_tls_still(a, fd, t, gen))
            return 0;
        s = &a->fds[fd];
        if (st < 0) {
            dyn_aio_cb hcb = s->tls_hs_cb;
            void* hud = s->tls_hs_udata;
            uaio_recv_stop(a, fd);
            if (hcb)
                hcb(a, -EPROTO, NULL, 0, hud);
            else if (cb)
                cb(a, -EPROTO, NULL, 0, ud);
            return 0;
        }
        if (st == 0)
            return 1;
        s->tls_up = 1;
        if (s->tls_hs_cb)
            s->tls_hs_cb(a, 0, NULL, 0, s->tls_hs_udata);
        if (!uaio_tls_still(a, fd, t, gen))
            return 0;
    }
    for (;;) {
        size_t wbio_n = 0;
        got = dyn_tls_read(t, pt, sizeof pt);
        // flush TLS 1.3 KeyUpdate responses or alerts emitted during SSL_read
        if (dyn_tls_wbio_peek(t, &wbio_n) && wbio_n > 0)
            (void)uaio_tls_flush_wbio(a, fd, t, 0, NULL, NULL, 0);
        if (!uaio_tls_still(a, fd, t, gen))
            return 0;
        if (got <= 0)
            break;
        cb = a->fds[fd].r_cb;
        ud = a->fds[fd].r_udata;
        if (!a->fds[fd].r_multishot)
            uaio_recv_stop(a, fd);
        if (cb)
            cb(a, got, pt, (unsigned)got, ud);
        if (!uaio_tls_still(a, fd, t, gen))
            return 0;
    }
    if (got < 0) {
        cb = a->fds[fd].r_cb;
        ud = a->fds[fd].r_udata;
        uaio_recv_stop(a, fd);
        if (cb)
            cb(a, -EPROTO, NULL, 0, ud);
        return 0;
    }
    return 1;
}

int dyn_aio_tls_attach(dyn_aio_t* a, int fd, dyn_tls_conn_t* tls,
    dyn_aio_cb hs_cb, void* hs_udata)
{
    uaio_fd_t* s;
    if (!a || fd < 0 || uaio_fd_ensure(a, fd) < 0)
        return -1;
    s = &a->fds[fd];
    if (s->tls)
        return -1;
    s->tls = tls;
    s->tls_hs_cb = hs_cb;
    s->tls_hs_udata = hs_udata;
    s->tls_up = 0;
    return 0;
}

int dyn_aio_tls_start(dyn_aio_t* a, int fd)
{
    uaio_fd_t* s;
    int st;
    if (!a || fd < 0 || uaio_fd_ensure(a, fd) < 0 || !a->fds[fd].tls)
        return -1;
    s = &a->fds[fd];
    st = dyn_tls_handshake(s->tls);
    if (uaio_tls_flush_wbio(a, fd, s->tls, 0, NULL, NULL, 0) < 0)
        return -1;
    return st < 0 ? -1 : 0;
}

int dyn_aio_tls_shutdown(dyn_aio_t* a, int fd, dyn_aio_cb cb, void* udata)
{
    if (!a || fd < 0 || uaio_fd_ensure(a, fd) < 0 || !a->fds[fd].tls || dyn_tls_shutdown(a->fds[fd].tls) < 0)
        return -1;
    return uaio_tls_flush_wbio(a, fd, a->fds[fd].tls, 0, cb, udata, 1) < 0 ? -1 : 0;
}
#endif

int dyn_aio_send(dyn_aio_t* a, int fd, const void* buf, size_t len, int flags,
    dyn_aio_cb cb, void* udata)
{
    if (!a) {
        errno = EINVAL;
        return -1;
    }
    if (fd < 0) {
        errno = EBADF;
        return -1;
    }
    if (uaio_would_exceed_cap(a, len)) {
        errno = ENOBUFS;
        return -ENOBUFS;
    }
#ifdef CONFIG_TLS
    if (fd < a->cap && a->fds[fd].tls) {
        dyn_tls_conn_t* t = a->fds[fd].tls;
        size_t woff = 0;

        if (len > (size_t)INT_MAX) {
            errno = EMSGSIZE;
            return -1;
        }
        if (a->fds[fd].hold.len > 0) {
            uint32_t life0 = a->fds[fd].life;
            uaio_hold_flush_now(a, fd);
            if (a->fds[fd].life != life0 || a->fds[fd].tls != t) {
                errno = ECONNRESET;
                return -1;
            }
        }
        while (woff < len) {
            int w = dyn_tls_write(t, (const uint8_t*)buf + woff, len - woff);
            if (w <= 0)
                return -1;
            woff += (size_t)w;
        }
        return uaio_tls_flush_wbio(a, fd, t, flags, cb, udata, 0);
    }
#endif
    return uaio_send_raw(a, fd, buf, len, flags, cb, udata);
}

int dyn_aio_send2(dyn_aio_t* a, int fd, const void* head, size_t head_len,
    const void* body, size_t body_len, int flags, dyn_aio_cb cb, void* udata)
{
    uaio_fd_t* s;
    if (!a) {
        errno = EINVAL;
        return -1;
    }
    if (uaio_would_exceed_cap2(a, head_len, body_len)) {
        errno = ENOBUFS;
        return -ENOBUFS;
    }
    if (fd < 0) {
        errno = EBADF;
        return -1;
    }
    if (uaio_fd_ensure(a, fd) < 0)
        return -1;
    s = &a->fds[fd];
#ifdef CONFIG_TLS
    if (!s->tls)
#endif
    {
        if ((flags & DYN_AIO_HOLD) && head_len <= DYN_AIO_HOLD_MAX && body_len <= DYN_AIO_HOLD_MAX - head_len) {
            size_t total = head_len + body_len;
            if (s->hold.len > 0 && total > DYN_AIO_HOLD_MAX - s->hold.len) {
                uint32_t life0 = s->life;
                uaio_hold_flush_now(a, fd);
                s = &a->fds[fd];
                if (s->life != life0) {
                    errno = ECONNRESET;
                    return -1;
                }
            }
            if (s->hold.len > 0 || (a->corked && !s->w_cur && !s->w_qhead)) {
                if (dyn_aio_hold_append2(&s->hold, head, head_len, body, body_len, cb, udata) < 0) {
                    errno = ENOMEM;
                    return -1;
                }
                uaio_queued_add(a, s, total);
                if (!s->hold.listed) {
                    s->hold.listed = 1;
                    s->hold.next = a->hold_head;
                    a->hold_head = fd;
                }
                return 0;
            }
        }
    }
    return dyn_aio_send2_concat(a, fd, head, head_len, body, body_len, flags, cb, udata);
}

int dyn_aio_sendfile(dyn_aio_t* a, int out_fd, int in_fd, off_t offset,
    size_t len, dyn_aio_cb cb, void* udata)
{
    uaio_fd_t* s;
    uaio_wnode_t *w, *q;

    if (!a || out_fd < 0) {
        errno = EINVAL;
        return -1;
    }
    if (len == 0) {
        close(in_fd);
        if (cb)
            cb(a, 0, NULL, 0, udata);
        return 0;
    }
    if (len > (size_t)UINT_MAX) {
        close(in_fd);
        errno = EINVAL;
        return -1;
    }
    if (uaio_fd_ensure(a, out_fd) < 0) {
        int e = errno;
        close(in_fd);
        errno = e;
        return -1;
    }
    s = &a->fds[out_fd];
    if (s->hold.len > 0) {
        uint32_t life0 = s->life;
        uaio_hold_flush_now(a, out_fd);
        s = &a->fds[out_fd];
        if (s->life != life0) {
            close(in_fd);
            errno = ECONNRESET;
            return -1;
        }
    }

    for (w = s->w_cur; w; w = w->next)
        if (w->kind == UW_FILE) {
            close(in_fd);
            errno = EBUSY;
            return -1;
        }
    for (q = s->w_qhead; q; q = q->next)
        if (q->kind == UW_FILE) {
            close(in_fd);
            errno = EBUSY;
            return -1;
        }

    w = (uaio_wnode_t*)calloc(1, sizeof(*w));
    if (!w) {
        close(in_fd);
        errno = ENOMEM;
        return -1;
    }
    if (uaio_pipe_open(w) < 0) {
        int e = errno;
        free(w);
        close(in_fd);
        errno = e;
        return -1;
    }
    w->kind = UW_FILE;
    w->fd = out_fd;
    w->in_fd = in_fd;
    w->off = offset;
    w->rem = (off_t)len;
    w->cb = cb;
    w->udata = udata;
    a->inflight++;
    if (s->w_qtail)
        s->w_qtail->next = w;
    else
        s->w_qhead = w;
    s->w_qtail = w;
    uaio_queued_add(a, s, len);
    uaio_wq_pump(a, out_fd);
    return 0;
}

int dyn_aio_close(dyn_aio_t* a, int fd)
{
    if (fd >= 0 && fd < a->cap) {
        uaio_fd_t* s = &a->fds[fd];
        uint32_t g, life0 = s->life;
        uaio_fd_t dead;
        if (s->hold.len > 0) {
            uaio_hold_flush_now(a, fd);
            s = &a->fds[fd];
            if (s->life != life0)
                return 0;
        }
        g = s->r_gen;
        if (s->r_op && a->inflight)
            a->inflight--;
        dyn_aio_hold_release(&s->hold);
        if (s->w_queued)
            uaio_queued_sub(a, s, s->w_queued);
        dead = *s;
        memset(s, 0, sizeof(*s));
        s->hold.listed = dead.hold.listed;
        s->hold.next = dead.hold.next;
        s->life = life0 + 1;
        uaio_held_free(dead.held);
#ifdef CONFIG_TLS
        if (dead.tls)
            dyn_tls_conn_free(dead.tls);
#endif
        s->r_gen = (g + 1) & UD_GEN_MASK;
        s->r_gen0 = s->r_gen;
        {
            struct io_uring_sqe* sqe = io_uring_sq_space_left(&a->ring) >= 2 ? uaio_sqe(a) : NULL;
            struct io_uring_sqe* cl = sqe ? uaio_sqe(a) : NULL;
            if (cl) {
                io_uring_prep_cancel_fd(sqe, fd, IORING_ASYNC_CANCEL_ALL);
                // hardlink so close still runs when cancel_fd returns -ENOENT
                sqe->flags |= IOSQE_IO_HARDLINK;
                io_uring_sqe_set_data64(sqe, UD(fd, UOP_CLOSE, 0));
                io_uring_prep_close(cl, fd);
                io_uring_sqe_set_data64(cl, UD(fd, UOP_CLOSE, 0));
                // a cancelled operation holds the socket until its task work runs: run it so close releases the socket
                io_uring_submit_and_get_events(&a->ring);
            } else {
                io_uring_submit(&a->ring);
                sqe = uaio_sqe(a);
                if (sqe) {
                    io_uring_prep_cancel_fd(sqe, fd, IORING_ASYNC_CANCEL_ALL);
                    io_uring_sqe_set_data64(sqe, UD(fd, UOP_CLOSE, 0));
                    io_uring_submit_and_get_events(&a->ring);
                }
                close(fd);
            }
        }
        // a receive armed this turn read its message header at the submit above: free it only now
        free(dead.r_msg);
        if (dead.w_cur) {
            uaio_wnode_t* w = dead.w_cur;
            dyn_aio_cb cb = w->cb;
            void* u = w->udata;
            w->dead = 1;
            w->cb = NULL;
            if (cb)
                cb(a, -ECONNRESET, NULL, 0, u);
        }
        {
            uaio_wnode_t* q = dead.w_qhead;
            while (q) {
                uaio_wnode_t* n = q->next;
                uaio_wnode_done(a, fd, q, -ECONNRESET);
                q = n;
            }
        }
        return 0;
    }
    close(fd);
    return 0;
}

size_t dyn_aio_queued(const dyn_aio_t* a, int fd)
{
    if (!a || fd < 0 || fd >= a->cap)
        return 0;
    return a->fds[fd].w_queued;
}

size_t dyn_aio_total_queued(const dyn_aio_t* a)
{
    return a ? a->total_w_queued : 0;
}

void dyn_aio_set_max_queued(dyn_aio_t* a, size_t max_bytes)
{
    if (!a)
        return;
    a->max_total_w_queued = max_bytes ? max_bytes : DYN_AIO_DEFAULT_MAX_QUEUED;
}

void dyn_aio_set_keepalive(int fd, int idle_s, int intvl_s, int cnt)
{
    int on = 1;
    if (fd < 0)
        return;
    (void)setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on));
    if (idle_s > 0) {
#if defined(TCP_KEEPIDLE)
        (void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle_s, sizeof(idle_s));
#elif defined(TCP_KEEPALIVE)
        (void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPALIVE, &idle_s, sizeof(idle_s));
#endif
    }
#ifdef TCP_KEEPINTVL
    if (intvl_s > 0)
        (void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl_s, sizeof(intvl_s));
#else
    (void)intvl_s;
#endif
#ifdef TCP_KEEPCNT
    if (cnt > 0)
        (void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof(cnt));
#else
    (void)cnt;
#endif
}

int dyn_aio_pool_register(dyn_aio_t* a, unsigned n, unsigned sz)
{
    (void)a;
    (void)n;
    (void)sz;
    return 0;
}
static uaio_disk_t* uaio_disk_new(dyn_aio_cb cb, void* udata, const char* path)
{
    uaio_disk_t* dc = (uaio_disk_t*)calloc(1, sizeof(*dc));
    if (!dc)
        return NULL;
    dc->cb = cb;
    dc->udata = udata;
    if (path) {
        size_t plen = strlen(path);
        if (plen < sizeof(dc->path_buf)) {
            memcpy(dc->path_buf, path, plen + 1);
            dc->path = dc->path_buf;
        } else {
            dc->path = strdup(path);
            if (!dc->path) {
                free(dc);
                return NULL;
            }
        }
    }
    return dc;
}

static int uaio_disk_go(dyn_aio_t* a, struct io_uring_sqe* sqe, uaio_disk_t* dc)
{
    if (!sqe) {
        uaio_disk_free(dc);
        errno = EAGAIN;
        return -1;
    }
    io_uring_sqe_set_data64(sqe, (uint64_t)(uintptr_t)dc | DISK_BIT);
    a->inflight++;
    return 0;
}

int dyn_aio_open(dyn_aio_t* a, const char* path, int flags,
    int mode, dyn_aio_cb cb, void* udata)
{
    uaio_disk_t* dc;
    struct io_uring_sqe* sqe;
    if (!a || !path)
        return -1;
    dc = uaio_disk_new(cb, udata, path);
    if (!dc)
        return -1;
    sqe = uaio_sqe(a);
    if (sqe)
        io_uring_prep_openat(sqe, AT_FDCWD, dc->path, flags, (mode_t)mode);
    return uaio_disk_go(a, sqe, dc);
}

int dyn_aio_read(dyn_aio_t* a, int fd, void* buf, size_t len, off_t off,
    dyn_aio_cb cb, void* udata)
{
    uaio_disk_t* dc;
    struct io_uring_sqe* sqe;
    if (!a || !buf)
        return -1;
    if (len > (size_t)UINT_MAX) {
        errno = EINVAL;
        return -1;
    }
    dc = uaio_disk_new(cb, udata, NULL);
    if (!dc)
        return -1;
    sqe = uaio_sqe(a);
    if (sqe)
        io_uring_prep_read(sqe, fd, buf, (unsigned)len,
            (off < 0) ? (uint64_t)-1 : (uint64_t)off);
    return uaio_disk_go(a, sqe, dc);
}

int dyn_aio_write(dyn_aio_t* a, int fd, const void* buf, size_t len, off_t off,
    dyn_aio_cb cb, void* udata)
{
    uaio_disk_t* dc;
    struct io_uring_sqe* sqe;
    if (!a || !buf)
        return -1;
    if (len > (size_t)UINT_MAX) {
        errno = EINVAL;
        return -1;
    }
    dc = uaio_disk_new(cb, udata, NULL);
    if (!dc)
        return -1;
    sqe = uaio_sqe(a);
    if (sqe)
        io_uring_prep_write(sqe, fd, buf, (unsigned)len,
            (off < 0) ? (uint64_t)-1 : (uint64_t)off);
    return uaio_disk_go(a, sqe, dc);
}

int dyn_aio_fsync(dyn_aio_t* a, int fd, int datasync, dyn_aio_cb cb, void* ud)
{
    uaio_disk_t* dc;
    struct io_uring_sqe* sqe;
    if (!a)
        return -1;
    dc = uaio_disk_new(cb, ud, NULL);
    if (!dc)
        return -1;
    sqe = uaio_sqe(a);
    if (sqe)
        io_uring_prep_fsync(sqe, fd, datasync ? IORING_FSYNC_DATASYNC : 0);
    return uaio_disk_go(a, sqe, dc);
}

int dyn_aio_disk_fd(const dyn_aio_t* a)
{
    (void)a;
    return -1;
}

struct dyn_evloop* dyn_aio_evloop(dyn_aio_t* a)
{
    return a ? a->evl : NULL;
}
static int uaio_connect_on(dyn_aio_t* a, int fd,
    const struct sockaddr_storage* sa,
    socklen_t salen, dyn_aio_cb cb, void* udata)
{
    struct io_uring_sqe* sqe;
    uaio_conn_t* cc;

    if (fd < 0) {
        errno = EINVAL;
        return -1;
    }
    cc = (uaio_conn_t*)malloc(sizeof(*cc));
    if (!cc) {
        errno = ENOMEM;
        return -1;
    }
    memcpy(&cc->sa, sa, sizeof(*sa));
    cc->salen = salen;
    cc->fd = fd;
    cc->cb = cb;
    cc->udata = udata;

    if (uaio_fd_ensure(a, fd) < 0) {
        free(cc);
        errno = ENOMEM;
        return -1;
    }
    a->fds[fd].r_op = UOP_CONNECT;
    a->fds[fd].r_cb = cb;
    a->fds[fd].r_udata = udata;
    a->fds[fd].r_gen = (a->fds[fd].r_gen + 1) & UD_GEN_MASK;
    cc->gen = a->fds[fd].r_gen;

    a->inflight++;
    sqe = uaio_sqe(a);
    if (!sqe) {
        free(cc);
        a->fds[fd].r_op = 0;
        a->fds[fd].r_cb = NULL;
        if (a->inflight)
            a->inflight--;
        errno = EAGAIN;
        return -1;
    }
    io_uring_prep_connect(sqe, fd, (struct sockaddr*)&cc->sa, cc->salen);
    io_uring_sqe_set_data64(sqe, (uint64_t)(uintptr_t)cc | CONN_BIT);
    cc->prev = NULL;
    cc->next = a->conns;
    if (a->conns)
        a->conns->prev = cc;
    a->conns = cc;
    return fd;
}

static int uaio_connect_sa(dyn_aio_t* a, const struct sockaddr_storage* sa,
    socklen_t salen, int fam,
    dyn_aio_cb cb, void* udata)
{
    int fd;

    fd = dyn_net_socket_cloexec(fam, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    dyn_net_set_nonblock(fd);
    if (fam != AF_UNIX)
        dyn_net_set_nodelay(fd);
    if (uaio_connect_on(a, fd, sa, salen, cb, udata) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

int dyn_aio_connect_addr(dyn_aio_t* a, const struct sockaddr_storage* sa,
    socklen_t salen, int fam,
    dyn_aio_cb cb, void* udata)
{
    if (!a || !sa) {
        errno = EINVAL;
        return -1;
    }
    return uaio_connect_sa(a, sa, salen, fam, cb, udata);
}

typedef struct {
    dyn_aio_t* aio;
    char* host;
    uint16_t port;
    dyn_aio_cb cb;
    void* udata;
    int fd;
    dyn_aio_cand_t* cand;
    int err;
    int past_return;
    char host_buf[128];
} uaio_resolve_t;

static void uaio_resolve_free(uaio_resolve_t* c)
{
    if (!c)
        return;
    free(c->cand);
    if (c->host && c->host != c->host_buf)
        free(c->host);
    free(c);
}

static void uaio_resolve_work(void* p)
{
    uaio_resolve_t* c = (uaio_resolve_t*)p;
    if (dyn_aio_cand_collect(c->host, c->port, c->cand) != 0)
        c->err = EINVAL;
}

static void uaio_cand_done(dyn_aio_t* a, int res, const uint8_t* buf,
    unsigned n, void* ud)
{
    dyn_aio_cand_t* cand = (dyn_aio_cand_t*)ud;
    (void)buf;
    (void)n;

    if (res != 0 && cand->i + 1 < cand->n) {
        cand->i++;
        if (dyn_aio_cand_refresh_fd(cand) == 0 && uaio_connect_on(a, cand->fd, &cand->addr[cand->i], cand->len[cand->i], uaio_cand_done, cand) >= 0)
            return;
    }
    if (cand->cb)
        cand->cb(a, res, NULL, 0, cand->udata);
    free(cand);
}

static void uaio_resolve_done(void* p)
{
    uaio_resolve_t* c = (uaio_resolve_t*)p;
    dyn_aio_t* a = c->aio;

    if (c->fd < 0 || c->fd >= a->cap || a->fds[c->fd].r_op != UOP_CONNECT || a->fds[c->fd].r_cb != c->cb || a->fds[c->fd].r_udata != c->udata) {
        uaio_resolve_free(c);
        return;
    }

    if (c->err == 0) {
        if (uaio_connect_on(a, c->fd, &c->cand->addr[0], c->cand->len[0],
                uaio_cand_done, c->cand)
            < 0) {
            c->err = errno ? errno : EIO;
        } else {
            c->cand = NULL;
        }
    }
    if (c->past_return) {
        if (c->err && c->cb)
            c->cb(a, -c->err, NULL, 0, c->udata);
        uaio_resolve_free(c);
    } else if (c->err) {
        close(c->fd);
    }
}

int dyn_aio_connect(dyn_aio_t* a, const char* host, uint16_t port,
    dyn_aio_cb cb, void* udata)
{
    struct addrinfo hints, *res = NULL;
    struct sockaddr_storage sa;
    socklen_t salen = 0;
    int fam = AF_INET, fd, r;
    char portstr[16];
    uaio_resolve_t* c;
#ifdef IPV6_V6ONLY
    int v6only = 0;
#endif

    if (!a || !host) {
        errno = EINVAL;
        return -1;
    }

    {
        struct in_addr in4;
        if (inet_pton(AF_INET, host, &in4) == 1) {
            struct sockaddr_in* s4 = (struct sockaddr_in*)&sa;
            memset(s4, 0, sizeof(*s4));
            s4->sin_family = AF_INET;
            s4->sin_port = htons(port);
            s4->sin_addr = in4;
            return dyn_aio_connect_addr(a, &sa, (socklen_t)sizeof(*s4), AF_INET, cb, udata);
        }
        if (strchr(host, ':') && !strchr(host, '%')) {
            struct in6_addr in6;
            if (inet_pton(AF_INET6, host, &in6) == 1) {
                struct sockaddr_in6* s6 = (struct sockaddr_in6*)&sa;
                memset(s6, 0, sizeof(*s6));
                s6->sin6_family = AF_INET6;
                s6->sin6_port = htons(port);
                s6->sin6_addr = in6;
                return dyn_aio_connect_addr(a, &sa, (socklen_t)sizeof(*s6), AF_INET6, cb, udata);
            }
        }
    }

    snprintf(portstr, sizeof(portstr), "%u", (unsigned)port);
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_NUMERICHOST;
    if (getaddrinfo(host, portstr, &hints, &res) == 0 && res) {
        int out;
        memcpy(&sa, res->ai_addr, res->ai_addrlen);
        salen = (socklen_t)res->ai_addrlen;
        fam = res->ai_family;
        freeaddrinfo(res);
        out = dyn_aio_connect_addr(a, &sa, salen, fam, cb, udata);
        return out;
    }
    if (res)
        freeaddrinfo(res);

    fd = socket(AF_INET6, SOCK_STREAM, 0);
    if (fd < 0) {
        if (dyn_aio_resolve(host, port, &sa, &salen, &fam) != 0) {
            errno = EINVAL;
            return -1;
        }
        return dyn_aio_connect_addr(a, &sa, salen, fam, cb, udata);
    }
    dyn_fd_set_cloexec(fd);
#ifdef IPV6_V6ONLY
    (void)setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof(v6only));
#endif
    dyn_net_set_nonblock(fd);
    dyn_net_set_nodelay(fd);

    c = (uaio_resolve_t*)calloc(1, sizeof(*c));
    if (c) {
        size_t hlen = strlen(host);
        if (hlen < sizeof(c->host_buf)) {
            memcpy(c->host_buf, host, hlen + 1);
            c->host = c->host_buf;
        } else {
            c->host = strdup(host);
        }
        c->cand = (dyn_aio_cand_t*)calloc(1, sizeof(*c->cand));
    }
    if (!c || !c->host || !c->cand) {
        close(fd);
        uaio_resolve_free(c);
        errno = ENOMEM;
        return -1;
    }
    c->aio = a;
    c->port = port;
    c->cb = cb;
    c->udata = udata;
    c->fd = fd;
    c->cand->fd = fd;
    c->cand->cb = cb;
    c->cand->udata = udata;

    if (uaio_fd_ensure(a, fd) < 0) {
        close(fd);
        uaio_resolve_free(c);
        errno = ENOMEM;
        return -1;
    }
    a->fds[fd].r_op = UOP_CONNECT;
    a->fds[fd].r_cb = cb;
    a->fds[fd].r_udata = udata;

    r = dyn_aio_offload(a, uaio_resolve_work, uaio_resolve_done, c);
    if (r == 1) {
        if (c->err) {
            int e = c->err;
            uaio_resolve_free(c);
            a->fds[fd].r_op = 0;
            a->fds[fd].r_cb = NULL;
            a->fds[fd].r_udata = NULL;
            errno = e;
            return -1;
        }
        fd = c->fd;
        c->cand = NULL;
        uaio_resolve_free(c);
        return fd;
    }
    if (r < 0) {
        close(fd);
        uaio_resolve_free(c);
        a->fds[fd].r_op = 0;
        a->fds[fd].r_cb = NULL;
        a->fds[fd].r_udata = NULL;
        errno = EINVAL;
        return -1;
    }
    c->past_return = 1;
    return fd;
}

int dyn_aio_unix_listen(dyn_aio_t* a, const char* path, int backlog)
{
    struct sockaddr_un sa;
    int fd;
    (void)a;
    if (!path || strlen(path) >= sizeof(sa.sun_path)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    fd = dyn_net_socket_cloexec(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    dyn_fd_set_nonblock(fd);
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    memcpy(sa.sun_path, path, strlen(path));
    if (dyn_unix_path_reclaim(path) < 0) {
        int e = errno;
        close(fd);
        errno = e;
        return -1;
    }
    if (bind(fd, (struct sockaddr*)&sa, sizeof(sa)) < 0 || listen(fd, backlog > 0 ? backlog : 128) < 0) {
        int e = errno;
        close(fd);
        errno = e;
        return -1;
    }
    return fd;
}

int dyn_aio_unix_connect(dyn_aio_t* a, const char* path, dyn_aio_cb cb, void* ud)
{
    struct sockaddr_storage ss;
    struct sockaddr_un* un = (struct sockaddr_un*)&ss;
    size_t n;

    if (!a || !path) {
        errno = EINVAL;
        return -1;
    }
    n = strlen(path);
    if (n >= sizeof(un->sun_path)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    memset(&ss, 0, sizeof(ss));
    un->sun_family = AF_UNIX;
    memcpy(un->sun_path, path, n + 1);
    return uaio_connect_sa(a, &ss, (socklen_t)(offsetof(struct sockaddr_un, sun_path) + n + 1),
        AF_UNIX, cb, ud);
}

int dyn_aio_udp_bind(dyn_aio_t* a, const char* host, uint16_t port)
{
    (void)a;
    return dyn_net_udp_socket(host, port);
}

int dyn_aio_recvfrom(dyn_aio_t* a, int fd, dyn_aio_dgram_cb cb, void* ud)
{
    uaio_fd_t* s;
    uaio_dgram_t* dg;

    if (!a || !cb || fd < 0) {
        errno = EINVAL;
        return -1;
    }
    if (uaio_fd_ensure(a, fd) < 0)
        return -1;
    s = &a->fds[fd];
    if (s->r_op == UOP_RECVFROM) {
        s->r_cb = (dyn_aio_cb)(void*)cb;
        s->r_udata = ud;
        return 0;
    }
    if (s->r_op) {
        errno = EBUSY;
        return -1;
    }
    dg = (uaio_dgram_t*)calloc(1, sizeof(*dg));
    if (!dg) {
        errno = ENOMEM;
        return -1;
    }
    dg->mh.msg_name = &dg->ss;
    dg->mh.msg_namelen = sizeof(dg->ss);
    dg->mh.msg_iov = &dg->iov;
    dg->mh.msg_iovlen = 1;
    s->r_cb = (dyn_aio_cb)(void*)cb;
    s->r_udata = ud;
    s->r_op = UOP_RECVFROM;
    s->r_multishot = 1;
    s->r_msg = dg;
    a->inflight++;
    if (uaio_arm_recvfrom(a, fd) < 0) {
        uaio_disarm_recvfrom(a, fd);
        errno = EAGAIN;
        return -1;
    }
    return 0;
}

int dyn_aio_watch_fd(dyn_aio_t* a, int fd,
    void (*cb)(dyn_aio_t*, int, void*), void* ud)
{
    struct io_uring_sqe* sqe;
    uaio_fd_t* s;

    if (!a || !cb || fd < 0) {
        errno = EINVAL;
        return -1;
    }
    if (uaio_fd_ensure(a, fd) < 0)
        return -1;
    s = &a->fds[fd];
    if (s->r_op == UOP_WATCH) {
        s->r_cb = (dyn_aio_cb)(void*)cb;
        s->r_udata = ud;
        return 0;
    }
    if (s->r_op) {
        errno = EBUSY;
        return -1;
    }
    s->r_cb = (dyn_aio_cb)(void*)cb;
    s->r_udata = ud;
    s->r_op = UOP_WATCH;
    s->r_gen = (s->r_gen + 1) & UD_GEN_MASK;
    a->inflight++;
    sqe = uaio_sqe(a);
    if (!sqe) {
        s->r_op = 0;
        s->r_cb = NULL;
        s->r_udata = NULL;
        if (a->inflight)
            a->inflight--;
        errno = EAGAIN;
        return -1;
    }
    io_uring_prep_poll_multishot(sqe, fd, POLLIN);
    io_uring_sqe_set_data64(sqe, UD(fd, UOP_WATCH, s->r_gen));
    return 0;
}

int dyn_aio_unwatch_fd(dyn_aio_t* a, int fd)
{
    uaio_fd_t* s;
    uint64_t ud;
    struct io_uring_sqe* sqe;

    if (!a || fd < 0 || fd >= a->cap)
        return -1;
    s = &a->fds[fd];
    if (s->r_op != UOP_WATCH)
        return 0;
    ud = UD(fd, UOP_WATCH, s->r_gen);
    s->r_op = 0;
    s->r_cb = NULL;
    s->r_udata = NULL;
    if (a->inflight)
        a->inflight--;
    s->r_gen = (s->r_gen + 1) & UD_GEN_MASK;
    sqe = uaio_sqe(a);
    if (sqe) {
        io_uring_prep_cancel64(sqe, ud, 0);
        io_uring_sqe_set_data64(sqe, UD(fd, UOP_CLOSE, 0));
    }
    return 0;
}

int dyn_aio_sendto(dyn_aio_t* a, int fd, const void* buf, size_t len,
    const struct sockaddr* peer, unsigned peerlen)
{
    ssize_t n;
    (void)a;
    n = dyn_send_eintr(fd, buf, len, peer, (socklen_t)peerlen);
    return n < 0 ? -1 : (int)n;
}

static int uaio_arm_timer(dyn_aio_t* a)
{
    struct io_uring_sqe* sqe;
    if (a->timer_armed)
        return 0;
    sqe = uaio_sqe(a);
    if (!sqe)
        return -1;
    io_uring_prep_read(sqe, a->tfd, &a->tick_buf, sizeof(a->tick_buf), 0);
    io_uring_sqe_set_data64(sqe, UD(a->tfd, UOP_TIMER, 0));
    a->timer_armed = 1;
    return 0;
}

static void uaio_keep_ticking(dyn_aio_t* a)
{
    if (a->tick_ms && !a->timer_armed)
        uaio_arm_timer(a);
}

int dyn_aio_set_timer(dyn_aio_t* a, unsigned period_ms)
{
    struct itimerspec its;
    if (!a) {
        errno = EINVAL;
        return -1;
    }
    if (a->tfd < 0) {
        a->tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
        if (a->tfd < 0)
            return -1;
    }
    memset(&its, 0, sizeof(its));
    if (period_ms == 0) {
        a->tick_ms = 0;
        return timerfd_settime(a->tfd, 0, &its, NULL);
    }
    a->tick_ms = period_ms;
    its.it_interval.tv_sec = period_ms / 1000;
    its.it_interval.tv_nsec = (long)(period_ms % 1000) * 1000000L;
    its.it_value = its.it_interval;
    if (timerfd_settime(a->tfd, 0, &its, NULL) < 0)
        return -1;
    if (uaio_arm_timer(a) < 0)
        return -1;
    if (io_uring_submit(&a->ring) < 0)
        return -1;
    uaio_rearm_evfd(a);
    return 0;
}
void dyn_aio_disk_drain(dyn_aio_t* a) { (void)a; }
int dyn_aio_cancel(dyn_aio_t* a, dyn_aio_cb cb, void* udata)
{
    int fd, n = 0;
    if (!a)
        return -1;
    for (fd = 0; fd < a->cap; fd++) {
        uaio_fd_t* s = &a->fds[fd];
        uint64_t ud;
        uint32_t g, k;
        struct io_uring_sqe* sqe;
        for (k = 0; k < s->hold.ncb; k++)
            if (s->hold.cbs[k].cb == cb && s->hold.cbs[k].udata == udata) {
                s->hold.cbs[k].cb = NULL;
                n++;
            }
        if (s->r_cb != cb || s->r_udata != udata)
            continue;
        if (s->r_op != UOP_ACCEPT && s->r_op != UOP_RECV && s->r_op != UOP_RECVFROM && s->r_op != UOP_WATCH && s->r_op != UOP_CONNECT)
            continue;
        g = s->r_gen;
        ud = UD(fd, s->r_op, g);
        s->r_cb = NULL;
        s->r_udata = NULL;
        s->r_op = 0;
        s->r_multishot = 0;
        if (a->inflight)
            a->inflight--;
        if (s->r_msg) {
            // a receive armed this turn is still in the SQ ring and reads this header when submitted
            if (io_uring_sq_ready(&a->ring))
                io_uring_submit(&a->ring);
            free(s->r_msg);
            s->r_msg = NULL;
        }
        s->r_gen = (g + 1) & UD_GEN_MASK;
        if (UD_OP(ud) == UOP_RECV)
            uaio_keep_mark(s, fd);
        sqe = uaio_sqe(a);
        if (sqe) {
            // a connect is queued under its own record, not under this descriptor's tag
            if (UD_OP(ud) == UOP_CONNECT)
                io_uring_prep_cancel_fd(sqe, fd, IORING_ASYNC_CANCEL_ALL);
            else
                io_uring_prep_cancel64(sqe, ud, 0);
            io_uring_sqe_set_data64(sqe, UD(fd, UOP_CLOSE, 0));
        }
        n++;
    }
    return n;
}

#endif
