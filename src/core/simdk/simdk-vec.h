#ifndef DYNAJS_SIMDK_VEC_H
#define DYNAJS_SIMDK_VEC_H

#include "simdk.h"

#if !defined(DVEC_NEON) && !defined(DVEC_SSE42) && !defined(DVEC_AVX2) && !defined(DVEC_AVX512) && !defined(DVEC_SWAR)
#define DVEC_SWAR 1
#endif

#if defined(DVEC_NEON)

#include <arm_neon.h>
#define DV_TARGET
#define DV_W 16
#define DV_SHIFT 2
#define DV_ALL (~UINT64_C(0))
typedef uint8x16_t dv_t;
typedef uint8x16_t dv_m;

#elif defined(DVEC_SSE42)

#include <immintrin.h>
#define DV_TARGET DYN_SIMD_TARGET("sse4.2")
#define DV_W 16
#define DV_SHIFT 0
#define DV_ALL UINT64_C(0xffff)
typedef __m128i dv_t;
typedef __m128i dv_m;

#elif defined(DVEC_AVX2)

#include <immintrin.h>
#define DV_TARGET DYN_SIMD_TARGET("avx2")
#define DV_W 32
#define DV_SHIFT 0
#define DV_ALL UINT64_C(0xffffffff)
typedef __m256i dv_t;
typedef __m256i dv_m;

#elif defined(DVEC_AVX512)

#include <immintrin.h>
#define DV_TARGET DYN_SIMD_TARGET("avx512f,avx512bw,avx512dq")
#define DV_W 64
#define DV_SHIFT 0
#define DV_ALL (~UINT64_C(0))
typedef __m512i dv_t;
typedef __mmask64 dv_m;

#else

#define DV_TARGET
#define DV_W 8
#define DV_SHIFT 3
#define DV_HI UINT64_C(0x8080808080808080)
#define DV_ALL DV_HI
typedef uint64_t dv_t;
typedef uint64_t dv_m;

#endif

#if DYN_SIMD_GNU
#define DV_FN static inline __attribute__((always_inline)) DV_TARGET
#else
#define DV_FN static inline
#endif

#if defined(DVEC_NEON)

DV_FN dv_t dv_load(const uint8_t* p) { return vld1q_u8(p); }
DV_FN void dv_store(uint8_t* p, dv_t v) { vst1q_u8(p, v); }
DV_FN dv_t dv_set1(uint8_t c) { return vdupq_n_u8(c); }
DV_FN dv_m dv_eq(dv_t a, dv_t b) { return vceqq_u8(a, b); }
DV_FN dv_m dv_lt(dv_t a, dv_t b) { return vcltq_u8(a, b); }
DV_FN dv_m dv_mor(dv_m a, dv_m b) { return vorrq_u8(a, b); }
DV_FN dv_m dv_mand(dv_m a, dv_m b) { return vandq_u8(a, b); }
DV_FN uint64_t dv_bits(dv_m m)
{
    return vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(m), 4)), 0);
}
DV_FN dv_t dv_sub(dv_t a, dv_t b) { return vsubq_u8(a, b); }
DV_FN dv_t dv_xor(dv_t a, dv_t b) { return veorq_u8(a, b); }
DV_FN dv_t dv_vor(dv_t a, dv_t b) { return vorrq_u8(a, b); }
DV_FN dv_t dv_keep(dv_m m, dv_t v) { return vandq_u8(m, v); }

#elif defined(DVEC_SSE42)

DV_FN dv_t dv_load(const uint8_t* p) { return _mm_loadu_si128((const __m128i*)p); }
DV_FN void dv_store(uint8_t* p, dv_t v) { _mm_storeu_si128((__m128i*)p, v); }
DV_FN dv_t dv_set1(uint8_t c) { return _mm_set1_epi8((char)c); }
DV_FN dv_m dv_eq(dv_t a, dv_t b) { return _mm_cmpeq_epi8(a, b); }
DV_FN dv_m dv_lt(dv_t a, dv_t b)
{
    __m128i flip = _mm_set1_epi8((char)0x80);
    return _mm_cmplt_epi8(_mm_xor_si128(a, flip), _mm_xor_si128(b, flip));
}
DV_FN dv_m dv_mor(dv_m a, dv_m b) { return _mm_or_si128(a, b); }
DV_FN dv_m dv_mand(dv_m a, dv_m b) { return _mm_and_si128(a, b); }
DV_FN uint64_t dv_bits(dv_m m) { return (uint32_t)_mm_movemask_epi8(m); }
DV_FN dv_t dv_sub(dv_t a, dv_t b) { return _mm_sub_epi8(a, b); }
DV_FN dv_t dv_xor(dv_t a, dv_t b) { return _mm_xor_si128(a, b); }
DV_FN dv_t dv_vor(dv_t a, dv_t b) { return _mm_or_si128(a, b); }
DV_FN dv_t dv_keep(dv_m m, dv_t v) { return _mm_and_si128(m, v); }

#elif defined(DVEC_AVX2)

DV_FN dv_t dv_load(const uint8_t* p) { return _mm256_loadu_si256((const __m256i*)p); }
DV_FN void dv_store(uint8_t* p, dv_t v) { _mm256_storeu_si256((__m256i*)p, v); }
DV_FN dv_t dv_set1(uint8_t c) { return _mm256_set1_epi8((char)c); }
DV_FN dv_m dv_eq(dv_t a, dv_t b) { return _mm256_cmpeq_epi8(a, b); }
DV_FN dv_m dv_lt(dv_t a, dv_t b)
{
    __m256i flip = _mm256_set1_epi8((char)0x80);
    return _mm256_cmpgt_epi8(_mm256_xor_si256(b, flip), _mm256_xor_si256(a, flip));
}
DV_FN dv_m dv_mor(dv_m a, dv_m b) { return _mm256_or_si256(a, b); }
DV_FN dv_m dv_mand(dv_m a, dv_m b) { return _mm256_and_si256(a, b); }
DV_FN uint64_t dv_bits(dv_m m) { return (uint32_t)_mm256_movemask_epi8(m); }
DV_FN dv_t dv_sub(dv_t a, dv_t b) { return _mm256_sub_epi8(a, b); }
DV_FN dv_t dv_xor(dv_t a, dv_t b) { return _mm256_xor_si256(a, b); }
DV_FN dv_t dv_vor(dv_t a, dv_t b) { return _mm256_or_si256(a, b); }
DV_FN dv_t dv_keep(dv_m m, dv_t v) { return _mm256_and_si256(m, v); }

#elif defined(DVEC_AVX512)

DV_FN dv_t dv_load(const uint8_t* p) { return _mm512_loadu_si512((const void*)p); }
DV_FN void dv_store(uint8_t* p, dv_t v) { _mm512_storeu_si512((void*)p, v); }
DV_FN dv_t dv_set1(uint8_t c) { return _mm512_set1_epi8((char)c); }
DV_FN dv_m dv_eq(dv_t a, dv_t b) { return _mm512_cmpeq_epu8_mask(a, b); }
DV_FN dv_m dv_lt(dv_t a, dv_t b) { return _mm512_cmplt_epu8_mask(a, b); }
DV_FN dv_m dv_mor(dv_m a, dv_m b) { return a | b; }
DV_FN dv_m dv_mand(dv_m a, dv_m b) { return a & b; }
DV_FN uint64_t dv_bits(dv_m m) { return (uint64_t)m; }
DV_FN dv_t dv_sub(dv_t a, dv_t b) { return _mm512_sub_epi8(a, b); }
DV_FN dv_t dv_xor(dv_t a, dv_t b) { return _mm512_xor_si512(a, b); }
DV_FN dv_t dv_vor(dv_t a, dv_t b) { return _mm512_or_si512(a, b); }
DV_FN dv_t dv_keep(dv_m m, dv_t v) { return _mm512_maskz_mov_epi8(m, v); }

#else

DV_FN uint64_t dv_le64(uint64_t v)
{
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    return __builtin_bswap64(v);
#else
    return v;
#endif
}
DV_FN dv_t dv_load(const uint8_t* p)
{
    uint64_t v;
    memcpy(&v, p, 8);
    return dv_le64(v);
}
DV_FN void dv_store(uint8_t* p, dv_t v)
{
    v = dv_le64(v);
    memcpy(p, &v, 8);
}
DV_FN dv_t dv_set1(uint8_t c) { return UINT64_C(0x0101010101010101) * c; }
DV_FN dv_m dv_eq(dv_t a, dv_t b)
{
    uint64_t x = a ^ b;
    return ~(((x & ~DV_HI) + ~DV_HI) | x) & DV_HI;
}
DV_FN dv_m dv_lt(dv_t a, dv_t b)
{
    return ((~a & b) | (~(a ^ b) & ~((a | DV_HI) - (b & ~DV_HI)))) & DV_HI;
}
DV_FN dv_m dv_mor(dv_m a, dv_m b) { return a | b; }
DV_FN dv_m dv_mand(dv_m a, dv_m b) { return a & b; }
DV_FN uint64_t dv_bits(dv_m m) { return m; }
DV_FN dv_t dv_sub(dv_t a, dv_t b)
{
    return ((a | DV_HI) - (b & ~DV_HI)) ^ ((a ^ ~b) & DV_HI);
}
DV_FN dv_t dv_xor(dv_t a, dv_t b) { return a ^ b; }
DV_FN dv_t dv_vor(dv_t a, dv_t b) { return a | b; }
DV_FN dv_t dv_keep(dv_m m, dv_t v) { return ((m >> 7) * 0xff) & v; }

#endif

#endif
