#include "mmapds-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

#include <math.h>
#include <sched.h>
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

static int mds_is_plain_object(JSContext* ctx, JSValueConst v)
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
                if ((!p && blen > 0.0) || off + blen > (double)total || blen > (double)UINT32_MAX)
                    return MDS_ERR_TYPE;
                int rc = mds_sbuf_u8(b, MDS_BLOB_BYTES);
                if (rc == MDS_OK)
                    rc = mds_sbuf_u32(b, (uint32_t)blen);
                if (rc == MDS_OK && blen > 0.0 && p)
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
        JSValue s = JS_NewStringLen(ctx, (const char*)(r->data + r->pos), slen);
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

int mds_js_to_dval(JSContext* ctx, mds_store_t* st, uint32_t* active_blob_part, JSValueConst v, dval_t* out)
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
        int rc = dval_make_str(st, active_blob_part, s, slen, out);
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
                if ((!p && blen > 0.0) || off + blen > (double)total || blen > (double)UINT32_MAX) {
                    JS_ThrowTypeError(ctx, "mmapds: invalid Uint8Array value");
                    return -1;
                }
                int rc = dval_make_bytes(
                    st, active_blob_part, (blen > 0.0 && p) ? (p + (size_t)off) : NULL, (size_t)blen, out);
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
    rc = dval_make_blob(st, active_blob_part, b.data, b.len, out);
    free(b.data);
    if (rc != MDS_OK) {
        (void)mds_js_throw(ctx, rc, "mmapds");
        return -1;
    }
    return 0;
}

JSValue mds_dval_to_js(JSContext* ctx, mds_store_t* st, dval_t v)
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
        return JS_NewStringLen(ctx, tmp, len);
    }
    case MDS_VAL_STR_REF: {
        uint8_t* buf = NULL;
        size_t len = 0;
        int rc = dval_read_payload(st, v, &buf, &len);
        if (rc != MDS_OK)
            return mds_js_throw(ctx, rc, "mmapds");
        JSValue s = JS_NewStringLen(ctx, (const char*)buf, len);
        free(buf);
        return s;
    }
    case MDS_VAL_BYTES_REF: {
        uint8_t* buf = NULL;
        size_t len = 0;
        int rc = dval_read_payload(st, v, &buf, &len);
        if (rc != MDS_OK)
            return mds_js_throw(ctx, rc, "mmapds");
        JSValue u8 = dyn_nat_u8_copy(ctx, buf, len);
        free(buf);
        return u8;
    }
    case MDS_VAL_BLOB_REF: {
        uint8_t* buf = NULL;
        size_t len = 0;
        int rc = dval_read_payload(st, v, &buf, &len);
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

int mds_js_parse_opts(JSContext* ctx, JSValueConst opt_val, const char* preset_path, mds_opts_t* out,
    const char** out_path_hold, JSValue* out_path_val, const char* who)
{
    memset(out, 0, sizeof(*out));
    out->path = preset_path;
    *out_path_hold = NULL;
    *out_path_val = JS_UNDEFINED;
    if (JS_IsUndefined(opt_val) || JS_IsNull(opt_val))
        return 0;
    if (!JS_IsObject(opt_val) || JS_IsArray(ctx, opt_val)) {
        JS_ThrowTypeError(ctx, "%s: options must be an object", who);
        return -1;
    }
    static const char* const mds_all_opt_keys[] = {
        "path", "readOnly", "preload", "partitionSize", "maxResidentBytes",
        "seed", "directed", "weighted", "ttlMs", "maxSize", "allowStale",
        "updateAgeOnGet", "replicas", "type", "dims", "docIds", "leafSize",
        "cache", "keys", "k1", "b", "stopWords", "capacity", "max",
        "kinds", "roles",
    };
    if (dyn_opts_strict(ctx, opt_val, mds_all_opt_keys, (int)countof(mds_all_opt_keys)) < 0)
        return -1;

    if (!preset_path) {
        JSValue pv = JS_GetPropertyStr(ctx, opt_val, "path");
        if (JS_IsException(pv))
            return -1;
        if (!JS_IsUndefined(pv) && !JS_IsNull(pv)) {
            size_t plen = 0;
            const char* ps = dyn_path_borrow(ctx, pv, who, &plen);
            if (!ps) {
                JS_FreeValue(ctx, pv);
                return -1;
            }
            if (plen == 0) {
                JS_FreeValue(ctx, pv);
                JS_ThrowTypeError(ctx, "%s: path must not be empty", who);
                return -1;
            }
            out->path = ps;
            *out_path_hold = ps;
            *out_path_val = pv;
        } else {
            JS_FreeValue(ctx, pv);
        }
    } else {
        JSValue pv = JS_GetPropertyStr(ctx, opt_val, "path");
        if (JS_IsException(pv))
            return -1;
        if (!JS_IsUndefined(pv)) {
            JS_FreeValue(ctx, pv);
            JS_ThrowTypeError(ctx, "%s: options.path is not allowed when path is passed separately", who);
            return -1;
        }
        JS_FreeValue(ctx, pv);
    }

    JSValue rov = JS_GetPropertyStr(ctx, opt_val, "readOnly");
    if (JS_IsException(rov))
        goto fail;
    if (!JS_IsUndefined(rov)) {
        if (!JS_IsBool(rov)) {
            JS_FreeValue(ctx, rov);
            JS_ThrowTypeError(ctx, "%s: readOnly must be a boolean", who);
            goto fail;
        }
        out->read_only = (uint8_t)JS_ToBool(ctx, rov);
    }
    JS_FreeValue(ctx, rov);

    JSValue plv = JS_GetPropertyStr(ctx, opt_val, "preload");
    if (JS_IsException(plv))
        goto fail;
    if (!JS_IsUndefined(plv)) {
        if (!JS_IsBool(plv)) {
            JS_FreeValue(ctx, plv);
            JS_ThrowTypeError(ctx, "%s: preload must be a boolean", who);
            goto fail;
        }
        out->preload = (uint8_t)JS_ToBool(ctx, plv);
    }
    JS_FreeValue(ctx, plv);

    JSValue psv = JS_GetPropertyStr(ctx, opt_val, "partitionSize");
    if (JS_IsException(psv))
        goto fail;
    if (!JS_IsUndefined(psv)) {
        double d = 0.0;
        if (!JS_IsNumber(psv) || JS_ToFloat64(ctx, &d, psv) < 0 || !isfinite(d) || d != floor(d)
            || d < (double)MDS_MIN_PART_SIZE || d > (double)MDS_MAX_PART_SIZE
            || !mds_is_pow2_u32((uint32_t)d)) {
            JS_FreeValue(ctx, psv);
            JS_ThrowRangeError(ctx, "%s: partitionSize must be a power of 2 in [16384, 16777216]", who);
            goto fail;
        }
        out->partition_size = (uint32_t)d;
    }
    JS_FreeValue(ctx, psv);

    JSValue mrv = JS_GetPropertyStr(ctx, opt_val, "maxResidentBytes");
    if (JS_IsException(mrv))
        goto fail;
    if (!JS_IsUndefined(mrv)) {
        double d = 0.0;
        if (!JS_IsNumber(mrv) || JS_ToFloat64(ctx, &d, mrv) < 0 || !isfinite(d) || d != floor(d)
            || d < (double)MDS_MIN_PART_SIZE || d > 9007199254740991.0) {
            JS_FreeValue(ctx, mrv);
            JS_ThrowRangeError(ctx, "%s: maxResidentBytes must be an integer >= 16384", who);
            goto fail;
        }
        out->max_resident_bytes = (uint64_t)d;
    }
    JS_FreeValue(ctx, mrv);

    if (out->read_only && !out->path) {
        JS_ThrowTypeError(ctx, "%s: readOnly requires path", who);
        goto fail;
    }
    return 0;

fail:
    mds_js_release_opts(ctx, *out_path_hold, *out_path_val);
    *out_path_hold = NULL;
    *out_path_val = JS_UNDEFINED;
    return -1;
}

void mds_js_release_opts(JSContext* ctx, const char* path_hold, JSValue path_val)
{
    (void)path_hold;
    if (!JS_IsUndefined(path_val))
        JS_FreeValue(ctx, path_val);
}

JSValue mds_js_throw(JSContext* ctx, int err, const char* who)
{
    switch (err) {
    case MDS_ERR_OOM:
        return JS_ThrowOutOfMemory(ctx);
    case MDS_ERR_RDONLY:
        return JS_ThrowTypeError(ctx, "%s: structure is read-only", who);
    case MDS_ERR_TYPE:
        return JS_ThrowTypeError(ctx,
            "%s: value must be structured data (primitives, bigint, string, Uint8Array, Date, RegExp, plain Array/Object without cycles)",
            who);
    case MDS_ERR_INVALID:
        return JS_ThrowTypeError(ctx, "%s: invalid argument or options", who);
    case MDS_ERR_BUSY:
        return JS_ThrowTypeError(ctx, "%s: concurrent async operation in progress", who);
    case MDS_ERR_CLOSED:
        return JS_ThrowTypeError(ctx, "%s: structure is closed", who);
    case MDS_ERR_LOCKED:
        return JS_ThrowInternalError(ctx, "%s: path is locked by another writer", who);
    case MDS_ERR_DIRTY:
        return JS_ThrowInternalError(ctx, "%s: store has unclean DIRTY flag (unclean shutdown)", who);
    case MDS_ERR_CORRUPT:
        return JS_ThrowInternalError(ctx, "%s: checksum or format corruption detected", who);
    case MDS_ERR_NOTFOUND:
        return JS_ThrowInternalError(ctx, "%s: store path not found", who);
    case MDS_ERR_FULL:
        return JS_ThrowRangeError(ctx, "%s: capacity limit exceeded", who);
    default:
        return JS_ThrowInternalError(ctx, "%s: I/O error", who);
    }
}

typedef struct mds_rt_hook {
    JSRuntime* rt;
    struct mds_rt_hook* next;
} mds_rt_hook_t;

// Async job queue & runtime/reactor teardown cleanup (same pattern as dyna:file)
static _Thread_local mds_async_job_t* mds_active_jobs;
static _Thread_local mds_rt_hook_t* mds_rt_hooks;

static void mds_job_unlink(mds_async_job_t* j)
{
    if (!j->linked)
        return;
    if (j->prev)
        j->prev->next = j->next;
    else
        mds_active_jobs = j->next;
    if (j->next)
        j->next->prev = j->prev;
    j->prev = NULL;
    j->next = NULL;
    j->linked = 0;
}

static void mds_job_free(mds_async_job_t* j)
{
    mds_job_unlink(j);
    if (j->cleanup) {
        j->cleanup(j);
        j->cleanup = NULL;
    }
    free(j);
}

static int mds_js_obj_ensure_locks(mds_js_obj_t* obj)
{
    if (!obj)
        return -1;
    if (obj->locks_init)
        return 0;
    if (pthread_rwlock_init(&obj->io_rwlock, NULL) != 0)
        return -1;
    obj->js_tid = pthread_self();
    obj->locks_init = 1u;
    return 0;
}

void mds_js_guard_acquire_slow(mds_js_obj_t* obj, int write)
{
    if (!obj || !obj->locks_init)
        return;
    if (write) {
        if (obj->js_lock_mode == 2u)
            return;
        if (obj->js_lock_mode == 1u)
            pthread_rwlock_unlock(&obj->io_rwlock);
        pthread_rwlock_wrlock(&obj->io_rwlock);
        obj->js_lock_mode = 2u;
    } else {
        if (obj->js_lock_mode != 0u)
            return;
        pthread_rwlock_rdlock(&obj->io_rwlock);
        obj->js_lock_mode = 1u;
    }
}

void mds_js_guard_release_slow(mds_js_obj_t* obj)
{
    if (!obj || !obj->locks_init || obj->js_lock_mode == 0u)
        return;
    pthread_rwlock_unlock(&obj->io_rwlock);
    obj->js_lock_mode = 0u;
}

static void mds_js_promote_guard_lock(mds_js_obj_t* obj)
{
    if (!obj || !obj->guard_top || obj->js_lock_mode != 0u)
        return;
    int any_w = 0;
    for (mds_js_guard_t* g = obj->guard_top; g; g = g->prev) {
        if (g->is_write) {
            any_w = 1;
            break;
        }
    }
    mds_js_guard_acquire_slow(obj, any_w);
}

static void mds_job_release_pin(JSContext* ctx, JSRuntime* rt, mds_async_job_t* j)
{
    if (j->val_epoch != 0u && j->obj && j->obj->st) {
        mds_store_val_unpin_only(j->obj->st, j->val_epoch);
        j->val_epoch = 0u;
        if (mds_store_val_has_retired(j->obj->st)) {
            MDS_GUARD(sg);
            mds_js_guard_lock_obj(j->obj, 1, &sg);
            mds_store_val_sweep(j->obj->st, 0);
        }
    }
    if (j->job_counted) {
        if (j->obj && j->obj->worker_jobs > 0u)
            j->obj->worker_jobs--;
        if (j->src_obj && j->src_obj != j->obj && j->src_obj->worker_jobs > 0u)
            j->src_obj->worker_jobs--;
        j->job_counted = 0u;
    }
    if (j->res) {
        if (j->res->async_users > 0)
            j->res->async_users--;
        j->res = NULL;
    }
    if (!JS_IsUndefined(j->obj_val)) {
        if (ctx)
            JS_FreeValue(ctx, j->obj_val);
        else
            JS_FreeValueRT(rt, j->obj_val);
        j->obj_val = JS_UNDEFINED;
    }
}

static void mds_job_kill(JSContext* ctx, JSRuntime* rt, mds_async_job_t* j)
{
    // Atomically abort queued jobs (0 -> 3) so overflow-backlog jobs never hang shutdown; wait only if actively running (1)
    int expected = 0;
    if (!atomic_compare_exchange_strong_explicit(&j->work_state, &expected, 3,
            memory_order_acq_rel, memory_order_acquire)) {
        while (atomic_load_explicit(&j->work_state, memory_order_acquire) == 1)
            sched_yield();
    }
    if (!ctx)
        j->ctx = NULL;
    if (j->cleanup) {
        j->cleanup(j);
        j->cleanup = NULL;
    }
    mds_job_release_pin(ctx, rt, j);
    JS_FreeValueRT(rt, j->resolve);
    JS_FreeValueRT(rt, j->reject);
    j->resolve = JS_UNDEFINED;
    j->reject = JS_UNDEFINED;
    j->ctx = NULL;
    j->dead = 1;
    if (j->held) {
        j->held = 0;
        dyn_net_reactor_release_rt(rt);
    }
}

static void mds_rt_sweep(JSContext* ctx, JSRuntime* rt, void* opaque)
{
    mds_rt_hook_t* h = (mds_rt_hook_t*)opaque;
    for (mds_async_job_t* j = mds_active_jobs; j; j = j->next) {
        if (j->rt == rt && !j->dead)
            mds_job_kill(ctx, rt, j);
    }
    for (mds_rt_hook_t** pp = &mds_rt_hooks; *pp; pp = &(*pp)->next) {
        if (*pp == h) {
            *pp = h->next;
            break;
        }
    }
    free(h);
    dyn_net_reactor_weak_drop(rt);
}

static int mds_rt_arm(JSRuntime* rt)
{
    for (mds_rt_hook_t* h = mds_rt_hooks; h; h = h->next) {
        if (h->rt == rt)
            return 0;
    }
    mds_rt_hook_t* h = (mds_rt_hook_t*)malloc(sizeof(*h));
    if (!h)
        return -1;
    h->rt = rt;
    if (JS_AddShutdownSweep(rt, mds_rt_sweep, h) < 0) {
        free(h);
        return -1;
    }
    h->next = mds_rt_hooks;
    mds_rt_hooks = h;
    dyn_net_reactor_weak_hold();
    return 0;
}

static void mds_jobs_reap(void)
{
    while (mds_active_jobs) {
        mds_async_job_t* j = mds_active_jobs;
        mds_active_jobs = j->next;
        if (mds_active_jobs)
            mds_active_jobs->prev = NULL;
        j->prev = NULL;
        j->next = NULL;
        j->linked = 0;
        if (!j->dead)
            mds_job_kill(j->ctx, j->rt, j);
        free(j);
    }
}

static void mds_job_work_trampoline(void* arg)
{
    mds_async_job_t* j = (mds_async_job_t*)arg;
    int expected = 0;
    if (!atomic_compare_exchange_strong_explicit(&j->work_state, &expected, 1,
            memory_order_acq_rel, memory_order_acquire))
        return;
    mds_js_obj_t* obj = j->obj;
    mds_js_obj_t* src = (j->src_obj && j->src_obj != obj) ? j->src_obj : NULL;
    int on_js = (obj && obj->locks_init && pthread_equal(pthread_self(), obj->js_tid));
    if (!on_js && obj && obj->locks_init) {
        if (src && src->locks_init) {
            if ((uintptr_t)obj < (uintptr_t)src) {
                if (j->write_lock)
                    pthread_rwlock_wrlock(&obj->io_rwlock);
                else
                    pthread_rwlock_rdlock(&obj->io_rwlock);
                pthread_rwlock_rdlock(&src->io_rwlock);
            } else {
                pthread_rwlock_rdlock(&src->io_rwlock);
                if (j->write_lock)
                    pthread_rwlock_wrlock(&obj->io_rwlock);
                else
                    pthread_rwlock_rdlock(&obj->io_rwlock);
            }
        } else {
            if (j->write_lock)
                pthread_rwlock_wrlock(&obj->io_rwlock);
            else
                pthread_rwlock_rdlock(&obj->io_rwlock);
        }
    }
    if (j->work)
        j->work(j);
    if (!on_js && obj && obj->locks_init) {
        if (src && src->locks_init)
            pthread_rwlock_unlock(&src->io_rwlock);
        pthread_rwlock_unlock(&obj->io_rwlock);
    }
    atomic_store_explicit(&j->work_state, 2, memory_order_release);
}

static void mds_reject_current_exc(JSContext* ctx, JSValueConst reject_fn)
{
    if (JS_HasUncatchableException(ctx))
        return;
    JSValue exc = JS_GetException(ctx);
    JSValue r = JS_Call(ctx, reject_fn, JS_UNDEFINED, 1, (JSValueConst*)&exc);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, exc);
}

static void mds_job_done_trampoline(void* arg)
{
    mds_async_job_t* j = (mds_async_job_t*)arg;
    if (j->dead) {
        mds_job_free(j);
        return;
    }
    JSContext* ctx = j->ctx;
    JSRuntime* rt = j->rt;
    int held = j->held;
    j->held = 0;
    mds_job_unlink(j);

    // Keep resource locked & alive throughout finish() and cleanup() so dropped handles cannot dispose j->obj->st
    JSValue val = JS_UNDEFINED;
    int failed = 0;
    if (j->err != MDS_OK) {
        (void)mds_js_throw(ctx, j->err, "mmapds");
        failed = 1;
    } else if (j->finish) {
        MDS_GUARD(fg);
        if (j->obj)
            mds_js_guard_lock_obj(j->obj, 0, &fg);
        val = j->finish(ctx, j);
        if (JS_IsException(val))
            failed = 1;
    }
    if (j->cleanup) {
        j->cleanup(j);
        j->cleanup = NULL;
    }
    mds_job_release_pin(ctx, rt, j);
    if (failed) {
        mds_reject_current_exc(ctx, j->reject);
    } else {
        JSValue r = JS_Call(ctx, j->resolve, JS_UNDEFINED, 1, (JSValueConst*)&val);
        JS_FreeValue(ctx, r);
        JS_FreeValue(ctx, val);
    }
    JS_FreeValue(ctx, j->resolve);
    JS_FreeValue(ctx, j->reject);
    mds_job_free(j);
    if (held)
        dyn_net_reactor_release_rt(rt);
}

JSValue mds_js_submit_job2(JSContext* ctx, JSValueConst this_val, JSClassID class_id, int write_lock,
    mds_js_obj_t* src_obj, mds_job_work_fn work, mds_job_finish_fn finish, mds_job_free_fn cleanup,
    void* udata, const char* who)
{
    DynResource* r = dyn_res_get(ctx, this_val, class_id);
    if (!r || (write_lock ? dyn_res_check_write(ctx, r, who) < 0 : dyn_res_check_read(ctx, r, who) < 0)) {
        if (cleanup) {
            mds_async_job_t tmp = { 0 };
            tmp.ctx = ctx;
            tmp.rt = JS_GetRuntime(ctx);
            tmp.udata = udata;
            cleanup(&tmp);
        }
        return JS_EXCEPTION;
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)r->native;
    if (!obj || !obj->st) {
        if (cleanup) {
            mds_async_job_t tmp = { 0 };
            tmp.ctx = ctx;
            tmp.rt = JS_GetRuntime(ctx);
            tmp.udata = udata;
            cleanup(&tmp);
        }
        return mds_js_throw(ctx, MDS_ERR_CLOSED, who);
    }
    if (mds_js_obj_ensure_locks(obj) < 0 || (src_obj && src_obj != obj && mds_js_obj_ensure_locks(src_obj) < 0)) {
        if (cleanup) {
            mds_async_job_t tmp = { 0 };
            tmp.ctx = ctx;
            tmp.rt = JS_GetRuntime(ctx);
            tmp.udata = udata;
            cleanup(&tmp);
        }
        return JS_ThrowOutOfMemory(ctx);
    }

    mds_async_job_t* j = (mds_async_job_t*)calloc(1, sizeof(*j));
    if (!j) {
        if (cleanup) {
            mds_async_job_t tmp = { 0 };
            tmp.ctx = ctx;
            tmp.rt = JS_GetRuntime(ctx);
            tmp.udata = udata;
            cleanup(&tmp);
        }
        return JS_ThrowOutOfMemory(ctx);
    }
    j->ctx = ctx;
    j->rt = JS_GetRuntime(ctx);
    j->obj = obj;
    j->src_obj = src_obj;
    j->obj_val = JS_UNDEFINED;
    j->write_lock = (uint8_t)(write_lock != 0);
    j->work = work;
    j->finish = finish;
    j->cleanup = cleanup;
    j->udata = udata;

    JSValue funcs[2];
    JSValue promise = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(promise)) {
        mds_job_free(j);
        return promise;
    }
    j->resolve = funcs[0];
    j->reject = funcs[1];

    j->aio = dyn_net_reactor_acquire(ctx);
    if (!j->aio || mds_rt_arm(j->rt) < 0 || dyn_net_on_reactor_free(mds_jobs_reap) != 0) {
        if (j->aio)
            dyn_net_reactor_release_rt(j->rt);
        JS_FreeValue(ctx, j->resolve);
        JS_FreeValue(ctx, j->reject);
        JS_FreeValue(ctx, promise);
        mds_job_free(j);
        return JS_ThrowInternalError(ctx, "%s: async pool unavailable", who);
    }

    // Promote heap-backed slab 0 before the very first async job on this store
    if (obj->worker_jobs == 0u)
        (void)mds_store_promote_if_heap(obj->st);
    if (src_obj && src_obj != obj && src_obj->worker_jobs == 0u && src_obj->st)
        (void)mds_store_promote_if_heap(src_obj->st);

    // If an active sync guard on the JS thread is open (e.g. getter or helper), acquire io_rwlock before queueing
    mds_js_promote_guard_lock(obj);
    if (src_obj && src_obj != obj)
        mds_js_promote_guard_lock(src_obj);

    j->res = r;
    r->async_users++;
    j->obj_val = JS_DupValue(ctx, this_val);
    atomic_init(&j->work_state, 0);
    j->val_epoch = mds_store_val_pin(obj->st);

    obj->worker_jobs++;
    if (src_obj && src_obj != obj)
        src_obj->worker_jobs++;
    j->job_counted = 1u;

    j->held = 1;
    j->linked = 1;
    j->next = mds_active_jobs;
    if (mds_active_jobs)
        mds_active_jobs->prev = j;
    mds_active_jobs = j;

    if (dyn_aio_offload(j->aio, mds_job_work_trampoline, mds_job_done_trampoline, j) < 0) {
        atomic_store_explicit(&j->work_state, 2, memory_order_release);
        j->err = MDS_ERR_IO;
        mds_job_done_trampoline(j);
    }
    return promise;
}

JSValue mds_js_submit_job(JSContext* ctx, JSValueConst this_val, JSClassID class_id, int write_lock,
    mds_job_work_fn work, mds_job_finish_fn finish, mds_job_free_fn cleanup, void* udata, const char* who)
{
    return mds_js_submit_job2(ctx, this_val, class_id, write_lock, NULL, work, finish, cleanup, udata, who);
}

typedef struct {
    mds_js_obj_t* obj;
    DynResource* res;
    JSValue obj_val;
    int full;
} mds_persist_fiber_t;

static JSValue mds_persist_fiber_entry(JSContext* ctx, void* arg)
{
    mds_persist_fiber_t* pf = (mds_persist_fiber_t*)arg;
    mds_persist_plan_t plan;
    mds_persist_plan_init(&plan);
    int rc = MDS_OK;

    if (!pf->obj->st) {
        rc = MDS_ERR_CLOSED;
    } else {
        MDS_GUARD(g1);
        mds_js_guard_lock_obj(pf->obj, 1, &g1);
        rc = mds_store_persist_prep(pf->obj->st, &plan);
    }
    if (rc == MDS_OK)
        rc = DYN_OFFLOAD_IO(mds_store_persist_sync_data(&plan, pf->full));
    if (rc == MDS_OK && pf->obj->st) {
        MDS_GUARD(g2);
        mds_js_guard_lock_obj(pf->obj, 1, &g2);
        rc = mds_store_persist_commit_meta(&plan, pf->full, NULL);
    }
    if (rc == MDS_OK)
        rc = DYN_OFFLOAD_IO(mds_store_persist_sync_meta(&plan, pf->full));
    mds_persist_plan_free(&plan);

    if (pf->res && pf->res->async_users > 0)
        pf->res->async_users--;
    JS_FreeValue(ctx, pf->obj_val);
    free(pf);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "persist");
    return JS_UNDEFINED;
}

static void mds_free_udata(mds_async_job_t* j)
{
    free(j->udata);
    j->udata = NULL;
}

JSValue mds_js_common_persist(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv,
    JSClassID class_id, const char* who)
{
    int full = 0;
    if (argc > 0 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        static const char* const persist_keys[] = { "full" };
        if (!JS_IsObject(argv[0]) || JS_IsArray(ctx, argv[0]))
            return JS_ThrowTypeError(ctx, "%s: options must be an object", who);
        if (dyn_opts_strict(ctx, argv[0], persist_keys, 1) < 0)
            return JS_EXCEPTION;
        JSValue fv = JS_GetPropertyStr(ctx, argv[0], "full");
        if (JS_IsException(fv))
            return fv;
        if (!JS_IsUndefined(fv)) {
            if (!JS_IsBool(fv)) {
                JS_FreeValue(ctx, fv);
                return JS_ThrowTypeError(ctx, "%s: full must be a boolean", who);
            }
            full = JS_ToBool(ctx, fv);
        }
        JS_FreeValue(ctx, fv);
    }
    DynResource* r = dyn_res_get(ctx, this_val, class_id);
    if (!r)
        return JS_EXCEPTION;
    mds_js_obj_t* obj = (mds_js_obj_t*)r->native;
    if (!obj || !obj->st)
        return mds_js_throw(ctx, MDS_ERR_CLOSED, who);
    mds_persist_fiber_t* pf = (mds_persist_fiber_t*)calloc(1, sizeof(*pf));
    if (!pf)
        return JS_ThrowOutOfMemory(ctx);
    pf->obj = obj;
    pf->res = r;
    pf->obj_val = JS_DupValue(ctx, this_val);
    pf->full = full;
    r->async_users++;
    JSValue p = dyn_fiber_start(ctx, mds_persist_fiber_entry, pf);
    if (JS_IsException(p)) {
        if (r->async_users > 0)
            r->async_users--;
        JS_FreeValue(ctx, pf->obj_val);
        free(pf);
    }
    return p;
}

static void mds_verify_work(mds_async_job_t* j)
{
    int rc = mds_store_verify(j->obj->st);
    int* ok = (int*)j->udata;
    if (rc == MDS_OK) {
        *ok = 1;
        j->err = MDS_OK;
    } else if (rc == MDS_ERR_CORRUPT || rc == MDS_ERR_DIRTY) {
        *ok = 0;
        j->err = MDS_OK;
    } else {
        j->err = rc;
    }
}

static JSValue mds_verify_finish(JSContext* ctx, mds_async_job_t* j)
{
    (void)ctx;
    int* ok = (int*)j->udata;
    return (ok && *ok) ? JS_TRUE : JS_FALSE;
}

JSValue mds_js_common_verify(JSContext* ctx, JSValueConst this_val, JSClassID class_id, const char* who)
{
    int* ok = (int*)calloc(1, sizeof(int));
    if (!ok)
        return JS_ThrowOutOfMemory(ctx);
    return mds_js_submit_job(ctx, this_val, class_id, 0, mds_verify_work, mds_verify_finish, mds_free_udata, ok, who);
}

static void mds_evict_work(mds_async_job_t* j)
{
    mds_store_evict_cold(j->obj->st);
    j->err = MDS_OK;
}

JSValue mds_js_common_evict_cold(JSContext* ctx, JSValueConst this_val, JSClassID class_id, const char* who)
{
    return mds_js_submit_job(ctx, this_val, class_id, 0, mds_evict_work, NULL, NULL, NULL, who);
}

static void mds_compact_work(mds_async_job_t* j)
{
    j->err = mds_store_compact(j->obj->st);
}

JSValue mds_js_common_compact(JSContext* ctx, JSValueConst this_val, JSClassID class_id, const char* who)
{
    return mds_js_submit_job(ctx, this_val, class_id, 1, mds_compact_work, NULL, NULL, NULL, who);
}

JSValue mds_js_common_stats(JSContext* ctx, JSValueConst this_val, JSClassID class_id, const char* who)
{
    MDS_GET_OBJ(obj, ctx, this_val, class_id, 0, who);
    if (!obj)
        return JS_EXCEPTION;
    mds_stats_t s;
    mds_store_stats(obj->st, &s);
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    JS_DefinePropertyValueStr(ctx, o, "partitionSize", JS_NewInt64(ctx, (int64_t)s.partition_size), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "maxResidentBytes", JS_NewInt64(ctx, (int64_t)s.max_resident_bytes), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "partCount", JS_NewInt64(ctx, (int64_t)s.part_count), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "liveParts", JS_NewInt64(ctx, (int64_t)s.live_parts), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "dirtyParts", JS_NewInt64(ctx, (int64_t)s.dirty_parts), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "slabCount", JS_NewInt64(ctx, (int64_t)s.slab_count), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "mappedSlabs", JS_NewInt64(ctx, (int64_t)s.mapped_slabs), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "mappedBytes", JS_NewInt64(ctx, (int64_t)s.mapped_bytes), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "residentBytes", JS_NewInt64(ctx, (int64_t)s.resident_bytes), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "diskBytes", JS_NewInt64(ctx, (int64_t)s.disk_bytes), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "bgHints", JS_NewInt64(ctx, (int64_t)s.bg_hints), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "persistCount", JS_NewInt64(ctx, (int64_t)s.persist_count), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "isDisk", s.is_disk ? JS_TRUE : JS_FALSE, JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "readOnly", s.read_only ? JS_TRUE : JS_FALSE, JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "usingMmap", s.using_mmap ? JS_TRUE : JS_FALSE, JS_PROP_C_W_E);
    return o;
}

void mds_js_common_dispose(void* native)
{
    mds_js_obj_t* obj = (mds_js_obj_t*)native;
    if (!obj)
        return;
    if (obj->st) {
        (void)mds_store_close(obj->st);
        obj->st = NULL;
    }
    if (obj->locks_init) {
        pthread_rwlock_destroy(&obj->io_rwlock);
        obj->locks_init = 0u;
    }
    free(obj);
}

int mds_js_parse_seed(JSContext* ctx, JSValueConst opt_val, uint64_t* out_seed, const char* who)
{
    *out_seed = mds_sketch_random_seed();
    if (JS_IsUndefined(opt_val) || JS_IsNull(opt_val))
        return 0;
    if (!JS_IsObject(opt_val))
        return 0;
    JSValue sv = JS_GetPropertyStr(ctx, opt_val, "seed");
    if (JS_IsException(sv))
        return -1;
    if (JS_IsUndefined(sv)) {
        JS_FreeValue(ctx, sv);
        return 0;
    }
    if (JS_IsBigInt(ctx, sv)) {
        int64_t iv = 0;
        if (JS_ToBigInt64(ctx, &iv, sv) < 0) {
            JS_FreeValue(ctx, sv);
            JS_ThrowRangeError(ctx, "%s: seed bigint out of uint64 range", who);
            return -1;
        }
        uint64_t u = (uint64_t)iv;
        JSValue back = JS_NewBigUint64(ctx, u);
        int eq = !JS_IsException(back) && JS_StrictEq(ctx, back, sv);
        JS_FreeValue(ctx, back);
        JS_FreeValue(ctx, sv);
        if (!eq) {
            JS_ThrowRangeError(ctx, "%s: seed bigint must be in [0, 2^64-1]", who);
            return -1;
        }
        *out_seed = u;
        return 0;
    }
    if (JS_IsNumber(sv)) {
        double d = 0.0;
        if (JS_ToFloat64(ctx, &d, sv) < 0 || !isfinite(d) || d != floor(d) || d < 0.0 || d > 9007199254740991.0) {
            JS_FreeValue(ctx, sv);
            JS_ThrowRangeError(ctx, "%s: seed must be an integer in [0, 2^53-1]", who);
            return -1;
        }
        JS_FreeValue(ctx, sv);
        *out_seed = (uint64_t)d;
        return 0;
    }
    JS_FreeValue(ctx, sv);
    JS_ThrowTypeError(ctx, "%s: seed must be a number or bigint", who);
    return -1;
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
        if (JS_GetViewInfo(ctx, val, &ab, &off, &blen, &type) > 0) {
            if ((type == JS_TYPED_ARRAY_UINT32 || type == JS_TYPED_ARRAY_INT32) && !JS_IsSharedArrayBuffer(ab)) {
                size_t total = 0;
                uint8_t* p = JS_GetArrayBuffer(ctx, &total, ab);
                JS_FreeValue(ctx, ab);
                if ((!p && blen > 0.0) || off + blen > (double)total) {
                    JS_ThrowTypeError(ctx, "%s: invalid TypedArray", who);
                    return -1;
                }
                size_t n = (size_t)blen / 4u;
                if (n == 0)
                    return 0;
                if (!p) {
                    JS_ThrowTypeError(ctx, "%s: invalid TypedArray", who);
                    return -1;
                }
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
        if (JS_GetViewInfo(ctx, val, &ab, &off, &blen, &type) > 0) {
            if (type == JS_TYPED_ARRAY_FLOAT64 && !JS_IsSharedArrayBuffer(ab)) {
                size_t total = 0;
                uint8_t* p = JS_GetArrayBuffer(ctx, &total, ab);
                JS_FreeValue(ctx, ab);
                if ((!p && blen > 0.0) || off + blen > (double)total) {
                    JS_ThrowTypeError(ctx, "%s: invalid Float64Array", who);
                    return -1;
                }
                size_t n = (size_t)blen / 8u;
                if (n == 0)
                    return 0;
                if (!p) {
                    JS_ThrowTypeError(ctx, "%s: invalid Float64Array", who);
                    return -1;
                }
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

mds_js_obj_t* mds_js_get_obj_guarded(JSContext* ctx, JSValueConst tv, JSClassID cid, int write, const char* who,
    mds_js_guard_t* guard)
{
    DynResource* r = dyn_res_get(ctx, tv, cid);
    if (!r)
        return NULL;
    if (write ? dyn_res_check_write(ctx, r, who) < 0 : dyn_res_check_read(ctx, r, who) < 0)
        return NULL;
    mds_js_obj_t* obj = (mds_js_obj_t*)r->native;
    if (!obj || !obj->st) {
        (void)mds_js_throw(ctx, MDS_ERR_CLOSED, who);
        return NULL;
    }
    mds_js_guard_lock_obj(obj, write, guard);
    dyn_res_hold(ctx, r);
    return obj;
}

static int mds_js_validate_open(mds_store_t* st, mds_kind_t kind)
{
    const void* raw = mds_store_smeta_const(st);
    uint32_t magic = 0u;
    memcpy(&magic, raw, sizeof(magic));
    switch (kind) {
    case MDS_KIND_BLOOM: {
        const mds_bloom_smeta_t* sm = (const mds_bloom_smeta_t*)raw;
        return (sm->magic == MDS_BLOOM_MAGIC && sm->bits > 0u && sm->hashes > 0u && sm->hashes <= 32u)
            ? MDS_OK : MDS_ERR_CORRUPT;
    }
    case MDS_KIND_CMS: {
        const mds_cms_smeta_t* sm = (const mds_cms_smeta_t*)raw;
        return (sm->magic == MDS_CMS_MAGIC && sm->width > 0u && sm->depth > 0u && sm->depth <= 64u)
            ? MDS_OK : MDS_ERR_CORRUPT;
    }
    case MDS_KIND_HLL: {
        const mds_hll_smeta_t* sm = (const mds_hll_smeta_t*)raw;
        return (sm->magic == MDS_HLL_MAGIC && sm->precision >= 4u && sm->precision <= 18u)
            ? MDS_OK : MDS_ERR_CORRUPT;
    }
    case MDS_KIND_CUCKOO: {
        const mds_cuckoo_smeta_t* sm = (const mds_cuckoo_smeta_t*)raw;
        return (sm->magic == MDS_CUCKOO_MAGIC && sm->num_buckets > 0u && mds_is_pow2_u32(sm->num_buckets))
            ? MDS_OK : MDS_ERR_CORRUPT;
    }
    case MDS_KIND_BITSET:
        return (magic == MDS_BITSET_MAGIC) ? MDS_OK : MDS_ERR_CORRUPT;
    case MDS_KIND_FENWICK:
        return (magic == MDS_FENWICK_MAGIC) ? MDS_OK : MDS_ERR_CORRUPT;
    case MDS_KIND_SEGTREE: {
        const mds_segtree_smeta_t* sm = (const mds_segtree_smeta_t*)raw;
        return (sm->magic == MDS_SEGTREE_MAGIC && sm->num_levels <= MDS_SEG_MAX_LEVELS) ? MDS_OK : MDS_ERR_CORRUPT;
    }
    case MDS_KIND_UNIONFIND:
        return (magic == MDS_UF_MAGIC) ? MDS_OK : MDS_ERR_CORRUPT;
    case MDS_KIND_CSRGRAPH:
        return (magic == MDS_CSR_MAGIC) ? MDS_OK : MDS_ERR_CORRUPT;
    case MDS_KIND_BKDTREE: {
        const mds_bkd_smeta_t* sm = (const mds_bkd_smeta_t*)raw;
        return (sm->magic == MDS_BKD_MAGIC && sm->dims > 0u && sm->dims <= MDS_BKD_MAX_DIMS && sm->leaf_size > 0u)
            ? MDS_OK : MDS_ERR_CORRUPT;
    }
    case MDS_KIND_KDTREE: {
        const mds_kd_smeta_t* sm = (const mds_kd_smeta_t*)raw;
        return (sm->magic == MDS_KD_MAGIC && sm->dims > 0u && sm->dims <= MDS_KD_MAX_DIMS) ? MDS_OK : MDS_ERR_CORRUPT;
    }
    case MDS_KIND_SUFFIXARRAY: {
        const mds_sa_smeta_t* sm = (const mds_sa_smeta_t*)raw;
        return (sm->magic == MDS_SA_MAGIC && sm->bk <= 2u) ? MDS_OK : MDS_ERR_CORRUPT;
    }
    case MDS_KIND_RSTARTREE: {
        const mds_rstar_smeta_t* sm = (const mds_rstar_smeta_t*)raw;
        return (sm->magic == MDS_RSTAR_MAGIC && sm->dims >= 2u && sm->dims <= MDS_RSTAR_MAX_DIMS)
            ? MDS_OK : MDS_ERR_CORRUPT;
    }
    case MDS_KIND_RANGESET:
    case MDS_KIND_BTREE:
    case MDS_KIND_SORTEDSET:
    case MDS_KIND_SORTEDMAP:
    case MDS_KIND_RANGEMAP:
    case MDS_KIND_XARRAY:
        return (magic == MDS_BPT_MAGIC) ? MDS_OK : MDS_ERR_CORRUPT;
    case MDS_KIND_ORDEREDMAP:
        return (magic == MDS_SBPT_MAGIC) ? MDS_OK : MDS_ERR_CORRUPT;
    case MDS_KIND_RBTREE:
    case MDS_KIND_WBTREE:
    case MDS_KIND_SKIPLIST:
        return (magic == MDS_BPT_MAGIC || magic == MDS_SBPT_MAGIC) ? MDS_OK : MDS_ERR_CORRUPT;
    case MDS_KIND_TDIGEST:
        return (magic == MDS_TDIGEST_MAGIC) ? MDS_OK : MDS_ERR_CORRUPT;
    case MDS_KIND_INTERVALTREE:
        return (magic == MDS_IVT_MAGIC) ? MDS_OK : MDS_ERR_CORRUPT;
    case MDS_KIND_ZSET: {
        const mds_zset_smeta_t* sm = (const mds_zset_smeta_t*)raw;
        return (sm->magic == MDS_ZSET_MAGIC && sm->hash_cap > 0u && mds_is_pow2_u32(sm->hash_cap) && sm->hash_epp > 0u)
            ? MDS_OK : MDS_ERR_CORRUPT;
    }
    case MDS_KIND_LRU: {
        const mds_lru_smeta_t* sm = (const mds_lru_smeta_t*)raw;
        return (sm->magic == MDS_LRU_MAGIC && sm->capacity > 0u && sm->node_epp > 0u && sm->hash_epp > 0u
                && sm->hash_cap > 0u && mds_is_pow2_u32(sm->hash_cap))
            ? MDS_OK : MDS_ERR_CORRUPT;
    }
    case MDS_KIND_MULTISET:
    case MDS_KIND_MULTIMAP:
    case MDS_KIND_BIMAP:
    case MDS_KIND_TABLE:
        return mds_ehash_verify(st);
    case MDS_KIND_CONSISTENTHASH:
        return (magic == MDS_CH_MAGIC) ? MDS_OK : MDS_ERR_CORRUPT;
    case MDS_KIND_TOPK: {
        const mds_topk_smeta_t* sm = (const mds_topk_smeta_t*)raw;
        return (sm->magic == MDS_TOPK_MAGIC && sm->hash_cap > 0u && mds_is_pow2_u32(sm->hash_cap))
            ? MDS_OK : MDS_ERR_CORRUPT;
    }
    case MDS_KIND_DEQUE:
        return (magic == MDS_DEQ_MAGIC) ? MDS_OK : MDS_ERR_CORRUPT;
    case MDS_KIND_RINGBUFFER:
        return (magic == MDS_RING_MAGIC) ? MDS_OK : MDS_ERR_CORRUPT;
    case MDS_KIND_LIST:
        return (magic == MDS_LIST_MAGIC) ? MDS_OK : MDS_ERR_CORRUPT;
    case MDS_KIND_HEAP:
        return (magic == MDS_HEAP_MAGIC) ? MDS_OK : MDS_ERR_CORRUPT;
    case MDS_KIND_MINMAXHEAP:
        return (magic == MDS_MMH_MAGIC) ? MDS_OK : MDS_ERR_CORRUPT;
    case MDS_KIND_INDEXEDHEAP:
        return (magic == MDS_IXH_MAGIC) ? MDS_OK : MDS_ERR_CORRUPT;
    case MDS_KIND_ROARING:
        return (magic == MDS_ROAR_MAGIC) ? MDS_OK : MDS_ERR_CORRUPT;
    case MDS_KIND_GRAPH:
        return (magic == MDS_GRAPH_MAGIC) ? MDS_OK : MDS_ERR_CORRUPT;
    case MDS_KIND_TRIE:
    case MDS_KIND_PATRICIA:
        return (magic == MDS_TRIE_MAGIC) ? MDS_OK : MDS_ERR_CORRUPT;
    case MDS_KIND_INTERNER: {
        const mds_intern_smeta_t* sm = (const mds_intern_smeta_t*)raw;
        return (sm->magic == MDS_INTERN_MAGIC && sm->hash_cap > 0u && mds_is_pow2_u32(sm->hash_cap))
            ? MDS_OK : MDS_ERR_CORRUPT;
    }
    case MDS_KIND_INVERTEDINDEX:
        return (magic == MDS_INV_MAGIC) ? MDS_OK : MDS_ERR_CORRUPT;
    case MDS_KIND_SYNTAXTREE:
        return mds_ast_validate_open(st);
    case MDS_KIND_NONE:
    case MDS_KIND_DOC_STORE:
    case MDS_KIND_DOC_ID:
    case MDS_KIND_DOC_INDEX:
    case MDS_KIND_DOC_VEC:
    case MDS_KIND_DOC_FTS:
    case MDS_KIND_MAX:
    default:
        return MDS_OK;
    }
}

JSValue mds_js_open_common(JSContext* ctx, int argc, JSValueConst* argv, mds_kind_t kind, JSClassID cid, const char* who)
{
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "%s: path required", who);
    size_t plen = 0;
    const char* pstr = dyn_path_borrow(ctx, argv[0], who, &plen);
    if (!pstr)
        return JS_EXCEPTION;
    if (plen == 0)
        return JS_ThrowTypeError(ctx, "%s: path must not be empty", who);
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc > 1 && mds_js_parse_opts(ctx, argv[1], pstr, &opts, &ph, &pv, who) < 0)
        return JS_EXCEPTION;
    if (argc == 1) {
        memset(&opts, 0, sizeof(opts));
        opts.path = pstr;
    }
    mds_store_t* st = NULL;
    int rc = mds_store_open(kind, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, who);
    rc = mds_js_validate_open(st, kind);
    if (rc != MDS_OK) {
        (void)mds_store_close(st);
        return mds_js_throw(ctx, rc, who);
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)mds_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->kind = kind;
    return dyn_res_wrap(ctx, JS_UNDEFINED, cid, obj, mds_js_common_dispose);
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
