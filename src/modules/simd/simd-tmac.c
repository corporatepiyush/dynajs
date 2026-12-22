#include "simd-internal.h"
#include "dyna-arg.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_SIMD)

static int simd_tmac_stop(void* arg)
{
    JSContext* ctx = (JSContext*)arg;
    return JS_CheckInterrupt(ctx) != 0;
}

static JSValue js_simd_lut_gemm(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynTaView out, wp, act, scales = { 0 };
    int64_t m = 0, n = 0, k = 0, bits = 2;
    int has_scales = 0;

    (void)this_val;
    if (argc < 6 || argc > 8)
        return JS_ThrowTypeError(ctx, "lutGemm: expected (out, wPacked, act, m, n, k[, bits[, scales]])");
    int64_t dim_max = (sizeof(size_t) >= 8u) ? DYN_ARG_SAFE_MAX : (int64_t)SIZE_MAX;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_WRITE, "lutGemm", "out", &out)
        || dyn_ta_view(ctx, argv[1], DYN_TA_U8 | DYN_TA_NO_SAB, "lutGemm", "wPacked", &wp)
        || dyn_ta_view(ctx, argv[2], DYN_TA_F32 | DYN_TA_NO_SAB, "lutGemm", "act", &act)
        || dyn_arg_int(ctx, argv[3], "lutGemm", "m", 0, dim_max, &m)
        || dyn_arg_int(ctx, argv[4], "lutGemm", "n", 0, dim_max, &n)
        || dyn_arg_int(ctx, argv[5], "lutGemm", "k", 0, dim_max, &k))
        return JS_EXCEPTION;
    if (argc >= 7 && !JS_IsUndefined(argv[6])) {
        if (dyn_arg_int(ctx, argv[6], "lutGemm", "bits", 1, 4, &bits))
            return JS_EXCEPTION;
    }
    if (bits != 1 && bits != 2 && bits != 4)
        return JS_ThrowRangeError(ctx, "lutGemm: bits must be 1, 2, or 4");
    if (bits == 1 && (k & 7) != 0)
        return JS_ThrowRangeError(ctx, "lutGemm: k must be a multiple of 8 for 1-bit weights");
    if ((bits == 2 || bits == 4) && (k & 3) != 0)
        return JS_ThrowRangeError(ctx, "lutGemm: k must be a multiple of 4 for 2-bit/4-bit weights");
    if (argc >= 8 && !JS_IsUndefined(argv[7]) && !JS_IsNull(argv[7])) {
        if (dyn_ta_view(ctx, argv[7], DYN_TA_F32 | DYN_TA_NO_SAB, "lutGemm", "scales", &scales))
            return JS_EXCEPTION;
        has_scales = 1;
    }
    size_t ms = (size_t)m, ns = (size_t)n, ks = (size_t)k;
    size_t row_bytes = (bits == 1) ? (ks / 8u) : ((bits == 2) ? (ks / 4u) : (ks / 2u));
    size_t need_out = 0, need_w = 0, need_a = 0;
    if (DYN_CKD_MUL(&need_out, ms, ns) || DYN_CKD_MUL(&need_w, ms, row_bytes) || DYN_CKD_MUL(&need_a, ns, ks))
        return JS_ThrowRangeError(ctx, "lutGemm: dimensions overflow");
    if (out.n < need_out)
        return JS_ThrowRangeError(ctx, "lutGemm: out must hold at least m * n floats");
    if (wp.n < need_w)
        return JS_ThrowRangeError(ctx, "lutGemm: wPacked is too small for m, k, and bits");
    if (act.n < need_a)
        return JS_ThrowRangeError(ctx, "lutGemm: act must hold at least n * k floats");
    if (has_scales && scales.n < ms)
        return JS_ThrowRangeError(ctx, "lutGemm: scales must hold at least m floats");
    if (dyn_ta_overlap(&out, &wp) || dyn_ta_overlap(&out, &act) || (has_scales && dyn_ta_overlap(&out, &scales)))
        return JS_ThrowRangeError(ctx, "lutGemm: out must not overlap inputs");

    int rc = simd_lut_gemm_f32((float*)out.ptr, wp.base, (const float*)act.ptr,
        has_scales ? (const float*)scales.ptr : NULL, ms, ns, ks, (int)bits, simd_tmac_stop, ctx);
    if (rc == -2)
        return JS_EXCEPTION;
    if (rc != 0)
        return JS_ThrowRangeError(ctx, "lutGemm: invalid arguments");
    return JS_DupValue(ctx, argv[0]);
}

static JSValue js_simd_token_merge(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynTaView out, tokens, sizes = { 0 }, out_sizes = { 0 };
    int64_t n = 0, d = 0, r = 0;
    int has_sizes = 0, has_out_sizes = 0;

    (void)this_val;
    if (argc < 5 || argc > 7)
        return JS_ThrowTypeError(ctx, "tokenMerge: expected (out, tokens, n, d, r[, sizes[, outSizes]])");
    int64_t dim_max = (sizeof(size_t) >= 8u) ? DYN_ARG_SAFE_MAX : (int64_t)SIZE_MAX;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_WRITE, "tokenMerge", "out", &out)
        || dyn_ta_view(ctx, argv[1], DYN_TA_F32 | DYN_TA_NO_SAB, "tokenMerge", "tokens", &tokens)
        || dyn_arg_int(ctx, argv[2], "tokenMerge", "n", 2, dim_max, &n)
        || dyn_arg_int(ctx, argv[3], "tokenMerge", "d", 1, dim_max, &d)
        || dyn_arg_int(ctx, argv[4], "tokenMerge", "r", 0, dim_max, &r))
        return JS_EXCEPTION;
    if (r > n / 2)
        return JS_ThrowRangeError(ctx, "tokenMerge: r must be in [0, floor(n / 2)]");
    if (argc >= 6 && !JS_IsUndefined(argv[5]) && !JS_IsNull(argv[5])) {
        if (dyn_ta_view(ctx, argv[5], DYN_TA_F32 | DYN_TA_NO_SAB, "tokenMerge", "sizes", &sizes))
            return JS_EXCEPTION;
        has_sizes = 1;
    }
    if (argc >= 7 && !JS_IsUndefined(argv[6]) && !JS_IsNull(argv[6])) {
        if (dyn_ta_view(ctx, argv[6], DYN_TA_F32 | DYN_TA_WRITE, "tokenMerge", "outSizes", &out_sizes))
            return JS_EXCEPTION;
        has_out_sizes = 1;
    }
    size_t ns = (size_t)n, ds = (size_t)d, rs = (size_t)r, out_rows = ns - rs;
    size_t need_in = 0, need_out = 0;
    if (DYN_CKD_MUL(&need_in, ns, ds) || DYN_CKD_MUL(&need_out, out_rows, ds))
        return JS_ThrowRangeError(ctx, "tokenMerge: dimensions overflow");
    if (tokens.n < need_in)
        return JS_ThrowRangeError(ctx, "tokenMerge: tokens must hold at least n * d floats");
    if (out.n < need_out)
        return JS_ThrowRangeError(ctx, "tokenMerge: out must hold at least (n - r) * d floats");
    if (has_sizes && sizes.n < ns)
        return JS_ThrowRangeError(ctx, "tokenMerge: sizes must hold at least n floats");
    if (has_out_sizes && out_sizes.n < out_rows)
        return JS_ThrowRangeError(ctx, "tokenMerge: outSizes must hold at least n - r floats");
    if (dyn_ta_overlap(&out, &tokens) || (has_sizes && dyn_ta_overlap(&out, &sizes))
        || (has_out_sizes && (dyn_ta_overlap(&out_sizes, &tokens) || dyn_ta_overlap(&out_sizes, &out) || (has_sizes && dyn_ta_overlap(&out_sizes, &sizes)))))
        return JS_ThrowRangeError(ctx, "tokenMerge: output buffers must not overlap inputs or each other");

    int rc = simd_token_merge_f32((float*)out.ptr, has_out_sizes ? (float*)out_sizes.ptr : NULL,
        (const float*)tokens.ptr, has_sizes ? (const float*)sizes.ptr : NULL,
        ns, ds, rs, simd_tmac_stop, ctx);
    if (rc == -2)
        return JS_EXCEPTION;
    if (rc == -3)
        return JS_ThrowOutOfMemory(ctx);
    if (rc == -4)
        return JS_ThrowRangeError(ctx, "tokenMerge: dimensions overflow");
    if (rc != 0)
        return JS_ThrowRangeError(ctx, "tokenMerge: invalid sizes (must be finite and > 0)");
    return JS_DupValue(ctx, argv[0]);
}

const JSCFunctionListEntry simd_tmac_funcs[] = {
    JS_CFUNC_DEF("lutGemm", 6, js_simd_lut_gemm),
    JS_CFUNC_DEF("tokenMerge", 5, js_simd_token_merge),
};

const int simd_tmac_funcs_n = (int)countof(simd_tmac_funcs);

#endif
