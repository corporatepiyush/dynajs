#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include "dyna-nat.h"
#include "core/dyn-harden.h"
#include "core/dyn-pool.h"
#include "core/dyn-tensork.h"
#include "nn-internal.h"
#include "nn-interop.h"
#if defined(CONFIG_NATIVE_MODULE_MATHX)
#include "../mathx/mathx-nd.h"
#endif

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_NN)

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

#define NN_MAX_BYTES ((size_t)1 << 32)
#define NN_OFFLOAD_MIN ((double)(1 << 22))
#define NN_CHUNK 4096u

typedef struct {
    int dtype, ndim;
    size_t shape[TK_MAXDIM];
    size_t n, bytes;
    void* data;
    int ro;
    tk_st_file_t* owner;
} nn_t;

enum { NN_OP_MATMUL, NN_OP_INTO, NN_OP_QUANT, NN_OP_DEQUANT };

typedef struct {
    nn_t *a, *b, *out;
    DynResource *ra, *rb, *ro;
    DynResLock la, lb, lout;
    size_t m, n, k;
    double work;
    nn_stop_t stop;
    int op, rc, ta, tb, qfmt;
    float alpha, beta;
    unsigned threads;
} nn_job;

static JSClassID nn_class_id;

static const struct {
    const char* name;
    int dtype;
} nn_dtypes[] = { { "f32", TK_F32 }, { "f16", TK_F16 }, { "bf16", TK_BF16 }, { "i8", TK_I8 }, { "q8_0", TK_Q8_0 }, { "q4_0", TK_Q4_0 } };

static const char* nn_dtype_name(int dt)
{
    size_t i;
    for (i = 0; i < countof(nn_dtypes); i++)
        if (nn_dtypes[i].dtype == dt)
            return nn_dtypes[i].name;
    return "?";
}

static int nn_is_block(int dt)
{
    return dt == TK_Q8_0 || dt == TK_Q4_0;
}

static int nn_is_float(int dt)
{
    return dt == TK_F32 || dt == TK_F16 || dt == TK_BF16;
}

static void nn_dispose(void* p)
{
    nn_t* t = (nn_t*)p;
    if (t->owner) {
        tk_st_file_release(t->owner);
    } else {
        if (t->bytes)
            dyn_nat_untrack(t->bytes);
        tk_free_hook(t->data);
    }
    free(t);
}

static const JSClassDef nn_class = {
    "Tensor",
    .finalizer = dyn_res_finalizer,
};

DYN_MUST_USE static nn_t* nn_alloc(JSContext* ctx, int dtype, int ndim, const size_t* shape)
{
    nn_t* t;
    size_t n = 1, bytes;
    int i, rc;
    for (i = 0; i < ndim; i++)
        if (tk_mul_size(n, shape[i], &n)) {
            JS_ThrowRangeError(ctx, "Tensor: shape is too large");
            return NULL;
        }
    if (nn_is_block(dtype) && (ndim == 0 || shape[ndim - 1] % TK_QBLOCK != 0)) {
        JS_ThrowRangeError(ctx, "Tensor: the last dimension of a %s tensor must be a multiple of 32", nn_dtype_name(dtype));
        return NULL;
    }
    bytes = tk_nbytes(dtype, n, &rc);
    if (rc || bytes > NN_MAX_BYTES) {
        JS_ThrowRangeError(ctx, "Tensor: shape is too large (limit %llu bytes)", (unsigned long long)NN_MAX_BYTES);
        return NULL;
    }
    t = (nn_t*)calloc(1, sizeof *t);
    if (!t) {
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    if (bytes && dyn_nat_track(bytes)) {
        free(t);
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    if (bytes) {
        size_t sz = (bytes + 63u) & ~(size_t)63u;
        t->data = tk_alloc_hook(64, sz);
        if (!t->data) {
            dyn_nat_untrack(bytes);
            free(t);
            JS_ThrowOutOfMemory(ctx);
            return NULL;
        }
        memset(t->data, 0, sz);
    }
    t->dtype = dtype;
    t->ndim = ndim;
    t->n = n;
    t->bytes = bytes;
    for (i = 0; i < ndim; i++)
        t->shape[i] = shape[i];
    return t;
}

static JSValue nn_wrap(JSContext* ctx, nn_t* t)
{
    return dyn_res_wrap(ctx, JS_UNDEFINED, nn_class_id, t, nn_dispose);
}

JSValue nn_alias(JSContext* ctx, int dtype, int ndim, const size_t* shape, const void* data, size_t bytes, tk_st_file_t* owner)
{
    nn_t* t;
    size_t n = 1;
    int i;
    for (i = 0; i < ndim; i++)
        if (tk_mul_size(n, shape[i], &n))
            return JS_ThrowRangeError(ctx, "Tensor: shape is too large");
    if (bytes > NN_MAX_BYTES)
        return JS_ThrowRangeError(ctx, "Tensor: larger than %llu bytes", (unsigned long long)NN_MAX_BYTES);
    if ((uintptr_t)data & (dtype == TK_F32 ? 3u : dtype == TK_F16 || dtype == TK_BF16 ? 1u : 0u)) {
        t = nn_alloc(ctx, dtype, ndim, shape);
        if (!t)
            return JS_EXCEPTION;
        if (bytes)
            memcpy(t->data, data, bytes);
        t->ro = 1;
        return nn_wrap(ctx, t);
    }
    t = (nn_t*)calloc(1, sizeof *t);
    if (!t)
        return JS_ThrowOutOfMemory(ctx);
    t->dtype = dtype;
    t->ndim = ndim;
    t->n = n;
    t->bytes = bytes;
    t->data = (void*)(uintptr_t)data;
    t->ro = 1;
    t->owner = tk_st_file_retain(owner);
    for (i = 0; i < ndim; i++)
        t->shape[i] = shape[i];
    return dyn_res_wrap(ctx, JS_UNDEFINED, nn_class_id, t, nn_dispose);
}

DYN_MUST_USE static int nn_parse_dtype(JSContext* ctx, JSValueConst v, const char* fn, int* out)
{
    const char* s;
    size_t len, i;
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "%s: dtype must be a string (\"f32\", \"f16\", \"bf16\", \"i8\", \"q8_0\" or \"q4_0\")", fn);
        return -1;
    }
    s = JS_ToCStringLen(ctx, &len, v);
    if (!s)
        return -1;
    for (i = 0; i < countof(nn_dtypes); i++)
        if (strlen(nn_dtypes[i].name) == len && memcmp(s, nn_dtypes[i].name, len) == 0) {
            *out = nn_dtypes[i].dtype;
            JS_FreeCString(ctx, s);
            return 0;
        }
    JS_FreeCString(ctx, s);
    JS_ThrowRangeError(ctx, "%s: unknown dtype (expected \"f32\", \"f16\", \"bf16\", \"i8\", \"q8_0\" or \"q4_0\")", fn);
    return -1;
}

DYN_MUST_USE int nn_int_value(JSContext* ctx, JSValueConst v, const char* fn, const char* what, double lo, double hi, double* out)
{
    double d;
    if (!JS_IsNumber(v)) {
        JS_ThrowTypeError(ctx, "%s: %s must be a number", fn, what);
        return -1;
    }
    if (JS_ToFloat64(ctx, &d, v))
        return -1;
    if (!(d >= lo && d <= hi) || d != floor(d)) {
        JS_ThrowRangeError(ctx, "%s: %s must be an integer in [%.0f, %.0f]", fn, what, lo, hi);
        return -1;
    }
    *out = d;
    return 0;
}

DYN_MUST_USE static int nn_parse_shape(JSContext* ctx, JSValueConst v, const char* fn, size_t* shape, int* ndim)
{
    JSValue lv;
    double len, d;
    int i;
    if (!JS_IsObject(v) || JS_IsFunction(ctx, v)) {
        JS_ThrowTypeError(ctx, "%s: shape must be an array of integers", fn);
        return -1;
    }
    lv = JS_GetPropertyStr(ctx, v, "length");
    if (JS_IsException(lv))
        return -1;
    if (nn_int_value(ctx, lv, fn, "shape.length", 0, TK_MAXDIM, &len)) {
        JS_FreeValue(ctx, lv);
        return -1;
    }
    JS_FreeValue(ctx, lv);
    for (i = 0; i < (int)len; i++) {
        JSValue e = JS_GetPropertyUint32(ctx, v, (uint32_t)i);
        if (JS_IsException(e))
            return -1;
        if (nn_int_value(ctx, e, fn, "a shape dimension", 0, 2147483647.0, &d)) {
            JS_FreeValue(ctx, e);
            return -1;
        }
        JS_FreeValue(ctx, e);
        shape[i] = (size_t)d;
    }
    *ndim = (int)len;
    return 0;
}

DYN_MUST_USE static nn_t* nn_arg(JSContext* ctx, JSValueConst v, const char* fn, const char* what, DynResource** res)
{
    DynResource* r = dyn_res_get(ctx, v, nn_class_id);
    if (!r) {
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "%s: %s must be a Tensor", fn, what);
        return NULL;
    }
    dyn_res_hold(ctx, r);
    if (res)
        *res = r;
    return (nn_t*)r->native;
}

static JSValue nn_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    size_t shape[TK_MAXDIM];
    int ndim, dt = TK_F32;
    nn_t* t;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Tensor: shape is required");
    if (nn_parse_shape(ctx, argv[0], "Tensor", shape, &ndim))
        return JS_EXCEPTION;
    if (argc > 1 && !JS_IsUndefined(argv[1]) && nn_parse_dtype(ctx, argv[1], "Tensor", &dt))
        return JS_EXCEPTION;
    t = nn_alloc(ctx, dt, ndim, shape);
    if (!t)
        return JS_EXCEPTION;
    return dyn_res_wrap(ctx, new_target, nn_class_id, t, nn_dispose);
}

static JSValue nn_get_dtype(JSContext* ctx, JSValueConst this_val)
{
    nn_t* t = (nn_t*)dyn_res_native(ctx, this_val, nn_class_id);
    return t ? JS_NewString(ctx, nn_dtype_name(t->dtype)) : JS_EXCEPTION;
}

static JSValue nn_get_size(JSContext* ctx, JSValueConst this_val)
{
    nn_t* t = (nn_t*)dyn_res_native(ctx, this_val, nn_class_id);
    return t ? JS_NewInt64(ctx, (int64_t)t->n) : JS_EXCEPTION;
}

static JSValue nn_get_bytes(JSContext* ctx, JSValueConst this_val)
{
    nn_t* t = (nn_t*)dyn_res_native(ctx, this_val, nn_class_id);
    return t ? JS_NewInt64(ctx, (int64_t)t->bytes) : JS_EXCEPTION;
}

static JSValue nn_get_shape(JSContext* ctx, JSValueConst this_val)
{
    nn_t* t = (nn_t*)dyn_res_native(ctx, this_val, nn_class_id);
    JSValue a;
    int i;
    if (!t)
        return JS_EXCEPTION;
    a = JS_NewArray(ctx);
    if (JS_IsException(a))
        return a;
    for (i = 0; i < t->ndim; i++)
        if (JS_DefinePropertyValueUint32(ctx, a, (uint32_t)i, JS_NewInt64(ctx, (int64_t)t->shape[i]), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, a);
            return JS_EXCEPTION;
        }
    return a;
}

static const struct {
    int ta;
    int esize;
} nn_view_types[] = {
    [JS_TYPED_ARRAY_INT8] = { 1, 1 }, [JS_TYPED_ARRAY_UINT8] = { 1, 1 }, [JS_TYPED_ARRAY_INT16] = { 1, 2 }, [JS_TYPED_ARRAY_UINT16] = { 1, 2 },
    [JS_TYPED_ARRAY_INT32] = { 1, 4 }, [JS_TYPED_ARRAY_UINT32] = { 1, 4 }, [JS_TYPED_ARRAY_FLOAT16] = { 1, 2 }, [JS_TYPED_ARRAY_FLOAT32] = { 1, 4 },
    [JS_TYPED_ARRAY_FLOAT64] = { 1, 8 }
};

DYN_MUST_USE int nn_view(JSContext* ctx, JSValueConst v, const char* fn, const char* what, int* type, const uint8_t** p, size_t* bytes)
{
    JSValue buf;
    double off, bl;
    int vt, r;
    size_t size;
    uint8_t* base;
    r = JS_GetViewInfo(ctx, v, &buf, &off, &bl, &vt);
    if (r < 0)
        return -1;
    if (r == 0) {
        *type = -1;
        return 0;
    }
    if (vt < 0 || (size_t)vt >= countof(nn_view_types) || !nn_view_types[vt].ta) {
        JS_FreeValue(ctx, buf);
        JS_ThrowTypeError(ctx, "%s: %s must be a typed array of numbers (not BigInt or Uint8ClampedArray)", fn, what);
        return -1;
    }
    base = JS_GetArrayBuffer(ctx, &size, buf);
    JS_FreeValue(ctx, buf);
    if (!base) {
        if (JS_HasException(ctx))
            JS_FreeValue(ctx, JS_GetException(ctx));
        JS_ThrowTypeError(ctx, "%s: %s is detached", fn, what);
        return -1;
    }
    buf = JS_GetTypedArrayBuffer(ctx, v, NULL, NULL, NULL);
    if (JS_IsException(buf)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        JS_ThrowTypeError(ctx, "%s: %s is out of bounds of its buffer", fn, what);
        return -1;
    }
    JS_FreeValue(ctx, buf);
    *type = vt;
    *p = base + (size_t)off;
    *bytes = (size_t)bl;
    return 0;
}

float nn_view_elem(int vt, const uint8_t* p, size_t i)
{
    switch (vt) {
    case JS_TYPED_ARRAY_INT8:
        return (float)(int8_t)p[i];
    case JS_TYPED_ARRAY_UINT8:
        return (float)p[i];
    case JS_TYPED_ARRAY_INT16: {
        int16_t x;
        memcpy(&x, p + 2 * i, 2);
        return (float)x;
    }
    case JS_TYPED_ARRAY_UINT16: {
        uint16_t x;
        memcpy(&x, p + 2 * i, 2);
        return (float)x;
    }
    case JS_TYPED_ARRAY_INT32: {
        int32_t x;
        memcpy(&x, p + 4 * i, 4);
        return (float)x;
    }
    case JS_TYPED_ARRAY_UINT32: {
        uint32_t x;
        memcpy(&x, p + 4 * i, 4);
        return (float)x;
    }
    case JS_TYPED_ARRAY_FLOAT16: {
        uint16_t x;
        memcpy(&x, p + 2 * i, 2);
        return tk_f16_to_f32(x);
    }
    case JS_TYPED_ARRAY_FLOAT32: {
        float x;
        memcpy(&x, p + 4 * i, 4);
        return x;
    }
    default: {
        double x;
        memcpy(&x, p + 8 * i, 8);
        return (float)x;
    }
    }
}

DYN_MUST_USE static int nn_store_values(JSContext* ctx, nn_t* t, const float* v, const char* fn)
{
    size_t i;
    int rc = TK_OK;
    switch (t->dtype) {
    case TK_F32:
        memcpy(t->data, v, t->n * sizeof(float));
        break;
    case TK_F16:
        tk_f32_to_f16_n((uint16_t*)t->data, v, t->n);
        break;
    case TK_BF16:
        tk_f32_to_bf16_n((uint16_t*)t->data, v, t->n);
        break;
    case TK_I8:
        for (i = 0; i < t->n; i++) {
            float x = v[i];
            ((int8_t*)t->data)[i] = x != x ? 0 : x >= 127.0f ? 127 : x <= -128.0f ? -128 : (int8_t)lrintf(x);
        }
        break;
    case TK_Q8_0:
        rc = tk_quantize_q8_0(v, t->n, (tk_q8_0_t*)t->data);
        break;
    default:
        rc = tk_quantize_q4_0(v, t->n, (tk_q4_0_t*)t->data);
        break;
    }
    if (rc == TK_ERANGE) {
        JS_ThrowRangeError(ctx, "%s: a value is NaN, Infinity, or too large for the f16 block scale of %s", fn, nn_dtype_name(t->dtype));
        return -1;
    }
    return rc ? -1 : 0;
}

static JSValue nn_from(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* fn = "Tensor.from";
    JSValueConst src = argc > 0 ? argv[0] : JS_UNDEFINED;
    const uint8_t* p = NULL;
    size_t bytes = 0, len = 0, shape[TK_MAXDIM], i;
    int vt = -1, ndim = 1, dt = TK_F32, r;
    float* tmp;
    nn_t* t;
    (void)this_val;
    if (argc > 2 && !JS_IsUndefined(argv[2]) && nn_parse_dtype(ctx, argv[2], fn, &dt))
        return JS_EXCEPTION;
    r = nn_view(ctx, src, fn, "values", &vt, &p, &bytes);
    if (r)
        return JS_EXCEPTION;
    if (vt >= 0) {
        len = bytes / (size_t)nn_view_types[vt].esize;
    } else {
        JSValue lv;
        double d;
        if (!JS_IsObject(src) || JS_IsFunction(ctx, src)) {
            return JS_ThrowTypeError(ctx, "%s: values must be an array of numbers or a typed array", fn);
        }
        lv = JS_GetPropertyStr(ctx, src, "length");
        if (JS_IsException(lv))
            return JS_EXCEPTION;
        if (nn_int_value(ctx, lv, fn, "values.length", 0, (double)(NN_MAX_BYTES / 4), &d)) {
            JS_FreeValue(ctx, lv);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, lv);
        len = (size_t)d;
    }
    shape[0] = len;
    if (argc > 1 && !JS_IsUndefined(argv[1]) && nn_parse_shape(ctx, argv[1], fn, shape, &ndim))
        return JS_EXCEPTION;
    {
        size_t n = 1;
        for (i = 0; i < (size_t)ndim; i++)
            if (tk_mul_size(n, shape[i], &n))
                return JS_ThrowRangeError(ctx, "%s: shape is too large", fn);
        if (n != len)
            return JS_ThrowRangeError(ctx, "%s: shape holds %zu elements but values has %zu", fn, n, len);
    }
    t = nn_alloc(ctx, dt, ndim, shape);
    if (!t)
        return JS_EXCEPTION;
    tmp = dt == TK_F32 ? (float*)t->data : (float*)malloc((len ? len : 1) * sizeof(float));
    if (!tmp && (dt != TK_F32 || len)) {
        nn_dispose(t);
        return JS_ThrowOutOfMemory(ctx);
    }
    if (vt >= 0) {
        for (i = 0; i < len; i++)
            tmp[i] = nn_view_elem(vt, p, i);
    } else {
        for (i = 0; i < len; i++) {
            JSValue e = JS_GetPropertyUint32(ctx, src, (uint32_t)i);
            double d;
            if (JS_IsException(e) || !JS_IsNumber(e) || JS_ToFloat64(ctx, &d, e)) {
                if (!JS_IsException(e) && !JS_HasException(ctx))
                    JS_ThrowTypeError(ctx, "%s: values[%zu] must be a number", fn, i);
                JS_FreeValue(ctx, e);
                if (tmp != t->data)
                    free(tmp);
                nn_dispose(t);
                return JS_EXCEPTION;
            }
            JS_FreeValue(ctx, e);
            tmp[i] = (float)d;
        }
    }
    r = dt == TK_F32 ? 0 : nn_store_values(ctx, t, tmp, fn);
    if (tmp != t->data)
        free(tmp);
    if (r) {
        nn_dispose(t);
        return JS_EXCEPTION;
    }
    return nn_wrap(ctx, t);
}

int dyn_nn_tensor_inspect(JSContext* ctx, JSValueConst v, const char* fn, tk_tensor_t* out, int* is_writing)
{
    DynResource* r = dyn_res_get(ctx, v, nn_class_id);
    nn_t* t = r ? (nn_t*)r->native : NULL;
    int i;
    if (!t) {
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "%s: expected a live Tensor", fn);
        return -1;
    }
    if (is_writing)
        *is_writing = dyn_res_is_writing(r);
    memset(out, 0, sizeof *out);
    out->base = t->data;
    out->base_len = (int64_t)t->n;
    out->offset = 0;
    out->size = (int64_t)t->n;
    out->dtype = t->dtype;
    out->ndim = t->ndim;
    for (i = 0; i < t->ndim; i++)
        out->shape[i] = (int64_t)t->shape[i];
    if (!nn_is_block(t->dtype) && t->ndim > 0 && t->n > 0u) {
        int64_t st = 1;
        for (i = t->ndim - 1; i >= 0; i--) {
            out->strides[i] = st;
            st *= (int64_t)t->shape[i];
        }
    }
    return 0;
}

void dyn_nn_tensor_widen(const tk_tensor_t* t, float* dst)
{
    size_t n = (size_t)t->size;
    size_t i;
    if (n == 0u)
        return;
    switch (t->dtype) {
    case TK_F32:
        memcpy(dst, t->base, n * sizeof(float));
        break;
    case TK_F16:
        tk_f16_to_f32_n(dst, (const uint16_t*)t->base, n);
        break;
    case TK_BF16:
        tk_bf16_to_f32_n(dst, (const uint16_t*)t->base, n);
        break;
    case TK_I8:
        for (i = 0; i < n; i++)
            dst[i] = (float)((const int8_t*)t->base)[i];
        break;
    case TK_Q8_0:
        (void)tk_dequantize_q8_0((const tk_q8_0_t*)t->base, n, dst);
        break;
    default:
        (void)tk_dequantize_q4_0((const tk_q4_0_t*)t->base, n, dst);
        break;
    }
}

#if defined(CONFIG_NATIVE_MODULE_MATHX)
static int nn_nd_is_c_contig(const dyn_nd_t* nd)
{
    int64_t exp = 1;
    int d;
    for (d = nd->ndim - 1; d >= 0; d--) {
        if (nd->shape[d] == 0)
            return 1;
        if (nd->shape[d] > 1 && nd->strides[d] != exp)
            return 0;
        exp *= nd->shape[d];
    }
    return 1;
}

static int nn_nd_default_dtype(int nd_dt)
{
    switch (nd_dt) {
    case DYN_ND_F16: return TK_F16;
    case DYN_ND_BF16: return TK_BF16;
    case DYN_ND_I8: return TK_I8;
    default: return TK_F32;
    }
}

static float nn_nd_read_f32(const dyn_nd_t* nd, int64_t pos)
{
    const uint8_t* p = (const uint8_t*)nd->base;
    switch (nd->dtype) {
    case DYN_ND_F64: { double x; memcpy(&x, p + 8 * pos, 8); return (float)x; }
    case DYN_ND_F32: { float x; memcpy(&x, p + 4 * pos, 4); return x; }
    case DYN_ND_F16: { uint16_t h; memcpy(&h, p + 2 * pos, 2); return tk_f16_to_f32(h); }
    case DYN_ND_BF16: { uint16_t h; memcpy(&h, p + 2 * pos, 2); return tk_bf16_to_f32(h); }
    case DYN_ND_I32: { int32_t x; memcpy(&x, p + 4 * pos, 4); return (float)x; }
    case DYN_ND_I16: { int16_t x; memcpy(&x, p + 2 * pos, 2); return (float)x; }
    case DYN_ND_I8: return (float)((const int8_t*)p)[pos];
    case DYN_ND_BOOL: return p[pos] ? 1.0f : 0.0f;
    default: return (float)p[pos];
    }
}

static JSValue nn_from_ndarray(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* fn = "Tensor.fromNDArray";
    dyn_nd_t nd;
    size_t shape[TK_MAXDIM], total, i;
    int dt, d, sh;
    nn_t* t;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "%s: expected (nd[, dtype])", fn);
    if (dyna_nd_view(ctx, argv[0], &nd) < 0)
        return JS_EXCEPTION;
    sh = dyna_nd_is_shared(ctx, argv[0]);
    if (sh < 0)
        return JS_EXCEPTION;
    if (sh)
        return JS_ThrowTypeError(ctx, "%s: SharedArrayBuffer-backed NDArray is not supported", fn);
    if (nd.ndim < 0 || nd.ndim > TK_MAXDIM)
        return JS_ThrowRangeError(ctx, "%s: rank must be in [0, 8]", fn);
    dt = nn_nd_default_dtype(nd.dtype);
    if (argc > 1 && !JS_IsUndefined(argv[1]) && nn_parse_dtype(ctx, argv[1], fn, &dt))
        return JS_EXCEPTION;
    for (d = 0; d < nd.ndim; d++)
        shape[d] = (size_t)nd.shape[d];
    t = nn_alloc(ctx, dt, nd.ndim, shape);
    if (!t)
        return JS_EXCEPTION;
    total = t->n;
    if (total > 0u) {
        int exact = (nd.dtype == DYN_ND_F32 && dt == TK_F32)
            || (nd.dtype == DYN_ND_F16 && dt == TK_F16)
            || (nd.dtype == DYN_ND_BF16 && dt == TK_BF16)
            || (nd.dtype == DYN_ND_I8 && dt == TK_I8);
        if (exact && nn_nd_is_c_contig(&nd)) {
            size_t esz = dyn_nd_esize(nd.dtype);
            memcpy(t->data, (const uint8_t*)nd.base + (size_t)nd.offset * esz, total * esz);
        } else {
            size_t tmp_bytes = 0;
            if (DYN_CKD_MUL(&tmp_bytes, total, sizeof(float))) {
                nn_dispose(t);
                return JS_ThrowRangeError(ctx, "%s: tensor too large", fn);
            }
            float* tmp = (float*)malloc(tmp_bytes);
            if (!tmp) {
                nn_dispose(t);
                return JS_ThrowOutOfMemory(ctx);
            }
            int64_t idx[DYN_ND_MAXDIM] = { 0 };
            int64_t pos = nd.offset;
            for (i = 0; i < total; i++) {
                if ((i & 65535u) == 0u && JS_CheckInterrupt(ctx)) {
                    free(tmp);
                    nn_dispose(t);
                    return JS_EXCEPTION;
                }
                tmp[i] = nn_nd_read_f32(&nd, pos);
                for (d = nd.ndim - 1; d >= 0; d--) {
                    idx[d]++;
                    pos += nd.strides[d];
                    if (idx[d] < nd.shape[d])
                        break;
                    pos -= idx[d] * nd.strides[d];
                    idx[d] = 0;
                }
            }
            int rc = nn_store_values(ctx, t, tmp, fn);
            free(tmp);
            if (rc < 0) {
                nn_dispose(t);
                return JS_EXCEPTION;
            }
        }
    }
    return nn_wrap(ctx, t);
}
#endif

static JSValue nn_from_bytes(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* fn = "Tensor.fromBytes";
    const uint8_t* p = NULL;
    size_t bytes = 0, shape[TK_MAXDIM], i, n = 1;
    int vt = -1, ndim, dt, r;
    nn_t* t;
    (void)this_val;
    if (argc < 3)
        return JS_ThrowTypeError(ctx, "%s(bytes, shape, dtype): three arguments are required", fn);
    if (nn_parse_dtype(ctx, argv[2], fn, &dt) || nn_parse_shape(ctx, argv[1], fn, shape, &ndim))
        return JS_EXCEPTION;
    r = nn_view(ctx, argv[0], fn, "bytes", &vt, &p, &bytes);
    if (r)
        return JS_EXCEPTION;
    if (vt != JS_TYPED_ARRAY_UINT8)
        return JS_ThrowTypeError(ctx, "%s: bytes must be a Uint8Array", fn);
    for (i = 0; i < (size_t)ndim; i++)
        if (tk_mul_size(n, shape[i], &n))
            return JS_ThrowRangeError(ctx, "%s: shape is too large", fn);
    t = nn_alloc(ctx, dt, ndim, shape);
    if (!t)
        return JS_EXCEPTION;
    if (t->bytes != bytes) {
        size_t want = t->bytes;
        nn_dispose(t);
        return JS_ThrowRangeError(ctx, "%s: a %s tensor of this shape takes %zu bytes but bytes has %zu", fn, nn_dtype_name(dt), want, bytes);
    }
    if (bytes)
        memcpy(t->data, p, bytes);
    return nn_wrap(ctx, t);
}

JSValue nn_new_typed(JSContext* ctx, JSTypedArrayEnum type, size_t n, uint8_t** out)
{
    JSValue len = JS_NewInt64(ctx, (int64_t)n), ta, ab;
    size_t off, bl, size;
    uint8_t* base;
    ta = JS_NewTypedArray(ctx, 1, (JSValueConst*)&len, type);
    if (JS_IsException(ta))
        return ta;
    ab = JS_GetTypedArrayBuffer(ctx, ta, &off, &bl, NULL);
    if (JS_IsException(ab)) {
        JS_FreeValue(ctx, ta);
        return ab;
    }
    base = JS_GetArrayBuffer(ctx, &size, ab);
    JS_FreeValue(ctx, ab);
    if (!base && n) {
        JS_FreeValue(ctx, ta);
        return JS_EXCEPTION;
    }
    *out = base ? base + off : NULL;
    return ta;
}

static void nn_widen(const nn_t* t, float* dst)
{
    tk_tensor_t tk;
    memset(&tk, 0, sizeof tk);
    tk.base = t->data;
    tk.size = (int64_t)t->n;
    tk.dtype = t->dtype;
    dyn_nn_tensor_widen(&tk, dst);
}

static JSValue nn_to_f32(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynResource* r = dyn_res_get(ctx, this_val, nn_class_id);
    nn_t* t = r ? (nn_t*)r->native : NULL;
    uint8_t* out;
    JSValue ta;
    (void)argc;
    (void)argv;
    if (!t)
        return JS_EXCEPTION;
    if (dyn_res_is_writing(r))
        return JS_ThrowTypeError(ctx, "Tensor.toFloat32Array: the tensor is being written by an in-flight operation; await it first");
    ta = nn_new_typed(ctx, JS_TYPED_ARRAY_FLOAT32, t->n, &out);
    if (JS_IsException(ta))
        return ta;
    if (t->n)
        nn_widen(t, (float*)(void*)out);
    return ta;
}

static JSValue nn_to_bytes(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynResource* r = dyn_res_get(ctx, this_val, nn_class_id);
    nn_t* t = r ? (nn_t*)r->native : NULL;
    uint8_t* out;
    JSValue ta;
    (void)argc;
    (void)argv;
    if (!t)
        return JS_EXCEPTION;
    if (dyn_res_is_writing(r))
        return JS_ThrowTypeError(ctx, "Tensor.toBytes: the tensor is being written by an in-flight operation; await it first");
    ta = nn_new_typed(ctx, JS_TYPED_ARRAY_UINT8, t->bytes, &out);
    if (JS_IsException(ta))
        return ta;
    if (t->bytes)
        memcpy(out, t->data, t->bytes);
    return ta;
}

int nn_stop(void* p)
{
    nn_stop_t* s = (nn_stop_t*)p;
    int hit = atomic_load_explicit(&s->hit, memory_order_acquire);
    if (!hit) {
        int st = dyn_fiber_cancel_state();
        if (st > 0 || (st < 0 && !dyn_pool_in_worker() && JS_CheckInterrupt(s->ctx) != 0)) {
            atomic_store_explicit(&s->hit, 1, memory_order_release);
            return 1;
        }
    }
    return hit;
}

JSValue nn_stopped(JSContext* ctx, const char* fn)
{
    if (JS_HasUncatchableException(ctx))
        return JS_EXCEPTION;
    return JS_ThrowInternalError(ctx, "nn.%s: interrupted", fn);
}

DYN_MUST_USE static int nn_chunked_convert(const nn_t* src, nn_t* dst, int quant, nn_stop_t* stop)
{
    float tmp[NN_CHUNK];
    size_t done = 0;
    int rc = TK_OK;
    if (!quant) {
        nn_widen(src, (float*)dst->data);
        return TK_OK;
    }
    while (done < src->n && rc == TK_OK) {
        size_t c = src->n - done < NN_CHUNK ? src->n - done : NN_CHUNK;
        if (nn_stop(stop))
            return TK_ECANCEL;
        if (src->dtype == TK_F32)
            memcpy(tmp, (const float*)src->data + done, c * sizeof(float));
        else if (src->dtype == TK_F16)
            tk_f16_to_f32_n(tmp, (const uint16_t*)src->data + done, c);
        else
            tk_bf16_to_f32_n(tmp, (const uint16_t*)src->data + done, c);
        if (dst->dtype == TK_Q8_0)
            rc = tk_quantize_q8_0(tmp, c, (tk_q8_0_t*)dst->data + done / TK_QBLOCK);
        else
            rc = tk_quantize_q4_0(tmp, c, (tk_q4_0_t*)dst->data + done / TK_QBLOCK);
        done += c;
    }
    return rc;
}

static int nn_job_run(nn_job* j)
{
    tk_opts_t o;
    tk_runner_t run;
    unsigned nth = 1;
    if (j->op == NN_OP_QUANT || j->op == NN_OP_DEQUANT)
        return nn_chunked_convert(j->a, j->out, j->op == NN_OP_QUANT, &j->stop);
    memset(&o, 0, sizeof o);
    o.stop = nn_stop;
    o.stop_ctx = &j->stop;
    if (j->work >= NN_OFFLOAD_MIN && j->threads != 1 && nn_runner(&run, j->threads, &nth)) {
        o.runner = &run;
        o.nthreads = nth;
    }
    if (nn_is_block(j->b->dtype))
        return tk_gemm_q(&o, j->m, j->n, j->k, j->alpha, (const float*)j->a->data, j->k, j->b->data, j->b->dtype, j->beta, (float*)j->out->data, j->n);
    return tk_gemm(&o, j->ta, j->tb, j->m, j->n, j->k, j->alpha, j->a->data, j->a->dtype, j->ta ? j->m : j->k, j->b->data, j->b->dtype,
        j->tb ? j->k : j->n, j->beta, (float*)j->out->data, j->n);
}

static const char* nn_op_name(int op)
{
    return op == NN_OP_MATMUL ? "matmul" : op == NN_OP_INTO ? "matmulInto" : op == NN_OP_QUANT ? "quantize" : "dequantize";
}

static void nn_job_release(JSContext* ctx, nn_job* j)
{
    dyn_res_unlock(ctx, &j->la);
    dyn_res_unlock(ctx, &j->lb);
    dyn_res_unlock(ctx, &j->lout);
    free(j);
}

static JSValue nn_job_entry(JSContext* ctx, void* arg)
{
    nn_job* j = (nn_job*)arg;
    JSValue r = JS_EXCEPTION;
    int off = j->work >= NN_OFFLOAD_MIN && dyn_fiber_any();
    j->stop.ctx = ctx;
    j->rc = DYN_OFFLOAD_CPU_IF(off, nn_job_run(j));
    if (atomic_load_explicit(&j->stop.hit, memory_order_acquire))
        r = nn_stopped(ctx, nn_op_name(j->op));
    else if (j->rc == TK_OK)
        r = JS_DupValue(ctx, j->lout.obj);
    else if (j->rc == TK_ENOMEM)
        r = JS_ThrowOutOfMemory(ctx);
    else if (j->rc == TK_ERANGE)
        r = JS_ThrowRangeError(ctx, "nn.%s: a value is NaN, Infinity, or too large for the f16 block scale", nn_op_name(j->op));
    else
        r = JS_ThrowInternalError(ctx, "nn.%s: kernel failed (%d)", nn_op_name(j->op), j->rc);
    nn_job_release(ctx, j);
    return r;
}

JSValue nn_rejected(JSContext* ctx)
{
    JSValue e, p;
    if (JS_HasUncatchableException(ctx))
        return JS_EXCEPTION;
    e = JS_GetException(ctx);
    p = JS_NewPromisePending(ctx);
    if (!JS_IsException(p) && dyn_settle(ctx, p, e, 1) < 0) {
        JS_FreeValue(ctx, p);
        p = JS_EXCEPTION;
    }
    JS_FreeValue(ctx, e);
    return p;
}

static const char* const nn_mm_keys[] = { "transA", "transB", "alpha", "threads" };
static const char* const nn_into_keys[] = { "transA", "transB", "alpha", "beta", "threads" };

DYN_MUST_USE static int nn_mm_opts(JSContext* ctx, JSValueConst opts, int into, nn_job* j, const char* fn)
{
    JSValue v;
    double d;
    int flag;
    j->tb = 1;
    j->alpha = 1.0f;
    if (!JS_IsObject(opts))
        return 0;
    flag = j->ta;
    if (dyn_opt_bool(ctx, opts, "transA", fn, &flag))
        return -1;
    j->ta = flag;
    flag = j->tb;
    if (dyn_opt_bool(ctx, opts, "transB", fn, &flag))
        return -1;
    j->tb = flag;
    v = JS_GetPropertyStr(ctx, opts, "alpha");
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v)) {
        if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v)) {
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "%s: alpha must be a number", fn);
            JS_FreeValue(ctx, v);
            return -1;
        }
        j->alpha = (float)d;
    }
    JS_FreeValue(ctx, v);
    if (into) {
        v = JS_GetPropertyStr(ctx, opts, "beta");
        if (JS_IsException(v))
            return -1;
        if (!JS_IsUndefined(v)) {
            if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v)) {
                if (!JS_HasException(ctx))
                    JS_ThrowTypeError(ctx, "%s: beta must be a number", fn);
                JS_FreeValue(ctx, v);
                return -1;
            }
            j->beta = (float)d;
        }
        JS_FreeValue(ctx, v);
    }
    v = JS_GetPropertyStr(ctx, opts, "threads");
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v)) {
        if (nn_int_value(ctx, v, fn, "threads", 1, NN_MAX_THREADS, &d)) {
            JS_FreeValue(ctx, v);
            return -1;
        }
        j->threads = (unsigned)d;
    }
    JS_FreeValue(ctx, v);
    return 0;
}

DYN_MUST_USE static int nn_matmul_check(JSContext* ctx, nn_job* j, const char* fn)
{
    nn_t *a = j->a, *b = j->b;
    size_t ka, kb;
    if (a->ndim != 2 || b->ndim != 2) {
        JS_ThrowRangeError(ctx, "%s: both tensors must have rank 2 (a is %d-dimensional, b is %d-dimensional)", fn, a->ndim, b->ndim);
        return -1;
    }
    if (!nn_is_float(a->dtype)) {
        JS_ThrowTypeError(ctx, "%s: a must be f32, f16 or bf16 (got %s)", fn, nn_dtype_name(a->dtype));
        return -1;
    }
    if (!nn_is_float(b->dtype) && !nn_is_block(b->dtype)) {
        JS_ThrowTypeError(ctx, "%s: b must be f32, f16, bf16, q8_0 or q4_0 (got %s)", fn, nn_dtype_name(b->dtype));
        return -1;
    }
    if (nn_is_block(b->dtype) && (!j->tb || j->ta || a->dtype != TK_F32)) {
        JS_ThrowTypeError(ctx, "%s: a quantized b needs an f32 a, transA false and transB true (weights stored [out, in])", fn);
        return -1;
    }
    j->m = j->ta ? a->shape[1] : a->shape[0];
    ka = j->ta ? a->shape[0] : a->shape[1];
    j->n = j->tb ? b->shape[0] : b->shape[1];
    kb = j->tb ? b->shape[1] : b->shape[0];
    if (ka != kb) {
        JS_ThrowRangeError(ctx, "%s: inner dimensions differ (a has %zu, b has %zu)", fn, ka, kb);
        return -1;
    }
    j->k = ka;
    j->work = 2.0 * (double)j->m * (double)j->n * (double)j->k;
    return 0;
}

static JSValue nn_start(JSContext* ctx, nn_job* j, JSValueConst a, JSValueConst b, JSValueConst out)
{
    JSValue p;
    if ((j->a && dyn_res_lock(ctx, a, nn_class_id, 0, &j->la) < 0)
        || (j->b && dyn_res_lock(ctx, b, nn_class_id, 0, &j->lb) < 0)
        || dyn_res_lock(ctx, out, nn_class_id, 1, &j->lout) < 0) {
        nn_job_release(ctx, j);
        return JS_EXCEPTION;
    }
    p = dyn_fiber_start(ctx, nn_job_entry, j);
    if (JS_IsException(p))
        nn_job_release(ctx, j);
    return p;
}

static JSValue nn_matmul_common(JSContext* ctx, int argc, JSValueConst* argv, int into)
{
    const char* fn = into ? "nn.matmulInto" : "nn.matmul";
    int base = into ? 1 : 0;
    nn_job* j;
    nn_t* o;
    JSValue out = JS_UNDEFINED, p;
    size_t oshape[2];
    if (argc < base + 2) {
        JS_ThrowTypeError(ctx, into ? "nn.matmulInto(out, a, b, opts?): three tensors are required" : "nn.matmul(a, b, opts?): two tensors are required");
        return nn_rejected(ctx);
    }
    j = (nn_job*)calloc(1, sizeof *j);
    if (!j) {
        JS_ThrowOutOfMemory(ctx);
        return nn_rejected(ctx);
    }
    j->op = into ? NN_OP_INTO : NN_OP_MATMUL;
    j->la.obj = j->lb.obj = j->lout.obj = JS_UNDEFINED;
    j->a = nn_arg(ctx, argv[base], fn, "a", &j->ra);
    j->b = j->a ? nn_arg(ctx, argv[base + 1], fn, "b", &j->rb) : NULL;
    if (!j->a || !j->b)
        goto fail;
    if (dyn_opts_bag(ctx, argc, argv, base + 2, into ? nn_into_keys : nn_mm_keys, (int)(into ? countof(nn_into_keys) : countof(nn_mm_keys)), fn)
        || nn_mm_opts(ctx, argc > base + 2 ? argv[base + 2] : JS_UNDEFINED, into, j, fn)
        || nn_matmul_check(ctx, j, fn))
        goto fail;
    if (dyn_res_is_writing(j->ra) || dyn_res_is_writing(j->rb)) {
        JS_ThrowTypeError(ctx, "%s: an input tensor is being written by an in-flight operation; await it first", fn);
        goto fail;
    }
    if (into) {
        o = nn_arg(ctx, argv[0], fn, "out", &j->ro);
        if (!o)
            goto fail;
        if (o == j->a || o == j->b) {
            JS_ThrowTypeError(ctx, "%s: out must not be the same tensor as a or b", fn);
            goto fail;
        }
        if (o->dtype != TK_F32 || o->ndim != 2 || o->shape[0] != j->m || o->shape[1] != j->n) {
            JS_ThrowRangeError(ctx, "%s: out must be an f32 tensor of shape [%zu, %zu]", fn, j->m, j->n);
            goto fail;
        }
        if (o->ro) {
            JS_ThrowTypeError(ctx, "%s: out is a read-only tensor (it aliases a loaded file)", fn);
            goto fail;
        }
        if (dyn_res_is_locked(j->ro)) {
            JS_ThrowTypeError(ctx, "%s: out is in use by an in-flight operation; await it first", fn);
            goto fail;
        }
        out = JS_DupValue(ctx, argv[0]);
    } else {
        oshape[0] = j->m;
        oshape[1] = j->n;
        o = nn_alloc(ctx, TK_F32, 2, oshape);
        if (!o)
            goto fail;
        out = nn_wrap(ctx, o);
        if (JS_IsException(out))
            goto fail;
        j->ro = dyn_res_get(ctx, out, nn_class_id);
        if (!j->ro) {
            JS_FreeValue(ctx, out);
            goto fail;
        }
    }
    j->out = o;
    p = nn_start(ctx, j, argv[base], argv[base + 1], out);
    JS_FreeValue(ctx, out);
    return JS_IsException(p) ? nn_rejected(ctx) : p;
fail:
    free(j);
    return nn_rejected(ctx);
}

static JSValue nn_matmul(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    return nn_matmul_common(ctx, argc, argv, 0);
}

static JSValue nn_matmul_into(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    return nn_matmul_common(ctx, argc, argv, 1);
}

static JSValue nn_convert_common(JSContext* ctx, int argc, JSValueConst* argv, int quant)
{
    const char* fn = quant ? "nn.quantize" : "nn.dequantize";
    nn_job* j;
    nn_t* o = NULL;
    JSValue out, p;
    int dt = TK_F32;
    j = (nn_job*)calloc(1, sizeof *j);
    if (!j) {
        JS_ThrowOutOfMemory(ctx);
        return nn_rejected(ctx);
    }
    j->op = quant ? NN_OP_QUANT : NN_OP_DEQUANT;
    j->la.obj = j->lb.obj = j->lout.obj = JS_UNDEFINED;
    if (argc < 1) {
        JS_ThrowTypeError(ctx, "%s: a Tensor is required", fn);
        goto fail;
    }
    j->a = nn_arg(ctx, argv[0], fn, "tensor", &j->ra);
    if (!j->a)
        goto fail;
    if (dyn_res_is_writing(j->ra)) {
        JS_ThrowTypeError(ctx, "%s: the tensor is being written by an in-flight operation; await it first", fn);
        goto fail;
    }
    if (quant) {
        if (argc < 2) {
            JS_ThrowTypeError(ctx, "%s: a format (\"q8_0\" or \"q4_0\") is required", fn);
            goto fail;
        }
        if (nn_parse_dtype(ctx, argv[1], fn, &dt))
            goto fail;
        if (!nn_is_block(dt)) {
            JS_ThrowRangeError(ctx, "%s: format must be \"q8_0\" or \"q4_0\"", fn);
            goto fail;
        }
        if (!nn_is_float(j->a->dtype)) {
            JS_ThrowTypeError(ctx, "%s: the tensor must be f32, f16 or bf16 (got %s)", fn, nn_dtype_name(j->a->dtype));
            goto fail;
        }
    }
    o = nn_alloc(ctx, dt, j->a->ndim, j->a->shape);
    if (!o)
        goto fail;
    out = nn_wrap(ctx, o);
    if (JS_IsException(out))
        goto fail;
    j->ro = dyn_res_get(ctx, out, nn_class_id);
    if (!j->ro) {
        JS_FreeValue(ctx, out);
        goto fail;
    }
    j->out = o;
    j->work = (double)j->a->n * 64.0;
    p = nn_start(ctx, j, argv[0], JS_UNDEFINED, out);
    JS_FreeValue(ctx, out);
    return JS_IsException(p) ? nn_rejected(ctx) : p;
fail:
    free(j);
    return nn_rejected(ctx);
}

static JSValue nn_quantize(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    return nn_convert_common(ctx, argc, argv, 1);
}

static JSValue nn_dequantize(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    return nn_convert_common(ctx, argc, argv, 0);
}

static JSValue nn_kernel(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    return JS_NewString(ctx, tk_kern_best()->name);
}

static const JSCFunctionListEntry nn_proto[] = {
    JS_CFUNC_DEF("toFloat32Array", 0, nn_to_f32),
    JS_CFUNC_DEF("toBytes", 0, nn_to_bytes),
    JS_CGETSET_DEF("dtype", nn_get_dtype, NULL),
    JS_CGETSET_DEF("shape", nn_get_shape, NULL),
    JS_CGETSET_DEF("size", nn_get_size, NULL),
    JS_CGETSET_DEF("byteLength", nn_get_bytes, NULL),
};

DYN_MUST_USE static int nn_init_module(JSContext* ctx, JSModuleDef* m)
{
    JSValue proto, ctor;
    int rc;
    if (dyn_register_class(ctx, m, &nn_class_id, &nn_class, nn_proto, countof(nn_proto), nn_ctor, "Tensor") < 0)
        return -1;
    proto = JS_GetClassProto(ctx, nn_class_id);
    ctor = JS_GetPropertyStr(ctx, proto, "constructor");
    JS_FreeValue(ctx, proto);
    if (JS_IsException(ctor) || !JS_IsFunction(ctx, ctor)) {
        JS_FreeValue(ctx, ctor);
        return -1;
    }
    rc = JS_DefinePropertyValueStr(ctx, ctor, "from", JS_NewCFunction(ctx, nn_from, "from", 1), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    if (rc >= 0)
        rc = JS_DefinePropertyValueStr(ctx, ctor, "fromBytes", JS_NewCFunction(ctx, nn_from_bytes, "fromBytes", 3), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
#if defined(CONFIG_NATIVE_MODULE_MATHX)
    if (rc >= 0)
        rc = JS_DefinePropertyValueStr(ctx, ctor, "fromNDArray", JS_NewCFunction(ctx, nn_from_ndarray, "fromNDArray", 1), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
#endif
    JS_FreeValue(ctx, ctor);
    if (rc < 0)
        return -1;
    if (nn_st_init(ctx, m) < 0 || nn_bert_init(ctx, m) < 0 || nn_ops_init(ctx, m) < 0
        || nn_conv_init(ctx, m) < 0 || nn_seq_init(ctx, m) < 0
        || nn_vision_init(ctx, m) < 0 || nn_ctc_init(ctx, m) < 0 || nn_rope_init(ctx, m) < 0)
        return -1;
    if (JS_SetModuleExport(ctx, m, "matmul", JS_NewCFunction(ctx, nn_matmul, "matmul", 2)) < 0
        || JS_SetModuleExport(ctx, m, "matmulInto", JS_NewCFunction(ctx, nn_matmul_into, "matmulInto", 3)) < 0
        || JS_SetModuleExport(ctx, m, "quantize", JS_NewCFunction(ctx, nn_quantize, "quantize", 2)) < 0
        || JS_SetModuleExport(ctx, m, "dequantize", JS_NewCFunction(ctx, nn_dequantize, "dequantize", 1)) < 0
        || JS_SetModuleExport(ctx, m, "kernel", JS_NewCFunction(ctx, nn_kernel, "kernel", 0)) < 0)
        return -1;
    return 0;
}

int js_nat_init_nn(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:nn", nn_init_module);
    if (!m)
        return -1;
    if (JS_AddModuleExport(ctx, m, "Tensor") < 0 || JS_AddModuleExport(ctx, m, "matmul") < 0 || JS_AddModuleExport(ctx, m, "matmulInto") < 0
        || JS_AddModuleExport(ctx, m, "quantize") < 0 || JS_AddModuleExport(ctx, m, "dequantize") < 0 || JS_AddModuleExport(ctx, m, "kernel") < 0)
        return -1;
    if (nn_st_exports(ctx, m) < 0 || nn_bert_exports(ctx, m) < 0 || nn_ops_exports(ctx, m) < 0
        || nn_conv_exports(ctx, m) < 0 || nn_seq_exports(ctx, m) < 0
        || nn_vision_exports(ctx, m) < 0 || nn_ctc_exports(ctx, m) < 0 || nn_rope_exports(ctx, m) < 0)
        return -1;
    return 0;
}

#endif
