#include "simdk.h"
#include "../dyn-harden.h"
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#endif

static inline float tm_tern_val(unsigned code)
{
    return (code == 1u) ? 1.0f : ((code == 2u) ? -1.0f : 0.0f);
}

static void tm_build_lut1(float lut[16], float a0, float a1, float a2, float a3)
{
    double d0 = (double)a0, d1 = (double)a1, d2 = (double)a2, d3 = (double)a3;
    for (unsigned mask = 0u; mask < 16u; mask++) {
        double s = ((mask & 1u) ? d0 : -d0)
            + ((mask & 2u) ? d1 : -d1)
            + ((mask & 4u) ? d2 : -d2)
            + ((mask & 8u) ? d3 : -d3);
        lut[mask] = (float)s;
    }
}

static void tm_build_lut2_tern(float lut[16], float a0, float a1)
{
    for (unsigned mask = 0u; mask < 16u; mask++) {
        lut[mask] = tm_tern_val(mask & 3u) * a0 + tm_tern_val(mask >> 2) * a1;
    }
}

static void tm_build_lut4_lo(float lut[16], float a0, float a1)
{
    for (unsigned mask = 0u; mask < 16u; mask++) {
        lut[mask] = (float)(mask & 3u) * a0 + (float)(mask >> 2) * a1;
    }
}

static void tm_build_lut4_hi(float lut[16], float a0, float a1)
{
    for (unsigned mask = 0u; mask < 16u; mask++) {
        int c0 = (int)(mask & 3u);
        int c1 = (int)(mask >> 2);
        if (c0 >= 2) c0 -= 4;
        if (c1 >= 2) c1 -= 4;
        lut[mask] = (float)(4 * c0) * a0 + (float)(4 * c1) * a1;
    }
}

static int tm_quant_lut16(const float f[16], int8_t q[16], float* out_scale)
{
    float mx = 0.0f;
    for (unsigned i = 0u; i < 16u; i++) {
        float a = fabsf(f[i]);
        if (!isfinite(a))
            return 0;
        if (a > mx)
            mx = a;
    }
    if (mx == 0.0f) {
        memset(q, 0, 16u);
        *out_scale = 0.0f;
        return 1;
    }
    float s = mx / 127.0f;
    float inv = 127.0f / mx;
    if (s == 0.0f || !isfinite(s) || !isfinite(inv))
        return 0;
    for (unsigned i = 0u; i < 16u; i++) {
        long lv = lrintf(f[i] * inv);
        if (lv > 127L) lv = 127L;
        if (lv < -127L) lv = -127L;
        q[i] = (int8_t)lv;
    }
    *out_scale = s;
    return 1;
}

static void tm_lut_accum_16(float* restrict acc, const int8_t lut_q[16], float scale,
    const uint8_t idx[16], size_t count)
{
    if (scale == 0.0f || count == 0u)
        return;
#if defined(__aarch64__) || defined(_M_ARM64)
    if (count == 16u) {
        int8x16_t tbl = vld1q_s8(lut_q);
        uint8x16_t iv = vld1q_u8(idx);
        int8x16_t res = vqtbl1q_s8(tbl, iv);
        int16x8_t lo = vmovl_s8(vget_low_s8(res));
        int16x8_t hi = vmovl_s8(vget_high_s8(res));
        float32x4_t vs = vdupq_n_f32(scale);
        vst1q_f32(acc, vfmaq_f32(vld1q_f32(acc), vcvtq_f32_s32(vmovl_s16(vget_low_s16(lo))), vs));
        vst1q_f32(acc + 4, vfmaq_f32(vld1q_f32(acc + 4), vcvtq_f32_s32(vmovl_s16(vget_high_s16(lo))), vs));
        vst1q_f32(acc + 8, vfmaq_f32(vld1q_f32(acc + 8), vcvtq_f32_s32(vmovl_s16(vget_low_s16(hi))), vs));
        vst1q_f32(acc + 12, vfmaq_f32(vld1q_f32(acc + 12), vcvtq_f32_s32(vmovl_s16(vget_high_s16(hi))), vs));
        return;
    }
#endif
    for (size_t i = 0u; i < count; i++)
        acc[i] += (float)lut_q[idx[i]] * scale;
}

static void tm_lut_accum_f32(float* restrict acc, const float lut_f[16],
    const uint8_t idx[16], size_t count)
{
    for (size_t i = 0u; i < count; i++)
        acc[i] += lut_f[idx[i]];
}

static void tm_accum_sub(float* restrict acc, const float lut_f[16],
    const uint8_t idx[16], size_t count)
{
    int8_t lut_q[16];
    float s = 0.0f;
    if (tm_quant_lut16(lut_f, lut_q, &s))
        tm_lut_accum_16(acc, lut_q, s, idx, count);
    else
        tm_lut_accum_f32(acc, lut_f, idx, count);
}

static void tm_accum_int4_exact(float* restrict acc, const uint8_t* w_packed,
    size_t r0, size_t row_bytes, size_t bi, size_t cnt, float a0, float a1)
{
    double d0 = (double)a0, d1 = (double)a1;
    for (size_t i = 0u; i < cnt; i++) {
        uint8_t b = w_packed[(r0 + i) * row_bytes + bi];
        int w0 = (int)(b & 0x0fu);
        int w1 = (int)(b >> 4);
        if (w0 >= 8) w0 -= 16;
        if (w1 >= 8) w1 -= 16;
        acc[i] = (float)((double)acc[i] + (double)w0 * d0 + (double)w1 * d1);
    }
}

int simd_lut_gemm_f32(float* out, const uint8_t* w_packed, const float* act, const float* scales,
    size_t m, size_t n, size_t k, int bits, int (*stop)(void*), void* stop_arg)
{
    if (!out || (m && n && k && (!w_packed || !act)))
        return -1;
    if (bits != 1 && bits != 2 && bits != 4)
        return -1;
    if (bits == 1 && (k & 7u) != 0u)
        return -1;
    if ((bits == 2 || bits == 4) && (k & 3u) != 0u)
        return -1;
    size_t out_n = 0, out_bytes = 0;
    if (DYN_CKD_MUL(&out_n, m, n) || DYN_CKD_MUL(&out_bytes, out_n, sizeof(float)))
        return -1;
    if (m == 0u || n == 0u)
        return 0;
    if (k == 0u) {
        memset(out, 0, out_bytes);
        return 0;
    }

    size_t row_bytes = (bits == 1) ? (k / 8u) : ((bits == 2) ? (k / 4u) : (k / 2u));
    size_t w_span = 0, a_span = 0, a_bytes = 0;
    if (DYN_CKD_MUL(&w_span, m, row_bytes) || DYN_CKD_MUL(&a_span, n, k) || DYN_CKD_MUL(&a_bytes, a_span, sizeof(float)))
        return -1;
    (void)w_span;
    (void)a_bytes;

    for (size_t col = 0u; col < n; col++) {
        if (stop && stop(stop_arg))
            return -2;
        const float* arow = act + col * k;
        for (size_t r0 = 0u; r0 < m; r0 += 16u) {
            if (r0 > 0u && (r0 & 255u) == 0u && stop && stop(stop_arg))
                return -2;
            size_t cnt = m - r0 < 16u ? m - r0 : 16u;
            float acc[16] = { 0 };
            if (bits == 1) {
                for (size_t g = 0u; g < row_bytes; g++) {
                    if (g > 0u && (g & 255u) == 0u && stop && stop(stop_arg))
                        return -2;
                    const float* ap = arow + g * 8u;
                    float llo[16], lhi[16];
                    uint8_t ilo[16] = { 0 }, ihi[16] = { 0 };
                    tm_build_lut1(llo, ap[0], ap[1], ap[2], ap[3]);
                    tm_build_lut1(lhi, ap[4], ap[5], ap[6], ap[7]);
                    for (size_t i = 0u; i < cnt; i++) {
                        uint8_t b = w_packed[(r0 + i) * row_bytes + g];
                        ilo[i] = (uint8_t)(b & 0x0fu);
                        ihi[i] = (uint8_t)(b >> 4);
                    }
                    tm_accum_sub(acc, llo, ilo, cnt);
                    tm_accum_sub(acc, lhi, ihi, cnt);
                }
            } else if (bits == 2) {
                for (size_t g = 0u; g < row_bytes; g++) {
                    if (g > 0u && (g & 255u) == 0u && stop && stop(stop_arg))
                        return -2;
                    const float* ap = arow + g * 4u;
                    float llo[16], lhi[16];
                    uint8_t ilo[16] = { 0 }, ihi[16] = { 0 };
                    tm_build_lut2_tern(llo, ap[0], ap[1]);
                    tm_build_lut2_tern(lhi, ap[2], ap[3]);
                    for (size_t i = 0u; i < cnt; i++) {
                        uint8_t b = w_packed[(r0 + i) * row_bytes + g];
                        ilo[i] = (uint8_t)(b & 0x0fu);
                        ihi[i] = (uint8_t)(b >> 4);
                    }
                    tm_accum_sub(acc, llo, ilo, cnt);
                    tm_accum_sub(acc, lhi, ihi, cnt);
                }
            } else {
                const float safe_cap = 0.0625f * FLT_MAX;
                for (size_t g = 0u; g < k; g += 2u) {
                    if (g > 0u && (g & 511u) == 0u && stop && stop(stop_arg))
                        return -2;
                    const float* ap = arow + g;
                    size_t bi = g / 2u;
                    float a0 = ap[0], a1 = ap[1];
                    if (!isfinite(a0) || !isfinite(a1) || fabsf(a0) > safe_cap || fabsf(a1) > safe_cap) {
                        tm_accum_int4_exact(acc, w_packed, r0, row_bytes, bi, cnt, a0, a1);
                        continue;
                    }
                    float llo[16], lhi[16];
                    uint8_t ilo[16] = { 0 }, ihi[16] = { 0 };
                    tm_build_lut4_lo(llo, a0, a1);
                    tm_build_lut4_hi(lhi, a0, a1);
                    for (size_t i = 0u; i < cnt; i++) {
                        uint8_t b = w_packed[(r0 + i) * row_bytes + bi];
                        unsigned w0 = b & 0x0fu;
                        unsigned w1 = (unsigned)(b >> 4);
                        ilo[i] = (uint8_t)((w0 & 3u) | ((w1 & 3u) << 2));
                        ihi[i] = (uint8_t)((w0 >> 2) | ((w1 >> 2) << 2));
                    }
                    tm_accum_sub(acc, llo, ilo, cnt);
                    tm_accum_sub(acc, lhi, ihi, cnt);
                }
            }
            if (scales) {
                for (size_t i = 0u; i < cnt; i++)
                    out[(r0 + i) * n + col] = acc[i] * scales[r0 + i];
            } else {
                for (size_t i = 0u; i < cnt; i++)
                    out[(r0 + i) * n + col] = acc[i];
            }
        }
    }
    return 0;
}

typedef struct {
    size_t ai;
    size_t bi;
    float score;
} TmEdge;

static int tm_edge_cmp(const void* pa, const void* pb)
{
    const TmEdge* a = (const TmEdge*)pa;
    const TmEdge* b = (const TmEdge*)pb;
    if (a->score > b->score) return -1;
    if (a->score < b->score) return 1;
    if (a->ai < b->ai) return -1;
    if (a->ai > b->ai) return 1;
    return 0;
}

int simd_token_merge_f32(float* out, float* out_sizes, const float* tokens, const float* sizes,
    size_t n, size_t d, size_t r, int (*stop)(void*), void* stop_arg)
{
    if (!out || !tokens || n < 2u || d == 0u || r > n / 2u)
        return -1;
    size_t nd = 0, nd_bytes = 0, n_bytes = 0;
    if (DYN_CKD_MUL(&nd, n, d) || DYN_CKD_MUL(&nd_bytes, nd, sizeof(float)) || DYN_CKD_MUL(&n_bytes, n, sizeof(float)))
        return -4;
    if (sizes) {
        for (size_t i = 0u; i < n; i++) {
            if (!(sizes[i] > 0.0f) || !isfinite(sizes[i]))
                return -1;
        }
    }
    if (r == 0u) {
        memcpy(out, tokens, nd_bytes);
        if (out_sizes) {
            if (sizes)
                memcpy(out_sizes, sizes, n_bytes);
            else
                for (size_t i = 0u; i < n; i++) out_sizes[i] = 1.0f;
        }
        return 0;
    }

    size_t nA = (n + 1u) / 2u;
    size_t nB = n / 2u;
    size_t edge_bytes = 0, bsum_bytes = 0, dst_bytes = 0, acc_bytes = 0;
    if (DYN_CKD_MUL(&edge_bytes, nA, sizeof(TmEdge))
        || DYN_CKD_MUL(&bsum_bytes, nB, sizeof(double))
        || DYN_CKD_MUL(&dst_bytes, nA, sizeof(size_t))
        || DYN_CKD_MUL(&acc_bytes, nB, d)
        || DYN_CKD_MUL(&acc_bytes, acc_bytes, sizeof(double)))
        return -4;

    float* normed = (float*)malloc(nd_bytes);
    TmEdge* edges = (TmEdge*)malloc(edge_bytes);
    uint8_t* a_merged = (uint8_t*)calloc(nA, 1u);
    size_t* a_dst = (size_t*)malloc(dst_bytes);
    double* b_wsum = (double*)malloc(bsum_bytes);
    double* b_acc = (double*)malloc(acc_bytes);
    if (!normed || !edges || !a_merged || !a_dst || !b_wsum || !b_acc) {
        free(normed); free(edges); free(a_merged); free(a_dst); free(b_wsum); free(b_acc);
        return -3;
    }

    int rc = 0;
    for (size_t i = 0u; i < n; i++) {
        if ((i & 255u) == 0u && stop && stop(stop_arg)) {
            rc = -2;
            goto cleanup;
        }
        const float* src = tokens + i * d;
        float* dst = normed + i * d;
        double s0 = 0.0, s1 = 0.0, s2 = 0.0, s3 = 0.0, sq;
        size_t j = 0u;
        for (; j + 4u <= d; j += 4u) {
            double v0 = (double)src[j], v1 = (double)src[j + 1u];
            double v2 = (double)src[j + 2u], v3 = (double)src[j + 3u];
            s0 += v0 * v0;
            s1 += v1 * v1;
            s2 += v2 * v2;
            s3 += v3 * v3;
        }
        sq = (s0 + s1) + (s2 + s3);
        for (; j < d; j++) {
            double v = (double)src[j];
            sq += v * v;
        }
        if (sq > 0.0 && isfinite(sq)) {
            double inv = 1.0 / sqrt(sq);
            for (j = 0u; j < d; j++)
                dst[j] = (float)((double)src[j] * inv);
        } else if (sq == 0.0) {
            memset(dst, 0, d * sizeof(float));
        } else {
            memcpy(dst, src, d * sizeof(float));
        }
    }

    for (size_t ai = 0u; ai < nA; ai++) {
        if ((ai & 15u) == 0u && stop && stop(stop_arg)) {
            rc = -2;
            goto cleanup;
        }
        const float* va = normed + (ai * 2u) * d;
        size_t best_bi = 0u;
        float best_s = -INFINITY;
        for (size_t bi = 0u; bi < nB; bi++) {
            if (d >= 1024u && bi > 0u && (bi & 255u) == 0u && stop && stop(stop_arg)) {
                rc = -2;
                goto cleanup;
            }
            const float* vb = normed + (bi * 2u + 1u) * d;
            float sc = simd.dot(va, vb, d);
            if (bi == 0u || (sc == sc && !(best_s == best_s)) || sc > best_s) {
                best_s = sc;
                best_bi = bi;
            }
        }
        edges[ai].ai = ai;
        edges[ai].bi = best_bi;
        edges[ai].score = (best_s == best_s) ? best_s : -INFINITY;
    }

    qsort(edges, nA, sizeof(TmEdge), tm_edge_cmp);
    for (size_t e = 0u; e < r; e++) {
        a_merged[edges[e].ai] = 1u;
        a_dst[edges[e].ai] = edges[e].bi;
    }

    size_t out_row = 0u;
    for (size_t ai = 0u; ai < nA; ai++) {
        if ((ai & 255u) == 0u && stop && stop(stop_arg)) {
            rc = -2;
            goto cleanup;
        }
        if (a_merged[ai])
            continue;
        size_t ti = ai * 2u;
        memcpy(out + out_row * d, tokens + ti * d, d * sizeof(float));
        if (out_sizes)
            out_sizes[out_row] = sizes ? sizes[ti] : 1.0f;
        out_row++;
    }

    size_t b_base = out_row;
    for (size_t bi = 0u; bi < nB; bi++) {
        if (bi > 0u && (bi & 255u) == 0u && stop && stop(stop_arg)) {
            rc = -2;
            goto cleanup;
        }
        size_t ti = bi * 2u + 1u;
        double w = sizes ? (double)sizes[ti] : 1.0;
        b_wsum[bi] = w;
        double* dst = b_acc + bi * d;
        const float* src = tokens + ti * d;
        for (size_t j = 0u; j < d; j++)
            dst[j] = (double)src[j] * w;
    }
    for (size_t ai = 0u; ai < nA; ai++) {
        if (!a_merged[ai])
            continue;
        if ((ai & 255u) == 0u && stop && stop(stop_arg)) {
            rc = -2;
            goto cleanup;
        }
        size_t ti = ai * 2u;
        size_t bi = a_dst[ai];
        double w = sizes ? (double)sizes[ti] : 1.0;
        b_wsum[bi] += w;
        double* dst = b_acc + bi * d;
        const float* src = tokens + ti * d;
        for (size_t j = 0u; j < d; j++)
            dst[j] += (double)src[j] * w;
    }
    for (size_t bi = 0u; bi < nB; bi++) {
        double inv = 1.0 / b_wsum[bi];
        const double* src = b_acc + bi * d;
        float* dst = out + (b_base + bi) * d;
        for (size_t j = 0u; j < d; j++)
            dst[j] = (float)(src[j] * inv);
        if (out_sizes)
            out_sizes[b_base + bi] = (float)b_wsum[bi];
    }

cleanup:
    free(normed);
    free(edges);
    free(a_merged);
    free(a_dst);
    free(b_wsum);
    free(b_acc);
    return rc;
}
