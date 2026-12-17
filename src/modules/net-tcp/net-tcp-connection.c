#include "net-tcp-internal.h"
#include "dyna-libc.h"
#include "dyna-arg.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_NET)

#ifdef CONFIG_TLS
#include <openssl/crypto.h>

#define TCP_TLS_PBUF_CAP 16384u
#define TCP_TLS_MAX_FLUSH 256

static _Thread_local dyn_tcp_conn_t* tcp_tls_flush_pending[TCP_TLS_MAX_FLUSH];
static _Thread_local int tcp_tls_n_flush;

static void tcp_tls_flush_drop(dyn_tcp_conn_t* c)
{
    int i;
    c->tls_flush_queued = 0;
    for (i = 0; i < tcp_tls_n_flush; i++) {
        if (tcp_tls_flush_pending[i] == c) {
            tcp_tls_flush_pending[i] = tcp_tls_flush_pending[tcp_tls_n_flush - 1];
            tcp_tls_n_flush--;
            return;
        }
    }
}

static void tcp_tls_pbuf_clear(dyn_tcp_conn_t* c)
{
    if (c->tls_pbuf && c->tls_pbuf_len > 0) {
        OPENSSL_cleanse(c->tls_pbuf, c->tls_pbuf_len);
        c->tls_pbuf_len = 0;
    }
}

static int tcp_tls_pbuf_flush(dyn_tcp_conn_t* c)
{
    size_t woff = 0, len;
    int rc = 0;
    if (c->tls_flush_queued)
        tcp_tls_flush_drop(c);
    len = c->tls_pbuf_len;
    if (!c->tls_pbuf || len == 0)
        return 0;
    if (c->closed || !c->owner || !c->tls || !c->tls_up) {
        OPENSSL_cleanse(c->tls_pbuf, len);
        c->tls_pbuf_len = 0;
        return 0;
    }
    while (woff < len) {
        int w = dyn_tls_write(c->tls, c->tls_pbuf + woff, len - woff);
        if (w <= 0) {
            rc = -1;
            break;
        }
        woff += (size_t)w;
    }
    OPENSSL_cleanse(c->tls_pbuf, len);
    c->tls_pbuf_len = 0;
    if (rc == 0 && tls_flush(c) != 0)
        rc = -1;
    if (rc == 0 && !c->closed && c->owner && dyn_aio_queued(c->owner->aio, c->fd) > 0)
        c->drain_armed = 1;
    return rc;
}
#endif

static void tcp_frames_clear(JSRuntime* rt, dyn_tcp_conn_t* c)
{
    while (c->fq_len > 0) {
        JSValue v = c->fq[c->fq_head];
        c->fq[c->fq_head] = JS_UNDEFINED;
        c->fq_head = (c->fq_head + 1) % c->fq_cap;
        c->fq_len--;
        JS_FreeValueRT(rt, v);
    }
    c->fq_head = 0;
}

void tcp_conn_release(JSRuntime* rt, dyn_tcp_conn_t* c)
{
    tcp_frames_clear(rt, c);
    free(c->fq);
    dyn_frame_free(c->dec);
#ifdef CONFIG_TLS
    tcp_tls_flush_drop(c);
    if (c->tls_pbuf) {
        OPENSSL_cleanse(c->tls_pbuf, TCP_TLS_PBUF_CAP);
        free(c->tls_pbuf);
        c->tls_pbuf = NULL;
        c->tls_pbuf_len = 0;
    }
    dyn_tls_conn_free(c->tls);
#endif
    free(c);
}

static void tcp_conn_unref(JSContext* ctx, dyn_tcp_conn_t* c)
{
    if (--c->refs == 0) {
        JS_FreeValue(ctx, c->jsobj);
        tcp_conn_release(JS_GetRuntime(ctx), c);
    }
}

#ifdef CONFIG_TLS
static JSValue tcp_tls_flush_job(JSContext* ctx, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)argc;
    (void)argv;
    while (tcp_tls_n_flush > 0) {
        dyn_tcp_conn_t* c = tcp_tls_flush_pending[0];
        JSContext* cctx;
        tcp_tls_flush_drop(c);
        if (c->closed || !c->owner)
            continue;
        cctx = c->owner->ctx;
        c->refs++;
        if (tcp_tls_pbuf_flush(c) < 0 && !c->closed && c->owner)
            tcp_conn_close(c);
        tcp_conn_unref(cctx, c);
    }
    return JS_UNDEFINED;
}

static int tcp_tls_flush_soon(JSContext* ctx, dyn_tcp_conn_t* c)
{
    if (c->tls_pbuf_len == 0 || c->closed || !c->owner || !c->tls || !c->tls_up)
        return 0;
    if (c->tls_pbuf_len >= TCP_TLS_PBUF_CAP)
        return tcp_tls_pbuf_flush(c);
    if (c->tls_flush_queued)
        return 0;
    if (tcp_tls_n_flush >= TCP_TLS_MAX_FLUSH)
        return tcp_tls_pbuf_flush(c);
    if (JS_EnqueueJob(ctx, tcp_tls_flush_job, 0, NULL) < 0) {
        if (JS_HasUncatchableException(ctx)) {
            (void)tcp_tls_pbuf_flush(c);
            return -1;
        }
        dyn_exc_drop(ctx);
        return tcp_tls_pbuf_flush(c);
    }
    c->tls_flush_queued = 1;
    tcp_tls_flush_pending[tcp_tls_n_flush++] = c;
    return 0;
}
#endif

static int tcp_has_tap(dyn_tcp_conn_t* c)
{
    return JS_VALUE_GET_TAG(c->tap) == JS_TAG_OBJECT;
}

static void tcp_tap_call(JSContext* ctx, dyn_tcp_conn_t* c, int kind,
    JSValueConst bytes)
{
    JSValue tap = JS_DupValue(ctx, c->tap);
    JSValueConst a[2] = { JS_NewInt32(ctx, kind), bytes };
    dyn_tcp_t* own = c->owner;
    JSValue r;
    own->in_cb++;
    r = JS_Call(ctx, tap, JS_UNDEFINED, 2, a);
    own->in_cb--;
    JS_FreeValue(ctx, tap);
    dyn_net_handler_result(ctx, r, kind == 0 ? NET_HK_TCP_DATA : kind == 1 ? NET_HK_TCP_DRAIN : NET_HK_TCP_CLOSE);
}

void tcp_conn_drop(JSRuntime* rt, dyn_tcp_conn_t* c)
{
    JSValue tap = c->tap;
#ifdef CONFIG_TLS
    tcp_tls_flush_drop(c);
    tcp_tls_pbuf_clear(c);
#endif
    c->tap = JS_UNDEFINED;
    JS_FreeValueRT(rt, tap);
    tcp_frames_clear(rt, c);
    JS_FreeValueRT(rt, c->jsobj);
    c->jsobj = JS_UNDEFINED;
    if (--c->refs == 0)
        tcp_conn_release(rt, c);
}

void dyn_tcp_conn_finalizer(JSRuntime* rt, JSValue val)
{
    dyn_tcp_conn_t* c = JS_GetOpaque(val, dyn_tcp_conn_class_id);
    (void)rt;
    if (c) {
        JSValue tap = c->tap;
#ifdef CONFIG_TLS
        tcp_tls_flush_drop(c);
        tcp_tls_pbuf_clear(c);
#endif
        c->tap = JS_UNDEFINED;
        JS_FreeValueRT(rt, tap);
        tcp_frames_clear(rt, c);
        c->jsobj = JS_UNDEFINED;
        if (--c->refs == 0)
            tcp_conn_release(rt, c);
    }
}

void tcp_conn_close(dyn_tcp_conn_t* c)
{
    JSContext* ctx;
    dyn_aio_t* aio;
    dyn_tcp_t* own;
    JSValue h;
    int fd;

    if (c->closed)
        return;
    own = c->owner;
    ctx = own->ctx;
    aio = own->aio;
    fd = c->fd;
    h = JS_DupValue(ctx, own->h_close);

    c->closed = 1;
#ifdef CONFIG_TLS
    tcp_tls_flush_drop(c);
    tcp_tls_pbuf_clear(c);
#endif
    tcp_list_unlink(c);
    dyn_aio_close(aio, fd);
    if (tcp_has_tap(c) && !JS_IsUndefined(c->jsobj)) {
        c->refs++;
        tcp_tap_call(ctx, c, 2, JS_UNDEFINED);
        if (tcp_gone(own)) {
            JS_FreeValue(ctx, h);
            tcp_conn_drop(JS_GetRuntime(ctx), c);
            tcp_conn_unref(ctx, c);
            return;
        }
        tcp_conn_unref(ctx, c);
    }
    if (JS_IsFunction(ctx, h) && !JS_IsUndefined(c->jsobj)) {
        JSValueConst a[1] = { c->jsobj };
        own->in_cb++;
        JSValue r = JS_Call(ctx, h, JS_UNDEFINED, 1, a);
        own->in_cb--;
        if (tcp_gone(own)) {
            dyn_net_handler_result(ctx, r, NET_HK_TCP_CLOSE);
            JS_FreeValue(ctx, h);
            tcp_conn_drop(JS_GetRuntime(ctx), c);
            return;
        }
        dyn_net_handler_result(ctx, r, NET_HK_TCP_CLOSE);
    }
    JS_FreeValue(ctx, h);
    tcp_conn_drop(JS_GetRuntime(ctx), c);
    tcp_client_idle(own);
}

void tcp_conn_sent(dyn_aio_t* aio, int res, const uint8_t* buf,
    unsigned len, void* ud)
{
    dyn_tcp_conn_t* c = (dyn_tcp_conn_t*)ud;
    (void)aio;
    (void)buf;
    (void)len;

    if (!c->owner || res < 0 || c->closed || !c->drain_armed)
        return;
    if (dyn_aio_queued(c->owner->aio, c->fd) > 0)
        return;
#ifdef CONFIG_TLS
    if (c->tls_pbuf_len > 0)
        return;
#endif
    c->drain_armed = 0;
    if (tcp_has_tap(c) && !JS_IsUndefined(c->jsobj)) {
        dyn_tcp_t* own = c->owner;
        tcp_tap_call(own->ctx, c, 1, JS_UNDEFINED);
        tcp_gone(own);
        return;
    }
    {
        JSContext* ctx = c->owner->ctx;
        JSValue h = JS_DupValue(ctx, c->owner->h_drain);
        if (JS_IsFunction(ctx, h) && !JS_IsUndefined(c->jsobj)) {
            dyn_tcp_t* own = c->owner;
            JSValueConst a[1] = { c->jsobj };
            own->in_cb++;
            JSValue r = JS_Call(ctx, h, JS_UNDEFINED, 1, a);
            own->in_cb--;
            int gone = tcp_gone(own);
            dyn_net_handler_result(ctx, r, NET_HK_TCP_DRAIN);
            if (gone) {
                JS_FreeValue(ctx, h);
                return;
            }
        }
        JS_FreeValue(ctx, h);
    }
}

JSValue dyn_tcp_conn_buffered(JSContext* ctx, JSValueConst this_val)
{
    dyn_tcp_conn_t* c = JS_GetOpaque(this_val, dyn_tcp_conn_class_id);
    size_t queued;
    if (!c || c->closed || !c->owner)
        return JS_NewInt64(ctx, 0);
    queued = dyn_aio_queued(c->owner->aio, c->fd);
#ifdef CONFIG_TLS
    queued += c->tls_pbuf_len;
#endif
    return JS_NewInt64(ctx, (int64_t)queued);
}

static int tcp_conn_write_raw(JSContext* ctx, dyn_tcp_conn_t* c, const uint8_t* p, size_t len)
{
    int rc;
    if (!c || c->closed) {
        JS_ThrowTypeError(ctx, "TCPConn: connection is closed");
        return -1;
    }
    if (c->hwm) {
        size_t queued = (size_t)dyn_aio_queued(c->owner->aio, c->fd);
#ifdef CONFIG_TLS
        queued += c->tls_pbuf_len;
#endif
        if (queued > c->hwm || len > c->hwm - queued) {
            JS_ThrowTypeError(ctx,
                "TCPConn: write refused: %llu bytes queued + %llu more "
                "exceeds the high-water mark (%llu); wait for drain",
                (unsigned long long)queued, (unsigned long long)len,
                (unsigned long long)c->hwm);
            return -1;
        }
    }
#ifdef CONFIG_TLS
    if (c->tls) {
        if (!c->tls_up) {
            JS_ThrowTypeError(ctx,
                "TCPConn: write before the TLS handshake completed "
                "-- write from the connect handler");
            return -1;
        }
        if (len == 0)
            return 0;
        if (len < TCP_TLS_PBUF_CAP) {
            if (!c->tls_pbuf) {
                c->tls_pbuf = (uint8_t*)malloc(TCP_TLS_PBUF_CAP);
                if (!c->tls_pbuf) {
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
            }
            if (c->tls_pbuf_len > 0 && len > TCP_TLS_PBUF_CAP - c->tls_pbuf_len) {
                if (tcp_tls_pbuf_flush(c) < 0) {
                    if (!c->closed && c->owner)
                        tcp_conn_close(c);
                    JS_ThrowInternalError(ctx, "TCPConn: send failed");
                    return -1;
                }
                if (c->closed || !c->owner) {
                    JS_ThrowTypeError(ctx, "TCPConn: connection is closed");
                    return -1;
                }
            }
            memcpy(c->tls_pbuf + c->tls_pbuf_len, p, len);
            c->tls_pbuf_len += len;
            if (c->tls_pbuf_len >= TCP_TLS_PBUF_CAP)
                rc = tcp_tls_pbuf_flush(c);
            else
                rc = tcp_tls_flush_soon(ctx, c);
            if (rc < 0 && !c->closed && c->owner)
                tcp_conn_close(c);
        } else {
            if (c->tls_pbuf_len > 0) {
                if (tcp_tls_pbuf_flush(c) < 0) {
                    if (!c->closed && c->owner)
                        tcp_conn_close(c);
                    JS_ThrowInternalError(ctx, "TCPConn: send failed");
                    return -1;
                }
                if (c->closed || !c->owner) {
                    JS_ThrowTypeError(ctx, "TCPConn: connection is closed");
                    return -1;
                }
            }
            size_t woff = 0;
            rc = 0;
            while (woff < len) {
                int w = dyn_tls_write(c->tls, p + woff, len - woff);
                if (w <= 0) {
                    rc = -1;
                    break;
                }
                woff += (size_t)w;
                if (tls_flush(c) != 0) {
                    rc = -1;
                    break;
                }
                if (c->closed || !c->owner)
                    break;
            }
            if (rc < 0 && !c->closed && c->owner)
                tcp_conn_close(c);
            if (rc == 0 && !c->closed && c->owner && dyn_aio_queued(c->owner->aio, c->fd) > 0)
                c->drain_armed = 1;
        }
    } else
#endif
        rc = dyn_aio_send(c->owner->aio, c->fd, p, len,
            (JS_IsFunction(ctx, c->owner->h_drain) || tcp_has_tap(c) || len >= DYN_AIO_HOLD_DIRECT) ? 0 : DYN_AIO_HOLD, tcp_conn_sent, c);
    if (rc == 0 && !c->closed && c->owner
        && (dyn_aio_queued(c->owner->aio, c->fd) > 0
#ifdef CONFIG_TLS
            || c->tls_pbuf_len > 0
#endif
        ))
        c->drain_armed = 1;
    if (rc < 0) {
        if (!JS_HasException(ctx))
            JS_ThrowInternalError(ctx, "TCPConn: send failed");
        return -1;
    }
    return 0;
}

JSValue dyn_tcp_conn_write(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_tcp_conn_t* c;
    size_t len = 0;
    const uint8_t* p = NULL;
    const char* str = NULL;
    int rc;

    if (dyn_arg_bytes(ctx, argv[0], DYN_ARG_BYTESINPUT, "TCPConn.write", "data", &p, &len, &str))
        return JS_EXCEPTION;

    c = JS_GetOpaque(this_val, dyn_tcp_conn_class_id);
    rc = tcp_conn_write_raw(ctx, c, p, len);
    JS_FreeCString(ctx, str);
    return rc < 0 ? JS_EXCEPTION : JS_UNDEFINED;
}

JSValue dyn_tcp_conn_close_method(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_tcp_conn_t* c = JS_GetOpaque(this_val, dyn_tcp_conn_class_id);
    (void)ctx;
    (void)argc;
    (void)argv;
    if (c && !c->closed) {
#ifdef CONFIG_TLS
        if (c->tls && c->tls_pbuf_len > 0)
            (void)tcp_tls_pbuf_flush(c);
#endif
        if (!c->closed)
            tcp_conn_close(c);
    }
    return JS_UNDEFINED;
}

static void tcp_frame_sink(void* ud, int ev, const uint8_t* p, uint64_t n)
{
    dyn_tcp_conn_t* c = (dyn_tcp_conn_t*)ud;
    JSContext* ctx = c->owner->ctx;
    JSValue u8;
    if (c->frame_err)
        return;
    if (c->fq_len == c->fq_cap) {
        size_t nc = c->fq_cap ? c->fq_cap * 2 : 8, i;
        JSValue* nq = (JSValue*)malloc(nc * sizeof(*nq));
        if (!nq) {
            c->frame_err = DYN_FRAME_ENOMEM;
            return;
        }
        for (i = 0; i < c->fq_len; i++)
            nq[i] = c->fq[(c->fq_head + i) % c->fq_cap];
        free(c->fq);
        c->fq = nq;
        c->fq_cap = nc;
        c->fq_head = 0;
    }
    if (ev) {
        char msg[200];
        int k = snprintf(msg, sizeof msg, "frame decoder: ");
        dyn_frame_describe(c->dec, ev, n, msg + k, sizeof msg - (size_t)k);
        u8 = JS_NewString(ctx, msg);
    } else {
        u8 = dyn_nat_u8_copy(ctx, p, (size_t)n);
    }
    if (JS_IsException(u8)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        c->frame_err = DYN_FRAME_ENOMEM;
        return;
    }
    c->fq[(c->fq_head + c->fq_len) % c->fq_cap] = u8;
    c->fq_len++;
}

static void tcp_frame_error(dyn_tcp_conn_t* c)
{
    dyn_tcp_t* own = c->owner;
    JSContext* ctx = own->ctx;
    JSValue h = JS_DupValue(ctx, own->h_error);
    if (JS_IsFunction(ctx, h) && !JS_IsUndefined(c->jsobj)) {
        char msg[160];
        JSValue m, r;
        JSValueConst a[2];
        snprintf(msg, sizeof msg, "frame decoder: %s", dyn_frame_strerror(c->frame_err));
        m = JS_NewString(ctx, msg);
        a[0] = c->jsobj;
        a[1] = m;
        own->in_cb++;
        r = JS_Call(ctx, h, JS_UNDEFINED, 2, a);
        own->in_cb--;
        JS_FreeValue(ctx, m);
        if (tcp_gone(own)) {
            dyn_net_handler_result(ctx, r, NET_HK_TCP_DATA);
            JS_FreeValue(ctx, h);
            return;
        }
        dyn_net_handler_result(ctx, r, NET_HK_TCP_DATA);
    }
    JS_FreeValue(ctx, h);
    if (!c->closed)
        tcp_conn_close(c);
}

static void tcp_frames_pump(dyn_tcp_conn_t* c)
{
    JSContext* ctx;
    if (c->pumping || c->closed || !c->owner)
        return;
    ctx = c->owner->ctx;
    c->pumping = 1;
    c->refs++;
    while (!c->closed && !c->paused && c->owner && c->fq_len > 0) {
        dyn_tcp_t* own = c->owner;
        JSValue v = c->fq[c->fq_head];
        JSValue h = JS_DupValue(ctx, own->h_frame);
        c->fq[c->fq_head] = JS_UNDEFINED;
        c->fq_head = (c->fq_head + 1) % c->fq_cap;
        c->fq_len--;
        c->last_ms = dyn_timer_now_ms();
        if (JS_IsString(v)) {
            JS_FreeValue(ctx, h);
            h = JS_DupValue(ctx, own->h_error);
        }
        if (JS_IsFunction(ctx, h) && !JS_IsUndefined(c->jsobj)) {
            JSValueConst a[2] = { c->jsobj, v };
            JSValue r;
            own->in_cb++;
            r = JS_Call(ctx, h, JS_UNDEFINED, 2, a);
            own->in_cb--;
            dyn_net_handler_result(ctx, r, NET_HK_TCP_DATA);
        }
        JS_FreeValue(ctx, h);
        JS_FreeValue(ctx, v);
        if (tcp_gone(own))
            break;
    }
    if (!c->closed && c->owner && !c->paused && c->fq_len == 0) {
        if (c->frame_err && !c->frame_err_told)
            tcp_frame_error(c);
        else if (c->frame_err)
            tcp_conn_close(c);
        else if (c->eof_pending)
            tcp_conn_close(c);
    }
    c->pumping = 0;
    tcp_conn_unref(ctx, c);
}

static void tcp_frames_eof(dyn_tcp_conn_t* c)
{
    c->eof_pending = 1;
    if (!c->frame_err) {
        int fr = dyn_frame_finish(c->dec, tcp_frame_sink, c);
        if (fr < 0 && !c->frame_err) {
            c->frame_err = fr;
            c->frame_err_told = 1;
        }
    }
    tcp_frames_pump(c);
}

static void tcp_deliver_frames(dyn_tcp_conn_t* c, const uint8_t* buf, unsigned len)
{
    int r;
    c->last_ms = dyn_timer_now_ms();
    if (!c->frame_err) {
        r = dyn_frame_feed(c->dec, buf, len, tcp_frame_sink, c);
        if (r < 0 && !c->frame_err) {
            c->frame_err = r;
            c->frame_err_told = 1;
        }
    }
    tcp_frames_pump(c);
}

static void tcp_deliver(dyn_tcp_conn_t* c, const uint8_t* buf, unsigned len)
{
    JSContext* ctx;
    if (c->closed || !c->owner)
        return;
    if (c->dec) {
        tcp_deliver_frames(c, buf, len);
        return;
    }
    ctx = c->owner->ctx;
    if ((tcp_has_tap(c) || JS_IsFunction(ctx, c->owner->h_data)) && !JS_IsUndefined(c->jsobj)) {
        JSValue ab = JS_NewArrayBufferCopy(ctx, buf, len);
        if (!JS_IsException(ab)) {
            JSValueConst ta[3] = { ab, JS_NewInt32(ctx, 0),
                JS_NewInt32(ctx, (int)len) };
            JSValue u8 = JS_NewTypedArray(ctx, 3, ta, JS_TYPED_ARRAY_UINT8);
            if (!JS_IsException(u8)) {
                JSValueConst a[2] = { c->jsobj, u8 };
                dyn_tcp_t* own = c->owner;
                int gone;
                JSValue r;
                c->last_ms = dyn_timer_now_ms();
                if (tcp_has_tap(c)) {
                    tcp_tap_call(ctx, c, 0, u8);
                    gone = tcp_gone(own);
                } else {
                    own->in_cb++;
                    r = JS_Call(ctx, own->h_data, JS_UNDEFINED, 2, a);
                    own->in_cb--;
                    gone = tcp_gone(own);
                    dyn_net_handler_result(ctx, r, NET_HK_TCP_DATA);
                }
                JS_FreeValue(ctx, u8);
                JS_FreeValue(ctx, ab);
                (void)gone;
                return;
            }
            JS_FreeValue(ctx, u8);
        }
        JS_FreeValue(ctx, ab);
    }
}

static void tcp_on_recv(dyn_aio_t* aio, int res, const uint8_t* buf,
    unsigned len, void* ud)
{
    dyn_tcp_conn_t* c = (dyn_tcp_conn_t*)ud;
    (void)aio;
    if (c->closed || !c->owner)
        return;
    JSContext* ctx = c->owner->ctx;

    if (res == 0 && tcp_has_tap(c) && !JS_IsUndefined(c->jsobj)) {
        dyn_aio_cancel(c->owner->aio, tcp_on_recv, c);
        c->paused = 1;
        c->eof = 1;
        dyn_tcp_t* own = c->owner;
        c->refs++;
        tcp_tap_call(ctx, c, 3, JS_UNDEFINED);
        tcp_gone(own);
        tcp_conn_unref(ctx, c);
        return;
    }
    if (res == 0 && c->dec && !JS_IsUndefined(c->jsobj)) {
        dyn_aio_cancel(c->owner->aio, tcp_on_recv, c);
        tcp_frames_eof(c);
        return;
    }
    if (res <= 0) {
        tcp_conn_close(c);
        return;
    }
    c->refs++;
#ifdef CONFIG_TLS
    if (c->tls) {
        uint8_t pt[65536] DYN_IO_SCRATCH;
        int n = 0;

        if (dyn_tls_feed(c->tls, buf, len) != 0) {
            tcp_conn_close(c);
            tcp_conn_unref(ctx, c);
            return;
        }
        if (!c->tls_up) {
            int st = dyn_tls_handshake(c->tls);
            if (tls_flush(c) < 0)
                st = -1;
            if (st < 0) {
                tls_fail(c, "TLS handshake failed");
                tcp_conn_unref(ctx, c);
                return;
            }
            if (st == 0) {
                tcp_conn_unref(ctx, c);
                return;
            }
            c->tls_up = 1;
            c->last_ms = dyn_timer_now_ms();
            tcp_report_connect(c->owner, c->jsobj, NULL);
        }
        c->delivering = 1;
        while (!c->paused && !c->closed && (n = dyn_tls_read(c->tls, pt, sizeof pt)) > 0)
            tcp_deliver(c, pt, (unsigned)n);
        c->delivering = 0;
        if (n < 0 && !c->closed && c->dec && dyn_tls_peer_closed(c->tls)) {
            dyn_aio_cancel(c->owner->aio, tcp_on_recv, c);
            tcp_frames_eof(c);
            tcp_conn_unref(ctx, c);
            return;
        }
        if (n < 0 && !c->closed) {
            tcp_conn_close(c);
            tcp_conn_unref(ctx, c);
            return;
        }
        tls_flush(c);
        tcp_conn_unref(ctx, c);
        return;
    }
#endif
    tcp_deliver(c, buf, len);
    tcp_conn_unref(ctx, c);
}

static int tcp_recv_arm(dyn_tcp_conn_t* c)
{
    return dyn_aio_recv(c->owner->aio, c->fd, 0, 1, tcp_on_recv, c);
}

JSValue dyn_tcp_conn_pause(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    dyn_tcp_conn_t* c = JS_GetOpaque(this_val, dyn_tcp_conn_class_id);
    (void)argc;
    (void)argv;
    if (!c || c->closed || !c->owner || c->eof)
        return JS_UNDEFINED;
#ifdef CONFIG_TLS
    if (c->tls && !c->tls_up)
        return JS_ThrowTypeError(ctx, "TCPConn: pause/resume before the TLS handshake completed");
#endif
    if (magic == 0) {
        if (c->paused)
            return JS_UNDEFINED;
        dyn_aio_cancel(c->owner->aio, tcp_on_recv, c);
        c->paused = 1;
        return JS_UNDEFINED;
    }
    if (!c->paused)
        return JS_UNDEFINED;
    c->paused = 0;
    c->last_ms = dyn_timer_now_ms();
    if (c->dec) {
        tcp_frames_pump(c);
        if (c->closed || c->paused || c->eof_pending)
            return JS_UNDEFINED;
    }
#ifdef CONFIG_TLS
    if (c->tls && !c->delivering) {
        uint8_t pt[65536] DYN_IO_SCRATCH;
        int n = 0;
        c->refs++;
        c->delivering = 1;
        while (!c->paused && !c->closed && (n = dyn_tls_read(c->tls, pt, sizeof pt)) > 0)
            tcp_deliver(c, pt, (unsigned)n);
        c->delivering = 0;
        if (n < 0 && !c->closed && c->dec && dyn_tls_peer_closed(c->tls))
            tcp_frames_eof(c);
        else if (n < 0 && !c->closed)
            tcp_conn_close(c);
        if (c->closed || c->paused || c->eof_pending) {
            tcp_conn_unref(ctx, c);
            return JS_UNDEFINED;
        }
        tcp_conn_unref(ctx, c);
    }
#endif
    if (tcp_recv_arm(c) < 0) {
        tcp_conn_close(c);
        return JS_ThrowInternalError(ctx, "TCPConn: resume failed");
    }
    return JS_UNDEFINED;
}

JSValue dyn_tcp_conn_paused(JSContext* ctx, JSValueConst this_val)
{
    dyn_tcp_conn_t* c = JS_GetOpaque(this_val, dyn_tcp_conn_class_id);
    return JS_NewBool(ctx, c && !c->closed && c->paused);
}

JSValue dyn_tcp_conn_end(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_tcp_conn_t* c = JS_GetOpaque(this_val, dyn_tcp_conn_class_id);
    (void)argc;
    (void)argv;
    if (!c || c->closed || !c->owner)
        return JS_UNDEFINED;
#ifdef CONFIG_TLS
    if (c->tls && c->tls_pbuf_len > 0) {
        if (tcp_tls_pbuf_flush(c) < 0) {
            if (!c->closed && c->owner)
                tcp_conn_close(c);
            return JS_ThrowInternalError(ctx, "TCPConn: send failed");
        }
        if (c->closed || !c->owner)
            return JS_UNDEFINED;
    }
#endif
    if (dyn_aio_queued(c->owner->aio, c->fd) > 0)
        return JS_ThrowTypeError(ctx, "TCPConn: end() with bytes still queued; wait for drain");
    shutdown(c->fd, SHUT_WR);
    return JS_UNDEFINED;
}

static int64_t tcp_sock_buffered(JSContext* ctx, JSValueConst conn)
{
    dyn_tcp_conn_t* c = JS_GetOpaque(conn, dyn_tcp_conn_class_id);
    size_t queued;
    (void)ctx;
    if (!c)
        return -1;
    if (c->closed || !c->owner)
        return 0;
    queued = dyn_aio_queued(c->owner->aio, c->fd);
#ifdef CONFIG_TLS
    queued += c->tls_pbuf_len;
#endif
    return (int64_t)queued;
}

static int tcp_sock_write_bytes(JSContext* ctx, JSValueConst conn, const uint8_t* p, size_t len)
{
    dyn_tcp_conn_t* c = JS_GetOpaque(conn, dyn_tcp_conn_class_id);
    JSAtom aw;
    int own;
    if (!c)
        return 1;
    aw = JS_NewAtom(ctx, "write");
    own = JS_GetOwnProperty(ctx, NULL, conn, aw);
    JS_FreeAtom(ctx, aw);
    if (own != 0)
        return 1;
    return tcp_conn_write_raw(ctx, c, p, len);
}

static int tcp_sock_pause_resume(JSContext* ctx, JSValueConst conn, int resume)
{
    dyn_tcp_conn_t* c = JS_GetOpaque(conn, dyn_tcp_conn_class_id);
    JSValue r;
    if (!c)
        return 1;
    r = dyn_tcp_conn_pause(ctx, conn, 0, NULL, resume ? 1 : 0);
    if (JS_IsException(r))
        return -1;
    JS_FreeValue(ctx, r);
    return 0;
}

static int tcp_sock_end_close(JSContext* ctx, JSValueConst conn, int is_close)
{
    dyn_tcp_conn_t* c = JS_GetOpaque(conn, dyn_tcp_conn_class_id);
    if (!c)
        return 1;
    if (is_close) {
        if (!c->closed) {
#ifdef CONFIG_TLS
            if (c->tls && c->tls_pbuf_len > 0)
                (void)tcp_tls_pbuf_flush(c);
#endif
            if (!c->closed)
                tcp_conn_close(c);
        }
        return 0;
    }
    if (!c->closed && c->owner) {
#ifdef CONFIG_TLS
        if (c->tls && c->tls_pbuf_len > 0) {
            if (tcp_tls_pbuf_flush(c) < 0) {
                if (!c->closed && c->owner)
                    tcp_conn_close(c);
                JS_ThrowInternalError(ctx, "TCPConn: send failed");
                return -1;
            }
            if (c->closed || !c->owner)
                return 0;
        }
#endif
        if (dyn_aio_queued(c->owner->aio, c->fd) > 0) {
            JS_ThrowTypeError(ctx, "TCPConn: end() with bytes still queued; wait for drain");
            return -1;
        }
        shutdown(c->fd, SHUT_WR);
    }
    return 0;
}

static const DynSockStreamOps tcp_sock_ops = {
    tcp_sock_buffered,
    tcp_sock_write_bytes,
    tcp_sock_pause_resume,
    tcp_sock_end_close,
};

JSValue dyn_tcp_conn_streams(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_tcp_conn_t* c = JS_GetOpaque(this_val, dyn_tcp_conn_class_id);
    JSValueConst args[3];
    JSValue r, tap, out;

    js_streams_register_sock_ops(&tcp_sock_ops);

    if (!c || c->closed || !c->owner)
        return JS_ThrowTypeError(ctx, "TCPConn: connection is closed");
    if (tcp_has_tap(c))
        return JS_ThrowTypeError(ctx, "TCPConn: streams() was already called for this connection");
    if (c->dec)
        return JS_ThrowTypeError(ctx, "TCPConn: streams() is byte-mode only; this connection has a frame decoder (frames go to the frame handler)");
#ifdef CONFIG_TLS
    if (c->tls && !c->tls_up)
        return JS_ThrowTypeError(ctx, "TCPConn: streams() before the TLS handshake completed -- call it from the connect handler");
#endif
    args[0] = this_val;
    args[1] = argc > 0 ? argv[0] : JS_UNDEFINED;
    args[2] = JS_NewInt64(ctx, (int64_t)c->hwm);
    r = js_streams_call(ctx, "socketStreams", 3, args);
    if (JS_IsException(r))
        return r;
    tap = JS_GetPropertyStr(ctx, r, "tap");
    if (JS_IsException(tap) || !JS_IsFunction(ctx, tap)) {
        int thrown = JS_IsException(tap);
        JS_FreeValue(ctx, tap);
        JS_FreeValue(ctx, r);
        return thrown ? JS_EXCEPTION : JS_ThrowInternalError(ctx, "TCPConn: streams adapter returned no tap");
    }
    out = JS_NewObject(ctx);
    if (JS_IsException(out)) {
        JS_FreeValue(ctx, tap);
        JS_FreeValue(ctx, r);
        return out;
    }
    {
        static const char* const sides[2] = { "readable", "writable" };
        int k;
        for (k = 0; k < 2; k++) {
            JSValue s = JS_GetPropertyStr(ctx, r, sides[k]);
            if (JS_IsException(s) || JS_SetPropertyStr(ctx, out, sides[k], s) < 0) {
                JS_FreeValue(ctx, tap);
                JS_FreeValue(ctx, r);
                JS_FreeValue(ctx, out);
                return JS_EXCEPTION;
            }
        }
    }
    JS_FreeValue(ctx, r);
    if (c->closed) {
        JS_FreeValue(ctx, tap);
        return out;
    }
    c->tap = tap;
    return out;
}

void dyn_tcp_conn_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    dyn_tcp_conn_t* c = JS_GetOpaque(val, dyn_tcp_conn_class_id);
    size_t i;
    if (!c)
        return;
    JS_MarkValue(rt, c->tap, mark_func);
    for (i = 0; i < c->fq_len; i++)
        JS_MarkValue(rt, c->fq[(c->fq_head + i) % c->fq_cap], mark_func);
}

JSValue dyn_tcp_conn_set_decoder(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_tcp_conn_t* c = JS_GetOpaque(this_val, dyn_tcp_conn_class_id);
    dyn_frame_spec_t* s;
    if (!c || c->closed || !c->owner)
        return JS_ThrowTypeError(ctx, "TCPConn: connection is closed");
    s = frame_spec_from(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "TCPConn.setDecoder");
    if (!s)
        return JS_EXCEPTION;
    if (c->dec)
        return JS_ThrowTypeError(ctx, "TCPConn.setDecoder: this connection already has a frame decoder");
    if (tcp_has_tap(c))
        return JS_ThrowTypeError(ctx, "TCPConn.setDecoder: streams() owns this connection's bytes");
    if (!JS_IsFunction(ctx, c->owner->h_frame))
        return JS_ThrowTypeError(ctx, "TCPConn.setDecoder: the handlers have no frame function");
    c->dec = frame_spec_instantiate(s);
    if (!c->dec)
        return JS_ThrowOutOfMemory(ctx);
    return JS_UNDEFINED;
}

int tcp_conn_start(dyn_tcp_t* t, dyn_tcp_conn_t* c)
{
    JSContext* ctx = t->ctx;
    if (t->spec && !c->dec)
        c->dec = frame_spec_instantiate(t->spec);
    if (t->spec && !c->dec) {
#ifdef CONFIG_TLS
        dyn_tls_conn_free(c->tls);
        c->tls = NULL;
#endif
        dyn_aio_close(t->aio, c->fd);
        free(c);
        return -1;
    }
    c->jsobj = JS_NewObjectClass(ctx, (int)dyn_tcp_conn_class_id);
    if (JS_IsException(c->jsobj)) {
        c->jsobj = JS_UNDEFINED;
#ifdef CONFIG_TLS
        dyn_tls_conn_free(c->tls);
        c->tls = NULL;
#endif
        dyn_frame_free(c->dec);
        dyn_aio_close(t->aio, c->fd);
        free(c);
        return -1;
    }
    JS_SetOpaque(c->jsobj, c);
    c->refs++;
    c->last_ms = dyn_timer_now_ms();
    c->lnext = t->conns;
    if (t->conns)
        t->conns->lprev = c;
    t->conns = c;
    t->nconns++;
    if (tcp_recv_arm(c) < 0) {
        tcp_conn_close(c);
        return -1;
    }
    return 0;
}

#endif
