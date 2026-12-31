#include "mlk.h"

#include <stdatomic.h>

#if (defined(__x86_64__) || defined(_M_X64)) && (defined(__GNUC__) || defined(__clang__)) && !defined(DYN_ML_NO_SIMD)
#include <immintrin.h>
#define MLK_HAVE_X86 1
#define MLK_AVX2_TARGET __attribute__((target("avx2,fma")))
#elif (defined(__aarch64__) || defined(_M_ARM64)) && !defined(DYN_ML_NO_SIMD)
#include <arm_neon.h>
#define MLK_HAVE_NEON 1
#endif

// Pluggable parallel dispatch (serial default for standalone mlk tests;
// hooked to dyn_par_plan/dyn_par_run/dyn_par_barrier by dyna:ml init).

static _Atomic(mlk_par_plan_fn) mlk_g_par_plan = NULL;
static _Atomic(mlk_par_run_fn) mlk_g_par_run = NULL;
static _Atomic(mlk_par_barrier_fn) mlk_g_par_bar = NULL;

void mlk_set_par(mlk_par_plan_fn plan_fn, mlk_par_run_fn run_fn,
    mlk_par_barrier_fn bar_fn)
{
    atomic_store_explicit(&mlk_g_par_plan, plan_fn, memory_order_release);
    atomic_store_explicit(&mlk_g_par_run, run_fn, memory_order_release);
    atomic_store_explicit(&mlk_g_par_bar, bar_fn, memory_order_release);
}

unsigned mlk_par_plan(size_t units, size_t min_units_per_worker, unsigned cap)
{
    mlk_par_plan_fn fn = atomic_load_explicit(&mlk_g_par_plan, memory_order_acquire);
    if (!fn)
        return 1u;
    return fn(units, min_units_per_worker, cap);
}

unsigned mlk_par_run(unsigned nworkers, mlk_par_fn fn, void* arg)
{
    mlk_par_run_fn run_fn;
    if (nworkers <= 1u) {
        fn(arg, 0u, 1u, NULL);
        return 1u;
    }
    run_fn = atomic_load_explicit(&mlk_g_par_run, memory_order_acquire);
    if (!run_fn) {
        fn(arg, 0u, 1u, NULL);
        return 1u;
    }
    return run_fn(nworkers, fn, arg);
}

void mlk_par_barrier(mlk_par_ctx_t* bar)
{
    mlk_par_barrier_fn bar_fn;
    if (!bar)
        return;
    bar_fn = atomic_load_explicit(&mlk_g_par_bar, memory_order_acquire);
    if (bar_fn)
        bar_fn(bar);
}

// Runtime CPU feature detection (cached atomically, TSan-clean)

#ifdef MLK_HAVE_X86
static _Atomic int mlk_g_avx2 = 0;

static inline int mlk_has_avx2(void)
{
    int v = atomic_load_explicit(&mlk_g_avx2, memory_order_relaxed);
    if (v == 0) {
        int ok = (__builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma")) ? 1 : -1;
        atomic_store_explicit(&mlk_g_avx2, ok, memory_order_relaxed);
        v = ok;
    }
    return v > 0;
}

MLK_AVX2_TARGET
static inline double mlk_hsum256(__m256d v)
{
    __m128d lo = _mm256_castpd256_pd128(v);
    __m128d hi = _mm256_extractf128_pd(v, 1);
    __m128d s = _mm_add_pd(lo, hi);
    __m128d shuf = _mm_unpackhi_pd(s, s);
    return _mm_cvtsd_f64(_mm_add_sd(s, shuf));
}

MLK_AVX2_TARGET
static double mlk_dot_avx2(const double* a, const double* b, size_t n)
{
    __m256d acc0 = _mm256_setzero_pd();
    __m256d acc1 = _mm256_setzero_pd();
    size_t j = 0;
    double rem = 0.0;
    for (; j + 8u <= n; j += 8u) {
        __m256d a0 = _mm256_loadu_pd(a + j);
        __m256d b0 = _mm256_loadu_pd(b + j);
        __m256d a1 = _mm256_loadu_pd(a + j + 4u);
        __m256d b1 = _mm256_loadu_pd(b + j + 4u);
        acc0 = _mm256_fmadd_pd(a0, b0, acc0);
        acc1 = _mm256_fmadd_pd(a1, b1, acc1);
    }
    for (; j + 4u <= n; j += 4u) {
        __m256d a0 = _mm256_loadu_pd(a + j);
        __m256d b0 = _mm256_loadu_pd(b + j);
        acc0 = _mm256_fmadd_pd(a0, b0, acc0);
    }
    for (; j < n; j++)
        rem += a[j] * b[j];
    return mlk_hsum256(_mm256_add_pd(acc0, acc1)) + rem;
}

MLK_AVX2_TARGET
static double mlk_sqdist_avx2(const double* a, const double* b, size_t n)
{
    __m256d acc0 = _mm256_setzero_pd();
    __m256d acc1 = _mm256_setzero_pd();
    size_t j = 0;
    double rem = 0.0;
    for (; j + 8u <= n; j += 8u) {
        __m256d d0 = _mm256_sub_pd(_mm256_loadu_pd(a + j), _mm256_loadu_pd(b + j));
        __m256d d1 = _mm256_sub_pd(_mm256_loadu_pd(a + j + 4u), _mm256_loadu_pd(b + j + 4u));
        acc0 = _mm256_fmadd_pd(d0, d0, acc0);
        acc1 = _mm256_fmadd_pd(d1, d1, acc1);
    }
    for (; j + 4u <= n; j += 4u) {
        __m256d d0 = _mm256_sub_pd(_mm256_loadu_pd(a + j), _mm256_loadu_pd(b + j));
        acc0 = _mm256_fmadd_pd(d0, d0, acc0);
    }
    for (; j < n; j++) {
        double d = a[j] - b[j];
        rem += d * d;
    }
    return mlk_hsum256(_mm256_add_pd(acc0, acc1)) + rem;
}

MLK_AVX2_TARGET
static void mlk_axpy_avx2(double* restrict y, double alpha,
    const double* restrict x, size_t n)
{
    __m256d va = _mm256_set1_pd(alpha);
    size_t j = 0;
    for (; j + 8u <= n; j += 8u) {
        __m256d y0 = _mm256_loadu_pd(y + j);
        __m256d x0 = _mm256_loadu_pd(x + j);
        __m256d y1 = _mm256_loadu_pd(y + j + 4u);
        __m256d x1 = _mm256_loadu_pd(x + j + 4u);
        _mm256_storeu_pd(y + j, _mm256_fmadd_pd(va, x0, y0));
        _mm256_storeu_pd(y + j + 4u, _mm256_fmadd_pd(va, x1, y1));
    }
    for (; j + 4u <= n; j += 4u) {
        __m256d y0 = _mm256_loadu_pd(y + j);
        __m256d x0 = _mm256_loadu_pd(x + j);
        _mm256_storeu_pd(y + j, _mm256_fmadd_pd(va, x0, y0));
    }
    for (; j < n; j++)
        y[j] += alpha * x[j];
}

MLK_AVX2_TARGET
static double mlk_wsqdist_avx2(const double* x, const double* mu,
    const double* iv, size_t n)
{
    __m256d acc0 = _mm256_setzero_pd();
    __m256d acc1 = _mm256_setzero_pd();
    size_t j = 0;
    double rem = 0.0;
    for (; j + 8u <= n; j += 8u) {
        __m256d d0 = _mm256_sub_pd(_mm256_loadu_pd(x + j), _mm256_loadu_pd(mu + j));
        __m256d d1 = _mm256_sub_pd(_mm256_loadu_pd(x + j + 4u), _mm256_loadu_pd(mu + j + 4u));
        __m256d w0 = _mm256_loadu_pd(iv + j);
        __m256d w1 = _mm256_loadu_pd(iv + j + 4u);
        acc0 = _mm256_fmadd_pd(_mm256_mul_pd(d0, d0), w0, acc0);
        acc1 = _mm256_fmadd_pd(_mm256_mul_pd(d1, d1), w1, acc1);
    }
    for (; j + 4u <= n; j += 4u) {
        __m256d d0 = _mm256_sub_pd(_mm256_loadu_pd(x + j), _mm256_loadu_pd(mu + j));
        __m256d w0 = _mm256_loadu_pd(iv + j);
        acc0 = _mm256_fmadd_pd(_mm256_mul_pd(d0, d0), w0, acc0);
    }
    for (; j < n; j++) {
        double d = x[j] - mu[j];
        rem += d * d * iv[j];
    }
    return mlk_hsum256(_mm256_add_pd(acc0, acc1)) + rem;
}

MLK_AVX2_TARGET
static void mlk_dot4_avx2(const double* a0, const double* a1,
    const double* a2, const double* a3,
    const double* b, size_t n, double out[4])
{
    __m256d s0 = _mm256_setzero_pd(), s1 = _mm256_setzero_pd();
    __m256d s2 = _mm256_setzero_pd(), s3 = _mm256_setzero_pd();
    double r0 = 0.0, r1 = 0.0, r2 = 0.0, r3 = 0.0;
    size_t j = 0;
    for (; j + 4u <= n; j += 4u) {
        __m256d bv = _mm256_loadu_pd(b + j);
        s0 = _mm256_fmadd_pd(_mm256_loadu_pd(a0 + j), bv, s0);
        s1 = _mm256_fmadd_pd(_mm256_loadu_pd(a1 + j), bv, s1);
        s2 = _mm256_fmadd_pd(_mm256_loadu_pd(a2 + j), bv, s2);
        s3 = _mm256_fmadd_pd(_mm256_loadu_pd(a3 + j), bv, s3);
    }
    for (; j < n; j++) {
        double bv = b[j];
        r0 += a0[j] * bv;
        r1 += a1[j] * bv;
        r2 += a2[j] * bv;
        r3 += a3[j] * bv;
    }
    out[0] = mlk_hsum256(s0) + r0;
    out[1] = mlk_hsum256(s1) + r1;
    out[2] = mlk_hsum256(s2) + r2;
    out[3] = mlk_hsum256(s3) + r3;
}

MLK_AVX2_TARGET
static void mlk_sqdist4_avx2(const double* x, const double* c0,
    const double* c1, const double* c2,
    const double* c3, size_t n, double out[4])
{
    __m256d s0 = _mm256_setzero_pd(), s1 = _mm256_setzero_pd();
    __m256d s2 = _mm256_setzero_pd(), s3 = _mm256_setzero_pd();
    double r0 = 0.0, r1 = 0.0, r2 = 0.0, r3 = 0.0;
    size_t j = 0;
    for (; j + 4u <= n; j += 4u) {
        __m256d xv = _mm256_loadu_pd(x + j);
        __m256d d0 = _mm256_sub_pd(xv, _mm256_loadu_pd(c0 + j));
        __m256d d1 = _mm256_sub_pd(xv, _mm256_loadu_pd(c1 + j));
        __m256d d2 = _mm256_sub_pd(xv, _mm256_loadu_pd(c2 + j));
        __m256d d3 = _mm256_sub_pd(xv, _mm256_loadu_pd(c3 + j));
        s0 = _mm256_fmadd_pd(d0, d0, s0);
        s1 = _mm256_fmadd_pd(d1, d1, s1);
        s2 = _mm256_fmadd_pd(d2, d2, s2);
        s3 = _mm256_fmadd_pd(d3, d3, s3);
    }
    for (; j < n; j++) {
        double xv = x[j], d;
        d = xv - c0[j];
        r0 += d * d;
        d = xv - c1[j];
        r1 += d * d;
        d = xv - c2[j];
        r2 += d * d;
        d = xv - c3[j];
        r3 += d * d;
    }
    out[0] = mlk_hsum256(s0) + r0;
    out[1] = mlk_hsum256(s1) + r1;
    out[2] = mlk_hsum256(s2) + r2;
    out[3] = mlk_hsum256(s3) + r3;
}

MLK_AVX2_TARGET
static void mlk_axpy4_avx2(double* restrict y,
    double a0, const double* restrict x0,
    double a1, const double* restrict x1,
    double a2, const double* restrict x2,
    double a3, const double* restrict x3, size_t n)
{
    __m256d va0 = _mm256_set1_pd(a0), va1 = _mm256_set1_pd(a1);
    __m256d va2 = _mm256_set1_pd(a2), va3 = _mm256_set1_pd(a3);
    size_t j = 0;
    for (; j + 4u <= n; j += 4u) {
        __m256d yv = _mm256_loadu_pd(y + j);
        yv = _mm256_fmadd_pd(va0, _mm256_loadu_pd(x0 + j), yv);
        yv = _mm256_fmadd_pd(va1, _mm256_loadu_pd(x1 + j), yv);
        yv = _mm256_fmadd_pd(va2, _mm256_loadu_pd(x2 + j), yv);
        yv = _mm256_fmadd_pd(va3, _mm256_loadu_pd(x3 + j), yv);
        _mm256_storeu_pd(y + j, yv);
    }
    for (; j < n; j++)
        y[j] += a0 * x0[j] + a1 * x1[j] + a2 * x2[j] + a3 * x3[j];
}

/* 4x4 microkernel: C[4x4] += sum_{k=0..kc-1} pa[k*4 + i] * pb[k*4 + j] */
MLK_AVX2_TARGET
static void mlk_ukern_4x4_avx2(size_t kc, const double* restrict pa,
    const double* restrict pb, double* restrict c, size_t ldc)
{
    __m256d c0 = _mm256_loadu_pd(c + 0u * ldc);
    __m256d c1 = _mm256_loadu_pd(c + 1u * ldc);
    __m256d c2 = _mm256_loadu_pd(c + 2u * ldc);
    __m256d c3 = _mm256_loadu_pd(c + 3u * ldc);
    size_t k;
    for (k = 0; k < kc; k++) {
        __m256d bv = _mm256_loadu_pd(pb);
        c0 = _mm256_fmadd_pd(_mm256_broadcast_sd(pa + 0), bv, c0);
        c1 = _mm256_fmadd_pd(_mm256_broadcast_sd(pa + 1), bv, c1);
        c2 = _mm256_fmadd_pd(_mm256_broadcast_sd(pa + 2), bv, c2);
        c3 = _mm256_fmadd_pd(_mm256_broadcast_sd(pa + 3), bv, c3);
        pa += 4;
        pb += 4;
    }
    _mm256_storeu_pd(c + 0u * ldc, c0);
    _mm256_storeu_pd(c + 1u * ldc, c1);
    _mm256_storeu_pd(c + 2u * ldc, c2);
    _mm256_storeu_pd(c + 3u * ldc, c3);
}

/* 4x8 microkernel: C[4x8] += sum_{k=0..kc-1} pa[k*4 + i] * pb[k*8 + j] */
MLK_AVX2_TARGET
static void mlk_ukern_4x8_avx2(size_t kc, const double* restrict pa,
    const double* restrict pb, double* restrict c, size_t ldc)
{
    __m256d c00 = _mm256_loadu_pd(c + 0u * ldc);
    __m256d c01 = _mm256_loadu_pd(c + 0u * ldc + 4u);
    __m256d c10 = _mm256_loadu_pd(c + 1u * ldc);
    __m256d c11 = _mm256_loadu_pd(c + 1u * ldc + 4u);
    __m256d c20 = _mm256_loadu_pd(c + 2u * ldc);
    __m256d c21 = _mm256_loadu_pd(c + 2u * ldc + 4u);
    __m256d c30 = _mm256_loadu_pd(c + 3u * ldc);
    __m256d c31 = _mm256_loadu_pd(c + 3u * ldc + 4u);
    size_t k;
    for (k = 0; k < kc; k++) {
        __m256d b0 = _mm256_loadu_pd(pb);
        __m256d b1 = _mm256_loadu_pd(pb + 4u);
        __m256d a;
        a = _mm256_broadcast_sd(pa + 0);
        c00 = _mm256_fmadd_pd(a, b0, c00);
        c01 = _mm256_fmadd_pd(a, b1, c01);
        a = _mm256_broadcast_sd(pa + 1);
        c10 = _mm256_fmadd_pd(a, b0, c10);
        c11 = _mm256_fmadd_pd(a, b1, c11);
        a = _mm256_broadcast_sd(pa + 2);
        c20 = _mm256_fmadd_pd(a, b0, c20);
        c21 = _mm256_fmadd_pd(a, b1, c21);
        a = _mm256_broadcast_sd(pa + 3);
        c30 = _mm256_fmadd_pd(a, b0, c30);
        c31 = _mm256_fmadd_pd(a, b1, c31);
        pa += 4;
        pb += 8;
    }
    _mm256_storeu_pd(c + 0u * ldc, c00);
    _mm256_storeu_pd(c + 0u * ldc + 4u, c01);
    _mm256_storeu_pd(c + 1u * ldc, c10);
    _mm256_storeu_pd(c + 1u * ldc + 4u, c11);
    _mm256_storeu_pd(c + 2u * ldc, c20);
    _mm256_storeu_pd(c + 2u * ldc + 4u, c21);
    _mm256_storeu_pd(c + 3u * ldc, c30);
    _mm256_storeu_pd(c + 3u * ldc + 4u, c31);
}

/* 4x4 NT microkernel: C[4x4] += A_rows[4 x K] * B_rows[4 x K]^T */
MLK_AVX2_TARGET
static void mlk_dot_4x4_avx2(const double* a0, const double* a1,
    const double* a2, const double* a3,
    const double* b0, const double* b1,
    const double* b2, const double* b3,
    size_t K, double out[16])
{
    __m256d c00 = _mm256_setzero_pd(), c01 = c00, c02 = c00, c03 = c00;
    __m256d c10 = c00, c11 = c00, c12 = c00, c13 = c00;
    __m256d c20 = c00, c21 = c00, c22 = c00, c23 = c00;
    __m256d c30 = c00, c31 = c00, c32 = c00, c33 = c00;
    size_t k = 0;
    for (; k + 4u <= K; k += 4u) {
        __m256d vb0 = _mm256_loadu_pd(b0 + k);
        __m256d vb1 = _mm256_loadu_pd(b1 + k);
        __m256d vb2 = _mm256_loadu_pd(b2 + k);
        __m256d vb3 = _mm256_loadu_pd(b3 + k);
        __m256d va;
        va = _mm256_loadu_pd(a0 + k);
        c00 = _mm256_fmadd_pd(va, vb0, c00);
        c01 = _mm256_fmadd_pd(va, vb1, c01);
        c02 = _mm256_fmadd_pd(va, vb2, c02);
        c03 = _mm256_fmadd_pd(va, vb3, c03);
        va = _mm256_loadu_pd(a1 + k);
        c10 = _mm256_fmadd_pd(va, vb0, c10);
        c11 = _mm256_fmadd_pd(va, vb1, c11);
        c12 = _mm256_fmadd_pd(va, vb2, c12);
        c13 = _mm256_fmadd_pd(va, vb3, c13);
        va = _mm256_loadu_pd(a2 + k);
        c20 = _mm256_fmadd_pd(va, vb0, c20);
        c21 = _mm256_fmadd_pd(va, vb1, c21);
        c22 = _mm256_fmadd_pd(va, vb2, c22);
        c23 = _mm256_fmadd_pd(va, vb3, c23);
        va = _mm256_loadu_pd(a3 + k);
        c30 = _mm256_fmadd_pd(va, vb0, c30);
        c31 = _mm256_fmadd_pd(va, vb1, c31);
        c32 = _mm256_fmadd_pd(va, vb2, c32);
        c33 = _mm256_fmadd_pd(va, vb3, c33);
    }
    out[0] = mlk_hsum256(c00);
    out[1] = mlk_hsum256(c01);
    out[2] = mlk_hsum256(c02);
    out[3] = mlk_hsum256(c03);
    out[4] = mlk_hsum256(c10);
    out[5] = mlk_hsum256(c11);
    out[6] = mlk_hsum256(c12);
    out[7] = mlk_hsum256(c13);
    out[8] = mlk_hsum256(c20);
    out[9] = mlk_hsum256(c21);
    out[10] = mlk_hsum256(c22);
    out[11] = mlk_hsum256(c23);
    out[12] = mlk_hsum256(c30);
    out[13] = mlk_hsum256(c31);
    out[14] = mlk_hsum256(c32);
    out[15] = mlk_hsum256(c33);
    for (; k < K; k++) {
        double vb0 = b0[k], vb1 = b1[k], vb2 = b2[k], vb3 = b3[k];
        double va;
        va = a0[k];
        out[0] += va * vb0;
        out[1] += va * vb1;
        out[2] += va * vb2;
        out[3] += va * vb3;
        va = a1[k];
        out[4] += va * vb0;
        out[5] += va * vb1;
        out[6] += va * vb2;
        out[7] += va * vb3;
        va = a2[k];
        out[8] += va * vb0;
        out[9] += va * vb1;
        out[10] += va * vb2;
        out[11] += va * vb3;
        va = a3[k];
        out[12] += va * vb0;
        out[13] += va * vb1;
        out[14] += va * vb2;
        out[15] += va * vb3;
    }
}
#endif

#ifdef MLK_HAVE_NEON
static inline double mlk_hsum128(float64x2_t v)
{
    return vgetq_lane_f64(v, 0) + vgetq_lane_f64(v, 1);
}

static double mlk_dot_neon(const double* a, const double* b, size_t n)
{
    float64x2_t acc0 = vdupq_n_f64(0.0), acc1 = vdupq_n_f64(0.0);
    size_t j = 0;
    double rem = 0.0;
    for (; j + 4u <= n; j += 4u) {
        acc0 = vfmaq_f64(acc0, vld1q_f64(a + j), vld1q_f64(b + j));
        acc1 = vfmaq_f64(acc1, vld1q_f64(a + j + 2u), vld1q_f64(b + j + 2u));
    }
    for (; j < n; j++)
        rem += a[j] * b[j];
    return mlk_hsum128(vaddq_f64(acc0, acc1)) + rem;
}

static double mlk_sqdist_neon(const double* a, const double* b, size_t n)
{
    float64x2_t acc0 = vdupq_n_f64(0.0), acc1 = vdupq_n_f64(0.0);
    size_t j = 0;
    double rem = 0.0;
    for (; j + 4u <= n; j += 4u) {
        float64x2_t d0 = vsubq_f64(vld1q_f64(a + j), vld1q_f64(b + j));
        float64x2_t d1 = vsubq_f64(vld1q_f64(a + j + 2u), vld1q_f64(b + j + 2u));
        acc0 = vfmaq_f64(acc0, d0, d0);
        acc1 = vfmaq_f64(acc1, d1, d1);
    }
    for (; j < n; j++) {
        double d = a[j] - b[j];
        rem += d * d;
    }
    return mlk_hsum128(vaddq_f64(acc0, acc1)) + rem;
}

static void mlk_axpy_neon(double* restrict y, double alpha,
    const double* restrict x, size_t n)
{
    float64x2_t va = vdupq_n_f64(alpha);
    size_t j = 0;
    for (; j + 4u <= n; j += 4u) {
        vst1q_f64(y + j, vfmaq_f64(vld1q_f64(y + j), va, vld1q_f64(x + j)));
        vst1q_f64(y + j + 2u, vfmaq_f64(vld1q_f64(y + j + 2u), va, vld1q_f64(x + j + 2u)));
    }
    for (; j < n; j++)
        y[j] += alpha * x[j];
}

static double mlk_wsqdist_neon(const double* x, const double* mu,
    const double* iv, size_t n)
{
    float64x2_t acc0 = vdupq_n_f64(0.0), acc1 = vdupq_n_f64(0.0);
    size_t j = 0;
    double rem = 0.0;
    for (; j + 4u <= n; j += 4u) {
        float64x2_t d0 = vsubq_f64(vld1q_f64(x + j), vld1q_f64(mu + j));
        float64x2_t d1 = vsubq_f64(vld1q_f64(x + j + 2u), vld1q_f64(mu + j + 2u));
        acc0 = vfmaq_f64(acc0, vmulq_f64(d0, d0), vld1q_f64(iv + j));
        acc1 = vfmaq_f64(acc1, vmulq_f64(d1, d1), vld1q_f64(iv + j + 2u));
    }
    for (; j < n; j++) {
        double d = x[j] - mu[j];
        rem += d * d * iv[j];
    }
    return mlk_hsum128(vaddq_f64(acc0, acc1)) + rem;
}

static void mlk_ukern_4x4_neon(size_t kc, const double* restrict pa,
    const double* restrict pb, double* restrict c, size_t ldc)
{
    float64x2_t c00 = vld1q_f64(c + 0u * ldc), c01 = vld1q_f64(c + 0u * ldc + 2u);
    float64x2_t c10 = vld1q_f64(c + 1u * ldc), c11 = vld1q_f64(c + 1u * ldc + 2u);
    float64x2_t c20 = vld1q_f64(c + 2u * ldc), c21 = vld1q_f64(c + 2u * ldc + 2u);
    float64x2_t c30 = vld1q_f64(c + 3u * ldc), c31 = vld1q_f64(c + 3u * ldc + 2u);
    size_t k;
    for (k = 0; k < kc; k++) {
        float64x2_t b0 = vld1q_f64(pb), b1 = vld1q_f64(pb + 2u);
        float64x2_t a01 = vld1q_f64(pa), a23 = vld1q_f64(pa + 2u);
        c00 = vfmaq_laneq_f64(c00, b0, a01, 0);
        c01 = vfmaq_laneq_f64(c01, b1, a01, 0);
        c10 = vfmaq_laneq_f64(c10, b0, a01, 1);
        c11 = vfmaq_laneq_f64(c11, b1, a01, 1);
        c20 = vfmaq_laneq_f64(c20, b0, a23, 0);
        c21 = vfmaq_laneq_f64(c21, b1, a23, 0);
        c30 = vfmaq_laneq_f64(c30, b0, a23, 1);
        c31 = vfmaq_laneq_f64(c31, b1, a23, 1);
        pa += 4;
        pb += 4;
    }
    vst1q_f64(c + 0u * ldc, c00);
    vst1q_f64(c + 0u * ldc + 2u, c01);
    vst1q_f64(c + 1u * ldc, c10);
    vst1q_f64(c + 1u * ldc + 2u, c11);
    vst1q_f64(c + 2u * ldc, c20);
    vst1q_f64(c + 2u * ldc + 2u, c21);
    vst1q_f64(c + 3u * ldc, c30);
    vst1q_f64(c + 3u * ldc + 2u, c31);
}
#endif

// Portable / dispatched public vector primitives

double mlk_dot_wide(const double* a, const double* b, size_t n)
{
#ifdef MLK_HAVE_NEON
    return mlk_dot_neon(a, b, n);
#else
#ifdef MLK_HAVE_X86
    if (mlk_has_avx2())
        return mlk_dot_avx2(a, b, n);
#endif
    {
        double s0 = 0.0, s1 = 0.0, s2 = 0.0, s3 = 0.0;
        size_t j = 0;
        for (; j + 4u <= n; j += 4u) {
            s0 += a[j] * b[j];
            s1 += a[j + 1u] * b[j + 1u];
            s2 += a[j + 2u] * b[j + 2u];
            s3 += a[j + 3u] * b[j + 3u];
        }
        for (; j < n; j++)
            s0 += a[j] * b[j];
        return (s0 + s1) + (s2 + s3);
    }
#endif
}

double mlk_sqdist_wide(const double* a, const double* b, size_t n)
{
#ifdef MLK_HAVE_NEON
    return mlk_sqdist_neon(a, b, n);
#else
#ifdef MLK_HAVE_X86
    if (mlk_has_avx2())
        return mlk_sqdist_avx2(a, b, n);
#endif
    {
        double s0 = 0.0, s1 = 0.0, s2 = 0.0, s3 = 0.0;
        size_t j = 0;
        for (; j + 4u <= n; j += 4u) {
            double d0 = a[j] - b[j], d1 = a[j + 1u] - b[j + 1u];
            double d2 = a[j + 2u] - b[j + 2u], d3 = a[j + 3u] - b[j + 3u];
            s0 += d0 * d0;
            s1 += d1 * d1;
            s2 += d2 * d2;
            s3 += d3 * d3;
        }
        for (; j < n; j++) {
            double d = a[j] - b[j];
            s0 += d * d;
        }
        return (s0 + s1) + (s2 + s3);
    }
#endif
}

void mlk_axpy_wide(double* restrict y, double alpha,
    const double* restrict x, size_t n)
{
#ifdef MLK_HAVE_NEON
    mlk_axpy_neon(y, alpha, x, n);
#else
#ifdef MLK_HAVE_X86
    if (mlk_has_avx2()) {
        mlk_axpy_avx2(y, alpha, x, n);
        return;
    }
#endif
    {
        size_t j = 0;
        for (; j + 4u <= n; j += 4u) {
            y[j] += alpha * x[j];
            y[j + 1u] += alpha * x[j + 1u];
            y[j + 2u] += alpha * x[j + 2u];
            y[j + 3u] += alpha * x[j + 3u];
        }
        for (; j < n; j++)
            y[j] += alpha * x[j];
    }
#endif
}

double mlk_wsqdist(const double* x, const double* mu, const double* iv, size_t n)
{
#ifdef MLK_HAVE_X86
    if (n >= 8u && mlk_has_avx2())
        return mlk_wsqdist_avx2(x, mu, iv, n);
#elif defined(MLK_HAVE_NEON)
    if (n >= 4u)
        return mlk_wsqdist_neon(x, mu, iv, n);
#endif
    {
        double s0 = 0.0, s1 = 0.0, s2 = 0.0, s3 = 0.0, d;
        size_t j = 0;
        for (; j + 4u <= n; j += 4u) {
            d = x[j] - mu[j];
            s0 += d * d * iv[j];
            d = x[j + 1u] - mu[j + 1u];
            s1 += d * d * iv[j + 1u];
            d = x[j + 2u] - mu[j + 2u];
            s2 += d * d * iv[j + 2u];
            d = x[j + 3u] - mu[j + 3u];
            s3 += d * d * iv[j + 3u];
        }
        for (; j < n; j++) {
            d = x[j] - mu[j];
            s0 += d * d * iv[j];
        }
        return (s0 + s1) + (s2 + s3);
    }
}

void mlk_dot4(const double* a0, const double* a1,
    const double* a2, const double* a3,
    const double* b, size_t n, double out[4])
{
#ifdef MLK_HAVE_X86
    if (n >= 4u && mlk_has_avx2()) {
        mlk_dot4_avx2(a0, a1, a2, a3, b, n, out);
        return;
    }
#endif
    {
        double s0 = 0.0, s1 = 0.0, s2 = 0.0, s3 = 0.0;
        size_t j;
        for (j = 0; j < n; j++) {
            double bv = b[j];
            s0 += a0[j] * bv;
            s1 += a1[j] * bv;
            s2 += a2[j] * bv;
            s3 += a3[j] * bv;
        }
        out[0] = s0;
        out[1] = s1;
        out[2] = s2;
        out[3] = s3;
    }
}

void mlk_sqdist4(const double* x, const double* c0,
    const double* c1, const double* c2,
    const double* c3, size_t n, double out[4])
{
#ifdef MLK_HAVE_X86
    if (n >= 4u && mlk_has_avx2()) {
        mlk_sqdist4_avx2(x, c0, c1, c2, c3, n, out);
        return;
    }
#endif
    {
        double s0 = 0.0, s1 = 0.0, s2 = 0.0, s3 = 0.0;
        size_t j;
        for (j = 0; j < n; j++) {
            double xv = x[j], d;
            d = xv - c0[j];
            s0 += d * d;
            d = xv - c1[j];
            s1 += d * d;
            d = xv - c2[j];
            s2 += d * d;
            d = xv - c3[j];
            s3 += d * d;
        }
        out[0] = s0;
        out[1] = s1;
        out[2] = s2;
        out[3] = s3;
    }
}

void mlk_axpy4(double* restrict y,
    double a0, const double* restrict x0,
    double a1, const double* restrict x1,
    double a2, const double* restrict x2,
    double a3, const double* restrict x3, size_t n)
{
#ifdef MLK_HAVE_X86
    if (n >= 4u && mlk_has_avx2()) {
        mlk_axpy4_avx2(y, a0, x0, a1, x1, a2, x2, a3, x3, n);
        return;
    }
#endif
    {
        size_t j;
        for (j = 0; j < n; j++)
            y[j] += a0 * x0[j] + a1 * x1[j] + a2 * x2[j] + a3 * x3[j];
    }
}

// Cache-blocked, SIMD-accelerated, multi-threaded GEMM:
// mlk_gemm_nt: C = beta*C + alpha * A * B^T   (A: MxK, B: NxK, C: MxN)
// mlk_gemm_nn: C = beta*C + alpha * A * B     (A: MxK, B: KxN, C: MxN)

static void mlk_dot_4x4_scalar(const double* a0, const double* a1,
    const double* a2, const double* a3,
    const double* b0, const double* b1,
    const double* b2, const double* b3,
    size_t K, double out[16])
{
    double c00 = 0, c01 = 0, c02 = 0, c03 = 0;
    double c10 = 0, c11 = 0, c12 = 0, c13 = 0;
    double c20 = 0, c21 = 0, c22 = 0, c23 = 0;
    double c30 = 0, c31 = 0, c32 = 0, c33 = 0;
    size_t k;
    for (k = 0; k < K; k++) {
        double vb0 = b0[k], vb1 = b1[k], vb2 = b2[k], vb3 = b3[k];
        double va;
        va = a0[k];
        c00 += va * vb0;
        c01 += va * vb1;
        c02 += va * vb2;
        c03 += va * vb3;
        va = a1[k];
        c10 += va * vb0;
        c11 += va * vb1;
        c12 += va * vb2;
        c13 += va * vb3;
        va = a2[k];
        c20 += va * vb0;
        c21 += va * vb1;
        c22 += va * vb2;
        c23 += va * vb3;
        va = a3[k];
        c30 += va * vb0;
        c31 += va * vb1;
        c32 += va * vb2;
        c33 += va * vb3;
    }
    out[0] = c00;
    out[1] = c01;
    out[2] = c02;
    out[3] = c03;
    out[4] = c10;
    out[5] = c11;
    out[6] = c12;
    out[7] = c13;
    out[8] = c20;
    out[9] = c21;
    out[10] = c22;
    out[11] = c23;
    out[12] = c30;
    out[13] = c31;
    out[14] = c32;
    out[15] = c33;
}

typedef struct {
    const double* A;
    const double* B;
    double* C;
    size_t lda, ldb, ldc;
    size_t M, N, K;
    double alpha, beta;
    int use_avx2;
} mlk_gemm_ctx_t;

static void mlk_gemm_nt_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    const mlk_gemm_ctx_t* g = (const mlk_gemm_ctx_t*)arg;
    size_t r0 = (g->M * (size_t)worker) / (size_t)nworkers;
    size_t r1 = (g->M * (size_t)(worker + 1u)) / (size_t)nworkers;
    size_t i, j, N = g->N, K = g->K;
    double alpha = g->alpha, beta = g->beta;
    (void)bar;

    for (i = r0; i + 4u <= r1; i += 4u) {
        const double* a0 = g->A + (i + 0u) * g->lda;
        const double* a1 = g->A + (i + 1u) * g->lda;
        const double* a2 = g->A + (i + 2u) * g->lda;
        const double* a3 = g->A + (i + 3u) * g->lda;
        double* c0 = g->C + (i + 0u) * g->ldc;
        double* c1 = g->C + (i + 1u) * g->ldc;
        double* c2 = g->C + (i + 2u) * g->ldc;
        double* c3 = g->C + (i + 3u) * g->ldc;
        j = 0;
        for (; j + 4u <= N; j += 4u) {
            const double* b0 = g->B + (j + 0u) * g->ldb;
            const double* b1 = g->B + (j + 1u) * g->ldb;
            const double* b2 = g->B + (j + 2u) * g->ldb;
            const double* b3 = g->B + (j + 3u) * g->ldb;
            double t[16];
            size_t u;
#ifdef MLK_HAVE_X86
            if (g->use_avx2)
                mlk_dot_4x4_avx2(a0, a1, a2, a3, b0, b1, b2, b3, K, t);
            else
#endif
                mlk_dot_4x4_scalar(a0, a1, a2, a3, b0, b1, b2, b3, K, t);
            if (beta == 0.0) {
                for (u = 0; u < 4u; u++) {
                    c0[j + u] = alpha * t[u];
                    c1[j + u] = alpha * t[4u + u];
                    c2[j + u] = alpha * t[8u + u];
                    c3[j + u] = alpha * t[12u + u];
                }
            } else {
                for (u = 0; u < 4u; u++) {
                    c0[j + u] = beta * c0[j + u] + alpha * t[u];
                    c1[j + u] = beta * c1[j + u] + alpha * t[4u + u];
                    c2[j + u] = beta * c2[j + u] + alpha * t[8u + u];
                    c3[j + u] = beta * c3[j + u] + alpha * t[12u + u];
                }
            }
        }
        for (; j < N; j++) {
            double t[4];
            mlk_dot4(a0, a1, a2, a3, g->B + j * g->ldb, K, t);
            if (beta == 0.0) {
                c0[j] = alpha * t[0];
                c1[j] = alpha * t[1];
                c2[j] = alpha * t[2];
                c3[j] = alpha * t[3];
            } else {
                c0[j] = beta * c0[j] + alpha * t[0];
                c1[j] = beta * c1[j] + alpha * t[1];
                c2[j] = beta * c2[j] + alpha * t[2];
                c3[j] = beta * c3[j] + alpha * t[3];
            }
        }
    }
    for (; i < r1; i++) {
        const double* ai = g->A + i * g->lda;
        double* ci = g->C + i * g->ldc;
        j = 0;
        for (; j + 4u <= N; j += 4u) {
            double t[4];
            mlk_dot4(g->B + (j + 0u) * g->ldb, g->B + (j + 1u) * g->ldb,
                g->B + (j + 2u) * g->ldb, g->B + (j + 3u) * g->ldb,
                ai, K, t);
            if (beta == 0.0) {
                ci[j + 0u] = alpha * t[0];
                ci[j + 1u] = alpha * t[1];
                ci[j + 2u] = alpha * t[2];
                ci[j + 3u] = alpha * t[3];
            } else {
                ci[j + 0u] = beta * ci[j + 0u] + alpha * t[0];
                ci[j + 1u] = beta * ci[j + 1u] + alpha * t[1];
                ci[j + 2u] = beta * ci[j + 2u] + alpha * t[2];
                ci[j + 3u] = beta * ci[j + 3u] + alpha * t[3];
            }
        }
        for (; j < N; j++) {
            double d = dyn_ml_dot(ai, g->B + j * g->ldb, K);
            ci[j] = (beta == 0.0) ? alpha * d : beta * ci[j] + alpha * d;
        }
    }
}

void mlk_gemm_nt(const double* A, size_t lda, const double* B, size_t ldb,
    double* C, size_t ldc, size_t M, size_t N, size_t K,
    double alpha, double beta)
{
    mlk_gemm_ctx_t g;
    size_t work;
    unsigned nw;
    if (M == 0 || N == 0)
        return;
    g.A = A;
    g.B = B;
    g.C = C;
    g.lda = lda;
    g.ldb = ldb;
    g.ldc = ldc;
    g.M = M;
    g.N = N;
    g.K = K;
    g.alpha = alpha;
    g.beta = beta;
#ifdef MLK_HAVE_X86
    g.use_avx2 = (K >= 4u && mlk_has_avx2()) ? 1 : 0;
#else
    g.use_avx2 = 0;
#endif
    work = M * N * (K ? K : 1u);
    nw = (M >= 16u && work >= 131072u) ? mlk_par_plan(work, 65536u, (unsigned)(M < 64u ? M : 64u)) : 1u;
    mlk_par_run(nw, mlk_gemm_nt_worker, &g);
}

static void mlk_gemm_nn_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    const mlk_gemm_ctx_t* g = (const mlk_gemm_ctx_t*)arg;
    size_t r0 = (g->M * (size_t)worker) / (size_t)nworkers;
    size_t r1 = (g->M * (size_t)(worker + 1u)) / (size_t)nworkers;
    size_t i, k, j, N = g->N, K = g->K;
    double alpha = g->alpha, beta = g->beta;
    (void)bar;

    for (i = r0; i < r1; i++) {
        const double* ai = g->A + i * g->lda;
        double* ci = g->C + i * g->ldc;
        if (beta == 0.0)
            memset(ci, 0, N * sizeof(double));
        else if (beta != 1.0)
            for (j = 0; j < N; j++)
                ci[j] *= beta;
        k = 0;
        for (; k + 4u <= K; k += 4u) {
            mlk_axpy4(ci,
                alpha * ai[k + 0u], g->B + (k + 0u) * g->ldb,
                alpha * ai[k + 1u], g->B + (k + 1u) * g->ldb,
                alpha * ai[k + 2u], g->B + (k + 2u) * g->ldb,
                alpha * ai[k + 3u], g->B + (k + 3u) * g->ldb, N);
        }
        for (; k < K; k++) {
            double v = alpha * ai[k];
            if (v != 0.0)
                dyn_ml_axpy(ci, v, g->B + k * g->ldb, N);
        }
    }
}

void mlk_gemm_nn(const double* A, size_t lda, const double* B, size_t ldb,
    double* C, size_t ldc, size_t M, size_t N, size_t K,
    double alpha, double beta)
{
    mlk_gemm_ctx_t g;
    size_t work;
    unsigned nw;
    if (M == 0 || N == 0)
        return;
    g.A = A;
    g.B = B;
    g.C = C;
    g.lda = lda;
    g.ldb = ldb;
    g.ldc = ldc;
    g.M = M;
    g.N = N;
    g.K = K;
    g.alpha = alpha;
    g.beta = beta;
    g.use_avx2 = 0;
    work = M * N * (K ? K : 1u);
    nw = (M >= 16u && work >= 131072u) ? mlk_par_plan(work, 65536u, (unsigned)(M < 64u ? M : 64u)) : 1u;
    mlk_par_run(nw, mlk_gemm_nn_worker, &g);
}

// Blocked, SIMD-accelerated, multi-threaded SYRK upper:
// C_upper += X^T * diag(w) * X   (plus optional col_sum, xty, ysum, wsum)
// Uses packed 4-col and 8-col micro-panels over 64-row blocks.

#define MLK_SYRK_RB 64u

#ifndef MLK_HAVE_NEON
static void mlk_ukern_4x4_scalar(size_t kc, const double* restrict pa,
    const double* restrict pb, double* restrict c, size_t ldc)
{
    double c00 = c[0u * ldc + 0u], c01 = c[0u * ldc + 1u], c02 = c[0u * ldc + 2u], c03 = c[0u * ldc + 3u];
    double c10 = c[1u * ldc + 0u], c11 = c[1u * ldc + 1u], c12 = c[1u * ldc + 2u], c13 = c[1u * ldc + 3u];
    double c20 = c[2u * ldc + 0u], c21 = c[2u * ldc + 1u], c22 = c[2u * ldc + 2u], c23 = c[2u * ldc + 3u];
    double c30 = c[3u * ldc + 0u], c31 = c[3u * ldc + 1u], c32 = c[3u * ldc + 2u], c33 = c[3u * ldc + 3u];
    size_t k;
    for (k = 0; k < kc; k++) {
        double b0 = pb[0], b1 = pb[1], b2 = pb[2], b3 = pb[3];
        double a;
        a = pa[0];
        c00 += a * b0;
        c01 += a * b1;
        c02 += a * b2;
        c03 += a * b3;
        a = pa[1];
        c10 += a * b0;
        c11 += a * b1;
        c12 += a * b2;
        c13 += a * b3;
        a = pa[2];
        c20 += a * b0;
        c21 += a * b1;
        c22 += a * b2;
        c23 += a * b3;
        a = pa[3];
        c30 += a * b0;
        c31 += a * b1;
        c32 += a * b2;
        c33 += a * b3;
        pa += 4;
        pb += 4;
    }
    c[0u * ldc + 0u] = c00;
    c[0u * ldc + 1u] = c01;
    c[0u * ldc + 2u] = c02;
    c[0u * ldc + 3u] = c03;
    c[1u * ldc + 0u] = c10;
    c[1u * ldc + 1u] = c11;
    c[1u * ldc + 2u] = c12;
    c[1u * ldc + 3u] = c13;
    c[2u * ldc + 0u] = c20;
    c[2u * ldc + 1u] = c21;
    c[2u * ldc + 2u] = c22;
    c[2u * ldc + 3u] = c23;
    c[3u * ldc + 0u] = c30;
    c[3u * ldc + 1u] = c31;
    c[3u * ldc + 2u] = c32;
    c[3u * ldc + 3u] = c33;
}
#endif

static void mlk_syrk_block_accum(const double* Xt_w, const double* Xt,
    size_t nr, size_t cols, double* C, size_t ldc, int use_avx2,
    unsigned worker, unsigned nworkers)
{
    size_t a, b, r;
    size_t a_step = (size_t)nworkers * 4u;
    double pa[MLK_SYRK_RB * 4u];
    double pb8[MLK_SYRK_RB * 8u];
    double tile[16];
    (void)use_avx2;

    for (a = (size_t)worker * 4u; a + 4u <= cols; a += a_step) {
        const double* xa0 = Xt_w + (a + 0u) * nr;
        const double* xa1 = Xt_w + (a + 1u) * nr;
        const double* xa2 = Xt_w + (a + 2u) * nr;
        const double* xa3 = Xt_w + (a + 3u) * nr;
        for (r = 0; r < nr; r++) {
            pa[r * 4u + 0u] = xa0[r];
            pa[r * 4u + 1u] = xa1[r];
            pa[r * 4u + 2u] = xa2[r];
            pa[r * 4u + 3u] = xa3[r];
        }
        /* Diagonal 4x4 block (only upper triangle needed, compute full 4x4 into temp) */
        {
            const double* xb0 = Xt + (a + 0u) * nr;
            const double* xb1 = Xt + (a + 1u) * nr;
            const double* xb2 = Xt + (a + 2u) * nr;
            const double* xb3 = Xt + (a + 3u) * nr;
            size_t u, v;
            for (r = 0; r < nr; r++) {
                pb8[r * 4u + 0u] = xb0[r];
                pb8[r * 4u + 1u] = xb1[r];
                pb8[r * 4u + 2u] = xb2[r];
                pb8[r * 4u + 3u] = xb3[r];
            }
            memset(tile, 0, sizeof(tile));
#ifdef MLK_HAVE_X86
            if (use_avx2)
                mlk_ukern_4x4_avx2(nr, pa, pb8, tile, 4u);
            else
                mlk_ukern_4x4_scalar(nr, pa, pb8, tile, 4u);
#elif defined(MLK_HAVE_NEON)
            mlk_ukern_4x4_neon(nr, pa, pb8, tile, 4u);
#else
            mlk_ukern_4x4_scalar(nr, pa, pb8, tile, 4u);
#endif
            for (u = 0; u < 4u; u++)
                for (v = u; v < 4u; v++)
                    C[(a + u) * ldc + (a + v)] += tile[u * 4u + v];
        }
        b = a + 4u;
#ifdef MLK_HAVE_X86
        if (use_avx2) {
            for (; b + 8u <= cols; b += 8u) {
                const double* xb0 = Xt + (b + 0u) * nr;
                const double* xb1 = Xt + (b + 1u) * nr;
                const double* xb2 = Xt + (b + 2u) * nr;
                const double* xb3 = Xt + (b + 3u) * nr;
                const double* xb4 = Xt + (b + 4u) * nr;
                const double* xb5 = Xt + (b + 5u) * nr;
                const double* xb6 = Xt + (b + 6u) * nr;
                const double* xb7 = Xt + (b + 7u) * nr;
                for (r = 0; r < nr; r++) {
                    pb8[r * 8u + 0u] = xb0[r];
                    pb8[r * 8u + 1u] = xb1[r];
                    pb8[r * 8u + 2u] = xb2[r];
                    pb8[r * 8u + 3u] = xb3[r];
                    pb8[r * 8u + 4u] = xb4[r];
                    pb8[r * 8u + 5u] = xb5[r];
                    pb8[r * 8u + 6u] = xb6[r];
                    pb8[r * 8u + 7u] = xb7[r];
                }
                mlk_ukern_4x8_avx2(nr, pa, pb8, C + a * ldc + b, ldc);
            }
        }
#endif
        for (; b + 4u <= cols; b += 4u) {
            const double* xb0 = Xt + (b + 0u) * nr;
            const double* xb1 = Xt + (b + 1u) * nr;
            const double* xb2 = Xt + (b + 2u) * nr;
            const double* xb3 = Xt + (b + 3u) * nr;
            for (r = 0; r < nr; r++) {
                pb8[r * 4u + 0u] = xb0[r];
                pb8[r * 4u + 1u] = xb1[r];
                pb8[r * 4u + 2u] = xb2[r];
                pb8[r * 4u + 3u] = xb3[r];
            }
#ifdef MLK_HAVE_X86
            if (use_avx2)
                mlk_ukern_4x4_avx2(nr, pa, pb8, C + a * ldc + b, ldc);
            else
                mlk_ukern_4x4_scalar(nr, pa, pb8, C + a * ldc + b, ldc);
#elif defined(MLK_HAVE_NEON)
            mlk_ukern_4x4_neon(nr, pa, pb8, C + a * ldc + b, ldc);
#else
            mlk_ukern_4x4_scalar(nr, pa, pb8, C + a * ldc + b, ldc);
#endif
        }
        for (; b < cols; b++) {
            double t[4];
            mlk_dot4(xa0, xa1, xa2, xa3, Xt + b * nr, nr, t);
            C[(a + 0u) * ldc + b] += t[0];
            C[(a + 1u) * ldc + b] += t[1];
            C[(a + 2u) * ldc + b] += t[2];
            C[(a + 3u) * ldc + b] += t[3];
        }
    }
    if (worker == 0u) {
        for (a = cols & ~(size_t)3u; a < cols; a++) {
            const double* xa = Xt_w + a * nr;
            for (b = a; b < cols; b++)
                C[a * ldc + b] += dyn_ml_dot(xa, Xt + b * nr, nr);
        }
    }
}

typedef struct {
    const double* X;
    size_t ldx;
    const double* w;
    const double* mean;
    const double* y;
    size_t rows, cols, ldc;
    int need_col_sum, need_xty, use_avx2;
    double** C_part;
    double** col_sum_part;
    double** xty_part;
    double* ysum_part;
    double* wsum_part;
} mlk_syrk_ctx_t;

static void mlk_syrk_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    const mlk_syrk_ctx_t* s = (const mlk_syrk_ctx_t*)arg;
    size_t r0 = (s->rows * (size_t)worker) / (size_t)nworkers;
    size_t r1 = (s->rows * (size_t)(worker + 1u)) / (size_t)nworkers;
    size_t cols = s->cols, ldx = s->ldx, ldc = s->ldc;
    double* C = s->C_part[worker];
    double* csum = s->col_sum_part ? s->col_sum_part[worker] : NULL;
    double* xty = s->xty_part ? s->xty_part[worker] : NULL;
    double ysum = 0.0, wsum = 0.0;
    double* buf;
    double* Xt;
    double* Xt_w;
    size_t r, i, j;
    (void)bar;

    /* For tiny column counts (cols < 8) avoid transpose overhead */
    if (cols < 8u && !s->mean) {
        if (!s->w) {
            for (i = r0; i < r1; i++) {
                const double* xi = s->X + i * ldx;
                double yi = s->y ? s->y[i] : 0.0;
                for (j = 0; j < cols; j++) {
                    double va = xi[j];
                    size_t b;
                    if (csum)
                        csum[j] += va;
                    if (xty)
                        xty[j] += va * yi;
                    for (b = j; b < cols; b++)
                        C[j * ldc + b] += va * xi[b];
                }
                if (s->y)
                    ysum += yi;
                wsum += 1.0;
            }
        } else {
            for (i = r0; i < r1; i++) {
                const double* xi = s->X + i * ldx;
                double wi = s->w[i];
                double yi = s->y ? s->y[i] : 0.0;
                for (j = 0; j < cols; j++) {
                    double va = wi * xi[j];
                    size_t b;
                    if (csum)
                        csum[j] += va;
                    if (xty)
                        xty[j] += va * yi;
                    for (b = j; b < cols; b++)
                        C[j * ldc + b] += va * xi[b];
                }
                if (s->y)
                    ysum += wi * yi;
                wsum += wi;
            }
        }
        if (s->ysum_part)
            s->ysum_part[worker] = ysum;
        if (s->wsum_part)
            s->wsum_part[worker] = wsum;
        return;
    }

    buf = (double*)malloc((s->w ? 2u : 1u) * MLK_SYRK_RB * cols * sizeof(double));
    if (!buf) {
        /* Fallback scalar without extra allocation */
        for (i = r0; i < r1; i++) {
            const double* xi = s->X + i * ldx;
            double wi = s->w ? s->w[i] : 1.0;
            double yi = s->y ? s->y[i] : 0.0;
            for (j = 0; j < cols; j++) {
                double xj = s->mean ? (xi[j] - s->mean[j]) : xi[j];
                double va = wi * xj;
                size_t b;
                if (csum)
                    csum[j] += va;
                if (xty)
                    xty[j] += va * yi;
                for (b = j; b < cols; b++) {
                    double xb = s->mean ? (xi[b] - s->mean[b]) : xi[b];
                    C[j * ldc + b] += va * xb;
                }
            }
            if (s->y)
                ysum += wi * yi;
            wsum += wi;
        }
        if (s->ysum_part)
            s->ysum_part[worker] = ysum;
        if (s->wsum_part)
            s->wsum_part[worker] = wsum;
        return;
    }
    Xt = buf;
    Xt_w = s->w ? buf + MLK_SYRK_RB * cols : buf;

    for (r = r0; r < r1; r += MLK_SYRK_RB) {
        size_t nr = (r1 - r < MLK_SYRK_RB) ? (r1 - r) : MLK_SYRK_RB;
        double wy_blk[MLK_SYRK_RB];
        if (s->mean) {
            for (i = 0; i < nr; i++) {
                const double* xi = s->X + (r + i) * ldx;
                for (j = 0; j < cols; j++)
                    Xt[j * nr + i] = xi[j] - s->mean[j];
            }
            wsum += (double)nr;
        } else if (!s->w) {
            for (i = 0; i < nr; i++) {
                const double* xi = s->X + (r + i) * ldx;
                for (j = 0; j < cols; j++)
                    Xt[j * nr + i] = xi[j];
            }
            if (s->y) {
                for (i = 0; i < nr; i++) {
                    wy_blk[i] = s->y[r + i];
                    ysum += wy_blk[i];
                }
            }
            if (csum) {
                for (j = 0; j < cols; j++) {
                    const double* col = Xt + j * nr;
                    double cs = 0.0;
                    for (i = 0; i < nr; i++)
                        cs += col[i];
                    csum[j] += cs;
                }
            }
            if (xty) {
                for (j = 0; j < cols; j++)
                    xty[j] += dyn_ml_dot(Xt + j * nr, wy_blk, nr);
            }
            wsum += (double)nr;
        } else {
            for (i = 0; i < nr; i++) {
                const double* xi = s->X + (r + i) * ldx;
                double wi = s->w[r + i];
                wsum += wi;
                if (s->y) {
                    wy_blk[i] = wi * s->y[r + i];
                    ysum += wy_blk[i];
                }
                for (j = 0; j < cols; j++) {
                    double xv = xi[j];
                    Xt[j * nr + i] = xv;
                    Xt_w[j * nr + i] = wi * xv;
                }
            }
            if (csum) {
                for (j = 0; j < cols; j++) {
                    const double* col = Xt_w + j * nr;
                    double cs = 0.0;
                    for (i = 0; i < nr; i++)
                        cs += col[i];
                    csum[j] += cs;
                }
            }
            if (xty) {
                for (j = 0; j < cols; j++)
                    xty[j] += dyn_ml_dot(Xt + j * nr, wy_blk, nr);
            }
        }
        mlk_syrk_block_accum(Xt_w, Xt, nr, cols, C, ldc, s->use_avx2, 0u, 1u);
    }

    free(buf);
    if (s->ysum_part)
        s->ysum_part[worker] = ysum;
    if (s->wsum_part)
        s->wsum_part[worker] = wsum;
}

typedef struct {
    const double* X;
    size_t ldx;
    const double* w;
    const double* mean;
    const double* y;
    size_t rows, cols, ldc;
    double* C;
    double* col_sum;
    double* xty;
    double* Xt;
    double* Xt_w;
    double* wy_blk;
    double ysum;
    double wsum;
    int use_avx2;
} mlk_syrk_wide_ctx_t;

static void mlk_syrk_wide_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    mlk_syrk_wide_ctx_t* s = (mlk_syrk_wide_ctx_t*)arg;
    size_t cols = s->cols, ldx = s->ldx, ldc = s->ldc;
    size_t r;

    for (r = 0; r < s->rows; r += MLK_SYRK_RB) {
        size_t nr = (s->rows - r < MLK_SYRK_RB) ? (s->rows - r) : MLK_SYRK_RB;
        size_t j0 = (cols * (size_t)worker) / (size_t)nworkers;
        size_t j1 = (cols * (size_t)(worker + 1u)) / (size_t)nworkers;
        size_t i, j;

        if (worker == 0u) {
            if (!s->w) {
                s->wsum += (double)nr;
                if (s->y) {
                    double ys = 0.0;
                    for (i = 0; i < nr; i++) {
                        s->wy_blk[i] = s->y[r + i];
                        ys += s->wy_blk[i];
                    }
                    s->ysum += ys;
                }
            } else {
                double ws = 0.0, ys = 0.0;
                for (i = 0; i < nr; i++) {
                    double wi = s->w[r + i];
                    ws += wi;
                    if (s->y) {
                        double wyi = wi * s->y[r + i];
                        s->wy_blk[i] = wyi;
                        ys += wyi;
                    }
                }
                s->wsum += ws;
                s->ysum += ys;
            }
        }
        mlk_par_barrier(bar);

        /* Pack columns j0..j1 in parallel */
        if (!s->w) {
            for (j = j0; j < j1; j++) {
                double* dst = s->Xt + j * nr;
                double cs = 0.0;
                if (s->mean) {
                    double mj = s->mean[j];
                    for (i = 0; i < nr; i++) {
                        double v = s->X[(r + i) * ldx + j] - mj;
                        dst[i] = v;
                        cs += v;
                    }
                } else {
                    for (i = 0; i < nr; i++) {
                        double v = s->X[(r + i) * ldx + j];
                        dst[i] = v;
                        cs += v;
                    }
                }
                if (s->col_sum)
                    s->col_sum[j] += cs;
                if (s->xty && s->y)
                    s->xty[j] += dyn_ml_dot(dst, s->wy_blk, nr);
            }
        } else {
            for (j = j0; j < j1; j++) {
                double* dst = s->Xt + j * nr;
                double* dstw = s->Xt_w + j * nr;
                double cs = 0.0;
                for (i = 0; i < nr; i++) {
                    double v = s->X[(r + i) * ldx + j];
                    double wv = s->w[r + i] * v;
                    dst[i] = v;
                    dstw[i] = wv;
                    cs += wv;
                }
                if (s->col_sum)
                    s->col_sum[j] += cs;
                if (s->xty && s->y)
                    s->xty[j] += dyn_ml_dot(dst, s->wy_blk, nr);
            }
        }
        mlk_par_barrier(bar);

        /* Accumulate disjoint striped 4-row slices directly into C (0 extra RAM!) */
        mlk_syrk_block_accum(s->Xt_w, s->Xt, nr, cols, s->C, ldc,
            s->use_avx2, worker, nworkers);
        mlk_par_barrier(bar);
    }
}

int mlk_syrk_upper(const double* X, size_t ldx, const double* w,
    const double* mean, const double* y,
    size_t rows, size_t cols, double* C, size_t ldc,
    double* col_sum, double* xty, double* ysum_out, double* wsum_out)
{
    mlk_syrk_ctx_t s;
    unsigned nw, nw_alloc, k;
    size_t c_elems;
    double work_d;
    double *C_part[64], *cs_part[64], *xty_part[64];
    double ysum_p[64], wsum_p[64];
    size_t a, b;

    if (rows == 0 || cols == 0)
        return 0;

    if (cols > SIZE_MAX / ldc)
        return -1;
    c_elems = cols * ldc;
    work_d = (double)rows * (double)cols * (double)cols;
    nw = (work_d >= 524288.0)
        ? mlk_par_plan(work_d > (double)(SIZE_MAX / 2u) ? (SIZE_MAX / 2u) : (size_t)work_d,
              262144u, 16u)
        : 1u;

    /* Wide matrices: parallelize over disjoint output rows of C with ZERO C_part copies */
    if (nw > 1u && cols >= 64u && c_elems * sizeof(double) > ((size_t)1u << 20)) {
        double* buf = (double*)malloc(((w ? 2u : 1u) * MLK_SYRK_RB * cols + MLK_SYRK_RB) * sizeof(double));
        if (buf) {
            mlk_syrk_wide_ctx_t ws;
            memset(&ws, 0, sizeof(ws));
            ws.X = X;
            ws.ldx = ldx;
            ws.w = w;
            ws.mean = mean;
            ws.y = y;
            ws.rows = rows;
            ws.cols = cols;
            ws.ldc = ldc;
            ws.C = C;
            ws.col_sum = col_sum;
            ws.xty = xty;
            ws.Xt = buf;
            ws.Xt_w = w ? (buf + MLK_SYRK_RB * cols) : buf;
            ws.wy_blk = buf + (w ? 2u : 1u) * MLK_SYRK_RB * cols;
#ifdef MLK_HAVE_X86
            ws.use_avx2 = mlk_has_avx2() ? 1 : 0;
#else
            ws.use_avx2 = 0;
#endif
            mlk_par_run(nw, mlk_syrk_wide_worker, &ws);
            free(buf);
            if (ysum_out)
                *ysum_out += ws.ysum;
            if (wsum_out)
                *wsum_out += ws.wsum;
            return 0;
        }
    }

    if (rows < 256u)
        nw = 1u;
    /* Cap memory for per-worker C copies to <= 8 MB total */
    while (nw > 1u && (size_t)(nw - 1u) * c_elems * sizeof(double) > ((size_t)8u << 20))
        nw--;

    memset(&s, 0, sizeof(s));
    s.X = X;
    s.ldx = ldx;
    s.w = w;
    s.mean = mean;
    s.y = y;
    s.rows = rows;
    s.cols = cols;
    s.ldc = ldc;
    s.need_col_sum = col_sum != NULL;
    s.need_xty = (xty != NULL && y != NULL);
#ifdef MLK_HAVE_X86
    s.use_avx2 = mlk_has_avx2() ? 1 : 0;
#else
    s.use_avx2 = 0;
#endif

    C_part[0] = C;
    cs_part[0] = col_sum;
    xty_part[0] = xty;
    ysum_p[0] = 0.0;
    wsum_p[0] = 0.0;

    nw_alloc = nw;
    for (k = 1u; k < nw_alloc; k++) {
        C_part[k] = (double*)calloc(c_elems, sizeof(double));
        cs_part[k] = col_sum ? (double*)calloc(cols, sizeof(double)) : NULL;
        xty_part[k] = s.need_xty ? (double*)calloc(cols, sizeof(double)) : NULL;
        ysum_p[k] = 0.0;
        wsum_p[k] = 0.0;
        if (!C_part[k] || (col_sum && !cs_part[k]) || (s.need_xty && !xty_part[k])) {
            unsigned j;
            for (j = 1u; j <= k; j++) {
                free(C_part[j]);
                free(cs_part[j]);
                free(xty_part[j]);
            }
            nw = 1u;
            nw_alloc = 1u;
            break;
        }
    }

    s.C_part = C_part;
    s.col_sum_part = col_sum ? cs_part : NULL;
    s.xty_part = s.need_xty ? xty_part : NULL;
    s.ysum_part = ysum_out ? ysum_p : NULL;
    s.wsum_part = wsum_out ? wsum_p : NULL;

    nw = mlk_par_run(nw, mlk_syrk_worker, &s);

    if (nw > nw_alloc)
        nw = nw_alloc;
    for (k = 1u; k < nw; k++) {
        const double* Cp = C_part[k];
        if (Cp) {
            for (a = 0; a < cols; a++)
                for (b = a; b < cols; b++)
                    C[a * ldc + b] += Cp[a * ldc + b];
        }
        if (col_sum && cs_part[k])
            for (a = 0; a < cols; a++)
                col_sum[a] += cs_part[k][a];
        if (s.need_xty && xty && xty_part[k])
            for (a = 0; a < cols; a++)
                xty[a] += xty_part[k][a];
        ysum_p[0] += ysum_p[k];
        wsum_p[0] += wsum_p[k];
    }
    for (k = 1u; k < nw_alloc; k++) {
        free(C_part[k]);
        free(cs_part[k]);
        free(xty_part[k]);
    }
    if (ysum_out)
        *ysum_out += ysum_p[0];
    if (wsum_out)
        *wsum_out += wsum_p[0];
    return 0;
}

// SIMD row kernels for eigensolvers: Givens rotation & symmetric rank-2 row

#ifdef MLK_HAVE_X86
MLK_AVX2_TARGET
static void mlk_givens_rows_avx2(double* restrict r0, double* restrict r1,
    double c, double s, size_t n)
{
    __m256d vc = _mm256_set1_pd(c);
    __m256d vs = _mm256_set1_pd(s);
    size_t k = 0;
    for (; k + 4u <= n; k += 4u) {
        __m256d v0 = _mm256_loadu_pd(r0 + k);
        __m256d v1 = _mm256_loadu_pd(r1 + k);
        __m256d n0 = _mm256_fnmadd_pd(vs, v1, _mm256_mul_pd(vc, v0));
        __m256d n1 = _mm256_fmadd_pd(vs, v0, _mm256_mul_pd(vc, v1));
        _mm256_storeu_pd(r0 + k, n0);
        _mm256_storeu_pd(r1 + k, n1);
    }
    for (; k < n; k++) {
        double v0 = r0[k], v1 = r1[k];
        r0[k] = c * v0 - s * v1;
        r1[k] = s * v0 + c * v1;
    }
}

MLK_AVX2_TARGET
static void mlk_rank2_row_avx2(double* restrict row,
    double a, const double* restrict x,
    double b, const double* restrict y, size_t n)
{
    __m256d va = _mm256_set1_pd(a);
    __m256d vb = _mm256_set1_pd(b);
    size_t k = 0;
    for (; k + 8u <= n; k += 8u) {
        __m256d r0 = _mm256_loadu_pd(row + k);
        __m256d r1 = _mm256_loadu_pd(row + k + 4u);
        r0 = _mm256_fnmadd_pd(va, _mm256_loadu_pd(x + k), r0);
        r1 = _mm256_fnmadd_pd(va, _mm256_loadu_pd(x + k + 4u), r1);
        r0 = _mm256_fnmadd_pd(vb, _mm256_loadu_pd(y + k), r0);
        r1 = _mm256_fnmadd_pd(vb, _mm256_loadu_pd(y + k + 4u), r1);
        _mm256_storeu_pd(row + k, r0);
        _mm256_storeu_pd(row + k + 4u, r1);
    }
    for (; k + 4u <= n; k += 4u) {
        __m256d r0 = _mm256_loadu_pd(row + k);
        r0 = _mm256_fnmadd_pd(va, _mm256_loadu_pd(x + k), r0);
        r0 = _mm256_fnmadd_pd(vb, _mm256_loadu_pd(y + k), r0);
        _mm256_storeu_pd(row + k, r0);
    }
    for (; k < n; k++)
        row[k] -= a * x[k] + b * y[k];
}
#endif

void mlk_givens_rows(double* restrict r0, double* restrict r1,
    double c, double s, size_t n)
{
#ifdef MLK_HAVE_X86
    if (n >= 8u && mlk_has_avx2()) {
        mlk_givens_rows_avx2(r0, r1, c, s, n);
        return;
    }
#elif defined(MLK_HAVE_NEON)
    if (n >= 4u) {
        float64x2_t vc = vdupq_n_f64(c);
        float64x2_t vs = vdupq_n_f64(s);
        size_t k = 0;
        for (; k + 2u <= n; k += 2u) {
            float64x2_t v0 = vld1q_f64(r0 + k);
            float64x2_t v1 = vld1q_f64(r1 + k);
            float64x2_t n0 = vmlsq_f64(vmulq_f64(vc, v0), vs, v1);
            float64x2_t n1 = vmlaq_f64(vmulq_f64(vc, v1), vs, v0);
            vst1q_f64(r0 + k, n0);
            vst1q_f64(r1 + k, n1);
        }
        for (; k < n; k++) {
            double v0 = r0[k], v1 = r1[k];
            r0[k] = c * v0 - s * v1;
            r1[k] = s * v0 + c * v1;
        }
        return;
    }
#endif
    {
        size_t k;
        for (k = 0; k < n; k++) {
            double v0 = r0[k], v1 = r1[k];
            r0[k] = c * v0 - s * v1;
            r1[k] = s * v0 + c * v1;
        }
    }
}

void mlk_rank2_row(double* restrict row, double a, const double* restrict x,
    double b, const double* restrict y, size_t n)
{
#ifdef MLK_HAVE_X86
    if (n >= 8u && mlk_has_avx2()) {
        mlk_rank2_row_avx2(row, a, x, b, y, n);
        return;
    }
#elif defined(MLK_HAVE_NEON)
    if (n >= 4u) {
        float64x2_t va = vdupq_n_f64(a);
        float64x2_t vb = vdupq_n_f64(b);
        size_t k = 0;
        for (; k + 2u <= n; k += 2u) {
            float64x2_t r0 = vld1q_f64(row + k);
            r0 = vmlsq_f64(r0, va, vld1q_f64(x + k));
            r0 = vmlsq_f64(r0, vb, vld1q_f64(y + k));
            vst1q_f64(row + k, r0);
        }
        for (; k < n; k++)
            row[k] -= a * x[k] + b * y[k];
        return;
    }
#endif
    {
        size_t k;
        for (k = 0; k < n; k++)
            row[k] -= a * x[k] + b * y[k];
    }
}

