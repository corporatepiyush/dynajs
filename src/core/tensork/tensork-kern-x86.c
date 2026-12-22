#include "tensork-int.h"

#if defined(__x86_64__)
#include <immintrin.h>

#define TK_AVX2 __attribute__((target("avx2,fma")))
#define TK_AVXVNNI __attribute__((target("avx2,fma,avxvnni")))
#define TK_AVX512 __attribute__((target("avx512f,avx512bw,avx512dq,fma")))
#define TK_F16C __attribute__((target("avx,f16c")))

TK_AVX2
static void tk_micro_avx2(size_t kc, const float* ap, const float* bp, float* tile)
{
    __m256 c00 = _mm256_setzero_ps(), c01 = c00, c10 = c00, c11 = c00, c20 = c00, c21 = c00;
    __m256 c30 = c00, c31 = c00, c40 = c00, c41 = c00, c50 = c00, c51 = c00;
    size_t k;
    for (k = 0; k < kc; k++) {
        __m256 b0 = _mm256_loadu_ps(bp), b1 = _mm256_loadu_ps(bp + 8), a;
        a = _mm256_broadcast_ss(ap + 0);
        c00 = _mm256_fmadd_ps(a, b0, c00);
        c01 = _mm256_fmadd_ps(a, b1, c01);
        a = _mm256_broadcast_ss(ap + 1);
        c10 = _mm256_fmadd_ps(a, b0, c10);
        c11 = _mm256_fmadd_ps(a, b1, c11);
        a = _mm256_broadcast_ss(ap + 2);
        c20 = _mm256_fmadd_ps(a, b0, c20);
        c21 = _mm256_fmadd_ps(a, b1, c21);
        a = _mm256_broadcast_ss(ap + 3);
        c30 = _mm256_fmadd_ps(a, b0, c30);
        c31 = _mm256_fmadd_ps(a, b1, c31);
        a = _mm256_broadcast_ss(ap + 4);
        c40 = _mm256_fmadd_ps(a, b0, c40);
        c41 = _mm256_fmadd_ps(a, b1, c41);
        a = _mm256_broadcast_ss(ap + 5);
        c50 = _mm256_fmadd_ps(a, b0, c50);
        c51 = _mm256_fmadd_ps(a, b1, c51);
        ap += 6;
        bp += 16;
    }
    _mm256_storeu_ps(tile + 0, c00);
    _mm256_storeu_ps(tile + 8, c01);
    _mm256_storeu_ps(tile + 16, c10);
    _mm256_storeu_ps(tile + 24, c11);
    _mm256_storeu_ps(tile + 32, c20);
    _mm256_storeu_ps(tile + 40, c21);
    _mm256_storeu_ps(tile + 48, c30);
    _mm256_storeu_ps(tile + 56, c31);
    _mm256_storeu_ps(tile + 64, c40);
    _mm256_storeu_ps(tile + 72, c41);
    _mm256_storeu_ps(tile + 80, c50);
    _mm256_storeu_ps(tile + 88, c51);
}

TK_AVX512
static void tk_micro_avx512(size_t kc, const float* ap, const float* bp, float* tile)
{
    __m512 c[8][2];
    size_t k;
    unsigned r;
    for (r = 0; r < 8; r++) {
        c[r][0] = _mm512_setzero_ps();
        c[r][1] = _mm512_setzero_ps();
    }
    for (k = 0; k < kc; k++) {
        __m512 b0 = _mm512_loadu_ps(bp), b1 = _mm512_loadu_ps(bp + 16);
        for (r = 0; r < 8; r++) {
            __m512 a = _mm512_set1_ps(ap[r]);
            c[r][0] = _mm512_fmadd_ps(a, b0, c[r][0]);
            c[r][1] = _mm512_fmadd_ps(a, b1, c[r][1]);
        }
        ap += 8;
        bp += 32;
    }
    for (r = 0; r < 8; r++) {
        _mm512_storeu_ps(tile + r * 32, c[r][0]);
        _mm512_storeu_ps(tile + r * 32 + 16, c[r][1]);
    }
}

TK_AVX2
static inline float tk_hsum8(__m256 v)
{
    __m128 s = _mm_add_ps(_mm256_castps256_ps128(v), _mm256_extractf128_ps(v, 1));
    s = _mm_add_ps(s, _mm_movehl_ps(s, s));
    s = _mm_add_ss(s, _mm_shuffle_ps(s, s, 1));
    return _mm_cvtss_f32(s);
}

TK_AVX2
static inline __m256i tk_isum8_q8_avx2(const int8_t* a, const int8_t* b)
{
    __m256i xa = _mm256_cvtepi8_epi16(_mm_loadu_si128((const __m128i*)(const void*)a));
    __m256i xb = _mm256_cvtepi8_epi16(_mm_loadu_si128((const __m128i*)(const void*)(a + 16)));
    __m256i ya = _mm256_cvtepi8_epi16(_mm_loadu_si128((const __m128i*)(const void*)b));
    __m256i yb = _mm256_cvtepi8_epi16(_mm_loadu_si128((const __m128i*)(const void*)(b + 16)));
    return _mm256_add_epi32(_mm256_madd_epi16(xa, ya), _mm256_madd_epi16(xb, yb));
}

TK_AVX2
static inline __m256i tk_nibs_q4(const uint8_t* qs)
{
    __m128i v = _mm_loadu_si128((const __m128i*)(const void*)qs);
    __m128i m = _mm_set1_epi8(0x0F);
    __m128i lo = _mm_and_si128(v, m), hi = _mm_and_si128(_mm_srli_epi16(v, 4), m);
    return _mm256_set_m128i(hi, lo);
}

TK_AVX2
static inline __m256i tk_isum8_q4_avx2(const uint8_t* qs, const int8_t* b)
{
    __m256i n = tk_nibs_q4(qs), y = _mm256_loadu_si256((const __m256i*)(const void*)b);
    __m256i p = _mm256_maddubs_epi16(n, y);
    __m256i s = _mm256_maddubs_epi16(_mm256_set1_epi8(1), y);
    return _mm256_madd_epi16(_mm256_sub_epi16(p, _mm256_slli_epi16(s, 3)), _mm256_set1_epi16(1));
}

TK_AVX2
static float tk_dot_q8_0_avx2(size_t nb, const tk_q8_0_t* x, const tk_q8_0_t* y)
{
    __m256 acc = _mm256_setzero_ps();
    size_t b;
    for (b = 0; b < nb; b++) {
        __m256 d = _mm256_set1_ps(tk_f16_to_f32(x[b].d) * tk_f16_to_f32(y[b].d));
        acc = _mm256_fmadd_ps(_mm256_cvtepi32_ps(tk_isum8_q8_avx2(x[b].qs, y[b].qs)), d, acc);
    }
    return tk_hsum8(acc);
}

TK_AVX2
static float tk_dot_q4_0_avx2(size_t nb, const tk_q4_0_t* x, const tk_q8_0_t* y)
{
    __m256 acc = _mm256_setzero_ps();
    size_t b;
    for (b = 0; b < nb; b++) {
        __m256 d = _mm256_set1_ps(tk_f16_to_f32(x[b].d) * tk_f16_to_f32(y[b].d));
        acc = _mm256_fmadd_ps(_mm256_cvtepi32_ps(tk_isum8_q4_avx2(x[b].qs, y[b].qs)), d, acc);
    }
    return tk_hsum8(acc);
}

TK_AVXVNNI
static inline __m256i tk_isum8_q8_vnni(const int8_t* a, const int8_t* b)
{
    __m256i x = _mm256_xor_si256(_mm256_loadu_si256((const __m256i*)(const void*)a), _mm256_set1_epi8((char)0x80));
    __m256i y = _mm256_loadu_si256((const __m256i*)(const void*)b);
    __m256i p = _mm256_dpbusd_avx_epi32(_mm256_setzero_si256(), x, y);
    __m256i s = _mm256_dpbusd_avx_epi32(_mm256_setzero_si256(), _mm256_set1_epi8(1), y);
    return _mm256_sub_epi32(p, _mm256_slli_epi32(s, 7));
}

TK_AVXVNNI
static inline __m256i tk_isum8_q4_vnni(const uint8_t* qs, const int8_t* b)
{
    __m256i n = tk_nibs_q4(qs), y = _mm256_loadu_si256((const __m256i*)(const void*)b);
    __m256i p = _mm256_dpbusd_avx_epi32(_mm256_setzero_si256(), n, y);
    __m256i s = _mm256_dpbusd_avx_epi32(_mm256_setzero_si256(), _mm256_set1_epi8(1), y);
    return _mm256_sub_epi32(p, _mm256_slli_epi32(s, 3));
}

TK_AVXVNNI
static float tk_dot_q8_0_vnni(size_t nb, const tk_q8_0_t* x, const tk_q8_0_t* y)
{
    __m256 acc = _mm256_setzero_ps();
    size_t b;
    for (b = 0; b < nb; b++) {
        __m256 d = _mm256_set1_ps(tk_f16_to_f32(x[b].d) * tk_f16_to_f32(y[b].d));
        acc = _mm256_fmadd_ps(_mm256_cvtepi32_ps(tk_isum8_q8_vnni(x[b].qs, y[b].qs)), d, acc);
    }
    return tk_hsum8(acc);
}

TK_AVXVNNI
static float tk_dot_q4_0_vnni(size_t nb, const tk_q4_0_t* x, const tk_q8_0_t* y)
{
    __m256 acc = _mm256_setzero_ps();
    size_t b;
    for (b = 0; b < nb; b++) {
        __m256 d = _mm256_set1_ps(tk_f16_to_f32(x[b].d) * tk_f16_to_f32(y[b].d));
        acc = _mm256_fmadd_ps(_mm256_cvtepi32_ps(tk_isum8_q4_vnni(x[b].qs, y[b].qs)), d, acc);
    }
    return tk_hsum8(acc);
}

TK_F16C
static void tk_f16_to_f32_f16c(float* dst, const uint16_t* src, size_t n)
{
    size_t i = 0;
    for (; i + 8 <= n; i += 8)
        _mm256_storeu_ps(dst + i, _mm256_cvtph_ps(_mm_loadu_si128((const __m128i*)(const void*)(src + i))));
    for (; i < n; i++)
        tk_stf32(dst + i, tk_f16_to_f32(tk_ld16(src + i)));
}

TK_F16C
static void tk_f32_to_f16_f16c(uint16_t* dst, const float* src, size_t n)
{
    size_t i = 0;
    for (; i + 8 <= n; i += 8)
        _mm_storeu_si128((__m128i*)(void*)(dst + i), _mm256_cvtps_ph(_mm256_loadu_ps(src + i), _MM_FROUND_TO_NEAREST_INT));
    for (; i < n; i++)
        tk_st16(dst + i, tk_f32_to_f16(src[i]));
}

#define TKT_PFX tk_tx_
#define TKT_ATTR TK_AVX2
#define TKT_V __m256
#define TKT_VL 8
#define TKT_MR 6
#define TKT_NV 2
#define TKT_DR 3
#define TKT_DC 3
#define TKT_ZERO() _mm256_setzero_ps()
#define TKT_SET1(x) _mm256_set1_ps(x)
#define TKT_LDU(p) _mm256_loadu_ps(p)
#define TKT_STU(p, v) _mm256_storeu_ps(p, v)
#define TKT_FMA(acc, s, b) _mm256_fmadd_ps(_mm256_set1_ps(s), b, acc)
#define TKT_FMADD(acc, x, y) _mm256_fmadd_ps(x, y, acc)
#define TKT_MUL(x, y) _mm256_mul_ps(x, y)
#define TKT_HROW(d, acc) \
    do { \
        unsigned hq_; \
        for (hq_ = 0; hq_ < TKT_DC; hq_++) \
            (d)[hq_] = tk_tx_hsum(acc[hq_]); \
    } while (0)
TK_AVX2
static inline float tk_tx_hsum(__m256 v)
{
    __m128 s = _mm_add_ps(_mm256_castps256_ps128(v), _mm256_extractf128_ps(v, 1));
    s = _mm_add_ps(s, _mm_movehl_ps(s, s));
    s = _mm_add_ss(s, _mm_shuffle_ps(s, s, 1));
    return _mm_cvtss_f32(s);
}
#include "tensork-tiny.inc"

void tk_kern_x86_init(uint64_t caps, tk_kern_t* kerns, int* ok, simd_t* tbl)
{
    tk_kern_t* k;
    int f16c = (caps & CPU_F16C) != 0;
    if (!(caps & CPU_AVX2))
        return;
    tbl[TK_T_AVX2] = simd_scalar;
    simd_override_avx2(&tbl[TK_T_AVX2]);
    k = &kerns[TK_T_AVX2];
    k->name = "avx2";
    k->tier = TK_T_AVX2;
    k->mr = 6;
    k->nr = 16;
    k->micro = tk_micro_avx2;
    k->dot_q8_0 = tk_dot_q8_0_avx2;
    k->dot_q4_0 = tk_dot_q4_0_avx2;
    k->dot_i8 = tbl[TK_T_AVX2].dot_i8;
    k->dot_f32 = tbl[TK_T_AVX2].dot;
    k->axpy_f32 = tbl[TK_T_AVX2].axpy;
    k->f16_to_f32 = f16c ? tk_f16_to_f32_f16c : tk_f16_to_f32_scalar;
    k->f32_to_f16 = f16c ? tk_f32_to_f16_f16c : tk_f32_to_f16_scalar;
    k->tiny = tk_tx_tiny;
    k->tiny_macs = TK_TINY_MACS_AVX2;
    ok[TK_T_AVX2] = 1;
    if (caps & CPU_AVX_VNNI) {
        tbl[TK_T_AVX2_VNNI] = tbl[TK_T_AVX2];
        simd_override_avxvnni(&tbl[TK_T_AVX2_VNNI]);
        kerns[TK_T_AVX2_VNNI] = *k;
        k = &kerns[TK_T_AVX2_VNNI];
        k->name = "avx2+vnni";
        k->tier = TK_T_AVX2_VNNI;
        k->dot_q8_0 = tk_dot_q8_0_vnni;
        k->dot_q4_0 = tk_dot_q4_0_vnni;
        k->dot_i8 = tbl[TK_T_AVX2_VNNI].dot_i8;
        k->dot_f32 = tbl[TK_T_AVX2_VNNI].dot;
        k->axpy_f32 = tbl[TK_T_AVX2_VNNI].axpy;
        ok[TK_T_AVX2_VNNI] = 1;
    }
    if ((caps & (CPU_AVX512F | CPU_AVX512BW | CPU_AVX512DQ)) == (CPU_AVX512F | CPU_AVX512BW | CPU_AVX512DQ)) {
        tbl[TK_T_AVX512] = tbl[ok[TK_T_AVX2_VNNI] ? TK_T_AVX2_VNNI : TK_T_AVX2];
        simd_override_avx512(&tbl[TK_T_AVX512]);
        if (caps & CPU_AVX512_VNNI)
            simd_override_avx512vnni(&tbl[TK_T_AVX512]);
        kerns[TK_T_AVX512] = kerns[ok[TK_T_AVX2_VNNI] ? TK_T_AVX2_VNNI : TK_T_AVX2];
        k = &kerns[TK_T_AVX512];
        k->name = "avx512";
        k->tier = TK_T_AVX512;
        k->mr = 8;
        k->nr = 32;
        k->micro = tk_micro_avx512;
        k->dot_i8 = tbl[TK_T_AVX512].dot_i8;
        k->dot_f32 = tbl[TK_T_AVX512].dot;
        k->axpy_f32 = tbl[TK_T_AVX512].axpy;
        ok[TK_T_AVX512] = 1;
    }
}
#else
void tk_kern_x86_init(uint64_t caps, tk_kern_t* kerns, int* ok, simd_t* tbl)
{
    (void)caps;
    (void)kerns;
    (void)ok;
    (void)tbl;
}
#endif
