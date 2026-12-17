#include "grpc-internal.h"
#include "../../core/dyn-errstr.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_GRPC)

static int grpc_conn_flush_soon(grpc_h2_conn_t* c);
static void grpc_conn_credit_rx(grpc_h2_conn_t* c, uint32_t bytes);
static void grpc_stream_release_rx(grpc_stream_t* st, uint32_t bytes);

static void grpc_call_js_1(JSContext* ctx, JSValueConst fn, JSValueConst arg)
{
    if (!JS_IsFunction(ctx, fn) || JS_IsException(arg))
        return;
    JSValueConst a[1] = { arg };
    JSValue r = JS_Call(ctx, fn, JS_UNDEFINED, 1, a);
    if (JS_IsException(r)) {
        if (!JS_HasUncatchableException(ctx))
            dyn_exc_drop(ctx);
    }
    JS_FreeValue(ctx, r);
}

static JSValue grpc_make_iter_result(JSContext* ctx, JSValue val, int done)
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

static void grpc_stream_settle_hdr(grpc_stream_t* st, JSValueConst meta, JSValueConst err)
{
    if (st->hdr_settled || grpc_in_final)
        return;
    st->hdr_settled = 1;
    if (!JS_IsUndefined(err)) {
        grpc_call_js_1(st->ctx, st->hdr_reject, err);
    } else {
        JSValueConst v = JS_IsUndefined(meta) ? st->resp_headers : meta;
        grpc_call_js_1(st->ctx, st->hdr_resolve, v);
    }
    JS_FreeValue(st->ctx, st->hdr_resolve);
    JS_FreeValue(st->ctx, st->hdr_reject);
    st->hdr_resolve = JS_UNDEFINED;
    st->hdr_reject = JS_UNDEFINED;
}

static void grpc_stream_settle_trl(grpc_stream_t* st, JSValueConst meta, JSValueConst err)
{
    if (st->trl_settled || grpc_in_final)
        return;
    st->trl_settled = 1;
    if (!JS_IsUndefined(err)) {
        grpc_call_js_1(st->ctx, st->trl_reject, err);
    } else {
        JSValueConst v = JS_IsUndefined(meta) ? st->resp_trailers : meta;
        grpc_call_js_1(st->ctx, st->trl_resolve, v);
    }
    JS_FreeValue(st->ctx, st->trl_resolve);
    JS_FreeValue(st->ctx, st->trl_reject);
    st->trl_resolve = JS_UNDEFINED;
    st->trl_reject = JS_UNDEFINED;
}

static void grpc_stream_free_rt(JSRuntime* rt, grpc_stream_t* st)
{
    uint32_t i;
    if (!st)
        return;
    grpck_lpm_stream_free(&st->lpm);
    grpck_buf_free(&st->send_q);
    free(st->path);
    free(st->init_payload);
    if (st->req_meta_copy) {
        grpc_meta_free_fields(st->req_meta_copy);
        free(st->req_meta_copy);
    }
    free(st->pending_details);
    if (st->pending_trailers_md) {
        grpc_meta_free_fields(st->pending_trailers_md);
        free(st->pending_trailers_md);
    }
    JS_FreeValueRT(rt, st->resolve);
    JS_FreeValueRT(rt, st->reject);
    JS_FreeValueRT(rt, st->hdr_prom);
    JS_FreeValueRT(rt, st->hdr_resolve);
    JS_FreeValueRT(rt, st->hdr_reject);
    JS_FreeValueRT(rt, st->trl_prom);
    JS_FreeValueRT(rt, st->trl_resolve);
    JS_FreeValueRT(rt, st->trl_reject);
    JS_FreeValueRT(rt, st->resp_headers);
    JS_FreeValueRT(rt, st->resp_trailers);
    JS_FreeValueRT(rt, st->req_headers);
    JS_FreeValueRT(rt, st->unary_msg);
    JS_FreeValueRT(rt, st->iter_err);
    JS_FreeValueRT(rt, st->codec_encode);
    JS_FreeValueRT(rt, st->codec_decode);
    JS_FreeValueRT(rt, st->method_handler);
    JS_FreeValueRT(rt, st->owner_obj);
    if (st->msgs) {
        for (i = st->mhead; i != st->mtail; i = (i + 1u) % st->mcap)
            JS_FreeValueRT(rt, st->msgs[i].val);
        free(st->msgs);
    }
    if (st->waiters) {
        for (i = st->whead; i != st->wtail; i = (i + 1u) % st->wcap) {
            JS_FreeValueRT(rt, st->waiters[i].resolve);
            JS_FreeValueRT(rt, st->waiters[i].reject);
        }
        free(st->waiters);
    }
    free(st);
}

grpc_stream_t* grpc_stream_new(JSContext* ctx, grpc_h2_conn_t* conn, uint32_t id,
    int kind, int is_server, uint32_t max_msg_bytes)
{
    grpc_stream_t* st = (grpc_stream_t*)calloc(1, sizeof(*st));
    if (!st)
        return NULL;
    st->refcnt = 1;
    st->id = id;
    st->kind = kind;
    st->is_server = is_server;
    st->conn = conn;
    st->ctx = ctx;
    st->rt = JS_GetRuntime(ctx);
    st->send_win = conn ? (int64_t)conn->peer_init_stream_win : (int64_t)GRPCK_H2_DEFAULT_WINDOW_SIZE;
    st->recv_win = conn ? (int64_t)conn->local_init_stream_win : (int64_t)GRPC_STREAM_RECV_WINDOW;
    grpck_lpm_stream_init(&st->lpm, max_msg_bytes);
    grpck_buf_init(&st->send_q);

    st->resolve = JS_UNDEFINED;
    st->reject = JS_UNDEFINED;
    st->hdr_prom = JS_UNDEFINED;
    st->hdr_resolve = JS_UNDEFINED;
    st->hdr_reject = JS_UNDEFINED;
    st->trl_prom = JS_UNDEFINED;
    st->trl_resolve = JS_UNDEFINED;
    st->trl_reject = JS_UNDEFINED;
    st->resp_headers = JS_UNDEFINED;
    st->resp_trailers = JS_UNDEFINED;
    st->req_headers = JS_UNDEFINED;
    st->unary_msg = JS_UNDEFINED;
    st->iter_err = JS_UNDEFINED;
    st->codec_encode = JS_UNDEFINED;
    st->codec_decode = JS_UNDEFINED;
    st->method_handler = JS_UNDEFINED;
    st->owner_obj = JS_UNDEFINED;
    return st;
}

void grpc_stream_ref(grpc_stream_t* st)
{
    if (st)
        st->refcnt++;
}

void grpc_stream_unref(grpc_stream_t* st)
{
    if (!st)
        return;
    st->refcnt--;
    if (st->refcnt <= 0)
        grpc_stream_free_rt(st->rt, st);
}

void grpc_stream_unref_rt(JSRuntime* rt, grpc_stream_t* st)
{
    if (!st)
        return;
    st->refcnt--;
    if (st->refcnt <= 0)
        grpc_stream_free_rt(rt, st);
}

void grpc_stream_mark(JSRuntime* rt, grpc_stream_t* st, JS_MarkFunc* mark_func)
{
    uint32_t i;
    // Only mark when a single owner holds st; shared refcnt > 1 would double-decrement children in gc_decref.
    if (!st || st->refcnt != 1)
        return;
    JS_MarkValue(rt, st->resolve, mark_func);
    JS_MarkValue(rt, st->reject, mark_func);
    JS_MarkValue(rt, st->hdr_prom, mark_func);
    JS_MarkValue(rt, st->hdr_resolve, mark_func);
    JS_MarkValue(rt, st->hdr_reject, mark_func);
    JS_MarkValue(rt, st->trl_prom, mark_func);
    JS_MarkValue(rt, st->trl_resolve, mark_func);
    JS_MarkValue(rt, st->trl_reject, mark_func);
    JS_MarkValue(rt, st->resp_headers, mark_func);
    JS_MarkValue(rt, st->resp_trailers, mark_func);
    JS_MarkValue(rt, st->req_headers, mark_func);
    JS_MarkValue(rt, st->unary_msg, mark_func);
    JS_MarkValue(rt, st->iter_err, mark_func);
    JS_MarkValue(rt, st->codec_encode, mark_func);
    JS_MarkValue(rt, st->codec_decode, mark_func);
    JS_MarkValue(rt, st->method_handler, mark_func);
    JS_MarkValue(rt, st->owner_obj, mark_func);
    if (st->msgs) {
        for (i = st->mhead; i != st->mtail; i = (i + 1u) % st->mcap)
            JS_MarkValue(rt, st->msgs[i].val, mark_func);
    }
    if (st->waiters) {
        for (i = st->whead; i != st->wtail; i = (i + 1u) % st->wcap) {
            JS_MarkValue(rt, st->waiters[i].resolve, mark_func);
            JS_MarkValue(rt, st->waiters[i].reject, mark_func);
        }
    }
}

int grpc_stream_iter_push_msg(grpc_stream_t* st, JSValue msg, uint32_t wire_len)
{
    JSContext* ctx = st->ctx;
    if (st->whead != st->wtail) {
        grpc_waiter_t w = st->waiters[st->whead];
        st->whead = (st->whead + 1u) % st->wcap;
        grpc_stream_release_rx(st, wire_len);
        JSValue ir = grpc_make_iter_result(ctx, msg, 0);
        if (!JS_IsException(ir)) {
            grpc_call_js_1(ctx, w.resolve, ir);
            JS_FreeValue(ctx, ir);
        } else if (!JS_HasUncatchableException(ctx)) {
            JSValue ex = JS_GetException(ctx);
            grpc_call_js_1(ctx, w.reject, ex);
            JS_FreeValue(ctx, ex);
        }
        JS_FreeValue(ctx, w.resolve);
        JS_FreeValue(ctx, w.reject);
        return 0;
    }

    uint64_t qcap = (uint64_t)GRPC_STREAM_MSG_QUEUE_CAP;
    if (st->conn && (uint64_t)st->conn->max_msg_bytes > qcap)
        qcap = (uint64_t)st->conn->max_msg_bytes;
    if (st->msgs_bytes + (uint64_t)wire_len > qcap) {
        JS_FreeValue(ctx, msg);
        return GRPCK_ERR_FLOW;
    }

    uint32_t next_tail = st->mcap ? (st->mtail + 1u) % st->mcap : 0u;
    if (st->mcap == 0 || next_tail == st->mhead) {
        uint32_t ncap = st->mcap ? st->mcap * 2u : 16u;
        grpc_msg_item_t* nm = (grpc_msg_item_t*)malloc((size_t)ncap * sizeof(grpc_msg_item_t));
        if (!nm) {
            JS_FreeValue(ctx, msg);
            return -1;
        }
        uint32_t n = 0;
        if (st->msgs && st->mcap > 0u) {
            for (uint32_t i = st->mhead; i != st->mtail; i = (i + 1u) % st->mcap)
                nm[n++] = st->msgs[i];
            free(st->msgs);
        }
        st->msgs = nm;
        st->mhead = 0;
        st->mtail = n;
        st->mcap = ncap;
    }
    st->msgs[st->mtail].val = msg;
    st->msgs[st->mtail].wire_len = wire_len;
    st->mtail = (st->mtail + 1u) % st->mcap;
    st->msgs_bytes += (uint64_t)wire_len;
    return 0;
}

void grpc_stream_iter_finish(grpc_stream_t* st, JSValue err)
{
    JSContext* ctx = st->ctx;
    if (st->iter_done) {
        JS_FreeValue(ctx, err);
        return;
    }
    st->iter_done = 1;
    if (!JS_IsUndefined(err)) {
        st->iter_has_err = 1;
        JS_FreeValue(ctx, st->iter_err);
        st->iter_err = err;
    }
    if (grpc_in_final)
        return;
    while (st->whead != st->wtail) {
        grpc_waiter_t w = st->waiters[st->whead];
        st->whead = (st->whead + 1u) % st->wcap;
        if (st->iter_has_err && !w.is_return) {
            grpc_call_js_1(ctx, w.reject, st->iter_err);
        } else {
            JSValue ir = grpc_make_iter_result(ctx, JS_UNDEFINED, 1);
            if (!JS_IsException(ir)) {
                grpc_call_js_1(ctx, w.resolve, ir);
                JS_FreeValue(ctx, ir);
            } else if (!JS_HasUncatchableException(ctx)) {
                dyn_exc_drop(ctx);
            }
        }
        JS_FreeValue(ctx, w.resolve);
        JS_FreeValue(ctx, w.reject);
    }
}

JSValue grpc_stream_iter_next(JSContext* ctx, grpc_stream_t* st)
{
    JSValue fns[2];
    JSValue prom = JS_NewPromiseCapability(ctx, fns);
    if (JS_IsException(prom))
        return JS_EXCEPTION;

    if (st->mhead != st->mtail) {
        grpc_msg_item_t item = st->msgs[st->mhead];
        st->mhead = (st->mhead + 1u) % st->mcap;
        if (st->msgs_bytes >= (uint64_t)item.wire_len)
            st->msgs_bytes -= (uint64_t)item.wire_len;
        else
            st->msgs_bytes = 0;
        grpc_stream_release_rx(st, item.wire_len);
        if (st->mhead == st->mtail && st->lpm_unreleased > 0
            && (uint64_t)st->recv_unacked + (uint64_t)st->lpm_unreleased >= GRPC_STREAM_RECV_WINDOW / 2u) {
            uint32_t rel = st->lpm_unreleased;
            st->lpm_unreleased = 0;
            grpc_stream_release_rx(st, rel);
        }
        JSValue ir = grpc_make_iter_result(ctx, item.val, 0);
        if (!JS_IsException(ir)) {
            grpc_call_js_1(ctx, fns[0], ir);
            JS_FreeValue(ctx, ir);
        } else if (!JS_HasUncatchableException(ctx)) {
            JSValue ex = JS_GetException(ctx);
            grpc_call_js_1(ctx, fns[1], ex);
            JS_FreeValue(ctx, ex);
        }
        JS_FreeValue(ctx, fns[0]);
        JS_FreeValue(ctx, fns[1]);
        return prom;
    }

    if (st->iter_done) {
        if (st->iter_has_err) {
            JSValue err = st->iter_err;
            st->iter_err = JS_UNDEFINED;
            st->iter_has_err = 0;
            grpc_call_js_1(ctx, fns[1], err);
            JS_FreeValue(ctx, err);
        } else {
            JSValue ir = grpc_make_iter_result(ctx, JS_UNDEFINED, 1);
            if (!JS_IsException(ir)) {
                grpc_call_js_1(ctx, fns[0], ir);
                JS_FreeValue(ctx, ir);
            } else if (!JS_HasUncatchableException(ctx)) {
                dyn_exc_drop(ctx);
            }
        }
        JS_FreeValue(ctx, fns[0]);
        JS_FreeValue(ctx, fns[1]);
        return prom;
    }

    uint32_t next_tail = st->wcap ? (st->wtail + 1u) % st->wcap : 0u;
    if (st->wcap == 0 || next_tail == st->whead) {
        uint32_t ncap = st->wcap ? st->wcap * 2u : 8u;
        grpc_waiter_t* nw = (grpc_waiter_t*)malloc((size_t)ncap * sizeof(grpc_waiter_t));
        if (!nw) {
            JS_FreeValue(ctx, fns[0]);
            JS_FreeValue(ctx, fns[1]);
            JS_FreeValue(ctx, prom);
            return JS_ThrowOutOfMemory(ctx);
        }
        uint32_t n = 0;
        if (st->waiters && st->wcap > 0u) {
            for (uint32_t i = st->whead; i != st->wtail; i = (i + 1u) % st->wcap)
                nw[n++] = st->waiters[i];
            free(st->waiters);
        }
        st->waiters = nw;
        st->whead = 0;
        st->wtail = n;
        st->wcap = ncap;
    }
    st->waiters[st->wtail].resolve = fns[0];
    st->waiters[st->wtail].reject = fns[1];
    st->waiters[st->wtail].is_return = 0;
    st->wtail = (st->wtail + 1u) % st->wcap;
    return prom;
}

JSValue grpc_stream_iter_return(JSContext* ctx, grpc_stream_t* st)
{
    JSValue fns[2];
    JSValue prom = JS_NewPromiseCapability(ctx, fns);
    if (JS_IsException(prom))
        return JS_EXCEPTION;

    if (!st->closed && !st->is_server)
        grpc_stream_cancel(st, GRPCK_STATUS_CANCELLED, "Stream cancelled");
    else
        grpc_stream_iter_finish(st, JS_UNDEFINED);

    JSValue ir = grpc_make_iter_result(ctx, JS_UNDEFINED, 1);
    if (!JS_IsException(ir)) {
        grpc_call_js_1(ctx, fns[0], ir);
        JS_FreeValue(ctx, ir);
    } else if (!JS_HasUncatchableException(ctx)) {
        dyn_exc_drop(ctx);
    }
    JS_FreeValue(ctx, fns[0]);
    JS_FreeValue(ctx, fns[1]);
    return prom;
}

static size_t grpc_conn_outbound_cap(const grpc_h2_conn_t* c)
{
    size_t cap = (size_t)GRPC_OUTBOUND_QUEUE_CAP;
    if (c && (size_t)c->max_msg_bytes > cap)
        cap = (size_t)c->max_msg_bytes;
    return cap;
}

static int grpc_conn_flush_direct(grpc_h2_conn_t* c)
{
    if (!c || c->obuf.len == 0 || c->fd < 0 || c->state == GRPC_CONN_CLOSED)
        return 0;
    if (c->state == GRPC_CONN_CONNECTING || c->state == GRPC_CONN_TLS_HS)
        return 0;
    if (dyn_aio_send(c->aio, c->fd, c->obuf.p, c->obuf.len, 0, NULL, NULL) < 0)
        return -1;
    grpck_buf_reset(&c->obuf);
    c->flush_pending = 0;
    return 0;
}

static int grpc_conn_flush(grpc_h2_conn_t* c)
{
    if (!c || c->obuf.len == 0 || c->fd < 0 || c->state == GRPC_CONN_CLOSED)
        return 0;
    if (c->state == GRPC_CONN_CONNECTING || c->state == GRPC_CONN_TLS_HS)
        return 0;
    size_t out_cap = grpc_conn_outbound_cap(c);
    size_t queued = dyn_aio_queued(c->aio, c->fd);
    if (queued > 0 && queued + c->obuf.len > out_cap) {
        if (c->obuf.len > out_cap)
            return -1;
        c->flush_pending = 1;
        return 0;
    }
    if (dyn_aio_send(c->aio, c->fd, c->obuf.p, c->obuf.len, 0, NULL, NULL) < 0)
        return -1;
    grpck_buf_reset(&c->obuf);
    c->flush_pending = 0;
    return 0;
}

static void grpc_conn_cb_exit(grpc_h2_conn_t* c);

static JSValue grpc_conn_flush_job(JSContext* ctx, int argc, JSValueConst* argv)
{
    (void)ctx;
    if (argc < 1)
        return JS_UNDEFINED;
    grpc_h2_conn_t* c = (grpc_h2_conn_t*)JS_GetOpaque(argv[0], grpc_flush_box_class_id);
    if (!c)
        return JS_UNDEFINED;
    c->flush_scheduled = 0;
    if (c->state == GRPC_CONN_CLOSED || c->closing || c->obuf.len == 0)
        return JS_UNDEFINED;
    c->cb_depth++;
    if (grpc_conn_flush(c) < 0)
        grpc_conn_close(c, GRPCK_H2_ENHANCE_YOUR_CALM, GRPCK_STATUS_RESOURCE_EXHAUSTED,
            "Outbound buffer limit exceeded");
    grpc_conn_cb_exit(c);
    return JS_UNDEFINED;
}

static int grpc_conn_flush_soon(grpc_h2_conn_t* c)
{
    if (!c || c->obuf.len == 0 || c->fd < 0 || c->state == GRPC_CONN_CLOSED)
        return 0;
    if (c->state == GRPC_CONN_CONNECTING || c->state == GRPC_CONN_TLS_HS)
        return 0;
    if (c->obuf.len >= (size_t)GRPC_FLUSH_COALESCE_BYTES || grpc_in_final)
        return grpc_conn_flush(c);
    c->flush_pending = 1;
    if (c->in_parse || c->flush_scheduled)
        return 0;
    if (JS_IsUndefined(c->flush_box)) {
        JSValue box = JS_NewObjectClass(c->ctx, (int)grpc_flush_box_class_id);
        if (JS_IsException(box)) {
            if (!JS_HasUncatchableException(c->ctx))
                dyn_exc_drop(c->ctx);
            return grpc_conn_flush(c);
        }
        // Weak non-owning handle cleared to NULL in grpc_conn_destroy before freeing.
        JS_SetOpaque(box, c);
        c->flush_box = box;
    }
    if (JS_EnqueueJob(c->ctx, grpc_conn_flush_job, 1, &c->flush_box) < 0) {
        if (!JS_HasUncatchableException(c->ctx))
            dyn_exc_drop(c->ctx);
        return grpc_conn_flush(c);
    }
    c->flush_scheduled = 1;
    return 0;
}

static void grpc_conn_credit_rx(grpc_h2_conn_t* c, uint32_t bytes)
{
    if (!c || bytes == 0 || c->state != GRPC_CONN_OPEN || c->closing)
        return;
    c->recv_conn_unacked += bytes;
    if (c->recv_conn_unacked >= GRPC_CONN_RECV_WINDOW / 2u) {
        (void)grpck_h2_write_window_update(&c->obuf, 0u, c->recv_conn_unacked);
        c->recv_conn_win += (int64_t)c->recv_conn_unacked;
        c->recv_conn_unacked = 0;
        (void)grpc_conn_flush_soon(c);
    }
}

static void grpc_stream_release_rx(grpc_stream_t* st, uint32_t bytes)
{
    if (!st || bytes == 0 || st->rx_held_bytes == 0)
        return;
    if (bytes > st->rx_held_bytes)
        bytes = st->rx_held_bytes;
    st->rx_held_bytes -= bytes;
    grpc_h2_conn_t* c = st->conn;
    if (!c || c->state != GRPC_CONN_OPEN || c->closing)
        return;
    grpc_conn_credit_rx(c, bytes);
    if (!st->closed && !st->remote_end && c->state == GRPC_CONN_OPEN) {
        st->recv_unacked += bytes;
        if (st->recv_unacked >= GRPC_STREAM_RECV_WINDOW / 2u) {
            (void)grpck_h2_write_window_update(&c->obuf, st->id, st->recv_unacked);
            st->recv_win += (int64_t)st->recv_unacked;
            st->recv_unacked = 0;
            (void)grpc_conn_flush_soon(c);
        }
    }
}

static int grpc_conn_record_rst(grpc_h2_conn_t* c, uint64_t now_ms)
{
    uint64_t sec = now_ms / 1000u;
    if (c->rst_total == 0) {
        c->rst_last_sec = sec;
    } else if (sec > c->rst_last_sec) {
        uint64_t diff = sec - c->rst_last_sec;
        if (diff >= (uint64_t)GRPC_RST_WINDOW_SEC) {
            memset(c->rst_buckets, 0, sizeof(c->rst_buckets));
            c->rst_total = 0;
        } else {
            for (uint64_t k = 1; k <= diff; k++) {
                size_t idx = (size_t)((c->rst_last_sec + k) % (uint64_t)GRPC_RST_WINDOW_SEC);
                c->rst_total -= c->rst_buckets[idx];
                c->rst_buckets[idx] = 0;
            }
        }
        c->rst_last_sec = sec;
    }
    size_t cur = (size_t)(sec % (uint64_t)GRPC_RST_WINDOW_SEC);
    c->rst_buckets[cur]++;
    c->rst_total++;
    return c->rst_total > GRPC_RST_MAX_PER_WINDOW ? -1 : 0;
}

static grpc_stream_t* grpc_conn_find_stream(grpc_h2_conn_t* c, uint32_t id)
{
    for (size_t i = 0; i < c->nstreams; i++) {
        if (c->streams[i]->id == id)
            return c->streams[i];
    }
    return NULL;
}

static int grpc_conn_add_stream(grpc_h2_conn_t* c, grpc_stream_t* st)
{
    if (c->nstreams == c->cap_streams) {
        size_t ncap = c->cap_streams ? c->cap_streams * 2u : 16u;
        grpc_stream_t** ns = (grpc_stream_t**)realloc(c->streams, ncap * sizeof(*ns));
        if (!ns)
            return -1;
        c->streams = ns;
        c->cap_streams = ncap;
    }
    // Connection holds its own ref, independent of caller's local ref.
    grpc_stream_ref(st);
    c->streams[c->nstreams++] = st;
    st->in_conn = 1;
    st->conn = c;
    c->last_activity_ms = dyn_timer_now_ms();
    return 0;
}

static void grpc_conn_detach_stream(grpc_h2_conn_t* c, grpc_stream_t* st)
{
    if (!c || !st || !st->in_conn)
        return;
    if (st->rx_held_bytes > 0) {
        uint32_t held = st->rx_held_bytes;
        st->rx_held_bytes = 0;
        st->lpm_unreleased = 0;
        grpc_conn_credit_rx(c, held);
    }
    for (size_t i = 0; i < c->nstreams; i++) {
        if (c->streams[i] == st) {
            c->streams[i] = c->streams[c->nstreams - 1u];
            c->nstreams--;
            break;
        }
    }
    st->in_conn = 0;
    st->conn = NULL;
    c->last_activity_ms = dyn_timer_now_ms();
    grpc_stream_unref(st);
    if (!c->is_server && c->client)
        grpc_client_release_if_idle(c->client);
}

static int grpc_server_emit_trailers_now(grpc_stream_t* st, int status_code,
    const char* details, const grpc_meta_t* extra_meta);

static int grpc_stream_drain_send_q(grpc_stream_t* st)
{
    grpc_h2_conn_t* c = st->conn;
    if (!c || c->state != GRPC_CONN_OPEN || st->closed || st->local_end)
        return 0;
    size_t out_cap = grpc_conn_outbound_cap(c);
    while (st->send_q_pos < st->send_q.len) {
        if (dyn_aio_queued(c->aio, c->fd) + c->obuf.len >= out_cap)
            return grpc_conn_flush_soon(c);
        int64_t avail = c->send_conn_win < st->send_win ? c->send_conn_win : st->send_win;
        if (avail <= 0)
            return grpc_conn_flush_soon(c);
        size_t rem = st->send_q.len - st->send_q_pos;
        size_t chunk = rem;
        if ((int64_t)chunk > avail)
            chunk = (size_t)avail;
        if (chunk > (size_t)c->peer_max_frame_size)
            chunk = (size_t)c->peer_max_frame_size;
        int is_last = (st->send_q_pos + chunk == st->send_q.len) && st->send_q_end;
        if (grpck_h2_write_frame(&c->obuf, GRPCK_H2_DATA,
                is_last ? GRPCK_H2_FLAG_END_STREAM : 0u,
                st->id, st->send_q.p + st->send_q_pos, (uint32_t)chunk)
            != GRPCK_OK)
            return -1;
        st->send_q_pos += chunk;
        c->send_conn_win -= (int64_t)chunk;
        st->send_win -= (int64_t)chunk;
        if (is_last)
            st->local_end = 1;
    }
    if (st->send_q_pos == st->send_q.len) {
        grpck_buf_reset(&st->send_q);
        st->send_q_pos = 0;
        if (st->pending_trailers && st->is_server) {
            int status = st->pending_status;
            char* det = st->pending_details;
            grpc_meta_t* md = st->pending_trailers_md;
            st->pending_trailers = 0;
            st->pending_details = NULL;
            st->pending_trailers_md = NULL;
            int rc = grpc_server_emit_trailers_now(st, status, det, md);
            free(det);
            if (md) {
                grpc_meta_free_fields(md);
                free(md);
            }
            return rc;
        }
        if (st->send_q_end && !st->local_end) {
            if (grpck_h2_write_frame(&c->obuf, GRPCK_H2_DATA,
                    GRPCK_H2_FLAG_END_STREAM, st->id, NULL, 0u)
                != GRPCK_OK)
                return -1;
            st->local_end = 1;
        }
    }
    return grpc_conn_flush_soon(c);
}

static void grpc_conn_drain_all_send_q(grpc_h2_conn_t* c)
{
    size_t i = 0;
    while (i < c->nstreams) {
        grpc_stream_t* st = c->streams[i];
        if (st->send_q_pos < st->send_q.len || (st->send_q_end && !st->local_end) || st->pending_trailers) {
            size_t prev_n = c->nstreams;
            (void)grpc_stream_drain_send_q(st);
            if (c->nstreams < prev_n)
                continue;
        }
        i++;
    }
}

static void grpc_stream_fail_client(grpc_stream_t* st, int code, const char* msg, JSValueConst trailers)
{
    JSContext* ctx = st->ctx;
    if (st->closed)
        return;
    st->closed = 1;
    if (grpc_in_final)
        return;
    JSValue err = grpc_make_error(ctx, code, msg ? msg : grpck_status_name(code), trailers);
    if (JS_IsException(err)) {
        if (!JS_HasUncatchableException(ctx))
            dyn_exc_drop(ctx);
        err = JS_UNDEFINED;
    }
    grpc_stream_settle_hdr(st, JS_UNDEFINED, err);
    grpc_stream_settle_trl(st, JS_UNDEFINED, err);
    if (JS_IsFunction(ctx, st->reject)) {
        grpc_call_js_1(ctx, st->reject, err);
        JS_FreeValue(ctx, st->resolve);
        JS_FreeValue(ctx, st->reject);
        st->resolve = JS_UNDEFINED;
        st->reject = JS_UNDEFINED;
    }
    grpc_stream_iter_finish(st, JS_DupValue(ctx, err));
    JS_FreeValue(ctx, err);
    JS_FreeValue(ctx, st->unary_msg);
    st->unary_msg = JS_UNDEFINED;
    st->has_unary_msg = 0;
    JS_FreeValue(ctx, st->codec_encode);
    st->codec_encode = JS_UNDEFINED;
    JS_FreeValue(ctx, st->codec_decode);
    st->codec_decode = JS_UNDEFINED;
    JS_FreeValue(ctx, st->method_handler);
    st->method_handler = JS_UNDEFINED;
    JS_FreeValue(ctx, st->owner_obj);
    st->owner_obj = JS_UNDEFINED;
    if (st->kind == GRPC_KIND_UNARY) {
        JS_FreeValue(ctx, st->resp_headers);
        st->resp_headers = JS_UNDEFINED;
        JS_FreeValue(ctx, st->resp_trailers);
        st->resp_trailers = JS_UNDEFINED;
        JS_FreeValue(ctx, st->iter_err);
        st->iter_err = JS_UNDEFINED;
    }
}

static void grpc_stream_complete_client(grpc_stream_t* st, int code, const char* details)
{
    JSContext* ctx = st->ctx;
    if (st->closed)
        return;
    st->closed = 1;
    if (grpc_in_final)
        return;

    if (JS_IsUndefined(st->resp_headers)) {
        JSValue mh = grpc_meta_new_js(ctx, NULL);
        if (!JS_IsException(mh))
            st->resp_headers = mh;
        else if (!JS_HasUncatchableException(ctx))
            dyn_exc_drop(ctx);
    }
    if (JS_IsUndefined(st->resp_trailers)) {
        JSValue mt = grpc_meta_new_js(ctx, NULL);
        if (!JS_IsException(mt))
            st->resp_trailers = mt;
        else if (!JS_HasUncatchableException(ctx))
            dyn_exc_drop(ctx);
    }

    if (code != GRPCK_STATUS_OK) {
        JSValue err = grpc_make_error(ctx, code, details ? details : grpck_status_name(code),
            st->resp_trailers);
        if (JS_IsException(err)) {
            if (!JS_HasUncatchableException(ctx))
                dyn_exc_drop(ctx);
            err = JS_UNDEFINED;
        }
        grpc_stream_settle_hdr(st, st->resp_headers, JS_UNDEFINED);
        grpc_stream_settle_trl(st, st->resp_trailers, JS_UNDEFINED);
        if (JS_IsFunction(ctx, st->reject)) {
            grpc_call_js_1(ctx, st->reject, err);
            JS_FreeValue(ctx, st->resolve);
            JS_FreeValue(ctx, st->reject);
            st->resolve = JS_UNDEFINED;
            st->reject = JS_UNDEFINED;
        }
        grpc_stream_iter_finish(st, JS_DupValue(ctx, err));
        JS_FreeValue(ctx, err);
        return;
    }

    grpc_stream_settle_hdr(st, st->resp_headers, JS_UNDEFINED);
    grpc_stream_settle_trl(st, st->resp_trailers, JS_UNDEFINED);

    if (st->kind == GRPC_KIND_UNARY || st->kind == GRPC_KIND_CLIENT_STREAM) {
        if (!st->has_unary_msg) {
            JSValue err = grpc_make_error(ctx, GRPCK_STATUS_UNIMPLEMENTED,
                "Expected a response message but received none", st->resp_trailers);
            if (!JS_IsException(err)) {
                grpc_call_js_1(ctx, st->reject, err);
                JS_FreeValue(ctx, err);
            } else if (!JS_HasUncatchableException(ctx)) {
                dyn_exc_drop(ctx);
            }
        } else if (JS_IsFunction(ctx, st->resolve)) {
            JSValue res = JS_NewObject(ctx);
            if (!JS_IsException(res)) {
                if (JS_DefinePropertyValueStr(ctx, res, "message",
                        JS_DupValue(ctx, st->unary_msg), JS_PROP_C_W_E)
                        >= 0
                    && JS_DefinePropertyValueStr(ctx, res, "headers",
                           JS_DupValue(ctx, st->resp_headers), JS_PROP_C_W_E)
                        >= 0
                    && JS_DefinePropertyValueStr(ctx, res, "trailers",
                           JS_DupValue(ctx, st->resp_trailers), JS_PROP_C_W_E)
                        >= 0
                    && JS_DefinePropertyValueStr(ctx, res, "status",
                           JS_NewInt32(ctx, GRPCK_STATUS_OK), JS_PROP_C_W_E)
                        >= 0) {
                    grpc_call_js_1(ctx, st->resolve, res);
                }
                JS_FreeValue(ctx, res);
            } else if (!JS_HasUncatchableException(ctx)) {
                dyn_exc_drop(ctx);
            }
        }
        JS_FreeValue(ctx, st->resolve);
        JS_FreeValue(ctx, st->reject);
        st->resolve = JS_UNDEFINED;
        st->reject = JS_UNDEFINED;
    } else {
        grpc_stream_iter_finish(st, JS_UNDEFINED);
    }
}

static int grpc_append_meta_headers(grpck_hlist_t* hl, const grpc_meta_t* m)
{
    if (!m)
        return 0;
    for (size_t i = 0; i < m->len; i++) {
        const grpc_meta_entry_t* e = &m->items[i];
        if (e->is_bin) {
            grpck_buf_t b64;
            grpck_buf_init(&b64);
            if (grpck_meta_b64_encode(e->val, e->val_len, &b64) != GRPCK_OK) {
                grpck_buf_free(&b64);
                return -1;
            }
            grpck_err_t rc = grpck_hlist_add(hl, e->key, e->key_len,
                (const char*)b64.p, b64.len);
            grpck_buf_free(&b64);
            if (rc != GRPCK_OK)
                return -1;
        } else {
            if (grpck_hlist_add(hl, e->key, e->key_len,
                    (const char*)e->val, e->val_len)
                != GRPCK_OK)
                return -1;
        }
    }
    return 0;
}

static int grpc_is_reserved_header(const char* name, size_t nlen)
{
    if (nlen > 0 && name[0] == ':')
        return 1;
    if (nlen == 12 && memcmp(name, "content-type", 12) == 0)
        return 1;
    if (nlen == 2 && memcmp(name, "te", 2) == 0)
        return 1;
    if (nlen == 10 && memcmp(name, "user-agent", 10) == 0)
        return 1;
    if (nlen >= 5 && memcmp(name, "grpc-", 5) == 0)
        return 1;
    return 0;
}

static void grpc_extract_meta_from_hlist(grpc_meta_t* dst, const grpck_hlist_t* hl)
{
    for (size_t i = 0; i < hl->len; i++) {
        const grpck_header_t* h = &hl->items[i];
        if (grpc_is_reserved_header(h->name, h->name_len))
            continue;
        if (!grpck_meta_key_valid(h->name, h->name_len))
            continue;
        if (grpck_meta_is_bin(h->name, h->name_len)) {
            grpck_buf_t dec;
            grpck_buf_init(&dec);
            if (grpck_meta_b64_decode(h->value, h->value_len, &dec) == GRPCK_OK)
                (void)grpc_meta_add_raw(dst, h->name, h->name_len, dec.p, dec.len, 1);
            grpck_buf_free(&dec);
        } else {
            (void)grpc_meta_add_raw(dst, h->name, h->name_len,
                (const uint8_t*)h->value, h->value_len, 0);
        }
    }
}

static int grpc_send_encoded_headers(grpc_h2_conn_t* c, uint32_t stream_id,
    uint8_t end_stream, const grpck_hlist_t* hl)
{
    grpck_buf_t blk;
    grpck_buf_init(&blk);
    if (grpck_hpack_encode(&c->hpack_enc, hl->items, hl->len, &blk) != GRPCK_OK) {
        grpck_buf_free(&blk);
        return -1;
    }
    grpck_err_t rc = grpck_h2_write_headers(&c->obuf, stream_id, end_stream,
        blk.p, blk.len, c->peer_max_frame_size);
    grpck_buf_free(&blk);
    if (rc != GRPCK_OK)
        return -1;
    return grpc_conn_flush_soon(c);
}

static const char* grpc_enc_str(grpck_enc_t enc)
{
    switch (enc) {
    case GRPCK_ENC_IDENTITY:
        return "identity";
    case GRPCK_ENC_GZIP:
        return "gzip";
    case GRPCK_ENC_DEFLATE:
        return "deflate";
    }
    return "identity";
}

static int grpc_send_client_request_headers(grpc_h2_conn_t* c, grpc_stream_t* st)
{
    grpck_hlist_t hl;
    const char* scheme = c->use_tls ? "https" : "http";
    const char* auth = (c->client && c->client->authority) ? c->client->authority : "localhost";

    if (st->req_sent)
        return 0;
    if (st->id == 0) {
        st->id = c->next_stream_id;
        c->next_stream_id += 2u;
    }

    grpck_hlist_init(&hl);
    if (grpck_hlist_add(&hl, ":method", 7, "POST", 4) != GRPCK_OK
        || grpck_hlist_add(&hl, ":scheme", 7, scheme, strlen(scheme)) != GRPCK_OK
        || grpck_hlist_add(&hl, ":path", 5, st->path, st->path_len) != GRPCK_OK
        || grpck_hlist_add(&hl, ":authority", 10, auth, strlen(auth)) != GRPCK_OK
        || grpck_hlist_add(&hl, "content-type", 12, "application/grpc", 16) != GRPCK_OK
        || grpck_hlist_add(&hl, "te", 2, "trailers", 8) != GRPCK_OK
        || grpck_hlist_add(&hl, "user-agent", 10, "dynajs-grpc/1.0", 15) != GRPCK_OK
        || grpck_hlist_add(&hl, "grpc-accept-encoding", 20, "identity,gzip,deflate", 21) != GRPCK_OK) {
        grpck_hlist_free(&hl);
        return -1;
    }
    if (st->send_enc != GRPCK_ENC_IDENTITY) {
        const char* es = grpc_enc_str(st->send_enc);
        if (grpck_hlist_add(&hl, "grpc-encoding", 13, es, strlen(es)) != GRPCK_OK) {
            grpck_hlist_free(&hl);
            return -1;
        }
    }
    if (st->req_timeout_ms > 0) {
        char tbuf[16];
        size_t tlen = 0;
        if (grpck_timeout_encode_ms(st->req_timeout_ms, tbuf, &tlen) == GRPCK_OK) {
            if (grpck_hlist_add(&hl, "grpc-timeout", 12, tbuf, tlen) != GRPCK_OK) {
                grpck_hlist_free(&hl);
                return -1;
            }
        }
    }
    if (grpc_append_meta_headers(&hl, st->req_meta_copy) < 0) {
        grpck_hlist_free(&hl);
        return -1;
    }
    int rc = grpc_send_encoded_headers(c, st->id, 0u, &hl);
    grpck_hlist_free(&hl);
    if (rc < 0)
        return -1;
    st->req_sent = 1;
    st->headers_sent = 1;

    if (st->has_init_payload) {
        uint8_t* p = st->init_payload;
        size_t plen = st->init_payload_len;
        st->init_payload = NULL;
        st->init_payload_len = 0;
        st->has_init_payload = 0;
        int src = grpc_stream_send_message(st, p, plen);
        free(p);
        if (src < 0)
            return -1;
        if (st->kind == GRPC_KIND_UNARY || st->kind == GRPC_KIND_SERVER_STREAM)
            return grpc_stream_send_end(st);
    }
    return grpc_stream_drain_send_q(st);
}

int grpc_conn_start_client_stream(grpc_h2_conn_t* c, grpc_stream_t* st)
{
    if (!c || c->state == GRPC_CONN_CLOSED || c->state == GRPC_CONN_GOAWAY) {
        grpc_stream_fail_client(st, GRPCK_STATUS_UNAVAILABLE, "Client is closed", JS_UNDEFINED);
        return -1;
    }
    if (grpc_conn_add_stream(c, st) < 0) {
        grpc_stream_fail_client(st, GRPCK_STATUS_RESOURCE_EXHAUSTED, "Out of memory", JS_UNDEFINED);
        return -1;
    }
    if (c->state == GRPC_CONN_OPEN) {
        if (grpc_send_client_request_headers(c, st) < 0) {
            grpc_stream_fail_client(st, GRPCK_STATUS_UNAVAILABLE, "Failed to send request", JS_UNDEFINED);
            grpc_conn_detach_stream(c, st);
            return -1;
        }
    }
    return 0;
}

int grpc_stream_send_message(grpc_stream_t* st, const uint8_t* payload, size_t len)
{
    grpc_h2_conn_t* c;
    uint8_t compressed = 0;
    uint8_t* comp_buf = NULL;
    size_t comp_len = 0;
    const uint8_t* body = payload;
    size_t body_len = len;

    if (!st || st->closed || st->local_end || st->pending_trailers || !st->conn)
        return -1;
    c = st->conn;
    if (len > c->max_msg_bytes)
        return GRPCK_ERR_LIMIT;
    if (st->is_server && !st->headers_sent) {
        if (grpc_server_send_headers(st) < 0)
            return -1;
    }
    if (st->send_enc != GRPCK_ENC_IDENTITY && len > 0) {
        if (grpck_compress(st->send_enc, payload, len, &comp_buf, &comp_len) != GRPCK_OK)
            return -1;
        body = comp_buf;
        body_len = comp_len;
        compressed = 1;
    }
    size_t out_cap = grpc_conn_outbound_cap(c);
    size_t pending_q = st->send_q.len > st->send_q_pos ? st->send_q.len - st->send_q_pos : 0u;
    if (pending_q > 0 && pending_q + body_len + 5u > out_cap) {
        free(comp_buf);
        return GRPCK_ERR_LIMIT;
    }
    grpck_err_t rc = grpck_lpm_encode(&st->send_q, compressed, body, body_len, c->max_msg_bytes);
    free(comp_buf);
    if (rc != GRPCK_OK)
        return rc == GRPCK_ERR_LIMIT ? GRPCK_ERR_LIMIT : -1;
    if (c->state == GRPC_CONN_OPEN && st->headers_sent)
        return grpc_stream_drain_send_q(st);
    return 0;
}

int grpc_stream_send_end(grpc_stream_t* st)
{
    if (!st || st->closed || st->local_end || !st->conn)
        return 0;
    st->send_q_end = 1;
    if (st->conn->state == GRPC_CONN_OPEN && st->headers_sent)
        return grpc_stream_drain_send_q(st);
    return 0;
}

void grpc_stream_cancel(grpc_stream_t* st, int status_code, const char* reason)
{
    if (!st || st->closed)
        return;
    grpc_h2_conn_t* c = st->conn;
    if (c && c->state == GRPC_CONN_OPEN && st->id > 0 && st->headers_sent) {
        (void)grpck_h2_write_rst_stream(&c->obuf, st->id, GRPCK_H2_CANCEL);
        (void)grpc_conn_flush_soon(c);
    }
    st->cancelled = 1;
    if (!st->is_server)
        grpc_stream_fail_client(st, status_code, reason ? reason : "Cancelled", JS_UNDEFINED);
    else {
        st->closed = 1;
        grpc_stream_iter_finish(st, JS_UNDEFINED);
    }
    if (c)
        grpc_conn_detach_stream(c, st);
}

int grpc_server_send_headers(grpc_stream_t* st)
{
    grpc_h2_conn_t* c;
    grpck_hlist_t hl;
    if (!st || !st->is_server || st->headers_sent || st->closed || !st->conn)
        return 0;
    c = st->conn;
    grpck_hlist_init(&hl);
    if (grpck_hlist_add(&hl, ":status", 7, "200", 3) != GRPCK_OK
        || grpck_hlist_add(&hl, "content-type", 12, "application/grpc", 16) != GRPCK_OK) {
        grpck_hlist_free(&hl);
        return -1;
    }
    if (st->send_enc != GRPCK_ENC_IDENTITY) {
        const char* es = grpc_enc_str(st->send_enc);
        if (grpck_hlist_add(&hl, "grpc-encoding", 13, es, strlen(es)) != GRPCK_OK) {
            grpck_hlist_free(&hl);
            return -1;
        }
    }
    if (!JS_IsUndefined(st->resp_headers)) {
        grpc_meta_t* hm = grpc_meta_get(st->resp_headers);
        if (hm && grpc_append_meta_headers(&hl, hm) < 0) {
            grpck_hlist_free(&hl);
            return -1;
        }
    }
    int rc = grpc_send_encoded_headers(c, st->id, 0u, &hl);
    grpck_hlist_free(&hl);
    if (rc < 0)
        return -1;
    st->headers_sent = 1;
    return 0;
}

static int grpc_server_emit_trailers_now(grpc_stream_t* st, int status_code,
    const char* details, const grpc_meta_t* extra_meta)
{
    grpc_h2_conn_t* c = st->conn;
    grpck_hlist_t hl;
    char sbuf[16];
    int slen;

    if (!c || st->trailers_sent || st->closed)
        return 0;
    grpck_hlist_init(&hl);
    if (!st->headers_sent) {
        if (grpck_hlist_add(&hl, ":status", 7, "200", 3) != GRPCK_OK
            || grpck_hlist_add(&hl, "content-type", 12, "application/grpc", 16) != GRPCK_OK) {
            grpck_hlist_free(&hl);
            return -1;
        }
        if (!JS_IsUndefined(st->resp_headers)) {
            grpc_meta_t* hm = grpc_meta_get(st->resp_headers);
            if (hm && grpc_append_meta_headers(&hl, hm) < 0) {
                grpck_hlist_free(&hl);
                return -1;
            }
        }
    }
    if (status_code < 0 || status_code > 16)
        status_code = GRPCK_STATUS_UNKNOWN;
    slen = snprintf(sbuf, sizeof sbuf, "%d", status_code);
    if (grpck_hlist_add(&hl, "grpc-status", 11, sbuf, (size_t)slen) != GRPCK_OK) {
        grpck_hlist_free(&hl);
        return -1;
    }
    if (details && details[0]) {
        grpck_buf_t enc;
        grpck_buf_init(&enc);
        if (grpck_msg_encode((const uint8_t*)details, strlen(details), &enc) == GRPCK_OK)
            (void)grpck_hlist_add(&hl, "grpc-message", 12, (const char*)enc.p, enc.len);
        grpck_buf_free(&enc);
    }
    if (!JS_IsUndefined(st->resp_trailers)) {
        grpc_meta_t* tm = grpc_meta_get(st->resp_trailers);
        if (tm && grpc_append_meta_headers(&hl, tm) < 0) {
            grpck_hlist_free(&hl);
            return -1;
        }
    }
    if (extra_meta && grpc_append_meta_headers(&hl, extra_meta) < 0) {
        grpck_hlist_free(&hl);
        return -1;
    }
    int rc = grpc_send_encoded_headers(c, st->id, 1u, &hl);
    grpck_hlist_free(&hl);
    st->headers_sent = 1;
    st->trailers_sent = 1;
    st->local_end = 1;
    st->closed = 1;
    grpc_conn_detach_stream(c, st);
    return rc;
}

int grpc_server_send_trailers(grpc_stream_t* st, int status_code, const char* details,
    const grpc_meta_t* extra_meta)
{
    if (!st || !st->is_server || st->trailers_sent || st->pending_trailers || st->closed || !st->conn)
        return 0;
    if (st->headers_sent)
        (void)grpc_stream_drain_send_q(st);
    if (st->closed || st->trailers_sent || !st->conn)
        return 0;

    if (st->send_q.len > st->send_q_pos) {
        st->pending_trailers = 1;
        st->pending_status = status_code;
        if (details && details[0]) {
            size_t dlen = strlen(details);
            st->pending_details = (char*)malloc(dlen + 1u);
            if (st->pending_details)
                memcpy(st->pending_details, details, dlen + 1u);
        }
        if (extra_meta && extra_meta->len > 0) {
            grpc_meta_t* cp = (grpc_meta_t*)calloc(1, sizeof(*cp));
            if (cp && grpc_meta_copy(cp, extra_meta) == 0) {
                st->pending_trailers_md = cp;
            } else {
                grpc_meta_free_fields(cp);
                free(cp);
            }
        }
        return 0;
    }

    return grpc_server_emit_trailers_now(st, status_code, details, extra_meta);
}

int grpc_server_finish_handler(grpc_stream_t* st, int is_reject, JSValueConst val)
{
    JSContext* ctx = st->ctx;
    if (!st || st->handler_done)
        return 0;
    st->handler_done = 1;
    if (st->closed || !st->conn || grpc_in_final)
        return 0;

    if (is_reject) {
        int code = GRPCK_STATUS_INTERNAL;
        char* details = NULL;
        grpc_meta_t* em = NULL;
        grpc_extract_error(ctx, val, &code, &details, &em);
        (void)grpc_server_send_trailers(st, code, details ? details : "Internal error", em);
        free(details);
        if (em) {
            grpc_meta_free_fields(em);
            free(em);
        }
        return 0;
    }

    if (st->kind == GRPC_KIND_UNARY || st->kind == GRPC_KIND_CLIENT_STREAM) {
        uint8_t* out_buf = NULL;
        size_t out_len = 0;
        if (grpc_encode_msg_val(ctx, val, st->codec_encode, &out_buf, &out_len) < 0) {
            char* details = NULL;
            if (!JS_HasUncatchableException(ctx)) {
                JSValue ex = JS_GetException(ctx);
                int code = GRPCK_STATUS_INTERNAL;
                grpc_meta_t* em = NULL;
                grpc_extract_error(ctx, ex, &code, &details, &em);
                JS_FreeValue(ctx, ex);
                (void)grpc_server_send_trailers(st, code, details ? details : "Failed to encode response", em);
                free(details);
                if (em) {
                    grpc_meta_free_fields(em);
                    free(em);
                }
            }
            return 0;
        }
        int src = grpc_stream_send_message(st, out_buf, out_len);
        free(out_buf);
        if (src == GRPCK_ERR_LIMIT) {
            (void)grpc_server_send_trailers(st, GRPCK_STATUS_RESOURCE_EXHAUSTED,
                "Response message exceeds maxMessageBytes", NULL);
            return 0;
        }
        if (src < 0) {
            (void)grpc_server_send_trailers(st, GRPCK_STATUS_INTERNAL,
                "Failed to send response message", NULL);
            return 0;
        }
    }
    return grpc_server_send_trailers(st, GRPCK_STATUS_OK, NULL, NULL);
}

static JSValue grpc_server_then_resolve(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* func_data)
{
    grpc_stream_t* st = (grpc_stream_t*)JS_GetOpaque(func_data[0], grpc_settled_cb_class_id);
    (void)this_val;
    if (st)
        (void)grpc_server_finish_handler(st, magic, argc > 0 ? argv[0] : JS_UNDEFINED);
    return JS_UNDEFINED;
}

static void grpc_server_invoke_handler(grpc_stream_t* st, JSValue req_val)
{
    JSContext* ctx = st->ctx;
    JSValue ctx_obj = JS_UNDEFINED;
    JSValue stream_obj = JS_UNDEFINED;
    JSValue ret = JS_UNDEFINED;

    if (st->handler_started || st->closed || !st->conn) {
        JS_FreeValue(ctx, req_val);
        return;
    }
    st->handler_started = 1;

    ctx_obj = grpc_server_make_ctx_obj(ctx, st);
    if (JS_IsException(ctx_obj)) {
        JS_FreeValue(ctx, req_val);
        if (!JS_HasUncatchableException(ctx))
            dyn_exc_drop(ctx);
        (void)grpc_server_send_trailers(st, GRPCK_STATUS_INTERNAL, "Out of memory", NULL);
        return;
    }

    if (st->kind == GRPC_KIND_UNARY) {
        JSValueConst a[2] = { req_val, ctx_obj };
        ret = JS_Call(ctx, st->method_handler, JS_UNDEFINED, 2, a);
    } else if (st->kind == GRPC_KIND_SERVER_STREAM) {
        stream_obj = grpc_server_make_stream_obj(ctx, st);
        if (JS_IsException(stream_obj)) {
            JS_FreeValue(ctx, req_val);
            JS_FreeValue(ctx, ctx_obj);
            if (!JS_HasUncatchableException(ctx))
                dyn_exc_drop(ctx);
            (void)grpc_server_send_trailers(st, GRPCK_STATUS_INTERNAL, "Out of memory", NULL);
            return;
        }
        JSValueConst a[3] = { req_val, stream_obj, ctx_obj };
        ret = JS_Call(ctx, st->method_handler, JS_UNDEFINED, 3, a);
    } else {
        stream_obj = grpc_server_make_stream_obj(ctx, st);
        if (JS_IsException(stream_obj)) {
            JS_FreeValue(ctx, req_val);
            JS_FreeValue(ctx, ctx_obj);
            if (!JS_HasUncatchableException(ctx))
                dyn_exc_drop(ctx);
            (void)grpc_server_send_trailers(st, GRPCK_STATUS_INTERNAL, "Out of memory", NULL);
            return;
        }
        JSValueConst a[2] = { stream_obj, ctx_obj };
        ret = JS_Call(ctx, st->method_handler, JS_UNDEFINED, 2, a);
    }
    JS_FreeValue(ctx, req_val);
    JS_FreeValue(ctx, ctx_obj);
    JS_FreeValue(ctx, stream_obj);

    if (JS_IsException(ret)) {
        if (!JS_HasUncatchableException(ctx)) {
            JSValue ex = JS_GetException(ctx);
            (void)grpc_server_finish_handler(st, 1, ex);
            JS_FreeValue(ctx, ex);
        }
        return;
    }

    if (JS_IsObject(ret)) {
        JSValue then_fn = JS_GetPropertyStr(ctx, ret, "then");
        if (JS_IsException(then_fn)) {
            JS_FreeValue(ctx, ret);
            if (!JS_HasUncatchableException(ctx)) {
                JSValue ex = JS_GetException(ctx);
                (void)grpc_server_finish_handler(st, 1, ex);
                JS_FreeValue(ctx, ex);
            }
            return;
        }
        if (JS_IsFunction(ctx, then_fn)) {
            JSValue box = JS_NewObjectClass(ctx, (int)grpc_settled_cb_class_id);
            if (JS_IsException(box)) {
                JS_FreeValue(ctx, then_fn);
                JS_FreeValue(ctx, ret);
                if (!JS_HasUncatchableException(ctx))
                    dyn_exc_drop(ctx);
                (void)grpc_server_send_trailers(st, GRPCK_STATUS_INTERNAL, "Out of memory", NULL);
                return;
            }
            grpc_stream_ref(st);
            JS_SetOpaque(box, st);
            JSValue on_ok = JS_NewCFunctionData(ctx, grpc_server_then_resolve, 1, 0, 1, &box);
            if (JS_IsException(on_ok)) {
                JS_FreeValue(ctx, box);
                JS_FreeValue(ctx, then_fn);
                JS_FreeValue(ctx, ret);
                if (!JS_HasUncatchableException(ctx))
                    dyn_exc_drop(ctx);
                (void)grpc_server_send_trailers(st, GRPCK_STATUS_INTERNAL, "Out of memory", NULL);
                return;
            }
            JSValue on_err = JS_NewCFunctionData(ctx, grpc_server_then_resolve, 1, 1, 1, &box);
            if (JS_IsException(on_err)) {
                JS_FreeValue(ctx, on_ok);
                JS_FreeValue(ctx, box);
                JS_FreeValue(ctx, then_fn);
                JS_FreeValue(ctx, ret);
                if (!JS_HasUncatchableException(ctx))
                    dyn_exc_drop(ctx);
                (void)grpc_server_send_trailers(st, GRPCK_STATUS_INTERNAL, "Out of memory", NULL);
                return;
            }
            JSValueConst ta[2] = { on_ok, on_err };
            JSValue tr = JS_Call(ctx, then_fn, ret, 2, ta);
            if (JS_IsException(tr)) {
                if (!JS_HasUncatchableException(ctx))
                    dyn_exc_drop(ctx);
                (void)grpc_server_send_trailers(st, GRPCK_STATUS_INTERNAL, "Promise then() failed", NULL);
            }
            JS_FreeValue(ctx, tr);
            JS_FreeValue(ctx, on_ok);
            JS_FreeValue(ctx, on_err);
            JS_FreeValue(ctx, box);
            JS_FreeValue(ctx, then_fn);
            JS_FreeValue(ctx, ret);
            return;
        }
        JS_FreeValue(ctx, then_fn);
    }

    (void)grpc_server_finish_handler(st, 0, ret);
    JS_FreeValue(ctx, ret);
}

static int grpc_validate_h2_headers(const grpck_hlist_t* hl, int is_server, int is_trailers)
{
    int seen_regular = 0;
    int has_method = 0, has_path = 0, has_scheme = 0, has_authority = 0, has_status = 0;

    for (size_t i = 0; i < hl->len; i++) {
        const grpck_header_t* h = &hl->items[i];
        if (h->name_len == 0)
            return -1;
        for (size_t j = 0; j < h->name_len; j++) {
            if (h->name[j] >= 'A' && h->name[j] <= 'Z')
                return -1;
        }
        if (h->name[0] == ':') {
            if (is_trailers || seen_regular)
                return -1;
            if (is_server) {
                if (h->name_len == 7 && memcmp(h->name, ":method", 7) == 0) {
                    if (has_method || h->value_len == 0)
                        return -1;
                    has_method = 1;
                } else if (h->name_len == 5 && memcmp(h->name, ":path", 5) == 0) {
                    if (has_path || h->value_len == 0)
                        return -1;
                    has_path = 1;
                } else if (h->name_len == 7 && memcmp(h->name, ":scheme", 7) == 0) {
                    if (has_scheme || h->value_len == 0)
                        return -1;
                    has_scheme = 1;
                } else if (h->name_len == 10 && memcmp(h->name, ":authority", 10) == 0) {
                    if (has_authority)
                        return -1;
                    has_authority = 1;
                } else {
                    return -1;
                }
            } else {
                if (h->name_len == 7 && memcmp(h->name, ":status", 7) == 0) {
                    if (has_status || h->value_len != 3u
                        || h->value[0] < '0' || h->value[0] > '9'
                        || h->value[1] < '0' || h->value[1] > '9'
                        || h->value[2] < '0' || h->value[2] > '9')
                        return -1;
                    has_status = 1;
                } else {
                    return -1;
                }
            }
        } else {
            seen_regular = 1;
            if ((h->name_len == 10 && memcmp(h->name, "connection", 10) == 0)
                || (h->name_len == 10 && memcmp(h->name, "keep-alive", 10) == 0)
                || (h->name_len == 16 && memcmp(h->name, "proxy-connection", 16) == 0)
                || (h->name_len == 17 && memcmp(h->name, "transfer-encoding", 17) == 0)
                || (h->name_len == 7 && memcmp(h->name, "upgrade", 7) == 0))
                return -1;
            if (h->name_len == 2 && memcmp(h->name, "te", 2) == 0) {
                if (h->value_len != 8u || memcmp(h->value, "trailers", 8) != 0)
                    return -1;
            }
        }
    }

    if (!is_trailers) {
        if (is_server) {
            if (!has_method || !has_path || !has_scheme)
                return -1;
        } else {
            if (!has_status)
                return -1;
        }
    }
    return 0;
}

static void grpc_conn_handle_headers_client(grpc_h2_conn_t* c, uint32_t stream_id,
    uint8_t end_stream, const grpck_hlist_t* hl)
{
    grpc_stream_t* st = grpc_conn_find_stream(c, stream_id);
    int http_status = 0;
    int has_grpc_status = 0;
    int grpc_status = GRPCK_STATUS_OK;
    char* grpc_msg = NULL;

    if (!st)
        return;

    if (st->headers_received && !end_stream) {
        grpc_conn_close(c, GRPCK_H2_PROTOCOL_ERROR, GRPCK_STATUS_INTERNAL,
            "Unexpected second HEADERS without END_STREAM");
        return;
    }
    if (grpc_validate_h2_headers(hl, 0, st->headers_received) < 0) {
        grpc_conn_close(c, GRPCK_H2_PROTOCOL_ERROR, GRPCK_STATUS_INTERNAL,
            "Invalid HTTP/2 response headers");
        return;
    }

    for (size_t i = 0; i < hl->len; i++) {
        const grpck_header_t* h = &hl->items[i];
        if (h->name_len == 7 && memcmp(h->name, ":status", 7) == 0 && h->value_len == 3) {
            http_status = (h->value[0] - '0') * 100 + (h->value[1] - '0') * 10 + (h->value[2] - '0');
        } else if (h->name_len == 13 && memcmp(h->name, "grpc-encoding", 13) == 0) {
            grpck_enc_t enc = GRPCK_ENC_IDENTITY;
            if (grpck_parse_encoding(h->value, h->value_len, &enc) == GRPCK_OK)
                st->recv_enc = enc;
        } else if (h->name_len == 11 && memcmp(h->name, "grpc-status", 11) == 0) {
            if (h->value_len >= 1u && h->value_len <= 2u) {
                uint32_t v = 0u;
                size_t k = 0;
                for (; k < h->value_len && h->value[k] >= '0' && h->value[k] <= '9'; k++)
                    v = v * 10u + (uint32_t)(h->value[k] - '0');
                if (k == h->value_len && v <= 16u) {
                    has_grpc_status = 1;
                    grpc_status = (int)v;
                }
            }
        } else if (h->name_len == 12 && memcmp(h->name, "grpc-message", 12) == 0) {
            grpck_buf_t dec;
            grpck_buf_init(&dec);
            if (grpck_msg_decode((const uint8_t*)h->value, h->value_len, &dec) == GRPCK_OK) {
                free(grpc_msg);
                grpc_msg = (char*)malloc(dec.len + 1u);
                if (grpc_msg) {
                    if (dec.len > 0)
                        memcpy(grpc_msg, dec.p, dec.len);
                    grpc_msg[dec.len] = '\0';
                }
            }
            grpck_buf_free(&dec);
        }
    }

    if (!st->headers_received && !end_stream) {
        st->headers_received = 1;
        grpc_meta_t* hm = NULL;
        JSValue hobj = grpc_meta_new_js(c->ctx, &hm);
        if (!JS_IsException(hobj)) {
            grpc_extract_meta_from_hlist(hm, hl);
            JS_FreeValue(c->ctx, st->resp_headers);
            st->resp_headers = hobj;
            grpc_stream_settle_hdr(st, st->resp_headers, JS_UNDEFINED);
        } else if (!JS_HasUncatchableException(c->ctx)) {
            dyn_exc_drop(c->ctx);
        }
        if (http_status != 0 && http_status != 200) {
            grpc_stream_fail_client(st, (int)grpck_http_to_status(http_status),
                "Unexpected HTTP status", JS_UNDEFINED);
            grpc_conn_detach_stream(c, st);
        }
        free(grpc_msg);
        return;
    }

    if (end_stream) {
        st->remote_end = 1;
        if (st->lpm.buf.len > st->lpm.pos) {
            grpc_stream_fail_client(st, GRPCK_STATUS_INTERNAL,
                "Truncated gRPC message frame", JS_UNDEFINED);
            grpc_conn_detach_stream(c, st);
            free(grpc_msg);
            return;
        }
        grpc_meta_t* tm = NULL;
        JSValue tobj = grpc_meta_new_js(c->ctx, &tm);
        if (!JS_IsException(tobj)) {
            grpc_extract_meta_from_hlist(tm, hl);
            JS_FreeValue(c->ctx, st->resp_trailers);
            st->resp_trailers = tobj;
        } else if (!JS_HasUncatchableException(c->ctx)) {
            dyn_exc_drop(c->ctx);
        }
        int final_code = has_grpc_status
            ? grpc_status
            : (http_status != 0 && http_status != 200
                    ? (int)grpck_http_to_status(http_status)
                    : GRPCK_STATUS_UNKNOWN);
        grpc_stream_complete_client(st, final_code, grpc_msg);
        grpc_conn_detach_stream(c, st);
    }
    free(grpc_msg);
}

static void grpc_conn_handle_headers_server(grpc_h2_conn_t* c, uint32_t stream_id,
    uint8_t end_stream, const grpck_hlist_t* hl)
{
    const char* method = NULL;
    size_t method_len = 0;
    const char* path = NULL;
    size_t path_len = 0;
    const char* ctype = NULL;
    size_t ctype_len = 0;
    grpck_enc_t req_enc = GRPCK_ENC_IDENTITY;
    int bad_enc = 0;
    uint64_t timeout_ns = 0;
    int has_timeout = 0;

    if ((stream_id & 1u) == 0u || stream_id <= c->last_peer_stream_id) {
        grpc_conn_close(c, GRPCK_H2_PROTOCOL_ERROR, GRPCK_STATUS_INTERNAL, "Invalid stream ID");
        return;
    }
    if (grpc_validate_h2_headers(hl, 1, 0) < 0) {
        grpc_conn_close(c, GRPCK_H2_PROTOCOL_ERROR, GRPCK_STATUS_INTERNAL, "Invalid HTTP/2 request headers");
        return;
    }
    if (c->nstreams >= c->local_max_concurrent) {
        (void)grpck_h2_write_rst_stream(&c->obuf, stream_id, GRPCK_H2_REFUSED_STREAM);
        (void)grpc_conn_flush_soon(c);
        return;
    }
    c->last_peer_stream_id = stream_id;

    for (size_t i = 0; i < hl->len; i++) {
        const grpck_header_t* h = &hl->items[i];
        if (h->name_len == 7 && memcmp(h->name, ":method", 7) == 0) {
            method = h->value;
            method_len = h->value_len;
        } else if (h->name_len == 5 && memcmp(h->name, ":path", 5) == 0) {
            path = h->value;
            path_len = h->value_len;
        } else if (h->name_len == 12 && memcmp(h->name, "content-type", 12) == 0) {
            ctype = h->value;
            ctype_len = h->value_len;
        } else if (h->name_len == 13 && memcmp(h->name, "grpc-encoding", 13) == 0) {
            if (grpck_parse_encoding(h->value, h->value_len, &req_enc) != GRPCK_OK)
                bad_enc = 1;
        } else if (h->name_len == 12 && memcmp(h->name, "grpc-timeout", 12) == 0) {
            if (grpck_timeout_decode_ns(h->value, h->value_len, &timeout_ns) == GRPCK_OK)
                has_timeout = 1;
        }
    }

    grpc_stream_t* st = grpc_stream_new(c->ctx, c, stream_id, GRPC_KIND_UNARY, 1, c->max_msg_bytes);
    if (!st)
        return;
    if (grpc_conn_add_stream(c, st) < 0) {
        grpc_stream_unref(st);
        return;
    }
    st->recv_enc = req_enc;
    st->send_enc = c->server ? c->server->encoding : GRPCK_ENC_IDENTITY;
    if (end_stream)
        st->remote_end = 1;

    if (!method || method_len != 4 || memcmp(method, "POST", 4) != 0
        || !ctype || ctype_len < 16 || memcmp(ctype, "application/grpc", 16) != 0) {
        (void)grpc_server_send_trailers(st, GRPCK_STATUS_INTERNAL, "Invalid gRPC request", NULL);
        grpc_stream_unref(st);
        return;
    }
    if (bad_enc) {
        (void)grpc_server_send_trailers(st, GRPCK_STATUS_UNIMPLEMENTED, "Unsupported grpc-encoding", NULL);
        grpc_stream_unref(st);
        return;
    }
    if (!path || !grpck_path_valid(path, path_len)) {
        (void)grpc_server_send_trailers(st, GRPCK_STATUS_UNIMPLEMENTED, "Invalid method path", NULL);
        grpc_stream_unref(st);
        return;
    }
    grpc_route_t* route = c->server ? grpc_server_find_route(c->server, path, path_len) : NULL;
    if (!route) {
        (void)grpc_server_send_trailers(st, GRPCK_STATUS_UNIMPLEMENTED, "Method not found", NULL);
        grpc_stream_unref(st);
        return;
    }

    st->path = (char*)malloc(path_len + 1u);
    if (!st->path) {
        (void)grpc_server_send_trailers(st, GRPCK_STATUS_RESOURCE_EXHAUSTED, "Out of memory", NULL);
        grpc_stream_unref(st);
        return;
    }
    memcpy(st->path, path, path_len);
    st->path[path_len] = '\0';
    st->path_len = path_len;
    st->kind = route->kind;
    st->method_handler = JS_DupValue(c->ctx, route->handler);
    st->codec_encode = JS_DupValue(c->ctx, route->codec_encode);
    st->codec_decode = JS_DupValue(c->ctx, route->codec_decode);
    if (has_timeout) {
        uint64_t ms = timeout_ns / 1000000ULL;
        if (ms == 0 && timeout_ns > 0)
            ms = 1;
        st->deadline_ms = dyn_timer_now_ms() + ms;
    }

    grpc_meta_t* rm = NULL;
    JSValue robj = grpc_meta_new_js(c->ctx, &rm);
    if (!JS_IsException(robj)) {
        grpc_extract_meta_from_hlist(rm, hl);
        st->req_headers = robj;
    } else if (!JS_HasUncatchableException(c->ctx)) {
        dyn_exc_drop(c->ctx);
    }

    if (st->kind == GRPC_KIND_CLIENT_STREAM || st->kind == GRPC_KIND_BIDI_STREAM) {
        if (st->remote_end)
            grpc_stream_iter_finish(st, JS_UNDEFINED);
        grpc_server_invoke_handler(st, JS_UNDEFINED);
    } else if (st->remote_end) {
        (void)grpc_server_send_trailers(st, GRPCK_STATUS_UNIMPLEMENTED,
            "Request ended without a message", NULL);
    }
    grpc_stream_unref(st);
}

static void grpc_conn_dispatch_header_block(grpc_h2_conn_t* c, uint32_t stream_id,
    uint8_t end_stream, const uint8_t* blk, size_t blen)
{
    grpck_hlist_t hl;
    grpck_hlist_init(&hl);
    grpck_err_t rc = grpck_hpack_decode(&c->hpack_dec, blk, blen, GRPC_MAX_HEADER_LIST_BYTES, &hl);
    if (rc != GRPCK_OK) {
        grpck_hlist_free(&hl);
        grpc_conn_close(c, GRPCK_H2_COMPRESSION_ERROR, GRPCK_STATUS_INTERNAL, "HPACK decode error");
        return;
    }
    if (c->is_server)
        grpc_conn_handle_headers_server(c, stream_id, end_stream, &hl);
    else
        grpc_conn_handle_headers_client(c, stream_id, end_stream, &hl);
    grpck_hlist_free(&hl);
}

static void grpc_conn_handle_data(grpc_h2_conn_t* c, const grpck_h2_frame_t* f)
{
    const uint8_t* data = NULL;
    size_t dlen = 0;

    if (f->stream_id == 0) {
        grpc_conn_close(c, GRPCK_H2_PROTOCOL_ERROR, GRPCK_STATUS_INTERNAL, "DATA on stream 0");
        return;
    }
    if (grpck_h2_strip_padding(f, &data, &dlen) != GRPCK_OK) {
        grpc_conn_close(c, GRPCK_H2_PROTOCOL_ERROR, GRPCK_STATUS_INTERNAL, "Invalid DATA padding");
        return;
    }

    if (f->length > 0) {
        if ((int64_t)f->length > c->recv_conn_win) {
            grpc_conn_close(c, GRPCK_H2_FLOW_CONTROL_ERROR, GRPCK_STATUS_INTERNAL,
                "Connection receive window exceeded");
            return;
        }
        c->recv_conn_win -= (int64_t)f->length;
    }

    grpc_stream_t* st = grpc_conn_find_stream(c, f->stream_id);
    if (!st || st->closed) {
        if (f->length > 0)
            grpc_conn_credit_rx(c, f->length);
        return;
    }

    if (st->remote_end) {
        if (f->length > 0)
            grpc_conn_credit_rx(c, f->length);
        (void)grpck_h2_write_rst_stream(&c->obuf, st->id, GRPCK_H2_STREAM_CLOSED);
        (void)grpc_conn_flush_soon(c);
        if (!c->is_server)
            grpc_stream_fail_client(st, GRPCK_STATUS_INTERNAL, "DATA received after END_STREAM", JS_UNDEFINED);
        else {
            st->closed = 1;
            grpc_stream_iter_finish(st, JS_UNDEFINED);
        }
        grpc_conn_detach_stream(c, st);
        return;
    }
    if (!c->is_server && !st->headers_received) {
        grpc_conn_close(c, GRPCK_H2_PROTOCOL_ERROR, GRPCK_STATUS_INTERNAL, "DATA received before HEADERS");
        return;
    }

    if (f->length > 0) {
        if ((int64_t)f->length > st->recv_win) {
            grpc_conn_credit_rx(c, f->length);
            (void)grpck_h2_write_rst_stream(&c->obuf, st->id, GRPCK_H2_FLOW_CONTROL_ERROR);
            (void)grpc_conn_flush_soon(c);
            if (!c->is_server)
                grpc_stream_fail_client(st, GRPCK_STATUS_INTERNAL, "Stream receive window exceeded", JS_UNDEFINED);
            else {
                st->closed = 1;
                grpc_stream_iter_finish(st, JS_UNDEFINED);
            }
            grpc_conn_detach_stream(c, st);
            return;
        }
        st->recv_win -= (int64_t)f->length;
        st->rx_held_bytes += f->length;
        if (f->length > (uint32_t)dlen)
            grpc_stream_release_rx(st, f->length - (uint32_t)dlen);
        st->lpm_unreleased += (uint32_t)dlen;
    }

    // Pin st across the entire handler body including the trailing END_STREAM block.
    grpc_stream_ref(st);

    if (dlen > 0) {
        if (grpck_lpm_stream_push(&st->lpm, data, dlen) != GRPCK_OK) {
            if (c->is_server)
                (void)grpc_server_send_trailers(st, GRPCK_STATUS_RESOURCE_EXHAUSTED,
                    "Message buffer exceeded limit", NULL);
            else {
                grpc_stream_cancel(st, GRPCK_STATUS_RESOURCE_EXHAUSTED,
                    "Response message exceeds maxMessageBytes");
            }
            goto done;
        }
        while (!st->closed && st->conn == c) {
            uint8_t comp = 0;
            const uint8_t* pl = NULL;
            uint32_t plen = 0;
            grpck_err_t lrc = grpck_lpm_stream_next(&st->lpm, &comp, &pl, &plen);
            if (lrc == GRPCK_MORE)
                break;
            if (lrc != GRPCK_OK) {
                int sc = lrc == GRPCK_ERR_LIMIT ? GRPCK_STATUS_RESOURCE_EXHAUSTED : GRPCK_STATUS_INTERNAL;
                const char* sm = lrc == GRPCK_ERR_LIMIT
                    ? "Message exceeds maxMessageBytes"
                    : "Invalid gRPC message framing";
                if (c->is_server)
                    (void)grpc_server_send_trailers(st, sc, sm, NULL);
                else
                    grpc_stream_cancel(st, sc, sm);
                goto done;
            }

            uint32_t wire_len = plen <= UINT32_MAX - 5u ? 5u + plen : UINT32_MAX;
            uint32_t take = wire_len <= st->lpm_unreleased ? wire_len : st->lpm_unreleased;
            st->lpm_unreleased -= take;

            uint8_t* decomp = NULL;
            size_t decomp_len = 0;
            const uint8_t* msg_bytes = pl;
            size_t msg_len = (size_t)plen;
            if (comp) {
                if (st->recv_enc == GRPCK_ENC_IDENTITY) {
                    if (c->is_server)
                        (void)grpc_server_send_trailers(st, GRPCK_STATUS_INTERNAL,
                            "Compressed message with identity encoding", NULL);
                    else
                        grpc_stream_cancel(st, GRPCK_STATUS_INTERNAL,
                            "Compressed message with identity encoding");
                    goto done;
                }
                grpck_err_t drc = grpck_decompress(st->recv_enc, pl, (size_t)plen,
                    c->max_msg_bytes, &decomp, &decomp_len);
                if (drc != GRPCK_OK) {
                    int sc = drc == GRPCK_ERR_LIMIT ? GRPCK_STATUS_RESOURCE_EXHAUSTED : GRPCK_STATUS_INTERNAL;
                    const char* sm = drc == GRPCK_ERR_LIMIT
                        ? "Decompressed message exceeds maxMessageBytes"
                        : "Message decompression failed";
                    if (c->is_server)
                        (void)grpc_server_send_trailers(st, sc, sm, NULL);
                    else
                        grpc_stream_cancel(st, sc, sm);
                    goto done;
                }
                msg_bytes = decomp;
                msg_len = decomp_len;
            }

            JSValue decoded = grpc_decode_msg_val(c->ctx, msg_bytes, msg_len, st->codec_decode);
            free(decomp);
            if (JS_IsException(decoded)) {
                if (!JS_HasUncatchableException(c->ctx))
                    dyn_exc_drop(c->ctx);
                if (!st->closed && st->conn == c) {
                    if (c->is_server)
                        (void)grpc_server_send_trailers(st, GRPCK_STATUS_INTERNAL,
                            "Failed to decode request message", NULL);
                    else
                        grpc_stream_cancel(st, GRPCK_STATUS_INTERNAL,
                            "Failed to decode response message");
                }
                goto done;
            }
            if (st->closed || st->conn != c) {
                JS_FreeValue(c->ctx, decoded);
                goto done;
            }

            if (c->is_server) {
                if (st->kind == GRPC_KIND_UNARY || st->kind == GRPC_KIND_SERVER_STREAM) {
                    if (st->has_unary_msg) {
                        JS_FreeValue(c->ctx, decoded);
                        (void)grpc_server_send_trailers(st, GRPCK_STATUS_UNIMPLEMENTED,
                            "Multiple request messages for unary input", NULL);
                        goto done;
                    }
                    st->unary_msg = decoded;
                    st->has_unary_msg = 1;
                    grpc_stream_release_rx(st, take);
                } else {
                    int prc = grpc_stream_iter_push_msg(st, decoded, take);
                    if (prc == GRPCK_ERR_FLOW) {
                        (void)grpck_h2_write_rst_stream(&c->obuf, st->id, GRPCK_H2_FLOW_CONTROL_ERROR);
                        (void)grpc_conn_flush_soon(c);
                        st->closed = 1;
                        grpc_stream_iter_finish(st, JS_UNDEFINED);
                        grpc_conn_detach_stream(c, st);
                        goto done;
                    }
                    if (prc < 0) {
                        (void)grpc_server_send_trailers(st, GRPCK_STATUS_RESOURCE_EXHAUSTED,
                            "Out of memory", NULL);
                        goto done;
                    }
                }
            } else {
                if (st->kind == GRPC_KIND_UNARY || st->kind == GRPC_KIND_CLIENT_STREAM) {
                    if (st->has_unary_msg) {
                        JS_FreeValue(c->ctx, decoded);
                        grpc_stream_cancel(st, GRPCK_STATUS_UNIMPLEMENTED,
                            "Multiple response messages for unary output");
                        goto done;
                    }
                    st->unary_msg = decoded;
                    st->has_unary_msg = 1;
                    grpc_stream_release_rx(st, take);
                } else {
                    int prc = grpc_stream_iter_push_msg(st, decoded, take);
                    if (prc == GRPCK_ERR_FLOW) {
                        (void)grpck_h2_write_rst_stream(&c->obuf, st->id, GRPCK_H2_FLOW_CONTROL_ERROR);
                        (void)grpc_conn_flush_soon(c);
                        grpc_stream_fail_client(st, GRPCK_STATUS_RESOURCE_EXHAUSTED,
                            "Stream message queue limit exceeded", JS_UNDEFINED);
                        grpc_conn_detach_stream(c, st);
                        goto done;
                    }
                    if (prc < 0) {
                        grpc_stream_cancel(st, GRPCK_STATUS_RESOURCE_EXHAUSTED, "Out of memory");
                        goto done;
                    }
                }
            }
        }
        if (!st->closed && st->conn == c && st->mhead == st->mtail
            && st->lpm_unreleased > 0
            && (uint64_t)st->recv_unacked + (uint64_t)st->lpm_unreleased >= GRPC_STREAM_RECV_WINDOW / 2u) {
            uint32_t rel = st->lpm_unreleased;
            st->lpm_unreleased = 0;
            grpc_stream_release_rx(st, rel);
        }
    }

    if ((f->flags & GRPCK_H2_FLAG_END_STREAM) != 0u && !st->closed && st->conn == c) {
        st->remote_end = 1;
        if (st->lpm.buf.len > st->lpm.pos) {
            if (c->is_server)
                (void)grpc_server_send_trailers(st, GRPCK_STATUS_INTERNAL,
                    "Truncated gRPC message frame", NULL);
            else {
                grpc_stream_fail_client(st, GRPCK_STATUS_INTERNAL,
                    "Truncated gRPC message frame", JS_UNDEFINED);
                grpc_conn_detach_stream(c, st);
            }
            goto done;
        }
        if (c->is_server) {
            if (st->kind == GRPC_KIND_UNARY || st->kind == GRPC_KIND_SERVER_STREAM) {
                if (!st->has_unary_msg) {
                    (void)grpc_server_send_trailers(st, GRPCK_STATUS_UNIMPLEMENTED,
                        "Request ended without a message", NULL);
                } else {
                    JSValue req = st->unary_msg;
                    st->unary_msg = JS_UNDEFINED;
                    grpc_server_invoke_handler(st, req);
                }
            } else {
                grpc_stream_iter_finish(st, JS_UNDEFINED);
            }
        }
    }

done:
    grpc_stream_unref(st);
}

static void grpc_conn_handle_settings(grpc_h2_conn_t* c, const grpck_h2_frame_t* f)
{
    if (f->stream_id != 0) {
        grpc_conn_close(c, GRPCK_H2_PROTOCOL_ERROR, GRPCK_STATUS_INTERNAL, "SETTINGS on non-zero stream");
        return;
    }
    if ((f->flags & GRPCK_H2_FLAG_ACK) != 0u) {
        if (f->length != 0)
            grpc_conn_close(c, GRPCK_H2_FRAME_SIZE_ERROR, GRPCK_STATUS_INTERNAL, "Non-empty SETTINGS ACK");
        return;
    }
    if (f->length % 6u != 0u) {
        grpc_conn_close(c, GRPCK_H2_FRAME_SIZE_ERROR, GRPCK_STATUS_INTERNAL, "Invalid SETTINGS length");
        return;
    }
    for (uint32_t off = 0; off < f->length; off += 6u) {
        uint16_t id = (uint16_t)(((uint16_t)f->payload[off] << 8) | f->payload[off + 1u]);
        uint32_t val = ((uint32_t)f->payload[off + 2u] << 24)
            | ((uint32_t)f->payload[off + 3u] << 16)
            | ((uint32_t)f->payload[off + 4u] << 8)
            | (uint32_t)f->payload[off + 5u];
        switch (id) {
        case GRPCK_H2_SET_HEADER_TABLE_SIZE:
            grpck_hpack_set_max_size(&c->hpack_enc, val > 65536u ? 65536u : val);
            break;
        case GRPCK_H2_SET_ENABLE_PUSH:
            if (val != 0u && val != 1u) {
                grpc_conn_close(c, GRPCK_H2_PROTOCOL_ERROR, GRPCK_STATUS_INTERNAL, "Invalid SETTINGS_ENABLE_PUSH");
                return;
            }
            break;
        case GRPCK_H2_SET_MAX_CONCURRENT_STREAMS:
            c->peer_max_concurrent = val;
            break;
        case GRPCK_H2_SET_INITIAL_WINDOW_SIZE:
            if (val > GRPCK_H2_MAX_WINDOW_SIZE) {
                grpc_conn_close(c, GRPCK_H2_FLOW_CONTROL_ERROR, GRPCK_STATUS_INTERNAL, "Invalid window size");
                return;
            }
            {
                int64_t delta = (int64_t)val - (int64_t)c->peer_init_stream_win;
                for (size_t i = 0; i < c->nstreams; i++) {
                    if (c->streams[i]->send_win + delta > (int64_t)GRPCK_H2_MAX_WINDOW_SIZE) {
                        grpc_conn_close(c, GRPCK_H2_FLOW_CONTROL_ERROR, GRPCK_STATUS_INTERNAL,
                            "Stream window overflow");
                        return;
                    }
                }
                c->peer_init_stream_win = val;
                for (size_t i = 0; i < c->nstreams; i++)
                    c->streams[i]->send_win += delta;
            }
            break;
        case GRPCK_H2_SET_MAX_FRAME_SIZE:
            if (val < GRPCK_H2_DEFAULT_MAX_FRAME_SIZE || val > GRPCK_H2_MAX_FRAME_SIZE_LIMIT) {
                grpc_conn_close(c, GRPCK_H2_PROTOCOL_ERROR, GRPCK_STATUS_INTERNAL, "Invalid max frame size");
                return;
            }
            c->peer_max_frame_size = val;
            break;
        default:
            break;
        }
    }
    (void)grpck_h2_write_settings_ack(&c->obuf);
    (void)grpc_conn_flush_soon(c);
    grpc_conn_drain_all_send_q(c);
}

static void grpc_conn_handle_frame(grpc_h2_conn_t* c, const grpck_h2_frame_t* f)
{
    if (!c->peer_settings_seen) {
        if (f->type != GRPCK_H2_SETTINGS || (f->flags & GRPCK_H2_FLAG_ACK) != 0u) {
            grpc_conn_close(c, GRPCK_H2_PROTOCOL_ERROR, GRPCK_STATUS_INTERNAL, "First frame must be SETTINGS");
            return;
        }
        c->peer_settings_seen = 1;
        c->preface_deadline_ms = 0;
    }

    if (c->cont_active) {
        if (f->type != GRPCK_H2_CONTINUATION || f->stream_id != c->cont_stream_id) {
            grpc_conn_close(c, GRPCK_H2_PROTOCOL_ERROR, GRPCK_STATUS_INTERNAL, "Expected CONTINUATION");
            return;
        }
        if (c->cont_buf.len + f->length > GRPC_MAX_HEADER_LIST_BYTES) {
            grpc_conn_close(c, GRPCK_H2_ENHANCE_YOUR_CALM, GRPCK_STATUS_RESOURCE_EXHAUSTED, "Header block too large");
            return;
        }
        if (grpck_buf_put_bytes(&c->cont_buf, f->payload, f->length) != GRPCK_OK) {
            grpc_conn_close(c, GRPCK_H2_INTERNAL_ERROR, GRPCK_STATUS_INTERNAL, "Out of memory");
            return;
        }
        if ((f->flags & GRPCK_H2_FLAG_END_HEADERS) != 0u) {
            uint32_t sid = c->cont_stream_id;
            uint8_t es = c->cont_end_stream;
            c->cont_active = 0;
            grpc_conn_dispatch_header_block(c, sid, es, c->cont_buf.p, c->cont_buf.len);
            grpck_buf_reset(&c->cont_buf);
        }
        return;
    }

    switch (f->type) {
    case GRPCK_H2_DATA:
        grpc_conn_handle_data(c, f);
        break;
    case GRPCK_H2_HEADERS: {
        const uint8_t* blk = NULL;
        size_t blen = 0;
        if (f->stream_id == 0 || grpck_h2_strip_padding(f, &blk, &blen) != GRPCK_OK) {
            grpc_conn_close(c, GRPCK_H2_PROTOCOL_ERROR, GRPCK_STATUS_INTERNAL, "Invalid HEADERS frame");
            return;
        }
        if ((f->flags & GRPCK_H2_FLAG_END_HEADERS) != 0u) {
            grpc_conn_dispatch_header_block(c, f->stream_id,
                (f->flags & GRPCK_H2_FLAG_END_STREAM) ? 1u : 0u, blk, blen);
        } else {
            grpck_buf_reset(&c->cont_buf);
            if (blen > GRPC_MAX_HEADER_LIST_BYTES
                || grpck_buf_put_bytes(&c->cont_buf, blk, blen) != GRPCK_OK) {
                grpc_conn_close(c, GRPCK_H2_INTERNAL_ERROR, GRPCK_STATUS_INTERNAL, "Header block overflow");
                return;
            }
            c->cont_active = 1;
            c->cont_stream_id = f->stream_id;
            c->cont_end_stream = (f->flags & GRPCK_H2_FLAG_END_STREAM) ? 1u : 0u;
        }
        break;
    }
    case GRPCK_H2_PRIORITY:
        if (f->stream_id == 0)
            grpc_conn_close(c, GRPCK_H2_PROTOCOL_ERROR, GRPCK_STATUS_INTERNAL, "PRIORITY on stream 0");
        else if (f->length != 5u)
            grpc_conn_close(c, GRPCK_H2_FRAME_SIZE_ERROR, GRPCK_STATUS_INTERNAL, "Invalid PRIORITY length");
        break;
    case GRPCK_H2_RST_STREAM:
        if (f->stream_id == 0) {
            grpc_conn_close(c, GRPCK_H2_PROTOCOL_ERROR, GRPCK_STATUS_INTERNAL, "RST_STREAM on stream 0");
            return;
        }
        if (f->length != 4u) {
            grpc_conn_close(c, GRPCK_H2_FRAME_SIZE_ERROR, GRPCK_STATUS_INTERNAL, "Invalid RST_STREAM length");
            return;
        }
        if (grpc_conn_record_rst(c, dyn_timer_now_ms()) < 0) {
            grpc_conn_close(c, GRPCK_H2_ENHANCE_YOUR_CALM, GRPCK_STATUS_RESOURCE_EXHAUSTED,
                "Too many RST_STREAM frames");
            return;
        }
        {
            uint32_t err = ((uint32_t)f->payload[0] << 24) | ((uint32_t)f->payload[1] << 16)
                | ((uint32_t)f->payload[2] << 8) | (uint32_t)f->payload[3];
            grpc_stream_t* st = grpc_conn_find_stream(c, f->stream_id);
            if (st) {
                st->cancelled = 1;
                if (c->is_server) {
                    st->closed = 1;
                    grpc_stream_iter_finish(st, JS_UNDEFINED);
                } else {
                    grpc_stream_fail_client(st, (int)grpck_rst_to_status(err),
                        "Stream reset by peer", JS_UNDEFINED);
                }
                grpc_conn_detach_stream(c, st);
            }
        }
        break;
    case GRPCK_H2_SETTINGS:
        grpc_conn_handle_settings(c, f);
        break;
    case GRPCK_H2_PUSH_PROMISE:
        grpc_conn_close(c, GRPCK_H2_PROTOCOL_ERROR, GRPCK_STATUS_INTERNAL, "PUSH_PROMISE not supported");
        break;
    case GRPCK_H2_PING:
        if (f->stream_id != 0) {
            grpc_conn_close(c, GRPCK_H2_PROTOCOL_ERROR, GRPCK_STATUS_INTERNAL, "PING on non-zero stream");
            return;
        }
        if (f->length != 8u) {
            grpc_conn_close(c, GRPCK_H2_FRAME_SIZE_ERROR, GRPCK_STATUS_INTERNAL, "Invalid PING length");
            return;
        }
        if ((f->flags & GRPCK_H2_FLAG_ACK) == 0u) {
            (void)grpck_h2_write_ping(&c->obuf, 1u, f->payload);
            (void)grpc_conn_flush_soon(c);
        }
        break;
    case GRPCK_H2_GOAWAY:
        if (f->stream_id != 0 || f->length < 8u) {
            grpc_conn_close(c, GRPCK_H2_PROTOCOL_ERROR, GRPCK_STATUS_INTERNAL, "Invalid GOAWAY");
            return;
        }
        {
            uint32_t last_id = (((uint32_t)f->payload[0] << 24) | ((uint32_t)f->payload[1] << 16)
                                   | ((uint32_t)f->payload[2] << 8) | (uint32_t)f->payload[3])
                & 0x7fffffffu;
            c->state = GRPC_CONN_GOAWAY;
            if (!c->is_server) {
                size_t i = 0;
                while (i < c->nstreams) {
                    grpc_stream_t* st = c->streams[i];
                    if (st->id > last_id || st->id == 0) {
                        grpc_stream_fail_client(st, GRPCK_STATUS_UNAVAILABLE, "Server sent GOAWAY", JS_UNDEFINED);
                        grpc_conn_detach_stream(c, st);
                    } else {
                        i++;
                    }
                }
            }
        }
        break;
    case GRPCK_H2_WINDOW_UPDATE:
        if (f->length != 4u) {
            grpc_conn_close(c, GRPCK_H2_FRAME_SIZE_ERROR, GRPCK_STATUS_INTERNAL, "Invalid WINDOW_UPDATE");
            return;
        }
        {
            uint32_t inc = (((uint32_t)f->payload[0] << 24) | ((uint32_t)f->payload[1] << 16)
                               | ((uint32_t)f->payload[2] << 8) | (uint32_t)f->payload[3])
                & 0x7fffffffu;
            if (inc == 0) {
                grpc_conn_close(c, GRPCK_H2_PROTOCOL_ERROR, GRPCK_STATUS_INTERNAL, "Zero WINDOW_UPDATE");
                return;
            }
            if (f->stream_id == 0) {
                if (grpck_h2_window_add(&c->send_conn_win, inc) != GRPCK_OK) {
                    grpc_conn_close(c, GRPCK_H2_FLOW_CONTROL_ERROR, GRPCK_STATUS_INTERNAL, "Window overflow");
                    return;
                }
                grpc_conn_drain_all_send_q(c);
            } else {
                grpc_stream_t* st = grpc_conn_find_stream(c, f->stream_id);
                if (st) {
                    if (grpck_h2_window_add(&st->send_win, inc) != GRPCK_OK) {
                        (void)grpck_h2_write_rst_stream(&c->obuf, st->id, GRPCK_H2_FLOW_CONTROL_ERROR);
                        (void)grpc_conn_flush_soon(c);
                        if (!c->is_server)
                            grpc_stream_fail_client(st, GRPCK_STATUS_INTERNAL, "Stream window overflow", JS_UNDEFINED);
                        grpc_conn_detach_stream(c, st);
                    } else {
                        (void)grpc_stream_drain_send_q(st);
                    }
                }
            }
        }
        break;
    case GRPCK_H2_CONTINUATION:
        grpc_conn_close(c, GRPCK_H2_PROTOCOL_ERROR, GRPCK_STATUS_INTERNAL, "Unexpected CONTINUATION");
        break;
    default:
        break;
    }
}

static int grpc_conn_send_initial_settings(grpc_h2_conn_t* c)
{
    grpck_h2_setting_t sets[4];
    size_t n = 0;

    if (!c->is_server) {
        if (grpck_buf_put_bytes(&c->obuf, GRPCK_H2_PREFACE, GRPCK_H2_PREFACE_LEN) != GRPCK_OK)
            return -1;
        sets[n].id = GRPCK_H2_SET_ENABLE_PUSH;
        sets[n].val = 0u;
        n++;
    } else {
        sets[n].id = GRPCK_H2_SET_MAX_CONCURRENT_STREAMS;
        sets[n].val = c->local_max_concurrent;
        n++;
    }
    sets[n].id = GRPCK_H2_SET_INITIAL_WINDOW_SIZE;
    sets[n].val = c->local_init_stream_win;
    n++;
    sets[n].id = GRPCK_H2_SET_MAX_FRAME_SIZE;
    sets[n].val = GRPCK_H2_DEFAULT_MAX_FRAME_SIZE;
    n++;
    sets[n].id = GRPCK_H2_SET_MAX_HEADER_LIST_SIZE;
    sets[n].val = GRPC_MAX_HEADER_LIST_BYTES;
    n++;

    if (grpck_h2_write_settings(&c->obuf, sets, n) != GRPCK_OK)
        return -1;
    if (GRPC_CONN_RECV_WINDOW > GRPCK_H2_DEFAULT_WINDOW_SIZE) {
        uint32_t inc = GRPC_CONN_RECV_WINDOW - GRPCK_H2_DEFAULT_WINDOW_SIZE;
        if (grpck_h2_write_window_update(&c->obuf, 0u, inc) != GRPCK_OK)
            return -1;
        c->recv_conn_win += (int64_t)inc;
    }
    return grpc_conn_flush_soon(c);
}

static void grpc_conn_parse_buffered(grpc_h2_conn_t* c)
{
    if (c->in_parse || c->state == GRPC_CONN_CLOSED)
        return;
    c->in_parse = 1;
    while (c->state != GRPC_CONN_CLOSED && !c->closing) {
        if (c->state == GRPC_CONN_PREFACE && c->is_server) {
            size_t avail = c->rlen - c->rpos;
            size_t need = GRPCK_H2_PREFACE_LEN - c->preface_pos;
            size_t take = avail < need ? avail : need;
            if (memcmp(c->rbuf + c->rpos, &GRPCK_H2_PREFACE[c->preface_pos], take) != 0) {
                c->in_parse = 0;
                grpc_conn_close(c, GRPCK_H2_PROTOCOL_ERROR, GRPCK_STATUS_INTERNAL, "Invalid HTTP/2 preface");
                return;
            }
            c->rpos += take;
            c->preface_pos += take;
            if (c->preface_pos < GRPCK_H2_PREFACE_LEN)
                break;
            c->state = GRPC_CONN_OPEN;
            if (grpc_conn_send_initial_settings(c) < 0) {
                c->in_parse = 0;
                grpc_conn_close(c, GRPCK_H2_INTERNAL_ERROR, GRPCK_STATUS_INTERNAL, "Failed to send settings");
                return;
            }
            continue;
        }

        size_t consumed = 0;
        grpck_h2_frame_t f;
        grpck_err_t rc = grpck_h2_frame_next(c->rbuf + c->rpos, c->rlen - c->rpos,
            GRPCK_H2_DEFAULT_MAX_FRAME_SIZE, &consumed, &f);
        if (rc == GRPCK_MORE)
            break;
        if (rc != GRPCK_OK) {
            c->in_parse = 0;
            grpc_conn_close(c,
                rc == GRPCK_ERR_FRAME_SIZE ? GRPCK_H2_FRAME_SIZE_ERROR : GRPCK_H2_PROTOCOL_ERROR,
                GRPCK_STATUS_INTERNAL, "Invalid HTTP/2 frame");
            return;
        }
        c->rpos += consumed;
        grpc_conn_handle_frame(c, &f);
    }

    if (c->rpos > 0) {
        size_t rem = c->rlen - c->rpos;
        if (rem > 0)
            memmove(c->rbuf, c->rbuf + c->rpos, rem);
        c->rlen = rem;
        c->rpos = 0;
    }
    c->in_parse = 0;
    if (c->flush_pending && c->obuf.len > 0 && c->state != GRPC_CONN_CLOSED && !c->closing) {
        if (grpc_conn_flush(c) < 0)
            grpc_conn_close(c, GRPCK_H2_ENHANCE_YOUR_CALM, GRPCK_STATUS_RESOURCE_EXHAUSTED,
                "Outbound buffer limit exceeded");
    }
}

static int grpc_conn_rbuf_reserve(grpc_h2_conn_t* c, size_t need)
{
    size_t cap = c->rcap;
    if (need <= cap)
        return 0;
    if (cap == 0)
        cap = 4096u;
    while (cap < need) {
        if (cap > SIZE_MAX / 2u) {
            cap = need;
            break;
        }
        cap *= 2u;
    }
    uint8_t* nb = (uint8_t*)realloc(c->rbuf, cap);
    if (!nb)
        return -1;
    c->rbuf = nb;
    c->rcap = cap;
    return 0;
}

static void grpc_conn_cb_exit(grpc_h2_conn_t* c)
{
    if (c->cb_depth > 0)
        c->cb_depth--;
    if (c->cb_depth == 0 && c->closing)
        grpc_conn_destroy(c);
}

static void grpc_conn_on_recv_inner(dyn_aio_t* aio, int res, const uint8_t* buf,
    unsigned len, void* ud)
{
    grpc_h2_conn_t* c = (grpc_h2_conn_t*)ud;
    (void)aio;
    if (c->state == GRPC_CONN_CLOSED || c->closing)
        return;
    if (res < 0 || (res == 0 && len == 0)) {
        grpc_conn_close(c, GRPCK_H2_NO_ERROR, GRPCK_STATUS_UNAVAILABLE, "Connection closed");
        return;
    }
    if (!c->in_parse && c->rpos > 0) {
        size_t rem = c->rlen - c->rpos;
        if (rem > 0)
            memmove(c->rbuf, c->rbuf + c->rpos, rem);
        c->rlen = rem;
        c->rpos = 0;
    }
    if (c->rlen - c->rpos + (size_t)len > (size_t)c->max_msg_bytes + 512u * 1024u) {
        grpc_conn_close(c, GRPCK_H2_ENHANCE_YOUR_CALM, GRPCK_STATUS_RESOURCE_EXHAUSTED,
            "Receive buffer limit exceeded");
        return;
    }
    if (grpc_conn_rbuf_reserve(c, c->rlen + (size_t)len) < 0) {
        grpc_conn_close(c, GRPCK_H2_INTERNAL_ERROR, GRPCK_STATUS_RESOURCE_EXHAUSTED, "Out of memory");
        return;
    }
    memcpy(c->rbuf + c->rlen, buf, len);
    c->rlen += len;
    c->last_activity_ms = dyn_timer_now_ms();
    grpc_conn_parse_buffered(c);
}

static void grpc_conn_on_recv(dyn_aio_t* aio, int res, const uint8_t* buf,
    unsigned len, void* ud)
{
    grpc_h2_conn_t* c = (grpc_h2_conn_t*)ud;
    c->cb_depth++;
    grpc_conn_on_recv_inner(aio, res, buf, len, ud);
    grpc_conn_cb_exit(c);
}

static void grpc_client_become_open(grpc_h2_conn_t* c)
{
    c->state = GRPC_CONN_OPEN;
    if (c->client)
        c->client->connect_deadline_ms = 0;
    if (grpc_conn_send_initial_settings(c) < 0) {
        grpc_conn_close(c, GRPCK_H2_INTERNAL_ERROR, GRPCK_STATUS_UNAVAILABLE, "Failed to send HTTP/2 preface");
        return;
    }
    for (size_t i = 0; i < c->nstreams; i++) {
        grpc_stream_t* st = c->streams[i];
        if (!st->req_sent) {
            if (grpc_send_client_request_headers(c, st) < 0) {
                grpc_conn_close(c, GRPCK_H2_INTERNAL_ERROR, GRPCK_STATUS_UNAVAILABLE, "Failed to send queued RPC");
                return;
            }
        }
    }
    if (c->flush_pending && c->obuf.len > 0 && c->state == GRPC_CONN_OPEN && !c->closing)
        (void)grpc_conn_flush(c);
}

#ifdef CONFIG_TLS
static void grpc_client_tls_done_inner(dyn_aio_t* aio, int res, const uint8_t* buf,
    unsigned len, void* ud)
{
    grpc_h2_conn_t* c = (grpc_h2_conn_t*)ud;
    (void)aio;
    (void)buf;
    (void)len;
    if (c->state == GRPC_CONN_CLOSED || c->closing)
        return;
    if (res < 0) {
        c->tls_conn = NULL;
        grpc_conn_close(c, GRPCK_H2_NO_ERROR, GRPCK_STATUS_UNAVAILABLE, "TLS handshake failed");
        return;
    }
    {
        char ab[64];
        const char* sel = dyn_tls_alpn_selected(c->tls_conn, ab, sizeof ab);
        c->tls_conn = NULL;
        if (!sel || strcmp(sel, "h2") != 0) {
            grpc_conn_close(c, GRPCK_H2_INADEQUATE_SECURITY, GRPCK_STATUS_UNAVAILABLE,
                "TLS ALPN negotiation did not select 'h2'");
            return;
        }
    }
    grpc_client_become_open(c);
}

static void grpc_client_tls_done(dyn_aio_t* aio, int res, const uint8_t* buf,
    unsigned len, void* ud)
{
    grpc_h2_conn_t* c = (grpc_h2_conn_t*)ud;
    c->cb_depth++;
    grpc_client_tls_done_inner(aio, res, buf, len, ud);
    grpc_conn_cb_exit(c);
}

static void grpc_server_tls_done_inner(dyn_aio_t* aio, int res, const uint8_t* buf,
    unsigned len, void* ud)
{
    grpc_h2_conn_t* c = (grpc_h2_conn_t*)ud;
    (void)aio;
    (void)buf;
    (void)len;
    if (c->state == GRPC_CONN_CLOSED || c->closing)
        return;
    if (res < 0) {
        c->tls_conn = NULL;
        grpc_conn_close(c, GRPCK_H2_NO_ERROR, GRPCK_STATUS_UNAVAILABLE, "Server TLS handshake failed");
        return;
    }
    {
        char ab[64];
        const char* sel = dyn_tls_alpn_selected(c->tls_conn, ab, sizeof ab);
        c->tls_conn = NULL;
        if (!sel || strcmp(sel, "h2") != 0) {
            grpc_conn_close(c, GRPCK_H2_INADEQUATE_SECURITY, GRPCK_STATUS_UNAVAILABLE,
                "Client did not negotiate ALPN 'h2'");
            return;
        }
    }
    c->state = GRPC_CONN_PREFACE;
}

static void grpc_server_tls_done(dyn_aio_t* aio, int res, const uint8_t* buf,
    unsigned len, void* ud)
{
    grpc_h2_conn_t* c = (grpc_h2_conn_t*)ud;
    c->cb_depth++;
    grpc_server_tls_done_inner(aio, res, buf, len, ud);
    grpc_conn_cb_exit(c);
}
#endif

static void grpc_client_on_connect_inner(dyn_aio_t* aio, int res, const uint8_t* buf,
    unsigned len, void* ud)
{
    grpc_h2_conn_t* c = (grpc_h2_conn_t*)ud;
    (void)aio;
    (void)buf;
    (void)len;

    if (c->state == GRPC_CONN_CLOSED || c->closing)
        return;
    if (res < 0) {
        char m[192];
        snprintf(m, sizeof m, "gRPC connect failed: %s",
            res > -4096 ? dyn_errstr(-res) : "network error");
        grpc_conn_close(c, GRPCK_H2_NO_ERROR, GRPCK_STATUS_UNAVAILABLE, m);
        return;
    }
    if (dyn_aio_recv(c->aio, c->fd, 0, 1, grpc_conn_on_recv, c) < 0) {
        grpc_conn_close(c, GRPCK_H2_NO_ERROR, GRPCK_STATUS_UNAVAILABLE, "Cannot read from socket");
        return;
    }
#ifdef CONFIG_TLS
    if (c->use_tls && c->client) {
        dyn_tls_opts_t to;
        char terr[192];
        memset(&to, 0, sizeof to);
        to.ca_file = c->client->tls_ca;
        to.cert = c->client->tls_cert;
        to.key = c->client->tls_key;
        to.alpn = "h2";
        to.insecure = c->client->insecure;
        if (!c->client->tls_ctx)
            c->client->tls_ctx = dyn_tls_ctx_client(&to, terr, sizeof terr);
        if (!c->client->tls_ctx) {
            grpc_conn_close(c, GRPCK_H2_NO_ERROR, GRPCK_STATUS_UNAVAILABLE, terr);
            return;
        }
        dyn_tls_conn_t* t = dyn_tls_conn_new(c->client->tls_ctx,
            c->client->unix_path ? NULL : c->client->host, terr, sizeof terr);
        if (!t) {
            grpc_conn_close(c, GRPCK_H2_NO_ERROR, GRPCK_STATUS_UNAVAILABLE, terr);
            return;
        }
        c->state = GRPC_CONN_TLS_HS;
        if (dyn_aio_tls_attach(c->aio, c->fd, t, grpc_client_tls_done, c) < 0) {
            dyn_tls_conn_free(t);
            grpc_conn_close(c, GRPCK_H2_NO_ERROR, GRPCK_STATUS_UNAVAILABLE, "TLS attach failed");
            return;
        }
        c->tls_conn = t;
        if (dyn_aio_tls_start(c->aio, c->fd) < 0) {
            c->tls_conn = NULL;
            grpc_conn_close(c, GRPCK_H2_NO_ERROR, GRPCK_STATUS_UNAVAILABLE, "TLS handshake failed to start");
            return;
        }
        return;
    }
#endif
    grpc_client_become_open(c);
}

void grpc_client_on_connect(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    grpc_h2_conn_t* c = (grpc_h2_conn_t*)ud;
    c->cb_depth++;
    grpc_client_on_connect_inner(aio, res, buf, len, ud);
    grpc_conn_cb_exit(c);
}

void grpc_client_tick(void* ud)
{
    grpc_client_t* cl = (grpc_client_t*)ud;
    grpc_h2_conn_t* c;
    uint64_t now;

    if (!cl || cl->closing || !cl->conn)
        return;
    c = cl->conn;
    if (c->state == GRPC_CONN_CLOSED || c->closing)
        return;
    c->cb_depth++;
    now = dyn_timer_now_ms();
    if (cl->connect_deadline_ms && now >= cl->connect_deadline_ms) {
        cl->connect_deadline_ms = 0;
        grpc_conn_close(c, GRPCK_H2_NO_ERROR, GRPCK_STATUS_DEADLINE_EXCEEDED, "Connect timed out");
        grpc_conn_cb_exit(c);
        return;
    }
    size_t i = 0;
    while (i < c->nstreams) {
        grpc_stream_t* st = c->streams[i];
        if (st->deadline_ms && now >= st->deadline_ms) {
            grpc_stream_cancel(st, GRPCK_STATUS_DEADLINE_EXCEEDED, "Deadline exceeded");
        } else {
            i++;
        }
    }
    if (c->state == GRPC_CONN_OPEN && !c->closing) {
        if (c->flush_pending && c->obuf.len > 0 && grpc_conn_flush(c) < 0) {
            grpc_conn_close(c, GRPCK_H2_ENHANCE_YOUR_CALM, GRPCK_STATUS_RESOURCE_EXHAUSTED,
                "Outbound buffer limit exceeded");
        } else if (c->nstreams > 0 && dyn_aio_queued(c->aio, c->fd) < grpc_conn_outbound_cap(c)) {
            grpc_conn_drain_all_send_q(c);
        }
    }
    grpc_conn_cb_exit(c);
}

void grpc_server_on_accept(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    grpc_server_t* sv = (grpc_server_t*)ud;
    (void)aio;
    (void)buf;
    (void)len;

    if (!sv || sv->closing || !sv->listening) {
        if (res >= 0)
            dyn_aio_close(aio, res);
        return;
    }
    if (res < 0)
        return;
    if (sv->nconns >= sv->max_conns) {
        dyn_aio_close(sv->aio, res);
        return;
    }

    grpc_h2_conn_t* c = grpc_conn_new(sv->ctx, sv->aio, 1, sv->max_msg_bytes, sv->max_concurrent_streams);
    if (!c) {
        dyn_aio_close(sv->aio, res);
        return;
    }
    uint64_t now = dyn_timer_now_ms();
    c->fd = res;
    c->server = sv;
    c->use_tls = sv->use_tls;
    c->state = sv->use_tls ? GRPC_CONN_TLS_HS : GRPC_CONN_PREFACE;
    c->last_activity_ms = now;
    if (sv->preface_timeout_ms > 0)
        c->preface_deadline_ms = now + sv->preface_timeout_ms;

    c->next_sconn = sv->conns;
    if (sv->conns)
        sv->conns->prev_sconn = c;
    sv->conns = c;
    sv->nconns++;

    if (dyn_aio_recv(sv->aio, c->fd, 0, 1, grpc_conn_on_recv, c) < 0) {
        grpc_conn_close(c, GRPCK_H2_INTERNAL_ERROR, GRPCK_STATUS_UNAVAILABLE, "Accept recv failed");
        return;
    }
#ifdef CONFIG_TLS
    if (sv->use_tls && sv->tls_ctx) {
        char terr[192];
        dyn_tls_conn_t* t = dyn_tls_conn_accept(sv->tls_ctx, terr, sizeof terr);
        if (!t) {
            grpc_conn_close(c, GRPCK_H2_INTERNAL_ERROR, GRPCK_STATUS_UNAVAILABLE, "Server TLS accept failed");
            return;
        }
        if (dyn_aio_tls_attach(sv->aio, c->fd, t, grpc_server_tls_done, c) < 0) {
            dyn_tls_conn_free(t);
            grpc_conn_close(c, GRPCK_H2_INTERNAL_ERROR, GRPCK_STATUS_UNAVAILABLE, "Server TLS attach failed");
            return;
        }
        c->tls_conn = t;
    }
#endif
}

void grpc_server_tick(void* ud)
{
    grpc_server_t* sv = (grpc_server_t*)ud;
    uint64_t now;
    if (!sv || sv->closing)
        return;
    now = dyn_timer_now_ms();
    grpc_h2_conn_t* c = sv->conns;
    while (c) {
        grpc_h2_conn_t* next = c->next_sconn;
        c->cb_depth++;
        if (c->preface_deadline_ms && !c->peer_settings_seen && now >= c->preface_deadline_ms) {
            c->preface_deadline_ms = 0;
            grpc_conn_close(c, GRPCK_H2_SETTINGS_TIMEOUT, GRPCK_STATUS_DEADLINE_EXCEEDED,
                "HTTP/2 preface timeout");
            grpc_conn_cb_exit(c);
            c = next;
            continue;
        }
        if (sv->idle_timeout_ms > 0 && c->state == GRPC_CONN_OPEN && c->peer_settings_seen
            && c->nstreams == 0 && now >= c->last_activity_ms
            && now - c->last_activity_ms >= sv->idle_timeout_ms) {
            grpc_conn_close(c, GRPCK_H2_NO_ERROR, GRPCK_STATUS_UNAVAILABLE, "Idle connection timeout");
            grpc_conn_cb_exit(c);
            c = next;
            continue;
        }
        size_t i = 0;
        while (i < c->nstreams) {
            grpc_stream_t* st = c->streams[i];
            if (st->deadline_ms && now >= st->deadline_ms) {
                st->cancelled = 1;
                if (st->pending_trailers) {
                    (void)grpck_h2_write_rst_stream(&c->obuf, st->id, GRPCK_H2_CANCEL);
                    (void)grpc_conn_flush_soon(c);
                    st->closed = 1;
                    grpc_conn_detach_stream(c, st);
                } else {
                    size_t prev_n = c->nstreams;
                    (void)grpc_server_send_trailers(st, GRPCK_STATUS_DEADLINE_EXCEEDED, "Deadline exceeded", NULL);
                    if (c->nstreams == prev_n)
                        i++;
                }
            } else {
                i++;
            }
        }
        if (c->state == GRPC_CONN_OPEN && !c->closing) {
            if (c->flush_pending && c->obuf.len > 0 && grpc_conn_flush(c) < 0) {
                grpc_conn_close(c, GRPCK_H2_ENHANCE_YOUR_CALM, GRPCK_STATUS_RESOURCE_EXHAUSTED,
                    "Outbound buffer limit exceeded");
            } else if (c->nstreams > 0 && dyn_aio_queued(c->aio, c->fd) < grpc_conn_outbound_cap(c)) {
                grpc_conn_drain_all_send_q(c);
            }
        }
        grpc_conn_cb_exit(c);
        c = next;
    }
}

grpc_h2_conn_t* grpc_conn_new(JSContext* ctx, dyn_aio_t* aio, int is_server,
    uint32_t max_msg_bytes, uint32_t max_concurrent)
{
    (void)aio;
    grpc_h2_conn_t* c = (grpc_h2_conn_t*)calloc(1, sizeof(*c));
    if (!c)
        return NULL;
    // Each connection holds its own reactor ref until grpc_conn_destroy finishes at cb_depth == 0.
    c->aio = dyn_net_reactor_acquire(ctx);
    if (!c->aio) {
        free(c);
        return NULL;
    }
    c->has_reactor_ref = 1;
    c->ctx = ctx;
    c->rt = JS_GetRuntime(ctx);
    c->fd = -1;
    c->is_server = is_server;
    c->state = GRPC_CONN_CONNECTING;
    c->max_msg_bytes = max_msg_bytes ? max_msg_bytes : GRPC_DEFAULT_MAX_MSG;
    c->peer_max_frame_size = GRPCK_H2_DEFAULT_MAX_FRAME_SIZE;
    c->peer_init_stream_win = GRPCK_H2_DEFAULT_WINDOW_SIZE;
    c->local_init_stream_win = GRPC_STREAM_RECV_WINDOW;
    c->peer_max_concurrent = GRPC_DEFAULT_MAX_STREAMS;
    c->local_max_concurrent = max_concurrent ? max_concurrent : GRPC_DEFAULT_MAX_STREAMS;
    c->send_conn_win = (int64_t)GRPCK_H2_DEFAULT_WINDOW_SIZE;
    c->recv_conn_win = (int64_t)GRPCK_H2_DEFAULT_WINDOW_SIZE;
    c->next_stream_id = 1u;
    c->flush_box = JS_UNDEFINED;
    c->last_activity_ms = dyn_timer_now_ms();
    grpck_hpack_init(&c->hpack_enc, 4096u);
    grpck_hpack_init(&c->hpack_dec, 4096u);
    grpck_buf_init(&c->obuf);
    grpck_buf_init(&c->cont_buf);
    return c;
}

static void grpc_conn_close_inner(grpc_h2_conn_t* c, uint32_t goaway_err,
    int fail_code, const char* fail_msg)
{
    if (!c || c->state == GRPC_CONN_CLOSED)
        return;
    if ((c->state == GRPC_CONN_OPEN || c->state == GRPC_CONN_GOAWAY) && c->fd >= 0) {
        (void)grpck_h2_write_goaway(&c->obuf, c->last_peer_stream_id, goaway_err, NULL, 0u);
        (void)grpc_conn_flush_direct(c);
    }
    c->state = GRPC_CONN_CLOSED;
    if (c->fd >= 0 && c->aio) {
        dyn_aio_close(c->aio, c->fd);
        c->fd = -1;
    }
    while (c->nstreams > 0) {
        grpc_stream_t* st = c->streams[c->nstreams - 1u];
        c->nstreams--;
        st->in_conn = 0;
        st->conn = NULL;
        if (!c->is_server)
            grpc_stream_fail_client(st, fail_code, fail_msg ? fail_msg : "Connection closed", JS_UNDEFINED);
        else {
            st->cancelled = 1;
            st->closed = 1;
            grpc_stream_iter_finish(st, JS_UNDEFINED);
        }
        grpc_stream_unref(st);
    }
    if (!c->is_server && c->client)
        grpc_client_release_if_idle(c->client);
}

void grpc_conn_close(grpc_h2_conn_t* c, uint32_t goaway_err, int fail_code, const char* fail_msg)
{
    if (!c || c->state == GRPC_CONN_CLOSED)
        return;
    grpc_conn_close_inner(c, goaway_err, fail_code, fail_msg);
    if (c->is_server) {
        if (c->cb_depth > 0)
            c->closing = 1;
        else
            grpc_conn_destroy(c);
    }
}

void grpc_conn_destroy(grpc_h2_conn_t* c)
{
    if (!c)
        return;
    if (c->state != GRPC_CONN_CLOSED)
        grpc_conn_close_inner(c, GRPCK_H2_NO_ERROR, GRPCK_STATUS_UNAVAILABLE, "Connection destroyed");
    if (c->is_server && c->server) {
        if (c->prev_sconn)
            c->prev_sconn->next_sconn = c->next_sconn;
        else if (c->server->conns == c)
            c->server->conns = c->next_sconn;
        if (c->next_sconn)
            c->next_sconn->prev_sconn = c->prev_sconn;
        if (c->server->nconns > 0)
            c->server->nconns--;
        c->server = NULL;
        c->prev_sconn = NULL;
        c->next_sconn = NULL;
    }
    if (!c->is_server && c->client && c->client->conn == c)
        c->client->conn = NULL;
    if (c->cb_depth > 0) {
        c->closing = 1;
        return;
    }
    if (!JS_IsUndefined(c->flush_box)) {
        JS_SetOpaque(c->flush_box, NULL);
        JS_FreeValueRT(c->rt, c->flush_box);
        c->flush_box = JS_UNDEFINED;
    }
    grpck_hpack_free(&c->hpack_enc);
    grpck_hpack_free(&c->hpack_dec);
    grpck_buf_free(&c->obuf);
    grpck_buf_free(&c->cont_buf);
    free(c->rbuf);
    free(c->streams);
    if (c->has_reactor_ref) {
        c->has_reactor_ref = 0;
        dyn_net_reactor_release_rt(c->rt);
    }
    free(c);
}

void grpc_conn_mark(JSRuntime* rt, grpc_h2_conn_t* c, JS_MarkFunc* mark_func)
{
    if (!c)
        return;
    if (!JS_IsUndefined(c->flush_box))
        JS_MarkValue(rt, c->flush_box, mark_func);
    for (size_t i = 0; i < c->nstreams; i++)
        grpc_stream_mark(rt, c->streams[i], mark_func);
}

#endif
