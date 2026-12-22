#include "nn-internal.h"
#include "dyna-arg.h"
#include "cutils.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_NN)

static int nn_vis_stop(void* arg)
{
    return JS_CheckInterrupt((JSContext*)arg) != 0;
}

static JSValue nn_op_pixel_shuffle(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc != 7)
        return JS_ThrowTypeError(ctx, "pixelShuffle: expected (out, x, n, cOut, h, w, r)");
    DynTaView out, in;
    int64_t n_i = 0, c_i = 0, h_i = 0, w_i = 0, r_i = 0;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_WRITE, "pixelShuffle", "out", &out) < 0
        || dyn_ta_view(ctx, argv[1], DYN_TA_F32 | DYN_TA_NO_SAB, "pixelShuffle", "x", &in) < 0
        || dyn_arg_int(ctx, argv[2], "pixelShuffle", "n", 0, INT32_MAX, &n_i) < 0
        || dyn_arg_int(ctx, argv[3], "pixelShuffle", "cOut", 0, INT32_MAX, &c_i) < 0
        || dyn_arg_int(ctx, argv[4], "pixelShuffle", "h", 0, INT32_MAX, &h_i) < 0
        || dyn_arg_int(ctx, argv[5], "pixelShuffle", "w", 0, INT32_MAX, &w_i) < 0
        || dyn_arg_int(ctx, argv[6], "pixelShuffle", "r", 1, INT32_MAX, &r_i) < 0)
        return JS_EXCEPTION;
    size_t n = (size_t)n_i, c = (size_t)c_i, h = (size_t)h_i, w = (size_t)w_i, r = (size_t)r_i;
    size_t r2 = 0, c_in = 0, hw = 0, need = 0;
    if (DYN_CKD_MUL(&r2, r, r) || DYN_CKD_MUL(&c_in, c, r2) || DYN_CKD_MUL(&hw, h, w)
        || DYN_CKD_MUL(&need, n, c_in) || DYN_CKD_MUL(&need, need, hw))
        return JS_ThrowRangeError(ctx, "pixelShuffle: dimensions overflow");
    if (in.n != need || out.n != need)
        return JS_ThrowRangeError(ctx, "pixelShuffle: buffer length mismatch");
    if (dyn_ta_overlap(&out, &in))
        return JS_ThrowRangeError(ctx, "pixelShuffle: out must not overlap x");
    int rc = tk_pixel_shuffle((float*)out.ptr, (const float*)in.ptr, n, c, h, w, r);
    if (rc != TK_OK)
        return JS_ThrowRangeError(ctx, "pixelShuffle: invalid arguments");
    return JS_DupValue(ctx, argv[0]);
}

static JSValue nn_op_upsample2d(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "mode", "alignCorners" };
    (void)this_val;
    if (argc < 8 || argc > 9)
        return JS_ThrowTypeError(ctx, "upsample2d: expected (out, x, n, c, hIn, wIn, hOut, wOut[, opts])");
    DynTaView out, in;
    int64_t n_i = 0, c_i = 0, hi_i = 0, wi_i = 0, ho_i = 0, wo_i = 0;
    int bilinear = 0, align_corners = 0;
    if (dyn_arg_int(ctx, argv[2], "upsample2d", "n", 0, INT32_MAX, &n_i) < 0
        || dyn_arg_int(ctx, argv[3], "upsample2d", "c", 0, INT32_MAX, &c_i) < 0
        || dyn_arg_int(ctx, argv[4], "upsample2d", "hIn", 0, INT32_MAX, &hi_i) < 0
        || dyn_arg_int(ctx, argv[5], "upsample2d", "wIn", 0, INT32_MAX, &wi_i) < 0
        || dyn_arg_int(ctx, argv[6], "upsample2d", "hOut", 0, INT32_MAX, &ho_i) < 0
        || dyn_arg_int(ctx, argv[7], "upsample2d", "wOut", 0, INT32_MAX, &wo_i) < 0)
        return JS_EXCEPTION;
    if (argc == 9 && !JS_IsUndefined(argv[8]) && !JS_IsNull(argv[8])) {
        if (dyn_opts_bag(ctx, argc, argv, 8, keys, (int)countof(keys), "upsample2d") < 0)
            return JS_EXCEPTION;
        JSValue mv = JS_GetPropertyStr(ctx, argv[8], "mode");
        if (JS_IsException(mv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(mv)) {
            const char* ms = dyn_arg_cstr_nonul(ctx, mv, "upsample2d", "mode");
            JS_FreeValue(ctx, mv);
            if (!ms)
                return JS_EXCEPTION;
            if (strcmp(ms, "nearest") == 0)
                bilinear = 0;
            else if (strcmp(ms, "bilinear") == 0)
                bilinear = 1;
            else {
                JS_ThrowRangeError(ctx, "upsample2d: mode must be 'nearest' or 'bilinear'");
                JS_FreeCString(ctx, ms);
                return JS_EXCEPTION;
            }
            JS_FreeCString(ctx, ms);
        }
        if (dyn_opt_bool(ctx, argv[8], "alignCorners", "upsample2d", &align_corners) < 0)
            return JS_EXCEPTION;
        if (align_corners && !bilinear)
            return JS_ThrowRangeError(ctx, "upsample2d: alignCorners requires mode 'bilinear'");
    }
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_WRITE, "upsample2d", "out", &out) < 0
        || dyn_ta_view(ctx, argv[1], DYN_TA_F32 | DYN_TA_NO_SAB, "upsample2d", "x", &in) < 0)
        return JS_EXCEPTION;
    size_t n = (size_t)n_i, c = (size_t)c_i, hi = (size_t)hi_i, wi = (size_t)wi_i, ho = (size_t)ho_i, wo = (size_t)wo_i;
    size_t nc = 0, need_in = 0, need_out = 0;
    if (DYN_CKD_MUL(&nc, n, c) || DYN_CKD_MUL(&need_in, nc, hi) || DYN_CKD_MUL(&need_in, need_in, wi)
        || DYN_CKD_MUL(&need_out, nc, ho) || DYN_CKD_MUL(&need_out, need_out, wo))
        return JS_ThrowRangeError(ctx, "upsample2d: dimensions overflow");
    if (in.n != need_in || out.n != need_out)
        return JS_ThrowRangeError(ctx, "upsample2d: buffer length mismatch");
    if (dyn_ta_overlap(&out, &in))
        return JS_ThrowRangeError(ctx, "upsample2d: out must not overlap x");
    int rc = tk_upsample2d((float*)out.ptr, (const float*)in.ptr, n, c, hi, wi, ho, wo, bilinear, align_corners, nn_vis_stop, ctx);
    if (rc == TK_ECANCEL)
        return JS_EXCEPTION;
    if (rc == TK_ENOMEM)
        return JS_ThrowOutOfMemory(ctx);
    if (rc != TK_OK)
        return JS_ThrowRangeError(ctx, "upsample2d: invalid arguments");
    return JS_DupValue(ctx, argv[0]);
}

static const JSCFunctionListEntry nn_vision_funcs[] = {
    JS_CFUNC_DEF("pixelShuffle", 7, nn_op_pixel_shuffle),
    JS_CFUNC_DEF("upsample2d", 8, nn_op_upsample2d),
};

int nn_vision_exports(JSContext* ctx, JSModuleDef* m)
{
    return JS_AddModuleExportList(ctx, m, nn_vision_funcs, (int)countof(nn_vision_funcs));
}

int nn_vision_init(JSContext* ctx, JSModuleDef* m)
{
    return JS_SetModuleExportList(ctx, m, nn_vision_funcs, (int)countof(nn_vision_funcs));
}

#endif
