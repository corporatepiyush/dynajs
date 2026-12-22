#include "dyna-arg.h"

#ifdef CONFIG_NATIVE_MODULES

#include <math.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "core/dyn-harden.h"
#include "core/dyn-sat.h"

static const char* arg_kind(JSContext* ctx, JSValueConst v)
{
    if (JS_IsUndefined(v))
        return "undefined";
    if (JS_IsNull(v))
        return "null";
    if (JS_IsBool(v))
        return "a boolean";
    if (JS_IsNumber(v))
        return "a number";
    if (JS_IsBigInt(ctx, v))
        return "a bigint";
    if (JS_IsString(v))
        return "a string";
    if (JS_IsSymbol(v))
        return "a symbol";
    if (JS_IsFunction(ctx, v))
        return "a function";
    if (JS_IsSharedArrayBuffer(v))
        return "a SharedArrayBuffer";
    if (JS_GetBufferKind(v) == JS_BUFFER_KIND_VIEW) {
        size_t off, len, bpe;
        JSValue ab = JS_GetArrayBufferView(ctx, v, &off, &len, &bpe);
        if (JS_IsException(ab)) {
            JS_FreeValue(ctx, JS_GetException(ctx));
            return "a detached view";
        }
        if (JS_IsSharedArrayBuffer(ab)) {
            JS_FreeValue(ctx, ab);
            return "a view over a SharedArrayBuffer";
        }
        JS_FreeValue(ctx, ab);
        return bpe == 1 ? "a byte view" : "a typed array of wider elements (reinterpret with new Uint8Array(v.buffer, v.byteOffset, v.byteLength))";
    }
    return "an object";
}

static void __attribute__((format(printf, 5, 6)))
arg_fail(JSContext* ctx, int range, const char* fn, const char* param, const char* fmt, ...)
{
    char detail[512], name[64];
    const char* active = NULL;
    JSValue nm = JS_UNDEFINED;
    va_list ap;

    name[0] = 0;
    if (strncmp(fn, "dyna:", 5) == 0) {
        nm = JS_GetPropertyStr(ctx, JS_GetActiveFunction(ctx), "name");
        if (JS_IsException(nm))
            return;
        active = JS_IsString(nm) ? JS_ToCString(ctx, nm) : NULL;
        if (active && active[0])
            snprintf(name, sizeof name, " %s", active);
        if (active)
            JS_FreeCString(ctx, active);
        JS_FreeValue(ctx, nm);
    }
    va_start(ap, fmt);
    vsnprintf(detail, sizeof detail, fmt, ap);
    va_end(ap);
    if (range)
        JS_ThrowRangeError(ctx, "%s%s: %s%s", fn, name, param, detail);
    else
        JS_ThrowTypeError(ctx, "%s%s: %s%s", fn, name, param, detail);
}

static int arg_bytes_fail(JSContext* ctx, JSValueConst v, unsigned accept, const char* fn, const char* param)
{
    const char* want = (accept & DYN_ARG_VIEWANY) ? "a typed array, DataView or ArrayBuffer"
                                                  : (accept & DYN_ARG_STR) ? "a string or a byte view (Uint8Array, Int8Array, Uint8ClampedArray, DataView, ArrayBuffer)"
                                                                           : "a byte view (Uint8Array, Int8Array, Uint8ClampedArray, DataView, ArrayBuffer)";
    arg_fail(ctx, 0, fn, param, " must be %s, got %s", want, arg_kind(ctx, v));
    return -1;
}

int dyn_arg_bytes(JSContext* ctx, JSValueConst v, unsigned accept, const char* fn, const char* param,
    const uint8_t** pdata, size_t* plen, const char** powned)
{
    *powned = NULL;
    if (JS_IsString(v)) {
        size_t n;
        const char* s;
        if (!(accept & DYN_ARG_STR))
            return arg_bytes_fail(ctx, v, accept, fn, param);
        s = JS_ToCStringLen(ctx, &n, v);
        if (!s)
            return -1;
        *powned = s;
        *pdata = (const uint8_t*)s;
        *plen = n;
        return 0;
    }
    if (JS_GetBufferKind(v) == JS_BUFFER_KIND_VIEW) {
        size_t off, len, bpe, ab_size;
        JSValue ab;
        uint8_t* base;
        ab = JS_GetArrayBufferView(ctx, v, &off, &len, &bpe);
        if (JS_IsException(ab))
            return -1;
        if (!((accept & DYN_ARG_VIEWANY) || ((accept & DYN_ARG_VIEW8) && bpe == 1))
            || (!(accept & DYN_ARG_SAB) && JS_IsSharedArrayBuffer(ab))) {
            JS_FreeValue(ctx, ab);
            return arg_bytes_fail(ctx, v, accept, fn, param);
        }
        base = JS_GetArrayBuffer(ctx, &ab_size, ab);
        JS_FreeValue(ctx, ab);
        if (!base)
            return -1;
        if (off > ab_size || len > ab_size - off) {
            arg_fail(ctx, 1, fn, param, ": typed array out of bounds");
            return -1;
        }
        *pdata = base + off;
        *plen = len;
        return 0;
    }
    if (JS_GetBufferKind(v) == JS_BUFFER_KIND_BUFFER) {
        size_t n;
        uint8_t* p;
        int shared = JS_IsSharedArrayBuffer(v);
        if (!(accept & (shared ? DYN_ARG_SAB : DYN_ARG_BUF)))
            return arg_bytes_fail(ctx, v, accept, fn, param);
        p = JS_GetArrayBuffer(ctx, &n, v);
        if (!p)
            return -1;
        *pdata = p;
        *plen = n;
        return 0;
    }
    return arg_bytes_fail(ctx, v, accept, fn, param);
}

const uint8_t* dyn_arg_raw(JSContext* ctx, JSValueConst v, const char* fn, const char* param, size_t* plen)
{
    const uint8_t* p;
    const char* owned;
    if (JS_GetBufferKind(v) == JS_BUFFER_KIND_NONE)
        return NULL;
    if (dyn_arg_bytes(ctx, v, DYN_ARG_RAWBYTES, fn, param, &p, plen, &owned))
        return NULL;
    return p;
}

int dyn_arg_bytes_w(JSContext* ctx, JSValueConst v, const char* fn, const char* param, uint8_t** pdata, size_t* plen)
{
    const uint8_t* p;
    const char* owned;
    if (dyn_arg_bytes(ctx, v, DYN_ARG_VIEWANY, fn, param, &p, plen, &owned))
        return -1;
    if (JS_CheckWritableBuffer(ctx, v) < 0)
        return -1;
    *pdata = (uint8_t*)(uintptr_t)p;
    return 0;
}

int dyn_arg_bytes_w_len(JSContext* ctx, JSValueConst v, const char* fn, const char* param, size_t* plen)
{
    size_t off, len, bpe;
    JSValue ab;
    int shared;
    if (JS_GetBufferKind(v) != JS_BUFFER_KIND_VIEW) {
        arg_fail(ctx, 0, fn, param, " must be a typed array or DataView, got %s", arg_kind(ctx, v));
        return -1;
    }
    ab = JS_GetArrayBufferView(ctx, v, &off, &len, &bpe);
    if (JS_IsException(ab))
        return -1;
    shared = JS_IsSharedArrayBuffer(ab);
    JS_FreeValue(ctx, ab);
    if (shared) {
        arg_fail(ctx, 0, fn, param, " must not be a view over a SharedArrayBuffer");
        return -1;
    }
    if (JS_CheckWritableBuffer(ctx, v) < 0)
        return -1;
    *plen = len;
    return 0;
}

int dyn_arg_str(JSContext* ctx, JSValueConst v, const char* fn, const char* param, const char** ps, size_t* plen)
{
    size_t n;
    const char* s;
    if (!JS_IsString(v)) {
        arg_fail(ctx, 0, fn, param, " must be a string, got %s", arg_kind(ctx, v));
        return -1;
    }
    s = JS_ToCStringLen(ctx, &n, v);
    if (!s)
        return -1;
    *ps = s;
    if (plen)
        *plen = n;
    return 0;
}

const char* dyn_arg_cstr(JSContext* ctx, JSValueConst v, const char* fn, const char* param)
{
    const char* s;
    if (dyn_arg_str(ctx, v, fn, param, &s, NULL))
        return NULL;
    return s;
}

const char* dyn_arg_cstr_nonul(JSContext* ctx, JSValueConst v, const char* fn, const char* param)
{
    size_t n;
    const char* s = dyn_arg_cstrlen(ctx, v, fn, param, &n);
    if (s && strlen(s) != n) {
        JS_FreeCString(ctx, s);
        arg_fail(ctx, 0, fn, param, " must not contain a NUL byte");
        return NULL;
    }
    return s;
}

const char* dyn_arg_cstrlen(JSContext* ctx, JSValueConst v, const char* fn, const char* param, size_t* plen)
{
    const char* s;
    if (dyn_arg_str(ctx, v, fn, param, &s, plen))
        return NULL;
    return s;
}

int dyn_arg_u8(JSContext* ctx, JSValueConst v, const char* fn, const char* param)
{
    JSValue buf;
    double off, len;
    int type, r;
    r = JS_GetBufferKind(v) == JS_BUFFER_KIND_VIEW ? JS_GetViewInfo(ctx, v, &buf, &off, &len, &type) : 0;
    if (r < 0)
        return -1;
    if (r > 0)
        JS_FreeValue(ctx, buf);
    if (r == 0 || type != JS_TYPED_ARRAY_UINT8) {
        arg_fail(ctx, 0, fn, param, " must be a Uint8Array, got %s", arg_kind(ctx, v));
        return -1;
    }
    return 0;
}

int dyn_arg_num(JSContext* ctx, JSValueConst v, const char* fn, const char* param, double* out)
{
    double d;
    if (!JS_IsNumber(v)) {
        arg_fail(ctx, 0, fn, param, " must be a number, got %s", arg_kind(ctx, v));
        return -1;
    }
    if (JS_ToFloat64(ctx, &d, v))
        return -1;
    if (!isfinite(d)) {
        arg_fail(ctx, 1, fn, param, " must be a finite number");
        return -1;
    }
    *out = d;
    return 0;
}

int dyn_arg_int(JSContext* ctx, JSValueConst v, const char* fn, const char* param, int64_t lo, int64_t hi, int64_t* out)
{
    double d;
    if (dyn_arg_num(ctx, v, fn, param, &d))
        return -1;
    if (d != floor(d)) {
        arg_fail(ctx, 1, fn, param, " must be an integer");
        return -1;
    }
    if (d < (double)lo || d > (double)hi) {
        arg_fail(ctx, 1, fn, param, " out of range (%lld..%lld)", (long long)lo, (long long)hi);
        return -1;
    }
    *out = (int64_t)d;
    return 0;
}

int dyn_arg_i32(JSContext* ctx, JSValueConst v, const char* fn, const char* param, int32_t* out)
{
    int64_t t;
    if (dyn_arg_int(ctx, v, fn, param, INT32_MIN, INT32_MAX, &t))
        return -1;
    *out = (int32_t)t;
    return 0;
}

int dyn_arg_int_opt(JSContext* ctx, JSValueConst v, const char* fn, const char* param, int64_t lo, int64_t hi, int64_t* out)
{
    if (JS_IsUndefined(v))
        return 0;
    return dyn_arg_int(ctx, v, fn, param, lo, hi, out);
}

static size_t ta_align_from_kind(unsigned kind)
{
    switch (kind) {
    case DYN_TA_U16:
    case DYN_TA_I16:
        return _Alignof(uint16_t);
    case DYN_TA_U32:
    case DYN_TA_I32:
        return _Alignof(uint32_t);
    case DYN_TA_F32:
        return _Alignof(float);
    case DYN_TA_F64:
        return _Alignof(double);
    default:
        return 1;
    }
}

static void ta_expected_str(unsigned spec, char* buf, size_t cap)
{
    static const struct {
        unsigned bit;
        const char* name;
    } names[] = {
        { DYN_TA_U8, "Uint8Array" },
        { DYN_TA_I8, "Int8Array" },
        { DYN_TA_U16, "Uint16Array" },
        { DYN_TA_I16, "Int16Array" },
        { DYN_TA_U32, "Uint32Array" },
        { DYN_TA_I32, "Int32Array" },
        { DYN_TA_F32, "Float32Array" },
        { DYN_TA_F64, "Float64Array" },
    };
    unsigned mask = spec & 0x00ffu;
    size_t i, off = 0;
    int first = 1;
    if (!cap)
        return;
    buf[0] = '\0';
    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (!(mask & names[i].bit))
            continue;
        off = dyn_snp_adv(off, cap, snprintf(buf + off, cap - off, "%s%s", first ? "a " : " or ", names[i].name));
        first = 0;
        if (names[i].bit == DYN_TA_U8 && (spec & DYN_TA_ALLOW_U8C))
            off = dyn_snp_adv(off, cap, snprintf(buf + off, cap - off, " or Uint8ClampedArray"));
    }
    if (first)
        snprintf(buf, cap, "a supported typed array");
}

static unsigned ta_class_kind(JSContext* ctx, JSValueConst v, unsigned spec)
{
    static _Atomic JSClassID cids[9];
    static const JSTypedArrayEnum enums[9] = {
        JS_TYPED_ARRAY_UINT8,
        JS_TYPED_ARRAY_UINT8C,
        JS_TYPED_ARRAY_INT8,
        JS_TYPED_ARRAY_UINT16,
        JS_TYPED_ARRAY_INT16,
        JS_TYPED_ARRAY_UINT32,
        JS_TYPED_ARRAY_INT32,
        JS_TYPED_ARRAY_FLOAT32,
        JS_TYPED_ARRAY_FLOAT64,
    };
    static const unsigned kinds[9] = {
        DYN_TA_U8, DYN_TA_U8, DYN_TA_I8, DYN_TA_U16, DYN_TA_I16, DYN_TA_U32, DYN_TA_I32, DYN_TA_F32, DYN_TA_F64,
    };
    if (!__builtin_expect(atomic_load_explicit(&cids[8], memory_order_acquire) != 0, 1)) {
        for (int i = 0; i < 9; i++) {
            JSValueConst z = JS_NewInt32(ctx, 0);
            JSValue ta = JS_NewTypedArray(ctx, 1, &z, enums[i]);
            if (!JS_IsException(ta)) {
                JSClassID id = 0;
                JS_GetAnyOpaque(ta, &id);
                atomic_store_explicit(&cids[i], id, memory_order_release);
            }
            JS_FreeValue(ctx, ta);
        }
    }
    JSClassID cid = 0;
    JS_GetAnyOpaque(v, &cid);
    if (!cid)
        return 0;
    for (int i = 0; i < 9; i++) {
        if (cid == atomic_load_explicit(&cids[i], memory_order_relaxed)) {
            if (i == 1 && !(spec & DYN_TA_ALLOW_U8C))
                return 0;
            return kinds[i];
        }
    }
    return 0;
}

int dyn_ta_view(JSContext* ctx, JSValueConst v, unsigned spec, const char* fn, const char* what, DynTaView* out)
{
    unsigned mask = spec & 0x00ffu, kind;
    JSValue buf;
    size_t off, len, bpe, ab, align;
    uint8_t* base;
    int shared;

    *out = (DynTaView){ 0 };
    kind = ta_class_kind(ctx, v, spec);
    if (!(kind & mask)) {
        char want[192];
        ta_expected_str(spec, want, sizeof want);
        arg_fail(ctx, 0, fn, what, " must be %s", want);
        return -1;
    }
    buf = JS_GetTypedArrayBuffer(ctx, v, &off, &len, &bpe);
    if (JS_IsException(buf))
        return -1;
    shared = JS_IsSharedArrayBuffer(buf);
    if (shared && (spec & (DYN_TA_WRITE | DYN_TA_NO_SAB))) {
        JS_FreeValue(ctx, buf);
        arg_fail(ctx, 0, fn, what, " must not be a view over a SharedArrayBuffer");
        return -1;
    }
    if ((spec & DYN_TA_WRITE) && JS_CheckWritableBuffer(ctx, v) < 0) {
        JS_FreeValue(ctx, buf);
        return -1;
    }
    base = JS_GetArrayBuffer(ctx, &ab, buf);
    JS_FreeValue(ctx, buf);
    if (!base) {
        arg_fail(ctx, 0, fn, what, " is detached");
        return -1;
    }
    if (off > ab || len > ab - off) {
        arg_fail(ctx, 1, fn, what, " is out of bounds");
        return -1;
    }
    out->base = base + off;
    align = ta_align_from_kind(kind);
    if (align > 1 && dyn_aligned(out->base, align) == NULL) {
        arg_fail(ctx, 1, fn, what, " is misaligned");
        return -1;
    }
    out->ptr = out->base;
    out->bytes = len;
    out->n = len / bpe;
    out->kind = kind;
    out->shared = (uint8_t)shared;
    return 0;
}

#endif
