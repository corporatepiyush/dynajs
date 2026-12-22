#include "vserialize-internal.h"
#include "vserialize-bson.h"
#include "dyna-libc.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_VSERIALIZE)

#define VS_TA_KINDS 12

static void vb_init(vb_t* b)
{
    b->p = NULL;
    b->n = b->cap = 0;
    b->oom = 0;
}

static void vb_free(vb_t* b)
{
    free(b->p);
    b->p = NULL;
    b->n = b->cap = 0;
}

static int vs_bytes_arg(JSContext* ctx, JSValueConst v, const char* fn, const uint8_t** pp, size_t* pn)
{
    const char* owned;

    return dyn_arg_bytes(ctx, v, DYN_ARG_BYTEVIEW, fn, "bytes", pp, pn, &owned);
}

static const char* const vs_opt_keys[] = { "bigint" };

static int vs_bigint_opt(JSContext* ctx, int argc, JSValueConst* argv, const char* fn, int* out)
{
    *out = 0;
    if (dyn_opts_bag(ctx, argc, argv, 1, vs_opt_keys, countof(vs_opt_keys), fn) < 0)
        return -1;
    return argc > 1 ? dyn_opt_bool(ctx, argv[1], "bigint", fn, out) : 0;
}

static JSValue vs_encode(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    venc_t e;

    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "encode(value): a value is required");
    memset(&e, 0, sizeof e);
    e.ctx = ctx;
    e.fmt = (magic & 1) ? FMT_CBOR : FMT_MSGPACK;
    e.sorted = (magic & 2) != 0;
    if (vs_bigint_opt(ctx, argc, argv, magic == 0 ? "MsgPackEncode" : magic == 1 ? "CBOREncode" : "CBORCanonical", &e.bigint) < 0)
        return JS_EXCEPTION;
    vb_init(&e.b);
    if (venc_value(&e, argv[0]) < 0 || e.b.oom) {
        if (e.b.oom)
            JS_ThrowOutOfMemory(ctx);
        vb_free(&e.b);
        free(e.seen);
        return JS_EXCEPTION;
    }
    free(e.seen);
    return vs_u8_take(ctx, e.b.p, e.b.n);
}

static JSValue vs_decode(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    vdec_t d;
    JSValue out;

    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "decode(bytes): bytes are required");
    memset(&d, 0, sizeof d);
    d.ctx = ctx;
    d.fmt = magic ? FMT_CBOR : FMT_MSGPACK;
    if (vs_bigint_opt(ctx, argc, argv, magic ? "CBORDecode" : "MsgPackDecode", &d.bigint) < 0)
        return JS_EXCEPTION;
    if (vs_bytes_arg(ctx, argv[0], magic ? "CBORDecode" : "MsgPackDecode", &d.p, &d.n) < 0)
        return JS_EXCEPTION;
    out = vdec_value(&d);
    if (!JS_IsException(out) && d.i != d.n) {
        JS_FreeValue(ctx, out);
        out = JS_ThrowSyntaxError(ctx, "decode: %u trailing bytes after the "
                                       "value",
            (unsigned)(d.n - d.i));
    }
    {
        int t;
        for (t = 0; t < VDEC_TPL_DEPTH; t++)
            JS_FreeShapeCache(JS_GetRuntime(ctx), &d.tpl[t]);
    }
    return out;
}

static JSValue vs_value_hash(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    venc_t e;
    char hex[17];
    uint64_t h;
    int k;

    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "ValueHash(value): a value is required");
    memset(&e, 0, sizeof e);
    e.ctx = ctx;
    e.fmt = FMT_CBOR;
    e.sorted = 1;
    if (vs_bigint_opt(ctx, argc, argv, "ValueHash", &e.bigint) < 0)
        return JS_EXCEPTION;
    vb_init(&e.b);
    if (venc_value(&e, argv[0]) < 0 || e.b.oom) {
        if (e.b.oom)
            JS_ThrowOutOfMemory(ctx);
        vb_free(&e.b);
        free(e.seen);
        return JS_EXCEPTION;
    }
    free(e.seen);
    h = dyn_xxh64(e.b.p, e.b.n, 0);
    vb_free(&e.b);
    for (k = 15; k >= 0; k--) {
        hex[k] = "0123456789abcdef"[h & 15];
        h >>= 4;
    }
    hex[16] = 0;
    return JS_NewString(ctx, hex);
}

static struct {
    int built;
    JSClassID ta[VS_TA_KINDS];
    JSClassID dv;
} vs_kinds;

static int vs_view_kinds_build(JSContext* ctx)
{
    int i;

    if (vs_kinds.built)
        return 0;
    for (i = 0; i < VS_TA_KINDS; i++) {
        JSValue zero = JS_NewInt32(ctx, 0), probe;
        vs_kinds.ta[i] = JS_INVALID_CLASS_ID;
        if (JS_IsException(zero))
            return -1;
        probe = JS_NewTypedArray(ctx, 1, (JSValueConst*)&zero,
            (JSTypedArrayEnum)i);
        JS_FreeValue(ctx, zero);
        if (JS_IsException(probe)) {
            JS_FreeValue(ctx, JS_GetException(ctx));
            continue;
        }
        vs_kinds.ta[i] = JS_GetClassID(probe);
        JS_FreeValue(ctx, probe);
    }
    {
        static const uint8_t zero = 0;
        JSValue ab = JS_NewArrayBufferCopy(ctx, &zero, 0);
        vs_kinds.dv = JS_INVALID_CLASS_ID;
        if (!JS_IsException(ab)) {
            JSValue probe = JS_NewDataView(ctx, ab, 0, 0);
            JS_FreeValue(ctx, ab);
            if (JS_IsException(probe)) {
                JS_FreeValue(ctx, JS_GetException(ctx));
            } else {
                vs_kinds.dv = JS_GetClassID(probe);
                JS_FreeValue(ctx, probe);
            }
        }
    }
    vs_kinds.built = 1;
    return 0;
}

JSValue vs_clone_bytes(vclone_t* c, JSValueConst v)
{
    JSContext* ctx = c->ctx;
    size_t off, len, bpe, ab;
    JSValue buf, copy, r;
    JSClassID cid;
    int i, kind = -1, is_dv = 0;

    if (JS_GetBufferKind(v) == JS_BUFFER_KIND_NONE)
        return JS_UNDEFINED;
    buf = JS_GetArrayBufferView(ctx, v, &off, &len, &bpe);
    if (JS_IsException(buf)) {
        uint8_t* base;
        if (JS_GetBufferKind(v) == JS_BUFFER_KIND_VIEW)
            return JS_EXCEPTION;
        JS_FreeValue(ctx, JS_GetException(ctx));
        base = JS_GetArrayBuffer(ctx, &ab, v);
        if (!base)
            return JS_EXCEPTION;
        return JS_NewArrayBufferCopy(ctx, base, ab);
    }
    {
        uint8_t* base = JS_GetArrayBuffer(ctx, &ab, buf);
        if (!base) {
            JS_FreeValue(ctx, buf);
            return JS_EXCEPTION;
        }
        if (off > ab || len > ab - off) {
            JS_FreeValue(ctx, buf);
            return JS_ThrowTypeError(ctx, "structuredClone: view out of bounds");
        }
        copy = JS_NewArrayBufferCopy(ctx, base + off, len);
    }
    JS_FreeValue(ctx, buf);
    if (JS_IsException(copy))
        return copy;

    if (vs_view_kinds_build(ctx) < 0) {
        JS_FreeValue(ctx, copy);
        return JS_EXCEPTION;
    }
    cid = JS_GetClassID(v);
    if (vs_kinds.dv != JS_INVALID_CLASS_ID && cid == vs_kinds.dv) {
        is_dv = 1;
    } else {
        for (i = 0; i < VS_TA_KINDS && kind < 0; i++)
            if (vs_kinds.ta[i] != JS_INVALID_CLASS_ID
                && cid == vs_kinds.ta[i])
                kind = i;
    }

    if (is_dv) {
        r = JS_NewDataView(ctx, copy, 0, len);
    } else {
        JSValueConst ta[3];
        ta[0] = copy;
        ta[1] = JS_UNDEFINED;
        ta[2] = JS_UNDEFINED;
        r = JS_NewTypedArray(ctx, 3, ta,
            kind >= 0 ? (JSTypedArrayEnum)kind
                      : JS_TYPED_ARRAY_UINT8);
    }
    JS_FreeValue(ctx, copy);
    return r;
}

static JSValue vs_transfer_list(JSContext* ctx, JSValueConst opts)
{
    JSValue t, g, a, from, r;
    if (JS_IsUndefined(opts) || JS_IsNull(opts))
        return JS_UNDEFINED;
    if (!JS_IsObject(opts))
        return JS_ThrowTypeError(ctx, "structuredClone: options must be an object");
    t = JS_GetPropertyStr(ctx, opts, "transfer");
    if (JS_IsException(t) || JS_IsUndefined(t))
        return t;
    if (!JS_IsObject(t)) {
        JS_FreeValue(ctx, t);
        return JS_ThrowTypeError(ctx, "structuredClone: options.transfer must be an iterable of objects");
    }
    g = JS_GetGlobalObject(ctx);
    a = JS_GetPropertyStr(ctx, g, "Array");
    JS_FreeValue(ctx, g);
    from = JS_IsException(a) ? JS_EXCEPTION : JS_GetPropertyStr(ctx, a, "from");
    r = JS_IsException(from) ? JS_EXCEPTION : JS_Call(ctx, from, a, 1, (JSValueConst*)&t);
    JS_FreeValue(ctx, from);
    JS_FreeValue(ctx, a);
    JS_FreeValue(ctx, t);
    return r;
}

static JSValue vs_xfer_fin(JSContext* ctx, JSValueConst pre, int ok)
{
    JSValue f = JS_GetPropertyUint32(ctx, pre, ok ? 3 : 2), r;
    if (JS_IsException(f))
        return f;
    r = JS_Call(ctx, f, JS_UNDEFINED, 0, NULL);
    JS_FreeValue(ctx, f);
    return r;
}

static JSValue vs_structured_clone(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    vclone_t c;
    JSValue out, list, streams = JS_UNDEFINED, pre = JS_UNDEFINED, src;
    int64_t n = 0, i, j, ns = 0;

    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "structuredClone(value): a value is required");
    list = vs_transfer_list(ctx, argc > 1 ? argv[1] : JS_UNDEFINED);
    if (JS_IsException(list))
        return list;
    JSValue* fvals = NULL;
    uint32_t flen = 0;
    if (!JS_IsUndefined(list)) {
        if (JS_GetFastArray(ctx, list, &fvals, &flen)) {
            n = (int64_t)flen;
        } else {
            JSValue lv = JS_GetPropertyStr(ctx, list, "length");
            int le = JS_IsException(lv) || JS_ToInt64(ctx, &n, lv) < 0;
            JS_FreeValue(ctx, lv);
            if (le)
                goto fail;
        }
    }
    for (i = 0; i < n; i++) {
        JSValue owned = JS_UNDEFINED;
        JSValueConst x;
        int bad = 0;
        if (fvals) {
            x = fvals[i];
        } else {
            owned = JS_GetPropertyUint32(ctx, list, (uint32_t)i);
            if (JS_IsException(owned))
                goto fail;
            x = owned;
        }
        if (!JS_IsObject(x)) {
            JS_FreeValue(ctx, owned);
            JS_ThrowTypeError(ctx, "structuredClone: transfer[%d] is not an object", (int)i);
            goto fail;
        }
        if (JS_CheckInterrupt(ctx)) {
            JS_FreeValue(ctx, owned);
            goto fail;
        }
        for (j = 0; j < i && !bad; j++) {
            if (fvals) {
                bad = JS_VALUE_GET_PTR(fvals[j]) == JS_VALUE_GET_PTR(x);
            } else {
                JSValue y = JS_GetPropertyUint32(ctx, list, (uint32_t)j);
                if (JS_IsException(y)) {
                    JS_FreeValue(ctx, owned);
                    goto fail;
                }
                bad = JS_VALUE_GET_PTR(y) == JS_VALUE_GET_PTR(x);
                JS_FreeValue(ctx, y);
            }
        }
        if (bad) {
            JS_FreeValue(ctx, owned);
            js_throw_dom_exception(ctx, "DataCloneError", "structuredClone: transfer[%d] is listed twice", (int)i);
            goto fail;
        }
        if (JS_GetBufferKind(x) == JS_BUFFER_KIND_BUFFER) {
            bad = JS_IsSharedArrayBuffer(x) ? 1
                : JS_IsArrayBufferDetached(x) == 1 ? 2
                : JS_IsArrayBufferBorrowed(ctx, x) ? 3
                : JS_IsArrayBufferImmutable(ctx, x) ? 4
                : 0;
            JS_FreeValue(ctx, owned);
            if (bad) {
                if (bad == 1)
                    js_throw_dom_exception(ctx, "DataCloneError", "structuredClone: a SharedArrayBuffer cannot be transferred");
                else if (bad == 2)
                    js_throw_dom_exception(ctx, "DataCloneError", "structuredClone: transfer[%d] is a detached ArrayBuffer", (int)i);
                else if (bad == 3)
                    js_throw_dom_exception(ctx, "DataCloneError", "structuredClone: transfer[%d] is locked by an in-flight async operation", (int)i);
                else
                    js_throw_dom_exception(ctx, "DataCloneError", "structuredClone: transfer[%d] is an immutable ArrayBuffer", (int)i);
                goto fail;
            }
            continue;
        }
        if (!js_streams_kind(x)) {
            JS_FreeValue(ctx, owned);
            js_throw_dom_exception(ctx, "DataCloneError", "structuredClone: transfer[%d] is not transferable", (int)i);
            goto fail;
        }
        if (JS_IsUndefined(streams) && JS_IsException(streams = JS_NewArray(ctx))) {
            JS_FreeValue(ctx, owned);
            goto fail;
        }
        JS_SetPropertyInt64(ctx, streams, ns++, fvals ? JS_DupValue(ctx, x) : owned);
    }
    src = JS_DupValue(ctx, argv[0]);
    if (ns) {
        JSValue env;
        pre = js_streams_transfer_prepare(ctx, argv[0], streams);
        if (JS_IsException(pre)) {
            JS_FreeValue(ctx, src);
            goto fail;
        }
        env = JS_GetPropertyUint32(ctx, pre, 0);
        JS_FreeValue(ctx, src);
        src = env;
    }
    memset(&c, 0, sizeof c);
    c.ctx = ctx;
    c.src = c.src_inline;
    c.dst = c.dst_inline;
    c.cap = VCLONE_INLINE_CAP;
    if (vclone_cache_protos(&c) < 0)
        out = JS_EXCEPTION;
    else
        out = vclone(&c, src);
    JS_FreeValue(ctx, src);
    if (c.src != c.src_inline)
        free(c.src);
    if (c.dst != c.dst_inline)
        free(c.dst);
    free(c.idx);
    vclone_free_cache(&c);
    if (ns) {
        JSValue r = vs_xfer_fin(ctx, pre, !JS_IsException(out));
        if (JS_IsException(r) && !JS_IsException(out)) {
            JS_FreeValue(ctx, out);
            out = JS_EXCEPTION;
        }
        JS_FreeValue(ctx, r);
        if (!JS_IsException(out))
            out = js_streams_transfer_revive(ctx, out);
    }
    if (!JS_IsException(out)) {
        fvals = NULL;
        flen = 0;
        if (!JS_IsUndefined(list) && JS_GetFastArray(ctx, list, &fvals, &flen) && (int64_t)flen < n)
            fvals = NULL;
        for (i = 0; i < n; i++) {
            JSValue owned = JS_UNDEFINED;
            JSValueConst x;
            int bad = 0;
            if (fvals) {
                x = fvals[i];
            } else {
                owned = JS_GetPropertyUint32(ctx, list, (uint32_t)i);
                if (JS_IsException(owned)) {
                    JS_FreeValue(ctx, out);
                    out = JS_EXCEPTION;
                    break;
                }
                x = owned;
            }
            if (JS_GetBufferKind(x) == JS_BUFFER_KIND_BUFFER) {
                bad = JS_IsArrayBufferDetached(x) == 1 ? 1
                    : JS_IsArrayBufferBorrowed(ctx, x) ? 2
                    : JS_IsArrayBufferImmutable(ctx, x) ? 3
                    : 0;
            }
            JS_FreeValue(ctx, owned);
            if (bad) {
                JS_FreeValue(ctx, out);
                out = JS_EXCEPTION;
                if (bad == 1)
                    js_throw_dom_exception(ctx, "DataCloneError", "structuredClone: transfer[%d] was detached during clone", (int)i);
                else if (bad == 2)
                    js_throw_dom_exception(ctx, "DataCloneError", "structuredClone: transfer[%d] is locked by an in-flight async operation", (int)i);
                else
                    js_throw_dom_exception(ctx, "DataCloneError", "structuredClone: transfer[%d] is an immutable ArrayBuffer", (int)i);
                break;
            }
        }
    }
    if (!JS_IsException(out)) {
        for (i = 0; i < n; i++) {
            if (fvals) {
                if (JS_GetBufferKind(fvals[i]) == JS_BUFFER_KIND_BUFFER)
                    JS_DetachArrayBuffer(ctx, fvals[i]);
            } else {
                JSValue x = JS_GetPropertyUint32(ctx, list, (uint32_t)i);
                if (JS_IsException(x)) {
                    JS_FreeValue(ctx, out);
                    out = JS_EXCEPTION;
                    break;
                }
                if (JS_GetBufferKind(x) == JS_BUFFER_KIND_BUFFER)
                    JS_DetachArrayBuffer(ctx, x);
                JS_FreeValue(ctx, x);
            }
        }
    }
    JS_FreeValue(ctx, pre);
    JS_FreeValue(ctx, streams);
    JS_FreeValue(ctx, list);
    return out;
fail:
    JS_FreeValue(ctx, pre);
    JS_FreeValue(ctx, streams);
    JS_FreeValue(ctx, list);
    return JS_EXCEPTION;
}

static const JSCFunctionListEntry dyn_vs_funcs[] = {
    JS_CFUNC_MAGIC_DEF("msgPackEncode", 1, vs_encode, 0),
    JS_CFUNC_MAGIC_DEF("msgPackDecode", 1, vs_decode, 0),
    JS_CFUNC_MAGIC_DEF("cborEncode", 1, vs_encode, 1),
    JS_CFUNC_MAGIC_DEF("cborDecode", 1, vs_decode, 1),
    JS_CFUNC_MAGIC_DEF("cborCanonical", 1, vs_encode, 3),
    JS_CFUNC_DEF("bsonEncode", 1, dyn_bsonjs_encode_fn),
    JS_CFUNC_DEF("bsonDecode", 1, dyn_bsonjs_decode_fn),
    JS_CFUNC_DEF("valueHash", 1, vs_value_hash),
    JS_CFUNC_DEF("structuredClone", 1, vs_structured_clone),
};

static int dyn_vs_init_module(JSContext* ctx, JSModuleDef* m)
{
    if (JS_SetModuleExportList(ctx, m, dyn_vs_funcs, countof(dyn_vs_funcs)) < 0)
        return -1;
    return dyn_bsonjs_register(ctx, m);
}

int js_nat_init_vserialize(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:serialize", dyn_vs_init_module);
    if (!m)
        return -1;
    if (JS_AddModuleExportList(ctx, m, dyn_vs_funcs, countof(dyn_vs_funcs)) < 0)
        return -1;
    return dyn_bsonjs_add_exports(ctx, m);
}

#endif
