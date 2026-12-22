#include "simd-internal.h"
#include "dyna-arg.h"
#include "core/dyn-harden.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_SIMD)

#include <math.h>
#include <stdint.h>

static int check_sorted_nonneg_i32(JSContext* ctx, const char* fn, const char* what,
    const int32_t* idx, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if ((i & 65535u) == 65535u && JS_CheckInterrupt(ctx))
            return -1;
        if (idx[i] < 0) {
            JS_ThrowRangeError(ctx, "%s: %s[%zu] must be non-negative", fn, what, i);
            return -1;
        }
        if (i > 0 && idx[i] <= idx[i - 1]) {
            JS_ThrowRangeError(ctx, "%s: %s must be strictly increasing", fn, what);
            return -1;
        }
    }
    return 0;
}

static JSValue js_simd_hamming_popcnt(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynTaView a, b;
    int64_t off = 0, len = 0;
    int has_win = 0;

    (void)this_val;
    if (argc != 2 && argc != 4)
        return JS_ThrowTypeError(ctx, "hammingPopcnt: expected (a, b[, offset, length])");
    if (argc == 4) {
        if (dyn_arg_int(ctx, argv[2], "hammingPopcnt", "offset", 0, DYN_ARG_SAFE_MAX, &off)
            || dyn_arg_int(ctx, argv[3], "hammingPopcnt", "length", 0, DYN_ARG_SAFE_MAX, &len))
            return JS_EXCEPTION;
        has_win = 1;
    }
    unsigned allow = DYN_TA_U8 | DYN_TA_U32 | DYN_TA_ALLOW_U8C | DYN_TA_NO_SAB;
    if (dyn_ta_view(ctx, argv[0], allow, "hammingPopcnt", "a", &a)
        || dyn_ta_view(ctx, argv[1], allow, "hammingPopcnt", "b", &b))
        return JS_EXCEPTION;
    if (a.kind != b.kind)
        return JS_ThrowTypeError(ctx, "hammingPopcnt: a and b must have the same typed array kind");
    size_t bpe = a.kind == DYN_TA_U32 ? 4u : 1u;
    const uint8_t* pa = a.base;
    const uint8_t* pb = b.base;
    size_t nbytes;
    if (has_win) {
        if ((uint64_t)off > (uint64_t)a.n || (uint64_t)len > (uint64_t)(a.n - (size_t)off)
            || (uint64_t)off > (uint64_t)b.n || (uint64_t)len > (uint64_t)(b.n - (size_t)off))
            return JS_ThrowRangeError(ctx, "hammingPopcnt: window out of range");
        size_t o = (size_t)off, l = (size_t)len;
        pa += o * bpe;
        pb += o * bpe;
        nbytes = l * bpe;
    } else {
        if (a.n != b.n)
            return JS_ThrowRangeError(ctx, "hammingPopcnt: a and b must have the same length");
        nbytes = a.bytes;
    }
    uint64_t total = 0;
    size_t pos = 0;
    while (pos < nbytes) {
        size_t chunk = nbytes - pos < 262144u ? nbytes - pos : 262144u;
        if (pos > 0 && JS_CheckInterrupt(ctx))
            return JS_EXCEPTION;
        total += simd.hamming_u8(pa + pos, pb + pos, chunk);
        pos += chunk;
    }
    return JS_NewFloat64(ctx, (double)total);
}

static JSValue js_simd_fwht(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynTaView x, signs = { 0 };
    int has_signs = 0, normalize = 1;

    (void)this_val;
    if (argc < 1 || argc > 3)
        return JS_ThrowTypeError(ctx, "fwht: expected (x[, signs, normalize])");
    if (argc >= 3 && !JS_IsUndefined(argv[2])) {
        if (!JS_IsBool(argv[2]))
            return JS_ThrowTypeError(ctx, "fwht: normalize must be a boolean");
        normalize = JS_VALUE_GET_BOOL(argv[2]);
    }
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_WRITE, "fwht", "x", &x))
        return JS_EXCEPTION;
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        if (dyn_ta_view(ctx, argv[1], DYN_TA_F32 | DYN_TA_NO_SAB, "fwht", "signs", &signs))
            return JS_EXCEPTION;
        has_signs = 1;
    }
    if (x.n == 0u || !is_pow2(x.n))
        return JS_ThrowRangeError(ctx, "fwht: x.length must be a positive power of two");
    if (has_signs) {
        if (signs.n != x.n)
            return JS_ThrowRangeError(ctx, "fwht: signs must match x.length");
        if (dyn_ta_overlap(&x, &signs))
            return JS_ThrowRangeError(ctx, "fwht: x and signs must not overlap");
    }
    if (x.n >= 65536u && JS_CheckInterrupt(ctx))
        return JS_EXCEPTION;
    simd_fwht_f32((float*)x.ptr, x.n, has_signs ? (const float*)signs.ptr : NULL, normalize);
    return JS_DupValue(ctx, argv[0]);
}

static JSValue js_simd_fsq(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynTaView x, levels, out_idx, out_q = { 0 };
    int has_q = 0;

    (void)this_val;
    if (argc < 3 || argc > 4)
        return JS_ThrowTypeError(ctx, "fsqQuantize: expected (x, levels, outIdx[, outQ])");
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_NO_SAB, "fsqQuantize", "x", &x)
        || dyn_ta_view(ctx, argv[1], DYN_TA_I32 | DYN_TA_NO_SAB, "fsqQuantize", "levels", &levels)
        || dyn_ta_view(ctx, argv[2], DYN_TA_I32 | DYN_TA_WRITE, "fsqQuantize", "outIdx", &out_idx))
        return JS_EXCEPTION;
    if (argc == 4 && !JS_IsUndefined(argv[3])) {
        if (dyn_ta_view(ctx, argv[3], DYN_TA_F32 | DYN_TA_WRITE, "fsqQuantize", "outQ", &out_q))
            return JS_EXCEPTION;
        has_q = 1;
    }
    if (levels.n == 0u)
        return JS_ThrowRangeError(ctx, "fsqQuantize: levels must be non-empty");
    if (x.n % levels.n != 0u)
        return JS_ThrowRangeError(ctx, "fsqQuantize: x.length must be a multiple of levels.length");
    size_t n_vecs = x.n / levels.n;
    if (out_idx.n != n_vecs)
        return JS_ThrowRangeError(ctx, "fsqQuantize: outIdx.length must equal x.length / levels.length");
    if (has_q && out_q.n != x.n)
        return JS_ThrowRangeError(ctx, "fsqQuantize: outQ.length must equal x.length");
    if (dyn_ta_overlap(&out_idx, &x) || dyn_ta_overlap(&out_idx, &levels)
        || (has_q && (dyn_ta_overlap(&out_q, &x) || dyn_ta_overlap(&out_q, &levels) || dyn_ta_overlap(&out_q, &out_idx))))
        return JS_ThrowRangeError(ctx, "fsqQuantize: outputs must not overlap inputs or each other");

    const int32_t* lv = (const int32_t*)levels.ptr;
    int64_t prod = 1;
    for (size_t j = 0; j < levels.n; j++) {
        if (lv[j] < 2)
            return JS_ThrowRangeError(ctx, "fsqQuantize: every level must be >= 2");
        if (prod > INT32_MAX / lv[j])
            return JS_ThrowRangeError(ctx, "fsqQuantize: product of levels exceeds int32 range");
        prod *= lv[j];
    }
    const float* xp = (const float*)x.ptr;
    for (size_t i = 0; i < x.n; i++) {
        if ((i & 65535u) == 65535u && JS_CheckInterrupt(ctx))
            return JS_EXCEPTION;
        if (isnan(xp[i]))
            return JS_ThrowRangeError(ctx, "fsqQuantize: input must not contain NaN");
    }
    int32_t* idx_p = (int32_t*)out_idx.ptr;
    float* q_p = has_q ? (float*)out_q.ptr : NULL;
    size_t d = levels.n, step = (65536u / d) ? (65536u / d) : 1u, v = 0;
    while (v < n_vecs) {
        size_t chunk = n_vecs - v < step ? n_vecs - v : step;
        if (v > 0 && JS_CheckInterrupt(ctx))
            return JS_EXCEPTION;
        if (simd_fsq_quantize_f32(xp + v * d, chunk, d, lv, idx_p + v, q_p ? q_p + v * d : NULL) < 0)
            return JS_ThrowRangeError(ctx, "fsqQuantize: invalid input");
        v += chunk;
    }
    return JS_DupValue(ctx, argv[2]);
}

static JSValue js_simd_sparse_dot(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    const char* fn = magic ? "sparseBlockMaxDot" : "sparseDot";
    DynTaView ia, va, ib, vb;

    (void)this_val;
    if (argc != 4)
        return JS_ThrowTypeError(ctx, "%s: expected (idxA, valA, idxB, valB)", fn);
    if (dyn_ta_view(ctx, argv[0], DYN_TA_I32 | DYN_TA_NO_SAB, fn, "idxA", &ia)
        || dyn_ta_view(ctx, argv[1], DYN_TA_F32 | DYN_TA_NO_SAB, fn, "valA", &va)
        || dyn_ta_view(ctx, argv[2], DYN_TA_I32 | DYN_TA_NO_SAB, fn, "idxB", &ib)
        || dyn_ta_view(ctx, argv[3], DYN_TA_F32 | DYN_TA_NO_SAB, fn, "valB", &vb))
        return JS_EXCEPTION;
    if (ia.n != va.n || ib.n != vb.n)
        return JS_ThrowRangeError(ctx, "%s: index and value lengths must match", fn);
    if (check_sorted_nonneg_i32(ctx, fn, "idxA", (const int32_t*)ia.ptr, ia.n)
        || check_sorted_nonneg_i32(ctx, fn, "idxB", (const int32_t*)ib.ptr, ib.n))
        return JS_EXCEPTION;
    double r = magic
        ? simd_sparse_block_max_dot_f32((const int32_t*)ia.ptr, (const float*)va.ptr, ia.n,
            (const int32_t*)ib.ptr, (const float*)vb.ptr, ib.n)
        : simd_sparse_dot_f32((const int32_t*)ia.ptr, (const float*)va.ptr, ia.n,
            (const int32_t*)ib.ptr, (const float*)vb.ptr, ib.n);
    return JS_NewFloat64(ctx, r);
}

static JSValue js_simd_fastscan_adc4(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynTaView out, lut, codes;
    int64_t n_sub_i = 0, n_vecs_i = 0;

    (void)this_val;
    if (argc != 5)
        return JS_ThrowTypeError(ctx, "fastScanAdc4: expected (out, lut, codes, nSub, nVecs)");
    if (dyn_arg_int(ctx, argv[3], "fastScanAdc4", "nSub", 1, 257, &n_sub_i)
        || dyn_arg_int(ctx, argv[4], "fastScanAdc4", "nVecs", 0, 16777216, &n_vecs_i))
        return JS_EXCEPTION;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_U16 | DYN_TA_WRITE, "fastScanAdc4", "out", &out)
        || dyn_ta_view(ctx, argv[1], DYN_TA_U8 | DYN_TA_ALLOW_U8C | DYN_TA_NO_SAB, "fastScanAdc4", "lut", &lut)
        || dyn_ta_view(ctx, argv[2], DYN_TA_U8 | DYN_TA_ALLOW_U8C | DYN_TA_NO_SAB, "fastScanAdc4", "codes", &codes))
        return JS_EXCEPTION;

    size_t n_sub = (size_t)n_sub_i, n_vecs = (size_t)n_vecs_i;
    size_t n_blocks = (n_vecs + 31u) / 32u;
    size_t need_lut = 0, need_codes = 0;
    if (DYN_CKD_MUL(&need_lut, n_sub, 16u)
        || DYN_CKD_MUL(&need_codes, n_blocks, n_sub)
        || DYN_CKD_MUL(&need_codes, need_codes, 16u))
        return JS_ThrowRangeError(ctx, "fastScanAdc4: dimensions overflow");
    if (lut.n != need_lut)
        return JS_ThrowRangeError(ctx, "fastScanAdc4: lut must hold nSub * 16 bytes");
    if (codes.n < need_codes)
        return JS_ThrowRangeError(ctx, "fastScanAdc4: codes must hold ceil(nVecs / 32) * nSub * 16 bytes");
    if (out.n < n_vecs)
        return JS_ThrowRangeError(ctx, "fastScanAdc4: out must hold at least nVecs uint16 entries");
    if (dyn_ta_overlap(&out, &lut) || dyn_ta_overlap(&out, &codes))
        return JS_ThrowRangeError(ctx, "fastScanAdc4: out must not overlap lut or codes");

    uint16_t* op = (uint16_t*)out.ptr;
    size_t step_blocks = (4096u / n_sub) ? (4096u / n_sub) : 1u;
    size_t step_vecs = step_blocks * 32u;
    for (size_t blk = 0; blk < n_blocks; blk += step_blocks) {
        if (blk > 0 && JS_CheckInterrupt(ctx))
            return JS_EXCEPTION;
        size_t base = blk * 32u;
        size_t chunk_vecs = n_vecs - base < step_vecs ? n_vecs - base : step_vecs;
        simd.fastscan_adc4(op + base, lut.base, codes.base + blk * n_sub * 16u, n_sub, chunk_vecs);
    }
    return JS_DupValue(ctx, argv[0]);
}

const JSCFunctionListEntry simd_ai_funcs[] = {
    JS_CFUNC_DEF("hammingPopcnt", 2, js_simd_hamming_popcnt),
    JS_CFUNC_DEF("fwht", 1, js_simd_fwht),
    JS_CFUNC_DEF("fsqQuantize", 3, js_simd_fsq),
    JS_CFUNC_MAGIC_DEF("sparseDot", 4, js_simd_sparse_dot, 0),
    JS_CFUNC_MAGIC_DEF("sparseBlockMaxDot", 4, js_simd_sparse_dot, 1),
    JS_CFUNC_DEF("fastScanAdc4", 5, js_simd_fastscan_adc4),
};

const int simd_ai_funcs_n = (int)countof(simd_ai_funcs);

#endif
