#include "simdk.h"
#include <limits.h>
#include <math.h>
#include <string.h>

#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>

static uint64_t ai_hamming_u8_neon(const uint8_t* restrict a, const uint8_t* restrict b, size_t n)
{
    uint64_t total = 0;
    size_t i = 0;
    while (i + 64 <= n) {
        size_t chunk = (n - i) & ~(size_t)63u;
        if (chunk > 1984u)
            chunk = 1984u;
        size_t end = i + chunk;
        uint8x16_t s0 = vdupq_n_u8(0), s1 = vdupq_n_u8(0);
        uint8x16_t s2 = vdupq_n_u8(0), s3 = vdupq_n_u8(0);
        for (; i < end; i += 64) {
            s0 = vaddq_u8(s0, vcntq_u8(veorq_u8(vld1q_u8(a + i), vld1q_u8(b + i))));
            s1 = vaddq_u8(s1, vcntq_u8(veorq_u8(vld1q_u8(a + i + 16), vld1q_u8(b + i + 16))));
            s2 = vaddq_u8(s2, vcntq_u8(veorq_u8(vld1q_u8(a + i + 32), vld1q_u8(b + i + 32))));
            s3 = vaddq_u8(s3, vcntq_u8(veorq_u8(vld1q_u8(a + i + 48), vld1q_u8(b + i + 48))));
        }
        uint16x8_t p0 = vaddq_u16(vpaddlq_u8(s0), vpaddlq_u8(s1));
        uint16x8_t p1 = vaddq_u16(vpaddlq_u8(s2), vpaddlq_u8(s3));
        total += (uint64_t)vaddvq_u16(vaddq_u16(p0, p1));
    }
    if (i + 16 <= n) {
        uint8x16_t s = vdupq_n_u8(0);
        for (; i + 16 <= n; i += 16)
            s = vaddq_u8(s, vcntq_u8(veorq_u8(vld1q_u8(a + i), vld1q_u8(b + i))));
        total += (uint64_t)vaddlvq_u8(s);
    }
    if (i < n)
        total += simd_scalar_hamming_u8(a + i, b + i, n - i);
    return total;
}

static void ai_fastscan_adc4_neon(uint16_t* restrict out, const uint8_t* restrict lut,
    const uint8_t* restrict codes, size_t n_sub, size_t n_vecs)
{
    uint8x16_t mask0f = vdupq_n_u8(0x0f);
    size_t n_blocks = n_vecs / 32u + ((n_vecs % 32u) != 0u);
    for (size_t blk = 0; blk < n_blocks; blk++) {
        uint16x8_t a0 = vdupq_n_u16(0), a1 = vdupq_n_u16(0);
        uint16x8_t a2 = vdupq_n_u16(0), a3 = vdupq_n_u16(0);
        const uint8_t* bp = codes + blk * n_sub * 16u;
        for (size_t s = 0; s < n_sub; s++) {
            uint8x16_t tbl = vld1q_u8(lut + s * 16u);
            uint8x16_t c = vld1q_u8(bp + s * 16u);
            uint8x16_t lo = vqtbl1q_u8(tbl, vandq_u8(c, mask0f));
            uint8x16_t hi = vqtbl1q_u8(tbl, vshrq_n_u8(c, 4));
            a0 = vaddw_u8(a0, vget_low_u8(lo));
            a1 = vaddw_high_u8(a1, lo);
            a2 = vaddw_u8(a2, vget_low_u8(hi));
            a3 = vaddw_high_u8(a3, hi);
        }
        size_t base = blk * 32u;
        if (n_vecs - base >= 32u) {
            vst1q_u16(out + base, a0);
            vst1q_u16(out + base + 8u, a1);
            vst1q_u16(out + base + 16u, a2);
            vst1q_u16(out + base + 24u, a3);
        } else {
            uint16_t tmp[32];
            vst1q_u16(tmp, a0);
            vst1q_u16(tmp + 8u, a1);
            vst1q_u16(tmp + 16u, a2);
            vst1q_u16(tmp + 24u, a3);
            memcpy(out + base, tmp, (n_vecs - base) * sizeof(uint16_t));
        }
    }
}
#endif

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>

DYN_SIMD_TARGET("avx2")
static uint64_t ai_hamming_u8_avx2(const uint8_t* restrict a, const uint8_t* restrict b, size_t n)
{
    const __m256i lookup = _mm256_setr_epi8(
        0, 1, 1, 2, 1, 2, 2, 3, 1, 2, 2, 3, 2, 3, 3, 4,
        0, 1, 1, 2, 1, 2, 2, 3, 1, 2, 2, 3, 2, 3, 3, 4);
    const __m256i mask0f = _mm256_set1_epi8(0x0f);
    const __m256i zero = _mm256_setzero_si256();
    uint64_t total = 0;
    size_t i = 0;
    while (i + 32 <= n) {
        size_t chunk = (n - i) & ~(size_t)31u;
        if (chunk > 65536u)
            chunk = 65536u;
        size_t end = i + chunk;
        __m256i acc0 = zero;
        __m256i acc1 = zero;
        for (; i + 64 <= end; i += 64) {
            __m256i x0 = _mm256_xor_si256(
                _mm256_loadu_si256((const __m256i*)(a + i)),
                _mm256_loadu_si256((const __m256i*)(b + i)));
            __m256i x1 = _mm256_xor_si256(
                _mm256_loadu_si256((const __m256i*)(a + i + 32)),
                _mm256_loadu_si256((const __m256i*)(b + i + 32)));
            __m256i lo0 = _mm256_shuffle_epi8(lookup, _mm256_and_si256(x0, mask0f));
            __m256i hi0 = _mm256_shuffle_epi8(lookup, _mm256_and_si256(_mm256_srli_epi16(x0, 4), mask0f));
            __m256i lo1 = _mm256_shuffle_epi8(lookup, _mm256_and_si256(x1, mask0f));
            __m256i hi1 = _mm256_shuffle_epi8(lookup, _mm256_and_si256(_mm256_srli_epi16(x1, 4), mask0f));
            acc0 = _mm256_add_epi64(acc0, _mm256_sad_epu8(_mm256_add_epi8(lo0, hi0), zero));
            acc1 = _mm256_add_epi64(acc1, _mm256_sad_epu8(_mm256_add_epi8(lo1, hi1), zero));
        }
        for (; i + 32 <= end; i += 32) {
            __m256i x = _mm256_xor_si256(
                _mm256_loadu_si256((const __m256i*)(a + i)),
                _mm256_loadu_si256((const __m256i*)(b + i)));
            __m256i lo = _mm256_shuffle_epi8(lookup, _mm256_and_si256(x, mask0f));
            __m256i hi = _mm256_shuffle_epi8(lookup, _mm256_and_si256(_mm256_srli_epi16(x, 4), mask0f));
            acc0 = _mm256_add_epi64(acc0, _mm256_sad_epu8(_mm256_add_epi8(lo, hi), zero));
        }
        __m256i acc = _mm256_add_epi64(acc0, acc1);
        uint64_t lanes[4];
        _mm256_storeu_si256((__m256i*)lanes, acc);
        total += lanes[0] + lanes[1] + lanes[2] + lanes[3];
    }
    if (i < n)
        total += simd_scalar_hamming_u8(a + i, b + i, n - i);
    return total;
}

DYN_SIMD_TARGET("avx2")
static void ai_fastscan_adc4_avx2(uint16_t* restrict out, const uint8_t* restrict lut,
    const uint8_t* restrict codes, size_t n_sub, size_t n_vecs)
{
    const __m128i mask0f = _mm_set1_epi8(0x0f);
    size_t n_blocks = n_vecs / 32u + ((n_vecs % 32u) != 0u);
    for (size_t blk = 0; blk < n_blocks; blk++) {
        __m256i a_lo = _mm256_setzero_si256();
        __m256i a_hi = _mm256_setzero_si256();
        const uint8_t* bp = codes + blk * n_sub * 16u;
        for (size_t s = 0; s < n_sub; s++) {
            __m128i tbl = _mm_loadu_si128((const __m128i*)(lut + s * 16u));
            __m128i c = _mm_loadu_si128((const __m128i*)(bp + s * 16u));
            __m128i lo = _mm_shuffle_epi8(tbl, _mm_and_si128(c, mask0f));
            __m128i hi = _mm_shuffle_epi8(tbl, _mm_and_si128(_mm_srli_epi16(c, 4), mask0f));
            a_lo = _mm256_add_epi16(a_lo, _mm256_cvtepu8_epi16(lo));
            a_hi = _mm256_add_epi16(a_hi, _mm256_cvtepu8_epi16(hi));
        }
        size_t base = blk * 32u;
        if (n_vecs - base >= 32u) {
            _mm256_storeu_si256((__m256i*)(out + base), a_lo);
            _mm256_storeu_si256((__m256i*)(out + base + 16u), a_hi);
        } else {
            uint16_t tmp[32];
            _mm256_storeu_si256((__m256i*)tmp, a_lo);
            _mm256_storeu_si256((__m256i*)(tmp + 16u), a_hi);
            memcpy(out + base, tmp, (n_vecs - base) * sizeof(uint16_t));
        }
    }
}

DYN_SIMD_TARGET("avx2")
static void ai_fwht_stage_avx2(float* a, float* b, size_t h)
{
    size_t j = 0;
    for (; j + 8 <= h; j += 8) {
        __m256 u = _mm256_loadu_ps(a + j);
        __m256 v = _mm256_loadu_ps(b + j);
        _mm256_storeu_ps(a + j, _mm256_add_ps(u, v));
        _mm256_storeu_ps(b + j, _mm256_sub_ps(u, v));
    }
    for (; j < h; j++) {
        float u = a[j];
        float v = b[j];
        a[j] = u + v;
        b[j] = u - v;
    }
}

static int g_ai_avx2 = 0;
#endif

void simd_ai_init(simd_t* t, uint64_t caps)
{
    t->hamming_u8 = simd_scalar_hamming_u8;
    t->fastscan_adc4 = simd_scalar_fastscan_adc4;
#if defined(__aarch64__) || defined(_M_ARM64)
    if (caps & CPU_NEON) {
        t->hamming_u8 = ai_hamming_u8_neon;
        t->fastscan_adc4 = ai_fastscan_adc4_neon;
    }
#elif defined(__x86_64__) || defined(_M_X64)
    if (caps & CPU_AVX2) {
        t->hamming_u8 = ai_hamming_u8_avx2;
        t->fastscan_adc4 = ai_fastscan_adc4_avx2;
        g_ai_avx2 = 1;
    }
#else
    (void)caps;
#endif
}

void simd_fwht_f32(float* x, size_t n, const float* signs, int normalize)
{
    if (!x || n == 0u || !is_pow2(n))
        return;
    if (signs) {
        for (size_t i = 0; i < n; i++)
            x[i] *= signs[i];
    }
    for (size_t h = 1; h < n; h <<= 1) {
        size_t step = h << 1;
        for (size_t i = 0; i < n; i += step) {
            float* a = x + i;
            float* b = x + i + h;
#if defined(__x86_64__) || defined(_M_X64)
            if (g_ai_avx2 && h >= 8) {
                ai_fwht_stage_avx2(a, b, h);
                continue;
            }
#endif
            size_t j = 0;
#if defined(__aarch64__) || defined(_M_ARM64)
            for (; j + 4 <= h; j += 4) {
                float32x4_t u = vld1q_f32(a + j);
                float32x4_t v = vld1q_f32(b + j);
                vst1q_f32(a + j, vaddq_f32(u, v));
                vst1q_f32(b + j, vsubq_f32(u, v));
            }
#endif
            for (; j < h; j++) {
                float u = a[j];
                float v = b[j];
                a[j] = u + v;
                b[j] = u - v;
            }
        }
    }
    if (normalize && n > 1u) {
        float scale = 1.0f / sqrtf((float)n);
        simd.mul_s(x, x, scale, n);
    }
}

int simd_fsq_quantize_f32(const float* x, size_t n_vecs, size_t d,
    const int32_t* levels, int32_t* out_idx, float* out_q)
{
    if (!x || !levels || !out_idx || d == 0u)
        return -1;
    int64_t prod = 1;
    for (size_t j = 0; j < d; j++) {
        if (levels[j] < 2 || prod > INT32_MAX / levels[j])
            return -1;
        prod *= (int64_t)levels[j];
    }
    for (size_t v = 0; v < n_vecs; v++) {
        const float* row = x + v * d;
        float* qrow = out_q ? (out_q + v * d) : NULL;
        int64_t code = 0;
        int64_t stride = 1;
        for (size_t j = 0; j < d; j++) {
            float z = row[j];
            if (isnan(z))
                return -1;
            int32_t L = levels[j];
            double half = (double)(L - 1) * 0.5;
            double u = tanh((double)z);
            double r = nearbyint(u * half + half);
            double max_k = (double)(L - 1);
            int32_t k = r <= 0.0 ? 0 : (r >= max_k ? (L - 1) : (int32_t)r);
            code += (int64_t)k * stride;
            stride *= (int64_t)L;
            if (qrow)
                qrow[j] = (float)(((double)k - half) / half);
        }
        out_idx[v] = (int32_t)code;
    }
    return 0;
}

double simd_sparse_dot_f32(const int32_t* idx_a, const float* val_a, size_t na,
    const int32_t* idx_b, const float* val_b, size_t nb)
{
    size_t i = 0, j = 0;
    double sum = 0.0;
    while (i < na && j < nb) {
        int32_t a = idx_a[i], b = idx_b[j];
        if (a == b) {
            sum += (double)val_a[i] * (double)val_b[j];
            i++;
            j++;
        } else if (a < b) {
            i++;
        } else {
            j++;
        }
    }
    return sum;
}

double simd_sparse_block_max_dot_f32(const int32_t* q_idx, const float* q_val, size_t nq,
    const int32_t* d_idx, const float* d_max, size_t nd)
{
    size_t i = 0, j = 0;
    double sum = 0.0;
    while (i < nq && j < nd) {
        int32_t a = q_idx[i], b = d_idx[j];
        if (a == b) {
            if (q_val[i] > 0.0f)
                sum += (double)q_val[i] * (double)d_max[j];
            i++;
            j++;
        } else if (a < b) {
            i++;
        } else {
            j++;
        }
    }
    return sum;
}
