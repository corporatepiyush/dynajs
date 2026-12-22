#include "mathx-internal.h"
#include "mathx-nd.h"
#include "core/dyn-tensork.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MATHX) && defined(CONFIG_NATIVE_MODULE_NN)

#include "../nn/nn-interop.h"

static int mx_default_nd_dtype(int tk_dt)
{
    switch (tk_dt) {
    case TK_F16: return DYN_ND_F16;
    case TK_BF16: return DYN_ND_BF16;
    case TK_I8: return DYN_ND_I8;
    default: return DYN_ND_F32;
    }
}

static void mx_write_from_f32(void* dst, int nd_dt, const float* src, size_t n)
{
    size_t i;
    switch (nd_dt) {
    case DYN_ND_F64:
        for (i = 0; i < n; i++) ((double*)dst)[i] = (double)src[i];
        break;
    case DYN_ND_F32:
        memcpy(dst, src, n * sizeof(float));
        break;
    case DYN_ND_F16:
        tk_f32_to_f16_n((uint16_t*)dst, src, n);
        break;
    case DYN_ND_BF16:
        tk_f32_to_bf16_n((uint16_t*)dst, src, n);
        break;
    case DYN_ND_I32:
        for (i = 0; i < n; i++) {
            float x = src[i];
            ((int32_t*)dst)[i] = (x != x) ? 0 : (x >= 2147483648.0f ? INT32_MAX : (x <= -2147483648.0f ? INT32_MIN : (int32_t)truncf(x)));
        }
        break;
    case DYN_ND_I16:
        for (i = 0; i < n; i++) {
            float x = src[i];
            ((int16_t*)dst)[i] = (x != x) ? 0 : (x >= 32767.0f ? INT16_MAX : (x <= -32768.0f ? INT16_MIN : (int16_t)truncf(x)));
        }
        break;
    case DYN_ND_I8:
        for (i = 0; i < n; i++) {
            float x = src[i];
            ((int8_t*)dst)[i] = (x != x) ? 0 : (x >= 127.0f ? 127 : (x <= -128.0f ? -128 : (int8_t)truncf(x)));
        }
        break;
    case DYN_ND_U8:
        for (i = 0; i < n; i++) {
            float x = src[i];
            ((uint8_t*)dst)[i] = (x != x || x <= 0.0f) ? 0u : (x >= 255.0f ? 255u : (uint8_t)truncf(x));
        }
        break;
    default:
        for (i = 0; i < n; i++) ((uint8_t*)dst)[i] = (src[i] != 0.0f && src[i] == src[i]) ? 1u : 0u;
        break;
    }
}

JSValue dyna_nd_from_tensor(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* fn = "NDArray.fromTensor";
    tk_tensor_t tk;
    int is_writing = 0, dst_dt;
    void* data = NULL;
    size_t n;
    JSValue nd;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "%s: expected (tensor[, dtype])", fn);
    if (dyn_nn_tensor_inspect(ctx, argv[0], fn, &tk, &is_writing) < 0)
        return JS_EXCEPTION;
    if (is_writing)
        return JS_ThrowTypeError(ctx, "%s: the tensor is being written by an in-flight operation; await it first", fn);
    dst_dt = mx_default_nd_dtype(tk.dtype);
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        dst_dt = dyna_nd_parse_dtype(ctx, argv[1], dst_dt);
        if (dst_dt < 0)
            return JS_EXCEPTION;
    }
    n = (size_t)tk.size;
    nd = dyna_nd_new(ctx, dst_dt, tk.ndim, tk.shape, &data);
    if (JS_IsException(nd))
        return JS_EXCEPTION;
    if (n > 0u) {
        if (!data) {
            JS_FreeValue(ctx, nd);
            return JS_ThrowInternalError(ctx, "%s: null output buffer", fn);
        }
        int exact = (tk.dtype == TK_F32 && dst_dt == DYN_ND_F32)
            || (tk.dtype == TK_F16 && dst_dt == DYN_ND_F16)
            || (tk.dtype == TK_BF16 && dst_dt == DYN_ND_BF16)
            || (tk.dtype == TK_I8 && dst_dt == DYN_ND_I8);
        if (exact) {
            memcpy(data, tk.base, n * dyn_nd_esize(dst_dt));
        } else if (dst_dt == DYN_ND_F32) {
            dyn_nn_tensor_widen(&tk, (float*)data);
        } else {
            size_t tmp_bytes = 0;
            if (DYN_CKD_MUL(&tmp_bytes, n, sizeof(float))) {
                JS_FreeValue(ctx, nd);
                return JS_ThrowRangeError(ctx, "%s: tensor too large", fn);
            }
            float* tmp = (float*)malloc(tmp_bytes);
            if (!tmp) {
                JS_FreeValue(ctx, nd);
                return JS_ThrowOutOfMemory(ctx);
            }
            dyn_nn_tensor_widen(&tk, tmp);
            mx_write_from_f32(data, dst_dt, tmp, n);
            free(tmp);
        }
    }
    return nd;
}

#endif
