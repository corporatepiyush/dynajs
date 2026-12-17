#include "dyna-nat.h"
#include "core/dyn-harden.h"
#include "core/dyn-errstr.h"
#include "core/dyn-prng.h"
#include "core/dyn-timer.h"
#include "core/natsk/natsk.h"
#include "cutils.h"
#include "dyna-aio.h"
#include "dyna-class.h"

#ifdef CONFIG_TLS
#include "dyna-tls.h"
#endif

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_NATS)

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

#define NATS_ST_INIT 0
#define NATS_ST_CONNECTING 1
#define NATS_ST_WAIT_INFO 2
#define NATS_ST_TLS_HANDSHAKE 3
#define NATS_ST_CONNECT_PING 4
#define NATS_ST_CONNECTED 5
#define NATS_ST_DRAINING 6
#define NATS_ST_DEAD 7

#define NATS_DEFAULT_MAX_PAYLOAD (1024u * 1024u)
#define NATS_MIN_MAX_PAYLOAD 1024u
#define NATS_MAX_MAX_PAYLOAD (64u * 1024u * 1024u)
#define NATS_DEFAULT_CONNECT_MS 10000u
#define NATS_DEFAULT_REQUEST_MS 5000u
#define NATS_SUB_MAX_QUEUE 65536u
#define NATS_SUB_DEFAULT_MAX_BYTES (4u * 1024u * 1024u)
#define NATS_OUT_HIGH_WATER (4u * 1024u * 1024u)
#define NATS_FLUSH_IMMED_BYTES 65536u
#define NATS_MAX_FLUSH 256
#define NATS_MAX_HEADERS 1024u
#define NATS_STACK_HEADERS 64u

#define NATS_FLUSH_NORMAL 0
#define NATS_FLUSH_SUB_DRAIN 1
#define NATS_FLUSH_CLIENT_DRAIN 2

static JSClassID dyn_nats_class_id;
static JSClassID dyn_nats_sub_class_id;
static JSClassID nats_err_holder_id;
static _Thread_local int nats_in_final;

static const char* const nats_ctor_keys[] = {
    "url",
    "host",
    "port",
    "tls",
    "ca",
    "cert",
    "key",
    "insecure",
    "name",
    "token",
    "user",
    "pass",
    "headers",
    "noResponders",
    "echo",
    "connectTimeoutMs",
    "maxPayload",
};

static const char* const nats_pub_keys[] = {
    "reply",
    "headers",
};

static const char* const nats_sub_keys[] = {
    "queue",
    "max",
    "callback",
    "maxPendingBytes",
};

static const char* const nats_req_keys[] = {
    "timeoutMs",
    "headers",
};

typedef struct dyn_nats dyn_nats_t;
typedef struct dyn_nats_sub dyn_nats_sub_t;

typedef struct {
    JSValue resolve;
    JSValue reject;
} nats_waiter_t;

// Subscription state; owned by its JS NATSSubscription object and referenced by client while active
struct dyn_nats_sub {
    dyn_nats_sub_t* next;
    JSContext* ctx;
    JSRuntime* rt;
    dyn_nats_t* client;
    JSValue client_obj;
    JSValue sub_obj;
    uint64_t sid;
    char* subject;
    char* queue;
    uint64_t max_msgs;
    uint64_t received;
    int closed;
    int draining;
    int slow_consumer;
    JSValue callback;
    JSValue* msg_queue;
    size_t* msg_sizes;
    size_t qbytes;
    size_t max_pending_bytes;
    uint32_t mhead;
    uint32_t mtail;
    uint32_t mcap;
    nats_waiter_t* waiters;
    uint32_t whead;
    uint32_t wtail;
    uint32_t wcap;
};

// Pending request/reply entry; owned by client reqs list until resolved, timed out, or closed
typedef struct dyn_nats_req {
    struct dyn_nats_req* next;
    uint64_t sid;
    uint64_t deadline_ms;
    JSValue resolve;
    JSValue reject;
} dyn_nats_req_t;

// Pending FIFO PING/PONG waiter; owned by client flushes list
typedef struct dyn_nats_flush {
    struct dyn_nats_flush* next;
    int kind;
    JSValue resolve;
    JSValue reject;
    JSValue sub_obj;
    dyn_nats_sub_t* sub;
} dyn_nats_flush_t;

// Client state; owned by its DynResource (dyn_nats_dispose), teardown deferred while cb_depth > 0
struct dyn_nats {
    JSContext* ctx;
    JSRuntime* rt;
    dyn_aio_t* aio;
    int fd;
    int state;
    int hooked;
    int released;
    int closing;
    int close_emitted;
    int cb_depth;
    int in_parse;

    char* host;
    uint16_t port;
    int use_tls;
    int tls_active;
    int insecure;
    char* name;
    char* token;
    char* user;
    char* pass;
    int opt_headers;
    int opt_no_responders;
    int opt_echo;
    uint64_t connect_timeout_ms;
    uint64_t connect_deadline_ms;
    size_t max_payload;
    uint64_t next_sid;
    uint64_t inbox_rng;

    uint8_t* rbuf;
    size_t rlen;
    size_t rpos;
    size_t rcap;

    natsk_buf_t obuf;
    int obuf_sensitive;
    int flush_queued;
    int rx_paused;

    JSValue self;
    int self_held;
    JSValue h_error;
    JSValue h_close;
    JSValue connect_resolve;
    JSValue connect_reject;
    JSValue server_info;

    dyn_nats_sub_t* subs;
    uint32_t n_subs;
    dyn_nats_req_t* reqs;
    uint32_t n_reqs;
    dyn_nats_flush_t* fhead;
    dyn_nats_flush_t* ftail;
    uint32_t n_flushes;

#ifdef CONFIG_TLS
    dyn_tls_ctx_t* tls_ctx;
    dyn_tls_conn_t* tls_conn;
    char* tls_ca;
    char* tls_cert;
    char* tls_key;
#endif
};

static void dyn_nats_teardown(dyn_nats_t* g);
static void nats_client_sweep(JSContext* ctx, JSRuntime* rt, void* opaque);
static void nats_on_recv(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud);
static void nats_on_connect(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud);
static void nats_tick(void* udata);
static void nats_flush_drop(dyn_nats_t* g);
static void nats_rx_maybe_resume(dyn_nats_t* g);
static _Thread_local dyn_nats_t* nats_flush_pending[NATS_MAX_FLUSH];
static _Thread_local int nats_n_flush;

static void nats_wipe(void* p, size_t n)
{
    volatile unsigned char* v = (volatile unsigned char*)p;
    while (n--)
        *v++ = 0;
}

static void nats_free_secret(char* s)
{
    if (!s)
        return;
    nats_wipe(s, strlen(s));
    free(s);
}

static int nats_gone(const dyn_nats_t* g)
{
    return !g || g->closing || g->state == NATS_ST_DEAD;
}

static void nats_cb_exit(dyn_nats_t* g)
{
    if (g->cb_depth > 0)
        g->cb_depth--;
    if (g->cb_depth == 0 && g->closing)
        dyn_nats_teardown(g);
}

static JSValue nats_release_job(JSContext* ctx, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)argc;
    (void)argv;
    return JS_UNDEFINED;
}

static int nats_has_activity(const dyn_nats_t* g)
{
    if (!JS_IsUndefined(g->connect_resolve))
        return 1;
    if (g->n_subs > 0 || g->n_reqs > 0 || g->n_flushes > 0)
        return 1;
    return 0;
}

static void nats_hold(JSContext* ctx, JSValueConst obj, dyn_nats_t* g)
{
    if (g->self_held)
        return;
    g->self = JS_DupValue(ctx, obj);
    g->self_held = 1;
    JS_AddShutdownSweep(g->rt, nats_client_sweep, g);
}

static void nats_release_if_idle(dyn_nats_t* g)
{
    JSValue s;
    if (!g->self_held || nats_has_activity(g))
        return;
    s = g->self;
    g->self = JS_UNDEFINED;
    g->self_held = 0;
    JS_RemoveShutdownSweep(g->rt, nats_client_sweep, g);
    if (JS_EnqueueJob(g->ctx, nats_release_job, 1, (JSValueConst*)&s) < 0) {
        g->self = s;
        g->self_held = 1;
        JS_AddShutdownSweep(g->rt, nats_client_sweep, g);
        return;
    }
    JS_FreeValue(g->ctx, s);
}

static JSValue nats_make_error(JSContext* ctx, const char* msg, const char* code)
{
    JSValue err = JS_NewError(ctx);
    JSValue holder, s;
    if (JS_IsException(err))
        return JS_EXCEPTION;
    holder = JS_GetClassProto(ctx, nats_err_holder_id);
    if (JS_IsObject(holder)) {
        JSValue proto = JS_GetPropertyStr(ctx, holder, "proto");
        if (JS_IsException(proto)) {
            JS_FreeValue(ctx, holder);
            JS_FreeValue(ctx, err);
            return JS_EXCEPTION;
        }
        if (JS_IsObject(proto))
            (void)JS_SetPrototype(ctx, err, proto);
        JS_FreeValue(ctx, proto);
    }
    JS_FreeValue(ctx, holder);
    s = JS_NewString(ctx, msg ? msg : "");
    if (JS_IsException(s)
        || JS_DefinePropertyValueStr(ctx, err, "message", s, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0) {
        JS_FreeValue(ctx, err);
        return JS_EXCEPTION;
    }
    s = JS_NewString(ctx, (code && code[0]) ? code : "NATS_ERROR");
    if (JS_IsException(s)
        || JS_DefinePropertyValueStr(ctx, err, "code", s, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, err);
        return JS_EXCEPTION;
    }
    return err;
}

static JSValue nats_throw_error(JSContext* ctx, const char* msg, const char* code)
{
    JSValue err = nats_make_error(ctx, msg, code);
    if (JS_IsException(err))
        return JS_EXCEPTION;
    return JS_Throw(ctx, err);
}

static JSValue nats_error_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    const char* msg = "";
    const char* code = "NATS_ERROR";
    JSValue err;
    (void)new_target;

    if (argc > 0 && !JS_IsUndefined(argv[0])) {
        msg = JS_ToCString(ctx, argv[0]);
        if (!msg)
            return JS_EXCEPTION;
    }
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        code = JS_ToCString(ctx, argv[1]);
        if (!code) {
            if (argc > 0 && !JS_IsUndefined(argv[0]))
                JS_FreeCString(ctx, msg);
            return JS_EXCEPTION;
        }
    }
    err = nats_make_error(ctx, msg, code);
    if (argc > 0 && !JS_IsUndefined(argv[0]))
        JS_FreeCString(ctx, msg);
    if (argc > 1 && !JS_IsUndefined(argv[1]))
        JS_FreeCString(ctx, code);
    return err;
}

static const JSClassDef nats_err_holder_class = {
    "NATSErrorHolder",
};

static int nats_register_error(JSContext* ctx, JSModuleDef* m)
{
    JSValue base, errproto, proto, ctor, holder;

    if (dyn_class_ensure(ctx, &nats_err_holder_id, &nats_err_holder_class) < 0)
        return -1;
    holder = JS_GetClassProto(ctx, nats_err_holder_id);
    if (JS_IsObject(holder)) {
        ctor = JS_GetPropertyStr(ctx, holder, "ctor");
        JS_FreeValue(ctx, holder);
        if (JS_IsException(ctor))
            return -1;
        return JS_SetModuleExport(ctx, m, "NATSError", ctor);
    }
    JS_FreeValue(ctx, holder);
    base = JS_NewError(ctx);
    if (JS_IsException(base))
        return -1;
    errproto = JS_GetPrototype(ctx, base);
    JS_FreeValue(ctx, base);
    if (JS_IsException(errproto))
        return -1;
    proto = JS_NewObjectProto(ctx, errproto);
    JS_FreeValue(ctx, errproto);
    if (JS_IsException(proto))
        return -1;
    {
        JSValue name_v = JS_NewString(ctx, "NATSError");
        if (JS_IsException(name_v)
            || JS_DefinePropertyValueStr(ctx, proto, "name", name_v,
                JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE)
                < 0) {
            JS_FreeValue(ctx, proto);
            return -1;
        }
    }
    ctor = JS_NewCFunction2(ctx, nats_error_ctor, "NATSError", 2, JS_CFUNC_constructor_or_func, 0);
    if (JS_IsException(ctor)) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    if (JS_SetConstructor(ctx, ctor, proto) < 0) {
        JS_FreeValue(ctx, proto);
        JS_FreeValue(ctx, ctor);
        return -1;
    }
    holder = JS_NewObjectProto(ctx, JS_NULL);
    if (JS_IsException(holder)
        || JS_SetPropertyStr(ctx, holder, "ctor", JS_DupValue(ctx, ctor)) < 0
        || JS_SetPropertyStr(ctx, holder, "proto", JS_DupValue(ctx, proto)) < 0) {
        JS_FreeValue(ctx, holder);
        JS_FreeValue(ctx, proto);
        JS_FreeValue(ctx, ctor);
        return -1;
    }
    JS_FreeValue(ctx, proto);
    JS_SetClassProto(ctx, nats_err_holder_id, holder);
    return JS_SetModuleExport(ctx, m, "NATSError", ctor);
}

static void nats_call_fn1(JSContext* ctx, JSValueConst fn, JSValue arg)
{
    if (JS_IsFunction(ctx, fn)) {
        JSValueConst a[1] = { arg };
        JSValue r = JS_Call(ctx, fn, JS_UNDEFINED, 1, a);
        if (JS_IsException(r))
            dyn_exc_drop(ctx);
        JS_FreeValue(ctx, r);
    }
    JS_FreeValue(ctx, arg);
}

static void nats_emit_error(dyn_nats_t* g, JSValue err)
{
    if (nats_in_final || !g) {
        JS_FreeValueRT(g ? g->rt : NULL, err);
        return;
    }
    if (JS_IsFunction(g->ctx, g->h_error)) {
        JSValue fn = JS_DupValue(g->ctx, g->h_error);
        nats_call_fn1(g->ctx, fn, err);
        JS_FreeValue(g->ctx, fn);
    } else {
        JS_FreeValue(g->ctx, err);
    }
}

static void nats_emit_close(dyn_nats_t* g)
{
    JSValue fn;
    if (!g || g->close_emitted || nats_in_final)
        return;
    g->close_emitted = 1;
    if (!JS_IsFunction(g->ctx, g->h_close))
        return;
    fn = JS_DupValue(g->ctx, g->h_close);
    JSValue r = JS_Call(g->ctx, fn, JS_UNDEFINED, 0, NULL);
    if (JS_IsException(r))
        dyn_exc_drop(g->ctx);
    JS_FreeValue(g->ctx, r);
    JS_FreeValue(g->ctx, fn);
}

static JSValue nats_iter_result(JSContext* ctx, JSValue val, int done)
{
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o)) {
        JS_FreeValue(ctx, val);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, o, "value", val, JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "done", JS_NewBool(ctx, done), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static void nats_sub_finish_waiters(dyn_nats_sub_t* sub)
{
    while (sub->whead < sub->wtail) {
        nats_waiter_t w = sub->waiters[sub->whead++];
        if (nats_in_final) {
            JS_FreeValueRT(sub->rt, w.resolve);
            JS_FreeValueRT(sub->rt, w.reject);
        } else {
            JSValue res = nats_iter_result(sub->ctx, JS_UNDEFINED, 1);
            if (JS_IsException(res)) {
                dyn_exc_drop(sub->ctx);
                res = JS_UNDEFINED;
            }
            nats_call_fn1(sub->ctx, w.resolve, res);
            JS_FreeValue(sub->ctx, w.resolve);
            JS_FreeValue(sub->ctx, w.reject);
        }
    }
    sub->whead = sub->wtail = 0;
}

static void nats_sub_unlink(dyn_nats_t* g, dyn_nats_sub_t* sub)
{
    dyn_nats_sub_t** pp;
    JSValue so;

    if (!g || !sub)
        return;
    for (pp = &g->subs; *pp; pp = &(*pp)->next) {
        if (*pp == sub) {
            *pp = sub->next;
            sub->next = NULL;
            if (g->n_subs > 0)
                g->n_subs--;
            break;
        }
    }
    sub->client = NULL;
    sub->closed = 1;
    so = sub->sub_obj;
    sub->sub_obj = JS_UNDEFINED;
    nats_sub_finish_waiters(sub);
    if (!JS_IsUndefined(so))
        JS_FreeValueRT(g->rt, so);
    nats_rx_maybe_resume(g);
}

static void nats_drop_pending(dyn_nats_t* g, const char* msg, const char* code)
{
    if (!JS_IsUndefined(g->connect_resolve) || !JS_IsUndefined(g->connect_reject)) {
        JSValue rsv = g->connect_resolve;
        JSValue rej = g->connect_reject;
        g->connect_resolve = JS_UNDEFINED;
        g->connect_reject = JS_UNDEFINED;
        if (nats_in_final) {
            JS_FreeValueRT(g->rt, rsv);
            JS_FreeValueRT(g->rt, rej);
        } else {
            JSValue err = nats_make_error(g->ctx, msg, code);
            if (JS_IsException(err)) {
                dyn_exc_drop(g->ctx);
                err = JS_UNDEFINED;
            }
            nats_call_fn1(g->ctx, rej, err);
            JS_FreeValue(g->ctx, rsv);
            JS_FreeValue(g->ctx, rej);
        }
    }

    while (g->reqs) {
        dyn_nats_req_t* r = g->reqs;
        g->reqs = r->next;
        if (g->n_reqs > 0)
            g->n_reqs--;
        if (nats_in_final) {
            JS_FreeValueRT(g->rt, r->resolve);
            JS_FreeValueRT(g->rt, r->reject);
        } else {
            JSValue err = nats_make_error(g->ctx, msg, code);
            if (JS_IsException(err)) {
                dyn_exc_drop(g->ctx);
                err = JS_UNDEFINED;
            }
            nats_call_fn1(g->ctx, r->reject, err);
            JS_FreeValue(g->ctx, r->resolve);
            JS_FreeValue(g->ctx, r->reject);
        }
        free(r);
    }

    while (g->fhead) {
        dyn_nats_flush_t* f = g->fhead;
        g->fhead = f->next;
        if (!g->fhead)
            g->ftail = NULL;
        if (g->n_flushes > 0)
            g->n_flushes--;
        if (nats_in_final) {
            JS_FreeValueRT(g->rt, f->resolve);
            JS_FreeValueRT(g->rt, f->reject);
            JS_FreeValueRT(g->rt, f->sub_obj);
        } else {
            JSValue err = nats_make_error(g->ctx, msg, code);
            if (JS_IsException(err)) {
                dyn_exc_drop(g->ctx);
                err = JS_UNDEFINED;
            }
            nats_call_fn1(g->ctx, f->reject, err);
            JS_FreeValue(g->ctx, f->resolve);
            JS_FreeValue(g->ctx, f->reject);
            JS_FreeValue(g->ctx, f->sub_obj);
        }
        free(f);
    }

    while (g->subs)
        nats_sub_unlink(g, g->subs);
}

static void nats_close_socket(dyn_nats_t* g)
{
    nats_flush_drop(g);
    g->rx_paused = 0;
    if (g->hooked) {
        dyn_net_off_drain(g);
        g->hooked = 0;
    }
    if (g->aio && !g->released) {
        if (g->fd >= 0) {
            dyn_aio_close(g->aio, g->fd);
            g->fd = -1;
        }
        g->released = 1;
        dyn_net_reactor_release_rt(g->rt);
    }
    g->aio = NULL;
}

static void nats_fail_connection(dyn_nats_t* g, const char* msg, const char* code)
{
    int was_connected = (g->state == NATS_ST_CONNECTED || g->state == NATS_ST_DRAINING);
    if (g->state == NATS_ST_DEAD)
        return;
    g->cb_depth++;
    g->state = NATS_ST_DEAD;
    g->connect_deadline_ms = 0;
    nats_close_socket(g);
    nats_drop_pending(g, msg, code);
    if (was_connected && !nats_in_final) {
        JSValue err = nats_make_error(g->ctx, msg, code);
        if (JS_IsException(err))
            dyn_exc_drop(g->ctx);
        else
            nats_emit_error(g, err);
    }
    nats_emit_close(g);
    if (!g->closing)
        nats_release_if_idle(g);
    nats_cb_exit(g);
}

static void nats_flush_drop(dyn_nats_t* g)
{
    int i;
    g->flush_queued = 0;
    for (i = 0; i < nats_n_flush; i++) {
        if (nats_flush_pending[i] == g) {
            nats_flush_pending[i] = nats_flush_pending[nats_n_flush - 1];
            nats_n_flush--;
            return;
        }
    }
}

static int nats_out_over_cap(dyn_nats_t* g)
{
    size_t queued;
    if (g->fd < 0 || !g->aio)
        return 0;
    queued = dyn_aio_queued(g->aio, g->fd);
    return g->obuf.len > NATS_OUT_HIGH_WATER
        || queued > NATS_OUT_HIGH_WATER - g->obuf.len;
}

static int nats_flush_out(dyn_nats_t* g)
{
    int rc;
    if (g->flush_queued)
        nats_flush_drop(g);
    if (g->obuf.len == 0 || g->fd < 0 || !g->aio)
        return 0;
    if (nats_out_over_cap(g))
        return -1;
    rc = dyn_aio_send(g->aio, g->fd, g->obuf.p, g->obuf.len, 0, NULL, NULL);
    if (g->obuf_sensitive && g->obuf.p && g->obuf.cap > 0) {
        nats_wipe(g->obuf.p, g->obuf.cap);
        g->obuf_sensitive = 0;
    }
    natsk_buf_reset(&g->obuf);
    return rc < 0 ? -1 : 0;
}

static JSValue nats_flush_job(JSContext* ctx, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)argc;
    (void)argv;
    while (nats_n_flush > 0) {
        dyn_nats_t* g = nats_flush_pending[0];
        g->cb_depth++;
        nats_flush_drop(g);
        if (!nats_gone(g) && g->state == NATS_ST_CONNECTED && nats_flush_out(g) < 0)
            nats_fail_connection(g, "NATS: write failed", "CONNECTION");
        nats_cb_exit(g);
    }
    return JS_UNDEFINED;
}

static int nats_flush_soon(dyn_nats_t* g)
{
    if (g->obuf.len == 0 || g->fd < 0 || !g->aio || g->state != NATS_ST_CONNECTED)
        return 0;
    if (g->obuf.len >= NATS_FLUSH_IMMED_BYTES)
        return nats_flush_out(g);
    if (g->flush_queued)
        return 0;
    if (nats_n_flush >= NATS_MAX_FLUSH)
        return nats_flush_out(g);
    if (JS_EnqueueJob(g->ctx, nats_flush_job, 0, NULL) < 0) {
        if (!JS_HasUncatchableException(g->ctx))
            dyn_exc_drop(g->ctx);
        return nats_flush_out(g);
    }
    g->flush_queued = 1;
    nats_flush_pending[nats_n_flush++] = g;
    return 0;
}

static void nats_rx_pause(dyn_nats_t* g)
{
    if (g->rx_paused || nats_gone(g) || !g->aio || g->fd < 0 || g->state != NATS_ST_CONNECTED)
        return;
    (void)dyn_aio_cancel(g->aio, nats_on_recv, g);
    g->rx_paused = 1;
}

static void nats_rx_maybe_resume(dyn_nats_t* g)
{
    if (!g || !g->rx_paused || nats_gone(g) || !g->aio || g->fd < 0 || g->state != NATS_ST_CONNECTED)
        return;
    for (dyn_nats_sub_t* s = g->subs; s; s = s->next) {
        uint32_t queued = s->mtail - s->mhead;
        if (s->qbytes > s->max_pending_bytes / 2u || queued > NATS_SUB_MAX_QUEUE / 2u)
            return;
    }
    g->rx_paused = 0;
    if (dyn_aio_recv(g->aio, g->fd, 0, 1, nats_on_recv, g) < 0)
        nats_fail_connection(g, "NATS: cannot read from socket", "CONNECTION");
}

static int nats_send_connect_and_ping(dyn_nats_t* g)
{
    natsk_connect_opts_t co;

    memset(&co, 0, sizeof co);
    co.verbose = 0;
    co.pedantic = 0;
    co.tls_required = g->use_tls ? 1 : 0;
    co.headers = g->opt_headers ? 1 : 0;
    co.no_responders = g->opt_no_responders ? 1 : 0;
    co.echo = g->opt_echo ? 1 : 0;
    co.protocol = 1;
    co.name = g->name;
    co.auth_token = g->token;
    co.user = g->user;
    co.pass = g->pass;
    co.lang = "dynajs";
    co.version = "1.0";

    if (g->token || g->pass)
        g->obuf_sensitive = 1;
    if (natsk_encode_connect(&g->obuf, &co) != NATSK_OK
        || natsk_encode_ping(&g->obuf) != NATSK_OK) {
        if (g->obuf_sensitive && g->obuf.p && g->obuf.cap > 0) {
            nats_wipe(g->obuf.p, g->obuf.cap);
            g->obuf_sensitive = 0;
        }
        natsk_buf_reset(&g->obuf);
        return -1;
    }
    g->state = NATS_ST_CONNECT_PING;
    return nats_flush_out(g);
}

#ifdef CONFIG_TLS
static void nats_on_tls_done_inner(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    dyn_nats_t* g = (dyn_nats_t*)ud;
    (void)aio;
    (void)buf;
    (void)len;

    if (nats_gone(g))
        return;
    if (res < 0) {
        nats_fail_connection(g, "NATS: TLS handshake failed", "TLS_ERROR");
        return;
    }
    g->tls_active = 1;
    if (nats_send_connect_and_ping(g) < 0)
        nats_fail_connection(g, "NATS: failed to send CONNECT", "CONNECTION");
}

static void nats_on_tls_done(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    dyn_nats_t* g = (dyn_nats_t*)ud;
    g->cb_depth++;
    nats_on_tls_done_inner(aio, res, buf, len, ud);
    nats_cb_exit(g);
}

static int nats_start_tls(dyn_nats_t* g)
{
    dyn_tls_opts_t to;
    char terr[192];
    dyn_tls_conn_t* t;

    memset(&to, 0, sizeof to);
    to.ca_file = g->tls_ca;
    to.cert = g->tls_cert;
    to.key = g->tls_key;
    to.insecure = g->insecure ? 1 : 0;
    if (!g->tls_ctx)
        g->tls_ctx = dyn_tls_ctx_client(&to, terr, sizeof terr);
    if (!g->tls_ctx) {
        nats_fail_connection(g, terr, "TLS_ERROR");
        return -1;
    }
    t = dyn_tls_conn_new(g->tls_ctx, g->host ? g->host : "127.0.0.1", terr, sizeof terr);
    g->tls_conn = t;
    if (!t) {
        nats_fail_connection(g, terr, "TLS_ERROR");
        return -1;
    }
    if (dyn_aio_tls_attach(g->aio, g->fd, t, nats_on_tls_done, g) < 0) {
        dyn_tls_conn_free(t);
        g->tls_conn = NULL;
        nats_fail_connection(g, "NATS: TLS handshake failed to start", "TLS_ERROR");
        return -1;
    }
    if (dyn_aio_tls_start(g->aio, g->fd) < 0) {
        g->tls_conn = NULL;
        nats_fail_connection(g, "NATS: TLS handshake failed to start", "TLS_ERROR");
        return -1;
    }
    g->state = NATS_ST_TLS_HANDSHAKE;
    return 0;
}
#endif

static JSValue nats_parse_info_obj(dyn_nats_t* g, const char* json, size_t len, int* out_tls_req)
{
    JSContext* ctx = g->ctx;
    JSValue parsed, info, v;
    char stack_buf[2048];
    char* tmp = stack_buf;

    *out_tls_req = 0;
    if (len >= sizeof(stack_buf)) {
        tmp = (char*)malloc(len + 1);
        if (!tmp)
            return JS_EXCEPTION;
    }
    memcpy(tmp, json, len);
    tmp[len] = '\0';
    parsed = JS_ParseJSON(ctx, tmp, len, "<nats-info>");
    if (tmp != stack_buf)
        free(tmp);
    if (JS_IsException(parsed)) {
        dyn_exc_drop(ctx);
        return JS_EXCEPTION;
    }
    if (!JS_IsObject(parsed)) {
        JS_FreeValue(ctx, parsed);
        return JS_EXCEPTION;
    }
    info = JS_NewObject(ctx);
    if (JS_IsException(info)) {
        JS_FreeValue(ctx, parsed);
        dyn_exc_drop(ctx);
        return JS_EXCEPTION;
    }

    v = JS_GetPropertyStr(ctx, parsed, "server_id");
    if (JS_IsException(v))
        goto fail;
    if (JS_IsString(v)) {
        if (JS_DefinePropertyValueStr(ctx, info, "serverId", v, JS_PROP_C_W_E) < 0)
            goto fail;
    } else {
        JS_FreeValue(ctx, v);
    }

    v = JS_GetPropertyStr(ctx, parsed, "version");
    if (JS_IsException(v))
        goto fail;
    if (JS_IsString(v)) {
        if (JS_DefinePropertyValueStr(ctx, info, "version", v, JS_PROP_C_W_E) < 0)
            goto fail;
    } else {
        JS_FreeValue(ctx, v);
    }

    v = JS_GetPropertyStr(ctx, parsed, "max_payload");
    if (JS_IsException(v))
        goto fail;
    if (JS_IsNumber(v)) {
        double mp = 0;
        if (JS_ToFloat64(ctx, &mp, v) == 0 && isfinite(mp) && mp >= 1.0) {
            if (mp < (double)g->max_payload)
                g->max_payload = (size_t)mp;
            if (JS_DefinePropertyValueStr(ctx, info, "maxPayload", JS_NewFloat64(ctx, mp), JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, v);
                goto fail;
            }
        }
    }
    JS_FreeValue(ctx, v);

    v = JS_GetPropertyStr(ctx, parsed, "headers");
    if (JS_IsException(v))
        goto fail;
    if (JS_IsBool(v)) {
        if (JS_DefinePropertyValueStr(ctx, info, "headers", v, JS_PROP_C_W_E) < 0)
            goto fail;
    } else {
        JS_FreeValue(ctx, v);
    }

    v = JS_GetPropertyStr(ctx, parsed, "tls_required");
    if (JS_IsException(v))
        goto fail;
    if (JS_IsBool(v)) {
        *out_tls_req = JS_ToBool(ctx, v) ? 1 : 0;
        if (JS_DefinePropertyValueStr(ctx, info, "tlsRequired", v, JS_PROP_C_W_E) < 0)
            goto fail;
    } else {
        JS_FreeValue(ctx, v);
    }

    JS_FreeValue(ctx, parsed);
    return info;
fail:
    JS_FreeValue(ctx, parsed);
    JS_FreeValue(ctx, info);
    if (JS_HasException(ctx))
        dyn_exc_drop(ctx);
    return JS_EXCEPTION;
}

static int nats_extract_payload(JSContext* ctx, JSValueConst val,
    const uint8_t** out_ptr, size_t* out_len,
    const char** out_cstr, JSValue* out_ab)
{
    *out_ptr = NULL;
    *out_len = 0;
    *out_cstr = NULL;
    *out_ab = JS_UNDEFINED;

    if (JS_IsUndefined(val) || JS_IsNull(val))
        return 0;
    if (JS_IsString(val)) {
        size_t slen = 0;
        const char* s = JS_ToCStringLen(ctx, &slen, val);
        if (!s)
            return -1;
        *out_cstr = s;
        *out_ptr = (const uint8_t*)s;
        *out_len = slen;
        return 0;
    }
    if (JS_IsObject(val) && JS_GetBufferKind(val) != JS_BUFFER_KIND_NONE) {
        size_t off = 0, blen = 0, bpe = 0, ablen = 0;
        uint8_t* base = NULL;
        if (JS_IsSharedArrayBuffer(val)) {
            JS_ThrowTypeError(ctx, "NATS: SharedArrayBuffer payload is not supported");
            return -1;
        }
        if (JS_GetBufferKind(val) == JS_BUFFER_KIND_BUFFER) {
            base = JS_GetArrayBuffer(ctx, &blen, val);
            if (!base && blen > 0)
                return -1;
            *out_ptr = base;
            *out_len = blen;
            return 0;
        }
        JSValue ab = JS_GetArrayBufferView(ctx, val, &off, &blen, &bpe);
        if (JS_IsException(ab))
            return -1;
        if (JS_IsSharedArrayBuffer(ab)) {
            JS_FreeValue(ctx, ab);
            JS_ThrowTypeError(ctx, "NATS: SharedArrayBuffer payload is not supported");
            return -1;
        }
        base = JS_GetArrayBuffer(ctx, &ablen, ab);
        if (!base && ablen > 0) {
            JS_FreeValue(ctx, ab);
            return -1;
        }
        if (off > ablen || blen > ablen - off) {
            JS_FreeValue(ctx, ab);
            JS_ThrowTypeError(ctx, "NATS: detached or out-of-bounds buffer view");
            return -1;
        }
        *out_ab = ab;
        *out_ptr = base ? base + off : NULL;
        *out_len = blen;
        return 0;
    }
    JS_ThrowTypeError(ctx, "NATS: payload must be a string or ByteView");
    return -1;
}

typedef struct {
    natsk_hdr_t* hdrs;
    const char** cstrs;
    size_t nhdrs;
    size_t ncstrs;
    size_t hcap;
    size_t ccap;
} nats_hdr_list_t;

static void nats_hdr_list_free(JSContext* ctx, nats_hdr_list_t* hl)
{
    for (size_t i = 0; i < hl->ncstrs; i++)
        JS_FreeCString(ctx, hl->cstrs[i]);
    free(hl->cstrs);
    free(hl->hdrs);
    memset(hl, 0, sizeof *hl);
}

static int nats_hdr_list_push_cstr(JSContext* ctx, nats_hdr_list_t* hl, const char* s)
{
    if (hl->ncstrs == hl->ccap) {
        size_t ncap = hl->ccap ? hl->ccap * 2u : 16u;
        const char** np = (const char**)realloc(hl->cstrs, ncap * sizeof(*np));
        if (!np) {
            JS_FreeCString(ctx, s);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        hl->cstrs = np;
        hl->ccap = ncap;
    }
    hl->cstrs[hl->ncstrs++] = s;
    return 0;
}

static int nats_hdr_list_push(JSContext* ctx, nats_hdr_list_t* hl,
    const char* k, size_t klen, const char* v, size_t vlen)
{
    if (hl->nhdrs >= NATS_MAX_HEADERS) {
        JS_ThrowRangeError(ctx, "NATS: too many headers (max %u)", NATS_MAX_HEADERS);
        return -1;
    }
    if (hl->nhdrs == hl->hcap) {
        size_t ncap = hl->hcap ? hl->hcap * 2u : 16u;
        natsk_hdr_t* np = (natsk_hdr_t*)realloc(hl->hdrs, ncap * sizeof(*np));
        if (!np) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        hl->hdrs = np;
        hl->hcap = ncap;
    }
    hl->hdrs[hl->nhdrs].key.p = k;
    hl->hdrs[hl->nhdrs].key.len = klen;
    hl->hdrs[hl->nhdrs].val.p = v;
    hl->hdrs[hl->nhdrs].val.len = vlen;
    hl->nhdrs++;
    return 0;
}

static int nats_parse_js_headers(JSContext* ctx, JSValueConst hval, nats_hdr_list_t* hl)
{
    JSPropertyEnum* props = NULL;
    uint32_t nprops = 0;

    memset(hl, 0, sizeof *hl);
    if (!JS_IsObject(hval) || JS_IsArray(ctx, hval)) {
        JS_ThrowTypeError(ctx, "NATS: headers must be a plain object");
        return -1;
    }
    if (JS_GetOwnPropertyNames(ctx, &props, &nprops, hval, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0)
        return -1;

    for (uint32_t i = 0; i < nprops; i++) {
        JSValue kv = JS_AtomToString(ctx, props[i].atom);
        if (JS_IsException(kv))
            goto fail;
        size_t klen = 0;
        const char* ks = JS_ToCStringLen(ctx, &klen, kv);
        JS_FreeValue(ctx, kv);
        if (!ks)
            goto fail;
        if (nats_hdr_list_push_cstr(ctx, hl, ks) < 0)
            goto fail;

        JSValue vv = JS_GetProperty(ctx, hval, props[i].atom);
        if (JS_IsException(vv))
            goto fail;

        if (JS_IsArray(ctx, vv)) {
            JSValue* fvals = NULL;
            uint32_t fcnt = 0;
            int is_fast = JS_GetFastArray(ctx, vv, &fvals, &fcnt);
            int64_t alen = 0;
            if (is_fast) {
                alen = (int64_t)fcnt;
            } else {
                JSValue lv = JS_GetPropertyStr(ctx, vv, "length");
                if (JS_IsException(lv)) {
                    JS_FreeValue(ctx, vv);
                    goto fail;
                }
                if (JS_ToInt64(ctx, &alen, lv) < 0) {
                    JS_FreeValue(ctx, lv);
                    JS_FreeValue(ctx, vv);
                    goto fail;
                }
                JS_FreeValue(ctx, lv);
            }
            if (alen < 0 || alen > (int64_t)NATS_MAX_HEADERS) {
                JS_FreeValue(ctx, vv);
                JS_ThrowRangeError(ctx, "NATS: header value array too large");
                goto fail;
            }
            for (int64_t j = 0; j < alen; j++) {
                JSValue elem = (is_fast && JS_GetFastArray(ctx, vv, &fvals, &fcnt) && (uint64_t)j < (uint64_t)fcnt)
                    ? JS_DupValue(ctx, fvals[j])
                    : JS_GetPropertyUint32(ctx, vv, (uint32_t)j);
                if (JS_IsException(elem)) {
                    JS_FreeValue(ctx, vv);
                    goto fail;
                }
                if (!JS_IsString(elem)) {
                    JS_FreeValue(ctx, elem);
                    JS_FreeValue(ctx, vv);
                    JS_ThrowTypeError(ctx, "NATS: header values must be strings");
                    goto fail;
                }
                size_t vlen = 0;
                const char* vs = JS_ToCStringLen(ctx, &vlen, elem);
                JS_FreeValue(ctx, elem);
                if (!vs) {
                    JS_FreeValue(ctx, vv);
                    goto fail;
                }
                if (nats_hdr_list_push_cstr(ctx, hl, vs) < 0
                    || nats_hdr_list_push(ctx, hl, ks, klen, vs, vlen) < 0) {
                    JS_FreeValue(ctx, vv);
                    goto fail;
                }
            }
            JS_FreeValue(ctx, vv);
        } else if (JS_IsString(vv)) {
            size_t vlen = 0;
            const char* vs = JS_ToCStringLen(ctx, &vlen, vv);
            JS_FreeValue(ctx, vv);
            if (!vs)
                goto fail;
            if (nats_hdr_list_push_cstr(ctx, hl, vs) < 0
                || nats_hdr_list_push(ctx, hl, ks, klen, vs, vlen) < 0)
                goto fail;
        } else {
            JS_FreeValue(ctx, vv);
            JS_ThrowTypeError(ctx, "NATS: header values must be strings or string arrays");
            goto fail;
        }
    }

    JS_FreePropertyEnum(ctx, props, nprops);
    return 0;
fail:
    JS_FreePropertyEnum(ctx, props, nprops);
    nats_hdr_list_free(ctx, hl);
    return -1;
}

static dyn_nats_t* nats_this(JSContext* ctx, JSValueConst this_val)
{
    return (dyn_nats_t*)dyn_res_native(ctx, this_val, dyn_nats_class_id);
}

static JSValue nats_publish_impl(JSContext* ctx, dyn_nats_t* g,
    JSValueConst subj_val, JSValueConst payload_val, JSValueConst opts_val)
{
    const char* subj = NULL;
    size_t slen = 0;
    const char* reply = NULL;
    size_t rlen = 0;
    const uint8_t* pbytes = NULL;
    size_t plen = 0;
    const char* pcstr = NULL;
    JSValue pab = JS_UNDEFINED;
    nats_hdr_list_t hl;
    int has_headers = 0;
    natsk_err_t rc;

    memset(&hl, 0, sizeof hl);
    if (g->state != NATS_ST_CONNECTED)
        return nats_throw_error(ctx, "NATS: not connected", "NOT_CONNECTED");
    if (!JS_IsString(subj_val))
        return JS_ThrowTypeError(ctx, "NATS: subject must be a string");
    g->cb_depth++;
    subj = JS_ToCStringLen(ctx, &slen, subj_val);
    if (!subj)
        goto fail;
    if (!natsk_subject_valid(subj, slen)) {
        JS_ThrowRangeError(ctx, "NATS: invalid subject");
        goto fail;
    }

    if (!JS_IsUndefined(opts_val)) {
        JSValue rv, hv;
        if (!JS_IsObject(opts_val)) {
            JS_ThrowTypeError(ctx, "NATS: publish options must be an object");
            goto fail;
        }
        if (dyn_opts_strict(ctx, opts_val, nats_pub_keys, (int)countof(nats_pub_keys)))
            goto fail;
        rv = JS_GetPropertyStr(ctx, opts_val, "reply");
        if (JS_IsException(rv))
            goto fail;
        if (!JS_IsUndefined(rv)) {
            if (!JS_IsString(rv)) {
                JS_FreeValue(ctx, rv);
                JS_ThrowTypeError(ctx, "NATS: reply must be a string");
                goto fail;
            }
            reply = JS_ToCStringLen(ctx, &rlen, rv);
            JS_FreeValue(ctx, rv);
            if (!reply)
                goto fail;
            if (!natsk_subject_valid(reply, rlen)) {
                JS_ThrowRangeError(ctx, "NATS: invalid reply subject");
                goto fail;
            }
        }
        hv = JS_GetPropertyStr(ctx, opts_val, "headers");
        if (JS_IsException(hv))
            goto fail;
        if (!JS_IsUndefined(hv)) {
            if (nats_parse_js_headers(ctx, hv, &hl) < 0) {
                JS_FreeValue(ctx, hv);
                goto fail;
            }
            JS_FreeValue(ctx, hv);
            has_headers = 1;
        }
    }

    if (g->closing || g->state != NATS_ST_CONNECTED) {
        nats_throw_error(ctx, "NATS: not connected", "NOT_CONNECTED");
        goto fail;
    }

    if (nats_extract_payload(ctx, payload_val, &pbytes, &plen, &pcstr, &pab) < 0)
        goto fail;
    if (plen > g->max_payload) {
        nats_throw_error(ctx, "NATS: payload exceeds maxPayload", "MAX_PAYLOAD");
        goto fail;
    }

    {
        size_t mark = g->obuf.len;
        if (has_headers) {
            rc = natsk_encode_hpub(&g->obuf, subj, slen, reply, rlen, hl.hdrs, hl.nhdrs, pbytes, plen);
        } else {
            rc = natsk_encode_pub(&g->obuf, subj, slen, reply, rlen, pbytes, plen);
        }

        if (rc != NATSK_OK) {
            g->obuf.len = mark;
            if (rc == NATSK_ERR_INVAL)
                JS_ThrowTypeError(ctx, "NATS: invalid header key or value");
            else
                JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
        if (nats_out_over_cap(g)) {
            g->obuf.len = mark;
            nats_throw_error(ctx, "NATS: outbound write buffer limit exceeded", "BACKPRESSURE");
            goto fail;
        }
        if (nats_flush_soon(g) < 0) {
            nats_fail_connection(g, "NATS: write failed", "CONNECTION");
            nats_throw_error(ctx, "NATS: write failed", "CONNECTION");
            goto fail;
        }
    }

    nats_hdr_list_free(ctx, &hl);
    if (reply)
        JS_FreeCString(ctx, reply);
    if (pcstr)
        JS_FreeCString(ctx, pcstr);
    JS_FreeValue(ctx, pab);
    JS_FreeCString(ctx, subj);
    nats_cb_exit(g);
    return JS_UNDEFINED;
fail:
    nats_hdr_list_free(ctx, &hl);
    if (reply)
        JS_FreeCString(ctx, reply);
    if (pcstr)
        JS_FreeCString(ctx, pcstr);
    JS_FreeValue(ctx, pab);
    if (subj)
        JS_FreeCString(ctx, subj);
    nats_cb_exit(g);
    return JS_EXCEPTION;
}

static JSValue nats_msg_respond(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* func_data)
{
    dyn_nats_t* g;
    (void)this_val;
    (void)magic;

    g = nats_this(ctx, func_data[0]);
    if (!g)
        return JS_EXCEPTION;
    return nats_publish_impl(ctx, g, func_data[1],
        argc > 0 ? argv[0] : JS_UNDEFINED,
        argc > 1 ? argv[1] : JS_UNDEFINED);
}

static JSValue nats_build_headers_obj(JSContext* ctx, const natsk_hdr_t* hdrs, size_t nhdrs)
{
    JSValue obj = JS_NewObjectProto(ctx, JS_NULL);
    if (JS_IsException(obj))
        return JS_EXCEPTION;

    for (size_t i = 0; i < nhdrs; i++) {
        JSAtom key_atom = JS_NewAtomLen(ctx, hdrs[i].key.p, hdrs[i].key.len);
        int has;
        JSValue arr;
        if (key_atom == JS_ATOM_NULL) {
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
        has = JS_GetOwnProperty(ctx, NULL, obj, key_atom);
        if (has < 0) {
            JS_FreeAtom(ctx, key_atom);
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
        if (!has) {
            arr = JS_NewArray(ctx);
            if (JS_IsException(arr)) {
                JS_FreeAtom(ctx, key_atom);
                JS_FreeValue(ctx, obj);
                return JS_EXCEPTION;
            }
            if (JS_DefinePropertyValue(ctx, obj, key_atom, JS_DupValue(ctx, arr), JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, arr);
                JS_FreeAtom(ctx, key_atom);
                JS_FreeValue(ctx, obj);
                return JS_EXCEPTION;
            }
        } else {
            arr = JS_GetProperty(ctx, obj, key_atom);
            if (JS_IsException(arr)) {
                JS_FreeAtom(ctx, key_atom);
                JS_FreeValue(ctx, obj);
                return JS_EXCEPTION;
            }
        }
        JS_FreeAtom(ctx, key_atom);

        JSValue lv = JS_GetPropertyStr(ctx, arr, "length");
        uint32_t alen = 0;
        if (JS_IsException(lv) || JS_ToUint32(ctx, &alen, lv) < 0) {
            JS_FreeValue(ctx, lv);
            JS_FreeValue(ctx, arr);
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, lv);

        JSValue vs = JS_NewStringLen(ctx, hdrs[i].val.p ? hdrs[i].val.p : "", hdrs[i].val.len);
        if (JS_IsException(vs) || JS_SetPropertyUint32(ctx, arr, alen, vs) < 0) {
            JS_FreeValue(ctx, arr);
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, arr);
    }
    return obj;
}

static JSValue nats_build_message(JSContext* ctx, JSValueConst client_obj,
    const natsk_frame_t* f, uint64_t sid,
    int status, natsk_str_t desc, const natsk_hdr_t* hdrs, size_t nhdrs, int is_hmsg)
{
    JSValue msg = JS_NewObject(ctx);
    JSValue s, data;
    if (JS_IsException(msg))
        return JS_EXCEPTION;

    s = JS_NewStringLen(ctx, f->subject.p, f->subject.len);
    if (JS_IsException(s) || JS_DefinePropertyValueStr(ctx, msg, "subject", s, JS_PROP_C_W_E) < 0)
        goto fail;
    if (JS_DefinePropertyValueStr(ctx, msg, "sid", JS_NewInt64(ctx, (int64_t)sid), JS_PROP_C_W_E) < 0)
        goto fail;

    if (f->reply_to.len > 0) {
        JSValue rstr = JS_NewStringLen(ctx, f->reply_to.p, f->reply_to.len);
        if (JS_IsException(rstr))
            goto fail;
        if (JS_DefinePropertyValueStr(ctx, msg, "reply", JS_DupValue(ctx, rstr), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, rstr);
            goto fail;
        }
        if (JS_IsObject(client_obj)) {
            JSValueConst fdata[2] = { client_obj, rstr };
            JSValue rfn = JS_NewCFunctionData(ctx, nats_msg_respond, 0, 0, 2, fdata);
            JS_FreeValue(ctx, rstr);
            if (JS_IsException(rfn) || JS_DefinePropertyValueStr(ctx, msg, "respond", rfn, JS_PROP_C_W_E) < 0)
                goto fail;
        } else {
            JS_FreeValue(ctx, rstr);
        }
    }

    data = dyn_nat_u8_copy(ctx, f->payload ? f->payload : (const uint8_t*)"", f->payload_len);
    if (JS_IsException(data) || JS_DefinePropertyValueStr(ctx, msg, "data", data, JS_PROP_C_W_E) < 0)
        goto fail;

    if (is_hmsg) {
        if (nhdrs > 0) {
            JSValue ho = nats_build_headers_obj(ctx, hdrs, nhdrs);
            if (JS_IsException(ho) || JS_DefinePropertyValueStr(ctx, msg, "headers", ho, JS_PROP_C_W_E) < 0)
                goto fail;
        }
        if (status > 0) {
            if (JS_DefinePropertyValueStr(ctx, msg, "status", JS_NewInt32(ctx, status), JS_PROP_C_W_E) < 0)
                goto fail;
        }
        if (desc.len > 0) {
            JSValue ds = JS_NewStringLen(ctx, desc.p, desc.len);
            if (JS_IsException(ds) || JS_DefinePropertyValueStr(ctx, msg, "description", ds, JS_PROP_C_W_E) < 0)
                goto fail;
        }
    }
    return msg;
fail:
    JS_FreeValue(ctx, msg);
    return JS_EXCEPTION;
}

static int parse_sid_u64(const char* p, size_t len, uint64_t* out)
{
    uint64_t acc = 0;
    if (!p || len == 0)
        return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)p[i];
        if (c < '0' || c > '9')
            return 0;
        uint64_t d = (uint64_t)(c - '0');
        if (acc > (UINT64_MAX - d) / 10u)
            return 0;
        acc = acc * 10u + d;
    }
    *out = acc;
    return 1;
}

static void nats_sub_deliver(dyn_nats_t* g, dyn_nats_sub_t* sub, JSValue msg, size_t msg_bytes)
{
    JSContext* ctx = g->ctx;
    // Pin subscription JS object across callbacks so unsubscribe()+GC cannot free sub mid-delivery
    JSValue hold_sub = JS_DupValue(ctx, sub->sub_obj);
    sub->received++;

    if (JS_IsFunction(ctx, sub->callback)) {
        JSValue fn = JS_DupValue(ctx, sub->callback);
        JSValueConst a[1] = { msg };
        JSValue r = JS_Call(ctx, fn, JS_UNDEFINED, 1, a);
        JS_FreeValue(ctx, fn);
        JS_FreeValue(ctx, msg);
        if (JS_IsException(r)) {
            if (JS_HasUncatchableException(ctx))
                dyn_exc_drop(ctx);
            else {
                JSValue ex = JS_GetException(ctx);
                nats_emit_error(g, ex);
            }
        } else {
            JS_FreeValue(ctx, r);
        }
    } else if (sub->whead < sub->wtail) {
        nats_waiter_t w = sub->waiters[sub->whead++];
        if (sub->whead == sub->wtail)
            sub->whead = sub->wtail = 0;
        JSValue res = nats_iter_result(ctx, msg, 0);
        if (JS_IsException(res)) {
            dyn_exc_drop(ctx);
            res = JS_UNDEFINED;
        }
        nats_call_fn1(ctx, w.resolve, res);
        JS_FreeValue(ctx, w.resolve);
        JS_FreeValue(ctx, w.reject);
    } else {
        uint32_t queued = sub->mtail - sub->mhead;
        int over_bytes = queued > 0
            && (msg_bytes > sub->max_pending_bytes || sub->qbytes > sub->max_pending_bytes - msg_bytes);
        if (queued >= NATS_SUB_MAX_QUEUE || over_bytes) {
            JS_FreeValue(ctx, msg);
            sub->slow_consumer = 1;
            nats_rx_pause(g);
            if (!nats_in_final) {
                JSValue err = nats_make_error(ctx,
                    "NATS: slow consumer: subscription queue overflow", "SLOW_CONSUMER");
                if (JS_IsException(err))
                    dyn_exc_drop(ctx);
                else
                    nats_emit_error(g, err);
            }
        } else {
            if (sub->mtail == sub->mcap) {
                if (sub->mhead > 0) {
                    uint32_t rem = sub->mtail - sub->mhead;
                    if (rem > 0) {
                        memmove(sub->msg_queue, sub->msg_queue + sub->mhead, (size_t)rem * sizeof(*sub->msg_queue));
                        memmove(sub->msg_sizes, sub->msg_sizes + sub->mhead, (size_t)rem * sizeof(*sub->msg_sizes));
                    }
                    sub->mhead = 0;
                    sub->mtail = rem;
                } else {
                    uint32_t ncap = sub->mcap ? sub->mcap * 2u : 16u;
                    JSValue* nq = (JSValue*)realloc(sub->msg_queue, (size_t)ncap * sizeof(*nq));
                    size_t* ns;
                    if (!nq) {
                        JS_FreeValue(ctx, msg);
                        JS_FreeValue(ctx, hold_sub);
                        return;
                    }
                    sub->msg_queue = nq;
                    ns = (size_t*)realloc(sub->msg_sizes, (size_t)ncap * sizeof(*ns));
                    if (!ns) {
                        JS_FreeValue(ctx, msg);
                        JS_FreeValue(ctx, hold_sub);
                        return;
                    }
                    sub->msg_sizes = ns;
                    sub->mcap = ncap;
                }
            }
            sub->msg_queue[sub->mtail] = msg;
            sub->msg_sizes[sub->mtail] = msg_bytes;
            sub->mtail++;
            sub->qbytes += msg_bytes;
            if (sub->qbytes >= sub->max_pending_bytes || (sub->mtail - sub->mhead) >= NATS_SUB_MAX_QUEUE / 2u)
                nats_rx_pause(g);
        }
    }

    if (!nats_gone(g) && !sub->closed && sub->max_msgs > 0 && sub->received >= sub->max_msgs) {
        nats_sub_unlink(g, sub);
        nats_release_if_idle(g);
    }
    JS_FreeValue(ctx, hold_sub);
}

static void nats_handle_msg_frame(dyn_nats_t* g, const natsk_frame_t* f)
{
    uint64_t sid = 0;
    int is_hmsg = (f->op == NATSK_OP_HMSG);
    int status = 0;
    natsk_str_t desc = { NULL, 0 };
    natsk_hdr_t stack_hdrs[NATS_STACK_HEADERS];
    natsk_hdr_t* hdrs = stack_hdrs;
    natsk_hdr_t* heap_hdrs = NULL;
    size_t nhdrs = 0;

    if (!parse_sid_u64(f->sid.p, f->sid.len, &sid))
        return;

    if (is_hmsg) {
        natsk_err_t hrc = natsk_parse_headers(f->hdr_bytes, f->hdr_len,
            &status, &desc, stack_hdrs, NATS_STACK_HEADERS, &nhdrs);
        if (hrc == NATSK_ERR_LIMIT) {
            heap_hdrs = (natsk_hdr_t*)malloc(NATS_MAX_HEADERS * sizeof(*heap_hdrs));
            if (!heap_hdrs) {
                nats_fail_connection(g, "NATS: out of memory", "CONNECTION");
                return;
            }
            hrc = natsk_parse_headers(f->hdr_bytes, f->hdr_len,
                &status, &desc, heap_hdrs, NATS_MAX_HEADERS, &nhdrs);
            hdrs = heap_hdrs;
        }
        if (hrc != NATSK_OK) {
            free(heap_hdrs);
            nats_fail_connection(g, "NATS: invalid HMSG headers", "PROTOCOL");
            return;
        }
    }

    if (g->n_reqs > 0) {
        for (dyn_nats_req_t** pp = &g->reqs; *pp; pp = &(*pp)->next) {
            dyn_nats_req_t* r = *pp;
            if (r->sid == sid) {
                *pp = r->next;
                if (g->n_reqs > 0)
                    g->n_reqs--;
                if (is_hmsg && status == 503) {
                    JSValue err = nats_make_error(g->ctx, "NATS: no responders available for request", "NO_RESPONDERS");
                    if (JS_IsException(err)) {
                        dyn_exc_drop(g->ctx);
                        err = JS_UNDEFINED;
                    }
                    nats_call_fn1(g->ctx, r->reject, err);
                } else {
                    JSValue msg = nats_build_message(g->ctx, g->self, f, sid, status, desc, hdrs, nhdrs, is_hmsg);
                    if (JS_IsException(msg)) {
                        dyn_exc_drop(g->ctx);
                        JSValue err = nats_make_error(g->ctx, "NATS: failed to build message", "INTERNAL");
                        if (JS_IsException(err)) {
                            dyn_exc_drop(g->ctx);
                            err = JS_UNDEFINED;
                        }
                        nats_call_fn1(g->ctx, r->reject, err);
                    } else {
                        nats_call_fn1(g->ctx, r->resolve, msg);
                    }
                }
                JS_FreeValue(g->ctx, r->resolve);
                JS_FreeValue(g->ctx, r->reject);
                free(r);
                free(heap_hdrs);
                nats_release_if_idle(g);
                return;
            }
        }
    }

    for (dyn_nats_sub_t* sub = g->subs; sub; sub = sub->next) {
        if (sub->sid == sid) {
            size_t msg_bytes = f->payload_len + f->hdr_len + f->subject.len + f->reply_to.len;
            JSValue msg = nats_build_message(g->ctx, sub->client_obj, f, sid, status, desc, hdrs, nhdrs, is_hmsg);
            free(heap_hdrs);
            if (JS_IsException(msg)) {
                dyn_exc_drop(g->ctx);
                return;
            }
            if (msg_bytes == 0)
                msg_bytes = 1;
            nats_sub_deliver(g, sub, msg, msg_bytes);
            return;
        }
    }

    free(heap_hdrs);
}

static void nats_handle_pong(dyn_nats_t* g)
{
    if (g->state == NATS_ST_CONNECT_PING) {
        JSValue rsv = g->connect_resolve;
        JSValue rej = g->connect_reject;
        JSValue info = JS_IsUndefined(g->server_info) ? JS_NewObject(g->ctx) : JS_DupValue(g->ctx, g->server_info);
        g->connect_resolve = JS_UNDEFINED;
        g->connect_reject = JS_UNDEFINED;
        g->connect_deadline_ms = 0;
        g->state = NATS_ST_CONNECTED;
        if (JS_IsException(info)) {
            dyn_exc_drop(g->ctx);
            info = JS_UNDEFINED;
        }
        nats_call_fn1(g->ctx, rsv, info);
        JS_FreeValue(g->ctx, rsv);
        JS_FreeValue(g->ctx, rej);
        nats_release_if_idle(g);
        return;
    }

    if (!g->fhead)
        return;

    dyn_nats_flush_t* f = g->fhead;
    g->fhead = f->next;
    if (!g->fhead)
        g->ftail = NULL;
    if (g->n_flushes > 0)
        g->n_flushes--;

    if (f->kind == NATS_FLUSH_SUB_DRAIN) {
        if (f->sub && f->sub->client == g)
            nats_sub_unlink(g, f->sub);
        nats_call_fn1(g->ctx, f->resolve, JS_UNDEFINED);
        JS_FreeValue(g->ctx, f->resolve);
        JS_FreeValue(g->ctx, f->reject);
        JS_FreeValue(g->ctx, f->sub_obj);
        free(f);
        nats_release_if_idle(g);
        return;
    }

    if (f->kind == NATS_FLUSH_CLIENT_DRAIN) {
        JSValue rsv = f->resolve;
        JSValue rej = f->reject;
        JSValue client_obj = g->self_held ? JS_DupValue(g->ctx, g->self) : JS_UNDEFINED;
        JS_FreeValue(g->ctx, f->sub_obj);
        free(f);

        g->state = NATS_ST_DEAD;
        nats_close_socket(g);
        nats_drop_pending(g, "NATS: connection drained", "CLOSED");
        nats_emit_close(g);
        nats_call_fn1(g->ctx, rsv, JS_UNDEFINED);
        JS_FreeValue(g->ctx, rsv);
        JS_FreeValue(g->ctx, rej);
        if (!JS_IsUndefined(client_obj)) {
            JSValue cr = dyn_res_close_method(g->ctx, client_obj, 0, NULL);
            if (JS_IsException(cr))
                dyn_exc_drop(g->ctx);
            JS_FreeValue(g->ctx, cr);
            JS_FreeValue(g->ctx, client_obj);
        }
        if (!g->closing)
            nats_release_if_idle(g);
        return;
    }

    nats_call_fn1(g->ctx, f->resolve, JS_UNDEFINED);
    JS_FreeValue(g->ctx, f->resolve);
    JS_FreeValue(g->ctx, f->reject);
    JS_FreeValue(g->ctx, f->sub_obj);
    free(f);
    nats_release_if_idle(g);
}

static void nats_handle_frame(dyn_nats_t* g, const natsk_frame_t* f)
{
    switch (f->op) {
    case NATSK_OP_INFO: {
        int tls_req = 0;
        JSValue info = nats_parse_info_obj(g, f->info_json.p, f->info_json.len, &tls_req);
        if (JS_IsException(info)) {
            nats_fail_connection(g, "NATS: invalid INFO JSON", "PROTOCOL");
            return;
        }
        JS_FreeValue(g->ctx, g->server_info);
        g->server_info = info;
        if (g->state == NATS_ST_WAIT_INFO) {
            if (g->use_tls || tls_req) {
#ifdef CONFIG_TLS
                g->use_tls = 1;
                (void)nats_start_tls(g);
#else
                nats_fail_connection(g, "NATS: TLS not available in this build", "TLS_UNAVAILABLE");
#endif
            } else {
                if (nats_send_connect_and_ping(g) < 0)
                    nats_fail_connection(g, "NATS: failed to send CONNECT", "CONNECTION");
            }
        }
        break;
    }
    case NATSK_OP_PING:
        if (natsk_encode_pong(&g->obuf) != NATSK_OK || nats_flush_out(g) < 0)
            nats_fail_connection(g, "NATS: failed to send PONG", "CONNECTION");
        break;
    case NATSK_OP_PONG:
        nats_handle_pong(g);
        break;
    case NATSK_OP_OK:
        break;
    case NATSK_OP_ERR: {
        const char* p = f->err_msg.p;
        size_t n = f->err_msg.len;
        if (n >= 2u && p[0] == '\'' && p[n - 1u] == '\'') {
            p++;
            n -= 2u;
        }
        char* msg = (char*)malloc(n + 1u);
        if (!msg) {
            nats_fail_connection(g, "NATS: out of memory", "CONNECTION");
            return;
        }
        if (n > 0)
            memcpy(msg, p, n);
        msg[n] = '\0';
        if (g->state == NATS_ST_WAIT_INFO || g->state == NATS_ST_CONNECT_PING) {
            nats_fail_connection(g, msg, "SERVER_ERROR");
        } else {
            JSValue err = nats_make_error(g->ctx, msg, "SERVER_ERROR");
            if (JS_IsException(err))
                dyn_exc_drop(g->ctx);
            else
                nats_emit_error(g, err);
        }
        free(msg);
        break;
    }
    case NATSK_OP_MSG:
    case NATSK_OP_HMSG:
        nats_handle_msg_frame(g, f);
        break;
    }
}

static void nats_parse_buffered(dyn_nats_t* g)
{
    if (g->in_parse)
        return;
    g->in_parse = 1;
    while (!nats_gone(g) && g->state != NATS_ST_TLS_HANDSHAKE) {
        size_t consumed = 0;
        natsk_frame_t frame;
        natsk_err_t rc = natsk_parse_frame(g->rbuf + g->rpos, g->rlen - g->rpos,
            g->max_payload, &consumed, &frame);
        if (rc == NATSK_MORE)
            break;
        if (rc != NATSK_OK) {
            g->in_parse = 0;
            nats_fail_connection(g, rc == NATSK_ERR_LIMIT
                    ? "NATS: incoming frame exceeds maxPayload"
                    : "NATS: protocol parse error",
                "PROTOCOL");
            return;
        }
        g->rpos += consumed;
        nats_handle_frame(g, &frame);
        if (nats_gone(g) || g->state == NATS_ST_TLS_HANDSHAKE) {
            g->in_parse = 0;
            return;
        }
    }
    if (g->rpos > 0) {
        size_t rem = g->rlen - g->rpos;
        if (rem > 0)
            memmove(g->rbuf, g->rbuf + g->rpos, rem);
        g->rlen = rem;
        g->rpos = 0;
    }
    g->in_parse = 0;
}

static int nats_rbuf_reserve(dyn_nats_t* g, size_t need)
{
    size_t c = g->rcap;
    uint8_t* np;
    if (need <= c)
        return 0;
    if (c == 0)
        c = 4096u;
    while (c < need) {
        if (c > SIZE_MAX / 2u) {
            c = need;
            break;
        }
        c = c < (1u << 20) ? c * 2u : c + (c / 4u);
    }
    np = (uint8_t*)realloc(g->rbuf, c);
    if (!np)
        return -1;
    g->rbuf = np;
    g->rcap = c;
    return 0;
}

static void nats_on_recv_inner(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    dyn_nats_t* g = (dyn_nats_t*)ud;
    (void)aio;

    if (nats_gone(g))
        return;
    if (res < 0) {
        nats_fail_connection(g, "NATS: connection error", "CONNECTION");
        return;
    }
    if (res == 0 && len == 0) {
        nats_fail_connection(g, "NATS: server closed connection", "CONNECTION");
        return;
    }
    if (!g->in_parse && g->rpos > 0) {
        size_t rem = g->rlen - g->rpos;
        if (rem > 0)
            memmove(g->rbuf, g->rbuf + g->rpos, rem);
        g->rlen = rem;
        g->rpos = 0;
    }
    {
        size_t rbuf_lim = g->max_payload <= SIZE_MAX - (NATSK_MAX_CONTROL_LINE + 4096u)
            ? g->max_payload + NATSK_MAX_CONTROL_LINE + 4096u
            : SIZE_MAX;
        if (g->rlen - g->rpos + (size_t)len > rbuf_lim) {
            nats_fail_connection(g, "NATS: receive buffer exceeds limit", "PROTOCOL");
            return;
        }
    }
    if (nats_rbuf_reserve(g, g->rlen + (size_t)len) < 0) {
        nats_fail_connection(g, "NATS: out of memory", "CONNECTION");
        return;
    }
    memcpy(g->rbuf + g->rlen, buf, len);
    g->rlen += len;
    nats_parse_buffered(g);
}

static void nats_on_recv(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    dyn_nats_t* g = (dyn_nats_t*)ud;
    g->cb_depth++;
    nats_on_recv_inner(aio, res, buf, len, ud);
    nats_cb_exit(g);
}

static void nats_on_connect_inner(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    dyn_nats_t* g = (dyn_nats_t*)ud;
    (void)aio;
    (void)buf;
    (void)len;

    if (nats_gone(g))
        return;
    if (res < 0) {
        char m[192];
        snprintf(m, sizeof m, "NATS: connect failed: %s",
            res > -4096 ? dyn_errstr(-res) : "network error");
        nats_fail_connection(g, m, "CONNECTION");
        return;
    }
    g->state = NATS_ST_WAIT_INFO;
    if (dyn_aio_recv(g->aio, g->fd, 0, 1, nats_on_recv, g) < 0)
        nats_fail_connection(g, "NATS: cannot read from socket", "CONNECTION");
}

static void nats_on_connect(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    dyn_nats_t* g = (dyn_nats_t*)ud;
    g->cb_depth++;
    nats_on_connect_inner(aio, res, buf, len, ud);
    nats_cb_exit(g);
}

static void nats_tick_inner(void* udata)
{
    dyn_nats_t* g = (dyn_nats_t*)udata;
    uint64_t now;
    dyn_nats_req_t** pp;

    if (nats_gone(g))
        return;
    now = dyn_timer_now_ms();
    if (g->connect_deadline_ms && now >= g->connect_deadline_ms) {
        nats_fail_connection(g, "NATS: connect timed out", "TIMEOUT");
        return;
    }
    pp = &g->reqs;
    while (*pp) {
        dyn_nats_req_t* r = *pp;
        if (r->deadline_ms && now >= r->deadline_ms) {
            *pp = r->next;
            if (g->n_reqs > 0)
                g->n_reqs--;
            if (g->state == NATS_ST_CONNECTED && g->fd >= 0) {
                if (natsk_encode_unsub(&g->obuf, r->sid, 0) == NATSK_OK)
                    (void)nats_flush_out(g);
            }
            {
                JSValue err = nats_make_error(g->ctx, "NATS: request timed out", "TIMEOUT");
                if (JS_IsException(err)) {
                    dyn_exc_drop(g->ctx);
                    err = JS_UNDEFINED;
                }
                nats_call_fn1(g->ctx, r->reject, err);
            }
            JS_FreeValue(g->ctx, r->resolve);
            JS_FreeValue(g->ctx, r->reject);
            free(r);
            nats_release_if_idle(g);
            if (nats_gone(g))
                return;
            continue;
        }
        pp = &(*pp)->next;
    }
}

static void nats_tick(void* udata)
{
    dyn_nats_t* g = (dyn_nats_t*)udata;
    g->cb_depth++;
    nats_tick_inner(udata);
    nats_cb_exit(g);
}

/* NATSSubscription methods and lifecycle */

static dyn_nats_sub_t* nats_sub_this(JSContext* ctx, JSValueConst this_val)
{
    return (dyn_nats_sub_t*)JS_GetOpaque2(ctx, this_val, dyn_nats_sub_class_id);
}

static JSValue nats_sub_get_sid(JSContext* ctx, JSValueConst this_val)
{
    dyn_nats_sub_t* sub = nats_sub_this(ctx, this_val);
    return sub ? JS_NewInt64(ctx, (int64_t)sub->sid) : JS_EXCEPTION;
}

static JSValue nats_sub_get_subject(JSContext* ctx, JSValueConst this_val)
{
    dyn_nats_sub_t* sub = nats_sub_this(ctx, this_val);
    return sub ? JS_NewString(ctx, sub->subject ? sub->subject : "") : JS_EXCEPTION;
}

static JSValue nats_sub_get_queue(JSContext* ctx, JSValueConst this_val)
{
    dyn_nats_sub_t* sub = nats_sub_this(ctx, this_val);
    if (!sub)
        return JS_EXCEPTION;
    return sub->queue ? JS_NewString(ctx, sub->queue) : JS_UNDEFINED;
}

static JSValue nats_sub_get_closed(JSContext* ctx, JSValueConst this_val)
{
    dyn_nats_sub_t* sub = nats_sub_this(ctx, this_val);
    return sub ? JS_NewBool(ctx, sub->closed != 0) : JS_EXCEPTION;
}

static JSValue nats_sub_unsubscribe(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_nats_sub_t* sub = nats_sub_this(ctx, this_val);
    uint64_t max_msgs = 0;

    if (!sub)
        return JS_EXCEPTION;
    if (argc > 0 && !JS_IsUndefined(argv[0])) {
        double d = 0;
        if (!JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &d, argv[0]) < 0)
            return JS_HasException(ctx) ? JS_EXCEPTION
                                        : JS_ThrowTypeError(ctx, "NATS: max must be a positive integer");
        if (!isfinite(d) || d < 1.0 || d > 9007199254740991.0 || trunc(d) != d)
            return JS_ThrowRangeError(ctx, "NATS: max must be a positive integer");
        max_msgs = (uint64_t)d;
    }

    if (sub->closed)
        return JS_UNDEFINED;

    if (sub->client && !nats_gone(sub->client) && sub->client->state == NATS_ST_CONNECTED) {
        size_t mark = sub->client->obuf.len;
        if (natsk_encode_unsub(&sub->client->obuf, sub->sid, max_msgs) != NATSK_OK) {
            sub->client->obuf.len = mark;
            return JS_ThrowOutOfMemory(ctx);
        }
        if (nats_out_over_cap(sub->client)) {
            sub->client->obuf.len = mark;
            return nats_throw_error(ctx, "NATS: outbound write buffer limit exceeded", "BACKPRESSURE");
        }
        if (nats_flush_soon(sub->client) < 0) {
            nats_fail_connection(sub->client, "NATS: write failed", "CONNECTION");
            return nats_throw_error(ctx, "NATS: write failed", "CONNECTION");
        }
    }

    if (max_msgs > 0) {
        sub->max_msgs = max_msgs;
        if (sub->received >= sub->max_msgs && sub->client) {
            dyn_nats_t* g = sub->client;
            nats_sub_unlink(g, sub);
            nats_release_if_idle(g);
        }
    } else if (sub->client) {
        dyn_nats_t* g = sub->client;
        nats_sub_unlink(g, sub);
        nats_release_if_idle(g);
    } else {
        sub->closed = 1;
        nats_sub_finish_waiters(sub);
    }
    return JS_UNDEFINED;
}

static JSValue nats_sub_drain(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_nats_sub_t* sub = nats_sub_this(ctx, this_val);
    JSValue fns[2], prom;
    dyn_nats_flush_t* f;
    (void)argc;
    (void)argv;

    if (!sub)
        return JS_EXCEPTION;
    prom = JS_NewPromiseCapability(ctx, fns);
    if (JS_IsException(prom))
        return JS_EXCEPTION;

    if (sub->closed || !sub->client || nats_gone(sub->client) || sub->client->state != NATS_ST_CONNECTED) {
        if (sub->client) {
            dyn_nats_t* g = sub->client;
            nats_sub_unlink(g, sub);
            nats_release_if_idle(g);
        } else {
            sub->closed = 1;
            nats_sub_finish_waiters(sub);
        }
        nats_call_fn1(ctx, fns[0], JS_UNDEFINED);
        JS_FreeValue(ctx, fns[0]);
        JS_FreeValue(ctx, fns[1]);
        return prom;
    }

    dyn_nats_t* g = sub->client;
    f = (dyn_nats_flush_t*)calloc(1, sizeof(*f));
    if (!f) {
        JS_FreeValue(ctx, fns[0]);
        JS_FreeValue(ctx, fns[1]);
        JS_FreeValue(ctx, prom);
        return JS_ThrowOutOfMemory(ctx);
    }
    {
        size_t mark = g->obuf.len;
        if (natsk_encode_unsub(&g->obuf, sub->sid, 0) != NATSK_OK
            || natsk_encode_ping(&g->obuf) != NATSK_OK) {
            g->obuf.len = mark;
            free(f);
            JS_FreeValue(ctx, fns[0]);
            JS_FreeValue(ctx, fns[1]);
            JS_FreeValue(ctx, prom);
            return JS_ThrowOutOfMemory(ctx);
        }
        if (nats_out_over_cap(g)) {
            g->obuf.len = mark;
            free(f);
            JSValue err = nats_make_error(ctx, "NATS: outbound write buffer limit exceeded", "BACKPRESSURE");
            if (JS_IsException(err)) {
                dyn_exc_drop(ctx);
                err = JS_UNDEFINED;
            }
            nats_call_fn1(ctx, fns[1], err);
            JS_FreeValue(ctx, fns[0]);
            JS_FreeValue(ctx, fns[1]);
            return prom;
        }
        if (nats_flush_out(g) < 0) {
            free(f);
            JSValue err = nats_make_error(ctx, "NATS: write failed", "CONNECTION");
            if (JS_IsException(err)) {
                dyn_exc_drop(ctx);
                err = JS_UNDEFINED;
            }
            nats_call_fn1(ctx, fns[1], err);
            JS_FreeValue(ctx, fns[0]);
            JS_FreeValue(ctx, fns[1]);
            nats_fail_connection(g, "NATS: write failed", "CONNECTION");
            return prom;
        }
    }

    sub->draining = 1;
    f->kind = NATS_FLUSH_SUB_DRAIN;
    f->resolve = fns[0];
    f->reject = fns[1];
    f->sub_obj = JS_DupValue(ctx, this_val);
    f->sub = sub;
    if (g->ftail)
        g->ftail->next = f;
    else
        g->fhead = f;
    g->ftail = f;
    g->n_flushes++;
    nats_hold(ctx, sub->client_obj, g);
    return prom;
}

static JSValue nats_sub_next(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_nats_sub_t* sub = nats_sub_this(ctx, this_val);
    JSValue fns[2], prom;
    (void)argc;
    (void)argv;

    if (!sub)
        return JS_EXCEPTION;
    prom = JS_NewPromiseCapability(ctx, fns);
    if (JS_IsException(prom))
        return JS_EXCEPTION;

    if (sub->mhead < sub->mtail) {
        JSValue msg = sub->msg_queue[sub->mhead];
        size_t sz = sub->msg_sizes[sub->mhead];
        sub->mhead++;
        if (sub->qbytes >= sz)
            sub->qbytes -= sz;
        else
            sub->qbytes = 0;
        if (sub->mhead == sub->mtail)
            sub->mhead = sub->mtail = 0;
        if (sub->client && sub->client->rx_paused)
            nats_rx_maybe_resume(sub->client);
        JSValue res = nats_iter_result(ctx, msg, 0);
        if (JS_IsException(res)) {
            dyn_exc_drop(ctx);
            res = JS_UNDEFINED;
        }
        nats_call_fn1(ctx, fns[0], res);
        JS_FreeValue(ctx, fns[0]);
        JS_FreeValue(ctx, fns[1]);
        return prom;
    }

    if (sub->slow_consumer) {
        sub->slow_consumer = 0;
        JSValue err = nats_make_error(ctx,
            "NATS: slow consumer: subscription queue overflow", "SLOW_CONSUMER");
        if (JS_IsException(err)) {
            dyn_exc_drop(ctx);
            err = JS_UNDEFINED;
        }
        nats_call_fn1(ctx, fns[1], err);
        JS_FreeValue(ctx, fns[0]);
        JS_FreeValue(ctx, fns[1]);
        return prom;
    }

    if (sub->closed) {
        JSValue res = nats_iter_result(ctx, JS_UNDEFINED, 1);
        if (JS_IsException(res)) {
            dyn_exc_drop(ctx);
            res = JS_UNDEFINED;
        }
        nats_call_fn1(ctx, fns[0], res);
        JS_FreeValue(ctx, fns[0]);
        JS_FreeValue(ctx, fns[1]);
        return prom;
    }

    if ((sub->wtail - sub->whead) >= NATS_SUB_MAX_QUEUE) {
        JSValue err = nats_make_error(ctx, "NATS: too many pending waiters", "QUEUE_FULL");
        if (JS_IsException(err)) {
            dyn_exc_drop(ctx);
            err = JS_UNDEFINED;
        }
        nats_call_fn1(ctx, fns[1], err);
        JS_FreeValue(ctx, fns[0]);
        JS_FreeValue(ctx, fns[1]);
        return prom;
    }

    if (sub->wtail == sub->wcap) {
        if (sub->whead > 0) {
            uint32_t rem = sub->wtail - sub->whead;
            if (rem > 0)
                memmove(sub->waiters, sub->waiters + sub->whead, (size_t)rem * sizeof(*sub->waiters));
            sub->whead = 0;
            sub->wtail = rem;
        } else {
            uint32_t ncap = sub->wcap ? sub->wcap * 2u : 4u;
            if (ncap > NATS_SUB_MAX_QUEUE)
                ncap = NATS_SUB_MAX_QUEUE;
            nats_waiter_t* nw = (nats_waiter_t*)realloc(sub->waiters, (size_t)ncap * sizeof(*nw));
            if (!nw) {
                JS_FreeValue(ctx, fns[0]);
                JS_FreeValue(ctx, fns[1]);
                JS_FreeValue(ctx, prom);
                return JS_ThrowOutOfMemory(ctx);
            }
            sub->waiters = nw;
            sub->wcap = ncap;
        }
    }
    sub->waiters[sub->wtail].resolve = fns[0];
    sub->waiters[sub->wtail].reject = fns[1];
    sub->wtail++;
    return prom;
}

static JSValue nats_sub_return(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_nats_sub_t* sub = nats_sub_this(ctx, this_val);
    JSValue fns[2], prom, res;
    (void)argc;
    (void)argv;

    if (!sub)
        return JS_EXCEPTION;
    if (!sub->closed) {
        JSValue r = nats_sub_unsubscribe(ctx, this_val, 0, NULL);
        if (JS_IsException(r))
            dyn_exc_drop(ctx);
        JS_FreeValue(ctx, r);
    }
    prom = JS_NewPromiseCapability(ctx, fns);
    if (JS_IsException(prom))
        return JS_EXCEPTION;
    res = nats_iter_result(ctx, JS_UNDEFINED, 1);
    if (JS_IsException(res)) {
        dyn_exc_drop(ctx);
        res = JS_UNDEFINED;
    }
    nats_call_fn1(ctx, fns[0], res);
    JS_FreeValue(ctx, fns[0]);
    JS_FreeValue(ctx, fns[1]);
    return prom;
}

static JSValue nats_sub_throw(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_nats_sub_t* sub = nats_sub_this(ctx, this_val);
    JSValue fns[2], prom, err;

    if (!sub)
        return JS_EXCEPTION;
    if (!sub->closed) {
        JSValue r = nats_sub_unsubscribe(ctx, this_val, 0, NULL);
        if (JS_IsException(r))
            dyn_exc_drop(ctx);
        JS_FreeValue(ctx, r);
    }
    prom = JS_NewPromiseCapability(ctx, fns);
    if (JS_IsException(prom))
        return JS_EXCEPTION;
    err = argc > 0 ? JS_DupValue(ctx, argv[0]) : JS_UNDEFINED;
    nats_call_fn1(ctx, fns[1], err);
    JS_FreeValue(ctx, fns[0]);
    JS_FreeValue(ctx, fns[1]);
    return prom;
}

static JSValue nats_sub_async_iter(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return JS_DupValue(ctx, this_val);
}

static void nats_sub_finalizer(JSRuntime* rt, JSValue val)
{
    dyn_nats_sub_t* sub = (dyn_nats_sub_t*)JS_GetOpaque(val, dyn_nats_sub_class_id);
    if (!sub)
        return;
    nats_in_final++;
    JS_FreeValueRT(rt, sub->client_obj);
    JS_FreeValueRT(rt, sub->sub_obj);
    JS_FreeValueRT(rt, sub->callback);
    for (uint32_t i = sub->mhead; i < sub->mtail; i++)
        JS_FreeValueRT(rt, sub->msg_queue[i]);
    free(sub->msg_queue);
    free(sub->msg_sizes);
    for (uint32_t i = sub->whead; i < sub->wtail; i++) {
        JS_FreeValueRT(rt, sub->waiters[i].resolve);
        JS_FreeValueRT(rt, sub->waiters[i].reject);
    }
    free(sub->waiters);
    free(sub->subject);
    free(sub->queue);
    free(sub);
    nats_in_final--;
}

static void nats_sub_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    dyn_nats_sub_t* sub = (dyn_nats_sub_t*)JS_GetOpaque(val, dyn_nats_sub_class_id);
    if (!sub)
        return;
    JS_MarkValue(rt, sub->client_obj, mark_func);
    // sub->sub_obj is owned and marked by g->subs in dyn_nats_gc_mark; never double-mark here
    JS_MarkValue(rt, sub->callback, mark_func);
    for (uint32_t i = sub->mhead; i < sub->mtail; i++)
        JS_MarkValue(rt, sub->msg_queue[i], mark_func);
    for (uint32_t i = sub->whead; i < sub->wtail; i++) {
        JS_MarkValue(rt, sub->waiters[i].resolve, mark_func);
        JS_MarkValue(rt, sub->waiters[i].reject, mark_func);
    }
}

static const JSClassDef dyn_nats_sub_class = {
    "NATSSubscription",
    .finalizer = nats_sub_finalizer,
    .gc_mark = nats_sub_gc_mark,
};

static const JSCFunctionListEntry dyn_nats_sub_proto[] = {
    JS_CFUNC_DEF("unsubscribe", 0, nats_sub_unsubscribe),
    JS_CFUNC_DEF("drain", 0, nats_sub_drain),
    JS_CFUNC_DEF("next", 0, nats_sub_next),
    JS_CFUNC_DEF("return", 0, nats_sub_return),
    JS_CFUNC_DEF("throw", 1, nats_sub_throw),
    JS_CFUNC_DEF("[Symbol.asyncIterator]", 0, nats_sub_async_iter),
    JS_CGETSET_DEF("sid", nats_sub_get_sid, NULL),
    JS_CGETSET_DEF("subject", nats_sub_get_subject, NULL),
    JS_CGETSET_DEF("queue", nats_sub_get_queue, NULL),
    JS_CGETSET_DEF("closed", nats_sub_get_closed, NULL),
};

/* NATSClient JS methods */

static JSValue dyn_nats_connect(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_nats_t* g = nats_this(ctx, this_val);
    JSValue fns[2], prom;
    (void)argc;
    (void)argv;

    if (!g)
        return JS_EXCEPTION;
    prom = JS_NewPromiseCapability(ctx, fns);
    if (JS_IsException(prom))
        return JS_EXCEPTION;

    if (g->state != NATS_ST_INIT) {
        JSValue err = nats_make_error(ctx, "NATS: already connected or connecting", "INVALID_STATE");
        if (JS_IsException(err)) {
            dyn_exc_drop(ctx);
            err = JS_UNDEFINED;
        }
        nats_call_fn1(ctx, fns[1], err);
        JS_FreeValue(ctx, fns[0]);
        JS_FreeValue(ctx, fns[1]);
        return prom;
    }

    g->aio = dyn_net_reactor_acquire(ctx);
    if (!g->aio) {
        JS_FreeValue(ctx, fns[0]);
        JS_FreeValue(ctx, fns[1]);
        JS_FreeValue(ctx, prom);
        return dyn_net_throw_no_reactor(ctx, "NATS");
    }
    g->released = 0;

    g->fd = dyn_aio_connect(g->aio, g->host ? g->host : "127.0.0.1", g->port, nats_on_connect, g);
    if (g->fd < 0) {
        char m[192];
        snprintf(m, sizeof m, "NATS: connect: %s", dyn_errstr(errno));
        nats_close_socket(g);
        JSValue err = nats_make_error(ctx, m, "CONNECTION");
        if (JS_IsException(err)) {
            dyn_exc_drop(ctx);
            err = JS_UNDEFINED;
        }
        nats_call_fn1(ctx, fns[1], err);
        JS_FreeValue(ctx, fns[0]);
        JS_FreeValue(ctx, fns[1]);
        return prom;
    }

    if (dyn_net_on_drain(nats_tick, g) == 0)
        g->hooked = 1;
    g->state = NATS_ST_CONNECTING;
    g->connect_resolve = fns[0];
    g->connect_reject = fns[1];
    if (g->connect_timeout_ms > 0)
        g->connect_deadline_ms = dyn_timer_now_ms() + g->connect_timeout_ms;
    nats_hold(ctx, this_val, g);
    return prom;
}

static JSValue dyn_nats_publish(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_nats_t* g = nats_this(ctx, this_val);
    if (!g)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "NATS: publish requires a subject");
    return nats_publish_impl(ctx, g, argv[0],
        argc > 1 ? argv[1] : JS_UNDEFINED,
        argc > 2 ? argv[2] : JS_UNDEFINED);
}

static JSValue dyn_nats_subscribe(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_nats_t* g = nats_this(ctx, this_val);
    const char* subj = NULL;
    size_t slen = 0;
    char* queue = NULL;
    size_t qlen = 0;
    uint64_t max_msgs = 0;
    size_t max_pending_bytes = NATS_SUB_DEFAULT_MAX_BYTES;
    JSValue cb = JS_UNDEFINED;
    dyn_nats_sub_t* sub;
    JSValue obj;

    if (!g)
        return JS_EXCEPTION;
    if (g->state != NATS_ST_CONNECTED)
        return nats_throw_error(ctx, "NATS: not connected", "NOT_CONNECTED");
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "NATS: subscribe requires a subject pattern string");

    g->cb_depth++;
    subj = JS_ToCStringLen(ctx, &slen, argv[0]);
    if (!subj)
        goto fail;
    if (!natsk_pattern_valid(subj, slen)) {
        JS_ThrowRangeError(ctx, "NATS: invalid subscription pattern");
        goto fail;
    }

    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        if (JS_IsFunction(ctx, argv[1])) {
            cb = JS_DupValue(ctx, argv[1]);
        } else if (JS_IsObject(argv[1])) {
            JSValue qv, mv, cv;
            if (dyn_opts_strict(ctx, argv[1], nats_sub_keys, (int)countof(nats_sub_keys)))
                goto fail;
            qv = JS_GetPropertyStr(ctx, argv[1], "queue");
            if (JS_IsException(qv))
                goto fail;
            if (!JS_IsUndefined(qv)) {
                const char* qs;
                if (!JS_IsString(qv)) {
                    JS_FreeValue(ctx, qv);
                    JS_ThrowTypeError(ctx, "NATS: queue must be a string");
                    goto fail;
                }
                qs = JS_ToCStringLen(ctx, &qlen, qv);
                JS_FreeValue(ctx, qv);
                if (!qs)
                    goto fail;
                if (qlen == 0 || memchr(qs, 0, qlen)) {
                    JS_FreeCString(ctx, qs);
                    JS_ThrowRangeError(ctx, "NATS: invalid queue group");
                    goto fail;
                }
                queue = (char*)malloc(qlen + 1u);
                if (!queue) {
                    JS_FreeCString(ctx, qs);
                    JS_ThrowOutOfMemory(ctx);
                    goto fail;
                }
                memcpy(queue, qs, qlen + 1u);
                JS_FreeCString(ctx, qs);
            }
            mv = JS_GetPropertyStr(ctx, argv[1], "max");
            if (JS_IsException(mv))
                goto fail;
            if (!JS_IsUndefined(mv)) {
                double d = 0;
                if (!JS_IsNumber(mv) || JS_ToFloat64(ctx, &d, mv) < 0) {
                    JS_FreeValue(ctx, mv);
                    if (!JS_HasException(ctx))
                        JS_ThrowTypeError(ctx, "NATS: max must be a positive integer");
                    goto fail;
                }
                JS_FreeValue(ctx, mv);
                if (!isfinite(d) || d < 1.0 || d > 9007199254740991.0 || trunc(d) != d) {
                    JS_ThrowRangeError(ctx, "NATS: max must be a positive integer");
                    goto fail;
                }
                max_msgs = (uint64_t)d;
            }
            cv = JS_GetPropertyStr(ctx, argv[1], "callback");
            if (JS_IsException(cv))
                goto fail;
            if (!JS_IsUndefined(cv)) {
                if (!JS_IsFunction(ctx, cv)) {
                    JS_FreeValue(ctx, cv);
                    JS_ThrowTypeError(ctx, "NATS: callback must be a function");
                    goto fail;
                }
                cb = cv;
            }
            {
                JSValue bv = JS_GetPropertyStr(ctx, argv[1], "maxPendingBytes");
                if (JS_IsException(bv))
                    goto fail;
                if (!JS_IsUndefined(bv)) {
                    double d = 0;
                    if (!JS_IsNumber(bv) || JS_ToFloat64(ctx, &d, bv) < 0) {
                        JS_FreeValue(ctx, bv);
                        if (!JS_HasException(ctx))
                            JS_ThrowTypeError(ctx, "NATS: maxPendingBytes must be a positive integer");
                        goto fail;
                    }
                    JS_FreeValue(ctx, bv);
                    if (!isfinite(d) || d < 1.0 || d > (double)(1u << 30) || trunc(d) != d) {
                        JS_ThrowRangeError(ctx, "NATS: maxPendingBytes must be between 1 and 1073741824");
                        goto fail;
                    }
                    max_pending_bytes = (size_t)d;
                }
            }
        } else {
            JS_ThrowTypeError(ctx, "NATS: subscribe second argument must be options or callback");
            goto fail;
        }
    }

    if (argc > 2 && !JS_IsUndefined(argv[2])) {
        if (!JS_IsFunction(ctx, argv[2])) {
            JS_ThrowTypeError(ctx, "NATS: callback must be a function");
            goto fail;
        }
        if (!JS_IsUndefined(cb)) {
            JS_ThrowTypeError(ctx, "NATS: callback provided twice");
            goto fail;
        }
        cb = JS_DupValue(ctx, argv[2]);
    }

    if (g->closing || g->state != NATS_ST_CONNECTED) {
        nats_throw_error(ctx, "NATS: not connected", "NOT_CONNECTED");
        goto fail;
    }

    uint64_t sid = ++g->next_sid;
    size_t mark = g->obuf.len;
    if (natsk_encode_sub(&g->obuf, subj, slen, queue, qlen, sid) != NATSK_OK) {
        g->obuf.len = mark;
        JS_ThrowRangeError(ctx, "NATS: invalid subject or queue");
        goto fail;
    }
    if (max_msgs > 0 && natsk_encode_unsub(&g->obuf, sid, max_msgs) != NATSK_OK) {
        g->obuf.len = mark;
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    if (nats_out_over_cap(g)) {
        g->obuf.len = mark;
        nats_throw_error(ctx, "NATS: outbound write buffer limit exceeded", "BACKPRESSURE");
        goto fail;
    }

    sub = (dyn_nats_sub_t*)calloc(1, sizeof(*sub));
    if (!sub) {
        g->obuf.len = mark;
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    sub->subject = (char*)malloc(slen + 1u);
    if (!sub->subject) {
        g->obuf.len = mark;
        free(sub);
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    memcpy(sub->subject, subj, slen + 1u);
    sub->ctx = ctx;
    sub->rt = g->rt;
    sub->client = g;
    sub->sid = sid;
    sub->queue = queue;
    sub->max_msgs = max_msgs;
    sub->max_pending_bytes = max_pending_bytes;
    sub->callback = cb;
    sub->client_obj = JS_DupValue(ctx, this_val);
    sub->sub_obj = JS_UNDEFINED;

    obj = JS_NewObjectClass(ctx, (int)dyn_nats_sub_class_id);
    if (JS_IsException(obj)) {
        g->obuf.len = mark;
        JS_FreeValue(ctx, sub->client_obj);
        JS_FreeValue(ctx, sub->callback);
        free(sub->subject);
        free(sub->queue);
        free(sub);
        JS_FreeCString(ctx, subj);
        nats_cb_exit(g);
        return JS_EXCEPTION;
    }
    JS_SetOpaque(obj, sub);

    if (nats_flush_soon(g) < 0) {
        sub->client = NULL;
        sub->closed = 1;
        JS_FreeValue(ctx, obj);
        JS_FreeCString(ctx, subj);
        nats_fail_connection(g, "NATS: write failed", "CONNECTION");
        nats_cb_exit(g);
        return nats_throw_error(ctx, "NATS: write failed", "CONNECTION");
    }

    sub->sub_obj = JS_DupValue(ctx, obj);
    sub->next = g->subs;
    g->subs = sub;
    g->n_subs++;
    nats_hold(ctx, this_val, g);
    JS_FreeCString(ctx, subj);
    nats_cb_exit(g);
    return obj;
fail:
    JS_FreeValue(ctx, cb);
    free(queue);
    if (subj)
        JS_FreeCString(ctx, subj);
    nats_cb_exit(g);
    return JS_EXCEPTION;
}

static uint64_t nats_xorshift64(uint64_t* state)
{
    uint64_t x = *state;
    if (x == 0)
        x = 0x9e3779b97f4a7c15ULL;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *state = x;
    return x;
}

static JSValue dyn_nats_request(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_nats_t* g = nats_this(ctx, this_val);
    const char* subj = NULL;
    size_t slen = 0;
    const uint8_t* pbytes = NULL;
    size_t plen = 0;
    const char* pcstr = NULL;
    JSValue pab = JS_UNDEFINED;
    nats_hdr_list_t hl;
    int has_headers = 0;
    uint64_t timeout_ms = NATS_DEFAULT_REQUEST_MS;
    char inbox[64];
    int ilen;
    JSValue fns[2], prom;
    dyn_nats_req_t* req;
    natsk_err_t rc;

    memset(&hl, 0, sizeof hl);
    if (!g)
        return JS_EXCEPTION;
    if (g->state != NATS_ST_CONNECTED)
        return nats_throw_error(ctx, "NATS: not connected", "NOT_CONNECTED");
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "NATS: request requires a subject");

    g->cb_depth++;
    subj = JS_ToCStringLen(ctx, &slen, argv[0]);
    if (!subj)
        goto fail;
    if (!natsk_subject_valid(subj, slen)) {
        JS_ThrowRangeError(ctx, "NATS: invalid subject");
        goto fail;
    }

    if (argc > 2 && !JS_IsUndefined(argv[2])) {
        JSValue tv, hv;
        if (!JS_IsObject(argv[2])) {
            JS_ThrowTypeError(ctx, "NATS: request options must be an object");
            goto fail;
        }
        if (dyn_opts_strict(ctx, argv[2], nats_req_keys, (int)countof(nats_req_keys)))
            goto fail;
        tv = JS_GetPropertyStr(ctx, argv[2], "timeoutMs");
        if (JS_IsException(tv))
            goto fail;
        if (!JS_IsUndefined(tv)) {
            double d = 0;
            if (!JS_IsNumber(tv) || JS_ToFloat64(ctx, &d, tv) < 0) {
                JS_FreeValue(ctx, tv);
                if (!JS_HasException(ctx))
                    JS_ThrowTypeError(ctx, "NATS: timeoutMs must be a number");
                goto fail;
            }
            JS_FreeValue(ctx, tv);
            if (!isfinite(d) || d < 0 || d > (double)INT_MAX || trunc(d) != d) {
                JS_ThrowRangeError(ctx, "NATS: timeoutMs must be a non-negative integer");
                goto fail;
            }
            timeout_ms = (uint64_t)d;
        }
        hv = JS_GetPropertyStr(ctx, argv[2], "headers");
        if (JS_IsException(hv))
            goto fail;
        if (!JS_IsUndefined(hv)) {
            if (nats_parse_js_headers(ctx, hv, &hl) < 0) {
                JS_FreeValue(ctx, hv);
                goto fail;
            }
            JS_FreeValue(ctx, hv);
            has_headers = 1;
        }
    }

    if (g->closing || g->state != NATS_ST_CONNECTED) {
        nats_throw_error(ctx, "NATS: not connected", "NOT_CONNECTED");
        goto fail;
    }

    if (nats_extract_payload(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, &pbytes, &plen, &pcstr, &pab) < 0)
        goto fail;
    if (plen > g->max_payload) {
        nats_throw_error(ctx, "NATS: payload exceeds maxPayload", "MAX_PAYLOAD");
        goto fail;
    }

    uint64_t sid = ++g->next_sid;
    uint64_t r1 = nats_xorshift64(&g->inbox_rng);
    ilen = snprintf(inbox, sizeof inbox, "_INBOX.%016llx.%llu",
        (unsigned long long)r1, (unsigned long long)sid);
    if (ilen <= 0 || (size_t)ilen >= sizeof inbox) {
        JS_ThrowInternalError(ctx, "NATS: inbox formatting failed");
        goto fail;
    }

    size_t mark = g->obuf.len;
    if (natsk_encode_sub(&g->obuf, inbox, (size_t)ilen, NULL, 0, sid) != NATSK_OK
        || natsk_encode_unsub(&g->obuf, sid, 1u) != NATSK_OK) {
        g->obuf.len = mark;
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    if (has_headers)
        rc = natsk_encode_hpub(&g->obuf, subj, slen, inbox, (size_t)ilen, hl.hdrs, hl.nhdrs, pbytes, plen);
    else
        rc = natsk_encode_pub(&g->obuf, subj, slen, inbox, (size_t)ilen, pbytes, plen);
    if (rc != NATSK_OK) {
        g->obuf.len = mark;
        if (rc == NATSK_ERR_INVAL)
            JS_ThrowTypeError(ctx, "NATS: invalid header key or value");
        else
            JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    if (nats_out_over_cap(g)) {
        g->obuf.len = mark;
        nats_throw_error(ctx, "NATS: outbound write buffer limit exceeded", "BACKPRESSURE");
        goto fail;
    }

    req = (dyn_nats_req_t*)calloc(1, sizeof(*req));
    if (!req) {
        g->obuf.len = mark;
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    prom = JS_NewPromiseCapability(ctx, fns);
    if (JS_IsException(prom)) {
        g->obuf.len = mark;
        free(req);
        goto fail;
    }

    if (nats_flush_soon(g) < 0) {
        free(req);
        JSValue err = nats_make_error(ctx, "NATS: write failed", "CONNECTION");
        if (JS_IsException(err)) {
            dyn_exc_drop(ctx);
            err = JS_UNDEFINED;
        }
        nats_call_fn1(ctx, fns[1], err);
        JS_FreeValue(ctx, fns[0]);
        JS_FreeValue(ctx, fns[1]);
        nats_hdr_list_free(ctx, &hl);
        if (pcstr)
            JS_FreeCString(ctx, pcstr);
        JS_FreeValue(ctx, pab);
        JS_FreeCString(ctx, subj);
        nats_fail_connection(g, "NATS: write failed", "CONNECTION");
        nats_cb_exit(g);
        return prom;
    }

    req->sid = sid;
    req->deadline_ms = timeout_ms > 0 ? dyn_timer_now_ms() + timeout_ms : 0;
    req->resolve = fns[0];
    req->reject = fns[1];
    req->next = g->reqs;
    g->reqs = req;
    g->n_reqs++;
    nats_hold(ctx, this_val, g);

    nats_hdr_list_free(ctx, &hl);
    if (pcstr)
        JS_FreeCString(ctx, pcstr);
    JS_FreeValue(ctx, pab);
    JS_FreeCString(ctx, subj);
    nats_cb_exit(g);
    return prom;
fail:
    nats_hdr_list_free(ctx, &hl);
    if (pcstr)
        JS_FreeCString(ctx, pcstr);
    JS_FreeValue(ctx, pab);
    if (subj)
        JS_FreeCString(ctx, subj);
    nats_cb_exit(g);
    return JS_EXCEPTION;
}

static JSValue dyn_nats_flush(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_nats_t* g = nats_this(ctx, this_val);
    JSValue fns[2], prom;
    dyn_nats_flush_t* f;
    (void)argc;
    (void)argv;

    if (!g)
        return JS_EXCEPTION;
    if (g->state != NATS_ST_CONNECTED)
        return nats_throw_error(ctx, "NATS: not connected", "NOT_CONNECTED");

    prom = JS_NewPromiseCapability(ctx, fns);
    if (JS_IsException(prom))
        return JS_EXCEPTION;
    f = (dyn_nats_flush_t*)calloc(1, sizeof(*f));
    if (!f) {
        JS_FreeValue(ctx, fns[0]);
        JS_FreeValue(ctx, fns[1]);
        JS_FreeValue(ctx, prom);
        return JS_ThrowOutOfMemory(ctx);
    }
    {
        size_t mark = g->obuf.len;
        if (natsk_encode_ping(&g->obuf) != NATSK_OK) {
            g->obuf.len = mark;
            free(f);
            JS_FreeValue(ctx, fns[0]);
            JS_FreeValue(ctx, fns[1]);
            JS_FreeValue(ctx, prom);
            return JS_ThrowOutOfMemory(ctx);
        }
        if (nats_out_over_cap(g)) {
            g->obuf.len = mark;
            free(f);
            JSValue err = nats_make_error(ctx, "NATS: outbound write buffer limit exceeded", "BACKPRESSURE");
            if (JS_IsException(err)) {
                dyn_exc_drop(ctx);
                err = JS_UNDEFINED;
            }
            nats_call_fn1(ctx, fns[1], err);
            JS_FreeValue(ctx, fns[0]);
            JS_FreeValue(ctx, fns[1]);
            return prom;
        }
        if (nats_flush_out(g) < 0) {
            free(f);
            JSValue err = nats_make_error(ctx, "NATS: write failed", "CONNECTION");
            if (JS_IsException(err)) {
                dyn_exc_drop(ctx);
                err = JS_UNDEFINED;
            }
            nats_call_fn1(ctx, fns[1], err);
            JS_FreeValue(ctx, fns[0]);
            JS_FreeValue(ctx, fns[1]);
            nats_fail_connection(g, "NATS: write failed", "CONNECTION");
            return prom;
        }
    }

    f->kind = NATS_FLUSH_NORMAL;
    f->resolve = fns[0];
    f->reject = fns[1];
    f->sub_obj = JS_UNDEFINED;
    if (g->ftail)
        g->ftail->next = f;
    else
        g->fhead = f;
    g->ftail = f;
    g->n_flushes++;
    nats_hold(ctx, this_val, g);
    return prom;
}

static JSValue dyn_nats_drain(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_nats_t* g = nats_this(ctx, this_val);
    JSValue fns[2], prom;
    dyn_nats_flush_t* f;
    (void)argc;
    (void)argv;

    if (!g)
        return JS_EXCEPTION;
    prom = JS_NewPromiseCapability(ctx, fns);
    if (JS_IsException(prom))
        return JS_EXCEPTION;

    if (g->state == NATS_ST_DRAINING) {
        JSValue err = nats_make_error(ctx, "NATS: already draining", "INVALID_STATE");
        if (JS_IsException(err)) {
            dyn_exc_drop(ctx);
            err = JS_UNDEFINED;
        }
        nats_call_fn1(ctx, fns[1], err);
        JS_FreeValue(ctx, fns[0]);
        JS_FreeValue(ctx, fns[1]);
        return prom;
    }
    if (g->state != NATS_ST_CONNECTED) {
        g->cb_depth++;
        g->state = NATS_ST_DEAD;
        nats_close_socket(g);
        nats_drop_pending(g, "NATS: connection closed", "CLOSED");
        nats_emit_close(g);
        nats_call_fn1(ctx, fns[0], JS_UNDEFINED);
        JS_FreeValue(ctx, fns[0]);
        JS_FreeValue(ctx, fns[1]);
        {
            JSValue cr = dyn_res_close_method(ctx, this_val, 0, NULL);
            if (JS_IsException(cr))
                dyn_exc_drop(ctx);
            JS_FreeValue(ctx, cr);
        }
        if (!g->closing)
            nats_release_if_idle(g);
        nats_cb_exit(g);
        return prom;
    }

    size_t mark = g->obuf.len;
    for (dyn_nats_sub_t* sub = g->subs; sub; sub = sub->next) {
        if (!sub->draining) {
            if (natsk_encode_unsub(&g->obuf, sub->sid, 0) != NATSK_OK) {
                g->obuf.len = mark;
                JS_FreeValue(ctx, fns[0]);
                JS_FreeValue(ctx, fns[1]);
                JS_FreeValue(ctx, prom);
                return JS_ThrowOutOfMemory(ctx);
            }
            sub->draining = 1;
        }
    }

    f = (dyn_nats_flush_t*)calloc(1, sizeof(*f));
    if (!f) {
        g->obuf.len = mark;
        JS_FreeValue(ctx, fns[0]);
        JS_FreeValue(ctx, fns[1]);
        JS_FreeValue(ctx, prom);
        return JS_ThrowOutOfMemory(ctx);
    }
    if (natsk_encode_ping(&g->obuf) != NATSK_OK || nats_flush_out(g) < 0) {
        if (g->obuf.len > mark)
            g->obuf.len = mark;
        free(f);
        JSValue err = nats_make_error(ctx, "NATS: write failed", "CONNECTION");
        if (JS_IsException(err)) {
            dyn_exc_drop(ctx);
            err = JS_UNDEFINED;
        }
        nats_call_fn1(ctx, fns[1], err);
        JS_FreeValue(ctx, fns[0]);
        JS_FreeValue(ctx, fns[1]);
        nats_fail_connection(g, "NATS: write failed", "CONNECTION");
        return prom;
    }

    g->state = NATS_ST_DRAINING;
    f->kind = NATS_FLUSH_CLIENT_DRAIN;
    f->resolve = fns[0];
    f->reject = fns[1];
    f->sub_obj = JS_UNDEFINED;
    if (g->ftail)
        g->ftail->next = f;
    else
        g->fhead = f;
    g->ftail = f;
    g->n_flushes++;
    nats_hold(ctx, this_val, g);
    return prom;
}

static JSValue dyn_nats_on(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_nats_t* g;
    const char* ev;

    if (argc < 2)
        return JS_ThrowTypeError(ctx, "NATS: on(event, handler)");
    ev = dyn_nat_cstring_nonul(ctx, argv[0], "event name");
    if (!ev)
        return JS_EXCEPTION;
    if (!JS_IsFunction(ctx, argv[1])) {
        JS_FreeCString(ctx, ev);
        return JS_ThrowTypeError(ctx, "NATS: handler must be a function");
    }
    g = nats_this(ctx, this_val);
    if (!g) {
        JS_FreeCString(ctx, ev);
        return JS_EXCEPTION;
    }
    if (strcmp(ev, "error") == 0) {
        JS_FreeValue(ctx, g->h_error);
        g->h_error = JS_DupValue(ctx, argv[1]);
    } else if (strcmp(ev, "close") == 0) {
        JS_FreeValue(ctx, g->h_close);
        g->h_close = JS_DupValue(ctx, argv[1]);
    } else {
        JS_FreeCString(ctx, ev);
        return JS_ThrowRangeError(ctx, "NATS: on: want 'error' or 'close'");
    }
    JS_FreeCString(ctx, ev);
    return JS_DupValue(ctx, this_val);
}

static JSValue dyn_nats_off(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_nats_t* g;
    const char* ev;

    if (argc < 1)
        return JS_ThrowTypeError(ctx, "NATS: off(event, handler?)");
    ev = dyn_nat_cstring_nonul(ctx, argv[0], "event name");
    if (!ev)
        return JS_EXCEPTION;
    g = nats_this(ctx, this_val);
    if (!g) {
        JS_FreeCString(ctx, ev);
        return JS_EXCEPTION;
    }
    if (strcmp(ev, "error") == 0) {
        if (argc < 2 || JS_IsUndefined(argv[1]) || JS_StrictEq(ctx, g->h_error, argv[1])) {
            JS_FreeValue(ctx, g->h_error);
            g->h_error = JS_UNDEFINED;
        }
    } else if (strcmp(ev, "close") == 0) {
        if (argc < 2 || JS_IsUndefined(argv[1]) || JS_StrictEq(ctx, g->h_close, argv[1])) {
            JS_FreeValue(ctx, g->h_close);
            g->h_close = JS_UNDEFINED;
        }
    } else {
        JS_FreeCString(ctx, ev);
        return JS_ThrowRangeError(ctx, "NATS: off: want 'error' or 'close'");
    }
    JS_FreeCString(ctx, ev);
    return JS_DupValue(ctx, this_val);
}

static JSValue dyn_nats_get_connected(JSContext* ctx, JSValueConst this_val)
{
    DynResource* res = (DynResource*)JS_GetOpaque2(ctx, this_val, dyn_nats_class_id);
    if (!res)
        return JS_EXCEPTION;
    if (res->closed || !res->native)
        return JS_FALSE;
    dyn_nats_t* g = (dyn_nats_t*)res->native;
    return JS_NewBool(ctx, g->state == NATS_ST_CONNECTED);
}

/* Teardown, GC marking, shutdown sweep, and constructor */

static void nats_client_sweep(JSContext* ctx, JSRuntime* rt, void* opaque)
{
    dyn_nats_t* g = (dyn_nats_t*)opaque;
    JSValue s;
    (void)ctx;
    if (!g)
        return;
    nats_in_final++;
    nats_drop_pending(g, "NATS: runtime shutdown", "CLOSED");
    nats_in_final--;
    if (!g->self_held)
        return;
    s = g->self;
    g->self = JS_UNDEFINED;
    g->self_held = 0;
    JS_FreeValueRT(rt, s);
}

static void dyn_nats_teardown(dyn_nats_t* g)
{
    int was_live = (g->state != NATS_ST_DEAD);
    g->state = NATS_ST_DEAD;
    nats_close_socket(g);
    nats_drop_pending(g, "NATS: client closed", "CLOSED");
    if (was_live)
        nats_emit_close(g);

    if (g->self_held) {
        JSValue s = g->self;
        g->self = JS_UNDEFINED;
        g->self_held = 0;
        JS_RemoveShutdownSweep(g->rt, nats_client_sweep, g);
        JS_FreeValueRT(g->rt, s);
    }
    JS_FreeValueRT(g->rt, g->h_error);
    JS_FreeValueRT(g->rt, g->h_close);
    JS_FreeValueRT(g->rt, g->connect_resolve);
    JS_FreeValueRT(g->rt, g->connect_reject);
    JS_FreeValueRT(g->rt, g->server_info);

    nats_free_secret(g->token);
    nats_free_secret(g->pass);
    free(g->host);
    free(g->name);
    free(g->user);
    free(g->rbuf);
    if (g->obuf_sensitive && g->obuf.p && g->obuf.cap > 0) {
        nats_wipe(g->obuf.p, g->obuf.cap);
        g->obuf_sensitive = 0;
    }
    natsk_buf_free(&g->obuf);
#ifdef CONFIG_TLS
    if (g->tls_ctx)
        dyn_tls_ctx_free(g->tls_ctx);
    free(g->tls_ca);
    free(g->tls_cert);
    free(g->tls_key);
#endif
    memset(g, 0, sizeof(*g));
    free(g);
}

static void dyn_nats_dispose(void* native)
{
    dyn_nats_t* g = (dyn_nats_t*)native;
    if (!g)
        return;
    if (g->cb_depth > 0) {
        g->closing = 1;
        return;
    }
    dyn_nats_teardown(g);
}

static void dyn_nats_finalizer(JSRuntime* rt, JSValue val)
{
    nats_in_final++;
    dyn_res_finalizer(rt, val);
    nats_in_final--;
}

static void dyn_nats_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    DynResource* res = (DynResource*)JS_GetOpaque(val, dyn_nats_class_id);
    dyn_nats_t* g;

    if (!res || !res->native)
        return;
    g = (dyn_nats_t*)res->native;
    JS_MarkValue(rt, g->h_error, mark_func);
    JS_MarkValue(rt, g->h_close, mark_func);
    JS_MarkValue(rt, g->connect_resolve, mark_func);
    JS_MarkValue(rt, g->connect_reject, mark_func);
    JS_MarkValue(rt, g->server_info, mark_func);
    for (dyn_nats_sub_t* s = g->subs; s; s = s->next)
        JS_MarkValue(rt, s->sub_obj, mark_func);
    for (dyn_nats_req_t* r = g->reqs; r; r = r->next) {
        JS_MarkValue(rt, r->resolve, mark_func);
        JS_MarkValue(rt, r->reject, mark_func);
    }
    for (dyn_nats_flush_t* f = g->fhead; f; f = f->next) {
        JS_MarkValue(rt, f->resolve, mark_func);
        JS_MarkValue(rt, f->reject, mark_func);
        JS_MarkValue(rt, f->sub_obj, mark_func);
    }
}

/* URL and option parsing */

static int nats_parse_url(const char* url, int* out_tls, char** out_host,
    uint16_t* out_port, int* out_has_port, char** out_user, char** out_pass, char** out_token)
{
    const char* p = url;
    const char* at;
    const char* slash;
    const char* host_start;
    const char* host_end;
    size_t host_len;

    *out_tls = 0;
    *out_host = NULL;
    *out_port = NATSK_DEFAULT_PORT;
    *out_has_port = 0;
    *out_user = NULL;
    *out_pass = NULL;
    *out_token = NULL;

    for (const char* q = url; *q; q++) {
        unsigned char c = (unsigned char)*q;
        if (c <= 0x20u || c == 0x7fu)
            return -1;
    }

    if (strncmp(p, "nats://", 7u) == 0) {
        *out_tls = 0;
        p += 7u;
    } else if (strncmp(p, "tls://", 6u) == 0) {
        *out_tls = 1;
        p += 6u;
    } else {
        return -1;
    }

    slash = strchr(p, '/');
    if (slash && slash[1] != '\0')
        return -1;
    const char* auth_end = slash ? slash : p + strlen(p);
    if (auth_end == p)
        return -1;

    at = (const char*)memchr(p, '@', (size_t)(auth_end - p));
    if (at) {
        const char* colon = (const char*)memchr(p, ':', (size_t)(at - p));
        if (colon) {
            size_t ulen = (size_t)(colon - p);
            size_t plen = (size_t)(at - (colon + 1));
            char* up = (char*)malloc(ulen + 1u);
            char* pp = (char*)malloc(plen + 1u);
            if (!up || !pp) {
                free(up);
                free(pp);
                goto fail;
            }
            if (ulen > 0)
                memcpy(up, p, ulen);
            up[ulen] = '\0';
            if (plen > 0)
                memcpy(pp, colon + 1, plen);
            pp[plen] = '\0';
            *out_user = up;
            *out_pass = pp;
        } else {
            size_t tlen = (size_t)(at - p);
            if (tlen == 0)
                goto fail;
            *out_token = (char*)malloc(tlen + 1u);
            if (!*out_token)
                goto fail;
            memcpy(*out_token, p, tlen);
            (*out_token)[tlen] = '\0';
        }
        p = at + 1;
    }

    if (p >= auth_end)
        goto fail;

    if (*p == '[') {
        const char* rb = (const char*)memchr(p + 1, ']', (size_t)(auth_end - (p + 1)));
        if (!rb || rb == p + 1)
            goto fail;
        host_start = p + 1;
        host_end = rb;
        p = rb + 1;
        if (p < auth_end) {
            if (*p != ':')
                goto fail;
            p++;
            uint64_t pv = 0;
            if (p == auth_end || !parse_sid_u64(p, (size_t)(auth_end - p), &pv) || pv < 1u || pv > 65535u)
                goto fail;
            *out_port = (uint16_t)pv;
            *out_has_port = 1;
        }
    } else {
        const char* colon = (const char*)memchr(p, ':', (size_t)(auth_end - p));
        host_start = p;
        if (colon) {
            host_end = colon;
            const char* ps = colon + 1;
            uint64_t pv = 0;
            if (ps == auth_end || !parse_sid_u64(ps, (size_t)(auth_end - ps), &pv) || pv < 1u || pv > 65535u)
                goto fail;
            *out_port = (uint16_t)pv;
            *out_has_port = 1;
        } else {
            host_end = auth_end;
        }
    }

    host_len = (size_t)(host_end - host_start);
    if (host_len == 0)
        goto fail;
    *out_host = (char*)malloc(host_len + 1u);
    if (!*out_host)
        goto fail;
    memcpy(*out_host, host_start, host_len);
    (*out_host)[host_len] = '\0';
    return 0;
fail:
    free(*out_host);
    *out_host = NULL;
    free(*out_user);
    *out_user = NULL;
    nats_free_secret(*out_pass);
    *out_pass = NULL;
    nats_free_secret(*out_token);
    *out_token = NULL;
    return -1;
}

static int nats_opt_str(JSContext* ctx, JSValueConst o, const char* k, char** out)
{
    JSValue v = JS_GetPropertyStr(ctx, o, k);
    const char* s;
    size_t n = 0;
    *out = NULL;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsString(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "NATS: %s must be a string", k);
        return -1;
    }
    s = JS_ToCStringLen(ctx, &n, v);
    JS_FreeValue(ctx, v);
    if (!s)
        return -1;
    if (memchr(s, 0, n)) {
        JS_FreeCString(ctx, s);
        JS_ThrowTypeError(ctx, "NATS: %s contains a NUL byte", k);
        return -1;
    }
    *out = (char*)malloc(n + 1u);
    if (!*out) {
        JS_FreeCString(ctx, s);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    if (n > 0)
        memcpy(*out, s, n);
    (*out)[n] = '\0';
    JS_FreeCString(ctx, s);
    return 0;
}

static int nats_opt_bool(JSContext* ctx, JSValueConst o, const char* k, int* out, int* seen)
{
    JSValue v = JS_GetPropertyStr(ctx, o, k);
    if (seen)
        *seen = 0;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsBool(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "NATS: %s must be a boolean", k);
        return -1;
    }
    *out = JS_ToBool(ctx, v);
    if (seen)
        *seen = 1;
    return 0;
}

static int nats_opt_int(JSContext* ctx, JSValueConst o, const char* k, int* out, int* seen)
{
    JSValue v = JS_GetPropertyStr(ctx, o, k);
    double d = 0;
    if (seen)
        *seen = 0;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsNumber(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "NATS: %s must be a number", k);
        return -1;
    }
    if (JS_ToFloat64(ctx, &d, v) < 0) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    JS_FreeValue(ctx, v);
    if (!isfinite(d) || d < (double)INT_MIN || d > (double)INT_MAX || trunc(d) != d) {
        JS_ThrowRangeError(ctx, "NATS: %s must be a 32-bit integer", k);
        return -1;
    }
    *out = (int)d;
    if (seen)
        *seen = 1;
    return 0;
}

static JSValue dyn_nats_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    dyn_nats_t* g;
    JSValueConst opt = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValueConst url_arg = JS_UNDEFINED;
    char* url_str = NULL;
    int port_seen = 0, tls_seen = 0, ct_seen = 0, mp_seen = 0;
    int pi = 0, ct = 0, mp = 0;

    if (argc > 0 && JS_IsString(argv[0])) {
        url_arg = argv[0];
        opt = argc > 1 ? argv[1] : JS_UNDEFINED;
        if (!JS_IsUndefined(opt) && !JS_IsObject(opt))
            return JS_ThrowTypeError(ctx, "NATS: expects an options object after url");
    } else if (argc > 0 && !JS_IsUndefined(opt) && !JS_IsObject(opt)) {
        return JS_ThrowTypeError(ctx, "NATS: expects an options object or url");
    }

    g = (dyn_nats_t*)calloc(1, sizeof(*g));
    if (!g)
        return JS_ThrowOutOfMemory(ctx);
    g->ctx = ctx;
    g->rt = JS_GetRuntime(ctx);
    g->fd = -1;
    g->state = NATS_ST_INIT;
    g->port = NATSK_DEFAULT_PORT;
    g->opt_headers = 1;
    g->opt_no_responders = 1;
    g->opt_echo = 1;
    g->connect_timeout_ms = NATS_DEFAULT_CONNECT_MS;
    g->max_payload = NATS_DEFAULT_MAX_PAYLOAD;
    if (dyn_os_entropy(&g->inbox_rng, sizeof(g->inbox_rng)) < 0 || g->inbox_rng == 0) {
        uint64_t t = dyn_timer_now_ms();
        g->inbox_rng = dyn_splitmix64(&t);
    }
    g->self = JS_UNDEFINED;
    g->h_error = JS_UNDEFINED;
    g->h_close = JS_UNDEFINED;
    g->connect_resolve = JS_UNDEFINED;
    g->connect_reject = JS_UNDEFINED;
    g->server_info = JS_UNDEFINED;
    natsk_buf_init(&g->obuf);

    if (!JS_IsUndefined(url_arg)) {
        size_t ulen = 0;
        const char* s = JS_ToCStringLen(ctx, &ulen, url_arg);
        if (!s) {
            dyn_nats_dispose(g);
            return JS_EXCEPTION;
        }
        if (memchr(s, 0, ulen)) {
            JS_FreeCString(ctx, s);
            dyn_nats_dispose(g);
            return JS_ThrowTypeError(ctx, "NATS: url contains a NUL byte");
        }
        url_str = (char*)malloc(ulen + 1u);
        if (!url_str) {
            JS_FreeCString(ctx, s);
            dyn_nats_dispose(g);
            return JS_ThrowOutOfMemory(ctx);
        }
        memcpy(url_str, s, ulen + 1u);
        JS_FreeCString(ctx, s);
    }

    if (JS_IsObject(opt)) {
        char* opt_url = NULL;
        if (dyn_opts_strict(ctx, opt, nats_ctor_keys, (int)countof(nats_ctor_keys))) {
            nats_free_secret(url_str);
            dyn_nats_dispose(g);
            return JS_EXCEPTION;
        }
        if (nats_opt_str(ctx, opt, "url", &opt_url) < 0) {
            nats_free_secret(url_str);
            dyn_nats_dispose(g);
            return JS_EXCEPTION;
        }
        if (opt_url && url_str) {
            nats_free_secret(opt_url);
            nats_free_secret(url_str);
            dyn_nats_dispose(g);
            return JS_ThrowTypeError(ctx, "NATS: url given twice");
        }
        if (opt_url)
            url_str = opt_url;

        if (nats_opt_str(ctx, opt, "host", &g->host) < 0
            || nats_opt_str(ctx, opt, "name", &g->name) < 0
            || nats_opt_str(ctx, opt, "token", &g->token) < 0
            || nats_opt_str(ctx, opt, "user", &g->user) < 0
            || nats_opt_str(ctx, opt, "pass", &g->pass) < 0) {
            nats_free_secret(url_str);
            dyn_nats_dispose(g);
            return JS_EXCEPTION;
        }
#ifdef CONFIG_TLS
        if (nats_opt_str(ctx, opt, "ca", &g->tls_ca) < 0
            || nats_opt_str(ctx, opt, "cert", &g->tls_cert) < 0
            || nats_opt_str(ctx, opt, "key", &g->tls_key) < 0) {
            nats_free_secret(url_str);
            dyn_nats_dispose(g);
            return JS_EXCEPTION;
        }
#else
        {
            char *ca = NULL, *cert = NULL, *key = NULL;
            if (nats_opt_str(ctx, opt, "ca", &ca) < 0
                || nats_opt_str(ctx, opt, "cert", &cert) < 0
                || nats_opt_str(ctx, opt, "key", &key) < 0) {
                free(ca);
                free(cert);
                free(key);
                nats_free_secret(url_str);
                dyn_nats_dispose(g);
                return JS_EXCEPTION;
            }
            if (ca || cert || key) {
                free(ca);
                free(cert);
                free(key);
                nats_free_secret(url_str);
                dyn_nats_dispose(g);
                return dyn_tls_missing(ctx, "NATS", "tls");
            }
        }
#endif
        if (nats_opt_bool(ctx, opt, "tls", &g->use_tls, &tls_seen) < 0
            || nats_opt_bool(ctx, opt, "insecure", &g->insecure, NULL) < 0
            || nats_opt_bool(ctx, opt, "headers", &g->opt_headers, NULL) < 0
            || nats_opt_bool(ctx, opt, "noResponders", &g->opt_no_responders, NULL) < 0
            || nats_opt_bool(ctx, opt, "echo", &g->opt_echo, NULL) < 0
            || nats_opt_int(ctx, opt, "port", &pi, &port_seen) < 0
            || nats_opt_int(ctx, opt, "connectTimeoutMs", &ct, &ct_seen) < 0
            || nats_opt_int(ctx, opt, "maxPayload", &mp, &mp_seen) < 0) {
            nats_free_secret(url_str);
            dyn_nats_dispose(g);
            return JS_EXCEPTION;
        }
    }

    if (url_str) {
        int u_tls = 0, u_has_port = 0;
        uint16_t u_port = NATSK_DEFAULT_PORT;
        char *u_host = NULL, *u_user = NULL, *u_pass = NULL, *u_tok = NULL;
        int rc = nats_parse_url(url_str, &u_tls, &u_host, &u_port, &u_has_port, &u_user, &u_pass, &u_tok);
        nats_free_secret(url_str);
        if (rc < 0) {
            dyn_nats_dispose(g);
            return JS_ThrowTypeError(ctx, "NATS: invalid URL");
        }
        if (!g->host && u_host) {
            g->host = u_host;
            u_host = NULL;
        }
        if (!port_seen && u_has_port)
            g->port = u_port;
        if (!tls_seen && u_tls)
            g->use_tls = 1;
        if (!g->user && u_user) {
            g->user = u_user;
            u_user = NULL;
        }
        if (!g->pass && u_pass) {
            g->pass = u_pass;
            u_pass = NULL;
        }
        if (!g->token && u_tok) {
            g->token = u_tok;
            u_tok = NULL;
        }
        free(u_host);
        free(u_user);
        nats_free_secret(u_pass);
        nats_free_secret(u_tok);
    }

    if (port_seen) {
        if (pi < 1 || pi > 65535) {
            dyn_nats_dispose(g);
            return JS_ThrowRangeError(ctx, "NATS: port must be 1..65535");
        }
        g->port = (uint16_t)pi;
    }
    if (ct_seen) {
        if (ct < 0) {
            dyn_nats_dispose(g);
            return JS_ThrowRangeError(ctx, "NATS: connectTimeoutMs must be >= 0");
        }
        g->connect_timeout_ms = (uint64_t)ct;
    }
    if (mp_seen) {
        if (mp < (int)NATS_MIN_MAX_PAYLOAD || (size_t)mp > NATS_MAX_MAX_PAYLOAD) {
            dyn_nats_dispose(g);
            return JS_ThrowRangeError(ctx, "NATS: maxPayload must be 1024..67108864");
        }
        g->max_payload = (size_t)mp;
    }

#ifndef CONFIG_TLS
    if (g->use_tls) {
        dyn_nats_dispose(g);
        return dyn_tls_missing(ctx, "NATS", "tls");
    }
#endif

    return dyn_res_wrap(ctx, new_target, dyn_nats_class_id, g, dyn_nats_dispose);
}

/* Pure helper exports */

static JSValue nats_fn_subject_match(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char *pat, *subj;
    size_t plen = 0, slen = 0;
    int m;
    (void)this_val;

    if (argc < 2 || !JS_IsString(argv[0]) || !JS_IsString(argv[1]))
        return JS_ThrowTypeError(ctx, "NATS: subjectMatch(pattern, subject) requires two strings");
    pat = JS_ToCStringLen(ctx, &plen, argv[0]);
    if (!pat)
        return JS_EXCEPTION;
    subj = JS_ToCStringLen(ctx, &slen, argv[1]);
    if (!subj) {
        JS_FreeCString(ctx, pat);
        return JS_EXCEPTION;
    }
    m = natsk_subject_match(pat, plen, subj, slen);
    JS_FreeCString(ctx, subj);
    JS_FreeCString(ctx, pat);
    return JS_NewBool(ctx, m != 0);
}

static JSValue nats_fn_is_valid_subject(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* s;
    size_t len = 0;
    int ok;
    (void)this_val;

    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "NATS: isValidSubject(subject) requires a string");
    s = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!s)
        return JS_EXCEPTION;
    ok = natsk_subject_valid(s, len);
    JS_FreeCString(ctx, s);
    return JS_NewBool(ctx, ok != 0);
}

static JSValue nats_fn_is_valid_pattern(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* s;
    size_t len = 0;
    int ok;
    (void)this_val;

    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "NATS: isValidPattern(pattern) requires a string");
    s = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!s)
        return JS_EXCEPTION;
    ok = natsk_pattern_valid(s, len);
    JS_FreeCString(ctx, s);
    return JS_NewBool(ctx, ok != 0);
}

static const JSClassDef dyn_nats_class = {
    "NATSClient",
    .finalizer = dyn_nats_finalizer,
    .gc_mark = dyn_nats_gc_mark,
};

static const JSCFunctionListEntry dyn_nats_proto[] = {
    JS_CFUNC_DEF("connect", 0, dyn_nats_connect),
    JS_CFUNC_DEF("publish", 1, dyn_nats_publish),
    JS_CFUNC_DEF("subscribe", 1, dyn_nats_subscribe),
    JS_CFUNC_DEF("request", 1, dyn_nats_request),
    JS_CFUNC_DEF("flush", 0, dyn_nats_flush),
    JS_CFUNC_DEF("drain", 0, dyn_nats_drain),
    JS_CFUNC_DEF("on", 2, dyn_nats_on),
    JS_CFUNC_DEF("off", 1, dyn_nats_off),
    JS_CGETSET_DEF("connected", dyn_nats_get_connected, NULL),
};

static int dyn_nats_register(JSContext* ctx, JSModuleDef* m)
{
    if (dyn_register_class(ctx, m, &dyn_nats_class_id, &dyn_nats_class,
            dyn_nats_proto, countof(dyn_nats_proto),
            dyn_nats_ctor, "NATSClient")
        < 0)
        return -1;
    if (nats_register_error(ctx, m) < 0)
        return -1;
    if (dyn_class_ensure(ctx, &dyn_nats_sub_class_id, &dyn_nats_sub_class) < 0)
        return -1;
    {
        JSValue sp = JS_NewObject(ctx);
        if (JS_IsException(sp))
            return -1;
        if (JS_SetPropertyFunctionList(ctx, sp, dyn_nats_sub_proto, countof(dyn_nats_sub_proto)) < 0) {
            JS_FreeValue(ctx, sp);
            return -1;
        }
        JS_SetClassProto(ctx, dyn_nats_sub_class_id, sp);
    }
    {
        JSValue fn = JS_NewCFunction(ctx, nats_fn_subject_match, "subjectMatch", 2);
        if (JS_IsException(fn) || JS_SetModuleExport(ctx, m, "subjectMatch", fn) < 0)
            return -1;
        fn = JS_NewCFunction(ctx, nats_fn_is_valid_subject, "isValidSubject", 1);
        if (JS_IsException(fn) || JS_SetModuleExport(ctx, m, "isValidSubject", fn) < 0)
            return -1;
        fn = JS_NewCFunction(ctx, nats_fn_is_valid_pattern, "isValidPattern", 1);
        if (JS_IsException(fn) || JS_SetModuleExport(ctx, m, "isValidPattern", fn) < 0)
            return -1;
    }
    return 0;
}

int js_nat_init_nats(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:nats", dyn_nats_register);
    if (!m)
        return -1;
    JS_AddModuleExport(ctx, m, "NATSClient");
    JS_AddModuleExport(ctx, m, "NATSError");
    JS_AddModuleExport(ctx, m, "subjectMatch");
    JS_AddModuleExport(ctx, m, "isValidSubject");
    JS_AddModuleExport(ctx, m, "isValidPattern");
    return 0;
}

#endif
