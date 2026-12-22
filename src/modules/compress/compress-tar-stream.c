#include "compress-internal.h"
#include "dyna-libc.h"
#include "dyna-class.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_COMPRESS)

#define TAR_MAX_PAX 65536u
#define TAR_PACK_CHUNK 65536u

enum {
    TS_HDR = 0,
    TS_META = 1,
    TS_DATA = 2,
    TS_PAD = 3,
    TS_EOF = 4,
    TS_ERR = 5
};

enum {
    TP_NEXT = 0,
    TP_MEM = 1,
    TP_STREAM = 2,
    TP_PAD = 3,
    TP_DONE = 4
};

typedef struct {
    JSValue reader;
    JSValue cur_chunk;
    JSValue active_body;
    JSValue err_val;
    JSValue pending_promise;
    JSValue pending_ctrl;
    size_t cur_off;
    size_t cur_len;
    uint8_t hdr[TAR_BLOCK];
    size_t hdr_len;
    tar_ent_t pending_ent;
    tar_ent_t cur_ent;
    uint8_t* meta_buf;
    size_t meta_len;
    size_t meta_cap;
    char meta_type;
    int has_meta;
    int pax_has_size;
    int pax_has_mtime;
    uint64_t rem;
    size_t pad_rem;
    uint64_t max_entry_bytes;
    uint64_t active_entry_id;
    uint64_t next_entry_id;
    int allow_unsafe;
    int state;
    int body_done;
    int finished;
    int busy;
    int reader_closed;
} tar_unpack_t;

typedef struct {
    JSValue reader;
    JSValue promise;
    uint8_t* buf;
    size_t len;
    size_t cap;
    size_t max_hint;
    int mode;
    int done;
} tar_collect_t;

typedef struct {
    JSValue iter;
    JSValue next_fn;
    JSValue entry_reader;
    JSValue pending_promise;
    JSValue pending_ctrl;
    uint8_t* mem_buf;
    size_t mem_len;
    size_t mem_off;
    uint64_t entry_size;
    uint64_t entry_written;
    size_t pad_rem;
    int state;
    int busy;
} tar_pack_t;

static JSClassID tar_unpack_class_id;
static JSClassID tar_collect_class_id;
static JSClassID tar_pack_class_id;

static JSValue tar_take_exc(JSContext* ctx)
{
    if (JS_HasUncatchableException(ctx))
        return JS_EXCEPTION;
    return JS_GetException(ctx);
}

static JSValue tar_promise_rejected(JSContext* ctx, JSValue err)
{
    JSValue p;

    if (JS_IsException(err)) {
        if (JS_HasUncatchableException(ctx))
            return JS_EXCEPTION;
        err = JS_GetException(ctx);
    }
    p = JS_NewPromisePending(ctx);
    if (JS_IsException(p)) {
        JS_FreeValue(ctx, err);
        return p;
    }
    if (JS_PromiseSettle(ctx, p, err, 1) < 0) {
        JS_FreeValue(ctx, err);
        JS_FreeValue(ctx, p);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, err);
    return p;
}

static JSValue tar_promise_resolved(JSContext* ctx, JSValue val)
{
    JSValue p;

    if (JS_IsException(val))
        return tar_promise_rejected(ctx, JS_EXCEPTION);
    p = JS_NewPromisePending(ctx);
    if (JS_IsException(p)) {
        JS_FreeValue(ctx, val);
        return p;
    }
    if (JS_PromiseSettle(ctx, p, val, 0) < 0) {
        JS_FreeValue(ctx, val);
        JS_FreeValue(ctx, p);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, val);
    return p;
}

static void tar_unpack_close_reader(JSContext* ctx, tar_unpack_t* u, int cancel)
{
    if (!u->reader_closed && !JS_IsUndefined(u->reader)) {
        u->reader_closed = 1;
        js_streams_reader_close(ctx, u->reader, cancel);
    }
}

static void tar_unpack_clear_chunk(JSContext* ctx, tar_unpack_t* u)
{
    JS_FreeValue(ctx, u->cur_chunk);
    u->cur_chunk = JS_UNDEFINED;
    u->cur_off = 0;
    u->cur_len = 0;
}

static void tar_unpack_clear_meta(tar_unpack_t* u)
{
    free(u->meta_buf);
    u->meta_buf = NULL;
    u->meta_len = 0;
    u->meta_cap = 0;
}

static void tar_unpack_set_err(JSContext* ctx, tar_unpack_t* u, JSValue err)
{
    if (u->state == TS_ERR) {
        JS_FreeValue(ctx, err);
        return;
    }
    u->state = TS_ERR;
    u->finished = 1;
    JS_FreeValue(ctx, u->err_val);
    u->err_val = err;
    tar_unpack_clear_chunk(ctx, u);
    tar_unpack_clear_meta(u);
    tar_unpack_close_reader(ctx, u, 1);
}

static void tar_unpack_fail_syntax(JSContext* ctx, tar_unpack_t* u, const char* msg)
{
    JS_ThrowSyntaxError(ctx, "TarUnpackStream: %s", msg);
    tar_unpack_set_err(ctx, u, tar_take_exc(ctx));
}

static void tar_unpack_fail_range(JSContext* ctx, tar_unpack_t* u, const char* msg)
{
    JS_ThrowRangeError(ctx, "TarUnpackStream: %s", msg);
    tar_unpack_set_err(ctx, u, tar_take_exc(ctx));
}

static void tar_unpack_finalizer(JSRuntime* rt, JSValue val)
{
    tar_unpack_t* u = (tar_unpack_t*)JS_GetOpaque(val, tar_unpack_class_id);

    if (!u)
        return;
    JS_FreeValueRT(rt, u->reader);
    JS_FreeValueRT(rt, u->cur_chunk);
    JS_FreeValueRT(rt, u->active_body);
    JS_FreeValueRT(rt, u->err_val);
    JS_FreeValueRT(rt, u->pending_promise);
    JS_FreeValueRT(rt, u->pending_ctrl);
    free(u->meta_buf);
    free(u);
}

static void tar_unpack_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark)
{
    tar_unpack_t* u = (tar_unpack_t*)JS_GetOpaque(val, tar_unpack_class_id);

    if (!u)
        return;
    JS_MarkValue(rt, u->reader, mark);
    JS_MarkValue(rt, u->cur_chunk, mark);
    JS_MarkValue(rt, u->active_body, mark);
    JS_MarkValue(rt, u->err_val, mark);
    JS_MarkValue(rt, u->pending_promise, mark);
    JS_MarkValue(rt, u->pending_ctrl, mark);
}

static const JSClassDef tar_unpack_class = {
    "TarUnpackIterator",
    .finalizer = tar_unpack_finalizer,
    .gc_mark = tar_unpack_mark,
};

static void tar_collect_finalizer(JSRuntime* rt, JSValue val)
{
    tar_collect_t* c = (tar_collect_t*)JS_GetOpaque(val, tar_collect_class_id);

    if (!c)
        return;
    JS_FreeValueRT(rt, c->reader);
    JS_FreeValueRT(rt, c->promise);
    free(c->buf);
    free(c);
}

static void tar_collect_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark)
{
    tar_collect_t* c = (tar_collect_t*)JS_GetOpaque(val, tar_collect_class_id);

    if (!c)
        return;
    JS_MarkValue(rt, c->reader, mark);
    JS_MarkValue(rt, c->promise, mark);
}

static const JSClassDef tar_collect_class = {
    "TarEntryCollector",
    .finalizer = tar_collect_finalizer,
    .gc_mark = tar_collect_mark,
};

static void tar_pack_finalizer(JSRuntime* rt, JSValue val)
{
    tar_pack_t* p = (tar_pack_t*)JS_GetOpaque(val, tar_pack_class_id);

    if (!p)
        return;
    JS_FreeValueRT(rt, p->iter);
    JS_FreeValueRT(rt, p->next_fn);
    JS_FreeValueRT(rt, p->entry_reader);
    JS_FreeValueRT(rt, p->pending_promise);
    JS_FreeValueRT(rt, p->pending_ctrl);
    free(p->mem_buf);
    free(p);
}

static void tar_pack_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark)
{
    tar_pack_t* p = (tar_pack_t*)JS_GetOpaque(val, tar_pack_class_id);

    if (!p)
        return;
    JS_MarkValue(rt, p->iter, mark);
    JS_MarkValue(rt, p->next_fn, mark);
    JS_MarkValue(rt, p->entry_reader, mark);
    JS_MarkValue(rt, p->pending_promise, mark);
    JS_MarkValue(rt, p->pending_ctrl, mark);
}

static const JSClassDef tar_pack_class = {
    "TarPackState",
    .finalizer = tar_pack_finalizer,
    .gc_mark = tar_pack_mark,
};

static int tar_chunk_bytes(JSContext* ctx, JSValueConst v, const uint8_t** pdata,
    size_t* plen)
{
    const char* owned = NULL;

    if (dyn_arg_bytes(ctx, v, DYN_ARG_RAWBYTES, "TarStream", "chunk",
            pdata, plen, &owned)
        < 0)
        return -1;
    if (owned)
        JS_FreeCString(ctx, owned);
    return 0;
}

static int tar_ctrl_call1(JSContext* ctx, JSValueConst ctrl, const char* method,
    JSValueConst arg)
{
    JSValue fn = JS_GetPropertyStr(ctx, ctrl, method);
    JSValue r;

    if (JS_IsException(fn))
        return -1;
    r = JS_Call(ctx, fn, ctrl, 1, &arg);
    JS_FreeValue(ctx, fn);
    if (JS_IsException(r))
        return -1;
    JS_FreeValue(ctx, r);
    return 0;
}

static int tar_ctrl_close(JSContext* ctx, JSValueConst ctrl)
{
    JSValue fn = JS_GetPropertyStr(ctx, ctrl, "close");
    JSValue r;

    if (JS_IsException(fn))
        return -1;
    r = JS_Call(ctx, fn, ctrl, 0, NULL);
    JS_FreeValue(ctx, fn);
    if (JS_IsException(r))
        return -1;
    JS_FreeValue(ctx, r);
    return 0;
}

static int tar_body_is_locked(JSContext* ctx, JSValueConst body)
{
    JSValue lv;
    int locked;

    if (JS_IsUndefined(body))
        return 0;
    lv = JS_GetPropertyStr(ctx, body, "locked");
    if (JS_IsException(lv))
        return -1;
    locked = JS_ToBool(ctx, lv);
    JS_FreeValue(ctx, lv);
    return locked;
}

static void tar_unpack_settle_pending(JSContext* ctx, tar_unpack_t* u,
    JSValue val, int is_reject)
{
    JSValue p = u->pending_promise;

    u->pending_promise = JS_UNDEFINED;
    JS_FreeValue(ctx, u->pending_ctrl);
    u->pending_ctrl = JS_UNDEFINED;
    u->busy = 0;
    if (!JS_IsUndefined(p)) {
        if (!JS_IsException(val) && JS_PromiseSettle(ctx, p, val, is_reject) < 0)
            dyn_exc_drop(ctx);
        JS_FreeValue(ctx, p);
    }
    JS_FreeValue(ctx, val);
}

static JSValue tar_body_pull_rx(JSContext* ctx, JSValueConst data, int magic,
    int is_reject, JSValueConst arg);

static int tar_body_push_from_chunk(JSContext* ctx, tar_unpack_t* u,
    JSValueConst ctrl)
{
    const uint8_t* p = NULL;
    size_t len = 0;
    size_t avail, take;
    JSValue chunk;

    if (JS_IsUndefined(u->cur_chunk) || u->cur_off >= u->cur_len)
        return 0;
    if (tar_chunk_bytes(ctx, u->cur_chunk, &p, &len) < 0) {
        tar_unpack_set_err(ctx, u, tar_take_exc(ctx));
        return -1;
    }
    if (u->cur_off >= len) {
        tar_unpack_clear_chunk(ctx, u);
        return 0;
    }
    avail = len - u->cur_off;
    take = u->rem < (uint64_t)avail ? (size_t)u->rem : avail;
    chunk = dyn_bytes_to_uint8(ctx, p + u->cur_off, take);
    if (JS_IsException(chunk)) {
        tar_unpack_set_err(ctx, u, tar_take_exc(ctx));
        return -1;
    }
    u->cur_off += take;
    u->rem -= (uint64_t)take;
    if (u->cur_off >= len)
        tar_unpack_clear_chunk(ctx, u);
    if (tar_ctrl_call1(ctx, ctrl, "enqueue", chunk) < 0) {
        JS_FreeValue(ctx, chunk);
        tar_unpack_set_err(ctx, u, tar_take_exc(ctx));
        return -1;
    }
    JS_FreeValue(ctx, chunk);
    if (u->rem == 0) {
        u->body_done = 1;
        u->state = u->pad_rem > 0 ? TS_PAD : TS_HDR;
        if (tar_ctrl_close(ctx, ctrl) < 0) {
            tar_unpack_set_err(ctx, u, tar_take_exc(ctx));
            return -1;
        }
    }
    return 1;
}

static void tar_body_pull_step(JSContext* ctx, JSValueConst unpack_obj,
    tar_unpack_t* u)
{
    int rc;
    JSValue rp, rx;

    if (u->state == TS_ERR) {
        (void)tar_ctrl_call1(ctx, u->pending_ctrl, "error", u->err_val);
        tar_unpack_settle_pending(ctx, u, JS_UNDEFINED, 0);
        return;
    }
    if (u->body_done || u->state != TS_DATA) {
        (void)tar_ctrl_close(ctx, u->pending_ctrl);
        tar_unpack_settle_pending(ctx, u, JS_UNDEFINED, 0);
        return;
    }
    rc = tar_body_push_from_chunk(ctx, u, u->pending_ctrl);
    if (rc < 0) {
        (void)tar_ctrl_call1(ctx, u->pending_ctrl, "error", u->err_val);
        tar_unpack_settle_pending(ctx, u, JS_UNDEFINED, 0);
        return;
    }
    if (rc > 0) {
        tar_unpack_settle_pending(ctx, u, JS_UNDEFINED, 0);
        return;
    }
    rp = js_streams_reader_read(ctx, u->reader);
    if (JS_IsException(rp)) {
        tar_unpack_set_err(ctx, u, tar_take_exc(ctx));
        (void)tar_ctrl_call1(ctx, u->pending_ctrl, "error", u->err_val);
        tar_unpack_settle_pending(ctx, u, JS_UNDEFINED, 0);
        return;
    }
    rx = JS_NewPromiseReaction(ctx, tar_body_pull_rx, unpack_obj, 0);
    if (JS_IsException(rx)) {
        JS_FreeValue(ctx, rp);
        tar_unpack_set_err(ctx, u, tar_take_exc(ctx));
        (void)tar_ctrl_call1(ctx, u->pending_ctrl, "error", u->err_val);
        tar_unpack_settle_pending(ctx, u, JS_UNDEFINED, 0);
        return;
    }
    if (JS_PromiseReact(ctx, rp, rx) < 0) {
        JS_FreeValue(ctx, rx);
        JS_FreeValue(ctx, rp);
        tar_unpack_set_err(ctx, u, tar_take_exc(ctx));
        (void)tar_ctrl_call1(ctx, u->pending_ctrl, "error", u->err_val);
        tar_unpack_settle_pending(ctx, u, JS_UNDEFINED, 0);
        return;
    }
    JS_FreeValue(ctx, rx);
    JS_FreeValue(ctx, rp);
}

static JSValue tar_body_pull_rx(JSContext* ctx, JSValueConst data, int magic,
    int is_reject, JSValueConst arg)
{
    tar_unpack_t* u = (tar_unpack_t*)JS_GetOpaque(data, tar_unpack_class_id);
    JSValue dv, vv;
    const uint8_t* p = NULL;
    size_t len = 0;

    (void)magic;
    if (!u || u->busy != 2 || u->state == TS_EOF || u->finished)
        return JS_UNDEFINED;
    if (is_reject) {
        tar_unpack_set_err(ctx, u, JS_DupValue(ctx, arg));
        if (!u->body_done)
            (void)tar_ctrl_call1(ctx, u->pending_ctrl, "error", u->err_val);
        tar_unpack_settle_pending(ctx, u, JS_UNDEFINED, 0);
        return JS_UNDEFINED;
    }
    dv = JS_GetPropertyStr(ctx, arg, "done");
    if (JS_IsException(dv)) {
        tar_unpack_set_err(ctx, u, tar_take_exc(ctx));
        if (!u->body_done)
            (void)tar_ctrl_call1(ctx, u->pending_ctrl, "error", u->err_val);
        tar_unpack_settle_pending(ctx, u, JS_UNDEFINED, 0);
        return JS_UNDEFINED;
    }
    if (JS_ToBool(ctx, dv)) {
        JS_FreeValue(ctx, dv);
        tar_unpack_fail_syntax(ctx, u, "truncated entry data");
        if (!u->body_done)
            (void)tar_ctrl_call1(ctx, u->pending_ctrl, "error", u->err_val);
        tar_unpack_settle_pending(ctx, u, JS_UNDEFINED, 0);
        return JS_UNDEFINED;
    }
    JS_FreeValue(ctx, dv);
    vv = JS_GetPropertyStr(ctx, arg, "value");
    if (JS_IsException(vv)) {
        tar_unpack_set_err(ctx, u, tar_take_exc(ctx));
        if (!u->body_done)
            (void)tar_ctrl_call1(ctx, u->pending_ctrl, "error", u->err_val);
        tar_unpack_settle_pending(ctx, u, JS_UNDEFINED, 0);
        return JS_UNDEFINED;
    }
    if (tar_chunk_bytes(ctx, vv, &p, &len) < 0) {
        JS_FreeValue(ctx, vv);
        tar_unpack_set_err(ctx, u, tar_take_exc(ctx));
        if (!u->body_done)
            (void)tar_ctrl_call1(ctx, u->pending_ctrl, "error", u->err_val);
        tar_unpack_settle_pending(ctx, u, JS_UNDEFINED, 0);
        return JS_UNDEFINED;
    }
    if (len > 0) {
        JS_FreeValue(ctx, u->cur_chunk);
        u->cur_chunk = vv;
        u->cur_off = 0;
        u->cur_len = len;
    } else {
        JS_FreeValue(ctx, vv);
    }
    if (u->body_done) {
        tar_unpack_settle_pending(ctx, u, JS_UNDEFINED, 0);
        return JS_UNDEFINED;
    }
    tar_body_pull_step(ctx, data, u);
    return JS_UNDEFINED;
}

static JSValue tar_body_source(JSContext* ctx, JSValueConst this_val, int argc,
    JSValueConst* argv, int magic, JSValue* func_data)
{
    tar_unpack_t* u = (tar_unpack_t*)JS_GetOpaque(func_data[0], tar_unpack_class_id);
    int64_t eid = 0;
    JSValue p;

    (void)this_val;
    if (!u)
        return JS_UNDEFINED;
    if (JS_ToInt64(ctx, &eid, func_data[1]) < 0)
        return JS_EXCEPTION;
    if (magic == 1) {
        if ((uint64_t)eid == u->active_entry_id) {
            u->body_done = 1;
            if (u->busy == 2 && !JS_IsUndefined(u->pending_promise))
                return JS_DupValue(ctx, u->pending_promise);
        }
        return JS_UNDEFINED;
    }
    if (argc < 1)
        return JS_UNDEFINED;
    if ((uint64_t)eid != u->active_entry_id || u->body_done) {
        (void)tar_ctrl_close(ctx, argv[0]);
        return JS_UNDEFINED;
    }
    if (u->state == TS_ERR) {
        (void)tar_ctrl_call1(ctx, argv[0], "error", u->err_val);
        return JS_UNDEFINED;
    }
    if (u->busy) {
        return JS_ThrowTypeError(ctx, "TarUnpackStream: concurrent stream read");
    }
    {
        int rc = tar_body_push_from_chunk(ctx, u, argv[0]);
        if (rc < 0) {
            (void)tar_ctrl_call1(ctx, argv[0], "error", u->err_val);
            return JS_UNDEFINED;
        }
        if (rc > 0)
            return JS_UNDEFINED;
    }
    p = JS_NewPromisePending(ctx);
    if (JS_IsException(p))
        return p;
    u->busy = 2;
    u->pending_promise = JS_DupValue(ctx, p);
    u->pending_ctrl = JS_DupValue(ctx, argv[0]);
    tar_body_pull_step(ctx, func_data[0], u);
    return p;
}

static JSValue tar_empty_body_start(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc > 0)
        (void)tar_ctrl_close(ctx, argv[0]);
    return JS_UNDEFINED;
}

static JSValue tar_make_body_stream(JSContext* ctx, JSValueConst unpack_obj,
    uint64_t entry_id, int is_empty)
{
    JSValue g = JS_GetGlobalObject(ctx);
    JSValue ctor = JS_GetPropertyStr(ctx, g, "ReadableStream");
    JSValue src = JS_UNDEFINED;
    JSValue strat = JS_UNDEFINED;
    JSValue rs = JS_EXCEPTION;

    JS_FreeValue(ctx, g);
    if (JS_IsException(ctor))
        goto out;
    if (!JS_IsConstructor(ctx, ctor)) {
        JS_ThrowTypeError(ctx, "TarUnpackStream: ReadableStream is not available");
        goto out;
    }
    src = JS_NewObject(ctx);
    strat = JS_NewObject(ctx);
    if (JS_IsException(src) || JS_IsException(strat)
        || JS_SetPropertyStr(ctx, strat, "highWaterMark", JS_NewInt32(ctx, 0)) < 0)
        goto out;
    if (is_empty) {
        JSValue fn = JS_NewCFunction(ctx, tar_empty_body_start, "start", 1);
        if (JS_IsException(fn) || JS_SetPropertyStr(ctx, src, "start", fn) < 0)
            goto out;
    } else {
        JSValue fdata[2];
        JSValue pull_fn, cancel_fn;

        fdata[0] = unpack_obj;
        fdata[1] = JS_NewInt64(ctx, (int64_t)entry_id);
        pull_fn = JS_NewCFunctionData(ctx, tar_body_source, 1, 0, 2, fdata);
        if (JS_IsException(pull_fn) || JS_SetPropertyStr(ctx, src, "pull", pull_fn) < 0)
            goto out;
        cancel_fn = JS_NewCFunctionData(ctx, tar_body_source, 1, 1, 2, fdata);
        if (JS_IsException(cancel_fn) || JS_SetPropertyStr(ctx, src, "cancel", cancel_fn) < 0)
            goto out;
    }
    {
        JSValueConst a[2] = { src, strat };
        rs = JS_CallConstructor(ctx, ctor, 2, a);
    }
out:
    JS_FreeValue(ctx, ctor);
    JS_FreeValue(ctx, src);
    JS_FreeValue(ctx, strat);
    return rs;
}

static JSValue tar_collect_rx(JSContext* ctx, JSValueConst data, int magic,
    int is_reject, JSValueConst arg);

static void tar_collect_finish(JSContext* ctx, tar_collect_t* c,
    JSValue val, int is_reject)
{
    JSValue p = c->promise;

    c->done = 1;
    c->promise = JS_UNDEFINED;
    if (!JS_IsUndefined(c->reader)) {
        js_streams_reader_close(ctx, c->reader, is_reject ? 1 : 0);
        JS_FreeValue(ctx, c->reader);
        c->reader = JS_UNDEFINED;
    }
    free(c->buf);
    c->buf = NULL;
    c->len = 0;
    c->cap = 0;
    if (!JS_IsUndefined(p)) {
        if (!JS_IsException(val) && JS_PromiseSettle(ctx, p, val, is_reject) < 0)
            dyn_exc_drop(ctx);
        JS_FreeValue(ctx, p);
    }
    JS_FreeValue(ctx, val);
}

static void tar_collect_step(JSContext* ctx, JSValueConst col_obj,
    tar_collect_t* c)
{
    JSValue rp = js_streams_reader_read(ctx, c->reader);
    JSValue rx;

    if (JS_IsException(rp)) {
        tar_collect_finish(ctx, c, tar_take_exc(ctx), 1);
        return;
    }
    rx = JS_NewPromiseReaction(ctx, tar_collect_rx, col_obj, 0);
    if (JS_IsException(rx)) {
        JS_FreeValue(ctx, rp);
        tar_collect_finish(ctx, c, tar_take_exc(ctx), 1);
        return;
    }
    if (JS_PromiseReact(ctx, rp, rx) < 0) {
        JS_FreeValue(ctx, rx);
        JS_FreeValue(ctx, rp);
        tar_collect_finish(ctx, c, tar_take_exc(ctx), 1);
        return;
    }
    JS_FreeValue(ctx, rx);
    JS_FreeValue(ctx, rp);
}

static JSValue tar_collect_rx(JSContext* ctx, JSValueConst data, int magic,
    int is_reject, JSValueConst arg)
{
    tar_collect_t* c = (tar_collect_t*)JS_GetOpaque(data, tar_collect_class_id);
    JSValue dv, vv;
    const uint8_t* p = NULL;
    size_t len = 0;

    (void)magic;
    if (!c || c->done)
        return JS_UNDEFINED;
    if (is_reject) {
        tar_collect_finish(ctx, c, JS_DupValue(ctx, arg), 1);
        return JS_UNDEFINED;
    }
    dv = JS_GetPropertyStr(ctx, arg, "done");
    if (JS_IsException(dv)) {
        tar_collect_finish(ctx, c, tar_take_exc(ctx), 1);
        return JS_UNDEFINED;
    }
    if (JS_ToBool(ctx, dv)) {
        JSValue out;
        JS_FreeValue(ctx, dv);
        if (c->mode == 2)
            out = JS_UNDEFINED;
        else if (c->mode == 1)
            out = dyn_utf8_lossy_string(ctx,
                c->buf ? c->buf : (const uint8_t*)"", c->len);
        else
            out = dyn_bytes_to_uint8(ctx, c->buf, c->len);
        if (JS_IsException(out))
            tar_collect_finish(ctx, c, tar_take_exc(ctx), 1);
        else
            tar_collect_finish(ctx, c, out, 0);
        return JS_UNDEFINED;
    }
    JS_FreeValue(ctx, dv);
    if (c->mode != 2) {
        vv = JS_GetPropertyStr(ctx, arg, "value");
        if (JS_IsException(vv)) {
            tar_collect_finish(ctx, c, tar_take_exc(ctx), 1);
            return JS_UNDEFINED;
        }
        if (tar_chunk_bytes(ctx, vv, &p, &len) < 0) {
            JS_FreeValue(ctx, vv);
            tar_collect_finish(ctx, c, tar_take_exc(ctx), 1);
            return JS_UNDEFINED;
        }
        if (len > 0) {
            if (len > (size_t)AR_MAX_MEMBER - c->len) {
                JS_FreeValue(ctx, vv);
                JS_ThrowRangeError(ctx, "TarUnpackStream: entry exceeds 1 GiB");
                tar_collect_finish(ctx, c, tar_take_exc(ctx), 1);
                return JS_UNDEFINED;
            }
            if (c->len + len > c->cap) {
                size_t need = c->len + len;
                size_t ncap = c->cap ? c->cap : (c->max_hint && c->max_hint <= (16u << 20) ? c->max_hint : 4096u);
                uint8_t* nb;

                while (ncap < need) {
                    if (ncap > (size_t)AR_MAX_MEMBER / 2) {
                        ncap = (size_t)AR_MAX_MEMBER;
                        break;
                    }
                    ncap *= 2;
                }
                if (ncap < need)
                    ncap = need;
                nb = (uint8_t*)realloc(c->buf, ncap);
                if (!nb) {
                    JS_FreeValue(ctx, vv);
                    JS_ThrowOutOfMemory(ctx);
                    tar_collect_finish(ctx, c, tar_take_exc(ctx), 1);
                    return JS_UNDEFINED;
                }
                c->buf = nb;
                c->cap = ncap;
            }
            memcpy(c->buf + c->len, p, len);
            c->len += len;
        }
        JS_FreeValue(ctx, vv);
    }
    tar_collect_step(ctx, data, c);
    return JS_UNDEFINED;
}

static JSValue tar_entry_consume(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* func_data)
{
    JSValue reader, p, obj;
    tar_collect_t* c;
    int64_t hint = 0;

    (void)this_val;
    (void)argc;
    (void)argv;
    (void)JS_ToInt64(ctx, &hint, func_data[1]);
    reader = js_streams_reader_open(ctx, func_data[0]);
    if (JS_IsException(reader))
        return tar_promise_rejected(ctx, JS_EXCEPTION);
    p = JS_NewPromisePending(ctx);
    if (JS_IsException(p)) {
        js_streams_reader_close(ctx, reader, 0);
        JS_FreeValue(ctx, reader);
        return p;
    }
    c = (tar_collect_t*)calloc(1, sizeof(*c));
    if (!c) {
        js_streams_reader_close(ctx, reader, 0);
        JS_FreeValue(ctx, reader);
        JS_FreeValue(ctx, p);
        return JS_ThrowOutOfMemory(ctx);
    }
    c->reader = reader;
    c->promise = JS_DupValue(ctx, p);
    c->mode = magic;
    c->max_hint = hint > 0 ? (size_t)hint : 0;
    obj = JS_NewObjectProtoClass(ctx, JS_NULL, tar_collect_class_id);
    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, p);
        js_streams_reader_close(ctx, c->reader, 0);
        JS_FreeValue(ctx, c->reader);
        JS_FreeValue(ctx, c->promise);
        free(c);
        return obj;
    }
    JS_SetOpaque(obj, c);
    tar_collect_step(ctx, obj, c);
    JS_FreeValue(ctx, obj);
    return p;
}

static int tar_def_prop(JSContext* ctx, JSValueConst obj, const char* key,
    JSValue val)
{
    if (JS_IsException(val))
        return -1;
    return JS_DefinePropertyValueStr(ctx, obj, key, val, JS_PROP_C_W_E) < 0 ? -1 : 0;
}

static JSValue tar_make_entry_obj(JSContext* ctx, JSValueConst unpack_obj,
    tar_unpack_t* u)
{
    const tar_ent_t* e = &u->cur_ent;
    JSValue eo = JS_NewObject(ctx);
    JSValue body, fdata[2];
    int is_empty = (e->size == 0);
    uint64_t eid;

    if (JS_IsException(eo))
        return eo;
    u->next_entry_id++;
    eid = u->next_entry_id;
    body = tar_make_body_stream(ctx, unpack_obj, eid, is_empty);
    if (JS_IsException(body)) {
        JS_FreeValue(ctx, eo);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, u->active_body);
    u->active_body = JS_DupValue(ctx, body);
    u->active_entry_id = eid;
    u->body_done = is_empty ? 1 : 0;
    fdata[0] = body;
    fdata[1] = JS_NewInt64(ctx, (int64_t)e->size);
    if (tar_def_prop(ctx, eo, "name", JS_NewStringLen(ctx, e->name, e->nlen)) < 0
        || tar_def_prop(ctx, eo, "size", JS_NewInt64(ctx, (int64_t)e->size)) < 0
        || tar_def_prop(ctx, eo, "mtime", JS_NewInt64(ctx, (int64_t)e->mtime)) < 0
        || tar_def_prop(ctx, eo, "mode", JS_NewInt64(ctx, (int64_t)e->mode)) < 0
        || tar_def_prop(ctx, eo, "type", JS_NewString(ctx, dyn_tar_type_name(e->type))) < 0
        || (e->linklen > 0
            && tar_def_prop(ctx, eo, "linkname",
                   JS_NewStringLen(ctx, e->link, e->linklen))
                < 0)
        || tar_def_prop(ctx, eo, "body", JS_DupValue(ctx, body)) < 0
        || tar_def_prop(ctx, eo, "bytes",
               JS_NewCFunctionData(ctx, tar_entry_consume, 0, 0, 2, fdata))
            < 0
        || tar_def_prop(ctx, eo, "text",
               JS_NewCFunctionData(ctx, tar_entry_consume, 0, 1, 2, fdata))
            < 0
        || tar_def_prop(ctx, eo, "drain",
               JS_NewCFunctionData(ctx, tar_entry_consume, 0, 2, 2, fdata))
            < 0) {
        JS_FreeValue(ctx, fdata[1]);
        JS_FreeValue(ctx, body);
        JS_FreeValue(ctx, eo);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, fdata[1]);
    JS_FreeValue(ctx, body);
    return eo;
}

static int tar_unpack_apply_meta(JSContext* ctx, tar_unpack_t* u)
{
    if (u->meta_type == 'L') {
        size_t nlen = u->meta_len > AR_MAX_NAME ? AR_MAX_NAME : u->meta_len;
        if (nlen && u->meta_buf)
            memcpy(u->pending_ent.name, u->meta_buf, nlen);
        while (nlen && u->pending_ent.name[nlen - 1] == 0)
            nlen--;
        u->pending_ent.name[nlen] = 0;
        u->pending_ent.nlen = nlen;
        u->has_meta = 1;
    } else if (u->meta_type == 'K') {
        if (u->pending_ent.linklen == 0) {
            size_t klen = u->meta_len > AR_MAX_NAME ? AR_MAX_NAME : u->meta_len;
            if (klen && u->meta_buf)
                memcpy(u->pending_ent.link, u->meta_buf, klen);
            while (klen && u->pending_ent.link[klen - 1] == 0)
                klen--;
            u->pending_ent.link[klen] = 0;
            u->pending_ent.linklen = klen;
        }
        u->has_meta = 1;
    } else if (u->meta_type == 'x' || u->meta_type == 'X') {
        if (u->meta_len && u->meta_buf
            && arck_tar_pax(u->meta_buf, u->meta_len, &u->pending_ent,
                   &u->pax_has_size, &u->pax_has_mtime, 1)
                < 0) {
            tar_unpack_clear_meta(u);
            tar_unpack_fail_syntax(ctx, u, "malformed PAX extended header");
            return -1;
        }
        u->has_meta = 1;
    }
    tar_unpack_clear_meta(u);
    return 0;
}

static int tar_unpack_parse_hdr(JSContext* ctx, tar_unpack_t* u)
{
    uint64_t size = 0, mtime = 0, mode = 0;
    char tflag;
    int rc;

    if (arck_tar_is_zero_block(u->hdr)) {
        if (u->has_meta) {
            tar_unpack_fail_syntax(ctx, u, "unexpected zero block after extended header");
            return -1;
        }
        u->state = TS_EOF;
        u->finished = 1;
        tar_unpack_close_reader(ctx, u, 0);
        return 2;
    }
    rc = arck_tar_header_nums(u->hdr, &size, &mtime, &mode);
    if (rc < 0) {
        tar_unpack_fail_syntax(ctx, u,
            rc == -1 ? "header checksum mismatch" : "unreadable size field");
        return -1;
    }
    tflag = (char)u->hdr[156];
    if (tflag == 'L' || tflag == 'K' || tflag == 'x' || tflag == 'X' || tflag == 'g') {
        size_t cap_lim = (tflag == 'L' || tflag == 'K') ? (AR_MAX_NAME + 1u) : TAR_MAX_PAX;
        if (size > (uint64_t)cap_lim) {
            tar_unpack_fail_range(ctx, u, "extended header exceeds size limit");
            return -1;
        }
        tar_unpack_clear_meta(u);
        if (size > 0 && tflag != 'g') {
            u->meta_buf = (uint8_t*)malloc((size_t)size);
            if (!u->meta_buf) {
                JS_ThrowOutOfMemory(ctx);
                tar_unpack_set_err(ctx, u, tar_take_exc(ctx));
                return -1;
            }
            u->meta_cap = (size_t)size;
        }
        u->meta_len = 0;
        u->meta_type = tflag;
        u->rem = size;
        u->pad_rem = (size_t)((TAR_BLOCK - (size % TAR_BLOCK)) % TAR_BLOCK);
        if (u->rem > 0)
            u->state = TS_META;
        else {
            if (tar_unpack_apply_meta(ctx, u) < 0)
                return -1;
            u->state = u->pad_rem > 0 ? TS_PAD : TS_HDR;
        }
        u->hdr_len = 0;
        return 0;
    }
    if (u->has_meta) {
        u->cur_ent = u->pending_ent;
        memset(&u->pending_ent, 0, sizeof(u->pending_ent));
        u->has_meta = 0;
    } else {
        memset(&u->cur_ent, 0, sizeof(u->cur_ent));
        u->pax_has_size = 0;
        u->pax_has_mtime = 0;
    }
    u->cur_ent.type = tflag;
    if (u->cur_ent.nlen == 0)
        arck_tar_header_name(u->hdr, &u->cur_ent);
    if (u->cur_ent.linklen == 0) {
        size_t k = 0;
        while (k < 100 && u->hdr[157 + k])
            k++;
        memcpy(u->cur_ent.link, u->hdr + 157, k);
        u->cur_ent.link[k] = 0;
        u->cur_ent.linklen = k;
    }
    if (!u->pax_has_size)
        u->cur_ent.size = size;
    if (!u->pax_has_mtime)
        u->cur_ent.mtime = mtime;
    u->pax_has_size = 0;
    u->pax_has_mtime = 0;
    u->cur_ent.mode = mode;
    if (u->cur_ent.size > u->max_entry_bytes) {
        tar_unpack_fail_range(ctx, u, "entry size exceeds maxEntryBytes");
        return -1;
    }
    if (!u->allow_unsafe && !arck_ar_name_safe(u->cur_ent.name, u->cur_ent.nlen)) {
        tar_unpack_fail_syntax(ctx, u, "entry name is not safe");
        return -1;
    }
    if (!u->allow_unsafe && u->cur_ent.linklen > 0
        && !arck_ar_name_safe(u->cur_ent.link, u->cur_ent.linklen)) {
        tar_unpack_fail_syntax(ctx, u, "link target is not safe");
        return -1;
    }
    u->hdr_len = 0;
    u->rem = u->cur_ent.size;
    u->pad_rem = (size_t)((TAR_BLOCK - (u->cur_ent.size % TAR_BLOCK)) % TAR_BLOCK);
    if (u->rem > 0)
        u->state = TS_DATA;
    else if (u->pad_rem > 0)
        u->state = TS_PAD;
    else
        u->state = TS_HDR;
    return 1;
}

static int tar_unpack_advance_sync(JSContext* ctx, tar_unpack_t* u)
{
    for (;;) {
        const uint8_t* p = NULL;
        size_t len = 0;
        size_t avail;

        if (u->state == TS_ERR)
            return -1;
        if (u->state == TS_EOF)
            return 2;
        if (JS_IsUndefined(u->cur_chunk) || u->cur_off >= u->cur_len)
            return 0;
        if (tar_chunk_bytes(ctx, u->cur_chunk, &p, &len) < 0) {
            tar_unpack_set_err(ctx, u, tar_take_exc(ctx));
            return -1;
        }
        if (u->cur_off >= len) {
            tar_unpack_clear_chunk(ctx, u);
            return 0;
        }
        avail = len - u->cur_off;
        if (u->state == TS_DATA) {
            size_t take = u->rem < (uint64_t)avail ? (size_t)u->rem : avail;
            u->cur_off += take;
            u->rem -= (uint64_t)take;
            if (u->cur_off >= len)
                tar_unpack_clear_chunk(ctx, u);
            if (u->rem == 0)
                u->state = u->pad_rem > 0 ? TS_PAD : TS_HDR;
            continue;
        }
        if (u->state == TS_META) {
            size_t take = u->rem < (uint64_t)avail ? (size_t)u->rem : avail;
            if (u->meta_buf && take > 0 && u->meta_len + take <= u->meta_cap) {
                memcpy(u->meta_buf + u->meta_len, p + u->cur_off, take);
                u->meta_len += take;
            }
            u->cur_off += take;
            u->rem -= (uint64_t)take;
            if (u->cur_off >= len)
                tar_unpack_clear_chunk(ctx, u);
            if (u->rem == 0) {
                if (tar_unpack_apply_meta(ctx, u) < 0)
                    return -1;
                u->state = u->pad_rem > 0 ? TS_PAD : TS_HDR;
            }
            continue;
        }
        if (u->state == TS_PAD) {
            size_t take = u->pad_rem < avail ? u->pad_rem : avail;
            u->cur_off += take;
            u->pad_rem -= take;
            if (u->cur_off >= len)
                tar_unpack_clear_chunk(ctx, u);
            if (u->pad_rem == 0)
                u->state = TS_HDR;
            continue;
        }
        if (u->state == TS_HDR) {
            size_t need = TAR_BLOCK - u->hdr_len;
            size_t take = need < avail ? need : avail;
            memcpy(u->hdr + u->hdr_len, p + u->cur_off, take);
            u->hdr_len += take;
            u->cur_off += take;
            if (u->cur_off >= len)
                tar_unpack_clear_chunk(ctx, u);
            if (u->hdr_len == TAR_BLOCK) {
                int rc = tar_unpack_parse_hdr(ctx, u);
                if (rc != 0)
                    return rc;
            }
            continue;
        }
    }
}

static JSValue tar_unpack_next_rx(JSContext* ctx, JSValueConst data, int magic,
    int is_reject, JSValueConst arg);

static void tar_unpack_drive(JSContext* ctx, JSValueConst unpack_obj,
    tar_unpack_t* u)
{
    int rc = tar_unpack_advance_sync(ctx, u);
    JSValue rp, rx;

    if (rc == 1) {
        JSValue eo = tar_make_entry_obj(ctx, unpack_obj, u);
        if (JS_IsException(eo)) {
            tar_unpack_set_err(ctx, u, tar_take_exc(ctx));
            tar_unpack_settle_pending(ctx, u, JS_DupValue(ctx, u->err_val), 1);
            return;
        }
        {
            JSValue ir = JS_NewIterResult(ctx, eo, 0);
            if (JS_IsException(ir)) {
                tar_unpack_set_err(ctx, u, tar_take_exc(ctx));
                tar_unpack_settle_pending(ctx, u, JS_DupValue(ctx, u->err_val), 1);
                return;
            }
            tar_unpack_settle_pending(ctx, u, ir, 0);
        }
        return;
    }
    if (rc == 2) {
        JSValue ir = JS_NewIterResult(ctx, JS_UNDEFINED, 1);
        if (JS_IsException(ir)) {
            tar_unpack_set_err(ctx, u, tar_take_exc(ctx));
            tar_unpack_settle_pending(ctx, u, JS_DupValue(ctx, u->err_val), 1);
            return;
        }
        tar_unpack_settle_pending(ctx, u, ir, 0);
        return;
    }
    if (rc < 0) {
        tar_unpack_settle_pending(ctx, u, JS_DupValue(ctx, u->err_val), 1);
        return;
    }
    rp = js_streams_reader_read(ctx, u->reader);
    if (JS_IsException(rp)) {
        tar_unpack_set_err(ctx, u, tar_take_exc(ctx));
        tar_unpack_settle_pending(ctx, u, JS_DupValue(ctx, u->err_val), 1);
        return;
    }
    rx = JS_NewPromiseReaction(ctx, tar_unpack_next_rx, unpack_obj, 0);
    if (JS_IsException(rx)) {
        JS_FreeValue(ctx, rp);
        tar_unpack_set_err(ctx, u, tar_take_exc(ctx));
        tar_unpack_settle_pending(ctx, u, JS_DupValue(ctx, u->err_val), 1);
        return;
    }
    if (JS_PromiseReact(ctx, rp, rx) < 0) {
        JS_FreeValue(ctx, rx);
        JS_FreeValue(ctx, rp);
        tar_unpack_set_err(ctx, u, tar_take_exc(ctx));
        tar_unpack_settle_pending(ctx, u, JS_DupValue(ctx, u->err_val), 1);
        return;
    }
    JS_FreeValue(ctx, rx);
    JS_FreeValue(ctx, rp);
}

static JSValue tar_unpack_next_rx(JSContext* ctx, JSValueConst data, int magic,
    int is_reject, JSValueConst arg)
{
    tar_unpack_t* u = (tar_unpack_t*)JS_GetOpaque(data, tar_unpack_class_id);
    JSValue dv, vv;
    const uint8_t* p = NULL;
    size_t len = 0;

    (void)magic;
    if (!u || u->busy != 1 || u->state == TS_EOF || u->finished)
        return JS_UNDEFINED;
    if (is_reject) {
        tar_unpack_set_err(ctx, u, JS_DupValue(ctx, arg));
        tar_unpack_settle_pending(ctx, u, JS_DupValue(ctx, u->err_val), 1);
        return JS_UNDEFINED;
    }
    dv = JS_GetPropertyStr(ctx, arg, "done");
    if (JS_IsException(dv)) {
        tar_unpack_set_err(ctx, u, tar_take_exc(ctx));
        tar_unpack_settle_pending(ctx, u, JS_DupValue(ctx, u->err_val), 1);
        return JS_UNDEFINED;
    }
    if (JS_ToBool(ctx, dv)) {
        JS_FreeValue(ctx, dv);
        if (u->state == TS_HDR && u->hdr_len == 0 && !u->has_meta) {
            u->state = TS_EOF;
            u->finished = 1;
            tar_unpack_close_reader(ctx, u, 0);
            {
                JSValue ir = JS_NewIterResult(ctx, JS_UNDEFINED, 1);
                if (JS_IsException(ir)) {
                    tar_unpack_set_err(ctx, u, tar_take_exc(ctx));
                    tar_unpack_settle_pending(ctx, u, JS_DupValue(ctx, u->err_val), 1);
                    return JS_UNDEFINED;
                }
                tar_unpack_settle_pending(ctx, u, ir, 0);
            }
            return JS_UNDEFINED;
        }
        if (u->state == TS_DATA)
            tar_unpack_fail_syntax(ctx, u, "truncated entry data");
        else if (u->state == TS_META)
            tar_unpack_fail_syntax(ctx, u, "truncated extended header");
        else if (u->state == TS_PAD)
            tar_unpack_fail_syntax(ctx, u, "truncated entry padding");
        else if (u->hdr_len > 0)
            tar_unpack_fail_syntax(ctx, u, "truncated tar header");
        else
            tar_unpack_fail_syntax(ctx, u, "truncated archive after extended header");
        tar_unpack_settle_pending(ctx, u, JS_DupValue(ctx, u->err_val), 1);
        return JS_UNDEFINED;
    }
    JS_FreeValue(ctx, dv);
    vv = JS_GetPropertyStr(ctx, arg, "value");
    if (JS_IsException(vv)) {
        tar_unpack_set_err(ctx, u, tar_take_exc(ctx));
        tar_unpack_settle_pending(ctx, u, JS_DupValue(ctx, u->err_val), 1);
        return JS_UNDEFINED;
    }
    if (tar_chunk_bytes(ctx, vv, &p, &len) < 0) {
        JS_FreeValue(ctx, vv);
        tar_unpack_set_err(ctx, u, tar_take_exc(ctx));
        tar_unpack_settle_pending(ctx, u, JS_DupValue(ctx, u->err_val), 1);
        return JS_UNDEFINED;
    }
    if (len > 0) {
        JS_FreeValue(ctx, u->cur_chunk);
        u->cur_chunk = vv;
        u->cur_off = 0;
        u->cur_len = len;
    } else {
        JS_FreeValue(ctx, vv);
    }
    tar_unpack_drive(ctx, data, u);
    return JS_UNDEFINED;
}

static JSValue tar_unpack_next(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    tar_unpack_t* u = (tar_unpack_t*)JS_GetOpaque2(ctx, this_val, tar_unpack_class_id);
    JSValue p;

    (void)argc;
    (void)argv;
    if (!u)
        return JS_EXCEPTION;
    if (u->busy) {
        JS_ThrowTypeError(ctx, "TarUnpackStream: concurrent next() or read in progress");
        return tar_promise_rejected(ctx, JS_EXCEPTION);
    }
    if (u->state == TS_ERR)
        return tar_promise_rejected(ctx, JS_DupValue(ctx, u->err_val));
    if (u->finished || u->state == TS_EOF)
        return tar_promise_resolved(ctx, JS_NewIterResult(ctx, JS_UNDEFINED, 1));
    if (u->active_entry_id != 0) {
        if (!u->body_done) {
            int locked = tar_body_is_locked(ctx, u->active_body);
            if (locked < 0)
                return tar_promise_rejected(ctx, JS_EXCEPTION);
            if (locked) {
                JS_ThrowTypeError(ctx,
                    "TarUnpackStream: cannot advance while previous entry body is locked");
                return tar_promise_rejected(ctx, JS_EXCEPTION);
            }
            u->body_done = 1;
        }
        u->active_entry_id = 0;
        JS_FreeValue(ctx, u->active_body);
        u->active_body = JS_UNDEFINED;
    }
    p = JS_NewPromisePending(ctx);
    if (JS_IsException(p))
        return p;
    u->busy = 1;
    u->pending_promise = JS_DupValue(ctx, p);
    tar_unpack_drive(ctx, this_val, u);
    return p;
}

static JSValue tar_unpack_return(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    tar_unpack_t* u = (tar_unpack_t*)JS_GetOpaque2(ctx, this_val, tar_unpack_class_id);

    (void)argc;
    (void)argv;
    if (!u)
        return JS_EXCEPTION;
    u->finished = 1;
    if (u->state != TS_ERR)
        u->state = TS_EOF;
    u->active_entry_id = 0;
    u->body_done = 1;
    if (u->busy == 1) {
        JSValue ir = JS_NewIterResult(ctx, JS_UNDEFINED, 1);
        if (JS_IsException(ir)) {
            JSValue err = tar_take_exc(ctx);
            tar_unpack_settle_pending(ctx, u, err, 1);
        } else {
            tar_unpack_settle_pending(ctx, u, ir, 0);
        }
    } else if (u->busy == 2) {
        if (!JS_IsUndefined(u->pending_ctrl))
            (void)tar_ctrl_close(ctx, u->pending_ctrl);
        tar_unpack_settle_pending(ctx, u, JS_UNDEFINED, 0);
    }
    JS_FreeValue(ctx, u->active_body);
    u->active_body = JS_UNDEFINED;
    tar_unpack_clear_chunk(ctx, u);
    tar_unpack_clear_meta(u);
    tar_unpack_close_reader(ctx, u, 1);
    return tar_promise_resolved(ctx, JS_NewIterResult(ctx, JS_UNDEFINED, 1));
}

static JSValue tar_unpack_self(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return JS_DupValue(ctx, this_val);
}

static const JSCFunctionListEntry tar_unpack_proto[] = {
    JS_CFUNC_DEF("next", 0, tar_unpack_next),
    JS_CFUNC_DEF("return", 0, tar_unpack_return),
    JS_CFUNC_DEF("[Symbol.asyncIterator]", 0, tar_unpack_self),
};

JSValue dyn_tar_unpack_stream(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "allowUnsafeNames", "maxEntryBytes" };
    int allow_unsafe = 0;
    uint64_t max_entry = (uint64_t)AR_MAX_MEMBER;
    JSValue reader, proto, obj;
    tar_unpack_t* u;

    (void)this_val;
    if (argc < 1 || js_streams_kind(argv[0]) != 1)
        return JS_ThrowTypeError(ctx,
            "TarUnpackStream(src[, opts]): src must be a ReadableStream");
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        JSValue v;
        if (!JS_IsObject(argv[1]) || JS_IsFunction(ctx, argv[1]))
            return JS_ThrowTypeError(ctx,
                "TarUnpackStream: opts must be an object");
        if (dyn_opts_strict(ctx, argv[1], keys, 2) < 0)
            return JS_EXCEPTION;
        v = JS_GetPropertyStr(ctx, argv[1], "allowUnsafeNames");
        if (JS_IsException(v))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(v)) {
            allow_unsafe = cpr_bool(ctx, v);
            JS_FreeValue(ctx, v);
            if (allow_unsafe < 0)
                return JS_EXCEPTION;
        } else {
            JS_FreeValue(ctx, v);
        }
        v = JS_GetPropertyStr(ctx, argv[1], "maxEntryBytes");
        if (JS_IsException(v))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(v)) {
            int64_t lim = 0;
            if (dyn_arg_int(ctx, v, "TarUnpackStream", "maxEntryBytes",
                    DYN_ARG_SAFE_MIN, DYN_ARG_SAFE_MAX, &lim)
                < 0) {
                JS_FreeValue(ctx, v);
                return JS_EXCEPTION;
            }
            JS_FreeValue(ctx, v);
            if (lim < 1 || (uint64_t)lim > (uint64_t)AR_MAX_MEMBER)
                return JS_ThrowRangeError(ctx,
                    "TarUnpackStream: maxEntryBytes must be an integer in [1, %u]",
                    AR_MAX_MEMBER);
            max_entry = (uint64_t)lim;
        } else {
            JS_FreeValue(ctx, v);
        }
    }
    reader = js_streams_reader_open(ctx, argv[0]);
    if (JS_IsException(reader))
        return reader;
    u = (tar_unpack_t*)calloc(1, sizeof(*u));
    if (!u) {
        js_streams_reader_close(ctx, reader, 0);
        JS_FreeValue(ctx, reader);
        return JS_ThrowOutOfMemory(ctx);
    }
    u->reader = reader;
    u->cur_chunk = JS_UNDEFINED;
    u->active_body = JS_UNDEFINED;
    u->err_val = JS_UNDEFINED;
    u->pending_promise = JS_UNDEFINED;
    u->pending_ctrl = JS_UNDEFINED;
    u->allow_unsafe = allow_unsafe;
    u->max_entry_bytes = max_entry;
    u->state = TS_HDR;
    proto = JS_GetClassProto(ctx, tar_unpack_class_id);
    obj = JS_NewObjectProtoClass(ctx, proto, tar_unpack_class_id);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj)) {
        js_streams_reader_close(ctx, u->reader, 0);
        JS_FreeValue(ctx, u->reader);
        free(u);
        return obj;
    }
    JS_SetOpaque(obj, u);
    return obj;
}

static size_t tar_dec_digits(size_t v)
{
    size_t d = 1;
    while (v >= 10) {
        v /= 10;
        d++;
    }
    return d;
}

static void tar_pax_append(ab_t* b, const char* key, const char* val, size_t vlen)
{
    size_t klen = strlen(key);
    size_t body = 1u + klen + 1u + vlen + 1u;
    size_t digits = 1;
    size_t total;
    char pfx[32];
    int pn;

    for (;;) {
        size_t ad;
        total = digits + body;
        ad = tar_dec_digits(total);
        if (ad == digits)
            break;
        digits = ad;
    }
    pn = snprintf(pfx, sizeof(pfx), "%zu ", total);
    if (pn > 0)
        arck_ab_write(b, pfx, (size_t)pn);
    arck_ab_write(b, key, klen);
    arck_ab_write(b, "=", 1);
    arck_ab_write(b, val, vlen);
    arck_ab_write(b, "\n", 1);
}

static int tar_pack_build_headers(JSContext* ctx, ab_t* out, const char* name,
    size_t nlen, uint64_t size, uint64_t mtime,
    uint64_t mode, char type)
{
    uint8_t h[TAR_BLOCK];
    int need_path = !dyn_tar_name_fits_ustar(name, nlen);
    int need_size = size > 077777777777ULL;
    int need_mtime = mtime > 077777777777ULL;

    if (!need_path && !need_size && !need_mtime) {
        (void)dyn_tar_build_ustar_header(h, name, nlen, size, mtime, mode, type, 0);
        arck_ab_write(out, h, TAR_BLOCK);
        if (out->oom) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        return 0;
    }
    {
        ab_t pax;
        uint8_t ph[TAR_BLOCK];
        size_t pax_pad;
        char nbuf[32];
        int nn;

        arck_ab_init(&pax);
        if (need_path)
            tar_pax_append(&pax, "path", name, nlen);
        if (need_size) {
            nn = snprintf(nbuf, sizeof(nbuf), "%llu", (unsigned long long)size);
            if (nn > 0)
                tar_pax_append(&pax, "size", nbuf, (size_t)nn);
        }
        if (need_mtime) {
            nn = snprintf(nbuf, sizeof(nbuf), "%llu", (unsigned long long)mtime);
            if (nn > 0)
                tar_pax_append(&pax, "mtime", nbuf, (size_t)nn);
        }
        if (pax.oom) {
            arck_ab_free(&pax);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        if (dyn_tar_build_ustar_header(ph, "PaxHeader", 9, (uint64_t)pax.n,
                0, 0644, 'x', 0)
            < 0) {
            arck_ab_free(&pax);
            JS_ThrowRangeError(ctx, "TarPackStream: PAX header overflow");
            return -1;
        }
        arck_ab_write(out, ph, TAR_BLOCK);
        arck_ab_write(out, pax.p, pax.n);
        pax_pad = (TAR_BLOCK - (pax.n % TAR_BLOCK)) % TAR_BLOCK;
        if (pax_pad)
            arck_ab_zero(out, pax_pad);
        arck_ab_free(&pax);
        (void)dyn_tar_build_ustar_header(h, name, nlen,
            need_size ? 0 : size,
            need_mtime ? 0 : mtime,
            mode, type, 1);
        arck_ab_write(out, h, TAR_BLOCK);
        if (out->oom) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
    }
    return 0;
}

static void tar_pack_close_iter(JSContext* ctx, tar_pack_t* p)
{
    JSValue it = p->iter;
    JSValue ret_fn;

    p->iter = JS_UNDEFINED;
    JS_FreeValue(ctx, p->next_fn);
    p->next_fn = JS_UNDEFINED;
    if (JS_IsUndefined(it))
        return;
    ret_fn = JS_GetPropertyStr(ctx, it, "return");
    if (!JS_IsException(ret_fn) && JS_IsFunction(ctx, ret_fn)) {
        JSValue rr = JS_Call(ctx, ret_fn, it, 0, NULL);
        if (JS_IsException(rr)) {
            if (!JS_HasUncatchableException(ctx))
                JS_FreeValue(ctx, JS_GetException(ctx));
        } else {
            JS_PromiseMarkHandled(ctx, rr);
            JS_FreeValue(ctx, rr);
        }
    } else if (JS_IsException(ret_fn)) {
        if (!JS_HasUncatchableException(ctx))
            JS_FreeValue(ctx, JS_GetException(ctx));
    }
    JS_FreeValue(ctx, ret_fn);
    JS_FreeValue(ctx, it);
}

static void tar_pack_close_entry_reader(JSContext* ctx, tar_pack_t* p, int cancel)
{
    if (!JS_IsUndefined(p->entry_reader)) {
        js_streams_reader_close(ctx, p->entry_reader, cancel);
        JS_FreeValue(ctx, p->entry_reader);
        p->entry_reader = JS_UNDEFINED;
    }
}

static void tar_pack_settle(JSContext* ctx, tar_pack_t* p, JSValue val, int is_reject)
{
    JSValue pr = p->pending_promise;

    p->pending_promise = JS_UNDEFINED;
    JS_FreeValue(ctx, p->pending_ctrl);
    p->pending_ctrl = JS_UNDEFINED;
    p->busy = 0;
    if (!JS_IsUndefined(pr)) {
        if (!JS_IsException(val) && JS_PromiseSettle(ctx, pr, val, is_reject) < 0)
            dyn_exc_drop(ctx);
        JS_FreeValue(ctx, pr);
    }
    JS_FreeValue(ctx, val);
}

static void tar_pack_fail(JSContext* ctx, tar_pack_t* p, JSValue err)
{
    p->state = TP_DONE;
    tar_pack_close_entry_reader(ctx, p, 1);
    tar_pack_close_iter(ctx, p);
    free(p->mem_buf);
    p->mem_buf = NULL;
    p->mem_len = 0;
    p->mem_off = 0;
    tar_pack_settle(ctx, p, err, 1);
}

static JSValue tar_pack_next_rx(JSContext* ctx, JSValueConst data, int magic,
    int is_reject, JSValueConst arg);
static JSValue tar_pack_stream_rx(JSContext* ctx, JSValueConst data, int magic,
    int is_reject, JSValueConst arg);

static void tar_pack_step(JSContext* ctx, JSValueConst pack_obj, tar_pack_t* p)
{
    if (p->state == TP_DONE) {
        tar_pack_settle(ctx, p, JS_UNDEFINED, 0);
        return;
    }
    if (p->state == TP_PAD) {
        uint8_t zeros[TAR_BLOCK];
        JSValue chunk;

        memset(zeros, 0, p->pad_rem);
        chunk = dyn_bytes_to_uint8(ctx, zeros, p->pad_rem);
        if (JS_IsException(chunk)) {
            tar_pack_fail(ctx, p, tar_take_exc(ctx));
            return;
        }
        p->pad_rem = 0;
        p->state = TP_NEXT;
        if (tar_ctrl_call1(ctx, p->pending_ctrl, "enqueue", chunk) < 0) {
            JS_FreeValue(ctx, chunk);
            tar_pack_fail(ctx, p, tar_take_exc(ctx));
            return;
        }
        JS_FreeValue(ctx, chunk);
        tar_pack_settle(ctx, p, JS_UNDEFINED, 0);
        return;
    }
    if (p->state == TP_MEM) {
        size_t avail = p->mem_len - p->mem_off;
        size_t take = avail > TAR_PACK_CHUNK ? TAR_PACK_CHUNK : avail;
        JSValue chunk = dyn_bytes_to_uint8(ctx, p->mem_buf + p->mem_off, take);

        if (JS_IsException(chunk)) {
            tar_pack_fail(ctx, p, tar_take_exc(ctx));
            return;
        }
        p->mem_off += take;
        if (p->mem_off >= p->mem_len) {
            free(p->mem_buf);
            p->mem_buf = NULL;
            p->mem_len = 0;
            p->mem_off = 0;
            p->state = p->pad_rem > 0 ? TP_PAD : TP_NEXT;
        }
        if (tar_ctrl_call1(ctx, p->pending_ctrl, "enqueue", chunk) < 0) {
            JS_FreeValue(ctx, chunk);
            tar_pack_fail(ctx, p, tar_take_exc(ctx));
            return;
        }
        JS_FreeValue(ctx, chunk);
        tar_pack_settle(ctx, p, JS_UNDEFINED, 0);
        return;
    }
    if (p->state == TP_STREAM) {
        JSValue rp = js_streams_reader_read(ctx, p->entry_reader);
        JSValue rx;

        if (JS_IsException(rp)) {
            tar_pack_fail(ctx, p, tar_take_exc(ctx));
            return;
        }
        rx = JS_NewPromiseReaction(ctx, tar_pack_stream_rx, pack_obj, 0);
        if (JS_IsException(rx)) {
            JS_FreeValue(ctx, rp);
            tar_pack_fail(ctx, p, tar_take_exc(ctx));
            return;
        }
        if (JS_PromiseReact(ctx, rp, rx) < 0) {
            JS_FreeValue(ctx, rx);
            JS_FreeValue(ctx, rp);
            tar_pack_fail(ctx, p, tar_take_exc(ctx));
            return;
        }
        JS_FreeValue(ctx, rx);
        JS_FreeValue(ctx, rp);
        return;
    }
    {
        JSValue res = JS_Call(ctx, p->next_fn, p->iter, 0, NULL);
        JSValue rx;

        if (JS_IsException(res)) {
            tar_pack_fail(ctx, p, tar_take_exc(ctx));
            return;
        }
        rx = JS_NewPromiseReaction(ctx, tar_pack_next_rx, pack_obj, 0);
        if (JS_IsException(rx)) {
            JS_FreeValue(ctx, res);
            tar_pack_fail(ctx, p, tar_take_exc(ctx));
            return;
        }
        if (JS_PromiseUponResolvedWith(ctx, res, rx) < 0) {
            JS_FreeValue(ctx, rx);
            JS_FreeValue(ctx, res);
            tar_pack_fail(ctx, p, tar_take_exc(ctx));
            return;
        }
        JS_FreeValue(ctx, rx);
        JS_FreeValue(ctx, res);
    }
}

static JSValue tar_pack_stream_rx(JSContext* ctx, JSValueConst data, int magic,
    int is_reject, JSValueConst arg)
{
    tar_pack_t* p = (tar_pack_t*)JS_GetOpaque(data, tar_pack_class_id);
    JSValue dv, vv;
    const uint8_t* ptr = NULL;
    size_t len = 0;

    (void)magic;
    if (!p || !p->busy || p->state != TP_STREAM)
        return JS_UNDEFINED;
    if (is_reject) {
        tar_pack_fail(ctx, p, JS_DupValue(ctx, arg));
        return JS_UNDEFINED;
    }
    dv = JS_GetPropertyStr(ctx, arg, "done");
    if (JS_IsException(dv)) {
        tar_pack_fail(ctx, p, tar_take_exc(ctx));
        return JS_UNDEFINED;
    }
    if (JS_ToBool(ctx, dv)) {
        JS_FreeValue(ctx, dv);
        tar_pack_close_entry_reader(ctx, p, 0);
        if (p->entry_written != p->entry_size) {
            JS_ThrowRangeError(ctx,
                "TarPackStream: entry stream yielded %llu bytes, expected %llu",
                (unsigned long long)p->entry_written,
                (unsigned long long)p->entry_size);
            tar_pack_fail(ctx, p, tar_take_exc(ctx));
            return JS_UNDEFINED;
        }
        if (p->pad_rem > 0) {
            p->state = TP_PAD;
            tar_pack_step(ctx, data, p);
            return JS_UNDEFINED;
        }
        p->state = TP_NEXT;
        tar_pack_step(ctx, data, p);
        return JS_UNDEFINED;
    }
    JS_FreeValue(ctx, dv);
    vv = JS_GetPropertyStr(ctx, arg, "value");
    if (JS_IsException(vv)) {
        tar_pack_fail(ctx, p, tar_take_exc(ctx));
        return JS_UNDEFINED;
    }
    if (tar_chunk_bytes(ctx, vv, &ptr, &len) < 0) {
        JS_FreeValue(ctx, vv);
        tar_pack_fail(ctx, p, tar_take_exc(ctx));
        return JS_UNDEFINED;
    }
    if ((uint64_t)len > p->entry_size - p->entry_written) {
        JS_FreeValue(ctx, vv);
        JS_ThrowRangeError(ctx,
            "TarPackStream: entry stream yielded more bytes than declared size (%llu)",
            (unsigned long long)p->entry_size);
        tar_pack_fail(ctx, p, tar_take_exc(ctx));
        return JS_UNDEFINED;
    }
    p->entry_written += (uint64_t)len;
    if (len == 0) {
        JS_FreeValue(ctx, vv);
        tar_pack_step(ctx, data, p);
        return JS_UNDEFINED;
    }
    {
        JSValue chunk = dyn_bytes_to_uint8(ctx, ptr, len);
        JS_FreeValue(ctx, vv);
        if (JS_IsException(chunk)) {
            tar_pack_fail(ctx, p, tar_take_exc(ctx));
            return JS_UNDEFINED;
        }
        if (tar_ctrl_call1(ctx, p->pending_ctrl, "enqueue", chunk) < 0) {
            JS_FreeValue(ctx, chunk);
            tar_pack_fail(ctx, p, tar_take_exc(ctx));
            return JS_UNDEFINED;
        }
        JS_FreeValue(ctx, chunk);
    }
    tar_pack_settle(ctx, p, JS_UNDEFINED, 0);
    return JS_UNDEFINED;
}

static int tar_pack_opt_u64(JSContext* ctx, JSValueConst e, const char* key,
    uint64_t* out, uint64_t dflt, int* present)
{
    JSValue v = JS_GetPropertyStr(ctx, e, key);
    int64_t t = 0;

    *out = dflt;
    if (present)
        *present = 0;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v)) {
        JS_FreeValue(ctx, v);
        return 0;
    }
    if (dyn_arg_int(ctx, v, "TarPackStream", key, DYN_ARG_SAFE_MIN,
            DYN_ARG_SAFE_MAX, &t)
        < 0) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    JS_FreeValue(ctx, v);
    if (t < 0) {
        JS_ThrowRangeError(ctx, "TarPackStream: %s must not be negative", key);
        return -1;
    }
    *out = (uint64_t)t;
    if (present)
        *present = 1;
    return 0;
}

static JSValue tar_pack_next_rx(JSContext* ctx, JSValueConst data, int magic,
    int is_reject, JSValueConst arg)
{
    static const char* const ekeys[] = { "name", "type", "mode", "mtime", "size", "data" };
    tar_pack_t* p = (tar_pack_t*)JS_GetOpaque(data, tar_pack_class_id);
    JSValue dv, ev, nv, tv, datav;
    const char* name_s = NULL;
    size_t nlen = 0;
    uint64_t mode = 0, mtime = 0, decl_size = 0;
    int has_size = 0;
    int is_dir = 0;
    char tflag = 0;
    ab_t hdrs;
    JSValue hdr_chunk;

    (void)magic;
    if (!p || !p->busy || p->state != TP_NEXT)
        return JS_UNDEFINED;
    if (is_reject) {
        tar_pack_fail(ctx, p, JS_DupValue(ctx, arg));
        return JS_UNDEFINED;
    }
    if (!JS_IsObject(arg)) {
        JS_ThrowTypeError(ctx, "TarPackStream: iterator result must be an object");
        tar_pack_fail(ctx, p, tar_take_exc(ctx));
        return JS_UNDEFINED;
    }
    dv = JS_GetPropertyStr(ctx, arg, "done");
    if (JS_IsException(dv)) {
        tar_pack_fail(ctx, p, tar_take_exc(ctx));
        return JS_UNDEFINED;
    }
    if (JS_ToBool(ctx, dv)) {
        uint8_t trailer[TAR_BLOCK * 2];
        JSValue tr;
        JS_FreeValue(ctx, dv);
        memset(trailer, 0, sizeof(trailer));
        tr = dyn_bytes_to_uint8(ctx, trailer, sizeof(trailer));
        if (JS_IsException(tr)) {
            tar_pack_fail(ctx, p, tar_take_exc(ctx));
            return JS_UNDEFINED;
        }
        p->state = TP_DONE;
        if (tar_ctrl_call1(ctx, p->pending_ctrl, "enqueue", tr) < 0) {
            JS_FreeValue(ctx, tr);
            tar_pack_fail(ctx, p, tar_take_exc(ctx));
            return JS_UNDEFINED;
        }
        JS_FreeValue(ctx, tr);
        if (tar_ctrl_close(ctx, p->pending_ctrl) < 0) {
            tar_pack_fail(ctx, p, tar_take_exc(ctx));
            return JS_UNDEFINED;
        }
        tar_pack_settle(ctx, p, JS_UNDEFINED, 0);
        return JS_UNDEFINED;
    }
    JS_FreeValue(ctx, dv);
    ev = JS_GetPropertyStr(ctx, arg, "value");
    if (JS_IsException(ev)) {
        tar_pack_fail(ctx, p, tar_take_exc(ctx));
        return JS_UNDEFINED;
    }
    if (!JS_IsObject(ev) || JS_IsFunction(ctx, ev)) {
        JS_FreeValue(ctx, ev);
        JS_ThrowTypeError(ctx, "TarPackStream: every entry must be an object");
        tar_pack_fail(ctx, p, tar_take_exc(ctx));
        return JS_UNDEFINED;
    }
    if (dyn_opts_strict(ctx, ev, ekeys, 6) < 0) {
        JS_FreeValue(ctx, ev);
        tar_pack_fail(ctx, p, tar_take_exc(ctx));
        return JS_UNDEFINED;
    }
    tv = JS_GetPropertyStr(ctx, ev, "type");
    if (JS_IsException(tv)) {
        JS_FreeValue(ctx, ev);
        tar_pack_fail(ctx, p, tar_take_exc(ctx));
        return JS_UNDEFINED;
    }
    if (JS_IsNull(tv)) {
        JS_FreeValue(ctx, tv);
        JS_FreeValue(ctx, ev);
        JS_ThrowTypeError(ctx, "TarPackStream: type must be a string");
        tar_pack_fail(ctx, p, tar_take_exc(ctx));
        return JS_UNDEFINED;
    }
    if (!JS_IsUndefined(tv)) {
        const char* ts = dyn_nat_cstring_nonul(ctx, tv, "type");
        JS_FreeValue(ctx, tv);
        if (!ts) {
            JS_FreeValue(ctx, ev);
            tar_pack_fail(ctx, p, tar_take_exc(ctx));
            return JS_UNDEFINED;
        }
        if (!strcmp(ts, "file"))
            tflag = '0';
        else if (!strcmp(ts, "directory"))
            tflag = '5';
        else {
            JS_ThrowRangeError(ctx,
                "TarPackStream: entry type must be \"file\" or \"directory\", not \"%.40s\"",
                ts);
            JS_FreeCString(ctx, ts);
            JS_FreeValue(ctx, ev);
            tar_pack_fail(ctx, p, tar_take_exc(ctx));
            return JS_UNDEFINED;
        }
        JS_FreeCString(ctx, ts);
    } else {
        JS_FreeValue(ctx, tv);
    }
    nv = JS_GetPropertyStr(ctx, ev, "name");
    if (JS_IsException(nv)) {
        JS_FreeValue(ctx, ev);
        tar_pack_fail(ctx, p, tar_take_exc(ctx));
        return JS_UNDEFINED;
    }
    if (!JS_IsString(nv)) {
        JS_FreeValue(ctx, nv);
        JS_FreeValue(ctx, ev);
        JS_ThrowTypeError(ctx, "TarPackStream: entry name must be a string");
        tar_pack_fail(ctx, p, tar_take_exc(ctx));
        return JS_UNDEFINED;
    }
    name_s = JS_ToCStringLen(ctx, &nlen, nv);
    JS_FreeValue(ctx, nv);
    if (!name_s) {
        JS_FreeValue(ctx, ev);
        tar_pack_fail(ctx, p, tar_take_exc(ctx));
        return JS_UNDEFINED;
    }
    if (!arck_ar_name_safe(name_s, nlen)) {
        JS_ThrowRangeError(ctx, "TarPackStream: %.60s is not a safe archive name", name_s);
        JS_FreeCString(ctx, name_s);
        JS_FreeValue(ctx, ev);
        tar_pack_fail(ctx, p, tar_take_exc(ctx));
        return JS_UNDEFINED;
    }
    datav = JS_GetPropertyStr(ctx, ev, "data");
    if (JS_IsException(datav)) {
        JS_FreeCString(ctx, name_s);
        JS_FreeValue(ctx, ev);
        tar_pack_fail(ctx, p, tar_take_exc(ctx));
        return JS_UNDEFINED;
    }
    is_dir = (tflag == '5') || (tflag == 0 && JS_IsUndefined(datav));
    if (tar_pack_opt_u64(ctx, ev, "mode", &mode, is_dir ? 0755 : 0644, NULL) < 0
        || tar_pack_opt_u64(ctx, ev, "mtime", &mtime, 0, NULL) < 0
        || tar_pack_opt_u64(ctx, ev, "size", &decl_size, 0, &has_size) < 0) {
        JS_FreeValue(ctx, datav);
        JS_FreeCString(ctx, name_s);
        JS_FreeValue(ctx, ev);
        tar_pack_fail(ctx, p, tar_take_exc(ctx));
        return JS_UNDEFINED;
    }
    JS_FreeValue(ctx, ev);
    if (is_dir) {
        if (!JS_IsUndefined(datav)) {
            JS_FreeValue(ctx, datav);
            JS_FreeCString(ctx, name_s);
            JS_ThrowRangeError(ctx, "TarPackStream: directory entry must not have data");
            tar_pack_fail(ctx, p, tar_take_exc(ctx));
            return JS_UNDEFINED;
        }
        if (has_size && decl_size != 0) {
            JS_FreeValue(ctx, datav);
            JS_FreeCString(ctx, name_s);
            JS_ThrowRangeError(ctx, "TarPackStream: directory entry size must be 0");
            tar_pack_fail(ctx, p, tar_take_exc(ctx));
            return JS_UNDEFINED;
        }
        p->entry_size = 0;
        p->entry_written = 0;
        p->pad_rem = 0;
        p->state = TP_NEXT;
    } else if (js_streams_kind(datav) == 1) {
        JSValue rdr;
        if (!has_size) {
            JS_FreeValue(ctx, datav);
            JS_FreeCString(ctx, name_s);
            JS_ThrowTypeError(ctx,
                "TarPackStream: size is required when data is a ReadableStream");
            tar_pack_fail(ctx, p, tar_take_exc(ctx));
            return JS_UNDEFINED;
        }
        rdr = js_streams_reader_open(ctx, datav);
        if (JS_IsException(rdr)) {
            JS_FreeValue(ctx, datav);
            JS_FreeCString(ctx, name_s);
            tar_pack_fail(ctx, p, tar_take_exc(ctx));
            return JS_UNDEFINED;
        }
        p->entry_reader = rdr;
        p->entry_size = decl_size;
        p->entry_written = 0;
        p->pad_rem = (size_t)((TAR_BLOCK - (decl_size % TAR_BLOCK)) % TAR_BLOCK);
        p->state = TP_STREAM;
    } else if (JS_IsUndefined(datav)) {
        if (has_size && decl_size != 0) {
            JS_FreeValue(ctx, datav);
            JS_FreeCString(ctx, name_s);
            JS_ThrowRangeError(ctx,
                "TarPackStream: declared size does not match empty data");
            tar_pack_fail(ctx, p, tar_take_exc(ctx));
            return JS_UNDEFINED;
        }
        p->entry_size = 0;
        p->entry_written = 0;
        p->pad_rem = 0;
        p->state = TP_NEXT;
    } else {
        uint8_t* buf = NULL;
        size_t blen = 0;
        if (dyn_read_input(ctx, datav, DYN_ARG_BYTESINPUT, &buf, &blen) < 0) {
            JS_FreeValue(ctx, datav);
            JS_FreeCString(ctx, name_s);
            tar_pack_fail(ctx, p, tar_take_exc(ctx));
            return JS_UNDEFINED;
        }
        if (has_size && decl_size != (uint64_t)blen) {
            free(buf);
            JS_FreeValue(ctx, datav);
            JS_FreeCString(ctx, name_s);
            JS_ThrowRangeError(ctx,
                "TarPackStream: declared size (%llu) does not match data length (%zu)",
                (unsigned long long)decl_size, blen);
            tar_pack_fail(ctx, p, tar_take_exc(ctx));
            return JS_UNDEFINED;
        }
        p->entry_size = (uint64_t)blen;
        p->entry_written = 0;
        p->pad_rem = (size_t)((TAR_BLOCK - ((uint64_t)blen % TAR_BLOCK)) % TAR_BLOCK);
        if (blen > 0) {
            p->mem_buf = buf;
            p->mem_len = blen;
            p->mem_off = 0;
            p->state = TP_MEM;
        } else {
            free(buf);
            p->state = TP_NEXT;
        }
    }
    JS_FreeValue(ctx, datav);
    arck_ab_init(&hdrs);
    if (tar_pack_build_headers(ctx, &hdrs, name_s, nlen, p->entry_size, mtime,
            mode, is_dir ? '5' : '0')
        < 0) {
        arck_ab_free(&hdrs);
        JS_FreeCString(ctx, name_s);
        tar_pack_fail(ctx, p, tar_take_exc(ctx));
        return JS_UNDEFINED;
    }
    JS_FreeCString(ctx, name_s);
    hdr_chunk = dyn_bytes_to_uint8(ctx, hdrs.p, hdrs.n);
    arck_ab_free(&hdrs);
    if (JS_IsException(hdr_chunk)) {
        tar_pack_fail(ctx, p, tar_take_exc(ctx));
        return JS_UNDEFINED;
    }
    if (tar_ctrl_call1(ctx, p->pending_ctrl, "enqueue", hdr_chunk) < 0) {
        JS_FreeValue(ctx, hdr_chunk);
        tar_pack_fail(ctx, p, tar_take_exc(ctx));
        return JS_UNDEFINED;
    }
    JS_FreeValue(ctx, hdr_chunk);
    tar_pack_settle(ctx, p, JS_UNDEFINED, 0);
    return JS_UNDEFINED;
}

static JSValue tar_pack_source(JSContext* ctx, JSValueConst this_val, int argc,
    JSValueConst* argv, int magic, JSValue* func_data)
{
    tar_pack_t* p = (tar_pack_t*)JS_GetOpaque(func_data[0], tar_pack_class_id);
    JSValue pr;

    (void)this_val;
    if (!p)
        return JS_UNDEFINED;
    if (magic == 1) {
        p->state = TP_DONE;
        tar_pack_close_entry_reader(ctx, p, 1);
        tar_pack_close_iter(ctx, p);
        free(p->mem_buf);
        p->mem_buf = NULL;
        p->mem_len = 0;
        p->mem_off = 0;
        tar_pack_settle(ctx, p, JS_UNDEFINED, 0);
        return JS_UNDEFINED;
    }
    if (argc < 1 || p->state == TP_DONE)
        return JS_UNDEFINED;
    if (p->busy)
        return JS_ThrowTypeError(ctx, "TarPackStream: concurrent pull");
    pr = JS_NewPromisePending(ctx);
    if (JS_IsException(pr))
        return pr;
    p->busy = 1;
    p->pending_promise = JS_DupValue(ctx, pr);
    p->pending_ctrl = JS_DupValue(ctx, argv[0]);
    tar_pack_step(ctx, func_data[0], p);
    return pr;
}

static JSValue tar_get_iterable(JSContext* ctx, JSValueConst src,
    JSValue* pnext_fn)
{
    JSValue g, sym, async_sym = JS_UNDEFINED, sync_sym = JS_UNDEFINED;
    JSAtom a_atom = JS_ATOM_NULL, s_atom = JS_ATOM_NULL;
    JSValue method = JS_UNDEFINED, iter = JS_EXCEPTION, next_fn = JS_UNDEFINED;

    if (!JS_IsObject(src)) {
        JS_ThrowTypeError(ctx,
            "TarPackStream(entries): entries must be iterable or async iterable");
        return JS_EXCEPTION;
    }
    g = JS_GetGlobalObject(ctx);
    sym = JS_GetPropertyStr(ctx, g, "Symbol");
    JS_FreeValue(ctx, g);
    if (JS_IsException(sym))
        return JS_EXCEPTION;
    async_sym = JS_GetPropertyStr(ctx, sym, "asyncIterator");
    sync_sym = JS_GetPropertyStr(ctx, sym, "iterator");
    JS_FreeValue(ctx, sym);
    if (JS_IsException(async_sym) || JS_IsException(sync_sym))
        goto fail;
    a_atom = JS_ValueToAtom(ctx, async_sym);
    s_atom = JS_ValueToAtom(ctx, sync_sym);
    if (a_atom == JS_ATOM_NULL || s_atom == JS_ATOM_NULL)
        goto fail;
    method = JS_GetProperty(ctx, src, a_atom);
    if (JS_IsException(method))
        goto fail;
    if (JS_IsUndefined(method) || JS_IsNull(method)) {
        JS_FreeValue(ctx, method);
        method = JS_GetProperty(ctx, src, s_atom);
        if (JS_IsException(method))
            goto fail;
    }
    if (!JS_IsFunction(ctx, method)) {
        JS_ThrowTypeError(ctx,
            "TarPackStream(entries): entries must be iterable or async iterable");
        goto fail;
    }
    iter = JS_Call(ctx, method, src, 0, NULL);
    if (JS_IsException(iter))
        goto fail;
    if (!JS_IsObject(iter)) {
        JS_ThrowTypeError(ctx, "TarPackStream: iterator must be an object");
        goto fail;
    }
    next_fn = JS_GetPropertyStr(ctx, iter, "next");
    if (JS_IsException(next_fn))
        goto fail;
    if (!JS_IsFunction(ctx, next_fn)) {
        JS_ThrowTypeError(ctx, "TarPackStream: iterator.next is not a function");
        goto fail;
    }
    *pnext_fn = next_fn;
    JS_FreeValue(ctx, method);
    JS_FreeAtom(ctx, a_atom);
    JS_FreeAtom(ctx, s_atom);
    JS_FreeValue(ctx, async_sym);
    JS_FreeValue(ctx, sync_sym);
    return iter;
fail:
    JS_FreeValue(ctx, next_fn);
    JS_FreeValue(ctx, iter);
    JS_FreeValue(ctx, method);
    if (a_atom != JS_ATOM_NULL)
        JS_FreeAtom(ctx, a_atom);
    if (s_atom != JS_ATOM_NULL)
        JS_FreeAtom(ctx, s_atom);
    JS_FreeValue(ctx, async_sym);
    JS_FreeValue(ctx, sync_sym);
    return JS_EXCEPTION;
}

JSValue dyn_tar_pack_stream(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue iter, next_fn = JS_UNDEFINED, state_obj;
    JSValue g, ctor, src = JS_UNDEFINED, strat = JS_UNDEFINED, rs = JS_EXCEPTION;
    tar_pack_t* p;

    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx,
            "TarPackStream(entries): entries must be iterable or async iterable");
    iter = tar_get_iterable(ctx, argv[0], &next_fn);
    if (JS_IsException(iter))
        return JS_EXCEPTION;
    p = (tar_pack_t*)calloc(1, sizeof(*p));
    if (!p) {
        JS_FreeValue(ctx, iter);
        JS_FreeValue(ctx, next_fn);
        return JS_ThrowOutOfMemory(ctx);
    }
    p->iter = iter;
    p->next_fn = next_fn;
    p->entry_reader = JS_UNDEFINED;
    p->pending_promise = JS_UNDEFINED;
    p->pending_ctrl = JS_UNDEFINED;
    p->state = TP_NEXT;
    state_obj = JS_NewObjectProtoClass(ctx, JS_NULL, tar_pack_class_id);
    if (JS_IsException(state_obj)) {
        JS_FreeValue(ctx, p->iter);
        JS_FreeValue(ctx, p->next_fn);
        free(p);
        return state_obj;
    }
    JS_SetOpaque(state_obj, p);
    g = JS_GetGlobalObject(ctx);
    ctor = JS_GetPropertyStr(ctx, g, "ReadableStream");
    JS_FreeValue(ctx, g);
    if (JS_IsException(ctor))
        goto out;
    if (!JS_IsConstructor(ctx, ctor)) {
        JS_ThrowTypeError(ctx, "TarPackStream: ReadableStream is not available");
        goto out;
    }
    src = JS_NewObject(ctx);
    strat = JS_NewObject(ctx);
    if (JS_IsException(src) || JS_IsException(strat)
        || JS_SetPropertyStr(ctx, strat, "highWaterMark", JS_NewInt32(ctx, 0)) < 0)
        goto out;
    {
        JSValue pull_fn = JS_NewCFunctionData(ctx, tar_pack_source, 1, 0, 1, &state_obj);
        JSValue cancel_fn;
        if (JS_IsException(pull_fn) || JS_SetPropertyStr(ctx, src, "pull", pull_fn) < 0)
            goto out;
        cancel_fn = JS_NewCFunctionData(ctx, tar_pack_source, 1, 1, 1, &state_obj);
        if (JS_IsException(cancel_fn) || JS_SetPropertyStr(ctx, src, "cancel", cancel_fn) < 0)
            goto out;
    }
    {
        JSValueConst a[2] = { src, strat };
        rs = JS_CallConstructor(ctx, ctor, 2, a);
    }
out:
    JS_FreeValue(ctx, ctor);
    JS_FreeValue(ctx, src);
    JS_FreeValue(ctx, strat);
    JS_FreeValue(ctx, state_obj);
    return rs;
}

int dyn_tar_stream_init(JSContext* ctx)
{
    JSValue proto;

    if (dyn_class_ensure(ctx, &tar_unpack_class_id, &tar_unpack_class) < 0)
        return -1;
    proto = JS_NewObject(ctx);
    if (JS_IsException(proto))
        return -1;
    if (JS_SetPropertyFunctionList(ctx, proto, tar_unpack_proto,
            (int)countof(tar_unpack_proto))
        < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    JS_SetClassProto(ctx, tar_unpack_class_id, proto);
    if (dyn_class_ensure(ctx, &tar_collect_class_id, &tar_collect_class) < 0)
        return -1;
    if (dyn_class_ensure(ctx, &tar_pack_class_id, &tar_pack_class) < 0)
        return -1;
    return 0;
}

#endif
