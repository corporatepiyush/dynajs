#include "net-tcp-internal.h"
#include "../../core/dyn-errstr.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_NET)

#include <stdatomic.h>

#define DNS_MAX_INFLIGHT 16
#define DNS_MAX_WAITERS 256

static _Atomic int eb_dns_inflight;
static _Thread_local eb_dns_t* eb_dns_wait_head;
static _Thread_local eb_dns_t* eb_dns_wait_tail;
static _Thread_local int eb_dns_wait_len;
static _Thread_local int eb_dns_kicking;

static int eb_dns_try_acquire(void)
{
    int cur = atomic_load_explicit(&eb_dns_inflight, memory_order_relaxed);
    while (cur < DNS_MAX_INFLIGHT) {
        if (atomic_compare_exchange_weak_explicit(&eb_dns_inflight, &cur, cur + 1,
                memory_order_acquire, memory_order_relaxed))
            return 1;
    }
    return 0;
}

int eb_resolve(const char* host, uint16_t port,
    char out[2][INET6_ADDRSTRLEN], int numeric_only)
{
    struct addrinfo hints, *res = NULL, *ai;
    char portstr[16];

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (numeric_only)
        hints.ai_flags = AI_NUMERICHOST;
    snprintf(portstr, sizeof(portstr), "%u", (unsigned)port);
    if (getaddrinfo(host, portstr, &hints, &res) != 0 || !res)
        return -1;
    for (ai = res; ai; ai = ai->ai_next) {
        if (out[0][0] == 0 && ai->ai_family == AF_INET) {
            struct sockaddr_in v4;
            memcpy(&v4, ai->ai_addr, sizeof v4);
            inet_ntop(AF_INET, &v4.sin_addr, out[0], INET6_ADDRSTRLEN);
        } else if (out[1][0] == 0 && ai->ai_family == AF_INET6) {
            struct sockaddr_in6 v6;
            memcpy(&v6, ai->ai_addr, sizeof v6);
            inet_ntop(AF_INET6, &v6.sin6_addr, out[1], INET6_ADDRSTRLEN);
        }
    }
    freeaddrinfo(res);
    return 0;
}

static void eb_fail(dyn_tcp_t* t, const char* msg)
{
    JSContext* ctx = t->ctx;
    dyn_aio_t* aio = t->aio;
    dyn_tcp_conn_t* c = t->pending_conn;
    int i;

    t->pending_conn = NULL;
    t->eb_done = 1;
    t->eb_deadline_ms = 0;
    t->eb_stagger_ms = 0;
    t->eb_sec_pending = 0;
    for (i = 0; i < 2; i++)
        if (t->eb[i].fd >= 0) {
            dyn_aio_close(aio, t->eb[i].fd);
            t->eb[i].fd = -1;
        }
    if (c && !c->closed) {
        c->closed = 1;
        if (c->fd >= 0)
            dyn_aio_close(aio, c->fd);
        c->fd = -1;
        tcp_conn_drop(JS_GetRuntime(ctx), c);
    }
    tcp_report_connect(t, JS_UNDEFINED, msg);
}

static void eb_on_connect(dyn_aio_t* aio, int res, const uint8_t* buf,
    unsigned len, void* ud);

static int eb_start_secondary(dyn_tcp_t* t)
{
    int fd;
    if (!t->eb_sec_pending || t->eb_done)
        return 0;
    t->eb_sec_pending = 0;
    t->eb_stagger_ms = 0;
    fd = dyn_aio_connect(t->aio, t->eb_sec_ip, t->eb_port, eb_on_connect, &t->eb[0]);
    if (fd >= 0) {
        t->eb[0].fd = fd;
        return 1;
    }
    return -1;
}

void eb_sweep(void* udata)
{
    dyn_tcp_t* t = (dyn_tcp_t*)udata;
    uint64_t now;
    if (!t->eb_done) {
        now = dyn_timer_now_ms();
        if (t->eb_sec_pending && now >= t->eb_stagger_ms) {
            if (eb_start_secondary(t) < 0 && t->eb[1].fd < 0)
                eb_fail(t, "connectHappy: connect failed");
        } else if (t->eb_deadline_ms && now >= t->eb_deadline_ms) {
            eb_fail(t, "connectHappy: timed out");
        }
    }
    // Kick queued DNS waiters last so JS callbacks cannot UAF t.
    if (eb_dns_wait_head)
        eb_dns_kick();
}

static void eb_on_connect(dyn_aio_t* aio, int res, const uint8_t* buf,
    unsigned len, void* ud)
{
    eb_attempt_t* att = (eb_attempt_t*)ud;
    dyn_tcp_t* t = att->owner;
    int fd = att->fd;
    int idx = att->idx;
    (void)buf;
    (void)len;

    att->fd = -1;
    if (t->eb_done) {
        if (fd >= 0)
            dyn_aio_close(aio, fd);
        return;
    }
    if (res != 0) {
        char msg[192];
        if (fd >= 0)
            dyn_aio_close(aio, fd);
        t->eb_err = -res;
        if (t->eb_sec_pending && eb_start_secondary(t) > 0)
            return;
        if (t->eb[1 - idx].fd >= 0)
            return;
        snprintf(msg, sizeof(msg), "connectHappy: connect failed: %s",
            dyn_errstr(t->eb_err));
        eb_fail(t, msg);
        return;
    }
    t->eb_done = 1;
    t->eb_deadline_ms = 0;
    t->eb_stagger_ms = 0;
    t->eb_sec_pending = 0;
    if (t->eb[1 - idx].fd >= 0) {
        dyn_aio_close(aio, t->eb[1 - idx].fd);
        t->eb[1 - idx].fd = -1;
    }
    if (t->pending_conn) {
        t->pending_conn->fd = fd;
        tcp_on_connect(aio, 0, NULL, 0, t->pending_conn);
    } else if (fd >= 0) {
        dyn_aio_close(aio, fd);
    }
}

int eb_arm(dyn_tcp_t* t, char ips[2][INET6_ADDRSTRLEN], uint16_t port,
    uint64_t fallback)
{
    uint64_t now = dyn_timer_now_ms();
    int fd, n_armed = 0;

    t->eb_port = port;
    t->eb_sec_pending = 0;
    t->eb_stagger_ms = 0;
    t->eb_sec_ip[0] = 0;
    if (ips[1][0] && ips[0][0] && fallback > 0) {
        fd = dyn_aio_connect(t->aio, ips[1], port, eb_on_connect, &t->eb[1]);
        if (fd >= 0) {
            t->eb[1].fd = fd;
            memcpy(t->eb_sec_ip, ips[0], INET6_ADDRSTRLEN);
            t->eb_sec_pending = 1;
            t->eb_stagger_ms = now + fallback;
            t->eb_deadline_ms = now + (fallback <= UINT64_MAX / 2 ? fallback * 2 : fallback);
            return 1;
        }
        t->eb_deadline_ms = now + fallback;
        fd = dyn_aio_connect(t->aio, ips[0], port, eb_on_connect, &t->eb[0]);
        if (fd >= 0) {
            t->eb[0].fd = fd;
            return 1;
        }
        return 0;
    }
    t->eb_deadline_ms = now + fallback;
    if (ips[1][0]) {
        fd = dyn_aio_connect(t->aio, ips[1], port, eb_on_connect, &t->eb[1]);
        if (fd >= 0) {
            t->eb[1].fd = fd;
            n_armed++;
        }
    }
    if (ips[0][0]) {
        fd = dyn_aio_connect(t->aio, ips[0], port, eb_on_connect, &t->eb[0]);
        if (fd >= 0) {
            t->eb[0].fd = fd;
            n_armed++;
        }
    }
    return n_armed;
}

void eb_dns_free(eb_dns_t* d)
{
    free(d->host);
    free(d);
}

int eb_dns_submit(dyn_aio_t* aio, eb_dns_t* d)
{
    d->aio = aio;
    if (!eb_dns_wait_head && eb_dns_try_acquire()) {
        int r = dyn_aio_offload(aio, eb_dns_work, eb_dns_done, d);
        if (r < 0)
            atomic_fetch_sub_explicit(&eb_dns_inflight, 1, memory_order_release);
        return r;
    }
    if (eb_dns_wait_len >= DNS_MAX_WAITERS)
        return -1;
    d->next_wait = NULL;
    d->queued = 1;
    if (eb_dns_wait_tail)
        eb_dns_wait_tail->next_wait = d;
    else
        eb_dns_wait_head = d;
    eb_dns_wait_tail = d;
    eb_dns_wait_len++;
    return 0;
}

int eb_dns_cancel(eb_dns_t* d)
{
    eb_dns_t **pp, *prev = NULL;
    if (!d->queued)
        return 0;
    for (pp = &eb_dns_wait_head; *pp; prev = *pp, pp = &(*pp)->next_wait) {
        if (*pp == d) {
            *pp = d->next_wait;
            if (eb_dns_wait_tail == d)
                eb_dns_wait_tail = prev;
            d->next_wait = NULL;
            d->queued = 0;
            eb_dns_wait_len--;
            eb_dns_free(d);
            return 1;
        }
    }
    d->queued = 0;
    return 0;
}

void eb_dns_kick(void)
{
    if (eb_dns_kicking)
        return;
    eb_dns_kicking = 1;
    while (eb_dns_wait_head && eb_dns_try_acquire()) {
        eb_dns_t* d = eb_dns_wait_head;
        int r;
        eb_dns_wait_head = d->next_wait;
        if (!eb_dns_wait_head)
            eb_dns_wait_tail = NULL;
        d->next_wait = NULL;
        d->queued = 0;
        eb_dns_wait_len--;
        r = dyn_aio_offload(d->aio, eb_dns_work, eb_dns_done, d);
        if (r < 0) {
            atomic_fetch_sub_explicit(&eb_dns_inflight, 1, memory_order_release);
            d->failed = 1;
            eb_dns_done(d);
        }
    }
    eb_dns_kicking = 0;
}

void eb_dns_work(void* p)
{
    eb_dns_t* d = (eb_dns_t*)p;
    if (eb_resolve(d->host, d->port, d->ips, 0) < 0
        || (!d->ips[0][0] && !d->ips[1][0]))
        d->failed = 1;
    atomic_fetch_sub_explicit(&eb_dns_inflight, 1, memory_order_release);
}

void eb_dns_done(void* p)
{
    eb_dns_t* d = (eb_dns_t*)p;
    dyn_tcp_t* t = d->owner;

    if (d->sync)
        return;
    if (!t) {
        JSRuntime* rt = d->rt;
        int held = d->held;
        eb_dns_free(d);
        if (held)
            dyn_net_reactor_release_rt(rt);
        eb_dns_kick();
        return;
    }
    t->eb_dns = NULL;
    if (!t->eb_done) {
        if (d->failed)
            eb_fail(t, "connectHappy: DNS resolution failed");
        else if (eb_arm(t, d->ips, d->port, d->fallback) == 0)
            eb_fail(t, "connectHappy: connect failed");
    }
    eb_dns_free(d);
    eb_dns_kick();
}

#endif
