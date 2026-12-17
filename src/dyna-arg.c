#include "dyna-arg.h"

#ifdef CONFIG_NATIVE_MODULES

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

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

#endif
