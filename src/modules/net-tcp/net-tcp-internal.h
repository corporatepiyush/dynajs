#ifndef NET_TCP_INTERNAL_H
#define NET_TCP_INTERNAL_H

#include "dyna-nat.h"
#include "core/dyn-harden.h"
#include "dyna-aio.h"
#include "core/dyn-timer.h"
#include "core/dyn-frame.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_NET)

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include "dyna-tls.h"

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

void js_std_set_io_reactor(JSContext* ctx, int fd,
    void (*drain)(void* udata), void* udata);

static inline const char* net_str(JSContext* ctx, JSValueConst v, const char* what)
{
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "%s must be a string", what);
        return NULL;
    }
    return dyn_nat_cstring_nonul(ctx, v, what);
}

static inline int net_num(JSContext* ctx, JSValueConst v, const char* what, int64_t* out)
{
    double d;
    if (!JS_IsNumber(v)) {
        JS_ThrowTypeError(ctx, "%s must be a number", what);
        return -1;
    }
    if (JS_ToFloat64(ctx, &d, v))
        return -1;
    if (!(d >= -9007199254740991.0 && d <= 9007199254740991.0)) {
        JS_ThrowRangeError(ctx, "%s must be a finite number within 2^53", what);
        return -1;
    }
    if (d != (double)(int64_t)d) {
        JS_ThrowRangeError(ctx, "%s must be an integer", what);
        return -1;
    }
    return JS_ToInt64(ctx, out, v);
}

typedef struct dyn_tcp dyn_tcp_t;

typedef struct dyn_frame_spec dyn_frame_spec_t;

#define TCP_NHANDLERS 6

// eb[0..1] of dyn_tcp_t: ud of a pending happy-eyeballs connect; fds closed by eb_fail and tcp_detach_conns
typedef struct eb_attempt {
    dyn_tcp_t* owner;
    int idx;
    int fd;
} eb_attempt_t;

// One connection: owned by owner->conns (or owner->pending_conn until connected); freed when refs reaches 0
typedef struct dyn_tcp_conn {
    // owner: NULLed by tcp_detach_conns when the server dies first; an ownerless conn must not touch server or aio
    dyn_tcp_t* owner;
    int fd;
    // closed: set once together with dyn_aio_close(fd); afterwards no I/O, handler call or c->fd use is allowed
    int closed;
    // refs: owner link (list or pending_conn, dropped by tcp_conn_drop) + TCPConn object (finalizer) + 1 per in-flight call
    int refs;
    int drain_armed;
    uint64_t hwm;
    // jsobj: strong self reference while open (also marked by dyn_tcp_gc_mark); tcp_conn_drop frees it
    JSValue jsobj;
    // lnext, lprev: link in owner->conns; tcp_list_unlink removes it on close, tcp_detach_conns clears every entry
    struct dyn_tcp_conn *lnext, *lprev;
    uint64_t last_ms;
    int paused;
    int eof;
    int delivering;
    // tap: streams() callback owned by c; freed by tcp_conn_drop or the finalizer
    JSValue tap;
    // dec, fq: owned by c, freed in tcp_conn_release; fq holds owned JSValues that tcp_frames_clear frees earlier
    dyn_frame_t* dec;
    JSValue* fq;
    size_t fq_head;
    size_t fq_len;
    size_t fq_cap;
    int frame_err;
    int frame_err_told;
    int eof_pending;
    int pumping;
#ifdef CONFIG_TLS
    // tls: owned by c, freed in tcp_conn_release or when tcp_conn_start fails
    dyn_tls_conn_t* tls;
    // tls_pbuf: owned 16 KiB plaintext coalescing buffer, cleansed on flush and freed in tcp_conn_release
    uint8_t* tls_pbuf;
    size_t tls_pbuf_len;
    int tls_up;
    int tls_flush_queued;
#endif
} dyn_tcp_conn_t;

// Owned by its DynResource wrapper (dyn_tcp_dispose); freed by dyn_tcp_teardown, deferred while in_cb > 0
struct dyn_tcp {
    JSContext* ctx;
    JSRuntime* rt;
    dyn_aio_t* aio;
    int listen_fd;
    uint16_t port;
    int started;
    int client;
    char* path;
    int path_bound;
    dev_t path_dev;
    ino_t path_ino;
    // h_*: owned JSValues, freed in dyn_tcp_teardown and marked by dyn_tcp_gc_mark
    JSValue h_connect, h_data, h_close, h_drain, h_frame, h_error;
    // spec: counted reference (frame_spec_ref), dropped in dyn_tcp_teardown
    dyn_frame_spec_t* spec;
    uint64_t hwm;
    // self_pending: strong ref to the JS object while a client connects; dropped by tcp_release_pending or tcp_client_idle
    JSValue self_pending;
    // self_listen: strong ref to the JS object while a server listens (tcp_pin_live); tcp_release_listen drops it
    JSValue self_listen;
    // self_weak: borrowed this_val, holds no reference; tcp_pin_live may Dup it, teardown resets it
    JSValue self_weak;

    // pending_conn: connecting conn until tcp_on_connect moves it to conns; eb_fail, the connect sweep or detach free it
    dyn_tcp_conn_t* pending_conn;

    // conns, conns_tail: LRU-ordered (newest at head, oldest at tail); tcp_detach_conns empties it
    dyn_tcp_conn_t* conns;
    dyn_tcp_conn_t* conns_tail;
    int nconns;
    int max_conns;
    uint64_t idle_ms;
    uint64_t connect_deadline_ms;
    int hooked;
    // released: the reactor reference was already returned (dyn_net_reactor_release); return it only once
    int released;
    uint64_t n_refused;
    uint64_t n_idle_closed;
    eb_attempt_t eb[2];
    // in_cb: JS callbacks running; while > 0 dispose only sets closing and tcp_gone() frees t later: touch nothing then
    int in_cb;
    int closing;
    uint64_t eb_deadline_ms;
    uint64_t eb_stagger_ms;
    uint16_t eb_port;
    int eb_done;
    int eb_err;
    int eb_sec_pending;
    char eb_sec_ip[INET6_ADDRSTRLEN];
    // eb_dns: pending DNS job; teardown NULLs its owner and eb_dns_done frees it under a reactor hold
    struct eb_dns* eb_dns;
#ifdef CONFIG_TLS
    // tls_ctx, tls_servername: owned by t, freed in dyn_tcp_teardown
    dyn_tls_ctx_t* tls_ctx;
    char* tls_servername;
#endif
};

extern JSClassID dyn_tcp_class_id;

extern JSClassID dyn_tcp_conn_class_id;

void dyn_tcp_teardown(dyn_tcp_t* t);

static inline int tcp_gone(dyn_tcp_t* t)
{
    if (t->closing && t->in_cb == 0) {
        dyn_tcp_teardown(t);
        return 1;
    }
    return 0;
}

void dyn_tcp_conn_finalizer(JSRuntime* rt, JSValue val);

void tcp_conn_drop(JSRuntime* rt, dyn_tcp_conn_t* c);

static inline void tcp_release_pending(JSRuntime* rt, dyn_tcp_t* t);

void tcp_client_idle(dyn_tcp_t* t);

void tcp_hold_sweep(JSContext* ctx, JSRuntime* rt, void* opaque);

#ifdef CONFIG_TLS
int tls_flush(dyn_tcp_conn_t* c);
#endif

void tcp_list_unlink(dyn_tcp_conn_t* c);

void tcp_conn_close(dyn_tcp_conn_t* c);

void tcp_conn_sent(dyn_aio_t* aio, int res, const uint8_t* buf,
    unsigned len, void* ud);

JSValue dyn_tcp_conn_buffered(JSContext* ctx, JSValueConst this_val);

JSValue dyn_tcp_conn_write(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv);

JSValue dyn_tcp_conn_close_method(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv);

JSValue dyn_tcp_conn_pause(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic);

JSValue dyn_tcp_conn_paused(JSContext* ctx, JSValueConst this_val);

JSValue dyn_tcp_conn_end(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv);

JSValue dyn_tcp_conn_streams(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv);

void dyn_tcp_conn_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func);

void tcp_report_connect(dyn_tcp_t* t, JSValueConst obj, const char* err);

#ifdef CONFIG_TLS
void tls_fail(dyn_tcp_conn_t* c, const char* fallback);

DYN_MUST_USE int tcp_setup_tls_server(JSContext* ctx, dyn_tcp_t* t, JSValueConst opts);

DYN_MUST_USE int tcp_setup_tls(JSContext* ctx, dyn_tcp_t* t, JSValueConst opts,
    const char* host);
#endif

DYN_MUST_USE int tcp_conn_start(dyn_tcp_t* t, dyn_tcp_conn_t* c);

void tcp_sweep(void* udata);

static inline void tcp_release_pending(JSRuntime* rt, dyn_tcp_t* t)
{
    JSValue v = t->self_pending;
    t->self_pending = JS_UNDEFINED;
    JS_RemoveShutdownSweep(rt, tcp_hold_sweep, t);
    JS_FreeValueRT(rt, v);
}

void tcp_listen_sweep(JSContext* ctx, JSRuntime* rt, void* opaque);

static inline void tcp_release_listen(JSRuntime* rt, dyn_tcp_t* t)
{
    JSValue v = t->self_listen;
    if (JS_IsUndefined(v))
        return;
    t->self_listen = JS_UNDEFINED;
    JS_RemoveShutdownSweep(rt, tcp_listen_sweep, t);
    JS_FreeValueRT(rt, v);
}

void tcp_on_connect(dyn_aio_t* aio, int res, const uint8_t* buf,
    unsigned len, void* ud);

DYN_MUST_USE int eb_resolve(const char* host, uint16_t port,
    char out[2][INET6_ADDRSTRLEN], int numeric_only);

void eb_sweep(void* udata);

// DNS job: freed by eb_dns_done (or eb_dns_free/eb_dns_cancel); owner is NULL once t was torn down
typedef struct eb_dns {
    dyn_tcp_t* owner;
    dyn_aio_t* aio;
    struct eb_dns* next_wait;
    char* host;
    uint16_t port;
    int failed;
    // sync: set while dyn_aio_offload may run eb_dns_done inline; eb_dns_done then leaves the job to the caller
    int sync;
    // held: tcp_detach_conns took a reactor hold (rt) for the job; eb_dns_done gives it back
    int held;
    int queued;
    JSRuntime* rt;
    uint64_t fallback;
    char ips[2][INET6_ADDRSTRLEN];
} eb_dns_t;

DYN_MUST_USE int eb_arm(dyn_tcp_t* t, char ips[2][INET6_ADDRSTRLEN], uint16_t port,
    uint64_t fallback);

void eb_dns_free(eb_dns_t* d);

DYN_MUST_USE int eb_dns_submit(dyn_aio_t* aio, eb_dns_t* d);

int eb_dns_cancel(eb_dns_t* d);

void eb_dns_kick(void);

void eb_dns_work(void* p);

void eb_dns_done(void* p);

void dyn_tcp_dispose(void* native);

dyn_tcp_t* tcp_new(JSContext* ctx);

static inline void tcp_conn_touch(dyn_tcp_conn_t* c)
{
    dyn_tcp_t* t = c->owner;
    c->last_ms = dyn_timer_now_ms();
    if (t && c->lprev) {
        c->lprev->lnext = c->lnext;
        if (c->lnext)
            c->lnext->lprev = c->lprev;
        else
            t->conns_tail = c->lprev;
        c->lprev = NULL;
        c->lnext = t->conns;
        if (t->conns)
            t->conns->lprev = c;
        t->conns = c;
    }
}

static inline int tcp_arm_sweep(dyn_tcp_t* t)
{
    if (t->hooked || (!t->idle_ms && !t->connect_deadline_ms))
        return 0;
    if (dyn_net_on_tick(tcp_sweep, t) < 0)
        return -1;
    t->hooked = 1;
    return 0;
}

DYN_MUST_USE int tcp_read_bounds(JSContext* ctx, dyn_tcp_t* t, JSValueConst o,
    int is_client);

const char* tcp_unix_path(JSContext* ctx, JSValueConst v);

DYN_MUST_USE int tcp_collect_handlers(JSContext* ctx, JSValueConst h, JSValue out[TCP_NHANDLERS]);

void tcp_install_handlers(dyn_tcp_t* t, JSValue v[TCP_NHANDLERS]);

DYN_MUST_USE int tcp_check_decoder(JSContext* ctx, dyn_tcp_t* t, const char* fn);

extern JSClassID dyn_frame_spec_class_id;

extern const JSCFunctionListEntry dyn_frame_funcs[3];

void frame_spec_unref(dyn_frame_spec_t* s);

dyn_frame_spec_t* frame_spec_ref(dyn_frame_spec_t* s);

dyn_frame_spec_t* frame_spec_from(JSContext* ctx, JSValueConst v, const char* fn);

dyn_frame_t* frame_spec_instantiate(const dyn_frame_spec_t* s);

DYN_MUST_USE int dyn_frame_spec_register(JSContext* ctx);

JSValue dyn_tcp_conn_set_decoder(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv);

void tcp_conn_release(JSRuntime* rt, dyn_tcp_conn_t* c);

JSValue dyn_tcp_connect_method(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv);

JSValue dyn_tcp_connect_happy(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv);

// Owned by its DynResource (dyn_udp_dispose); while a delivery runs it waits in udp_grave until udp_grave_flush
typedef struct dyn_udp {
    JSValue h_message;
    JSContext* ctx;
    JSRuntime* rt;
    dyn_aio_t* aio;
    int fd;
    int started;
    // dead: parked in udp_grave; udp_on_message must not run the handler, only udp_grave_flush frees it
    int dead;
    uint16_t port;
    uint8_t v6;
} dyn_udp_t;

_Static_assert(sizeof(dyn_udp_t) <= 56,
    "dyn_udp_t regained padding: reorder largest-first");

extern JSClassID dyn_udp_class_id;

void dyn_udp_gc_mark(JSRuntime* rt, JSValueConst val,
    JS_MarkFunc* mark_func);

JSValue dyn_udp_ctor(JSContext* ctx, JSValueConst new_target, int argc,
    JSValueConst* argv);

JSValue dyn_udp_start(JSContext* ctx, JSValueConst this_val, int argc,
    JSValueConst* argv);

JSValue dyn_udp_send(JSContext* ctx, JSValueConst this_val, int argc,
    JSValueConst* argv);

JSValue dyn_udp_get_port(JSContext* ctx, JSValueConst this_val);

#endif

#endif
