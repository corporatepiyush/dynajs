#include "tensork-int.h"
#include "tensork-nn.h"

#include <math.h>

#if defined(__x86_64__)
#include <immintrin.h>

#define TKO_AVX2 __attribute__((target("avx2,fma")))
#define TKO_PFX tk_ox_
#define TKO_ATTR TKO_AVX2
#define TKO_NAME "avx2"
#define TKO_V __m256
#define TKO_VI __m256i
#define TKO_VL 8
#define TKO_SET1(x) _mm256_set1_ps(x)
#define TKO_SETI(x) _mm256_set1_epi32(x)
#define TKO_LDU(p) _mm256_loadu_ps(p)
#define TKO_STU(p, v) _mm256_storeu_ps(p, v)
#define TKO_ADD(a, b) _mm256_add_ps(a, b)
#define TKO_SUB(a, b) _mm256_sub_ps(a, b)
#define TKO_MUL(a, b) _mm256_mul_ps(a, b)
#define TKO_DIV(a, b) _mm256_div_ps(a, b)
#define TKO_FMA(a, b, c) _mm256_fmadd_ps(a, b, c)
TKO_AVX2
static inline __m256 tk_ox_max(__m256 a, __m256 b)
{
    return _mm256_blendv_ps(_mm256_max_ps(a, b), a, _mm256_cmp_ps(a, a, _CMP_UNORD_Q));
}

TKO_AVX2
static inline __m256 tk_ox_min(__m256 a, __m256 b)
{
    return _mm256_blendv_ps(_mm256_min_ps(a, b), a, _mm256_cmp_ps(a, a, _CMP_UNORD_Q));
}

#define TKO_MAX(a, b) tk_ox_max((a), (b))
#define TKO_MIN(a, b) tk_ox_min((a), (b))
#define TKO_RINT(a) _mm256_round_ps(a, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC)
#define TKO_TOI(a) _mm256_cvtps_epi32(a)
#define TKO_ADDI(a, b) _mm256_add_epi32(a, b)
#define TKO_SUBI(a, b) _mm256_sub_epi32(a, b)
#define TKO_SRAI1(a) _mm256_srai_epi32(a, 1)
#define TKO_SLLI23(a) _mm256_slli_epi32(a, 23)
#define TKO_ASF(a) _mm256_castsi256_ps(a)
#define TKO_SELLT(a, b, x, y) _mm256_blendv_ps(y, x, _mm256_cmp_ps(a, b, _CMP_LT_OQ))
#define TKO_SELUNORD(a, x, y) _mm256_blendv_ps(x, y, _mm256_cmp_ps(a, a, _CMP_EQ_OQ))

TKO_AVX2
static inline float tk_ox_hsum(__m256 v)
{
    __m128 s = _mm_add_ps(_mm256_castps256_ps128(v), _mm256_extractf128_ps(v, 1));
    s = _mm_add_ps(s, _mm_movehl_ps(s, s));
    s = _mm_add_ss(s, _mm_shuffle_ps(s, s, 1));
    return _mm_cvtss_f32(s);
}

TKO_AVX2
static inline float tk_ox_hmax(__m256 v)
{
    __m128 lo = _mm256_castps256_ps128(v);
    __m128 hi = _mm256_extractf128_ps(v, 1);
    __m128 s = _mm_blendv_ps(_mm_max_ps(lo, hi), lo, _mm_cmp_ps(lo, lo, _CMP_UNORD_Q));
    __m128 h = _mm_movehl_ps(s, s);
    s = _mm_blendv_ps(_mm_max_ps(s, h), s, _mm_cmp_ps(s, s, _CMP_UNORD_Q));
    __m128 t = _mm_shuffle_ps(s, s, 1);
    s = _mm_blendv_ps(_mm_max_ps(s, t), s, _mm_cmp_ps(s, s, _CMP_UNORD_Q));
    return _mm_cvtss_f32(s);
}

#define TKO_HSUM(v) tk_ox_hsum(v)
#define TKO_HMAX(v) tk_ox_hmax(v)
#include "tensork-ops.inc"

const tk_ops_t* tk_ops_avx2(void)
{
    return &tk_ox_table;
}
#else
const tk_ops_t* tk_ops_avx2(void)
{
    return NULL;
}
#endif
