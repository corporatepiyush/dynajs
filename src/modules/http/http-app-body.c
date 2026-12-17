#include "http-internal.h"
#include "dyna-class.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_HTTP)
#define DYN_APP_BODY_HIGH (256 * 1024)

struct dyn_app_body {
    dyn_app_conn_t* c;
    JSContext* ctx;
    JSValue res, rej, view;
    const char* why;
    int64_t left, win;
    int refs;
    // open: chunk framing not finished, so left counts only what is decoded so far
    uint8_t pending, paused, expect, cancelled, lost, open;
};

static JSClassID dyn_app_body_class_id;

static void dyn_app_body_unref(JSRuntime* rt, dyn_app_body_t* b)
{
    if (--b->refs)
        return;
    JS_FreeValueRT(rt, b->res);
    JS_FreeValueRT(rt, b->rej);
    JS_FreeValueRT(rt, b->view);
    free(b);
}

static void dyn_app_body_finalizer(JSRuntime* rt, JSValue val)
{
    dyn_app_body_t* b = (dyn_app_body_t*)JS_GetOpaque(val, dyn_app_body_class_id);
    if (b)
        dyn_app_body_unref(rt, b);
}

static void dyn_app_body_gc_mark_obj(JSRuntime* rt, JSValueConst val,
    JS_MarkFunc* mark_func)
{
    dyn_app_body_t* b = (dyn_app_body_t*)JS_GetOpaque(val, dyn_app_body_class_id);
    if (!b || b->c)
        return;
    JS_MarkValue(rt, b->res, mark_func);
    JS_MarkValue(rt, b->rej, mark_func);
    JS_MarkValue(rt, b->view, mark_func);
}

void dyn_app_body_gc_mark(JSRuntime* rt, dyn_app_conn_t* c, JS_MarkFunc* mark_func)
{
    dyn_app_body_t* b = c->rbody;
    if (!b)
        return;
    JS_MarkValue(rt, b->res, mark_func);
    JS_MarkValue(rt, b->rej, mark_func);
    JS_MarkValue(rt, b->view, mark_func);
}

static const JSClassDef dyn_app_body_class = {
    "AppRequestBody",
    .finalizer = dyn_app_body_finalizer,
    .gc_mark = dyn_app_body_gc_mark_obj,
};

static void dyn_app_body_settle(dyn_app_body_t* b, JSValue v, int reject)
{
    JSContext* ctx = b->ctx;
    JSValue res = b->res, rej = b->rej, view = b->view;
    if (!b->pending) {
        JS_FreeValue(ctx, v);
        return;
    }
    b->pending = 0;
    b->res = b->rej = b->view = JS_UNDEFINED;
    dyn_call_drop(ctx, reject ? rej : res, JS_UNDEFINED, 1, (JSValueConst*)&v);
    JS_FreeValue(ctx, v);
    JS_FreeValue(ctx, res);
    JS_FreeValue(ctx, rej);
    JS_FreeValue(ctx, view);
}

static JSValue dyn_app_body_error(JSContext* ctx, const char* why)
{
    JS_ThrowTypeError(ctx, "AppRequest.body: %s", why);
    return JS_GetException(ctx);
}

/* resumes a body already half buffered: a route registered mid-request must not re-read decoded bytes as framing */
void dyn_app_chunk_start(dyn_app_conn_t* c, int64_t max)
{
    c->chunk_max = max;
    if (c->chunking)
        return;
    httpk_dechunk_init(&c->dc);
    c->dc.strict = 1;
    c->chunk_got = 0;
    c->chunking = 1;
}

/* decodes what follows the skip + *ready bytes of c->in in place and adds to *ready: 0, or the refusal status */
int dyn_app_dechunk(dyn_app_conn_t* c, size_t skip, int64_t* ready)
{
    size_t at, raw, used = 0, outn = 0;
    uint8_t* p;
    int rc;

    if (!c->chunking)
        return 0;
    at = skip + (size_t)*ready;
    raw = dyn_iobuf_rlen(&c->in) - at;
    p = dyn_iobuf_rdata(&c->in) + at;
    rc = httpk_dechunk(&c->dc, p, raw, &used, &outn);
    if (rc == HTTPK_DC_BAD)
        return 400;
    // left is the rest of the current chunk: a declared size past the cap is refused before its data
    if (c->dc.total + c->dc.left > (uint64_t)c->chunk_max)
        return 413;
    memmove(p + outn, p + used, raw - used);
    c->in.len -= used - outn;
    *ready += (int64_t)outn;
    if (rc == HTTPK_DC_DONE)
        c->chunking = 0;
    return 0;
}

void dyn_app_chunk_refuse(dyn_app_conn_t* c, int status)
{
    static const char big[] = "{\"error\":\"payload too large\"}";
    static const char bad[] = "{\"error\":\"malformed chunked body\"}";
    c->chunking = 0;
    c->close_after = 1;
    dyn_app_reject_linger(c, status, status == 413 ? big : bad, 0);
    c->refused = 1;
}

static void dyn_app_body_detach(dyn_app_body_t* b, const char* why)
{
    dyn_app_conn_t* c = b->c;
    if (!c)
        return;
    c->rbody = NULL;
    b->c = NULL;
    b->why = why;
    if (b->paused) {
        b->paused = 0;
        dyn_app_recv_resume(c);
    }
    if (b->pending) {
        if (b->left == 0 && !b->open)
            dyn_app_body_settle(b, JS_NewInt32(b->ctx, 0), 0);
        else
            dyn_app_body_settle(b, dyn_app_body_error(b->ctx, why), 1);
    }
    dyn_app_body_unref(JS_GetRuntime(b->ctx), b);
}

static size_t dyn_app_body_drop(dyn_app_body_t* b, size_t max)
{
    dyn_app_conn_t* c = b->c;
    size_t n = dyn_iobuf_rlen(&c->in);
    if ((int64_t)n > b->left)
        n = (size_t)b->left;
    if (n > max)
        n = max;
    dyn_iobuf_consume(&c->in, n);
    b->left -= (int64_t)n;
    b->win += (int64_t)n;
    if (b->win >= DYN_APP_UP_RATE_BYTES || (b->left == 0 && !b->open)) {
        b->win = 0;
        c->last_ms = dyn_timer_now_ms();
    }
    return n;
}

static uint8_t* dyn_app_body_view(JSContext* ctx, JSValueConst v, size_t* plen)
{
    size_t off, len, bpe, size = 0;
    uint8_t* base;
    JSValue ab = JS_GetArrayBufferView(ctx, v, &off, &len, &bpe);
    if (JS_IsException(ab))
        return NULL;
    base = JS_GetArrayBuffer(ctx, &size, ab);
    JS_FreeValue(ctx, ab);
    if (!base)
        return NULL;
    if (bpe != 1 || off > size || len > size - off) {
        JS_ThrowTypeError(ctx, "AppRequest.body: read(buf) needs a Uint8Array");
        return NULL;
    }
    *plen = len;
    return base + off;
}

static size_t dyn_app_body_copy(dyn_app_body_t* b, uint8_t* dst, size_t cap)
{
    size_t n = dyn_iobuf_rlen(&b->c->in);
    if (n > cap)
        n = cap;
    if ((int64_t)n > b->left)
        n = (size_t)b->left;
    memcpy(dst, dyn_iobuf_rdata(&b->c->in), n);
    return dyn_app_body_drop(b, n);
}

static void dyn_app_body_after_take(dyn_app_body_t* b)
{
    dyn_app_conn_t* c = b->c;
    if (b->left == 0 && !b->open) {
        dyn_app_body_detach(b, "consumed");
    } else if (b->paused && dyn_iobuf_rlen(&c->in) < DYN_APP_BODY_HIGH / 2) {
        b->paused = 0;
        dyn_app_recv_resume(c);
    }
}

static JSValue dyn_app_body_promise(JSContext* ctx, JSValue v, int reject)
{
    JSValue funcs[2], p, r;
    p = JS_NewPromiseCapability(ctx, funcs);
    if (!JS_IsException(p)) {
        r = JS_Call(ctx, funcs[reject], JS_UNDEFINED, 1, (JSValueConst*)&v);
        JS_FreeValue(ctx, r);
        JS_FreeValue(ctx, funcs[0]);
        JS_FreeValue(ctx, funcs[1]);
    }
    JS_FreeValue(ctx, v);
    return p;
}

static void dyn_app_body_continue(dyn_app_conn_t* c)
{
    static const char line[] = "HTTP/1.1 100 Continue\r\n\r\n";
    c->refs++;
    if (dyn_aio_send(c->app->aio, c->fd, line, sizeof line - 1, 0, dyn_app_out_done, c) < 0)
        dyn_app_conn_unref(c);
}

void dyn_app_body_expect(dyn_app_conn_t* c)
{
    if (!c->rbody || !c->rbody->expect)
        return;
    c->rbody->expect = 0;
    dyn_app_body_continue(c);
}

static JSValue dyn_app_body_read(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_app_body_t* b = (dyn_app_body_t*)JS_GetOpaque2(ctx, this_val, dyn_app_body_class_id);
    JSValue funcs[2], p;
    size_t len = 0, n;
    uint8_t* dst;
    dyn_app_conn_t* c;

    if (!b)
        return JS_EXCEPTION;
    dst = dyn_app_body_view(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, &len);
    if (!dst)
        return JS_EXCEPTION;
    if (b->lost)
        return dyn_app_body_promise(ctx, dyn_app_body_error(ctx, b->why), 1);
    if ((b->left == 0 && !b->open) || len == 0)
        return dyn_app_body_promise(ctx, JS_NewInt32(ctx, 0), 0);
    c = b->c;
    if (!c)
        return dyn_app_body_promise(ctx, dyn_app_body_error(ctx, b->why), 1);
    if (b->pending)
        return dyn_app_body_promise(ctx, dyn_app_body_error(ctx, "a read is already pending"), 1);
    if (b->left > 0 && dyn_iobuf_rlen(&c->in) > 0) {
        n = dyn_app_body_copy(b, dst, len);
        c->refs++;
        b->refs++;
        dyn_app_body_after_take(b);
        dyn_app_body_unref(JS_GetRuntime(ctx), b);
        dyn_app_conn_unref(c);
        return dyn_app_body_promise(ctx, JS_NewInt64(ctx, (int64_t)n), 0);
    }
    p = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(p))
        return p;
    b->res = funcs[0];
    b->rej = funcs[1];
    b->view = JS_DupValue(ctx, argv[0]);
    b->pending = 1;
    dyn_app_body_expect(c);
    if (b->paused) {
        b->paused = 0;
        dyn_app_recv_resume(c);
    }
    return p;
}

static JSValue dyn_app_body_cancel(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_app_body_t* b = (dyn_app_body_t*)JS_GetOpaque2(ctx, this_val, dyn_app_body_class_id);
    dyn_app_conn_t* c;
    (void)argc;
    (void)argv;
    if (!b)
        return JS_EXCEPTION;
    c = b->c;
    if (!c || b->cancelled)
        return JS_UNDEFINED;
    b->cancelled = 1;
    dyn_app_body_settle(b, JS_NewInt32(ctx, 0), 0);
    b->refs++;
    c->refs++;
    dyn_app_body_drop(b, SIZE_MAX);
    dyn_app_body_after_take(b);
    dyn_app_conn_unref(c);
    dyn_app_body_unref(JS_GetRuntime(ctx), b);
    return JS_UNDEFINED;
}

static const JSCFunctionListEntry dyn_app_body_proto[] = {
    JS_CFUNC_DEF("read", 1, dyn_app_body_read),
    JS_CFUNC_DEF("close", 0, dyn_app_body_cancel),
};

JSValue dyn_app_body_stream(dyn_app_conn_t* c)
{
    JSContext* ctx = c->app->ctx;
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSValue src, stream, proto;

    JS_NewClassID(&dyn_app_body_class_id);
    if (!JS_IsRegisteredClass(rt, dyn_app_body_class_id)) {
        if (dyn_class_ensure(ctx, &dyn_app_body_class_id, &dyn_app_body_class) < 0)
            return JS_EXCEPTION;
        proto = JS_NewObject(ctx);
        if (JS_IsException(proto)
            || JS_SetPropertyFunctionList(ctx, proto, dyn_app_body_proto, countof(dyn_app_body_proto)) < 0) {
            JS_FreeValue(ctx, proto);
            return JS_EXCEPTION;
        }
        JS_SetClassProto(ctx, dyn_app_body_class_id, proto);
    }
    src = JS_NewObjectClass(ctx, (int)dyn_app_body_class_id);
    if (JS_IsException(src))
        return src;
    c->rbody->refs++;
    JS_SetOpaque(src, c->rbody);
    stream = js_streams_call(ctx, "toReadableStream", 1, (JSValueConst*)&src);
    JS_FreeValue(ctx, src);
    return stream;
}

void dyn_app_body_recv(dyn_app_conn_t* c)
{
    dyn_app_body_t* b = c->rbody;
    size_t len = 0, n;
    uint8_t* dst;

    if (b->open) {
        int st = dyn_app_dechunk(c, 0, &b->left);
        if (st) {
            b->lost = 1;
            // drops the connection's ref: b is not touched again on this path
            dyn_app_body_detach(b, st == 413 ? "body exceeds maxBodyBytes" : "malformed chunked body");
            // a reply already streaming cannot be replaced by a refusal
            if (c->st)
                dyn_app_conn_close(c);
            else
                dyn_app_chunk_refuse(c, st);
            return;
        }
        b->open = c->chunking;
    }
    b->refs++;
    if (b->cancelled) {
        dyn_app_body_drop(b, SIZE_MAX);
        dyn_app_body_after_take(b);
    } else if (b->pending && !b->open && b->left == 0) {
        dyn_app_body_after_take(b);
    } else if (b->pending && b->left > 0 && dyn_iobuf_rlen(&c->in) > 0) {
        dst = dyn_app_body_view(b->ctx, b->view, &len);
        if (!dst) {
            if (!JS_HasUncatchableException(b->ctx)) {
                dyn_exc_drop(b->ctx);
                dyn_app_body_settle(b, dyn_app_body_error(b->ctx, "the read buffer is unusable"), 1);
            }
        } else {
            JSValue res = b->res, rej = b->rej, view = b->view;
            n = dyn_app_body_copy(b, dst, len);
            b->pending = 0;
            b->res = b->rej = b->view = JS_UNDEFINED;
            dyn_app_body_after_take(b);
            b->res = res;
            b->rej = rej;
            b->view = view;
            b->pending = 1;
            dyn_app_body_settle(b, JS_NewInt64(b->ctx, (int64_t)n), 0);
        }
    }
    if (b->c && !b->paused && dyn_iobuf_rlen(&c->in) >= DYN_APP_BODY_HIGH) {
        b->paused = 1;
        dyn_app_recv_pause(c);
    }
    dyn_app_body_unref(JS_GetRuntime(b->ctx), b);
}

void dyn_app_body_end(dyn_app_conn_t* c)
{
    dyn_app_body_t* b = c->rbody;
    if (!b)
        return;
    b->lost = dyn_app_body_drop(b, SIZE_MAX) > 0 || b->left > 0 || b->open;
    if ((b->left > 0 || b->open) && !c->closed) {
        c->linger = 1;
        c->linger_left = !b->open && b->left < DYN_APP_LINGER_MAX ? b->left : DYN_APP_LINGER_MAX;
        c->chunking = 0;
        c->linger_until = dyn_timer_now_ms() + DYN_APP_LINGER_MS;
    }
    dyn_app_body_detach(b, "discarded, the reply was already sent");
}

void dyn_app_body_abort(dyn_app_conn_t* c)
{
    if (c->rbody)
        dyn_app_body_detach(c->rbody, "connection closed");
}

void dyn_app_body_forget(JSRuntime* rt, dyn_app_conn_t* c)
{
    dyn_app_body_t* b = c->rbody;
    JSValue v[3];
    int i;
    if (!b)
        return;
    v[0] = b->res;
    v[1] = b->rej;
    v[2] = b->view;
    b->res = b->rej = b->view = JS_UNDEFINED;
    b->pending = 0;
    b->why = "engine shutdown";
    b->c = NULL;
    c->rbody = NULL;
    for (i = 0; i < 3; i++)
        JS_FreeValueRT(rt, v[i]);
    dyn_app_body_unref(rt, b);
}

int dyn_app_body_request(dyn_app_conn_t* c, const char* base, size_t head_len,
    const char* path, int64_t clen, int64_t chunk_max, int mount)
{
    dyn_app_body_t* b = (dyn_app_body_t*)calloc(1, sizeof *b);
    const char* ex;
    size_t exlen = 0;
    int rc;

    if (!b) {
        c->close_after = 1;
        c->last_done = 1;
        dyn_app_send_err(c, 500, "{\"error\":\"oom\"}");
        return 1;
    }
    ex = dyn_req_header(base, head_len, "expect", &exlen);
    b->c = c;
    b->ctx = c->app->ctx;
    b->res = b->rej = b->view = JS_UNDEFINED;
    b->left = clen;
    b->refs = 1;
    b->expect = c->http11 && ex && dyn_ci_equal(ex, exlen, "100-continue")
        && dyn_iobuf_rlen(&c->in) == head_len;
    if (chunk_max >= 0) {
        int st;
        dyn_app_chunk_start(c, chunk_max);
        b->left = c->chunk_got;
        st = dyn_app_dechunk(c, head_len, &b->left);
        if (st) {
            free(b);
            dyn_app_chunk_refuse(c, st);
            return 1;
        }
        b->open = c->chunking;
    }
    c->rbody = b;
    c->refs++;
    rc = dyn_app_try_dyn(c, base, head_len, path, NULL, 0, mount);
    if (rc <= 0 && !c->closed) {
        c->close_after = 1;
        dyn_app_body_end(c);
        dyn_app_conn_close(c);
    }
    if (c->rbody && !c->closed && !c->rbody->paused && dyn_iobuf_rlen(&c->in) >= DYN_APP_BODY_HIGH) {
        c->rbody->paused = 1;
        dyn_app_recv_pause(c);
    }
    rc = c->closed || c->rbody || c->resp_parked || c->st || c->linger || c->close_after;
    dyn_app_conn_unref(c);
    return rc;
}
#endif
