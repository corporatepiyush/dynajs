#include "nn-internal.h"
#include "dyna-arg.h"
#include "cutils.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_NN)

#include <math.h>

static int nn_rope_stop(void* arg)
{
    return JS_CheckInterrupt((JSContext*)arg) != 0;
}

static int opt_f64_rope(JSContext* ctx, JSValueConst opts, const char* key, const char* fn, double def, double* out)
{
    JSValue v = JS_GetPropertyStr(ctx, opts, key);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v)) {
        *out = def;
        return 0;
    }
    int rc = dyn_arg_num(ctx, v, fn, key, out);
    JS_FreeValue(ctx, v);
    return rc;
}

static JSValue nn_op_rope(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "posOffset", "theta", "scale", "interleaved" };
    (void)this_val;
    if (argc < 5 || argc > 6)
        return JS_ThrowTypeError(ctx, "rope: expected (out, x, seqLen, nHeads, headDim[, opts])");
    int64_t sl_i = 0, nh_i = 0, hd_i = 0, pos_i = 0;
    double theta = 10000.0, scale = 1.0;
    int interleaved = 0;
    if (dyn_arg_int(ctx, argv[2], "rope", "seqLen", 0, INT32_MAX, &sl_i) < 0
        || dyn_arg_int(ctx, argv[3], "rope", "nHeads", 0, INT32_MAX, &nh_i) < 0
        || dyn_arg_int(ctx, argv[4], "rope", "headDim", 0, INT32_MAX, &hd_i) < 0)
        return JS_EXCEPTION;
    if (argc == 6 && !JS_IsUndefined(argv[5]) && !JS_IsNull(argv[5])) {
        if (dyn_opts_bag(ctx, argc, argv, 5, keys, (int)countof(keys), "rope") < 0)
            return JS_EXCEPTION;
        JSValue pv = JS_GetPropertyStr(ctx, argv[5], "posOffset");
        if (JS_IsException(pv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(pv)) {
            int64_t max_pos = (sizeof(size_t) < 8u && (uint64_t)SIZE_MAX < (uint64_t)DYN_ARG_SAFE_MAX)
                ? (int64_t)SIZE_MAX : DYN_ARG_SAFE_MAX;
            int prc = dyn_arg_int(ctx, pv, "rope", "posOffset", 0, max_pos, &pos_i);
            JS_FreeValue(ctx, pv);
            if (prc < 0)
                return JS_EXCEPTION;
        }
        if (opt_f64_rope(ctx, argv[5], "theta", "rope", 10000.0, &theta) < 0
            || opt_f64_rope(ctx, argv[5], "scale", "rope", 1.0, &scale) < 0
            || dyn_opt_bool(ctx, argv[5], "interleaved", "rope", &interleaved) < 0)
            return JS_EXCEPTION;
    }
    if ((hd_i & 1) != 0)
        return JS_ThrowRangeError(ctx, "rope: headDim must be even");
    if (!isfinite(theta) || theta < 1.0)
        return JS_ThrowRangeError(ctx, "rope: theta must be finite and >= 1");
    if (!isfinite(scale) || !(scale > 0.0))
        return JS_ThrowRangeError(ctx, "rope: scale must be finite and > 0");

    DynTaView out, in;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_WRITE, "rope", "out", &out) < 0
        || dyn_ta_view(ctx, argv[1], DYN_TA_F32 | DYN_TA_NO_SAB, "rope", "x", &in) < 0)
        return JS_EXCEPTION;
    size_t sl = (size_t)sl_i, nh = (size_t)nh_i, hd = (size_t)hd_i, pos = (size_t)pos_i, need = 0;
    if (DYN_CKD_MUL(&need, sl, nh) || DYN_CKD_MUL(&need, need, hd))
        return JS_ThrowRangeError(ctx, "rope: dimensions overflow");
    if (in.n != need || out.n != need)
        return JS_ThrowRangeError(ctx, "rope: buffer length mismatch");
    if (dyn_ta_overlap(&out, &in) && out.base != in.base)
        return JS_ThrowRangeError(ctx, "rope: illegal partial buffer overlap");

    int rc = tk_rope((float*)out.ptr, (const float*)in.ptr, sl, nh, hd, pos, theta, scale, interleaved, nn_rope_stop, ctx);
    if (rc == TK_ECANCEL)
        return JS_EXCEPTION;
    if (rc == TK_ENOMEM)
        return JS_ThrowOutOfMemory(ctx);
    if (rc == TK_EOVERFLOW)
        return JS_ThrowRangeError(ctx, "rope: posOffset + seqLen overflows safe integer range");
    if (rc != TK_OK)
        return JS_ThrowRangeError(ctx, "rope: invalid arguments");
    return JS_DupValue(ctx, argv[0]);
}

static const JSCFunctionListEntry nn_rope_funcs[] = {
    JS_CFUNC_DEF("rope", 5, nn_op_rope),
};

int nn_rope_exports(JSContext* ctx, JSModuleDef* m)
{
    return JS_AddModuleExportList(ctx, m, nn_rope_funcs, (int)countof(nn_rope_funcs));
}

int nn_rope_init(JSContext* ctx, JSModuleDef* m)
{
    return JS_SetModuleExportList(ctx, m, nn_rope_funcs, (int)countof(nn_rope_funcs));
}

#endif
