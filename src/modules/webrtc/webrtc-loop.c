#include "webrtc-internal.h"
#include "webrtc-loop.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_WEBRTC) && defined(CONFIG_TLS)

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../dyna-aio.h"
#include "../../dyna-nat.h"

struct wrt_rt_bridge {
    JSRuntime* rt;
    JSContext* ctx;
    struct dyn_aio* js_aio;
    wrt_bridge_drain_fn drain_fn;
    int wake_fd[2];
    _Atomic uint32_t wake_armed;
    struct wjs_pc** pcs;
    size_t npcs;
    size_t cap_pcs;
    int draining;
    struct wrt_rt_bridge* next;
};

typedef struct {
    wrt_loop_sync_fn fn;
    wrt_pc* pc;
    void* ud;
    int rc;
    int done;
} wrt_sync_req;

typedef struct {
    pthread_mutex_t exec_mu;
    pthread_mutex_t sync_mu;
    pthread_cond_t sync_cv;
    pthread_t thr;
    struct dyn_aio* aio;
    int wake_fd[2];
    _Atomic uint32_t wake_armed;
    _Atomic uint32_t stop;
    int started;
    int init_state;
    int atexit_reg;
    wrt_pc** pcs;
    size_t npcs;
    size_t cap_pcs;
    wrt_sync_req* sync_req;
} wrt_loop_state;

static wrt_loop_state g_loop = {
    .exec_mu = PTHREAD_MUTEX_INITIALIZER,
    .sync_mu = PTHREAD_MUTEX_INITIALIZER,
    .sync_cv = PTHREAD_COND_INITIALIZER,
    .wake_fd = { -1, -1 }
};

static pthread_mutex_t g_bridge_mu = PTHREAD_MUTEX_INITIALIZER;
static struct wrt_rt_bridge* g_bridges = NULL;

static int wrt_make_pipe(int fds[2])
{
    if (pipe(fds) != 0)
        return -1;
    for (int i = 0; i < 2; i++) {
        int fl = fcntl(fds[i], F_GETFL, 0);
        if (fl >= 0)
            (void)fcntl(fds[i], F_SETFL, fl | O_NONBLOCK);
        (void)fcntl(fds[i], F_SETFD, FD_CLOEXEC);
    }
    return 0;
}

static void wrt_drain_pipe(int fd)
{
    uint8_t buf[64];
    for (;;) {
        ssize_t r = read(fd, buf, sizeof(buf));
        if (r <= 0)
            break;
    }
}

static void wrt_loop_poke(void)
{
    if (atomic_exchange_explicit(&g_loop.wake_armed, 1u, memory_order_acq_rel) == 0u) {
        uint8_t b = 1u;
        ssize_t r;
        do {
            r = write(g_loop.wake_fd[1], &b, 1u);
        } while (r < 0 && errno == EINTR);
    }
}

void wrt_ev_ring_init(wrt_ev_ring* r)
{
    memset(r, 0, sizeof(*r));
    atomic_init(&r->head, 0u);
    atomic_init(&r->tail, 0u);
}

void wrt_ev_ring_free(wrt_ev_ring* r)
{
    uint32_t t = atomic_load_explicit(&r->tail, memory_order_relaxed);
    uint32_t h = atomic_load_explicit(&r->head, memory_order_relaxed);
    while (t != h) {
        wrt_ev_batch* s = &r->slots[t & WRT_EV_RING_MASK];
        free(s->evs);
        free(s->arena);
        s->evs = NULL;
        s->arena = NULL;
        s->nev = 0u;
        s->arena_len = 0u;
        t++;
    }
    atomic_store_explicit(&r->tail, h, memory_order_relaxed);
}

int wrt_ev_ring_has_data(const wrt_ev_ring* r)
{
    uint32_t h = atomic_load_explicit(&r->head, memory_order_acquire);
    uint32_t t = atomic_load_explicit(&r->tail, memory_order_relaxed);
    return h != t;
}

int wrt_ev_ring_pop(wrt_ev_ring* r, wrt_ev_batch* out)
{
    uint32_t t = atomic_load_explicit(&r->tail, memory_order_relaxed);
    uint32_t h = atomic_load_explicit(&r->head, memory_order_acquire);
    if (t == h)
        return 0;
    *out = r->slots[t & WRT_EV_RING_MASK];
    r->slots[t & WRT_EV_RING_MASK].evs = NULL;
    r->slots[t & WRT_EV_RING_MASK].arena = NULL;
    r->slots[t & WRT_EV_RING_MASK].nev = 0u;
    r->slots[t & WRT_EV_RING_MASK].arena_len = 0u;
    atomic_store_explicit(&r->tail, t + 1u, memory_order_release);
    return 1;
}

int wrt_pc_publish_events(wrt_pc* pc)
{
    if (!pc || pc->nev == 0u)
        return 0;
    uint32_t h = atomic_load_explicit(&pc->ev_ring.head, memory_order_relaxed);
    uint32_t t = atomic_load_explicit(&pc->ev_ring.tail, memory_order_acquire);
    if ((uint32_t)(h - t) >= WRT_EV_RING_CAP)
        return 1;
    wrt_ev_batch* s = &pc->ev_ring.slots[h & WRT_EV_RING_MASK];
    s->evs = pc->evs;
    s->nev = pc->nev;
    s->arena = pc->arena;
    s->arena_len = pc->arena_len;
    pc->evs = NULL;
    pc->nev = 0u;
    pc->cap_ev = 0u;
    pc->arena = NULL;
    pc->arena_len = 0u;
    pc->arena_cap = 0u;
    atomic_store_explicit(&pc->ev_ring.head, h + 1u, memory_order_release);
    return 1;
}

void wrt_rt_bridge_wake(struct wrt_rt_bridge* br)
{
    if (!br || br->wake_fd[1] < 0)
        return;
    if (atomic_exchange_explicit(&br->wake_armed, 1u, memory_order_acq_rel) == 0u) {
        uint8_t b = 1u;
        ssize_t r;
        do {
            r = write(br->wake_fd[1], &b, 1u);
        } while (r < 0 && errno == EINTR);
    }
}

static void wrt_rt_bridge_destroy(JSRuntime* rt, struct wrt_rt_bridge* br)
{
    pthread_mutex_lock(&g_bridge_mu);
    struct wrt_rt_bridge** pp = &g_bridges;
    while (*pp && *pp != br)
        pp = &(*pp)->next;
    if (*pp == br)
        *pp = br->next;
    pthread_mutex_unlock(&g_bridge_mu);

    if (br->js_aio && br->wake_fd[0] >= 0)
        (void)dyn_aio_unwatch_fd(br->js_aio, br->wake_fd[0]);
    if (br->wake_fd[0] >= 0)
        close(br->wake_fd[0]);
    if (br->wake_fd[1] >= 0)
        close(br->wake_fd[1]);
    free(br->pcs);
    free(br);
    dyn_net_reactor_release_rt(rt);
}

static void wrt_js_wake_cb(dyn_aio_t* aio, int fd, void* ud)
{
    struct wrt_rt_bridge* br = (struct wrt_rt_bridge*)ud;
    (void)aio;
    wrt_drain_pipe(fd);
    atomic_store_explicit(&br->wake_armed, 0u, memory_order_release);
    if (br->draining)
        return;
    br->draining = 1;
    size_t i = 0u;
    while (i < br->npcs) {
        struct wjs_pc* p = br->pcs[i];
        br->drain_fn(br->ctx, p);
        if (i < br->npcs && br->pcs[i] == p)
            i++;
    }
    br->draining = 0;
    if (br->npcs == 0u)
        wrt_rt_bridge_destroy(br->rt, br);
}

struct wrt_rt_bridge* wrt_rt_bridge_add(JSContext* ctx, struct wjs_pc* p, wrt_bridge_drain_fn drain_fn)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    pthread_mutex_lock(&g_bridge_mu);
    struct wrt_rt_bridge* br = g_bridges;
    while (br && br->rt != rt)
        br = br->next;
    pthread_mutex_unlock(&g_bridge_mu);

    if (!br) {
        struct dyn_aio* js_aio = dyn_net_reactor_acquire(ctx);
        if (!js_aio)
            return NULL;
        br = (struct wrt_rt_bridge*)calloc(1u, sizeof(*br));
        if (!br) {
            dyn_net_reactor_release_rt(rt);
            return NULL;
        }
        br->rt = rt;
        br->ctx = ctx;
        br->js_aio = js_aio;
        br->drain_fn = drain_fn;
        br->wake_fd[0] = -1;
        br->wake_fd[1] = -1;
        atomic_init(&br->wake_armed, 0u);
        if (wrt_make_pipe(br->wake_fd) < 0) {
            free(br);
            dyn_net_reactor_release_rt(rt);
            return NULL;
        }
        if (dyn_aio_watch_fd(js_aio, br->wake_fd[0], wrt_js_wake_cb, br) < 0) {
            close(br->wake_fd[0]);
            close(br->wake_fd[1]);
            free(br);
            dyn_net_reactor_release_rt(rt);
            return NULL;
        }
        pthread_mutex_lock(&g_bridge_mu);
        br->next = g_bridges;
        g_bridges = br;
        pthread_mutex_unlock(&g_bridge_mu);
    }

    for (size_t i = 0u; i < br->npcs; i++) {
        if (br->pcs[i] == p)
            return br;
    }
    if (br->npcs == br->cap_pcs) {
        size_t nc = br->cap_pcs ? br->cap_pcs * 2u : 8u;
        if (nc > SIZE_MAX / sizeof(br->pcs[0]))
            return NULL;
        struct wjs_pc** np = (struct wjs_pc**)realloc(br->pcs, nc * sizeof(br->pcs[0]));
        if (!np)
            return NULL;
        br->pcs = np;
        br->cap_pcs = nc;
    }
    br->pcs[br->npcs++] = p;
    return br;
}

void wrt_rt_bridge_remove(JSRuntime* rt, struct wrt_rt_bridge* br, struct wjs_pc* p)
{
    if (!br)
        return;
    for (size_t i = 0u; i < br->npcs; i++) {
        if (br->pcs[i] == p) {
            br->pcs[i] = br->pcs[br->npcs - 1u];
            br->npcs--;
            break;
        }
    }
    if (br->npcs == 0u && !br->draining)
        wrt_rt_bridge_destroy(rt, br);
}

static void wrt_loop_on_rx_notify(wrt_pc* pc)
{
    pc->rx_tick_due = 1;
}

static void* wrt_loop_main(void* arg)
{
    (void)arg;
    struct wrt_rt_bridge* wake_list[64];
    struct dyn_aio* aio = dyn_aio_new(512u, 0u);
    pthread_mutex_lock(&g_loop.exec_mu);
    g_loop.aio = aio;
    g_loop.init_state = aio ? 1 : -1;
    pthread_cond_broadcast(&g_loop.sync_cv);
    pthread_mutex_unlock(&g_loop.exec_mu);
    if (!aio)
        return NULL;

    int bfd = dyn_aio_backend_fd(aio);
    uint64_t earliest = UINT64_MAX;

    while (!atomic_load_explicit(&g_loop.stop, memory_order_acquire)) {
        struct pollfd pfds[2];
        pfds[0].fd = bfd;
        pfds[0].events = POLLIN;
        pfds[0].revents = 0;
        pfds[1].fd = g_loop.wake_fd[0];
        pfds[1].events = POLLIN;
        pfds[1].revents = 0;

        int timeout_ms = -1;
        if (earliest != UINT64_MAX) {
            uint64_t now = wrt_now_us();
            if (earliest <= now) {
                timeout_ms = 0;
            } else {
                uint64_t diff_ms = (earliest - now + 999u) / 1000u;
                timeout_ms = diff_ms > 60000u ? 60000 : (int)diff_ms;
                if (timeout_ms < 1)
                    timeout_ms = 1;
            }
        }

        int pr = poll(pfds, 2u, timeout_ms);
        if (pr < 0 && errno == EINTR)
            continue;

        if (pfds[1].revents & POLLIN)
            wrt_drain_pipe(g_loop.wake_fd[0]);
        atomic_store_explicit(&g_loop.wake_armed, 0u, memory_order_release);

        size_t nwake = 0u;
        pthread_mutex_lock(&g_loop.exec_mu);

        if (g_loop.sync_req) {
            wrt_sync_req* req = g_loop.sync_req;
            g_loop.sync_req = NULL;
            req->rc = req->fn(req->pc, req->ud);
            if (req->pc && wrt_pc_publish_events(req->pc) && req->pc->bridge && nwake < 64u)
                wake_list[nwake++] = req->pc->bridge;
            req->done = 1;
            pthread_cond_broadcast(&g_loop.sync_cv);
        }

        if (pfds[0].revents & POLLIN)
            dyn_aio_drain(aio);
        else
            (void)dyn_aio_run_us(aio, 0);

        uint64_t now = wrt_now_us();
        earliest = UINT64_MAX;
        for (size_t i = 0u; i < g_loop.npcs; i++) {
            wrt_pc* pc = g_loop.pcs[i];
            if (!pc || pc->closed)
                continue;
            uint32_t wf = atomic_exchange_explicit(&pc->wake_flags, 0u, memory_order_acq_rel);
            if ((wf & WRT_WAKE_TICK) || pc->rx_tick_due || pc->next_tick <= now) {
                pc->rx_tick_due = 0;
                pc->next_tick = wrt_pc_tick(pc, now);
            }
            if ((wf & WRT_WAKE_FLUSH) || pc->sctp)
                wrt_pc_flush(pc);
            if (wrt_pc_publish_events(pc) && pc->bridge) {
                int dup = 0;
                for (size_t k = 0u; k < nwake; k++) {
                    if (wake_list[k] == pc->bridge) {
                        dup = 1;
                        break;
                    }
                }
                if (!dup && nwake < 64u)
                    wake_list[nwake++] = pc->bridge;
            }
            if (!pc->closed && pc->next_tick < earliest)
                earliest = pc->next_tick;
        }

        pthread_mutex_unlock(&g_loop.exec_mu);

        for (size_t k = 0u; k < nwake; k++)
            wrt_rt_bridge_wake(wake_list[k]);
    }
    pthread_mutex_lock(&g_loop.exec_mu);
    g_loop.aio = NULL;
    pthread_mutex_unlock(&g_loop.exec_mu);
    dyn_aio_free(aio);
    return NULL;
}

static void wrt_loop_atexit(void)
{
    pthread_mutex_lock(&g_loop.sync_mu);
    if (!g_loop.started) {
        pthread_mutex_unlock(&g_loop.sync_mu);
        return;
    }
    atomic_store_explicit(&g_loop.stop, 1u, memory_order_release);
    wrt_loop_poke();
    pthread_t thr = g_loop.thr;
    g_loop.started = 0;
    pthread_mutex_unlock(&g_loop.sync_mu);

    (void)pthread_join(thr, NULL);

    if (g_loop.aio) {
        dyn_aio_free(g_loop.aio);
        g_loop.aio = NULL;
    }
    if (g_loop.wake_fd[0] >= 0) {
        close(g_loop.wake_fd[0]);
        g_loop.wake_fd[0] = -1;
    }
    if (g_loop.wake_fd[1] >= 0) {
        close(g_loop.wake_fd[1]);
        g_loop.wake_fd[1] = -1;
    }
    free(g_loop.pcs);
    g_loop.pcs = NULL;
    g_loop.npcs = 0u;
    g_loop.cap_pcs = 0u;
}

static int wrt_loop_ensure_started(void)
{
    pthread_mutex_lock(&g_loop.sync_mu);
    if (g_loop.started) {
        pthread_mutex_unlock(&g_loop.sync_mu);
        return 0;
    }
    if (wrt_make_pipe(g_loop.wake_fd) < 0) {
        pthread_mutex_unlock(&g_loop.sync_mu);
        return -1;
    }
    atomic_store_explicit(&g_loop.stop, 0u, memory_order_release);
    atomic_store_explicit(&g_loop.wake_armed, 0u, memory_order_release);
    pthread_mutex_lock(&g_loop.exec_mu);
    g_loop.init_state = 0;
    pthread_mutex_unlock(&g_loop.exec_mu);
    if (pthread_create(&g_loop.thr, NULL, wrt_loop_main, NULL) != 0) {
        close(g_loop.wake_fd[0]);
        close(g_loop.wake_fd[1]);
        g_loop.wake_fd[0] = -1;
        g_loop.wake_fd[1] = -1;
        pthread_mutex_unlock(&g_loop.sync_mu);
        return -1;
    }
    pthread_mutex_lock(&g_loop.exec_mu);
    while (g_loop.init_state == 0)
        pthread_cond_wait(&g_loop.sync_cv, &g_loop.exec_mu);
    int init_ok = g_loop.init_state > 0;
    pthread_mutex_unlock(&g_loop.exec_mu);
    if (!init_ok) {
        (void)pthread_join(g_loop.thr, NULL);
        close(g_loop.wake_fd[0]);
        close(g_loop.wake_fd[1]);
        g_loop.wake_fd[0] = -1;
        g_loop.wake_fd[1] = -1;
        pthread_mutex_unlock(&g_loop.sync_mu);
        return -1;
    }
    g_loop.started = 1;
    if (!g_loop.atexit_reg) {
        g_loop.atexit_reg = 1;
        atexit(wrt_loop_atexit);
    }
    pthread_mutex_unlock(&g_loop.sync_mu);
    return 0;
}

int wrt_loop_sync(wrt_loop_sync_fn fn, wrt_pc* pc, void* ud)
{
    if (wrt_loop_ensure_started() < 0)
        return -1;
    wrt_sync_req req;
    req.fn = fn;
    req.pc = pc;
    req.ud = ud;
    req.rc = 0;
    req.done = 0;

    pthread_mutex_lock(&g_loop.sync_mu);
    pthread_mutex_lock(&g_loop.exec_mu);
    g_loop.sync_req = &req;
    wrt_loop_poke();
    while (!req.done)
        pthread_cond_wait(&g_loop.sync_cv, &g_loop.exec_mu);
    pthread_mutex_unlock(&g_loop.exec_mu);
    pthread_mutex_unlock(&g_loop.sync_mu);
    return req.rc;
}

static int wrt_attach_op(wrt_pc* pc, void* ud)
{
    struct wrt_rt_bridge* br = (struct wrt_rt_bridge*)ud;
    for (size_t i = 0u; i < g_loop.npcs; i++) {
        if (g_loop.pcs[i] == pc)
            return 0;
    }
    if (g_loop.npcs == g_loop.cap_pcs) {
        size_t nc = g_loop.cap_pcs ? g_loop.cap_pcs * 2u : 16u;
        if (nc > SIZE_MAX / sizeof(g_loop.pcs[0]))
            return -1;
        wrt_pc** np = (wrt_pc**)realloc(g_loop.pcs, nc * sizeof(g_loop.pcs[0]));
        if (!np)
            return -1;
        g_loop.pcs = np;
        g_loop.cap_pcs = nc;
    }
    g_loop.pcs[g_loop.npcs++] = pc;
    pc->aio = g_loop.aio;
    pc->bridge = br;
    pc->notify = wrt_loop_on_rx_notify;
    pc->on_loop = 1;
    pc->next_tick = UINT64_MAX;
    return 0;
}

int wrt_loop_attach(wrt_pc* pc, struct wrt_rt_bridge* br)
{
    if (!pc || !br)
        return -1;
    if (pc->on_loop)
        return 0;
    return wrt_loop_sync(wrt_attach_op, pc, br);
}

static int wrt_detach_close_op(wrt_pc* pc, void* ud)
{
    (void)ud;
    wrt_pc_close(pc);
    for (size_t i = 0u; i < g_loop.npcs; i++) {
        if (g_loop.pcs[i] == pc) {
            g_loop.pcs[i] = g_loop.pcs[g_loop.npcs - 1u];
            g_loop.npcs--;
            break;
        }
    }
    pc->on_loop = 0;
    pc->aio = NULL;
    pc->bridge = NULL;
    pc->notify = NULL;
    return 0;
}

void wrt_loop_detach_close(wrt_pc* pc)
{
    if (!pc)
        return;
    if (!pc->on_loop) {
        wrt_pc_close(pc);
        return;
    }
    (void)wrt_loop_sync(wrt_detach_close_op, pc, NULL);
}

void wrt_loop_wake_pc(wrt_pc* pc, uint32_t flags)
{
    if (!pc || !pc->on_loop)
        return;
    atomic_fetch_or_explicit(&pc->wake_flags, flags, memory_order_release);
    wrt_loop_poke();
}

void wrt_loop_enter(void)
{
    pthread_mutex_lock(&g_loop.exec_mu);
}

void wrt_loop_leave(void)
{
    pthread_mutex_unlock(&g_loop.exec_mu);
}

int wrt_loop_is_running(void)
{
    pthread_mutex_lock(&g_loop.sync_mu);
    int r = g_loop.started;
    pthread_mutex_unlock(&g_loop.sync_mu);
    return r;
}

#endif
