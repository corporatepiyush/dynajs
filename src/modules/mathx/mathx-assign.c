#include "mathx-internal.h"
#include "mathx-nd.h"
#include "dyna-arg.h"
#include "core/mathxk/mathxk-assign.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MATHX)

static int mx_stop_cb(void* arg)
{
    return JS_CheckInterrupt((JSContext*)arg) != 0;
}

JSValue dyn_mathx_new_u32_ta(JSContext* ctx, size_t n, const uint32_t* src, const char* fn)
{
    if (n > (size_t)INT32_MAX / sizeof(uint32_t))
        return JS_ThrowRangeError(ctx, "%s: output too large", fn);
    JSValue len = JS_NewFloat64(ctx, (double)n);
    JSValue arr = JS_NewTypedArray(ctx, 1, &len, JS_TYPED_ARRAY_UINT32);
    JS_FreeValue(ctx, len);
    if (JS_IsException(arr))
        return JS_EXCEPTION;
    if (n > 0u && src) {
        size_t off = 0, bytes = 0, bpe = 0, sz = 0;
        JSValue ab = JS_GetTypedArrayBuffer(ctx, arr, &off, &bytes, &bpe);
        if (JS_IsException(ab)) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        uint8_t* p = JS_GetArrayBuffer(ctx, &sz, ab);
        JS_FreeValue(ctx, ab);
        if (!p || off > sz || bytes > sz - off || bytes < n * sizeof(uint32_t)) {
            JS_FreeValue(ctx, arr);
            return JS_ThrowInternalError(ctx, "%s: alloc failed", fn);
        }
        memcpy(p + off, src, n * sizeof(uint32_t));
    }
    return arr;
}

JSValue dyn_numopt_linear_sum_assignment(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "maximize" };
    (void)this_val;
    if (argc < 1 || argc > 2)
        return JS_ThrowTypeError(ctx, "mathx.numopt.linearSumAssignment: expected (costMatrix[, opts])");
    int maximize = 0;
    if (argc == 2 && !JS_IsUndefined(argv[1])) {
        if (dyn_opts_bag(ctx, argc, argv, 1, keys, (int)countof(keys), "mathx.numopt.linearSumAssignment") < 0)
            return JS_EXCEPTION;
        JSValue mv = JS_GetPropertyStr(ctx, argv[1], "maximize");
        if (JS_IsException(mv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(mv)) {
            if (!JS_IsBool(mv)) {
                JS_FreeValue(ctx, mv);
                return JS_ThrowTypeError(ctx, "mathx.numopt.linearSumAssignment: maximize must be a boolean");
            }
            maximize = JS_ToBool(ctx, mv);
        }
        JS_FreeValue(ctx, mv);
    }

    dyn_nd_t nd;
    JSValue keep = dyna_nd_from_value(ctx, argv[0], -1, &nd);
    if (JS_IsException(keep))
        return JS_EXCEPTION;
    if (nd.ndim != 2) {
        JS_FreeValue(ctx, keep);
        return JS_ThrowRangeError(ctx, "mathx.numopt.linearSumAssignment: expected 2-D matrix");
    }
    size_t rows = (size_t)nd.shape[0];
    size_t cols = (size_t)nd.shape[1];
    size_t n = rows < cols ? rows : cols;
    size_t total = 0;
    if (rows > 0u && cols > 0u) {
        if (DYN_CKD_MUL(&total, rows, cols) || total > DYN_MX_ASSIGN_MAX_ELEMS
            || rows >= (size_t)UINT32_MAX || cols >= (size_t)UINT32_MAX) {
            JS_FreeValue(ctx, keep);
            return JS_ThrowRangeError(ctx, "mathx.numopt.linearSumAssignment: matrix exceeds maximum supported size");
        }
    }
    double* mat = NULL;
    uint32_t* ri = NULL;
    uint32_t* ci = NULL;
    JSValue ret = JS_EXCEPTION;
    if (total > 0u) {
        size_t bytes = 0;
        if (DYN_CKD_MUL(&bytes, total, sizeof(double))) {
            JS_ThrowRangeError(ctx, "mathx.numopt.linearSumAssignment: matrix too large");
            goto done;
        }
        mat = (double*)malloc(bytes);
        if (!mat) {
            JS_ThrowOutOfMemory(ctx);
            goto done;
        }
        dyn_nd_to_f64(&nd, mat);
        JS_FreeValue(ctx, keep);
        keep = JS_UNDEFINED;
    } else {
        JS_FreeValue(ctx, keep);
        keep = JS_UNDEFINED;
    }
    if (n > 0u) {
        ri = (uint32_t*)calloc(n, sizeof(uint32_t));
        ci = (uint32_t*)calloc(n, sizeof(uint32_t));
        if (!ri || !ci) {
            JS_ThrowOutOfMemory(ctx);
            goto done;
        }
    }
    size_t out_n = 0;
    double out_total = 0.0;
    int rc = dyn_mx_linear_sum_assignment(mat, rows, cols, maximize, ri, ci, &out_n, &out_total, mx_stop_cb, ctx);
    if (rc != DYN_MX_OK) {
        if (rc == DYN_MX_EINTR)
            goto done;
        if (rc == DYN_MX_ENOMEM)
            JS_ThrowOutOfMemory(ctx);
        else if (rc == DYN_MX_ERANGE)
            JS_ThrowRangeError(ctx, "mathx.numopt.linearSumAssignment: matrix exceeds maximum supported size");
        else if (rc == DYN_MX_EINFEAS)
            JS_ThrowRangeError(ctx, "mathx.numopt.linearSumAssignment: cost matrix is infeasible");
        else
            JS_ThrowRangeError(ctx, "mathx.numopt.linearSumAssignment: matrix contains invalid numeric entries");
        goto done;
    }
    {
        JSValue r_js = dyn_mathx_new_u32_ta(ctx, out_n, ri, "mathx.numopt.linearSumAssignment");
        if (JS_IsException(r_js))
            goto done;
        JSValue c_js = dyn_mathx_new_u32_ta(ctx, out_n, ci, "mathx.numopt.linearSumAssignment");
        if (JS_IsException(c_js)) {
            JS_FreeValue(ctx, r_js);
            goto done;
        }
        JSValue obj = JS_NewObject(ctx);
        if (JS_IsException(obj)) {
            JS_FreeValue(ctx, r_js);
            JS_FreeValue(ctx, c_js);
            goto done;
        }
        if (JS_DefinePropertyValueStr(ctx, obj, "rowInd", r_js, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, c_js);
            JS_FreeValue(ctx, obj);
            goto done;
        }
        if (JS_DefinePropertyValueStr(ctx, obj, "colInd", c_js, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, obj);
            goto done;
        }
        if (JS_DefinePropertyValueStr(ctx, obj, "cost", JS_NewFloat64(ctx, out_total), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, obj);
            goto done;
        }
        ret = obj;
    }
done:
    JS_FreeValue(ctx, keep);
    free(mat);
    free(ri);
    free(ci);
    return ret;
}

#endif
