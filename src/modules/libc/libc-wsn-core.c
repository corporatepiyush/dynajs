#include "libc-wsn.h"
#include "../../core/dyn-errstr.h"
#include "dyna-libc.h"
#include "core/dyn-sat.h"

#if defined(CONFIG_NATIVE_MODULES)

static const char* stream_errno_code(int e)
{
    switch (e) {
    case ENOENT:
        return "ENOENT";
    case EACCES:
        return "EACCES";
    case EEXIST:
        return "EEXIST";
    case ENOTDIR:
        return "ENOTDIR";
    case EISDIR:
        return "EISDIR";
    case EPERM:
        return "EPERM";
    case ELOOP:
        return "ELOOP";
    case ENAMETOOLONG:
        return "ENAMETOOLONG";
    case ENOSPC:
        return "ENOSPC";
    case EROFS:
        return "EROFS";
    case EMFILE:
        return "EMFILE";
    case ENFILE:
        return "ENFILE";
    case ENOMEM:
        return "ENOMEM";
    case EIO:
        return "EIO";
    case EBADF:
        return "EBADF";
    case EINVAL:
        return "EINVAL";
    case ENXIO:
        return "ENXIO";
    default:
        return NULL;
    }
}

JSValue stream_errno_throw(JSContext* ctx, int e, const char* op,
    const char* path)
{
    JSValue err;
    char msg[512];

    if (path)
        snprintf(msg, sizeof(msg), "%s(\"%s\"): %s", op, path,
            dyn_errstr(e));
    else
        snprintf(msg, sizeof(msg), "%s: %s", op, dyn_errstr(e));
    err = JS_NewError(ctx);
    if (JS_IsException(err))
        return JS_EXCEPTION;
    JS_DefinePropertyValueStr(ctx, err, "message", JS_NewString(ctx, msg),
        JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_DefinePropertyValueStr(ctx, err, "errno", JS_NewInt32(ctx, e),
        JS_PROP_C_W_E);
    {
        const char* code = stream_errno_code(e);
        if (code)
            JS_DefinePropertyValueStr(ctx, err, "code",
                JS_NewString(ctx, code), JS_PROP_C_W_E);
    }
    return JS_Throw(ctx, err);
}

JSValue stream_promise_resolved(JSContext* ctx, JSValue val)
{
    JSValue funcs[2], promise, r;

    if (JS_IsException(val))
        return stream_promise_rejected(ctx, JS_EXCEPTION);
    promise = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(promise)) {
        JS_FreeValue(ctx, val);
        return promise;
    }
    r = JS_Call(ctx, funcs[0], JS_UNDEFINED, 1, (JSValueConst*)&val);
    JS_FreeValue(ctx, val);
    JS_FreeValue(ctx, funcs[0]);
    JS_FreeValue(ctx, funcs[1]);
    if (JS_IsException(r)) {
        JS_FreeValue(ctx, promise);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, r);
    return promise;
}

void stream_drop_exc(JSContext* ctx)
{
    if (!JS_HasUncatchableException(ctx))
        JS_FreeValue(ctx, JS_GetException(ctx));
}

JSValue stream_take_exc(JSContext* ctx)
{
    if (JS_HasUncatchableException(ctx))
        return JS_EXCEPTION;
    return JS_GetException(ctx);
}

JSValue stream_ret(JSContext* ctx, JSValue v)
{
    if (!JS_HasUncatchableException(ctx))
        return v;
    JS_FreeValue(ctx, v);
    return JS_EXCEPTION;
}

JSValue stream_promise_rejected(JSContext* ctx, JSValue exc)
{
    JSValue funcs[2], promise, r;

    if (JS_IsException(exc)) {
        exc = stream_take_exc(ctx);
        if (JS_IsException(exc))
            return exc;
    }
    promise = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(promise)) {
        JS_FreeValue(ctx, exc);
        return promise;
    }
    r = JS_Call(ctx, funcs[1], JS_UNDEFINED, 1, (JSValueConst*)&exc);
    JS_FreeValue(ctx, exc);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, funcs[0]);
    JS_FreeValue(ctx, funcs[1]);
    return promise;
}

static uint8_t stream_view_empty;

uint8_t* stream_view_bytes(JSContext* ctx, JSValueConst v,
    size_t* plen, int require_bpe1)
{
    size_t n = 0;
    uint8_t* p;

    *plen = 0;
    if (JS_GetBufferKind(v) == JS_BUFFER_KIND_BUFFER) {
        if (JS_IsSharedArrayBuffer(v)) {
            JS_ThrowTypeError(ctx, "byte view must not be backed by a SharedArrayBuffer");
            return NULL;
        }
        p = JS_GetArrayBuffer(ctx, &n, v);
        if (p)
            *plen = n;
        else if (!JS_HasException(ctx))
            p = (uint8_t*)&stream_view_empty;
        return p;
    }
    {
        size_t off, len, bpe, ab_size;
        JSValue ab = JS_GetArrayBufferView(ctx, v, &off, &len, &bpe);
        uint8_t* base;

        if (JS_IsException(ab))
            return NULL;
        if (require_bpe1 && bpe != 1) {
            JS_FreeValue(ctx, ab);
            JS_ThrowTypeError(ctx,
                "byte view must be byte-wide (Uint8Array/Int8Array/"
                "Uint8ClampedArray/DataView/ArrayBuffer)");
            return NULL;
        }
        if (JS_IsSharedArrayBuffer(ab)) {
            JS_FreeValue(ctx, ab);
            JS_ThrowTypeError(ctx, "byte view must not be backed by a SharedArrayBuffer");
            return NULL;
        }
        base = JS_GetArrayBuffer(ctx, &ab_size, ab);
        JS_FreeValue(ctx, ab);
        if (!base)
            return NULL;
        if (off > ab_size || len > ab_size - off) {
            JS_ThrowRangeError(ctx, "typed array out of bounds");
            return NULL;
        }
        *plen = len;
        return base + off;
    }
}

JSClassID dyn_cps_anchor_class_id;

static const JSClassDef dyn_cps_anchor_class = {
    "CpsSettleAnchor",
    .finalizer = dyn_cps_anchor_finalizer,
};

void stream_park_fail(JSContext* ctx, JSRuntime* rt,
    JSValue* resolve, JSValue* reject,
    const char* what)
{
    if (JS_IsUndefined(*resolve) && JS_IsUndefined(*reject))
        return;
    if (ctx) {
        JSValue exc = JS_NewError(ctx);
        JSValue r;
        if (!JS_IsException(exc)) {
            JS_DefinePropertyValueStr(ctx, exc, "message",
                JS_NewString(ctx, what), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        } else {
            exc = stream_take_exc(ctx);
        }
        r = JS_IsException(exc) ? JS_UNDEFINED : JS_Call(ctx, *reject, JS_UNDEFINED, 1, (JSValueConst*)&exc);
        if (JS_IsException(r))
            stream_drop_exc(ctx);
        JS_FreeValue(ctx, r);
        JS_FreeValue(ctx, exc);
        JS_FreeValue(ctx, *resolve);
        JS_FreeValue(ctx, *reject);
    } else {
        JS_FreeValueRT(rt, *resolve);
        JS_FreeValueRT(rt, *reject);
    }
    *resolve = JS_UNDEFINED;
    *reject = JS_UNDEFINED;
}

void stream_op_sweep_tail(JSContext* ctx, JSRuntime* rt,
    dyn_cps_t* cp, JSValue* first, int n)
{
    int i;
    dyn_cps_arm_kill(ctx, rt, cp);
    cp->dead = 1;
    for (i = 0; i < n; i++) {
        if (ctx)
            JS_FreeValue(ctx, first[i]);
        else
            JS_FreeValueRT(rt, first[i]);
        first[i] = JS_UNDEFINED;
    }
    JS_ShutdownDeferFree(rt, cp);
}

JSClassID stream_source_class_id;

static const JSClassDef stream_source_class = {
    "ByteSource",
    .finalizer = dyn_res_finalizer,
};

static const JSCFunctionListEntry stream_source_proto[] = {
    JS_CFUNC_DEF("read", 1, stream_source_read),
};

JSClassID stream_sink_class_id;

static const JSClassDef stream_sink_class = {
    "ByteSink",
    .finalizer = dyn_res_finalizer,
};

static const JSCFunctionListEntry stream_sink_proto[] = {
    JS_CFUNC_DEF("write", 1, stream_sink_write),
    JS_CFUNC_DEF("flush", 0, stream_sink_flush),
};

JSClassID lines_iter_class_id;

static const JSClassDef lines_iter_class = {
    "LineIterator",
    .finalizer = lines_iter_finalizer,
    .gc_mark = lines_iter_mark,
};

static const JSCFunctionListEntry lines_iter_proto[] = {
    JS_CFUNC_DEF("next", 0, lines_iter_next),
    JS_CFUNC_DEF("return", 0, lines_iter_return),
    JS_CFUNC_DEF("[Symbol.asyncIterator]", 0, lines_iter_async_iterator),
};

int cbuf_reserve(cbuf_t* b, size_t extra)
{
    if (b->len + extra > b->cap) {
        size_t ncap = dyn_sat_grow(b->cap, b->len + extra, 4096);
        uint8_t* nb;
        nb = (uint8_t*)realloc(b->buf, ncap);
        if (!nb)
            return -1;
        b->buf = nb;
        b->cap = ncap;
    }
    return 0;
}

JSValue stream_bytes_view(JSContext* ctx, const uint8_t* data,
    size_t len)
{
    JSValue lenv = JS_NewInt64(ctx, (int64_t)len);
    JSValue arr = JS_NewTypedArray(ctx, 1, &lenv, JS_TYPED_ARRAY_UINT8);
    JS_FreeValue(ctx, lenv);
    if (JS_IsException(arr))
        return arr;
    if (len) {
        size_t boff = 0, blen = 0, bpe = 0;
        JSValue ab = JS_GetTypedArrayBuffer(ctx, arr, &boff, &blen, &bpe);
        uint8_t* base = JS_IsException(ab) ? NULL
                                           : JS_GetArrayBuffer(ctx, &blen, ab);
        JS_FreeValue(ctx, ab);
        if (!base) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        memcpy(base + boff, data, len);
    }
    return arr;
}

int stream_register_classes(JSContext* ctx)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSValue proto;

    JS_NewClassID(&dyn_cps_anchor_class_id);
    if (!JS_IsRegisteredClass(rt, dyn_cps_anchor_class_id) && JS_NewClass(rt, dyn_cps_anchor_class_id, &dyn_cps_anchor_class) < 0) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }

    JS_NewClassID(&stream_source_class_id);
    if (!JS_IsRegisteredClass(rt, stream_source_class_id) && JS_NewClass(rt, stream_source_class_id, &stream_source_class) < 0) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    proto = JS_NewObject(ctx);
    if (JS_IsException(proto))
        return -1;
    if (JS_SetPropertyFunctionList(ctx, proto, stream_source_proto, (int)countof(stream_source_proto)) < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    dyn_res_class_common(ctx, stream_source_class_id, proto);
    JS_SetClassProto(ctx, stream_source_class_id, proto);

    JS_NewClassID(&stream_sink_class_id);
    if (!JS_IsRegisteredClass(rt, stream_sink_class_id) && JS_NewClass(rt, stream_sink_class_id, &stream_sink_class) < 0) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    proto = JS_NewObject(ctx);
    if (JS_IsException(proto))
        return -1;
    if (JS_SetPropertyFunctionList(ctx, proto, stream_sink_proto, (int)countof(stream_sink_proto)) < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    dyn_res_class_common(ctx, stream_sink_class_id, proto);
    JS_SetClassProto(ctx, stream_sink_class_id, proto);
    dyn_sink_direct_cid = stream_sink_class_id;
    dyn_sink_direct = stream_sink_direct;

    JS_NewClassID(&lines_iter_class_id);
    if (!JS_IsRegisteredClass(rt, lines_iter_class_id) && JS_NewClass(rt, lines_iter_class_id, &lines_iter_class) < 0) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    proto = JS_NewObject(ctx);
    if (JS_IsException(proto))
        return -1;
    if (JS_SetPropertyFunctionList(ctx, proto, lines_iter_proto, (int)countof(lines_iter_proto)) < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    JS_SetClassProto(ctx, lines_iter_class_id, proto);
    return 0;
}

JSValue js_streams_file(JSContext* ctx, const char* path, int writable, JSValueConst opts)
{
    stream_source_t* s = NULL;
    stream_sink_t* w = NULL;
    JSValue ns, obj, r, v;
    char* copy;

    ns = js_streams_ns(ctx);
    if (JS_IsException(ns))
        return ns;
    JS_FreeValue(ctx, ns);
    if (writable) {
        int append = 0;
        unsigned cap = STREAM_SINK_DEFAULT_BUF;
        if (!JS_IsUndefined(opts) && !JS_IsNull(opts)) {
            if (!JS_IsObject(opts))
                return JS_ThrowTypeError(ctx, "File.writable: options must be an object");
            if (dyn_opt_bool(ctx, opts, "append", "File.writable", &append) < 0)
                return JS_EXCEPTION;
            v = JS_GetPropertyStr(ctx, opts, "bufferSize");
            if (JS_IsException(v))
                return v;
            if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
                int64_t bs = 0;
                if (JS_ToInt64(ctx, &bs, v)) {
                    JS_FreeValue(ctx, v);
                    return JS_EXCEPTION;
                }
                cap = stream_sink_clamp_bufsize(bs);
            }
            JS_FreeValue(ctx, v);
        }
        w = (stream_sink_t*)calloc(1, sizeof(*w));
        copy = w ? strdup(path) : NULL;
        if (!copy) {
            free(w);
            return JS_ThrowOutOfMemory(ctx);
        }
        w->fd = -1;
        w->cap = cap;
        w->append = append;
        w->path = copy;
        obj = dyn_res_wrap(ctx, JS_UNDEFINED, stream_sink_class_id, w, stream_sink_dispose);
    } else {
        s = (stream_source_t*)calloc(1, sizeof(*s));
        copy = s ? strdup(path) : NULL;
        if (!copy) {
            free(s);
            return JS_ThrowOutOfMemory(ctx);
        }
        s->fd = -1;
        s->path = copy;
        obj = dyn_res_wrap(ctx, JS_UNDEFINED, stream_source_class_id, s, stream_source_dispose);
    }
    if (JS_IsException(obj))
        return obj;
    r = js_streams_call(ctx, writable ? "toWritableStream" : "toReadableStream", 1, (JSValueConst*)&obj);
    JS_FreeValue(ctx, obj);
    return r;
}

JSValue js_streams_lines(JSContext* ctx, int argc, JSValueConst* argv, int ndjson)
{
    return stream_lines_common(ctx, argc, argv, ndjson ? LINE_MODE_NDJSON : 0);
}

#endif
