#include "simdk.h"

#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>

#if defined(__clang__)
#define SIMD_DOTPROD_TARGET __attribute__((target("dotprod")))
#else
#define SIMD_DOTPROD_TARGET __attribute__((target("arch=armv8.2-a+dotprod")))
#endif

SIMD_DOTPROD_TARGET
static int32_t simd_dotprod_dot_i8(const int8_t* restrict a, const int8_t* restrict b, size_t n)
{
    int32x4_t acc0 = vdupq_n_s32(0), acc1 = vdupq_n_s32(0), acc2 = vdupq_n_s32(0), acc3 = vdupq_n_s32(0);
    size_t i = 0;
    for (; i + 64 <= n; i += 64) {
        acc0 = vdotq_s32(acc0, vld1q_s8(a + i), vld1q_s8(b + i));
        acc1 = vdotq_s32(acc1, vld1q_s8(a + i + 16), vld1q_s8(b + i + 16));
        acc2 = vdotq_s32(acc2, vld1q_s8(a + i + 32), vld1q_s8(b + i + 32));
        acc3 = vdotq_s32(acc3, vld1q_s8(a + i + 48), vld1q_s8(b + i + 48));
    }
    for (; i + 16 <= n; i += 16)
        acc0 = vdotq_s32(acc0, vld1q_s8(a + i), vld1q_s8(b + i));
    uint32_t r = (uint32_t)vaddvq_s32(vaddq_s32(vaddq_s32(acc0, acc1), vaddq_s32(acc2, acc3)));
    for (; i < n; i++)
        r += (uint32_t)((int32_t)a[i] * (int32_t)b[i]);
    return (int32_t)r;
}

void simd_override_dotprod(simd_t* t)
{
    t->dot_i8 = simd_dotprod_dot_i8;
}
#else
void simd_override_dotprod(simd_t* t) { (void)t; }
#endif

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>

DYN_SIMD_TARGET("avx2,avxvnni")
static int32_t simd_avxvnni_dot_i8(const int8_t* restrict a, const int8_t* restrict b, size_t n)
{
    const __m256i flip = _mm256_set1_epi8((char)0x80), ones = _mm256_set1_epi8(1);
    __m256i acc = _mm256_setzero_si256(), sy = _mm256_setzero_si256();
    size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        __m256i x = _mm256_xor_si256(_mm256_loadu_si256((const __m256i*)(const void*)(a + i)), flip);
        __m256i y = _mm256_loadu_si256((const __m256i*)(const void*)(b + i));
        acc = _mm256_dpbusd_avx_epi32(acc, x, y);
        sy = _mm256_dpbusd_avx_epi32(sy, ones, y);
    }
    acc = _mm256_sub_epi32(acc, _mm256_slli_epi32(sy, 7));
    __m128i s = _mm_add_epi32(_mm256_castsi256_si128(acc), _mm256_extracti128_si256(acc, 1));
    s = _mm_add_epi32(s, _mm_shuffle_epi32(s, 0x4E));
    s = _mm_add_epi32(s, _mm_shuffle_epi32(s, 0xB1));
    uint32_t r = (uint32_t)_mm_cvtsi128_si32(s);
    for (; i < n; i++)
        r += (uint32_t)((int32_t)a[i] * (int32_t)b[i]);
    return (int32_t)r;
}

DYN_SIMD_TARGET("avx512f,avx512bw,avx512dq,avx512vnni")
static int32_t simd_avx512vnni_dot_i8(const int8_t* restrict a, const int8_t* restrict b, size_t n)
{
    const __m512i flip = _mm512_set1_epi8((char)0x80), ones = _mm512_set1_epi8(1);
    __m512i acc = _mm512_setzero_si512(), sy = _mm512_setzero_si512();
    size_t i = 0;
    for (; i + 64 <= n; i += 64) {
        __m512i x = _mm512_xor_si512(_mm512_loadu_si512((const void*)(a + i)), flip);
        __m512i y = _mm512_loadu_si512((const void*)(b + i));
        acc = _mm512_dpbusd_epi32(acc, x, y);
        sy = _mm512_dpbusd_epi32(sy, ones, y);
    }
    acc = _mm512_sub_epi32(acc, _mm512_slli_epi32(sy, 7));
    uint32_t r = (uint32_t)_mm512_reduce_add_epi32(acc);
    for (; i < n; i++)
        r += (uint32_t)((int32_t)a[i] * (int32_t)b[i]);
    return (int32_t)r;
}

void simd_override_avxvnni(simd_t* t)
{
    t->dot_i8 = simd_avxvnni_dot_i8;
}

void simd_override_avx512vnni(simd_t* t)
{
    t->dot_i8 = simd_avx512vnni_dot_i8;
}
#else
void simd_override_avxvnni(simd_t* t) { (void)t; }
void simd_override_avx512vnni(simd_t* t) { (void)t; }
#endif
