#include "tensork-int.h"

#if defined(__aarch64__)
#include <arm_neon.h>

#if defined(__clang__)
#define TK_DOTPROD __attribute__((target("dotprod")))
#else
#define TK_DOTPROD __attribute__((target("arch=armv8.2-a+dotprod")))
#endif

static void tk_micro_neon(size_t kc, const float* ap, const float* bp, float* tile)
{
    float32x4_t c00 = vdupq_n_f32(0.0f), c01 = c00, c02 = c00, c10 = c00, c11 = c00, c12 = c00;
    float32x4_t c20 = c00, c21 = c00, c22 = c00, c30 = c00, c31 = c00, c32 = c00;
    float32x4_t c40 = c00, c41 = c00, c42 = c00, c50 = c00, c51 = c00, c52 = c00;
    float32x4_t c60 = c00, c61 = c00, c62 = c00, c70 = c00, c71 = c00, c72 = c00;
    size_t k;
    for (k = 0; k < kc; k++) {
        float32x4_t a0 = vld1q_f32(ap), a1 = vld1q_f32(ap + 4);
        float32x4_t b0 = vld1q_f32(bp), b1 = vld1q_f32(bp + 4), b2 = vld1q_f32(bp + 8);
        c00 = vfmaq_laneq_f32(c00, b0, a0, 0);
        c01 = vfmaq_laneq_f32(c01, b1, a0, 0);
        c02 = vfmaq_laneq_f32(c02, b2, a0, 0);
        c10 = vfmaq_laneq_f32(c10, b0, a0, 1);
        c11 = vfmaq_laneq_f32(c11, b1, a0, 1);
        c12 = vfmaq_laneq_f32(c12, b2, a0, 1);
        c20 = vfmaq_laneq_f32(c20, b0, a0, 2);
        c21 = vfmaq_laneq_f32(c21, b1, a0, 2);
        c22 = vfmaq_laneq_f32(c22, b2, a0, 2);
        c30 = vfmaq_laneq_f32(c30, b0, a0, 3);
        c31 = vfmaq_laneq_f32(c31, b1, a0, 3);
        c32 = vfmaq_laneq_f32(c32, b2, a0, 3);
        c40 = vfmaq_laneq_f32(c40, b0, a1, 0);
        c41 = vfmaq_laneq_f32(c41, b1, a1, 0);
        c42 = vfmaq_laneq_f32(c42, b2, a1, 0);
        c50 = vfmaq_laneq_f32(c50, b0, a1, 1);
        c51 = vfmaq_laneq_f32(c51, b1, a1, 1);
        c52 = vfmaq_laneq_f32(c52, b2, a1, 1);
        c60 = vfmaq_laneq_f32(c60, b0, a1, 2);
        c61 = vfmaq_laneq_f32(c61, b1, a1, 2);
        c62 = vfmaq_laneq_f32(c62, b2, a1, 2);
        c70 = vfmaq_laneq_f32(c70, b0, a1, 3);
        c71 = vfmaq_laneq_f32(c71, b1, a1, 3);
        c72 = vfmaq_laneq_f32(c72, b2, a1, 3);
        ap += 8;
        bp += 12;
    }
    vst1q_f32(tile + 0, c00);
    vst1q_f32(tile + 4, c01);
    vst1q_f32(tile + 8, c02);
    vst1q_f32(tile + 12, c10);
    vst1q_f32(tile + 16, c11);
    vst1q_f32(tile + 20, c12);
    vst1q_f32(tile + 24, c20);
    vst1q_f32(tile + 28, c21);
    vst1q_f32(tile + 32, c22);
    vst1q_f32(tile + 36, c30);
    vst1q_f32(tile + 40, c31);
    vst1q_f32(tile + 44, c32);
    vst1q_f32(tile + 48, c40);
    vst1q_f32(tile + 52, c41);
    vst1q_f32(tile + 56, c42);
    vst1q_f32(tile + 60, c50);
    vst1q_f32(tile + 64, c51);
    vst1q_f32(tile + 68, c52);
    vst1q_f32(tile + 72, c60);
    vst1q_f32(tile + 76, c61);
    vst1q_f32(tile + 80, c62);
    vst1q_f32(tile + 84, c70);
    vst1q_f32(tile + 88, c71);
    vst1q_f32(tile + 92, c72);
}

static inline float tk_h2f(uint16_t h)
{
    return vgetq_lane_f32(vcvt_f32_f16(vreinterpret_f16_u16(vdup_n_u16(h))), 0);
}

static inline int32_t tk_isum_q8_neon(const int8_t* a, const int8_t* b)
{
    int8x16_t x0 = vld1q_s8(a), x1 = vld1q_s8(a + 16), y0 = vld1q_s8(b), y1 = vld1q_s8(b + 16);
    int32x4_t acc = vpaddlq_s16(vmull_s8(vget_low_s8(x0), vget_low_s8(y0)));
    acc = vpadalq_s16(acc, vmull_high_s8(x0, y0));
    acc = vpadalq_s16(acc, vmull_s8(vget_low_s8(x1), vget_low_s8(y1)));
    acc = vpadalq_s16(acc, vmull_high_s8(x1, y1));
    return vaddvq_s32(acc);
}

static inline void tk_nib_q4(const uint8_t* qs, int8x16_t* lo, int8x16_t* hi)
{
    uint8x16_t v = vld1q_u8(qs);
    *lo = vsubq_s8(vreinterpretq_s8_u8(vandq_u8(v, vdupq_n_u8(0x0F))), vdupq_n_s8(8));
    *hi = vsubq_s8(vreinterpretq_s8_u8(vshrq_n_u8(v, 4)), vdupq_n_s8(8));
}

static inline int32_t tk_isum_q4_neon(const uint8_t* qs, const int8_t* b)
{
    int8x16_t lo, hi, y0 = vld1q_s8(b), y1 = vld1q_s8(b + 16);
    int32x4_t acc;
    tk_nib_q4(qs, &lo, &hi);
    acc = vpaddlq_s16(vmull_s8(vget_low_s8(lo), vget_low_s8(y0)));
    acc = vpadalq_s16(acc, vmull_high_s8(lo, y0));
    acc = vpadalq_s16(acc, vmull_s8(vget_low_s8(hi), vget_low_s8(y1)));
    acc = vpadalq_s16(acc, vmull_high_s8(hi, y1));
    return vaddvq_s32(acc);
}

static float tk_dot_q8_0_neon(size_t nb, const tk_q8_0_t* x, const tk_q8_0_t* y)
{
    float acc = 0.0f;
    size_t b;
    for (b = 0; b < nb; b++)
        acc += (float)tk_isum_q8_neon(x[b].qs, y[b].qs) * (tk_h2f(x[b].d) * tk_h2f(y[b].d));
    return acc;
}

static float tk_dot_q4_0_neon(size_t nb, const tk_q4_0_t* x, const tk_q8_0_t* y)
{
    float acc = 0.0f;
    size_t b;
    for (b = 0; b < nb; b++)
        acc += (float)tk_isum_q4_neon(x[b].qs, y[b].qs) * (tk_h2f(x[b].d) * tk_h2f(y[b].d));
    return acc;
}

TK_DOTPROD
static inline int32_t tk_isum_q8_dot(const int8_t* a, const int8_t* b)
{
    int32x4_t acc = vdotq_s32(vdupq_n_s32(0), vld1q_s8(a), vld1q_s8(b));
    acc = vdotq_s32(acc, vld1q_s8(a + 16), vld1q_s8(b + 16));
    return vaddvq_s32(acc);
}

TK_DOTPROD
static float tk_dot_q8_0_dotprod(size_t nb, const tk_q8_0_t* x, const tk_q8_0_t* y)
{
    float32x4_t s0 = vdupq_n_f32(0.0f), s1 = vdupq_n_f32(0.0f);
    float tail = 0.0f;
    size_t b = 0;
    for (; b + 2 <= nb; b += 2) {
        int32x4_t p0 = vdotq_s32(vdupq_n_s32(0), vld1q_s8(x[b].qs), vld1q_s8(y[b].qs));
        int32x4_t p1 = vdotq_s32(vdupq_n_s32(0), vld1q_s8(x[b + 1].qs), vld1q_s8(y[b + 1].qs));
        p0 = vdotq_s32(p0, vld1q_s8(x[b].qs + 16), vld1q_s8(y[b].qs + 16));
        p1 = vdotq_s32(p1, vld1q_s8(x[b + 1].qs + 16), vld1q_s8(y[b + 1].qs + 16));
        s0 = vfmaq_n_f32(s0, vcvtq_f32_s32(p0), tk_h2f(x[b].d) * tk_h2f(y[b].d));
        s1 = vfmaq_n_f32(s1, vcvtq_f32_s32(p1), tk_h2f(x[b + 1].d) * tk_h2f(y[b + 1].d));
    }
    for (; b < nb; b++)
        tail += (float)tk_isum_q8_dot(x[b].qs, y[b].qs) * (tk_h2f(x[b].d) * tk_h2f(y[b].d));
    return vaddvq_f32(vaddq_f32(s0, s1)) + tail;
}

TK_DOTPROD
static float tk_dot_q4_0_dotprod(size_t nb, const tk_q4_0_t* x, const tk_q8_0_t* y)
{
    float32x4_t s0 = vdupq_n_f32(0.0f), s1 = vdupq_n_f32(0.0f);
    float tail = 0.0f;
    size_t b = 0;
    for (; b + 2 <= nb; b += 2) {
        int8x16_t lo0, hi0, lo1, hi1;
        int32x4_t p0, p1;
        tk_nib_q4(x[b].qs, &lo0, &hi0);
        tk_nib_q4(x[b + 1].qs, &lo1, &hi1);
        p0 = vdotq_s32(vdupq_n_s32(0), lo0, vld1q_s8(y[b].qs));
        p1 = vdotq_s32(vdupq_n_s32(0), lo1, vld1q_s8(y[b + 1].qs));
        p0 = vdotq_s32(p0, hi0, vld1q_s8(y[b].qs + 16));
        p1 = vdotq_s32(p1, hi1, vld1q_s8(y[b + 1].qs + 16));
        s0 = vfmaq_n_f32(s0, vcvtq_f32_s32(p0), tk_h2f(x[b].d) * tk_h2f(y[b].d));
        s1 = vfmaq_n_f32(s1, vcvtq_f32_s32(p1), tk_h2f(x[b + 1].d) * tk_h2f(y[b + 1].d));
    }
    for (; b < nb; b++) {
        int8x16_t lo, hi;
        int32x4_t p;
        tk_nib_q4(x[b].qs, &lo, &hi);
        p = vdotq_s32(vdupq_n_s32(0), lo, vld1q_s8(y[b].qs));
        p = vdotq_s32(p, hi, vld1q_s8(y[b].qs + 16));
        tail += (float)vaddvq_s32(p) * (tk_h2f(x[b].d) * tk_h2f(y[b].d));
    }
    return vaddvq_f32(vaddq_f32(s0, s1)) + tail;
}

static void tk_f16_to_f32_neon(float* dst, const uint16_t* src, size_t n)
{
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint16x8_t h = vld1q_u16(src + i);
        vst1q_f32(dst + i, vcvt_f32_f16(vreinterpret_f16_u16(vget_low_u16(h))));
        vst1q_f32(dst + i + 4, vcvt_high_f32_f16(vreinterpretq_f16_u16(h)));
    }
    for (; i < n; i++)
        tk_stf32(dst + i, tk_f16_to_f32(tk_ld16(src + i)));
}

static void tk_f32_to_f16_neon(uint16_t* dst, const float* src, size_t n)
{
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        float16x4_t lo = vcvt_f16_f32(vld1q_f32(src + i));
        float16x8_t all = vcvt_high_f16_f32(lo, vld1q_f32(src + i + 4));
        vst1q_u16(dst + i, vreinterpretq_u16_f16(all));
    }
    for (; i < n; i++)
        tk_st16(dst + i, tk_f32_to_f16(src[i]));
}

#define TKT_PFX tk_tn_
#define TKT_ATTR
#define TKT_V float32x4_t
#define TKT_VL 4
#define TKT_MR 8
#define TKT_NV 3
#define TKT_DR 4
#define TKT_DC 4
#define TKT_ZERO() vdupq_n_f32(0.0f)
#define TKT_SET1(x) vdupq_n_f32(x)
#define TKT_LDU(p) vld1q_f32(p)
#define TKT_STU(p, v) vst1q_f32(p, v)
#define TKT_FMA(acc, s, b) vfmaq_n_f32(acc, b, s)
#define TKT_FMADD(acc, x, y) vfmaq_f32(acc, x, y)
#define TKT_MUL(x, y) vmulq_f32(x, y)
#define TKT_HROW(d, acc) vst1q_f32(d, vpaddq_f32(vpaddq_f32(acc[0], acc[1]), vpaddq_f32(acc[2], acc[3])))
#include "tensork-tiny.inc"

void tk_kern_neon_init(uint64_t caps, tk_kern_t* kerns, int* ok, simd_t* tbl)
{
    tk_kern_t* k;
    if (!(caps & CPU_NEON))
        return;
    tbl[TK_T_NEON] = simd_scalar;
    simd_override_neon(&tbl[TK_T_NEON]);
    k = &kerns[TK_T_NEON];
    k->name = "neon";
    k->tier = TK_T_NEON;
    k->mr = 8;
    k->nr = 12;
    k->micro = tk_micro_neon;
    k->dot_q8_0 = tk_dot_q8_0_neon;
    k->dot_q4_0 = tk_dot_q4_0_neon;
    k->dot_i8 = tbl[TK_T_NEON].dot_i8;
    k->dot_f32 = tbl[TK_T_NEON].dot;
    k->axpy_f32 = tbl[TK_T_NEON].axpy;
    k->f16_to_f32 = tk_f16_to_f32_neon;
    k->f32_to_f16 = tk_f32_to_f16_neon;
    k->tiny = tk_tn_tiny;
    k->tiny_macs = TK_TINY_MACS_NEON;
    ok[TK_T_NEON] = 1;
    if (caps & CPU_NEON_DOTPROD) {
        tbl[TK_T_NEON_DOTPROD] = tbl[TK_T_NEON];
        simd_override_dotprod(&tbl[TK_T_NEON_DOTPROD]);
        kerns[TK_T_NEON_DOTPROD] = *k;
        k = &kerns[TK_T_NEON_DOTPROD];
        k->name = "neon+dotprod";
        k->tier = TK_T_NEON_DOTPROD;
        k->dot_q8_0 = tk_dot_q8_0_dotprod;
        k->dot_q4_0 = tk_dot_q4_0_dotprod;
        k->dot_i8 = tbl[TK_T_NEON_DOTPROD].dot_i8;
        k->dot_f32 = tbl[TK_T_NEON_DOTPROD].dot;
        k->axpy_f32 = tbl[TK_T_NEON_DOTPROD].axpy;
        ok[TK_T_NEON_DOTPROD] = 1;
    }
}
#else
void tk_kern_neon_init(uint64_t caps, tk_kern_t* kerns, int* ok, simd_t* tbl)
{
    (void)caps;
    (void)kerns;
    (void)ok;
    (void)tbl;
}
#endif
