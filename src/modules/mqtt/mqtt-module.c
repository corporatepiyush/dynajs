#include "dyna-nat.h"
#include "dyna-class.h"
#include "dyna-aio.h"
#include "core/dyn-errstr.h"
#include "core/dyn-harden.h"
#include "core/dyn-timer.h"
#include "core/mqttk/mqttk.h"

#ifdef CONFIG_TLS
#include "dyna-tls.h"
#endif

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MQTT)

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

#define MQTT_ST_IDLE 0
#define MQTT_ST_TCP_CONNECT 1
#define MQTT_ST_TLS_HANDSHAKE 2
#define MQTT_ST_WAIT_CONNACK 3
#define MQTT_ST_CONNECTED 4
#define MQTT_ST_DEAD 5

#define MQTT_OP_PUB_QOS1 1
#define MQTT_OP_PUB_QOS2_REC 2
#define MQTT_OP_PUB_QOS2_COMP 3
#define MQTT_OP_SUB 4
#define MQTT_OP_UNSUB 5

#define MQTT_EV_MESSAGE 0
#define MQTT_EV_ERROR 1
#define MQTT_EV_CLOSE 2
#define MQTT_EV_COUNT 3

#define MQTT_DEFAULT_KEEPALIVE 60u
#define MQTT_DEFAULT_CONNECT_MS 10000u
#define MQTT_DEFAULT_MAX_PKT (16u * 1024u * 1024u)
#define MQTT_MAX_INFLIGHT 1024u
#define MQTT_MAX_RX_QOS2 1024u
#define MQTT_MAX_PINGS 256u
#define MQTT_OUT_HIGH_WATER (4u * 1024u * 1024u)
#define MQTT_FLUSH_IMMED_BYTES 65536u
#define MQTT_MAX_FLUSH 256

typedef struct {
    uint16_t packet_id;
    uint8_t kind;
    JSValue resolve;
    JSValue reject;
} dyn_mqtt_inflight_t;

typedef struct {
    JSValue resolve;
    JSValue reject;
} dyn_mqtt_ping_t;

// Client state: owned by DynResource (dyn_mqtt_dispose); teardown deferred while cb_depth > 0
typedef struct {
    JSContext* ctx;
    JSRuntime* rt;
    dyn_aio_t* aio;
    int fd;
    int state;
    int hooked;
    int released;
    int closing;
    int cb_depth;
    int in_parse;

    char* host;
    uint16_t port;
    uint8_t protocol_version;
    uint8_t clean;
    uint16_t keep_alive;
    uint32_t max_pkt_bytes;
    uint32_t server_max_pkt;
    uint64_t connect_timeout_ms;
    uint64_t connect_deadline_ms;

    char* client_id;
    size_t client_id_len;
    char* username;
    size_t username_len;
    uint8_t* password;
    size_t password_len;

    char* will_topic;
    size_t will_topic_len;
    uint8_t* will_payload;
    size_t will_payload_len;
    uint8_t will_qos;
    uint8_t will_retain;

    int use_tls;
    int insecure;
#ifdef CONFIG_TLS
    char* tls_ca;
    char* tls_cert;
    char* tls_key;
    dyn_tls_ctx_t* tls_ctx;
    dyn_tls_conn_t* tls_conn;
#endif

    uint8_t* rbuf;
    size_t rcap;
    size_t rlen;
    size_t rpos;
    mqttk_buf_t obuf;
    int obuf_sensitive;
    int flush_queued;

    uint16_t next_pkt_id;
    uint64_t last_tx_ms;
    uint64_t ping_deadline_ms;
    int auto_ping_sent;

    JSValue connect_resolve;
    JSValue connect_reject;
    int connect_pending;

    dyn_mqtt_inflight_t* inflight;
    size_t n_inflight;
    size_t cap_inflight;

    uint16_t* rx_qos2;
    size_t n_rx_qos2;
    size_t cap_rx_qos2;

    dyn_mqtt_ping_t* pings;
    size_t n_pings;
    size_t cap_pings;

    JSValue* listeners[MQTT_EV_COUNT];
    size_t n_listeners[MQTT_EV_COUNT];
    size_t cap_listeners[MQTT_EV_COUNT];

    JSValue self;
    int self_held;
} dyn_mqtt_t;

static JSClassID dyn_mqtt_class_id;
static JSClassID mqtt_err_holder_id;
static _Thread_local int mqtt_in_final;

static const char* const mqtt_ctor_keys[] = {
    "url",
    "host",
    "port",
    "tls",
    "ca",
    "cert",
    "key",
    "insecure",
    "clientId",
    "username",
    "password",
    "protocolVersion",
    "clean",
    "keepAlive",
    "will",
    "connectTimeoutMs",
    "maxPacketBytes",
};

static const char* const mqtt_will_keys[] = {
    "topic",
    "payload",
    "qos",
    "retain",
};

static const char* const mqtt_pub_keys[] = {
    "qos",
    "retain",
    "dup",
    "responseTopic",
    "contentType",
    "messageExpiry",
};

static const char* const mqtt_sub_keys[] = {
    "qos",
};

static void dyn_mqtt_teardown(dyn_mqtt_t* g);
static void mqtt_client_sweep(JSContext* ctx, JSRuntime* rt, void* opaque);
static void mqtt_fail(dyn_mqtt_t* g, const char* msg, const char* code, uint8_t reason_code);
static void mqtt_on_connect(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud);
static void mqtt_on_recv(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud);
static void mqtt_flush_drop(dyn_mqtt_t* g);
static _Thread_local dyn_mqtt_t* mqtt_flush_pending[MQTT_MAX_FLUSH];
static _Thread_local int mqtt_n_flush;
static void mqtt_tick(void* udata);

static void mqtt_wipe(void* p, size_t n)
{
    volatile unsigned char* v = (volatile unsigned char*)p;
    while (n--)
        *v++ = 0;
}

static void mqtt_free_secret_str(char* s)
{
    if (!s)
        return;
    mqtt_wipe(s, strlen(s));
    free(s);
}

static void mqtt_free_secret_buf(uint8_t* p, size_t n)
{
    if (!p)
        return;
    if (n > 0)
        mqtt_wipe(p, n);
    free(p);
}

static int mqtt_gone(const dyn_mqtt_t* g)
{
    return g->closing || g->state == MQTT_ST_DEAD;
}

static void mqtt_cb_exit(dyn_mqtt_t* g)
{
    if (g->cb_depth > 0)
        g->cb_depth--;
    if (g->cb_depth == 0 && g->closing)
        dyn_mqtt_teardown(g);
}

static JSValue mqtt_release_job(JSContext* ctx, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)argc;
    (void)argv;
    return JS_UNDEFINED;
}

static int mqtt_should_hold(const dyn_mqtt_t* g)
{
    if (g->state == MQTT_ST_DEAD || g->state == MQTT_ST_IDLE)
        return 0;
    if (g->state == MQTT_ST_TCP_CONNECT || g->state == MQTT_ST_TLS_HANDSHAKE || g->state == MQTT_ST_WAIT_CONNACK)
        return 1;
    if (g->connect_pending || g->n_inflight > 0 || g->n_pings > 0)
        return 1;
    if (g->state == MQTT_ST_CONNECTED && g->n_listeners[MQTT_EV_MESSAGE] > 0)
        return 1;
    return 0;
}

static void mqtt_hold(JSContext* ctx, JSValueConst obj, dyn_mqtt_t* g)
{
    if (g->self_held)
        return;
    g->self = JS_DupValue(ctx, obj);
    g->self_held = 1;
    JS_AddShutdownSweep(g->rt, mqtt_client_sweep, g);
}

static void mqtt_release_if_idle(dyn_mqtt_t* g)
{
    JSValue s;
    if (!g->self_held || mqtt_should_hold(g))
        return;
    s = g->self;
    g->self = JS_UNDEFINED;
    g->self_held = 0;
    JS_RemoveShutdownSweep(g->rt, mqtt_client_sweep, g);
    if (JS_EnqueueJob(g->ctx, mqtt_release_job, 1, (JSValueConst*)&s) < 0) {
        g->self = s;
        g->self_held = 1;
        JS_AddShutdownSweep(g->rt, mqtt_client_sweep, g);
        return;
    }
    JS_FreeValue(g->ctx, s);
}

static JSValue mqtt_make_error(JSContext* ctx, const char* msg, const char* code, uint8_t reason_code)
{
    JSValue err = JS_NewError(ctx);
    JSValue holder, s;
    if (JS_IsException(err))
        return JS_EXCEPTION;
    holder = JS_GetClassProto(ctx, mqtt_err_holder_id);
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
        || JS_DefinePropertyValueStr(ctx, err, "message", s, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0)
        goto fail;
    s = JS_NewString(ctx, (code && code[0]) ? code : "MQTT_ERROR");
    if (JS_IsException(s)
        || JS_DefinePropertyValueStr(ctx, err, "code", s, JS_PROP_C_W_E) < 0)
        goto fail;
    if (JS_DefinePropertyValueStr(ctx, err, "reasonCode", JS_NewUint32(ctx, reason_code), JS_PROP_C_W_E) < 0)
        goto fail;
    return err;
fail:
    JS_FreeValue(ctx, err);
    return JS_EXCEPTION;
}

static JSValue mqtt_error_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    const char* msg = "";
    const char* code = "MQTT_ERROR";
    int32_t rc = 0;
    int free_msg = 0;
    int free_code = 0;
    JSValue err;
    (void)new_target;

    if (argc > 0 && !JS_IsUndefined(argv[0])) {
        msg = JS_ToCString(ctx, argv[0]);
        if (!msg)
            return JS_EXCEPTION;
        free_msg = 1;
    }
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        code = JS_ToCString(ctx, argv[1]);
        if (!code) {
            if (free_msg)
                JS_FreeCString(ctx, msg);
            return JS_EXCEPTION;
        }
        free_code = 1;
    }
    if (argc > 2 && !JS_IsUndefined(argv[2])) {
        if (JS_ToInt32(ctx, &rc, argv[2]) < 0) {
            if (free_msg)
                JS_FreeCString(ctx, msg);
            if (free_code)
                JS_FreeCString(ctx, code);
            return JS_EXCEPTION;
        }
    }
    err = mqtt_make_error(ctx, msg, code, (uint8_t)((rc >= 0 && rc <= 255) ? rc : 0));
    if (free_msg)
        JS_FreeCString(ctx, msg);
    if (free_code)
        JS_FreeCString(ctx, code);
    return err;
}

static const JSClassDef mqtt_err_holder_class = {
    "MQTTErrorHolder",
};

static int mqtt_register_error(JSContext* ctx, JSModuleDef* m)
{
    JSValue base, errproto, proto, ctor, holder;

    if (dyn_class_ensure(ctx, &mqtt_err_holder_id, &mqtt_err_holder_class) < 0)
        return -1;
    holder = JS_GetClassProto(ctx, mqtt_err_holder_id);
    if (JS_IsObject(holder)) {
        ctor = JS_GetPropertyStr(ctx, holder, "ctor");
        JS_FreeValue(ctx, holder);
        if (JS_IsException(ctor))
            return -1;
        return JS_SetModuleExport(ctx, m, "MQTTError", ctor);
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
        JSValue name_v = JS_NewString(ctx, "MQTTError");
        if (JS_IsException(name_v)
            || JS_DefinePropertyValueStr(ctx, proto, "name", name_v,
                JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE)
                < 0) {
            JS_FreeValue(ctx, proto);
            return -1;
        }
    }
    ctor = JS_NewCFunction2(ctx, mqtt_error_ctor, "MQTTError", 3, JS_CFUNC_constructor_or_func, 0);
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
    JS_SetClassProto(ctx, mqtt_err_holder_id, holder);
    return JS_SetModuleExport(ctx, m, "MQTTError", ctor);
}

static void mqtt_call_fn1(JSContext* ctx, JSValueConst fn, JSValueConst arg)
{
    JSValue res;
    if (!JS_IsFunction(ctx, fn))
        return;
    res = JS_Call(ctx, fn, JS_UNDEFINED, 1, &arg);
    if (JS_IsException(res))
        dyn_exc_drop(ctx);
    JS_FreeValue(ctx, res);
}

static void mqtt_emit(dyn_mqtt_t* g, int ev, JSValueConst arg)
{
    JSValue stack[8];
    size_t n;
    JSValue* snap;
    JSValue* src;
    size_t i;

    if (mqtt_in_final || ev < 0 || ev >= MQTT_EV_COUNT)
        return;
    n = g->n_listeners[ev];
    if (n == 0 || n > SIZE_MAX / sizeof(*snap))
        return;
    snap = n <= countof(stack) ? stack : (JSValue*)malloc(n * sizeof(*snap));
    if (!snap)
        return;
    src = g->listeners[ev];
    for (i = 0; i < n; i++)
        snap[i] = JS_DupValue(g->ctx, src[i]);

    g->cb_depth++;
    for (i = 0; i < n; i++) {
        if (!mqtt_gone(g) || ev == MQTT_EV_CLOSE || ev == MQTT_EV_ERROR)
            mqtt_call_fn1(g->ctx, snap[i], arg);
        JS_FreeValue(g->ctx, snap[i]);
    }
    if (snap != stack)
        free(snap);
    mqtt_cb_exit(g);
}

static void mqtt_reject_all(dyn_mqtt_t* g, const char* msg, const char* code, uint8_t reason_code)
{
    if (g->connect_pending) {
        JSValue rsv = g->connect_resolve;
        JSValue rej = g->connect_reject;
        g->connect_resolve = JS_UNDEFINED;
        g->connect_reject = JS_UNDEFINED;
        g->connect_pending = 0;
        if (mqtt_in_final) {
            JS_FreeValueRT(g->rt, rsv);
            JS_FreeValueRT(g->rt, rej);
        } else {
            JSValue err = mqtt_make_error(g->ctx, msg, code, reason_code);
            if (JS_IsException(err)) {
                dyn_exc_drop(g->ctx);
                err = JS_UNDEFINED;
            }
            mqtt_call_fn1(g->ctx, rej, err);
            JS_FreeValue(g->ctx, err);
            JS_FreeValue(g->ctx, rsv);
            JS_FreeValue(g->ctx, rej);
        }
    }

    if (g->n_inflight > 0) {
        dyn_mqtt_inflight_t* items = g->inflight;
        size_t n = g->n_inflight;
        size_t i;
        g->inflight = NULL;
        g->n_inflight = 0;
        g->cap_inflight = 0;
        if (mqtt_in_final) {
            for (i = 0; i < n; i++) {
                dyn_mqtt_inflight_t* it = &items[i];
                JS_FreeValueRT(g->rt, it->resolve);
                JS_FreeValueRT(g->rt, it->reject);
            }
        } else {
            for (i = 0; i < n; i++) {
                dyn_mqtt_inflight_t* it = &items[i];
                JSValue err = mqtt_make_error(g->ctx, msg, code, reason_code);
                if (JS_IsException(err)) {
                    dyn_exc_drop(g->ctx);
                    err = JS_UNDEFINED;
                }
                mqtt_call_fn1(g->ctx, it->reject, err);
                JS_FreeValue(g->ctx, err);
                JS_FreeValue(g->ctx, it->resolve);
                JS_FreeValue(g->ctx, it->reject);
            }
        }
        free(items);
    }

    if (g->n_pings > 0) {
        dyn_mqtt_ping_t* items = g->pings;
        size_t n = g->n_pings;
        size_t i;
        g->pings = NULL;
        g->n_pings = 0;
        g->cap_pings = 0;
        if (mqtt_in_final) {
            for (i = 0; i < n; i++) {
                dyn_mqtt_ping_t* it = &items[i];
                JS_FreeValueRT(g->rt, it->resolve);
                JS_FreeValueRT(g->rt, it->reject);
            }
        } else {
            for (i = 0; i < n; i++) {
                dyn_mqtt_ping_t* it = &items[i];
                JSValue err = mqtt_make_error(g->ctx, msg, code, reason_code);
                if (JS_IsException(err)) {
                    dyn_exc_drop(g->ctx);
                    err = JS_UNDEFINED;
                }
                mqtt_call_fn1(g->ctx, it->reject, err);
                JS_FreeValue(g->ctx, err);
                JS_FreeValue(g->ctx, it->resolve);
                JS_FreeValue(g->ctx, it->reject);
            }
        }
        free(items);
    }
}

static void mqtt_close_transport(dyn_mqtt_t* g)
{
    mqtt_flush_drop(g);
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
    g->connect_deadline_ms = 0;
    g->ping_deadline_ms = 0;
    g->auto_ping_sent = 0;
}

static void mqtt_fail(dyn_mqtt_t* g, const char* msg, const char* code, uint8_t reason_code)
{
    if (g->state == MQTT_ST_DEAD)
        return;
    g->cb_depth++;
    g->state = MQTT_ST_DEAD;
    mqtt_close_transport(g);
    mqtt_reject_all(g, msg, code, reason_code);
    if (!mqtt_in_final) {
        if (g->n_listeners[MQTT_EV_ERROR] > 0) {
            JSValue err = mqtt_make_error(g->ctx, msg, code, reason_code);
            if (JS_IsException(err)) {
                dyn_exc_drop(g->ctx);
            } else {
                mqtt_emit(g, MQTT_EV_ERROR, err);
                JS_FreeValue(g->ctx, err);
            }
        }
        mqtt_emit(g, MQTT_EV_CLOSE, JS_UNDEFINED);
    }
    if (!g->closing)
        mqtt_release_if_idle(g);
    mqtt_cb_exit(g);
}

static void mqtt_client_sweep(JSContext* ctx, JSRuntime* rt, void* opaque)
{
    dyn_mqtt_t* g = (dyn_mqtt_t*)opaque;
    JSValue s;
    (void)ctx;
    if (!g)
        return;
    mqtt_in_final++;
    mqtt_reject_all(g, "MQTT: client closed", "CLOSED", 0);
    mqtt_in_final--;
    if (!g->self_held)
        return;
    s = g->self;
    g->self = JS_UNDEFINED;
    g->self_held = 0;
    JS_FreeValueRT(rt, s);
}

static void mqtt_flush_drop(dyn_mqtt_t* g)
{
    int i;
    g->flush_queued = 0;
    for (i = 0; i < mqtt_n_flush; i++) {
        if (mqtt_flush_pending[i] == g) {
            mqtt_flush_pending[i] = mqtt_flush_pending[mqtt_n_flush - 1];
            mqtt_n_flush--;
            return;
        }
    }
}

static int mqtt_out_over_cap(dyn_mqtt_t* g)
{
    size_t queued;
    size_t cap;
    if (g->fd < 0 || !g->aio)
        return 0;
    cap = g->max_pkt_bytes > MQTT_OUT_HIGH_WATER ? (size_t)g->max_pkt_bytes : MQTT_OUT_HIGH_WATER;
    queued = dyn_aio_queued(g->aio, g->fd);
    return g->obuf.len > cap
        || queued > cap - g->obuf.len;
}

static int mqtt_flush(dyn_mqtt_t* g)
{
    int rc;
    if (g->flush_queued)
        mqtt_flush_drop(g);
    if (g->obuf.len == 0 || g->fd < 0 || !g->aio || g->state == MQTT_ST_DEAD)
        return 0;
    if (mqtt_out_over_cap(g))
        return -1;
    rc = dyn_aio_send(g->aio, g->fd, g->obuf.p, g->obuf.len, 0, NULL, NULL);
    if (g->obuf_sensitive && g->obuf.p && g->obuf.cap > 0) {
        mqtt_wipe(g->obuf.p, g->obuf.cap);
        g->obuf_sensitive = 0;
    }
    mqttk_buf_reset(&g->obuf);
    if (rc < 0)
        return -1;
    g->last_tx_ms = dyn_timer_now_ms();
    return 0;
}

static JSValue mqtt_flush_job(JSContext* ctx, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)argc;
    (void)argv;
    while (mqtt_n_flush > 0) {
        dyn_mqtt_t* g = mqtt_flush_pending[0];
        g->cb_depth++;
        mqtt_flush_drop(g);
        if (g->state == MQTT_ST_CONNECTED && mqtt_flush(g) < 0)
            mqtt_fail(g, "MQTT: write failed", "CONNECTION", 0);
        mqtt_cb_exit(g);
    }
    return JS_UNDEFINED;
}

static int mqtt_flush_soon(dyn_mqtt_t* g)
{
    if (g->obuf.len == 0 || g->fd < 0 || !g->aio || g->state != MQTT_ST_CONNECTED)
        return 0;
    if (g->obuf.len >= MQTT_FLUSH_IMMED_BYTES)
        return mqtt_flush(g);
    if (g->flush_queued)
        return 0;
    if (mqtt_n_flush >= MQTT_MAX_FLUSH)
        return mqtt_flush(g);
    if (JS_EnqueueJob(g->ctx, mqtt_flush_job, 0, NULL) < 0) {
        if (!JS_HasUncatchableException(g->ctx))
            dyn_exc_drop(g->ctx);
        return mqtt_flush(g);
    }
    g->flush_queued = 1;
    mqtt_flush_pending[mqtt_n_flush++] = g;
    return 0;
}

static int mqtt_rbuf_reserve(dyn_mqtt_t* g, size_t need)
{
    size_t ncap;
    uint8_t* np;
    if (need <= g->rcap)
        return 0;
    ncap = g->rcap ? g->rcap : 4096u;
    while (ncap < need) {
        if (ncap > SIZE_MAX / 2u) {
            ncap = need;
            break;
        }
        ncap *= 2u;
    }
    np = (uint8_t*)realloc(g->rbuf, ncap);
    if (!np)
        return -1;
    g->rbuf = np;
    g->rcap = ncap;
    return 0;
}

static int mqtt_inflight_find(const dyn_mqtt_t* g, uint16_t pid)
{
    const dyn_mqtt_inflight_t* arr = g->inflight;
    size_t n = g->n_inflight;
    size_t i;
    for (i = 0; i < n; i++) {
        if (arr[i].packet_id == pid)
            return (int)i;
    }
    return -1;
}

static uint16_t mqtt_alloc_pkt_id(dyn_mqtt_t* g)
{
    uint32_t tries;
    for (tries = 0; tries < 65535u; tries++) {
        uint16_t id = g->next_pkt_id;
        g->next_pkt_id = (id == 65535u) ? 1u : (uint16_t)(id + 1u);
        if (id == 0u)
            id = 1u;
        if (mqtt_inflight_find(g, id) < 0)
            return id;
    }
    return 0u;
}

static int mqtt_inflight_add(dyn_mqtt_t* g, uint16_t pid, uint8_t kind, JSValue resolve, JSValue reject)
{
    if (g->n_inflight >= MQTT_MAX_INFLIGHT)
        return -1;
    if (g->n_inflight == g->cap_inflight) {
        size_t ncap = g->cap_inflight ? g->cap_inflight * 2u : 16u;
        dyn_mqtt_inflight_t* np;
        if (ncap > MQTT_MAX_INFLIGHT)
            ncap = MQTT_MAX_INFLIGHT;
        np = (dyn_mqtt_inflight_t*)realloc(g->inflight, ncap * sizeof(*np));
        if (!np)
            return -1;
        g->inflight = np;
        g->cap_inflight = ncap;
    }
    g->inflight[g->n_inflight].packet_id = pid;
    g->inflight[g->n_inflight].kind = kind;
    g->inflight[g->n_inflight].resolve = resolve;
    g->inflight[g->n_inflight].reject = reject;
    g->n_inflight++;
    return 0;
}

static dyn_mqtt_inflight_t mqtt_inflight_take(dyn_mqtt_t* g, size_t idx)
{
    dyn_mqtt_inflight_t item = g->inflight[idx];
    size_t last = g->n_inflight - 1u;
    if (idx != last)
        g->inflight[idx] = g->inflight[last];
    g->n_inflight--;
    return item;
}

static int mqtt_rx_qos2_has(const dyn_mqtt_t* g, uint16_t pid)
{
    size_t i;
    for (i = 0; i < g->n_rx_qos2; i++) {
        if (g->rx_qos2[i] == pid)
            return 1;
    }
    return 0;
}

static int mqtt_rx_qos2_add(dyn_mqtt_t* g, uint16_t pid)
{
    if (g->n_rx_qos2 >= MQTT_MAX_RX_QOS2)
        return -1;
    if (g->n_rx_qos2 == g->cap_rx_qos2) {
        size_t ncap = g->cap_rx_qos2 ? g->cap_rx_qos2 * 2u : 16u;
        uint16_t* np;
        if (ncap > MQTT_MAX_RX_QOS2)
            ncap = MQTT_MAX_RX_QOS2;
        np = (uint16_t*)realloc(g->rx_qos2, ncap * sizeof(*np));
        if (!np)
            return -1;
        g->rx_qos2 = np;
        g->cap_rx_qos2 = ncap;
    }
    g->rx_qos2[g->n_rx_qos2++] = pid;
    return 0;
}

static void mqtt_rx_qos2_remove(dyn_mqtt_t* g, uint16_t pid)
{
    uint16_t* arr = g->rx_qos2;
    size_t n = g->n_rx_qos2;
    size_t i;
    for (i = 0; i < n; i++) {
        if (arr[i] == pid) {
            size_t last = n - 1u;
            if (i != last)
                arr[i] = arr[last];
            g->n_rx_qos2 = last;
            return;
        }
    }
}

static int mqtt_send_connect_pkt(dyn_mqtt_t* g)
{
    mqttk_connect_opts_t opts;
    mqttk_err_t rc;

    memset(&opts, 0, sizeof(opts));
    opts.version = g->protocol_version;
    opts.clean_session = g->clean;
    opts.keep_alive = g->keep_alive;
    opts.client_id = g->client_id ? g->client_id : "";
    opts.client_id_len = g->client_id ? g->client_id_len : 0u;
    opts.username = g->username;
    opts.username_len = g->username_len;
    opts.password = g->password;
    opts.password_len = g->password_len;
    opts.will_topic = g->will_topic;
    opts.will_topic_len = g->will_topic_len;
    opts.will_payload = g->will_payload;
    opts.will_payload_len = g->will_payload_len;
    opts.will_qos = g->will_qos;
    opts.will_retain = g->will_retain;

    mqttk_buf_reset(&g->obuf);
    rc = mqttk_encode_connect(&g->obuf, &opts);
    if (rc != MQTTK_OK) {
        mqtt_fail(g, "MQTT: failed to encode CONNECT packet", "PROTOCOL", 0);
        return -1;
    }
    if (g->password && g->password_len > 0)
        g->obuf_sensitive = 1;
    if (mqtt_flush(g) < 0) {
        mqtt_fail(g, "MQTT: failed to send CONNECT packet", "CONNECTION", 0);
        return -1;
    }
    g->state = MQTT_ST_WAIT_CONNACK;
    return 0;
}

static void mqtt_handle_connack(dyn_mqtt_t* g, const mqttk_pkt_t* pkt)
{
    mqttk_connack_t ca;
    if (mqttk_decode_connack(pkt, g->protocol_version, &ca) != MQTTK_OK) {
        mqtt_fail(g, "MQTT: malformed CONNACK packet", "PROTOCOL", 0);
        return;
    }
    if (ca.reason_code != 0u) {
        char msg[96];
        snprintf(msg, sizeof(msg), "MQTT: broker rejected connection (reasonCode=%u)", (unsigned)ca.reason_code);
        mqtt_fail(g, msg, "CONNACK", ca.reason_code);
        return;
    }
    if (ca.has_keep_alive)
        g->keep_alive = ca.keep_alive;
    if (ca.has_max_pkt_size && ca.max_pkt_size > 0u)
        g->server_max_pkt = ca.max_pkt_size;
    g->state = MQTT_ST_CONNECTED;
    g->connect_deadline_ms = 0;
    g->last_tx_ms = dyn_timer_now_ms();
    if (g->connect_pending) {
        JSValue rsv = g->connect_resolve;
        JSValue rej = g->connect_reject;
        JSValue res_obj;
        g->connect_resolve = JS_UNDEFINED;
        g->connect_reject = JS_UNDEFINED;
        g->connect_pending = 0;
        res_obj = JS_NewObject(g->ctx);
        if (JS_IsException(res_obj)) {
            dyn_exc_drop(g->ctx);
        } else {
            if (JS_DefinePropertyValueStr(g->ctx, res_obj, "sessionPresent",
                    JS_NewBool(g->ctx, ca.session_present ? 1 : 0), JS_PROP_C_W_E)
                    < 0
                || JS_DefinePropertyValueStr(g->ctx, res_obj, "reasonCode",
                    JS_NewUint32(g->ctx, ca.reason_code), JS_PROP_C_W_E)
                    < 0) {
                dyn_exc_drop(g->ctx);
            } else {
                mqtt_call_fn1(g->ctx, rsv, res_obj);
            }
            JS_FreeValue(g->ctx, res_obj);
        }
        JS_FreeValue(g->ctx, rsv);
        JS_FreeValue(g->ctx, rej);
    }
    mqtt_release_if_idle(g);
}

static void mqtt_handle_publish(dyn_mqtt_t* g, const mqttk_pkt_t* pkt)
{
    mqttk_publish_t pub;
    int duplicate_qos2 = 0;

    if (mqttk_decode_publish(pkt, g->protocol_version, &pub) != MQTTK_OK) {
        mqtt_fail(g, "MQTT: malformed PUBLISH packet", "PROTOCOL", 0);
        return;
    }
    if (pub.qos == 1u) {
        size_t mark = g->obuf.len;
        if (mqttk_encode_puback(&g->obuf, g->protocol_version, pub.packet_id, 0u) != MQTTK_OK
            || mqtt_flush_soon(g) < 0) {
            if (g->obuf.len > mark)
                g->obuf.len = mark;
            mqtt_fail(g, "MQTT: failed to send PUBACK", "CONNECTION", 0);
            return;
        }
    } else if (pub.qos == 2u) {
        size_t mark;
        duplicate_qos2 = mqtt_rx_qos2_has(g, pub.packet_id);
        if (!duplicate_qos2 && mqtt_rx_qos2_add(g, pub.packet_id) < 0) {
            mqtt_fail(g, "MQTT: too many in-flight QoS 2 receives", "PROTOCOL", 0);
            return;
        }
        mark = g->obuf.len;
        if (mqttk_encode_pubrec(&g->obuf, g->protocol_version, pub.packet_id, 0u) != MQTTK_OK
            || mqtt_flush_soon(g) < 0) {
            if (g->obuf.len > mark)
                g->obuf.len = mark;
            mqtt_fail(g, "MQTT: failed to send PUBREC", "CONNECTION", 0);
            return;
        }
    }

    if (duplicate_qos2 || g->n_listeners[MQTT_EV_MESSAGE] == 0)
        return;

    {
        JSValue obj = JS_NewObject(g->ctx);
        JSValue topic_v, payload_v;
        if (JS_IsException(obj)) {
            dyn_exc_drop(g->ctx);
            return;
        }
        topic_v = JS_NewStringLen(g->ctx, pub.topic ? pub.topic : "", pub.topic_len);
        if (JS_IsException(topic_v)
            || JS_DefinePropertyValueStr(g->ctx, obj, "topic", topic_v, JS_PROP_C_W_E) < 0)
            goto msg_fail;
        payload_v = dyn_nat_u8_copy(g->ctx, pub.payload, pub.payload_len);
        if (JS_IsException(payload_v)
            || JS_DefinePropertyValueStr(g->ctx, obj, "payload", payload_v, JS_PROP_C_W_E) < 0)
            goto msg_fail;
        if (JS_DefinePropertyValueStr(g->ctx, obj, "qos", JS_NewUint32(g->ctx, pub.qos), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(g->ctx, obj, "retain", JS_NewBool(g->ctx, pub.retain ? 1 : 0), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(g->ctx, obj, "dup", JS_NewBool(g->ctx, pub.dup ? 1 : 0), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(g->ctx, obj, "packetId", JS_NewUint32(g->ctx, pub.packet_id), JS_PROP_C_W_E) < 0)
            goto msg_fail;
        if (pub.response_topic && pub.response_topic_len > 0) {
            JSValue rt = JS_NewStringLen(g->ctx, pub.response_topic, pub.response_topic_len);
            if (JS_IsException(rt)
                || JS_DefinePropertyValueStr(g->ctx, obj, "responseTopic", rt, JS_PROP_C_W_E) < 0)
                goto msg_fail;
        }
        if (pub.content_type && pub.content_type_len > 0) {
            JSValue ct = JS_NewStringLen(g->ctx, pub.content_type, pub.content_type_len);
            if (JS_IsException(ct)
                || JS_DefinePropertyValueStr(g->ctx, obj, "contentType", ct, JS_PROP_C_W_E) < 0)
                goto msg_fail;
        }
        mqtt_emit(g, MQTT_EV_MESSAGE, obj);
        JS_FreeValue(g->ctx, obj);
        return;
    msg_fail:
        dyn_exc_drop(g->ctx);
        JS_FreeValue(g->ctx, obj);
        return;
    }
}

static void mqtt_handle_puback(dyn_mqtt_t* g, const mqttk_pkt_t* pkt)
{
    mqttk_ack_t ack;
    int idx;
    dyn_mqtt_inflight_t item;

    if (mqttk_decode_ack(pkt, g->protocol_version, &ack) != MQTTK_OK) {
        mqtt_fail(g, "MQTT: malformed PUBACK packet", "PROTOCOL", 0);
        return;
    }
    idx = mqtt_inflight_find(g, ack.packet_id);
    if (idx < 0 || g->inflight[idx].kind != MQTT_OP_PUB_QOS1)
        return;
    item = mqtt_inflight_take(g, (size_t)idx);
    if (ack.reason_code >= 0x80u) {
        char msg[96];
        JSValue err;
        snprintf(msg, sizeof(msg), "MQTT: PUBACK error (reasonCode=%u)", (unsigned)ack.reason_code);
        err = mqtt_make_error(g->ctx, msg, "PUBACK", ack.reason_code);
        if (JS_IsException(err)) {
            dyn_exc_drop(g->ctx);
            err = JS_UNDEFINED;
        }
        mqtt_call_fn1(g->ctx, item.reject, err);
        JS_FreeValue(g->ctx, err);
    } else {
        mqtt_call_fn1(g->ctx, item.resolve, JS_UNDEFINED);
    }
    JS_FreeValue(g->ctx, item.resolve);
    JS_FreeValue(g->ctx, item.reject);
    mqtt_release_if_idle(g);
}

static void mqtt_handle_pubrec(dyn_mqtt_t* g, const mqttk_pkt_t* pkt)
{
    mqttk_ack_t ack;
    int idx;

    if (mqttk_decode_ack(pkt, g->protocol_version, &ack) != MQTTK_OK) {
        mqtt_fail(g, "MQTT: malformed PUBREC packet", "PROTOCOL", 0);
        return;
    }
    idx = mqtt_inflight_find(g, ack.packet_id);
    if (idx < 0 || g->inflight[idx].kind != MQTT_OP_PUB_QOS2_REC)
        return;
    if (ack.reason_code >= 0x80u) {
        dyn_mqtt_inflight_t item = mqtt_inflight_take(g, (size_t)idx);
        char msg[96];
        JSValue err;
        snprintf(msg, sizeof(msg), "MQTT: PUBREC error (reasonCode=%u)", (unsigned)ack.reason_code);
        err = mqtt_make_error(g->ctx, msg, "PUBREC", ack.reason_code);
        if (JS_IsException(err)) {
            dyn_exc_drop(g->ctx);
            err = JS_UNDEFINED;
        }
        mqtt_call_fn1(g->ctx, item.reject, err);
        JS_FreeValue(g->ctx, err);
        JS_FreeValue(g->ctx, item.resolve);
        JS_FreeValue(g->ctx, item.reject);
        mqtt_release_if_idle(g);
        return;
    }
    g->inflight[idx].kind = MQTT_OP_PUB_QOS2_COMP;
    {
        size_t mark = g->obuf.len;
        if (mqttk_encode_pubrel(&g->obuf, g->protocol_version, ack.packet_id, 0u) != MQTTK_OK
            || mqtt_flush_soon(g) < 0) {
            if (g->obuf.len > mark)
                g->obuf.len = mark;
            mqtt_fail(g, "MQTT: failed to send PUBREL", "CONNECTION", 0);
        }
    }
}

static void mqtt_handle_pubrel(dyn_mqtt_t* g, const mqttk_pkt_t* pkt)
{
    mqttk_ack_t ack;
    size_t mark;
    if (mqttk_decode_ack(pkt, g->protocol_version, &ack) != MQTTK_OK) {
        mqtt_fail(g, "MQTT: malformed PUBREL packet", "PROTOCOL", 0);
        return;
    }
    mqtt_rx_qos2_remove(g, ack.packet_id);
    mark = g->obuf.len;
    if (mqttk_encode_pubcomp(&g->obuf, g->protocol_version, ack.packet_id, 0u) != MQTTK_OK
        || mqtt_flush_soon(g) < 0) {
        if (g->obuf.len > mark)
            g->obuf.len = mark;
        mqtt_fail(g, "MQTT: failed to send PUBCOMP", "CONNECTION", 0);
    }
}

static void mqtt_handle_pubcomp(dyn_mqtt_t* g, const mqttk_pkt_t* pkt)
{
    mqttk_ack_t ack;
    int idx;
    dyn_mqtt_inflight_t item;

    if (mqttk_decode_ack(pkt, g->protocol_version, &ack) != MQTTK_OK) {
        mqtt_fail(g, "MQTT: malformed PUBCOMP packet", "PROTOCOL", 0);
        return;
    }
    idx = mqtt_inflight_find(g, ack.packet_id);
    if (idx < 0 || g->inflight[idx].kind != MQTT_OP_PUB_QOS2_COMP)
        return;
    item = mqtt_inflight_take(g, (size_t)idx);
    if (ack.reason_code >= 0x80u) {
        char msg[96];
        JSValue err;
        snprintf(msg, sizeof(msg), "MQTT: PUBCOMP error (reasonCode=%u)", (unsigned)ack.reason_code);
        err = mqtt_make_error(g->ctx, msg, "PUBCOMP", ack.reason_code);
        if (JS_IsException(err)) {
            dyn_exc_drop(g->ctx);
            err = JS_UNDEFINED;
        }
        mqtt_call_fn1(g->ctx, item.reject, err);
        JS_FreeValue(g->ctx, err);
    } else {
        mqtt_call_fn1(g->ctx, item.resolve, JS_UNDEFINED);
    }
    JS_FreeValue(g->ctx, item.resolve);
    JS_FreeValue(g->ctx, item.reject);
    mqtt_release_if_idle(g);
}

static void mqtt_handle_suback(dyn_mqtt_t* g, const mqttk_pkt_t* pkt)
{
    mqttk_suback_t sa;
    int idx;
    dyn_mqtt_inflight_t item;
    JSValue arr;
    size_t i;

    if (mqttk_decode_suback(pkt, g->protocol_version, &sa) != MQTTK_OK) {
        mqtt_fail(g, "MQTT: malformed SUBACK packet", "PROTOCOL", 0);
        return;
    }
    idx = mqtt_inflight_find(g, sa.packet_id);
    if (idx < 0 || g->inflight[idx].kind != MQTT_OP_SUB)
        return;
    item = mqtt_inflight_take(g, (size_t)idx);
    arr = JS_NewArray(g->ctx);
    if (JS_IsException(arr)) {
        dyn_exc_drop(g->ctx);
        JS_FreeValue(g->ctx, item.resolve);
        JS_FreeValue(g->ctx, item.reject);
        mqtt_release_if_idle(g);
        return;
    }
    {
        size_t n = sa.count;
        const uint8_t* codes = sa.reason_codes;
        for (i = 0; i < n; i++) {
            if (JS_DefinePropertyValueUint32(g->ctx, arr, (uint32_t)i,
                    JS_NewUint32(g->ctx, codes[i]), JS_PROP_C_W_E)
                < 0) {
                dyn_exc_drop(g->ctx);
                break;
            }
        }
    }
    mqtt_call_fn1(g->ctx, item.resolve, arr);
    JS_FreeValue(g->ctx, arr);
    JS_FreeValue(g->ctx, item.resolve);
    JS_FreeValue(g->ctx, item.reject);
    mqtt_release_if_idle(g);
}

static void mqtt_handle_unsuback(dyn_mqtt_t* g, const mqttk_pkt_t* pkt)
{
    mqttk_unsuback_t ua;
    int idx;
    dyn_mqtt_inflight_t item;

    if (mqttk_decode_unsuback(pkt, g->protocol_version, &ua) != MQTTK_OK) {
        mqtt_fail(g, "MQTT: malformed UNSUBACK packet", "PROTOCOL", 0);
        return;
    }
    idx = mqtt_inflight_find(g, ua.packet_id);
    if (idx < 0 || g->inflight[idx].kind != MQTT_OP_UNSUB)
        return;
    item = mqtt_inflight_take(g, (size_t)idx);
    mqtt_call_fn1(g->ctx, item.resolve, JS_UNDEFINED);
    JS_FreeValue(g->ctx, item.resolve);
    JS_FreeValue(g->ctx, item.reject);
    mqtt_release_if_idle(g);
}

static void mqtt_handle_pingresp(dyn_mqtt_t* g, const mqttk_pkt_t* pkt)
{
    if (pkt->body_len != 0u) {
        mqtt_fail(g, "MQTT: malformed PINGRESP packet", "PROTOCOL", 0);
        return;
    }
    g->auto_ping_sent = 0;
    g->ping_deadline_ms = 0;
    if (g->n_pings > 0) {
        dyn_mqtt_ping_t p = g->pings[0];
        if (g->n_pings > 1u)
            memmove(&g->pings[0], &g->pings[1], (g->n_pings - 1u) * sizeof(*g->pings));
        g->n_pings--;
        mqtt_call_fn1(g->ctx, p.resolve, JS_UNDEFINED);
        JS_FreeValue(g->ctx, p.resolve);
        JS_FreeValue(g->ctx, p.reject);
        mqtt_release_if_idle(g);
    }
}

static void mqtt_handle_disconnect(dyn_mqtt_t* g, const mqttk_pkt_t* pkt)
{
    uint8_t rc = 0u;
    if (g->protocol_version == MQTTK_VER_50 && pkt->body_len >= 1u)
        rc = pkt->body[0];
    mqtt_fail(g, "MQTT: broker sent DISCONNECT", "DISCONNECT", rc);
}

static void mqtt_parse_buffered(dyn_mqtt_t* g)
{
    if (g->in_parse)
        return;
    g->in_parse = 1;
    while (!mqtt_gone(g) && g->rpos < g->rlen) {
        mqttk_pkt_t pkt;
        size_t consumed = 0u;
        mqttk_err_t rc = mqttk_pkt_next(g->rbuf + g->rpos, g->rlen - g->rpos,
            g->max_pkt_bytes, &consumed, &pkt);
        if (rc == MQTTK_MORE)
            break;
        if (rc == MQTTK_ERR_LIMIT) {
            mqtt_fail(g, "MQTT: packet exceeds maxPacketBytes", "LIMIT", 0);
            break;
        }
        if (rc != MQTTK_OK) {
            mqtt_fail(g, "MQTT: malformed control packet", "PROTOCOL", 0);
            break;
        }
        g->rpos += consumed;

        if (g->state == MQTT_ST_WAIT_CONNACK) {
            if (pkt.type != MQTTK_PKT_CONNACK) {
                mqtt_fail(g, "MQTT: expected CONNACK as first packet", "PROTOCOL", 0);
                break;
            }
            mqtt_handle_connack(g, &pkt);
        } else if (g->state == MQTT_ST_CONNECTED) {
            switch (pkt.type) {
            case MQTTK_PKT_PUBLISH:
                mqtt_handle_publish(g, &pkt);
                break;
            case MQTTK_PKT_PUBACK:
                mqtt_handle_puback(g, &pkt);
                break;
            case MQTTK_PKT_PUBREC:
                mqtt_handle_pubrec(g, &pkt);
                break;
            case MQTTK_PKT_PUBREL:
                mqtt_handle_pubrel(g, &pkt);
                break;
            case MQTTK_PKT_PUBCOMP:
                mqtt_handle_pubcomp(g, &pkt);
                break;
            case MQTTK_PKT_SUBACK:
                mqtt_handle_suback(g, &pkt);
                break;
            case MQTTK_PKT_UNSUBACK:
                mqtt_handle_unsuback(g, &pkt);
                break;
            case MQTTK_PKT_PINGRESP:
                mqtt_handle_pingresp(g, &pkt);
                break;
            case MQTTK_PKT_DISCONNECT:
                mqtt_handle_disconnect(g, &pkt);
                break;
            default:
                mqtt_fail(g, "MQTT: unexpected packet from broker", "PROTOCOL", 0);
                break;
            }
        }
    }
    if (!mqtt_gone(g) && g->rpos > 0u) {
        size_t rem = g->rlen - g->rpos;
        if (rem > 0u)
            memmove(g->rbuf, g->rbuf + g->rpos, rem);
        g->rlen = rem;
        g->rpos = 0u;
    }
    g->in_parse = 0;
}

static void mqtt_on_recv_inner(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    dyn_mqtt_t* g = (dyn_mqtt_t*)ud;
    size_t rbuf_lim;
    (void)aio;

    if (mqtt_gone(g))
        return;
    if (res < 0) {
        mqtt_fail(g, "MQTT: connection error", "CONNECTION", 0);
        return;
    }
    if (res == 0 && len == 0u) {
        mqtt_fail(g, "MQTT: broker closed the connection", "CONNECTION", 0);
        return;
    }
    if (!g->in_parse && g->rpos > 0u) {
        size_t rem = g->rlen - g->rpos;
        if (rem > 0u)
            memmove(g->rbuf, g->rbuf + g->rpos, rem);
        g->rlen = rem;
        g->rpos = 0u;
    }
    rbuf_lim = (size_t)g->max_pkt_bytes + 65536u;
    if (g->rlen - g->rpos + (size_t)len > rbuf_lim) {
        mqtt_fail(g, "MQTT: receive buffer exceeds limit", "LIMIT", 0);
        return;
    }
    if (mqtt_rbuf_reserve(g, g->rlen + (size_t)len) < 0) {
        mqtt_fail(g, "MQTT: out of memory", "NOMEM", 0);
        return;
    }
    memcpy(g->rbuf + g->rlen, buf, len);
    g->rlen += len;
    mqtt_parse_buffered(g);
}

static void mqtt_on_recv(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    dyn_mqtt_t* g = (dyn_mqtt_t*)ud;
    g->cb_depth++;
    mqtt_on_recv_inner(aio, res, buf, len, ud);
    mqtt_cb_exit(g);
}

#ifdef CONFIG_TLS
static void mqtt_tls_done_inner(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    dyn_mqtt_t* g = (dyn_mqtt_t*)ud;
    (void)aio;
    (void)buf;
    (void)len;

    if (mqtt_gone(g))
        return;
    if (res < 0) {
        const char* te = g->tls_conn ? dyn_tls_error(g->tls_conn) : NULL;
        g->tls_conn = NULL;
        mqtt_fail(g, (te && te[0]) ? te : "MQTT: TLS handshake failed", "TLS", 0);
        return;
    }
    g->tls_conn = NULL;
    if (dyn_aio_recv(g->aio, g->fd, 0, 1, mqtt_on_recv, g) < 0) {
        mqtt_fail(g, "MQTT: cannot read from socket", "CONNECTION", 0);
        return;
    }
    (void)mqtt_send_connect_pkt(g);
}

static void mqtt_tls_done(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    dyn_mqtt_t* g = (dyn_mqtt_t*)ud;
    g->cb_depth++;
    mqtt_tls_done_inner(aio, res, buf, len, ud);
    mqtt_cb_exit(g);
}

static void mqtt_start_tls(dyn_mqtt_t* g)
{
    dyn_tls_opts_t to;
    char terr[192];
    dyn_tls_conn_t* t;

    memset(&to, 0, sizeof(to));
    to.ca_file = g->tls_ca;
    to.cert = g->tls_cert;
    to.key = g->tls_key;
    to.insecure = g->insecure ? 1 : 0;
    if (!g->tls_ctx)
        g->tls_ctx = dyn_tls_ctx_client(&to, terr, sizeof(terr));
    if (!g->tls_ctx) {
        mqtt_fail(g, terr, "TLS", 0);
        return;
    }
    t = dyn_tls_conn_new(g->tls_ctx, g->host ? g->host : "127.0.0.1", terr, sizeof(terr));
    if (!t) {
        mqtt_fail(g, terr, "TLS", 0);
        return;
    }
    g->tls_conn = t;
    if (dyn_aio_tls_attach(g->aio, g->fd, t, mqtt_tls_done, g) < 0) {
        dyn_tls_conn_free(t);
        g->tls_conn = NULL;
        mqtt_fail(g, "MQTT: TLS handshake failed to start", "TLS", 0);
        return;
    }
    if (dyn_aio_tls_start(g->aio, g->fd) < 0) {
        g->tls_conn = NULL;
        mqtt_fail(g, "MQTT: TLS handshake failed to start", "TLS", 0);
        return;
    }
    g->state = MQTT_ST_TLS_HANDSHAKE;
}
#endif

static void mqtt_on_connect_inner(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    dyn_mqtt_t* g = (dyn_mqtt_t*)ud;
    (void)aio;
    (void)buf;
    (void)len;

    if (mqtt_gone(g))
        return;
    if (res < 0) {
        char m[192];
        snprintf(m, sizeof(m), "MQTT: connect failed: %s",
            res > -4096 ? dyn_errstr(-res) : "network error");
        mqtt_fail(g, m, "CONNECTION", 0);
        return;
    }
#ifdef CONFIG_TLS
    if (g->use_tls) {
        mqtt_start_tls(g);
        return;
    }
#endif
    if (dyn_aio_recv(g->aio, g->fd, 0, 1, mqtt_on_recv, g) < 0) {
        mqtt_fail(g, "MQTT: cannot read from socket", "CONNECTION", 0);
        return;
    }
    (void)mqtt_send_connect_pkt(g);
}

static void mqtt_on_connect(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    dyn_mqtt_t* g = (dyn_mqtt_t*)ud;
    g->cb_depth++;
    mqtt_on_connect_inner(aio, res, buf, len, ud);
    mqtt_cb_exit(g);
}

static void mqtt_tick_inner(void* udata)
{
    dyn_mqtt_t* g = (dyn_mqtt_t*)udata;
    uint64_t now;

    if (mqtt_gone(g))
        return;
    now = dyn_timer_now_ms();
    if (g->connect_deadline_ms && now >= g->connect_deadline_ms) {
        mqtt_fail(g, "MQTT: connect timed out", "TIMEOUT", 0);
        return;
    }
    if (g->state == MQTT_ST_CONNECTED && g->keep_alive > 0u) {
        uint64_t interval_ms = (uint64_t)g->keep_alive * 1000u;
        if (g->auto_ping_sent && g->ping_deadline_ms && now >= g->ping_deadline_ms) {
            mqtt_fail(g, "MQTT: keepalive ping timed out", "TIMEOUT", 0);
            return;
        }
        if (!g->auto_ping_sent && now >= g->last_tx_ms && (now - g->last_tx_ms) >= interval_ms) {
            size_t mark = g->obuf.len;
            if (mqttk_encode_pingreq(&g->obuf) == MQTTK_OK && mqtt_flush(g) == 0) {
                uint64_t wait_ms = interval_ms / 2u;
                if (wait_ms < 5000u)
                    wait_ms = 5000u;
                g->auto_ping_sent = 1;
                g->ping_deadline_ms = now + wait_ms;
            } else if (g->obuf.len > mark) {
                g->obuf.len = mark;
            }
        }
    }
}

static void mqtt_tick(void* udata)
{
    dyn_mqtt_t* g = (dyn_mqtt_t*)udata;
    g->cb_depth++;
    mqtt_tick_inner(udata);
    mqtt_cb_exit(g);
}

static void dyn_mqtt_teardown(dyn_mqtt_t* g)
{
    int ev;
    size_t i;

    // Abrupt close skips DISCONNECT so the broker delivers any configured LWT
    if (g->state != MQTT_ST_DEAD) {
        g->state = MQTT_ST_DEAD;
        mqtt_reject_all(g, "MQTT: client closed", "CLOSED", 0);
    }
    mqtt_close_transport(g);

    if (g->self_held) {
        JSValue s = g->self;
        g->self = JS_UNDEFINED;
        g->self_held = 0;
        JS_RemoveShutdownSweep(g->rt, mqtt_client_sweep, g);
        JS_FreeValueRT(g->rt, s);
    }

    for (ev = 0; ev < MQTT_EV_COUNT; ev++) {
        JSValue* list = g->listeners[ev];
        size_t n = g->n_listeners[ev];
        g->listeners[ev] = NULL;
        g->n_listeners[ev] = 0;
        g->cap_listeners[ev] = 0;
        for (i = 0; i < n; i++)
            JS_FreeValueRT(g->rt, list[i]);
        free(list);
    }

    mqtt_free_secret_buf(g->password, g->password_len);
    free(g->host);
    free(g->client_id);
    free(g->username);
    free(g->will_topic);
    free(g->will_payload);
    free(g->rbuf);
    free(g->rx_qos2);
    free(g->inflight);
    free(g->pings);
    if (g->obuf_sensitive && g->obuf.p && g->obuf.cap > 0) {
        mqtt_wipe(g->obuf.p, g->obuf.cap);
        g->obuf_sensitive = 0;
    }
    mqttk_buf_free(&g->obuf);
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

static void dyn_mqtt_dispose(void* native)
{
    dyn_mqtt_t* g = (dyn_mqtt_t*)native;
    if (!g)
        return;
    if (g->cb_depth > 0) {
        g->closing = 1;
        return;
    }
    dyn_mqtt_teardown(g);
}

static void dyn_mqtt_finalizer(JSRuntime* rt, JSValue val)
{
    mqtt_in_final++;
    dyn_res_finalizer(rt, val);
    mqtt_in_final--;
}

static void dyn_mqtt_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    DynResource* res = (DynResource*)JS_GetOpaque(val, dyn_mqtt_class_id);
    dyn_mqtt_t* g;
    size_t i;
    int ev;

    if (!res || !res->native)
        return;
    g = (dyn_mqtt_t*)res->native;
    JS_MarkValue(rt, g->connect_resolve, mark_func);
    JS_MarkValue(rt, g->connect_reject, mark_func);
    {
        const dyn_mqtt_inflight_t* inf = g->inflight;
        size_t n = g->n_inflight;
        for (i = 0; i < n; i++) {
            JS_MarkValue(rt, inf[i].resolve, mark_func);
            JS_MarkValue(rt, inf[i].reject, mark_func);
        }
    }
    {
        const dyn_mqtt_ping_t* pg = g->pings;
        size_t n = g->n_pings;
        for (i = 0; i < n; i++) {
            JS_MarkValue(rt, pg[i].resolve, mark_func);
            JS_MarkValue(rt, pg[i].reject, mark_func);
        }
    }
    for (ev = 0; ev < MQTT_EV_COUNT; ev++) {
        const JSValue* list = g->listeners[ev];
        size_t n = g->n_listeners[ev];
        for (i = 0; i < n; i++)
            JS_MarkValue(rt, list[i], mark_func);
    }
}

static int mqtt_copy_bytes_arg(JSContext* ctx, JSValueConst v, const char* what,
    uint8_t** out_buf, size_t* out_len)
{
    *out_buf = NULL;
    *out_len = 0;

    if (JS_IsString(v)) {
        size_t slen = 0;
        const char* s = JS_ToCStringLen(ctx, &slen, v);
        uint8_t* cp;
        if (!s)
            return -1;
        cp = (uint8_t*)malloc(slen ? slen : 1u);
        if (!cp) {
            JS_FreeCString(ctx, s);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        if (slen > 0)
            memcpy(cp, s, slen);
        JS_FreeCString(ctx, s);
        *out_buf = cp;
        *out_len = slen;
        return 0;
    }

    if (JS_IsObject(v) && JS_GetBufferKind(v) != JS_BUFFER_KIND_NONE) {
        size_t off = 0, blen = 0, bpe = 0, ablen = 0;
        uint8_t* base = NULL;
        JSValue ab = JS_UNDEFINED;
        uint8_t* cp;

        if (JS_IsSharedArrayBuffer(v)) {
            JS_ThrowTypeError(ctx, "MQTT: %s does not accept SharedArrayBuffer", what);
            return -1;
        }
        if (JS_GetBufferKind(v) == JS_BUFFER_KIND_BUFFER) {
            base = JS_GetArrayBuffer(ctx, &blen, v);
            ablen = blen;
            off = 0;
        } else {
            ab = JS_GetArrayBufferView(ctx, v, &off, &blen, &bpe);
            if (JS_IsException(ab))
                return -1;
            if (JS_IsSharedArrayBuffer(ab)) {
                JS_FreeValue(ctx, ab);
                JS_ThrowTypeError(ctx, "MQTT: %s does not accept SharedArrayBuffer", what);
                return -1;
            }
            base = JS_GetArrayBuffer(ctx, &ablen, ab);
        }
        if (!base && (blen > 0 || JS_HasException(ctx))) {
            JS_FreeValue(ctx, ab);
            return -1;
        }
        if (off > ablen || blen > ablen - off) {
            JS_FreeValue(ctx, ab);
            JS_ThrowTypeError(ctx, "MQTT: detached or out-of-bounds %s buffer view", what);
            return -1;
        }
        cp = (uint8_t*)malloc(blen ? blen : 1u);
        if (!cp) {
            JS_FreeValue(ctx, ab);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        if (blen > 0)
            memcpy(cp, base + off, blen);
        JS_FreeValue(ctx, ab);
        *out_buf = cp;
        *out_len = blen;
        return 0;
    }

    JS_ThrowTypeError(ctx, "MQTT: %s must be a string, Uint8Array, or ArrayBuffer", what);
    return -1;
}

static int mqtt_opt_str(JSContext* ctx, JSValueConst o, const char* k, char** out, size_t* out_len)
{
    JSValue v = JS_GetPropertyStr(ctx, o, k);
    const char* s;
    size_t n = 0;
    char* cp;

    *out = NULL;
    if (out_len)
        *out_len = 0;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsString(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "MQTT: %s must be a string", k);
        return -1;
    }
    s = JS_ToCStringLen(ctx, &n, v);
    JS_FreeValue(ctx, v);
    if (!s)
        return -1;
    if (memchr(s, 0, n)) {
        JS_FreeCString(ctx, s);
        JS_ThrowTypeError(ctx, "MQTT: %s contains a NUL byte", k);
        return -1;
    }
    cp = (char*)malloc(n + 1u);
    if (!cp) {
        JS_FreeCString(ctx, s);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    if (n > 0)
        memcpy(cp, s, n);
    cp[n] = '\0';
    JS_FreeCString(ctx, s);
    *out = cp;
    if (out_len)
        *out_len = n;
    return 0;
}

static int mqtt_opt_bool(JSContext* ctx, JSValueConst o, const char* k, int* out, int* seen)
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
        JS_ThrowTypeError(ctx, "MQTT: %s must be a boolean", k);
        return -1;
    }
    *out = JS_ToBool(ctx, v);
    if (seen)
        *seen = 1;
    return 0;
}

static int mqtt_opt_int(JSContext* ctx, JSValueConst o, const char* k, int64_t* out, int* seen)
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
        JS_ThrowTypeError(ctx, "MQTT: %s must be a number", k);
        return -1;
    }
    if (JS_ToFloat64(ctx, &d, v) < 0) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    JS_FreeValue(ctx, v);
    if (!isfinite(d) || d < (double)INT32_MIN || d > (double)UINT32_MAX || trunc(d) != d) {
        JS_ThrowRangeError(ctx, "MQTT: %s must be an integer", k);
        return -1;
    }
    *out = (int64_t)d;
    if (seen)
        *seen = 1;
    return 0;
}

static int mqtt_hex_val(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F')
        return 10 + (c - 'A');
    return -1;
}

static int mqtt_pct_decode(const char* s, size_t n, int forbid_nul, uint8_t** out, size_t* out_len)
{
    uint8_t* dst = (uint8_t*)malloc(n + 1u);
    size_t i = 0, w = 0;
    if (!dst)
        return -1;
    while (i < n) {
        uint8_t b;
        if (s[i] == '%' && i + 2u < n) {
            int hi = mqtt_hex_val(s[i + 1u]);
            int lo = mqtt_hex_val(s[i + 2u]);
            if (hi >= 0 && lo >= 0) {
                b = (uint8_t)((hi << 4) | lo);
                i += 3u;
            } else {
                b = (uint8_t)s[i++];
            }
        } else {
            b = (uint8_t)s[i++];
        }
        if (forbid_nul && b == 0u) {
            mqtt_wipe(dst, w);
            free(dst);
            return -2;
        }
        dst[w++] = b;
    }
    dst[w] = 0;
    *out = dst;
    *out_len = w;
    return 0;
}

static int mqtt_parse_url(const char* url, int* out_tls, char** out_host, uint16_t* out_port,
    int* out_has_port, char** out_user, size_t* out_user_len,
    uint8_t** out_pass, size_t* out_pass_len)
{
    const char* p;
    const char* slash;
    const char* auth_end;
    const char* at;
    const char* host_start;
    const char* host_end;
    const char* port_start = NULL;
    size_t hlen;

    *out_tls = 0;
    *out_host = NULL;
    *out_port = MQTTK_DEFAULT_PORT;
    *out_has_port = 0;
    *out_user = NULL;
    *out_user_len = 0;
    *out_pass = NULL;
    *out_pass_len = 0;

    if (strncmp(url, "mqtt://", 7) == 0) {
        p = url + 7;
        *out_tls = 0;
        *out_port = MQTTK_DEFAULT_PORT;
    } else if (strncmp(url, "mqtts://", 8) == 0) {
        p = url + 8;
        *out_tls = 1;
        *out_port = MQTTK_DEFAULT_TLS_PORT;
    } else {
        return -1;
    }

    slash = strchr(p, '/');
    auth_end = slash ? slash : p + strlen(p);
    if (auth_end == p)
        return -1;

    at = NULL;
    {
        const char* q = p;
        while (q < auth_end) {
            const char* hit = (const char*)memchr(q, '@', (size_t)(auth_end - q));
            if (!hit)
                break;
            at = hit;
            q = hit + 1;
        }
    }

    if (at) {
        const char* colon = (const char*)memchr(p, ':', (size_t)(at - p));
        uint8_t* ubuf = NULL;
        size_t ulen = 0;
        if (colon) {
            if (mqtt_pct_decode(p, (size_t)(colon - p), 1, &ubuf, &ulen) < 0)
                return -1;
            if (mqtt_pct_decode(colon + 1, (size_t)(at - (colon + 1)), 0, out_pass, out_pass_len) < 0) {
                mqtt_wipe(ubuf, ulen);
                free(ubuf);
                return -1;
            }
        } else {
            if (mqtt_pct_decode(p, (size_t)(at - p), 1, &ubuf, &ulen) < 0)
                return -1;
        }
        *out_user = (char*)ubuf;
        *out_user_len = ulen;
        host_start = at + 1;
    } else {
        host_start = p;
    }

    if (host_start >= auth_end)
        goto fail;

    if (*host_start == '[') {
        const char* rb = (const char*)memchr(host_start + 1, ']', (size_t)(auth_end - (host_start + 1)));
        if (!rb)
            goto fail;
        host_start++;
        host_end = rb;
        if (rb + 1 < auth_end) {
            if (rb[1] != ':')
                goto fail;
            port_start = rb + 2;
        }
    } else {
        const char* colon = (const char*)memchr(host_start, ':', (size_t)(auth_end - host_start));
        if (colon) {
            host_end = colon;
            port_start = colon + 1;
        } else {
            host_end = auth_end;
        }
    }

    hlen = (size_t)(host_end - host_start);
    if (hlen == 0u)
        goto fail;
    *out_host = (char*)malloc(hlen + 1u);
    if (!*out_host)
        goto fail;
    memcpy(*out_host, host_start, hlen);
    (*out_host)[hlen] = '\0';

    if (port_start) {
        uint32_t pv = 0;
        const char* q;
        if (port_start >= auth_end)
            goto fail;
        for (q = port_start; q < auth_end; q++) {
            if (*q < '0' || *q > '9')
                goto fail;
            pv = pv * 10u + (uint32_t)(*q - '0');
            if (pv > 65535u)
                goto fail;
        }
        if (pv == 0u)
            goto fail;
        *out_port = (uint16_t)pv;
        *out_has_port = 1;
    }
    return 0;

fail:
    free(*out_host);
    *out_host = NULL;
    free(*out_user);
    *out_user = NULL;
    *out_user_len = 0;
    mqtt_free_secret_buf(*out_pass, *out_pass_len);
    *out_pass = NULL;
    *out_pass_len = 0;
    return -1;
}

static int mqtt_parse_will(JSContext* ctx, JSValueConst will_val, dyn_mqtt_t* g)
{
    JSValue pv;
    int64_t qos = 0;
    int qos_seen = 0;
    int retain = 0;

    if (!JS_IsObject(will_val)) {
        JS_ThrowTypeError(ctx, "MQTT: will must be an object");
        return -1;
    }
    if (dyn_opts_strict(ctx, will_val, mqtt_will_keys, (int)countof(mqtt_will_keys)))
        return -1;
    if (mqtt_opt_str(ctx, will_val, "topic", &g->will_topic, &g->will_topic_len) < 0)
        return -1;
    if (!g->will_topic || !mqttk_topic_name_valid(g->will_topic, g->will_topic_len)) {
        JS_ThrowTypeError(ctx, "MQTT: will.topic must be a valid MQTT topic name");
        return -1;
    }
    if (mqtt_opt_int(ctx, will_val, "qos", &qos, &qos_seen) < 0)
        return -1;
    if (qos_seen && (qos < 0 || qos > 2)) {
        JS_ThrowRangeError(ctx, "MQTT: will.qos must be 0, 1, or 2");
        return -1;
    }
    g->will_qos = (uint8_t)qos;
    if (mqtt_opt_bool(ctx, will_val, "retain", &retain, NULL) < 0)
        return -1;
    g->will_retain = (uint8_t)(retain ? 1u : 0u);

    pv = JS_GetPropertyStr(ctx, will_val, "payload");
    if (JS_IsException(pv))
        return -1;
    if (!JS_IsUndefined(pv)) {
        int rc = mqtt_copy_bytes_arg(ctx, pv, "will.payload", &g->will_payload, &g->will_payload_len);
        JS_FreeValue(ctx, pv);
        if (rc < 0)
            return -1;
        if (g->will_payload_len > MQTTK_MAX_STR_LEN) {
            JS_ThrowRangeError(ctx, "MQTT: will.payload exceeds 65535 bytes");
            return -1;
        }
    }
    return 0;
}

static JSValue dyn_mqtt_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    dyn_mqtt_t* g;
    JSValueConst opt = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValueConst url_arg = JS_UNDEFINED;
    char* url_str = NULL;
    int port_seen = 0, tls_seen = 0, clean_seen = 0;
    int pv_seen = 0, ka_seen = 0, ct_seen = 0, mp_seen = 0;
    int64_t port_i = 0, pv_i = 0, ka_i = 0, ct_i = 0, mp_i = 0;
    int clean_b = 1;

    if (argc > 0 && JS_IsString(argv[0])) {
        url_arg = argv[0];
        opt = argc > 1 ? argv[1] : JS_UNDEFINED;
        if (!JS_IsUndefined(opt) && !JS_IsObject(opt))
            return JS_ThrowTypeError(ctx, "MQTT: expects an options object after url");
    } else if (argc > 0 && !JS_IsUndefined(opt) && !JS_IsObject(opt)) {
        return JS_ThrowTypeError(ctx, "MQTT: expects an options object or url");
    }

    g = (dyn_mqtt_t*)calloc(1, sizeof(*g));
    if (!g)
        return JS_ThrowOutOfMemory(ctx);
    g->ctx = ctx;
    g->rt = JS_GetRuntime(ctx);
    g->fd = -1;
    g->state = MQTT_ST_IDLE;
    g->port = MQTTK_DEFAULT_PORT;
    g->protocol_version = MQTTK_VER_50;
    g->clean = 1u;
    g->keep_alive = MQTT_DEFAULT_KEEPALIVE;
    g->max_pkt_bytes = MQTT_DEFAULT_MAX_PKT;
    g->connect_timeout_ms = MQTT_DEFAULT_CONNECT_MS;
    g->next_pkt_id = 1u;
    g->connect_resolve = JS_UNDEFINED;
    g->connect_reject = JS_UNDEFINED;
    g->self = JS_UNDEFINED;
    mqttk_buf_init(&g->obuf);

    if (!JS_IsUndefined(url_arg)) {
        size_t ulen = 0;
        const char* s = JS_ToCStringLen(ctx, &ulen, url_arg);
        if (!s) {
            dyn_mqtt_dispose(g);
            return JS_EXCEPTION;
        }
        if (memchr(s, 0, ulen)) {
            JS_FreeCString(ctx, s);
            dyn_mqtt_dispose(g);
            return JS_ThrowTypeError(ctx, "MQTT: url contains a NUL byte");
        }
        url_str = (char*)malloc(ulen + 1u);
        if (!url_str) {
            JS_FreeCString(ctx, s);
            dyn_mqtt_dispose(g);
            return JS_ThrowOutOfMemory(ctx);
        }
        memcpy(url_str, s, ulen + 1u);
        JS_FreeCString(ctx, s);
    }

    if (JS_IsObject(opt)) {
        char* opt_url = NULL;
        JSValue pw_v, will_v;

        if (dyn_opts_strict(ctx, opt, mqtt_ctor_keys, (int)countof(mqtt_ctor_keys)))
            goto fail;
        if (mqtt_opt_str(ctx, opt, "url", &opt_url, NULL) < 0)
            goto fail;
        if (opt_url && url_str) {
            mqtt_free_secret_str(opt_url);
            JS_ThrowTypeError(ctx, "MQTT: url given twice");
            goto fail;
        }
        if (opt_url)
            url_str = opt_url;

        if (mqtt_opt_str(ctx, opt, "host", &g->host, NULL) < 0
            || mqtt_opt_str(ctx, opt, "clientId", &g->client_id, &g->client_id_len) < 0
            || mqtt_opt_str(ctx, opt, "username", &g->username, &g->username_len) < 0)
            goto fail;

        pw_v = JS_GetPropertyStr(ctx, opt, "password");
        if (JS_IsException(pw_v))
            goto fail;
        if (!JS_IsUndefined(pw_v)) {
            int rc = mqtt_copy_bytes_arg(ctx, pw_v, "password", &g->password, &g->password_len);
            JS_FreeValue(ctx, pw_v);
            if (rc < 0)
                goto fail;
        }

        will_v = JS_GetPropertyStr(ctx, opt, "will");
        if (JS_IsException(will_v))
            goto fail;
        if (!JS_IsUndefined(will_v)) {
            int rc = mqtt_parse_will(ctx, will_v, g);
            JS_FreeValue(ctx, will_v);
            if (rc < 0)
                goto fail;
        }

#ifdef CONFIG_TLS
        if (mqtt_opt_str(ctx, opt, "ca", &g->tls_ca, NULL) < 0
            || mqtt_opt_str(ctx, opt, "cert", &g->tls_cert, NULL) < 0
            || mqtt_opt_str(ctx, opt, "key", &g->tls_key, NULL) < 0)
            goto fail;
#else
        {
            char* tmp = NULL;
            if (mqtt_opt_str(ctx, opt, "ca", &tmp, NULL) < 0)
                goto fail;
            if (tmp) {
                free(tmp);
                JS_ThrowTypeError(ctx, "MQTT: ca requires tls: true");
                goto fail;
            }
            if (mqtt_opt_str(ctx, opt, "cert", &tmp, NULL) < 0)
                goto fail;
            if (tmp) {
                free(tmp);
                JS_ThrowTypeError(ctx, "MQTT: cert requires tls: true");
                goto fail;
            }
            if (mqtt_opt_str(ctx, opt, "key", &tmp, NULL) < 0)
                goto fail;
            if (tmp) {
                free(tmp);
                JS_ThrowTypeError(ctx, "MQTT: key requires tls: true");
                goto fail;
            }
        }
#endif

        if (mqtt_opt_bool(ctx, opt, "tls", &g->use_tls, &tls_seen) < 0
            || mqtt_opt_bool(ctx, opt, "insecure", &g->insecure, NULL) < 0
            || mqtt_opt_bool(ctx, opt, "clean", &clean_b, &clean_seen) < 0
            || mqtt_opt_int(ctx, opt, "port", &port_i, &port_seen) < 0
            || mqtt_opt_int(ctx, opt, "protocolVersion", &pv_i, &pv_seen) < 0
            || mqtt_opt_int(ctx, opt, "keepAlive", &ka_i, &ka_seen) < 0
            || mqtt_opt_int(ctx, opt, "connectTimeoutMs", &ct_i, &ct_seen) < 0
            || mqtt_opt_int(ctx, opt, "maxPacketBytes", &mp_i, &mp_seen) < 0)
            goto fail;
    }

    if (url_str) {
        int u_tls = 0, u_has_port = 0;
        char* u_host = NULL;
        char* u_user = NULL;
        size_t u_user_len = 0;
        uint8_t* u_pass = NULL;
        size_t u_pass_len = 0;
        uint16_t u_port = MQTTK_DEFAULT_PORT;
        int rc = mqtt_parse_url(url_str, &u_tls, &u_host, &u_port, &u_has_port,
            &u_user, &u_user_len, &u_pass, &u_pass_len);
        mqtt_free_secret_str(url_str);
        url_str = NULL;
        if (rc < 0) {
            JS_ThrowTypeError(ctx, "MQTT: invalid connection URL");
            goto fail;
        }
        if (!g->host) {
            g->host = u_host;
            u_host = NULL;
        }
        if (!g->username && u_user) {
            g->username = u_user;
            g->username_len = u_user_len;
            u_user = NULL;
        }
        if (!g->password && u_pass) {
            g->password = u_pass;
            g->password_len = u_pass_len;
            u_pass = NULL;
            u_pass_len = 0;
        }
        if (!tls_seen)
            g->use_tls = u_tls;
        if (!port_seen) {
            if (u_has_port)
                g->port = u_port;
            else
                g->port = g->use_tls ? MQTTK_DEFAULT_TLS_PORT : MQTTK_DEFAULT_PORT;
        }
        free(u_host);
        free(u_user);
        mqtt_free_secret_buf(u_pass, u_pass_len);
    } else if (!port_seen && g->use_tls) {
        g->port = MQTTK_DEFAULT_TLS_PORT;
    }

    if (port_seen) {
        if (port_i < 1 || port_i > 65535) {
            JS_ThrowRangeError(ctx, "MQTT: port must be 1..65535");
            goto fail;
        }
        g->port = (uint16_t)port_i;
    }
    if (pv_seen) {
        if (pv_i != (int64_t)MQTTK_VER_311 && pv_i != (int64_t)MQTTK_VER_50) {
            JS_ThrowRangeError(ctx, "MQTT: protocolVersion must be 4 or 5");
            goto fail;
        }
        g->protocol_version = (uint8_t)pv_i;
    }
    if (clean_seen)
        g->clean = (uint8_t)(clean_b ? 1u : 0u);
    if (ka_seen) {
        if (ka_i < 0 || ka_i > 65535) {
            JS_ThrowRangeError(ctx, "MQTT: keepAlive must be 0..65535");
            goto fail;
        }
        g->keep_alive = (uint16_t)ka_i;
    }
    if (ct_seen) {
        if (ct_i < 0) {
            JS_ThrowRangeError(ctx, "MQTT: connectTimeoutMs must be >= 0");
            goto fail;
        }
        g->connect_timeout_ms = (uint64_t)ct_i;
    }
    if (mp_seen) {
        if (mp_i < 1024 || mp_i > (int64_t)MQTTK_VBI_MAX) {
            JS_ThrowRangeError(ctx, "MQTT: maxPacketBytes must be 1024..268435455");
            goto fail;
        }
        g->max_pkt_bytes = (uint32_t)mp_i;
    }
    if (g->client_id_len > MQTTK_MAX_STR_LEN) {
        JS_ThrowRangeError(ctx, "MQTT: clientId exceeds 65535 bytes");
        goto fail;
    }
    if (g->username_len > MQTTK_MAX_STR_LEN) {
        JS_ThrowRangeError(ctx, "MQTT: username exceeds 65535 bytes");
        goto fail;
    }
    if (g->password_len > MQTTK_MAX_STR_LEN) {
        JS_ThrowRangeError(ctx, "MQTT: password exceeds 65535 bytes");
        goto fail;
    }
    if (g->protocol_version == MQTTK_VER_311 && g->password && !g->username) {
        JS_ThrowTypeError(ctx, "MQTT: MQTT 3.1.1 requires username when password is set");
        goto fail;
    }

#ifndef CONFIG_TLS
    if (g->use_tls) {
        dyn_mqtt_dispose(g);
        return dyn_tls_missing(ctx, "MQTT", "tls");
    }
#else
    if ((g->tls_ca || g->tls_cert || g->tls_key) && !g->use_tls) {
        JS_ThrowTypeError(ctx, "MQTT: ca/cert/key require tls: true");
        goto fail;
    }
#endif

    return dyn_res_wrap(ctx, new_target, dyn_mqtt_class_id, g, dyn_mqtt_dispose);

fail:
    mqtt_free_secret_str(url_str);
    dyn_mqtt_dispose(g);
    return JS_EXCEPTION;
}

static JSValue mqtt_reject_promise(JSContext* ctx, const char* msg, const char* code, uint8_t rc)
{
    JSValue fns[2];
    JSValue p = JS_NewPromiseCapability(ctx, fns);
    JSValue err;
    if (JS_IsException(p))
        return JS_EXCEPTION;
    err = mqtt_make_error(ctx, msg, code, rc);
    if (JS_IsException(err)) {
        JS_FreeValue(ctx, fns[0]);
        JS_FreeValue(ctx, fns[1]);
        JS_FreeValue(ctx, p);
        return JS_EXCEPTION;
    }
    mqtt_call_fn1(ctx, fns[1], err);
    JS_FreeValue(ctx, err);
    JS_FreeValue(ctx, fns[0]);
    JS_FreeValue(ctx, fns[1]);
    return p;
}

static JSValue mqtt_resolve_promise(JSContext* ctx, JSValueConst val)
{
    JSValue fns[2];
    JSValue p = JS_NewPromiseCapability(ctx, fns);
    if (JS_IsException(p))
        return JS_EXCEPTION;
    mqtt_call_fn1(ctx, fns[0], val);
    JS_FreeValue(ctx, fns[0]);
    JS_FreeValue(ctx, fns[1]);
    return p;
}

static JSValue dyn_mqtt_connect(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_mqtt_t* g = (dyn_mqtt_t*)dyn_res_native(ctx, this_val, dyn_mqtt_class_id);
    JSValue fns[2];
    JSValue p;
    (void)argc;
    (void)argv;

    if (!g)
        return JS_EXCEPTION;
    if (g->state != MQTT_ST_IDLE)
        return mqtt_reject_promise(ctx, "MQTT: client already connected or closed", "STATE", 0);

    g->aio = dyn_net_reactor_acquire(ctx);
    if (!g->aio)
        return dyn_net_throw_no_reactor(ctx, "MQTT");
    g->released = 0;

    p = JS_NewPromiseCapability(ctx, fns);
    if (JS_IsException(p)) {
        g->released = 1;
        dyn_net_reactor_release_rt(g->rt);
        g->aio = NULL;
        return JS_EXCEPTION;
    }

    if (g->connect_timeout_ms > 0)
        g->connect_deadline_ms = dyn_timer_now_ms() + g->connect_timeout_ms;

    g->state = MQTT_ST_TCP_CONNECT;
    g->connect_resolve = fns[0];
    g->connect_reject = fns[1];
    g->connect_pending = 1;

    g->fd = dyn_aio_connect(g->aio, g->host ? g->host : "127.0.0.1", g->port, mqtt_on_connect, g);
    if (g->fd < 0) {
        char m[192];
        snprintf(m, sizeof(m), "MQTT: connect: %s", dyn_errstr(errno));
        mqtt_fail(g, m, "CONNECTION", 0);
        return p;
    }
    if (dyn_net_on_drain(mqtt_tick, g) == 0)
        g->hooked = 1;
    mqtt_hold(ctx, this_val, g);
    return p;
}

static JSValue dyn_mqtt_publish(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_mqtt_t* g = (dyn_mqtt_t*)dyn_res_native(ctx, this_val, dyn_mqtt_class_id);
    const char* topic = NULL;
    size_t topic_len = 0;
    uint8_t* payload = NULL;
    size_t payload_len = 0;
    int64_t qos = 0;
    int qos_seen = 0;
    int retain = 0;
    int dup = 0;
    char* resp_topic = NULL;
    size_t resp_topic_len = 0;
    char* content_type = NULL;
    size_t content_type_len = 0;
    int64_t msg_expiry = 0;
    int msg_expiry_seen = 0;
    mqttk_publish_t pub;
    uint16_t pid = 0u;
    mqttk_err_t rc;
    JSValue ret = JS_EXCEPTION;

    if (!g)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "MQTT: publish(topic, payload, opts?) requires topic and payload");
    if (!JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "MQTT: topic must be a string");
    g->cb_depth++;
    topic = JS_ToCStringLen(ctx, &topic_len, argv[0]);
    if (!topic)
        goto cleanup;
    if (!mqttk_topic_name_valid(topic, topic_len)) {
        JS_ThrowTypeError(ctx, "MQTT: invalid topic name");
        goto cleanup;
    }
    if (mqtt_copy_bytes_arg(ctx, argv[1], "payload", &payload, &payload_len) < 0)
        goto cleanup;
    if (argc > 2 && !JS_IsUndefined(argv[2])) {
        if (!JS_IsObject(argv[2])) {
            JS_ThrowTypeError(ctx, "MQTT: publish options must be an object");
            goto cleanup;
        }
        if (dyn_opts_strict(ctx, argv[2], mqtt_pub_keys, (int)countof(mqtt_pub_keys)))
            goto cleanup;
        if (mqtt_opt_int(ctx, argv[2], "qos", &qos, &qos_seen) < 0
            || mqtt_opt_bool(ctx, argv[2], "retain", &retain, NULL) < 0
            || mqtt_opt_bool(ctx, argv[2], "dup", &dup, NULL) < 0
            || mqtt_opt_str(ctx, argv[2], "responseTopic", &resp_topic, &resp_topic_len) < 0
            || mqtt_opt_str(ctx, argv[2], "contentType", &content_type, &content_type_len) < 0
            || mqtt_opt_int(ctx, argv[2], "messageExpiry", &msg_expiry, &msg_expiry_seen) < 0)
            goto cleanup;
        if (qos_seen && (qos < 0 || qos > 2)) {
            JS_ThrowRangeError(ctx, "MQTT: qos must be 0, 1, or 2");
            goto cleanup;
        }
        if (qos == 0 && dup) {
            JS_ThrowTypeError(ctx, "MQTT: dup cannot be true for QoS 0");
            goto cleanup;
        }
        if (resp_topic && !mqttk_topic_name_valid(resp_topic, resp_topic_len)) {
            JS_ThrowTypeError(ctx, "MQTT: invalid responseTopic");
            goto cleanup;
        }
        if (msg_expiry_seen && (msg_expiry < 0 || msg_expiry > (int64_t)UINT32_MAX)) {
            JS_ThrowRangeError(ctx, "MQTT: messageExpiry must be 0..4294967295");
            goto cleanup;
        }
    }

    if (g->closing || g->state != MQTT_ST_CONNECTED) {
        ret = mqtt_reject_promise(ctx, "MQTT: not connected", "NOT_CONNECTED", 0);
        goto cleanup;
    }

    if (qos > 0) {
        pid = mqtt_alloc_pkt_id(g);
        if (pid == 0u) {
            ret = mqtt_reject_promise(ctx, "MQTT: no free packet IDs", "LIMIT", 0);
            goto cleanup;
        }
    }

    memset(&pub, 0, sizeof(pub));
    pub.topic = topic;
    pub.topic_len = topic_len;
    pub.payload = payload;
    pub.payload_len = payload_len;
    pub.qos = (uint8_t)qos;
    pub.retain = (uint8_t)(retain ? 1u : 0u);
    pub.dup = (uint8_t)(dup ? 1u : 0u);
    pub.packet_id = pid;
    pub.response_topic = resp_topic;
    pub.response_topic_len = resp_topic_len;
    pub.content_type = content_type;
    pub.content_type_len = content_type_len;
    pub.message_expiry = (uint32_t)msg_expiry;
    pub.has_message_expiry = (uint8_t)(msg_expiry_seen ? 1u : 0u);

    {
        size_t mark = g->obuf.len;
        size_t pkt_len;
        rc = mqttk_encode_publish(&g->obuf, g->protocol_version, &pub);
        if (rc != MQTTK_OK) {
            g->obuf.len = mark;
            ret = mqtt_reject_promise(ctx, "MQTT: failed to encode PUBLISH", "PROTOCOL", 0);
            goto cleanup;
        }
        pkt_len = g->obuf.len - mark;
        if (g->server_max_pkt > 0u && pkt_len > (size_t)g->server_max_pkt) {
            g->obuf.len = mark;
            ret = mqtt_reject_promise(ctx, "MQTT: packet exceeds server Maximum Packet Size", "PACKET_TOO_LARGE", 0);
            goto cleanup;
        }
        if (pkt_len > (size_t)g->max_pkt_bytes) {
            g->obuf.len = mark;
            ret = mqtt_reject_promise(ctx, "MQTT: packet exceeds maxPacketBytes", "LIMIT", 0);
            goto cleanup;
        }
        if (mqtt_out_over_cap(g)) {
            g->obuf.len = mark;
            ret = mqtt_reject_promise(ctx, "MQTT: outbound write buffer limit exceeded", "BACKPRESSURE", 0);
            goto cleanup;
        }

        if (qos == 0) {
            if (mqtt_flush_soon(g) < 0) {
                mqtt_fail(g, "MQTT: failed to send PUBLISH", "CONNECTION", 0);
                ret = mqtt_reject_promise(ctx, "MQTT: failed to send PUBLISH", "CONNECTION", 0);
            } else {
                ret = mqtt_resolve_promise(ctx, JS_UNDEFINED);
            }
        } else {
            JSValue fns[2];
            JSValue p = JS_NewPromiseCapability(ctx, fns);
            if (JS_IsException(p)) {
                g->obuf.len = mark;
                goto cleanup;
            }
            if (mqtt_inflight_add(g, pid,
                    qos == 1 ? MQTT_OP_PUB_QOS1 : MQTT_OP_PUB_QOS2_REC, fns[0], fns[1])
                < 0) {
                g->obuf.len = mark;
                JS_FreeValue(ctx, fns[0]);
                JS_FreeValue(ctx, fns[1]);
                JS_FreeValue(ctx, p);
                ret = mqtt_reject_promise(ctx, "MQTT: too many in-flight packets", "LIMIT", 0);
                goto cleanup;
            }
            if (mqtt_flush_soon(g) < 0) {
                mqtt_fail(g, "MQTT: failed to send PUBLISH", "CONNECTION", 0);
                ret = p;
                goto cleanup;
            }
            mqtt_hold(ctx, this_val, g);
            ret = p;
        }
    }

cleanup:
    if (topic)
        JS_FreeCString(ctx, topic);
    free(payload);
    free(resp_topic);
    free(content_type);
    mqtt_cb_exit(g);
    return ret;
}

static void mqtt_free_filters(JSContext* ctx, const char** strs, size_t* lens, size_t n)
{
    size_t i;
    if (strs) {
        for (i = 0; i < n; i++) {
            if (strs[i])
                JS_FreeCString(ctx, strs[i]);
        }
        free(strs);
    }
    free(lens);
}

static int mqtt_collect_filters(JSContext* ctx, JSValueConst arg, const char*** out_strs, size_t** out_lens, size_t* out_n)
{
    *out_strs = NULL;
    *out_lens = NULL;
    *out_n = 0;

    if (JS_IsString(arg)) {
        size_t slen = 0;
        const char* s = JS_ToCStringLen(ctx, &slen, arg);
        const char** strs;
        size_t* lens;
        if (!s)
            return -1;
        if (!mqttk_topic_filter_valid(s, slen)) {
            JS_FreeCString(ctx, s);
            JS_ThrowTypeError(ctx, "MQTT: invalid topic filter");
            return -1;
        }
        strs = (const char**)malloc(sizeof(*strs));
        lens = (size_t*)malloc(sizeof(*lens));
        if (!strs || !lens) {
            free(strs);
            free(lens);
            JS_FreeCString(ctx, s);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        strs[0] = s;
        lens[0] = slen;
        *out_strs = strs;
        *out_lens = lens;
        *out_n = 1u;
        return 0;
    }

    if (JS_IsArray(ctx, arg)) {
        JSValue* fvals = NULL;
        uint32_t fcnt = 0;
        int is_fast = JS_GetFastArray(ctx, arg, &fvals, &fcnt);
        int64_t len = (int64_t)fcnt;
        size_t n, i;
        const char** strs;
        size_t* lens;

        if (!is_fast && dyn_js_len(ctx, arg, &len) < 0)
            return -1;
        if (len <= 0 || len > 1024) {
            JS_ThrowRangeError(ctx, "MQTT: filter list must have 1..1024 entries");
            return -1;
        }
        n = (size_t)len;
        strs = (const char**)calloc(n, sizeof(*strs));
        lens = (size_t*)calloc(n, sizeof(*lens));
        if (!strs || !lens) {
            free(strs);
            free(lens);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        for (i = 0; i < n; i++) {
            JSValue v = is_fast ? fvals[i] : JS_GetPropertyUint32(ctx, arg, (uint32_t)i);
            const char* s;
            size_t slen = 0;
            if (!is_fast && JS_IsException(v))
                goto arr_fail;
            if (!JS_IsString(v)) {
                if (!is_fast)
                    JS_FreeValue(ctx, v);
                JS_ThrowTypeError(ctx, "MQTT: topic filter must be a string");
                goto arr_fail;
            }
            s = JS_ToCStringLen(ctx, &slen, v);
            if (!is_fast)
                JS_FreeValue(ctx, v);
            if (!s)
                goto arr_fail;
            if (!mqttk_topic_filter_valid(s, slen)) {
                JS_FreeCString(ctx, s);
                JS_ThrowTypeError(ctx, "MQTT: invalid topic filter");
                goto arr_fail;
            }
            strs[i] = s;
            lens[i] = slen;
        }
        *out_strs = strs;
        *out_lens = lens;
        *out_n = n;
        return 0;

    arr_fail:
        mqtt_free_filters(ctx, strs, lens, n);
        return -1;
    }

    JS_ThrowTypeError(ctx, "MQTT: filter must be a string or array of strings");
    return -1;
}

static JSValue dyn_mqtt_subscribe(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_mqtt_t* g = (dyn_mqtt_t*)dyn_res_native(ctx, this_val, dyn_mqtt_class_id);
    const char** strs = NULL;
    size_t* lens = NULL;
    size_t n = 0, i;
    int64_t qos = 0;
    int qos_seen = 0;
    mqttk_sub_t* subs = NULL;
    uint16_t pid;
    JSValue fns[2];
    JSValue p;
    JSValue ret = JS_EXCEPTION;

    if (!g)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "MQTT: subscribe(filter, opts?) requires a filter");
    g->cb_depth++;
    if (mqtt_collect_filters(ctx, argv[0], &strs, &lens, &n) < 0)
        goto cleanup;

    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        if (!JS_IsObject(argv[1])) {
            JS_ThrowTypeError(ctx, "MQTT: subscribe options must be an object");
            goto cleanup;
        }
        if (dyn_opts_strict(ctx, argv[1], mqtt_sub_keys, (int)countof(mqtt_sub_keys)))
            goto cleanup;
        if (mqtt_opt_int(ctx, argv[1], "qos", &qos, &qos_seen) < 0)
            goto cleanup;
        if (qos_seen && (qos < 0 || qos > 2)) {
            JS_ThrowRangeError(ctx, "MQTT: qos must be 0, 1, or 2");
            goto cleanup;
        }
    }

    if (g->closing || g->state != MQTT_ST_CONNECTED) {
        ret = mqtt_reject_promise(ctx, "MQTT: not connected", "NOT_CONNECTED", 0);
        goto cleanup;
    }

    subs = (mqttk_sub_t*)calloc(n, sizeof(*subs));
    if (!subs) {
        JS_ThrowOutOfMemory(ctx);
        goto cleanup;
    }
    for (i = 0; i < n; i++) {
        mqttk_sub_t* s = &subs[i];
        s->filter = strs[i];
        s->filter_len = lens[i];
        s->qos = (uint8_t)qos;
    }

    pid = mqtt_alloc_pkt_id(g);
    if (pid == 0u) {
        ret = mqtt_reject_promise(ctx, "MQTT: no free packet IDs", "LIMIT", 0);
        goto cleanup;
    }

    {
        size_t mark = g->obuf.len;
        if (mqttk_encode_subscribe(&g->obuf, g->protocol_version, pid, subs, n) != MQTTK_OK) {
            g->obuf.len = mark;
            ret = mqtt_reject_promise(ctx, "MQTT: failed to encode SUBSCRIBE", "PROTOCOL", 0);
            goto cleanup;
        }
        if (g->server_max_pkt > 0u && (g->obuf.len - mark) > (size_t)g->server_max_pkt) {
            g->obuf.len = mark;
            ret = mqtt_reject_promise(ctx, "MQTT: packet exceeds server Maximum Packet Size", "PACKET_TOO_LARGE", 0);
            goto cleanup;
        }
        if (mqtt_out_over_cap(g)) {
            g->obuf.len = mark;
            ret = mqtt_reject_promise(ctx, "MQTT: outbound write buffer limit exceeded", "BACKPRESSURE", 0);
            goto cleanup;
        }

        p = JS_NewPromiseCapability(ctx, fns);
        if (JS_IsException(p)) {
            g->obuf.len = mark;
            goto cleanup;
        }
        if (mqtt_inflight_add(g, pid, MQTT_OP_SUB, fns[0], fns[1]) < 0) {
            g->obuf.len = mark;
            JS_FreeValue(ctx, fns[0]);
            JS_FreeValue(ctx, fns[1]);
            JS_FreeValue(ctx, p);
            ret = mqtt_reject_promise(ctx, "MQTT: too many in-flight packets", "LIMIT", 0);
            goto cleanup;
        }
        if (mqtt_flush_soon(g) < 0) {
            mqtt_fail(g, "MQTT: failed to send SUBSCRIBE", "CONNECTION", 0);
            ret = p;
            goto cleanup;
        }
        mqtt_hold(ctx, this_val, g);
        ret = p;
    }

cleanup:
    free(subs);
    mqtt_free_filters(ctx, strs, lens, n);
    mqtt_cb_exit(g);
    return ret;
}

static JSValue dyn_mqtt_unsubscribe(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_mqtt_t* g = (dyn_mqtt_t*)dyn_res_native(ctx, this_val, dyn_mqtt_class_id);
    const char** strs = NULL;
    size_t* lens = NULL;
    size_t n = 0, i;
    mqttk_str_t* flts = NULL;
    uint16_t pid;
    JSValue fns[2];
    JSValue p;
    JSValue ret = JS_EXCEPTION;

    if (!g)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "MQTT: unsubscribe(filter) requires a filter");
    g->cb_depth++;
    if (mqtt_collect_filters(ctx, argv[0], &strs, &lens, &n) < 0)
        goto cleanup;

    if (g->closing || g->state != MQTT_ST_CONNECTED) {
        ret = mqtt_reject_promise(ctx, "MQTT: not connected", "NOT_CONNECTED", 0);
        goto cleanup;
    }

    flts = (mqttk_str_t*)calloc(n, sizeof(*flts));
    if (!flts) {
        JS_ThrowOutOfMemory(ctx);
        goto cleanup;
    }
    for (i = 0; i < n; i++) {
        mqttk_str_t* f = &flts[i];
        f->p = strs[i];
        f->len = lens[i];
    }

    pid = mqtt_alloc_pkt_id(g);
    if (pid == 0u) {
        ret = mqtt_reject_promise(ctx, "MQTT: no free packet IDs", "LIMIT", 0);
        goto cleanup;
    }

    {
        size_t mark = g->obuf.len;
        if (mqttk_encode_unsubscribe(&g->obuf, g->protocol_version, pid, flts, n) != MQTTK_OK) {
            g->obuf.len = mark;
            ret = mqtt_reject_promise(ctx, "MQTT: failed to encode UNSUBSCRIBE", "PROTOCOL", 0);
            goto cleanup;
        }
        if (g->server_max_pkt > 0u && (g->obuf.len - mark) > (size_t)g->server_max_pkt) {
            g->obuf.len = mark;
            ret = mqtt_reject_promise(ctx, "MQTT: packet exceeds server Maximum Packet Size", "PACKET_TOO_LARGE", 0);
            goto cleanup;
        }
        if (mqtt_out_over_cap(g)) {
            g->obuf.len = mark;
            ret = mqtt_reject_promise(ctx, "MQTT: outbound write buffer limit exceeded", "BACKPRESSURE", 0);
            goto cleanup;
        }

        p = JS_NewPromiseCapability(ctx, fns);
        if (JS_IsException(p)) {
            g->obuf.len = mark;
            goto cleanup;
        }
        if (mqtt_inflight_add(g, pid, MQTT_OP_UNSUB, fns[0], fns[1]) < 0) {
            g->obuf.len = mark;
            JS_FreeValue(ctx, fns[0]);
            JS_FreeValue(ctx, fns[1]);
            JS_FreeValue(ctx, p);
            ret = mqtt_reject_promise(ctx, "MQTT: too many in-flight packets", "LIMIT", 0);
            goto cleanup;
        }
        if (mqtt_flush_soon(g) < 0) {
            mqtt_fail(g, "MQTT: failed to send UNSUBSCRIBE", "CONNECTION", 0);
            ret = p;
            goto cleanup;
        }
        mqtt_hold(ctx, this_val, g);
        ret = p;
    }

cleanup:
    free(flts);
    mqtt_free_filters(ctx, strs, lens, n);
    mqtt_cb_exit(g);
    return ret;
}

static JSValue dyn_mqtt_ping(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_mqtt_t* g = (dyn_mqtt_t*)dyn_res_native(ctx, this_val, dyn_mqtt_class_id);
    JSValue fns[2];
    JSValue p;
    (void)argc;
    (void)argv;

    if (!g)
        return JS_EXCEPTION;
    if (g->state != MQTT_ST_CONNECTED)
        return mqtt_reject_promise(ctx, "MQTT: not connected", "NOT_CONNECTED", 0);
    if (g->n_pings >= MQTT_MAX_PINGS)
        return mqtt_reject_promise(ctx, "MQTT: too many pending pings", "LIMIT", 0);

    if (g->n_pings == g->cap_pings) {
        size_t ncap = g->cap_pings ? g->cap_pings * 2u : 8u;
        dyn_mqtt_ping_t* np;
        if (ncap > MQTT_MAX_PINGS)
            ncap = MQTT_MAX_PINGS;
        np = (dyn_mqtt_ping_t*)realloc(g->pings, ncap * sizeof(*np));
        if (!np)
            return JS_ThrowOutOfMemory(ctx);
        g->pings = np;
        g->cap_pings = ncap;
    }

    {
        size_t mark = g->obuf.len;
        if (mqttk_encode_pingreq(&g->obuf) != MQTTK_OK) {
            g->obuf.len = mark;
            return mqtt_reject_promise(ctx, "MQTT: failed to encode PINGREQ", "PROTOCOL", 0);
        }
        if (mqtt_out_over_cap(g)) {
            g->obuf.len = mark;
            return mqtt_reject_promise(ctx, "MQTT: outbound write buffer limit exceeded", "BACKPRESSURE", 0);
        }

        p = JS_NewPromiseCapability(ctx, fns);
        if (JS_IsException(p)) {
            g->obuf.len = mark;
            return JS_EXCEPTION;
        }
        g->pings[g->n_pings].resolve = fns[0];
        g->pings[g->n_pings].reject = fns[1];
        g->n_pings++;

        if (mqtt_flush(g) < 0) {
            mqtt_fail(g, "MQTT: failed to send PINGREQ", "CONNECTION", 0);
            return p;
        }
    }
    mqtt_hold(ctx, this_val, g);
    return p;
}

static JSValue dyn_mqtt_disconnect(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_mqtt_t* g = (dyn_mqtt_t*)dyn_res_native(ctx, this_val, dyn_mqtt_class_id);
    int32_t rc = 0;

    if (!g)
        return JS_EXCEPTION;
    if (argc > 0 && !JS_IsUndefined(argv[0])) {
        double d = 0;
        if (!JS_IsNumber(argv[0]))
            return JS_ThrowTypeError(ctx, "MQTT: reasonCode must be a number");
        if (JS_ToFloat64(ctx, &d, argv[0]) < 0)
            return JS_EXCEPTION;
        if (!isfinite(d) || d < 0 || d > 255 || trunc(d) != d)
            return JS_ThrowRangeError(ctx, "MQTT: reasonCode must be 0..255");
        rc = (int32_t)d;
    }

    if (g->state == MQTT_ST_CONNECTED && g->fd >= 0 && g->aio) {
        if (mqttk_encode_disconnect(&g->obuf, g->protocol_version, (uint8_t)rc) == MQTTK_OK)
            (void)mqtt_flush(g);
    }
    if (g->state != MQTT_ST_DEAD) {
        g->cb_depth++;
        g->state = MQTT_ST_DEAD;
        mqtt_close_transport(g);
        mqtt_reject_all(g, "MQTT: disconnected", "CLOSED", (uint8_t)rc);
        mqtt_emit(g, MQTT_EV_CLOSE, JS_UNDEFINED);
        if (!g->closing)
            mqtt_release_if_idle(g);
        mqtt_cb_exit(g);
    }
    return mqtt_resolve_promise(ctx, JS_UNDEFINED);
}

static int mqtt_event_id(JSContext* ctx, JSValueConst v)
{
    const char* s;
    size_t len = 0;
    int ev = -1;
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "MQTT: event name must be a string");
        return -1;
    }
    s = JS_ToCStringLen(ctx, &len, v);
    if (!s)
        return -1;
    if (len == 7u && memcmp(s, "message", 7u) == 0)
        ev = MQTT_EV_MESSAGE;
    else if (len == 5u && memcmp(s, "error", 5u) == 0)
        ev = MQTT_EV_ERROR;
    else if (len == 5u && memcmp(s, "close", 5u) == 0)
        ev = MQTT_EV_CLOSE;
    JS_FreeCString(ctx, s);
    if (ev < 0)
        JS_ThrowTypeError(ctx, "MQTT: unknown event (expected 'message', 'error', or 'close')");
    return ev;
}

static JSValue dyn_mqtt_on(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_mqtt_t* g = (dyn_mqtt_t*)dyn_res_native(ctx, this_val, dyn_mqtt_class_id);
    int ev;
    if (!g)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "MQTT: on(event, handler) requires 2 arguments");
    ev = mqtt_event_id(ctx, argv[0]);
    if (ev < 0)
        return JS_EXCEPTION;
    if (!JS_IsFunction(ctx, argv[1]))
        return JS_ThrowTypeError(ctx, "MQTT: event handler must be a function");

    if (g->n_listeners[ev] == g->cap_listeners[ev]) {
        size_t ncap = g->cap_listeners[ev] ? g->cap_listeners[ev] * 2u : 4u;
        JSValue* np = (JSValue*)realloc(g->listeners[ev], ncap * sizeof(*np));
        if (!np)
            return JS_ThrowOutOfMemory(ctx);
        g->listeners[ev] = np;
        g->cap_listeners[ev] = ncap;
    }
    g->listeners[ev][g->n_listeners[ev]++] = JS_DupValue(ctx, argv[1]);
    if (mqtt_should_hold(g))
        mqtt_hold(ctx, this_val, g);
    return JS_DupValue(ctx, this_val);
}

static JSValue dyn_mqtt_off(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_mqtt_t* g = (dyn_mqtt_t*)dyn_res_native(ctx, this_val, dyn_mqtt_class_id);
    int ev;
    size_t i;

    if (!g)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "MQTT: off(event, handler?) requires event name");
    ev = mqtt_event_id(ctx, argv[0]);
    if (ev < 0)
        return JS_EXCEPTION;

    if (argc < 2 || JS_IsUndefined(argv[1])) {
        JSValue* list = g->listeners[ev];
        size_t n = g->n_listeners[ev];
        g->n_listeners[ev] = 0;
        for (i = 0; i < n; i++)
            JS_FreeValue(ctx, list[i]);
    } else {
        JSValue* list = g->listeners[ev];
        size_t n = g->n_listeners[ev];
        for (i = 0; i < n; i++) {
            if (JS_StrictEq(ctx, list[i], argv[1])) {
                JS_FreeValue(ctx, list[i]);
                if (i + 1u < n)
                    memmove(&list[i], &list[i + 1u], (n - i - 1u) * sizeof(JSValue));
                g->n_listeners[ev] = n - 1u;
                break;
            }
        }
    }
    mqtt_release_if_idle(g);
    return JS_DupValue(ctx, this_val);
}

static JSValue dyn_mqtt_get_connected(JSContext* ctx, JSValueConst this_val)
{
    dyn_mqtt_t* g = (dyn_mqtt_t*)dyn_res_peek(this_val, dyn_mqtt_class_id);
    return JS_NewBool(ctx, g && g->state == MQTT_ST_CONNECTED);
}

static JSValue dyn_mqtt_get_client_id(JSContext* ctx, JSValueConst this_val)
{
    dyn_mqtt_t* g = (dyn_mqtt_t*)dyn_res_peek(this_val, dyn_mqtt_class_id);
    if (!g || !g->client_id)
        return JS_NewStringLen(ctx, "", 0);
    return JS_NewStringLen(ctx, g->client_id, g->client_id_len);
}

static JSValue dyn_mqtt_get_protocol_version(JSContext* ctx, JSValueConst this_val)
{
    dyn_mqtt_t* g = (dyn_mqtt_t*)dyn_res_peek(this_val, dyn_mqtt_class_id);
    return JS_NewUint32(ctx, g ? g->protocol_version : 0u);
}

static JSValue dyn_mqtt_topic_match(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* f;
    const char* t;
    size_t flen = 0, tlen = 0;
    int matched;
    (void)this_val;

    if (argc < 2 || !JS_IsString(argv[0]) || !JS_IsString(argv[1]))
        return JS_ThrowTypeError(ctx, "MQTT: topicMatch(filter, topic) requires two strings");
    f = JS_ToCStringLen(ctx, &flen, argv[0]);
    if (!f)
        return JS_EXCEPTION;
    t = JS_ToCStringLen(ctx, &tlen, argv[1]);
    if (!t) {
        JS_FreeCString(ctx, f);
        return JS_EXCEPTION;
    }
    matched = mqttk_topic_match(f, flen, t, tlen);
    JS_FreeCString(ctx, f);
    JS_FreeCString(ctx, t);
    return JS_NewBool(ctx, matched);
}

static JSValue dyn_mqtt_is_valid_topic(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* s;
    size_t slen = 0;
    int ok;
    (void)this_val;

    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "MQTT: isValidTopic(topic) requires a string");
    s = JS_ToCStringLen(ctx, &slen, argv[0]);
    if (!s)
        return JS_EXCEPTION;
    ok = mqttk_topic_name_valid(s, slen);
    JS_FreeCString(ctx, s);
    return JS_NewBool(ctx, ok);
}

static JSValue dyn_mqtt_is_valid_filter(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* s;
    size_t slen = 0;
    int ok;
    (void)this_val;

    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "MQTT: isValidFilter(filter) requires a string");
    s = JS_ToCStringLen(ctx, &slen, argv[0]);
    if (!s)
        return JS_EXCEPTION;
    ok = mqttk_topic_filter_valid(s, slen);
    JS_FreeCString(ctx, s);
    return JS_NewBool(ctx, ok);
}

static const JSClassDef dyn_mqtt_class = {
    "MQTTClient",
    .finalizer = dyn_mqtt_finalizer,
    .gc_mark = dyn_mqtt_gc_mark,
};

static const JSCFunctionListEntry dyn_mqtt_proto[] = {
    JS_CFUNC_DEF("connect", 0, dyn_mqtt_connect),
    JS_CFUNC_DEF("publish", 2, dyn_mqtt_publish),
    JS_CFUNC_DEF("subscribe", 1, dyn_mqtt_subscribe),
    JS_CFUNC_DEF("unsubscribe", 1, dyn_mqtt_unsubscribe),
    JS_CFUNC_DEF("ping", 0, dyn_mqtt_ping),
    JS_CFUNC_DEF("disconnect", 0, dyn_mqtt_disconnect),
    JS_CFUNC_DEF("on", 2, dyn_mqtt_on),
    JS_CFUNC_DEF("off", 1, dyn_mqtt_off),
    JS_CGETSET_DEF("connected", dyn_mqtt_get_connected, NULL),
    JS_CGETSET_DEF("clientId", dyn_mqtt_get_client_id, NULL),
    JS_CGETSET_DEF("protocolVersion", dyn_mqtt_get_protocol_version, NULL),
};

static const JSCFunctionListEntry dyn_mqtt_funcs[] = {
    JS_CFUNC_DEF("topicMatch", 2, dyn_mqtt_topic_match),
    JS_CFUNC_DEF("isValidTopic", 1, dyn_mqtt_is_valid_topic),
    JS_CFUNC_DEF("isValidFilter", 1, dyn_mqtt_is_valid_filter),
};

static int dyn_mqtt_register(JSContext* ctx, JSModuleDef* m)
{
    if (dyn_register_class(ctx, m, &dyn_mqtt_class_id, &dyn_mqtt_class,
            dyn_mqtt_proto, countof(dyn_mqtt_proto),
            dyn_mqtt_ctor, "MQTTClient")
        < 0)
        return -1;
    if (mqtt_register_error(ctx, m) < 0)
        return -1;
    if (JS_SetModuleExportList(ctx, m, dyn_mqtt_funcs, countof(dyn_mqtt_funcs)) < 0)
        return -1;
    return 0;
}

int js_nat_init_mqtt(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:mqtt", dyn_mqtt_register);
    if (!m)
        return -1;
    JS_AddModuleExport(ctx, m, "MQTTClient");
    JS_AddModuleExport(ctx, m, "MQTTError");
    JS_AddModuleExportList(ctx, m, dyn_mqtt_funcs, countof(dyn_mqtt_funcs));
    return 0;
}

#endif
