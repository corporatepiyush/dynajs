#include "mmapds-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

#include <math.h>
#include <stdlib.h>

// Binary structured value sub-tags inside MDS_VAL_BLOB_REF
#define MDS_BLOB_UNDEF 0u
#define MDS_BLOB_NULL 1u
#define MDS_BLOB_FALSE 2u
#define MDS_BLOB_TRUE 3u
#define MDS_BLOB_F64 4u
#define MDS_BLOB_STR 5u
#define MDS_BLOB_BYTES 6u
#define MDS_BLOB_DATE 7u
#define MDS_BLOB_REGEXP 8u
#define MDS_BLOB_BIGINT 9u
#define MDS_BLOB_ARRAY 10u
#define MDS_BLOB_OBJECT 11u

#define MDS_SER_MAX_DEPTH 64u

typedef struct {
    uint8_t* data;
    size_t len;
    size_t cap;
    void* seen[MDS_SER_MAX_DEPTH];
    size_t depth;
} mds_sbuf_t;

static int mds_sbuf_grow(mds_sbuf_t* b, size_t need)
{
    if (b->len + need <= b->cap)
        return MDS_OK;
    size_t ncap = b->cap ? b->cap : 128u;
    while (ncap < b->len + need) {
        if (ncap > (SIZE_MAX >> 1))
            return MDS_ERR_OOM;
        ncap <<= 1;
    }
    uint8_t* nd = (uint8_t*)realloc(b->data, ncap);
    if (!nd)
        return MDS_ERR_OOM;
    b->data = nd;
    b->cap = ncap;
    return MDS_OK;
}

static int mds_sbuf_u8(mds_sbuf_t* b, uint8_t v)
{
    if (mds_sbuf_grow(b, 1u) != MDS_OK)
        return MDS_ERR_OOM;
    b->data[b->len++] = v;
    return MDS_OK;
}

static int mds_sbuf_u32(mds_sbuf_t* b, uint32_t v)
{
    if (mds_sbuf_grow(b, 4u) != MDS_OK)
        return MDS_ERR_OOM;
    memcpy(b->data + b->len, &v, 4u);
    b->len += 4u;
    return MDS_OK;
}

static int mds_sbuf_f64(mds_sbuf_t* b, double d)
{
    if (mds_sbuf_grow(b, 8u) != MDS_OK)
        return MDS_ERR_OOM;
    memcpy(b->data + b->len, &d, 8u);
    b->len += 8u;
    return MDS_OK;
}

static int mds_sbuf_bytes(mds_sbuf_t* b, const void* p, size_t n)
{
    if (n == 0)
        return MDS_OK;
    if (mds_sbuf_grow(b, n) != MDS_OK)
        return MDS_ERR_OOM;
    memcpy(b->data + b->len, p, n);
    b->len += n;
    return MDS_OK;
}

// Check whether JS value has null or Object.prototype (frees all temporary JS handles before returning)
int mds_is_plain_object(JSContext* ctx, JSValueConst v)
{
    JSValue proto = JS_GetPrototype(ctx, v);
    if (JS_IsException(proto))
        return -1;
    if (JS_IsNull(proto)) {
        JS_FreeValue(ctx, proto);
        return 1;
    }
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue obj_ctor = JS_GetPropertyStr(ctx, global, "Object");
    JS_FreeValue(ctx, global);
    if (JS_IsException(obj_ctor)) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    JSValue obj_proto = JS_GetPropertyStr(ctx, obj_ctor, "prototype");
    JS_FreeValue(ctx, obj_ctor);
    if (JS_IsException(obj_proto)) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    int eq = JS_SameValue(ctx, proto, obj_proto);
    JS_FreeValue(ctx, obj_proto);
    JS_FreeValue(ctx, proto);
    return eq;
}

static int mds_is_instance_of_global(JSContext* ctx, JSValueConst v, const char* name)
{
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue ctor = JS_GetPropertyStr(ctx, global, name);
    JS_FreeValue(ctx, global);
    if (JS_IsException(ctor))
        return -1;
    int r = JS_IsInstanceOf(ctx, v, ctor);
    JS_FreeValue(ctx, ctor);
    return r;
}

static int mds_encode_js_val(JSContext* ctx, mds_sbuf_t* b, JSValueConst v)
{
    if (JS_IsUndefined(v))
        return mds_sbuf_u8(b, MDS_BLOB_UNDEF);
    if (JS_IsNull(v))
        return mds_sbuf_u8(b, MDS_BLOB_NULL);
    if (JS_IsBool(v))
        return mds_sbuf_u8(b, JS_ToBool(ctx, v) ? MDS_BLOB_TRUE : MDS_BLOB_FALSE);
    if (JS_IsNumber(v)) {
        double d = 0.0;
        if (JS_ToFloat64(ctx, &d, v) < 0)
            return MDS_ERR_INVALID;
        if (mds_sbuf_u8(b, MDS_BLOB_F64) != MDS_OK)
            return MDS_ERR_OOM;
        return mds_sbuf_f64(b, d);
    }
    if (JS_IsString(v)) {
        size_t slen = 0;
        const char* s = JS_ToCStringLen(ctx, &slen, v);
        if (!s)
            return MDS_ERR_OOM;
        if (slen > UINT32_MAX) {
            JS_FreeCString(ctx, s);
            return MDS_ERR_FULL;
        }
        int rc = mds_sbuf_u8(b, MDS_BLOB_STR);
        if (rc == MDS_OK)
            rc = mds_sbuf_u32(b, (uint32_t)slen);
        if (rc == MDS_OK)
            rc = mds_sbuf_bytes(b, s, slen);
        JS_FreeCString(ctx, s);
        return rc;
    }
    if (JS_IsBigInt(ctx, v)) {
        JSValue str = JS_ToString(ctx, v);
        if (JS_IsException(str))
            return MDS_ERR_INVALID;
        size_t slen = 0;
        const char* s = JS_ToCStringLen(ctx, &slen, str);
        if (!s) {
            JS_FreeValue(ctx, str);
            return MDS_ERR_OOM;
        }
        int rc = mds_sbuf_u8(b, MDS_BLOB_BIGINT);
        if (rc == MDS_OK)
            rc = mds_sbuf_u32(b, (uint32_t)slen);
        if (rc == MDS_OK)
            rc = mds_sbuf_bytes(b, s, slen);
        JS_FreeCString(ctx, s);
        JS_FreeValue(ctx, str);
        return rc;
    }
    if (JS_IsFunction(ctx, v) || JS_IsSymbol(v))
        return MDS_ERR_TYPE;

    // Uint8Array / ArrayBuffer view fast binary encoding
    if (JS_GetBufferKind(v) == JS_BUFFER_KIND_VIEW) {
        JSValue ab;
        double off = 0, blen = 0;
        int type = 0;
        if (JS_GetViewInfo(ctx, v, &ab, &off, &blen, &type) > 0) {
            if (type == JS_TYPED_ARRAY_UINT8 && !JS_IsSharedArrayBuffer(ab)) {
                size_t total = 0;
                uint8_t* p = JS_GetArrayBuffer(ctx, &total, ab);
                JS_FreeValue(ctx, ab);
                if (!p || off + blen > (double)total || blen > (double)UINT32_MAX)
                    return MDS_ERR_TYPE;
                int rc = mds_sbuf_u8(b, MDS_BLOB_BYTES);
                if (rc == MDS_OK)
                    rc = mds_sbuf_u32(b, (uint32_t)blen);
                if (rc == MDS_OK && blen > 0.0)
                    rc = mds_sbuf_bytes(b, p + (size_t)off, (size_t)blen);
                return rc;
            }
            JS_FreeValue(ctx, ab);
        }
        return MDS_ERR_TYPE;
    }

    if (!JS_IsObject(v))
        return MDS_ERR_TYPE;

    // Date and RegExp structured value support
    int is_date = mds_is_instance_of_global(ctx, v, "Date");
    if (is_date < 0)
        return MDS_ERR_INVALID;
    if (is_date > 0) {
        JSValue fn = JS_GetPropertyStr(ctx, v, "getTime");
        if (JS_IsException(fn))
            return MDS_ERR_INVALID;
        JSValue ms = JS_Call(ctx, fn, v, 0, NULL);
        JS_FreeValue(ctx, fn);
        if (JS_IsException(ms))
            return MDS_ERR_INVALID;
        double d = 0.0;
        int trc = JS_ToFloat64(ctx, &d, ms);
        JS_FreeValue(ctx, ms);
        if (trc < 0)
            return MDS_ERR_INVALID;
        if (mds_sbuf_u8(b, MDS_BLOB_DATE) != MDS_OK)
            return MDS_ERR_OOM;
        return mds_sbuf_f64(b, d);
    }

    int is_re = mds_is_instance_of_global(ctx, v, "RegExp");
    if (is_re < 0)
        return MDS_ERR_INVALID;
    if (is_re > 0) {
        JSValue src_v = JS_GetPropertyStr(ctx, v, "source");
        if (JS_IsException(src_v))
            return MDS_ERR_INVALID;
        JSValue flg_v = JS_GetPropertyStr(ctx, v, "flags");
        if (JS_IsException(flg_v)) {
            JS_FreeValue(ctx, src_v);
            return MDS_ERR_INVALID;
        }
        size_t sl = 0, fl = 0;
        const char* ss = JS_ToCStringLen(ctx, &sl, src_v);
        if (!ss) {
            JS_FreeValue(ctx, src_v);
            JS_FreeValue(ctx, flg_v);
            return MDS_ERR_INVALID;
        }
        const char* fs = JS_ToCStringLen(ctx, &fl, flg_v);
        if (!fs) {
            JS_FreeCString(ctx, ss);
            JS_FreeValue(ctx, src_v);
            JS_FreeValue(ctx, flg_v);
            return MDS_ERR_INVALID;
        }
        int rc = mds_sbuf_u8(b, MDS_BLOB_REGEXP);
        if (rc == MDS_OK)
            rc = mds_sbuf_u32(b, (uint32_t)sl);
        if (rc == MDS_OK)
            rc = mds_sbuf_bytes(b, ss, sl);
        if (rc == MDS_OK)
            rc = mds_sbuf_u32(b, (uint32_t)fl);
        if (rc == MDS_OK)
            rc = mds_sbuf_bytes(b, fs, fl);
        JS_FreeCString(ctx, ss);
        JS_FreeCString(ctx, fs);
        JS_FreeValue(ctx, src_v);
        JS_FreeValue(ctx, flg_v);
        return rc;
    }

    // Cycle and recursion depth check
    void* ptr = JS_VALUE_GET_PTR(v);
    for (size_t i = 0; i < b->depth; i++) {
        if (b->seen[i] == ptr)
            return MDS_ERR_TYPE;
    }
    if (b->depth >= MDS_SER_MAX_DEPTH)
        return MDS_ERR_TYPE;
    b->seen[b->depth++] = ptr;

    int is_arr = JS_IsArray(ctx, v);
    if (is_arr < 0) {
        b->depth--;
        return MDS_ERR_INVALID;
    }
    if (is_arr > 0) {
        JSValue lv = JS_GetPropertyStr(ctx, v, "length");
        uint32_t alen = 0;
        if (JS_IsException(lv) || JS_ToUint32(ctx, &alen, lv) < 0) {
            JS_FreeValue(ctx, lv);
            b->depth--;
            return MDS_ERR_TYPE;
        }
        JS_FreeValue(ctx, lv);
        int rc = mds_sbuf_u8(b, MDS_BLOB_ARRAY);
        if (rc == MDS_OK)
            rc = mds_sbuf_u32(b, alen);
        for (uint32_t i = 0; rc == MDS_OK && i < alen; i++) {
            JSValue elem = JS_GetPropertyUint32(ctx, v, i);
            if (JS_IsException(elem)) {
                rc = MDS_ERR_INVALID;
                break;
            }
            rc = mds_encode_js_val(ctx, b, elem);
            JS_FreeValue(ctx, elem);
        }
        b->depth--;
        return rc;
    }

    int plain = mds_is_plain_object(ctx, v);
    if (plain <= 0) {
        b->depth--;
        return plain < 0 ? MDS_ERR_INVALID : MDS_ERR_TYPE;
    }

    JSPropertyEnum* props = NULL;
    uint32_t plen = 0;
    if (JS_GetOwnPropertyNames(ctx, &props, &plen, v, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
        b->depth--;
        return MDS_ERR_INVALID;
    }
    int rc = mds_sbuf_u8(b, MDS_BLOB_OBJECT);
    if (rc == MDS_OK)
        rc = mds_sbuf_u32(b, plen);
    for (uint32_t i = 0; rc == MDS_OK && i < plen; i++) {
        size_t klen = 0;
        const char* ks = JS_AtomToCStringLen(ctx, &klen, props[i].atom);
        if (!ks) {
            rc = MDS_ERR_OOM;
            break;
        }
        rc = mds_sbuf_u32(b, (uint32_t)klen);
        if (rc == MDS_OK)
            rc = mds_sbuf_bytes(b, ks, klen);
        JS_FreeCString(ctx, ks);
        if (rc == MDS_OK) {
            JSValue pv = JS_GetProperty(ctx, v, props[i].atom);
            if (JS_IsException(pv)) {
                rc = MDS_ERR_INVALID;
                break;
            }
            rc = mds_encode_js_val(ctx, b, pv);
            JS_FreeValue(ctx, pv);
        }
    }
    JS_FreePropertyEnum(ctx, props, plen);
    b->depth--;
    return rc;
}

typedef struct {
    const uint8_t* data;
    size_t len;
    size_t pos;
    size_t depth;
} mds_rbuf_t;

static int mds_rbuf_u8(mds_rbuf_t* r, uint8_t* out)
{
    if (r->pos + 1u > r->len)
        return MDS_ERR_CORRUPT;
    *out = r->data[r->pos++];
    return MDS_OK;
}

static int mds_rbuf_u32(mds_rbuf_t* r, uint32_t* out)
{
    if (r->pos + 4u > r->len)
        return MDS_ERR_CORRUPT;
    memcpy(out, r->data + r->pos, 4u);
    r->pos += 4u;
    return MDS_OK;
}

static int mds_rbuf_f64(mds_rbuf_t* r, double* out)
{
    if (r->pos + 8u > r->len)
        return MDS_ERR_CORRUPT;
    memcpy(out, r->data + r->pos, 8u);
    r->pos += 8u;
    return MDS_OK;
}

static JSValue mds_decode_js_val(JSContext* ctx, mds_rbuf_t* r)
{
    if (r->depth >= MDS_SER_MAX_DEPTH)
        return JS_ThrowInternalError(ctx, "mmapds: corrupt value nesting depth");
    uint8_t tag = 0;
    if (mds_rbuf_u8(r, &tag) != MDS_OK)
        return JS_ThrowInternalError(ctx, "mmapds: corrupt value payload");
    switch (tag) {
    case MDS_BLOB_UNDEF:
        return JS_UNDEFINED;
    case MDS_BLOB_NULL:
        return JS_NULL;
    case MDS_BLOB_FALSE:
        return JS_FALSE;
    case MDS_BLOB_TRUE:
        return JS_TRUE;
    case MDS_BLOB_F64: {
        double d = 0.0;
        if (mds_rbuf_f64(r, &d) != MDS_OK)
            return JS_ThrowInternalError(ctx, "mmapds: corrupt f64 payload");
        return JS_NewFloat64(ctx, d);
    }
    case MDS_BLOB_STR: {
        uint32_t slen = 0;
        if (mds_rbuf_u32(r, &slen) != MDS_OK || r->pos + slen > r->len)
            return JS_ThrowInternalError(ctx, "mmapds: corrupt string payload");
        JSValue s = JS_NewStringLenWtf8(ctx, (const char*)(r->data + r->pos), slen);
        r->pos += slen;
        return s;
    }
    case MDS_BLOB_BYTES: {
        uint32_t blen = 0;
        if (mds_rbuf_u32(r, &blen) != MDS_OK || r->pos + blen > r->len)
            return JS_ThrowInternalError(ctx, "mmapds: corrupt bytes payload");
        JSValue u8 = dyn_nat_u8_copy(ctx, r->data + r->pos, blen);
        r->pos += blen;
        return u8;
    }
    case MDS_BLOB_DATE: {
        double d = 0.0;
        if (mds_rbuf_f64(r, &d) != MDS_OK)
            return JS_ThrowInternalError(ctx, "mmapds: corrupt date payload");
        JSValue global = JS_GetGlobalObject(ctx);
        JSValue ctor = JS_GetPropertyStr(ctx, global, "Date");
        JS_FreeValue(ctx, global);
        if (JS_IsException(ctor))
            return ctor;
        JSValue arg = JS_NewFloat64(ctx, d);
        JSValue dt = JS_CallConstructor(ctx, ctor, 1, &arg);
        JS_FreeValue(ctx, arg);
        JS_FreeValue(ctx, ctor);
        return dt;
    }
    case MDS_BLOB_REGEXP: {
        uint32_t sl = 0, fl = 0;
        if (mds_rbuf_u32(r, &sl) != MDS_OK || r->pos + sl > r->len)
            return JS_ThrowInternalError(ctx, "mmapds: corrupt regexp source");
        JSValue s = JS_NewStringLen(ctx, (const char*)(r->data + r->pos), sl);
        r->pos += sl;
        if (mds_rbuf_u32(r, &fl) != MDS_OK || r->pos + fl > r->len) {
            JS_FreeValue(ctx, s);
            return JS_ThrowInternalError(ctx, "mmapds: corrupt regexp flags");
        }
        JSValue f = JS_NewStringLen(ctx, (const char*)(r->data + r->pos), fl);
        r->pos += fl;
        JSValue global = JS_GetGlobalObject(ctx);
        JSValue ctor = JS_GetPropertyStr(ctx, global, "RegExp");
        JS_FreeValue(ctx, global);
        if (JS_IsException(ctor)) {
            JS_FreeValue(ctx, s);
            JS_FreeValue(ctx, f);
            return ctor;
        }
        JSValue args[2] = { s, f };
        JSValue re = JS_CallConstructor(ctx, ctor, 2, args);
        JS_FreeValue(ctx, s);
        JS_FreeValue(ctx, f);
        JS_FreeValue(ctx, ctor);
        return re;
    }
    case MDS_BLOB_BIGINT: {
        uint32_t sl = 0;
        if (mds_rbuf_u32(r, &sl) != MDS_OK || r->pos + sl > r->len)
            return JS_ThrowInternalError(ctx, "mmapds: corrupt bigint");
        JSValue s = JS_NewStringLen(ctx, (const char*)(r->data + r->pos), sl);
        r->pos += sl;
        JSValue global = JS_GetGlobalObject(ctx);
        JSValue fn = JS_GetPropertyStr(ctx, global, "BigInt");
        JS_FreeValue(ctx, global);
        if (JS_IsException(fn)) {
            JS_FreeValue(ctx, s);
            return fn;
        }
        JSValue bi = JS_Call(ctx, fn, JS_UNDEFINED, 1, &s);
        JS_FreeValue(ctx, s);
        JS_FreeValue(ctx, fn);
        return bi;
    }
    case MDS_BLOB_ARRAY: {
        uint32_t alen = 0;
        if (mds_rbuf_u32(r, &alen) != MDS_OK)
            return JS_ThrowInternalError(ctx, "mmapds: corrupt array");
        JSValue arr = JS_NewArray(ctx);
        if (JS_IsException(arr))
            return arr;
        r->depth++;
        for (uint32_t i = 0; i < alen; i++) {
            JSValue elem = mds_decode_js_val(ctx, r);
            if (JS_IsException(elem)) {
                r->depth--;
                JS_FreeValue(ctx, arr);
                return elem;
            }
            if (JS_DefinePropertyValueUint32(ctx, arr, i, elem, JS_PROP_C_W_E) < 0) {
                r->depth--;
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
        }
        r->depth--;
        return arr;
    }
    case MDS_BLOB_OBJECT: {
        uint32_t plen = 0;
        if (mds_rbuf_u32(r, &plen) != MDS_OK)
            return JS_ThrowInternalError(ctx, "mmapds: corrupt object");
        JSValue obj = JS_NewObject(ctx);
        if (JS_IsException(obj))
            return obj;
        r->depth++;
        for (uint32_t i = 0; i < plen; i++) {
            uint32_t klen = 0;
            if (mds_rbuf_u32(r, &klen) != MDS_OK || r->pos + klen > r->len) {
                r->depth--;
                JS_FreeValue(ctx, obj);
                return JS_ThrowInternalError(ctx, "mmapds: corrupt object key");
            }
            JSAtom atom = JS_NewAtomLen(ctx, (const char*)(r->data + r->pos), klen);
            r->pos += klen;
            if (atom == JS_ATOM_NULL) {
                r->depth--;
                JS_FreeValue(ctx, obj);
                return JS_EXCEPTION;
            }
            JSValue pv = mds_decode_js_val(ctx, r);
            if (JS_IsException(pv)) {
                JS_FreeAtom(ctx, atom);
                r->depth--;
                JS_FreeValue(ctx, obj);
                return pv;
            }
            if (JS_DefinePropertyValue(ctx, obj, atom, pv, JS_PROP_C_W_E) < 0) {
                JS_FreeAtom(ctx, atom);
                r->depth--;
                JS_FreeValue(ctx, obj);
                return JS_EXCEPTION;
            }
            JS_FreeAtom(ctx, atom);
        }
        r->depth--;
        return obj;
    }
    default:
        return JS_ThrowInternalError(ctx, "mmapds: unknown blob value tag");
    }
}

int mds_js_to_dval_ops(JSContext* ctx, const mds_store_ops_t* ops, void* st, uint32_t* active_blob_part,
    JSValueConst v, dval_t* out)
{
    if (JS_IsUndefined(v)) {
        *out = dval_undef();
        return 0;
    }
    if (JS_IsNull(v)) {
        *out = dval_null();
        return 0;
    }
    if (JS_IsBool(v)) {
        *out = dval_bool(JS_ToBool(ctx, v));
        return 0;
    }
    if (JS_IsNumber(v)) {
        double d = 0.0;
        if (JS_ToFloat64(ctx, &d, v) < 0)
            return -1;
        if (isfinite(d) && d >= -9007199254740991.0 && d <= 9007199254740991.0
            && !(d == 0.0 && signbit(d))) {
            int64_t iv = (int64_t)d;
            if ((double)iv == d) {
                *out = dval_i64(iv);
                return 0;
            }
        }
        *out = dval_f64(d);
        return 0;
    }
    if (JS_IsString(v)) {
        size_t slen = 0;
        const char* s = JS_ToCStringLen(ctx, &slen, v);
        if (!s)
            return -1;
        int rc = ops->dval_make_str(st, active_blob_part, s, slen, out);
        JS_FreeCString(ctx, s);
        if (rc != MDS_OK) {
            (void)mds_js_throw(ctx, rc, "mmapds");
            return -1;
        }
        return 0;
    }
    if (JS_GetBufferKind(v) == JS_BUFFER_KIND_VIEW) {
        JSValue ab;
        double off = 0, blen = 0;
        int type = 0;
        if (JS_GetViewInfo(ctx, v, &ab, &off, &blen, &type) > 0) {
            if (type == JS_TYPED_ARRAY_UINT8 && !JS_IsSharedArrayBuffer(ab)) {
                size_t total = 0;
                uint8_t* p = JS_GetArrayBuffer(ctx, &total, ab);
                JS_FreeValue(ctx, ab);
                if (!p || off + blen > (double)total || blen > (double)UINT32_MAX) {
                    JS_ThrowTypeError(ctx, "mmapds: invalid or detached Uint8Array value");
                    return -1;
                }
                int rc = ops->dval_make_bytes(
                    st, active_blob_part, (blen > 0.0) ? (p + (size_t)off) : NULL, (size_t)blen, out);
                if (rc != MDS_OK) {
                    (void)mds_js_throw(ctx, rc, "mmapds");
                    return -1;
                }
                return 0;
            }
            JS_FreeValue(ctx, ab);
        }
        JS_ThrowTypeError(ctx, "mmapds: unsupported TypedArray value (only Uint8Array is supported)");
        return -1;
    }

    mds_sbuf_t b;
    memset(&b, 0, sizeof(b));
    int rc = mds_encode_js_val(ctx, &b, v);
    if (rc != MDS_OK) {
        free(b.data);
        if (!JS_HasException(ctx))
            (void)mds_js_throw(ctx, rc, "mmapds");
        return -1;
    }
    rc = ops->dval_make_blob(st, active_blob_part, b.data, b.len, out);
    free(b.data);
    if (rc != MDS_OK) {
        (void)mds_js_throw(ctx, rc, "mmapds");
        return -1;
    }
    return 0;
}

JSValue mds_dval_to_js_ops(JSContext* ctx, const mds_store_ops_t* ops, void* st, dval_t v)
{
    switch (dval_tag(v)) {
    case MDS_VAL_UNDEF:
        return JS_UNDEFINED;
    case MDS_VAL_NULL:
        return JS_NULL;
    case MDS_VAL_BOOL:
        return dval_as_bool(v) ? JS_TRUE : JS_FALSE;
    case MDS_VAL_I64:
        return JS_NewInt64(ctx, dval_as_i64(v));
    case MDS_VAL_F64:
        return JS_NewFloat64(ctx, dval_as_f64(v));
    case MDS_VAL_STR_INLINE: {
        char tmp[15];
        size_t len = dval_inline_str_bytes(v, tmp);
        return JS_NewStringLenWtf8(ctx, tmp, len);
    }
    case MDS_VAL_STR_REF: {
        if (st && ops && ops->dval_pin_ro && (dval_meta(v) & MDS_VAL_META_CHUNKED) == 0u) {
            const uint8_t* ptr = NULL;
            size_t len = 0u;
            uint32_t pid = MDS_INVALID_ID;
            int rc = ops->dval_pin_ro(st, v, &ptr, &len, &pid);
            if (rc != MDS_OK)
                return mds_js_throw(ctx, rc, "mmapds");
            JSValue s = JS_NewStringLenWtf8(ctx, (const char*)ptr, len);
            ops->dval_unpin_ro(st, pid);
            return s;
        }
        uint8_t* buf = NULL;
        size_t len = 0;
        int rc = ops->dval_read_payload(st, v, &buf, &len);
        if (rc != MDS_OK)
            return mds_js_throw(ctx, rc, "mmapds");
        JSValue s = JS_NewStringLenWtf8(ctx, (const char*)buf, len);
        free(buf);
        return s;
    }
    case MDS_VAL_BYTES_REF: {
        if (st && ops && ops->dval_pin_ro && (dval_meta(v) & MDS_VAL_META_CHUNKED) == 0u) {
            const uint8_t* ptr = NULL;
            size_t len = 0u;
            uint32_t pid = MDS_INVALID_ID;
            int rc = ops->dval_pin_ro(st, v, &ptr, &len, &pid);
            if (rc != MDS_OK)
                return mds_js_throw(ctx, rc, "mmapds");
            JSValue u8 = dyn_nat_u8_copy(ctx, ptr, len);
            ops->dval_unpin_ro(st, pid);
            return u8;
        }
        uint8_t* buf = NULL;
        size_t len = 0;
        int rc = ops->dval_read_payload(st, v, &buf, &len);
        if (rc != MDS_OK)
            return mds_js_throw(ctx, rc, "mmapds");
        JSValue u8 = dyn_nat_u8_copy(ctx, buf, len);
        free(buf);
        return u8;
    }
    case MDS_VAL_BLOB_REF: {
        uint8_t* buf = NULL;
        size_t len = 0;
        int rc = ops->dval_read_payload(st, v, &buf, &len);
        if (rc != MDS_OK)
            return mds_js_throw(ctx, rc, "mmapds");
        mds_rbuf_t r = { buf, len, 0u, 0u };
        JSValue res = mds_decode_js_val(ctx, &r);
        free(buf);
        return res;
    }
    default:
        return JS_ThrowInternalError(ctx, "mmapds: corrupt value tag");
    }
}


void mds_key_batch_free(mds_key_batch_t* b)
{
    if (!b)
        return;
    free(b->data);
    free(b->offs);
    free(b->lens);
    memset(b, 0, sizeof(*b));
}

int mds_js_extract_keys(JSContext* ctx, JSValueConst val, mds_key_batch_t* out, const char* who)
{
    memset(out, 0, sizeof(*out));
    if (JS_IsString(val) || !JS_IsArray(ctx, val)) {
        JS_ThrowTypeError(ctx, "%s: keys must be an array", who);
        return -1;
    }
    JSValue lv = JS_GetPropertyStr(ctx, val, "length");
    uint32_t n = 0;
    if (JS_IsException(lv) || JS_ToUint32(ctx, &n, lv) < 0) {
        JS_FreeValue(ctx, lv);
        return -1;
    }
    JS_FreeValue(ctx, lv);
    if (n == 0u)
        return 0;

    out->offs = (size_t*)malloc((size_t)n * sizeof(size_t));
    out->lens = (uint32_t*)malloc((size_t)n * sizeof(uint32_t));
    size_t dcap = (size_t)n * 16u;
    if (dcap < 256u)
        dcap = 256u;
    out->data = (uint8_t*)malloc(dcap);
    if (!out->offs || !out->lens || !out->data) {
        mds_key_batch_free(out);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    size_t dlen = 0;
    JSValue* fast = NULL;
    uint32_t fast_n = 0u;
    int has_fast = JS_GetFastArray(ctx, val, &fast, &fast_n);
    for (uint32_t i = 0; i < n; i++) {
        size_t slen = 0;
        const char* s = NULL;
        if (has_fast && i < fast_n && JS_IsString(fast[i])) {
            s = JS_ToCStringLen(ctx, &slen, fast[i]);
        } else {
            JSValue elem = JS_GetPropertyUint32(ctx, val, i);
            if (__builtin_expect(JS_IsException(elem), 0)) {
                mds_key_batch_free(out);
                return -1;
            }
            s = JS_ToCStringLen(ctx, &slen, elem);
            JS_FreeValue(ctx, elem);
            has_fast = JS_GetFastArray(ctx, val, &fast, &fast_n);
        }
        if (__builtin_expect(!s, 0)) {
            mds_key_batch_free(out);
            return -1;
        }
        if (__builtin_expect(slen > UINT32_MAX, 0)) {
            JS_FreeCString(ctx, s);
            mds_key_batch_free(out);
            JS_ThrowRangeError(ctx, "%s: key too long", who);
            return -1;
        }
        if (__builtin_expect(dlen + slen > dcap, 0)) {
            size_t nc = dcap;
            while (nc < dlen + slen) {
                if (__builtin_expect(nc > (SIZE_MAX >> 1), 0)) {
                    JS_FreeCString(ctx, s);
                    mds_key_batch_free(out);
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                nc <<= 1;
            }
            uint8_t* nd = (uint8_t*)realloc(out->data, nc);
            if (__builtin_expect(!nd, 0)) {
                JS_FreeCString(ctx, s);
                mds_key_batch_free(out);
                JS_ThrowOutOfMemory(ctx);
                return -1;
            }
            out->data = nd;
            dcap = nc;
        }
        out->offs[i] = dlen;
        out->lens[i] = (uint32_t)slen;
        if (slen > 0)
            memcpy(out->data + dlen, s, slen);
        dlen += slen;
        JS_FreeCString(ctx, s);
    }
    out->n = n;
    return 0;
}

int mds_js_extract_u32_array(JSContext* ctx, JSValueConst val, uint32_t** out_arr, size_t* out_n,
    uint64_t max_excl, const char* who)
{
    *out_arr = NULL;
    *out_n = 0;
    if (JS_GetBufferKind(val) == JS_BUFFER_KIND_VIEW) {
        JSValue ab;
        double off = 0, blen = 0;
        int type = 0;
        int vi = JS_GetViewInfo(ctx, val, &ab, &off, &blen, &type);
        if (vi < 0)
            return -1;
        if (vi > 0) {
            if ((type == JS_TYPED_ARRAY_UINT32 || type == JS_TYPED_ARRAY_INT32) && !JS_IsSharedArrayBuffer(ab)) {
                size_t total = 0;
                uint8_t* p = JS_GetArrayBuffer(ctx, &total, ab);
                JS_FreeValue(ctx, ab);
                if (!p || off + blen > (double)total) {
                    if (!JS_HasException(ctx))
                        JS_ThrowTypeError(ctx, "%s: invalid TypedArray", who);
                    return -1;
                }
                size_t n = (size_t)blen / 4u;
                if (n == 0)
                    return 0;
                uint32_t* arr = (uint32_t*)malloc(n * sizeof(uint32_t));
                if (!arr) {
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                if (type == JS_TYPED_ARRAY_UINT32) {
                    const uint8_t* src = p + (size_t)off;
                    for (size_t i = 0; i < n; i++) {
                        uint32_t v = 0u;
                        memcpy(&v, src + i * sizeof(uint32_t), sizeof(uint32_t));
                        if ((uint64_t)v >= max_excl) {
                            free(arr);
                            JS_ThrowRangeError(ctx, "%s: index out of range", who);
                            return -1;
                        }
                        arr[i] = v;
                    }
                } else {
                    const uint8_t* src = p + (size_t)off;
                    for (size_t i = 0; i < n; i++) {
                        int32_t sv = 0;
                        memcpy(&sv, src + i * sizeof(int32_t), sizeof(int32_t));
                        if (sv < 0 || (uint64_t)sv >= max_excl) {
                            free(arr);
                            JS_ThrowRangeError(ctx, "%s: index out of range", who);
                            return -1;
                        }
                        arr[i] = (uint32_t)sv;
                    }
                }
                *out_arr = arr;
                *out_n = n;
                return 0;
            }
            JS_FreeValue(ctx, ab);
        }
    }

    if (!JS_IsArray(ctx, val)) {
        JS_ThrowTypeError(ctx, "%s: expected Array or Uint32Array/Int32Array", who);
        return -1;
    }
    JSValue lv = JS_GetPropertyStr(ctx, val, "length");
    uint32_t n = 0;
    if (JS_IsException(lv) || JS_ToUint32(ctx, &n, lv) < 0) {
        JS_FreeValue(ctx, lv);
        return -1;
    }
    JS_FreeValue(ctx, lv);
    if (n == 0u)
        return 0;
    uint32_t* arr = (uint32_t*)malloc((size_t)n * sizeof(uint32_t));
    if (!arr) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    for (uint32_t i = 0; i < n; i++) {
        JSValue ev = JS_GetPropertyUint32(ctx, val, i);
        if (JS_IsException(ev)) {
            free(arr);
            return -1;
        }
        double d = 0.0;
        if (!JS_IsNumber(ev) || JS_ToFloat64(ctx, &d, ev) < 0 || !isfinite(d) || d != floor(d)
            || d < 0.0 || d >= (double)max_excl) {
            JS_FreeValue(ctx, ev);
            free(arr);
            JS_ThrowRangeError(ctx, "%s: index out of range", who);
            return -1;
        }
        JS_FreeValue(ctx, ev);
        arr[i] = (uint32_t)d;
    }
    *out_arr = arr;
    *out_n = n;
    return 0;
}

int mds_js_extract_f64_array(JSContext* ctx, JSValueConst val, double** out_arr, size_t* out_n, const char* who)
{
    *out_arr = NULL;
    *out_n = 0;
    if (JS_GetBufferKind(val) == JS_BUFFER_KIND_VIEW) {
        JSValue ab;
        double off = 0, blen = 0;
        int type = 0;
        int vi = JS_GetViewInfo(ctx, val, &ab, &off, &blen, &type);
        if (vi < 0)
            return -1;
        if (vi > 0) {
            if (type == JS_TYPED_ARRAY_FLOAT64 && !JS_IsSharedArrayBuffer(ab)) {
                size_t total = 0;
                uint8_t* p = JS_GetArrayBuffer(ctx, &total, ab);
                JS_FreeValue(ctx, ab);
                if (!p || off + blen > (double)total) {
                    if (!JS_HasException(ctx))
                        JS_ThrowTypeError(ctx, "%s: invalid Float64Array", who);
                    return -1;
                }
                size_t n = (size_t)blen / 8u;
                if (n == 0)
                    return 0;
                double* arr = (double*)malloc(n * sizeof(double));
                if (!arr) {
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                memcpy(arr, p + (size_t)off, n * sizeof(double));
                *out_arr = arr;
                *out_n = n;
                return 0;
            }
            JS_FreeValue(ctx, ab);
        }
    }

    if (!JS_IsArray(ctx, val)) {
        JS_ThrowTypeError(ctx, "%s: expected Array or Float64Array", who);
        return -1;
    }
    JSValue lv = JS_GetPropertyStr(ctx, val, "length");
    uint32_t n = 0;
    if (JS_IsException(lv) || JS_ToUint32(ctx, &n, lv) < 0) {
        JS_FreeValue(ctx, lv);
        return -1;
    }
    JS_FreeValue(ctx, lv);
    if (n == 0u)
        return 0;
    double* arr = (double*)malloc((size_t)n * sizeof(double));
    if (!arr) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    for (uint32_t i = 0; i < n; i++) {
        JSValue ev = JS_GetPropertyUint32(ctx, val, i);
        if (JS_IsException(ev)) {
            free(arr);
            return -1;
        }
        double d = 0.0;
        if (!JS_IsNumber(ev) || JS_ToFloat64(ctx, &d, ev) < 0) {
            JS_FreeValue(ctx, ev);
            free(arr);
            JS_ThrowTypeError(ctx, "%s: elements must be numbers", who);
            return -1;
        }
        JS_FreeValue(ctx, ev);
        arr[i] = d;
    }
    *out_arr = arr;
    *out_n = n;
    return 0;
}


JSValue mds_js_take_ta(JSContext* ctx, void* owned_buf, size_t bytes, const char* ctor_name)
{
    JSTypedArrayEnum ta_type = JS_TYPED_ARRAY_UINT8;
    if (strcmp(ctor_name, "Uint8Array") == 0)
        ta_type = JS_TYPED_ARRAY_UINT8;
    else if (strcmp(ctor_name, "Uint16Array") == 0)
        ta_type = JS_TYPED_ARRAY_UINT16;
    else if (strcmp(ctor_name, "Uint32Array") == 0)
        ta_type = JS_TYPED_ARRAY_UINT32;
    else if (strcmp(ctor_name, "Int32Array") == 0)
        ta_type = JS_TYPED_ARRAY_INT32;
    else if (strcmp(ctor_name, "Float32Array") == 0)
        ta_type = JS_TYPED_ARRAY_FLOAT32;
    else if (strcmp(ctor_name, "Float64Array") == 0)
        ta_type = JS_TYPED_ARRAY_FLOAT64;
    else if (strcmp(ctor_name, "BigUint64Array") == 0)
        ta_type = JS_TYPED_ARRAY_BIG_UINT64;
    else if (strcmp(ctor_name, "BigInt64Array") == 0)
        ta_type = JS_TYPED_ARRAY_BIG_INT64;
    else {
        free(owned_buf);
        return JS_ThrowInternalError(ctx, "mmapds: unknown TypedArray type %s", ctor_name);
    }
    void* buf = owned_buf;
    if (!buf) {
        buf = malloc(bytes ? bytes : 1u);
        if (!buf)
            return JS_ThrowOutOfMemory(ctx);
    }
    JSValue ab = dyn_nat_ab_take(ctx, buf, bytes);
    if (JS_IsException(ab))
        return ab;
    JSValueConst ta_args[3] = { ab, JS_UNDEFINED, JS_UNDEFINED };
    JSValue ta = JS_NewTypedArray(ctx, 3, ta_args, ta_type);
    JS_FreeValue(ctx, ab);
    return ta;
}

JSValue mds_js_copy_ta(JSContext* ctx, const void* src, size_t bytes, const char* ctor_name)
{
    void* copy = malloc(bytes ? bytes : 1u);
    if (!copy)
        return JS_ThrowOutOfMemory(ctx);
    if (bytes > 0 && src)
        memcpy(copy, src, bytes);
    return mds_js_take_ta(ctx, copy, bytes, ctor_name);
}

#endif
