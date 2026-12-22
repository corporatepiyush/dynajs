#include "../dyn-lak.h"
#include "../dyn-par.h"

#include <stdlib.h>
#include <string.h>

#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#define LAK_NEON 1
#elif defined(__AVX2__) && defined(__FMA__)
#include <immintrin.h>
#define LAK_AVX2 1
#endif

#define LAK_MC 64u
#define LAK_KC 256u
#define LAK_NC 256u

static void pack_a_f64(size_t mc, size_t kc, size_t mr, const double* a, int64_t rsa, int64_t csa, double* pa)
{
    size_t i, p, ii;
    for (i = 0; i < mc; i += mr) {
        size_t mb = mc - i < mr ? mc - i : mr;
        if (mb == mr && csa == 1 && mr == 4) {
            const double* a0 = a + (int64_t)i * rsa;
            const double* a1 = a0 + rsa;
            const double* a2 = a1 + rsa;
            const double* a3 = a2 + rsa;
            for (p = 0; p < kc; p++) {
                pa[0] = a0[p];
                pa[1] = a1[p];
                pa[2] = a2[p];
                pa[3] = a3[p];
                pa += 4;
            }
        } else {
            for (p = 0; p < kc; p++) {
                for (ii = 0; ii < mb; ii++)
                    pa[ii] = a[(int64_t)(i + ii) * rsa + (int64_t)p * csa];
                for (; ii < mr; ii++)
                    pa[ii] = 0.0;
                pa += mr;
            }
        }
    }
}

static void pack_b_f64(size_t kc, size_t nc, size_t nr, const double* b, int64_t rsb, int64_t csb, double* pb)
{
    size_t j, p, jj;
    for (j = 0; j < nc; j += nr) {
        size_t nb = nc - j < nr ? nc - j : nr;
        if (nb == nr && csb == 1) {
            for (p = 0; p < kc; p++) {
                const double* bp = b + (int64_t)p * rsb + (int64_t)j;
                memcpy(pb, bp, nr * sizeof(double));
                pb += nr;
            }
        } else {
            for (p = 0; p < kc; p++) {
                for (jj = 0; jj < nb; jj++)
                    pb[jj] = b[(int64_t)p * rsb + (int64_t)(j + jj) * csb];
                for (; jj < nr; jj++)
                    pb[jj] = 0.0;
                pb += nr;
            }
        }
    }
}

#ifdef LAK_NEON
static void ukern_f64_4x4(size_t kc, const double* restrict pa, const double* restrict pb,
    double* restrict c, int64_t rsc, int64_t csc, int first_k, double beta)
{
    float64x2_t c00 = vdupq_n_f64(0.0), c01 = vdupq_n_f64(0.0);
    float64x2_t c10 = vdupq_n_f64(0.0), c11 = vdupq_n_f64(0.0);
    float64x2_t c20 = vdupq_n_f64(0.0), c21 = vdupq_n_f64(0.0);
    float64x2_t c30 = vdupq_n_f64(0.0), c31 = vdupq_n_f64(0.0);
    size_t p;
    for (p = 0; p < kc; p++) {
        float64x2_t b0 = vld1q_f64(pb);
        float64x2_t b1 = vld1q_f64(pb + 2);
        float64x2_t a01 = vld1q_f64(pa);
        float64x2_t a23 = vld1q_f64(pa + 2);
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
    if (csc == 1) {
        double* r0 = c;
        double* r1 = c + rsc;
        double* r2 = r1 + rsc;
        double* r3 = r2 + rsc;
        if (first_k && beta == 0.0) {
            vst1q_f64(r0, c00); vst1q_f64(r0 + 2, c01);
            vst1q_f64(r1, c10); vst1q_f64(r1 + 2, c11);
            vst1q_f64(r2, c20); vst1q_f64(r2 + 2, c21);
            vst1q_f64(r3, c30); vst1q_f64(r3 + 2, c31);
        } else {
            double sc = first_k ? beta : 1.0;
            float64x2_t vs = vdupq_n_f64(sc);
            vst1q_f64(r0, vaddq_f64(c00, vmulq_f64(vld1q_f64(r0), vs)));
            vst1q_f64(r0 + 2, vaddq_f64(c01, vmulq_f64(vld1q_f64(r0 + 2), vs)));
            vst1q_f64(r1, vaddq_f64(c10, vmulq_f64(vld1q_f64(r1), vs)));
            vst1q_f64(r1 + 2, vaddq_f64(c11, vmulq_f64(vld1q_f64(r1 + 2), vs)));
            vst1q_f64(r2, vaddq_f64(c20, vmulq_f64(vld1q_f64(r2), vs)));
            vst1q_f64(r2 + 2, vaddq_f64(c21, vmulq_f64(vld1q_f64(r2 + 2), vs)));
            vst1q_f64(r3, vaddq_f64(c30, vmulq_f64(vld1q_f64(r3), vs)));
            vst1q_f64(r3 + 2, vaddq_f64(c31, vmulq_f64(vld1q_f64(r3 + 2), vs)));
        }
    } else {
        double tmp[16];
        size_t i, j;
        double sc = first_k ? beta : 1.0;
        vst1q_f64(tmp, c00); vst1q_f64(tmp + 2, c01);
        vst1q_f64(tmp + 4, c10); vst1q_f64(tmp + 6, c11);
        vst1q_f64(tmp + 8, c20); vst1q_f64(tmp + 10, c21);
        vst1q_f64(tmp + 12, c30); vst1q_f64(tmp + 14, c31);
        for (i = 0; i < 4; i++)
            for (j = 0; j < 4; j++) {
                double* cp = c + (int64_t)i * rsc + (int64_t)j * csc;
                *cp = (sc == 0.0 ? 0.0 : sc * (*cp)) + tmp[i * 4 + j];
            }
    }
}
#elif defined(LAK_AVX2)
static void ukern_f64_4x4(size_t kc, const double* restrict pa, const double* restrict pb,
    double* restrict c, int64_t rsc, int64_t csc, int first_k, double beta)
{
    __m256d c0 = _mm256_setzero_pd(), c1 = _mm256_setzero_pd();
    __m256d c2 = _mm256_setzero_pd(), c3 = _mm256_setzero_pd();
    size_t p;
    for (p = 0; p < kc; p++) {
        __m256d bv = _mm256_loadu_pd(pb);
        c0 = _mm256_fmadd_pd(_mm256_set1_pd(pa[0]), bv, c0);
        c1 = _mm256_fmadd_pd(_mm256_set1_pd(pa[1]), bv, c1);
        c2 = _mm256_fmadd_pd(_mm256_set1_pd(pa[2]), bv, c2);
        c3 = _mm256_fmadd_pd(_mm256_set1_pd(pa[3]), bv, c3);
        pa += 4;
        pb += 4;
    }
    if (csc == 1) {
        double *r0 = c, *r1 = c + rsc, *r2 = r1 + rsc, *r3 = r2 + rsc;
        if (first_k && beta == 0.0) {
            _mm256_storeu_pd(r0, c0); _mm256_storeu_pd(r1, c1);
            _mm256_storeu_pd(r2, c2); _mm256_storeu_pd(r3, c3);
        } else {
            __m256d vs = _mm256_set1_pd(first_k ? beta : 1.0);
            _mm256_storeu_pd(r0, _mm256_fmadd_pd(_mm256_loadu_pd(r0), vs, c0));
            _mm256_storeu_pd(r1, _mm256_fmadd_pd(_mm256_loadu_pd(r1), vs, c1));
            _mm256_storeu_pd(r2, _mm256_fmadd_pd(_mm256_loadu_pd(r2), vs, c2));
            _mm256_storeu_pd(r3, _mm256_fmadd_pd(_mm256_loadu_pd(r3), vs, c3));
        }
    } else {
        double tmp[16], sc = first_k ? beta : 1.0;
        size_t i, j;
        _mm256_storeu_pd(tmp, c0); _mm256_storeu_pd(tmp + 4, c1);
        _mm256_storeu_pd(tmp + 8, c2); _mm256_storeu_pd(tmp + 12, c3);
        for (i = 0; i < 4; i++)
            for (j = 0; j < 4; j++) {
                double* cp = c + (int64_t)i * rsc + (int64_t)j * csc;
                *cp = (sc == 0.0 ? 0.0 : sc * (*cp)) + tmp[i * 4 + j];
            }
    }
}
#endif

static void ukern_f64_edge(size_t mb, size_t nb, size_t kc, size_t mr, size_t nr,
    const double* restrict pa, const double* restrict pb, double* restrict c, int64_t rsc, int64_t csc,
    int first_k, double beta)
{
    double tmp[64];
    size_t i, j, p;
    double sc = first_k ? beta : 1.0;
    memset(tmp, 0, sizeof tmp);
    for (p = 0; p < kc; p++) {
        for (i = 0; i < mb; i++) {
            double av = pa[i];
            for (j = 0; j < nb; j++)
                tmp[i * 8u + j] += av * pb[j];
        }
        pa += mr;
        pb += nr;
    }
    for (i = 0; i < mb; i++) {
        for (j = 0; j < nb; j++) {
            double* cp = c + (int64_t)i * rsc + (int64_t)j * csc;
            *cp = (sc == 0.0 ? 0.0 : sc * (*cp)) + tmp[i * 8u + j];
        }
    }
}

static void gemm_f64_panel(size_t m, size_t k, const double* a, int64_t rsa, int64_t csa,
    const double* b, int64_t rsb, int64_t csb, double beta, double* c, int64_t rsc, int64_t csc,
    size_t j_begin, size_t j_end, double* pa, double* pb)
{
    const size_t mr = 4u, nr = 4u;
    size_t jc, pc, ic, i, j;
    for (jc = j_begin; jc < j_end; jc += LAK_NC) {
        size_t nc = j_end - jc < LAK_NC ? j_end - jc : LAK_NC;
        for (pc = 0; pc < k; pc += LAK_KC) {
            size_t kc = k - pc < LAK_KC ? k - pc : LAK_KC;
            int first_k = (pc == 0);
            pack_b_f64(kc, nc, nr, b + (int64_t)pc * rsb + (int64_t)jc * csb, rsb, csb, pb);
            for (ic = 0; ic < m; ic += LAK_MC) {
                size_t mc = m - ic < LAK_MC ? m - ic : LAK_MC;
                pack_a_f64(mc, kc, mr, a + (int64_t)ic * rsa + (int64_t)pc * csa, rsa, csa, pa);
                for (j = 0; j < nc; j += nr) {
                    size_t nb = nc - j < nr ? nc - j : nr;
                    const double* pbj = pb + (j / nr) * kc * nr;
                    for (i = 0; i < mc; i += mr) {
                        size_t mb = mc - i < mr ? mc - i : mr;
                        const double* pai = pa + (i / mr) * kc * mr;
                        double* cij = c + (int64_t)(ic + i) * rsc + (int64_t)(jc + j) * csc;
#ifdef LAK_NEON
                        if (mb == 4u && nb == 4u)
                            ukern_f64_4x4(kc, pai, pbj, cij, rsc, csc, first_k, beta);
                        else
#elif defined(LAK_AVX2)
                        if (mb == 4u && nb == 4u)
                            ukern_f64_4x4(kc, pai, pbj, cij, rsc, csc, first_k, beta);
                        else
#endif
                            ukern_f64_edge(mb, nb, kc, mr, nr, pai, pbj, cij, rsc, csc, first_k, beta);
                    }
                }
            }
        }
    }
}

typedef struct {
    size_t m, n, k;
    double alpha, beta;
    const double* a;
    int64_t rsa, csa;
    const double* b;
    int64_t rsb, csb;
    double* c;
    int64_t rsc, csc;
} gemm64_par_t;

static void gemm64_worker(void* arg, unsigned worker, unsigned nworkers, dyn_par_t* par)
{
    gemm64_par_t* g = (gemm64_par_t*)arg;
    size_t nr_tiles = (g->n + 3u) / 4u;
    size_t t0 = (nr_tiles * worker) / nworkers;
    size_t t1 = (nr_tiles * (worker + 1u)) / nworkers;
    size_t jb = t0 * 4u, je = t1 * 4u;
    double *pa, *pb;
    (void)par;
    if (je > g->n)
        je = g->n;
    if (jb >= je)
        return;
    pa = (double*)malloc(LAK_MC * LAK_KC * sizeof(double));
    pb = (double*)malloc(LAK_KC * LAK_NC * sizeof(double));
    if (!pa || !pb) {
        free(pa);
        free(pb);
        for (size_t i = 0; i < g->m; i++) {
            for (size_t j = jb; j < je; j++) {
                double s = 0.0;
                for (size_t p = 0; p < g->k; p++)
                    s += g->a[(int64_t)i * g->rsa + (int64_t)p * g->csa] * g->b[(int64_t)p * g->rsb + (int64_t)j * g->csb];
                double* cp = g->c + (int64_t)i * g->rsc + (int64_t)j * g->csc;
                *cp = (g->beta == 0.0 ? 0.0 : g->beta * (*cp)) + g->alpha * s;
            }
        }
        return;
    }
    gemm_f64_panel(g->m, g->k, g->a, g->rsa, g->csa, g->b, g->rsb, g->csb, g->beta, g->c, g->rsc, g->csc, jb, je, pa, pb);
    free(pa);
    free(pb);
}

void lak_gemm_f64(size_t m, size_t n, size_t k, double alpha, const double* a, int64_t rsa, int64_t csa,
    const double* b, int64_t rsb, int64_t csb, double beta, double* c, int64_t rsc, int64_t csc, int parallel)
{
    size_t i, j;
    unsigned nw = 1;
    if (m == 0 || n == 0)
        return;
    if (k == 0 || alpha == 0.0) {
        for (i = 0; i < m; i++)
            for (j = 0; j < n; j++) {
                double* cp = c + (int64_t)i * rsc + (int64_t)j * csc;
                *cp = beta == 0.0 ? 0.0 : beta * (*cp);
            }
        return;
    }
    if (parallel && (m >= 128u || n >= 128u) && (double)m * (double)n * (double)k >= 2097152.0) {
        size_t nr_tiles = (n + 3u) / 4u;
        nw = dyn_par_plan(nr_tiles, 4u, 0);
    }
    if (nw > 1u && alpha == 1.0) {
        gemm64_par_t ctx = { m, n, k, alpha, beta, a, rsa, csa, b, rsb, csb, c, rsc, csc };
        dyn_par_run(nw, gemm64_worker, &ctx);
        return;
    }
    if (alpha == 1.0) {
        double* pa = (double*)malloc(LAK_MC * LAK_KC * sizeof(double));
        double* pb = (double*)malloc(LAK_KC * LAK_NC * sizeof(double));
        if (pa && pb) {
            gemm_f64_panel(m, k, a, rsa, csa, b, rsb, csb, beta, c, rsc, csc, 0, n, pa, pb);
            free(pa);
            free(pb);
            return;
        }
        free(pa);
        free(pb);
    }
    for (i = 0; i < m; i++) {
        for (j = 0; j < n; j++) {
            double s = 0.0;
            size_t p;
            for (p = 0; p < k; p++)
                s += a[(int64_t)i * rsa + (int64_t)p * csa] * b[(int64_t)p * rsb + (int64_t)j * csb];
            double* cp = c + (int64_t)i * rsc + (int64_t)j * csc;
            *cp = (beta == 0.0 ? 0.0 : beta * (*cp)) + alpha * s;
        }
    }
}

static void pack_a_f32(size_t mc, size_t kc, size_t mr, const float* a, int64_t rsa, int64_t csa, float* pa)
{
    size_t i, p, ii;
    for (i = 0; i < mc; i += mr) {
        size_t mb = mc - i < mr ? mc - i : mr;
        for (p = 0; p < kc; p++) {
            for (ii = 0; ii < mb; ii++)
                pa[ii] = a[(int64_t)(i + ii) * rsa + (int64_t)p * csa];
            for (; ii < mr; ii++)
                pa[ii] = 0.0f;
            pa += mr;
        }
    }
}

static void pack_b_f32(size_t kc, size_t nc, size_t nr, const float* b, int64_t rsb, int64_t csb, float* pb)
{
    size_t j, p, jj;
    for (j = 0; j < nc; j += nr) {
        size_t nb = nc - j < nr ? nc - j : nr;
        if (nb == nr && csb == 1) {
            for (p = 0; p < kc; p++) {
                memcpy(pb, b + (int64_t)p * rsb + (int64_t)j, nr * sizeof(float));
                pb += nr;
            }
        } else {
            for (p = 0; p < kc; p++) {
                for (jj = 0; jj < nb; jj++)
                    pb[jj] = b[(int64_t)p * rsb + (int64_t)(j + jj) * csb];
                for (; jj < nr; jj++)
                    pb[jj] = 0.0f;
                pb += nr;
            }
        }
    }
}

#ifdef LAK_NEON
static void ukern_f32_4x8(size_t kc, const float* restrict pa, const float* restrict pb,
    float* restrict c, int64_t rsc, int64_t csc, int first_k, float beta)
{
    float32x4_t c00 = vdupq_n_f32(0.0f), c01 = vdupq_n_f32(0.0f);
    float32x4_t c10 = vdupq_n_f32(0.0f), c11 = vdupq_n_f32(0.0f);
    float32x4_t c20 = vdupq_n_f32(0.0f), c21 = vdupq_n_f32(0.0f);
    float32x4_t c30 = vdupq_n_f32(0.0f), c31 = vdupq_n_f32(0.0f);
    size_t p;
    for (p = 0; p < kc; p++) {
        float32x4_t b0 = vld1q_f32(pb);
        float32x4_t b1 = vld1q_f32(pb + 4);
        float32x4_t av = vld1q_f32(pa);
        c00 = vfmaq_laneq_f32(c00, b0, av, 0);
        c01 = vfmaq_laneq_f32(c01, b1, av, 0);
        c10 = vfmaq_laneq_f32(c10, b0, av, 1);
        c11 = vfmaq_laneq_f32(c11, b1, av, 1);
        c20 = vfmaq_laneq_f32(c20, b0, av, 2);
        c21 = vfmaq_laneq_f32(c21, b1, av, 2);
        c30 = vfmaq_laneq_f32(c30, b0, av, 3);
        c31 = vfmaq_laneq_f32(c31, b1, av, 3);
        pa += 4;
        pb += 8;
    }
    if (csc == 1) {
        float* r0 = c;
        float* r1 = r0 + rsc;
        float* r2 = r1 + rsc;
        float* r3 = r2 + rsc;
        if (first_k && beta == 0.0f) {
            vst1q_f32(r0, c00); vst1q_f32(r0 + 4, c01);
            vst1q_f32(r1, c10); vst1q_f32(r1 + 4, c11);
            vst1q_f32(r2, c20); vst1q_f32(r2 + 4, c21);
            vst1q_f32(r3, c30); vst1q_f32(r3 + 4, c31);
        } else {
            float sc = first_k ? beta : 1.0f;
            float32x4_t vs = vdupq_n_f32(sc);
            vst1q_f32(r0, vaddq_f32(c00, vmulq_f32(vld1q_f32(r0), vs)));
            vst1q_f32(r0 + 4, vaddq_f32(c01, vmulq_f32(vld1q_f32(r0 + 4), vs)));
            vst1q_f32(r1, vaddq_f32(c10, vmulq_f32(vld1q_f32(r1), vs)));
            vst1q_f32(r1 + 4, vaddq_f32(c11, vmulq_f32(vld1q_f32(r1 + 4), vs)));
            vst1q_f32(r2, vaddq_f32(c20, vmulq_f32(vld1q_f32(r2), vs)));
            vst1q_f32(r2 + 4, vaddq_f32(c21, vmulq_f32(vld1q_f32(r2 + 4), vs)));
            vst1q_f32(r3, vaddq_f32(c30, vmulq_f32(vld1q_f32(r3), vs)));
            vst1q_f32(r3 + 4, vaddq_f32(c31, vmulq_f32(vld1q_f32(r3 + 4), vs)));
        }
    } else {
        float tmp[32];
        size_t i, j;
        float sc = first_k ? beta : 1.0f;
        vst1q_f32(tmp, c00); vst1q_f32(tmp + 4, c01);
        vst1q_f32(tmp + 8, c10); vst1q_f32(tmp + 12, c11);
        vst1q_f32(tmp + 16, c20); vst1q_f32(tmp + 20, c21);
        vst1q_f32(tmp + 24, c30); vst1q_f32(tmp + 28, c31);
        for (i = 0; i < 4; i++)
            for (j = 0; j < 8; j++) {
                float* cp = c + (int64_t)i * rsc + (int64_t)j * csc;
                *cp = (sc == 0.0f ? 0.0f : sc * (*cp)) + tmp[i * 8 + j];
            }
    }
}
#elif defined(LAK_AVX2)
static void ukern_f32_4x8(size_t kc, const float* restrict pa, const float* restrict pb,
    float* restrict c, int64_t rsc, int64_t csc, int first_k, float beta)
{
    __m256 c0 = _mm256_setzero_ps(), c1 = _mm256_setzero_ps();
    __m256 c2 = _mm256_setzero_ps(), c3 = _mm256_setzero_ps();
    size_t p;
    for (p = 0; p < kc; p++) {
        __m256 bv = _mm256_loadu_ps(pb);
        c0 = _mm256_fmadd_ps(_mm256_set1_ps(pa[0]), bv, c0);
        c1 = _mm256_fmadd_ps(_mm256_set1_ps(pa[1]), bv, c1);
        c2 = _mm256_fmadd_ps(_mm256_set1_ps(pa[2]), bv, c2);
        c3 = _mm256_fmadd_ps(_mm256_set1_ps(pa[3]), bv, c3);
        pa += 4;
        pb += 8;
    }
    if (csc == 1) {
        float *r0 = c, *r1 = r0 + rsc, *r2 = r1 + rsc, *r3 = r2 + rsc;
        if (first_k && beta == 0.0f) {
            _mm256_storeu_ps(r0, c0); _mm256_storeu_ps(r1, c1);
            _mm256_storeu_ps(r2, c2); _mm256_storeu_ps(r3, c3);
        } else {
            __m256 vs = _mm256_set1_ps(first_k ? beta : 1.0f);
            _mm256_storeu_ps(r0, _mm256_fmadd_ps(_mm256_loadu_ps(r0), vs, c0));
            _mm256_storeu_ps(r1, _mm256_fmadd_ps(_mm256_loadu_ps(r1), vs, c1));
            _mm256_storeu_ps(r2, _mm256_fmadd_ps(_mm256_loadu_ps(r2), vs, c2));
            _mm256_storeu_ps(r3, _mm256_fmadd_ps(_mm256_loadu_ps(r3), vs, c3));
        }
    } else {
        float tmp[32], sc = first_k ? beta : 1.0f;
        size_t i, j;
        _mm256_storeu_ps(tmp, c0); _mm256_storeu_ps(tmp + 8, c1);
        _mm256_storeu_ps(tmp + 16, c2); _mm256_storeu_ps(tmp + 24, c3);
        for (i = 0; i < 4; i++)
            for (j = 0; j < 8; j++) {
                float* cp = c + (int64_t)i * rsc + (int64_t)j * csc;
                *cp = (sc == 0.0f ? 0.0f : sc * (*cp)) + tmp[i * 8 + j];
            }
    }
}
#endif

static void ukern_f32_edge(size_t mb, size_t nb, size_t kc, size_t mr, size_t nr,
    const float* restrict pa, const float* restrict pb, float* restrict c, int64_t rsc, int64_t csc,
    int first_k, float beta)
{
    float tmp[64];
    size_t i, j, p;
    float sc = first_k ? beta : 1.0f;
    memset(tmp, 0, sizeof tmp);
    for (p = 0; p < kc; p++) {
        for (i = 0; i < mb; i++) {
            float av = pa[i];
            for (j = 0; j < nb; j++)
                tmp[i * 8u + j] += av * pb[j];
        }
        pa += mr;
        pb += nr;
    }
    for (i = 0; i < mb; i++)
        for (j = 0; j < nb; j++) {
            float* cp = c + (int64_t)i * rsc + (int64_t)j * csc;
            *cp = (sc == 0.0f ? 0.0f : sc * (*cp)) + tmp[i * 8u + j];
        }
}

static void gemm_f32_panel(size_t m, size_t k, const float* a, int64_t rsa, int64_t csa,
    const float* b, int64_t rsb, int64_t csb, float beta, float* c, int64_t rsc, int64_t csc,
    size_t j_begin, size_t j_end, float* pa, float* pb)
{
    const size_t mr = 4u, nr = 8u;
    size_t jc, pc, ic, i, j;
    for (jc = j_begin; jc < j_end; jc += LAK_NC) {
        size_t nc = j_end - jc < LAK_NC ? j_end - jc : LAK_NC;
        for (pc = 0; pc < k; pc += LAK_KC) {
            size_t kc = k - pc < LAK_KC ? k - pc : LAK_KC;
            int first_k = (pc == 0);
            pack_b_f32(kc, nc, nr, b + (int64_t)pc * rsb + (int64_t)jc * csb, rsb, csb, pb);
            for (ic = 0; ic < m; ic += LAK_MC) {
                size_t mc = m - ic < LAK_MC ? m - ic : LAK_MC;
                pack_a_f32(mc, kc, mr, a + (int64_t)ic * rsa + (int64_t)pc * csa, rsa, csa, pa);
                for (j = 0; j < nc; j += nr) {
                    size_t nb = nc - j < nr ? nc - j : nr;
                    const float* pbj = pb + (j / nr) * kc * nr;
                    for (i = 0; i < mc; i += mr) {
                        size_t mb = mc - i < mr ? mc - i : mr;
                        const float* pai = pa + (i / mr) * kc * mr;
                        float* cij = c + (int64_t)(ic + i) * rsc + (int64_t)(jc + j) * csc;
#ifdef LAK_NEON
                        if (mb == 4u && nb == 8u)
                            ukern_f32_4x8(kc, pai, pbj, cij, rsc, csc, first_k, beta);
                        else
#elif defined(LAK_AVX2)
                        if (mb == 4u && nb == 8u)
                            ukern_f32_4x8(kc, pai, pbj, cij, rsc, csc, first_k, beta);
                        else
#endif
                            ukern_f32_edge(mb, nb, kc, mr, nr, pai, pbj, cij, rsc, csc, first_k, beta);
                    }
                }
            }
        }
    }
}

typedef struct {
    size_t m, n, k;
    float alpha, beta;
    const float* a;
    int64_t rsa, csa;
    const float* b;
    int64_t rsb, csb;
    float* c;
    int64_t rsc, csc;
} gemm32_par_t;

static void gemm32_worker(void* arg, unsigned worker, unsigned nworkers, dyn_par_t* par)
{
    gemm32_par_t* g = (gemm32_par_t*)arg;
    size_t nr_tiles = (g->n + 7u) / 8u;
    size_t t0 = (nr_tiles * worker) / nworkers;
    size_t t1 = (nr_tiles * (worker + 1u)) / nworkers;
    size_t jb = t0 * 8u, je = t1 * 8u;
    float *pa, *pb;
    (void)par;
    if (je > g->n)
        je = g->n;
    if (jb >= je)
        return;
    pa = (float*)malloc(LAK_MC * LAK_KC * sizeof(float));
    pb = (float*)malloc(LAK_KC * LAK_NC * sizeof(float));
    if (!pa || !pb) {
        free(pa);
        free(pb);
        for (size_t i = 0; i < g->m; i++) {
            for (size_t j = jb; j < je; j++) {
                float s = 0.0f;
                for (size_t p = 0; p < g->k; p++)
                    s += g->a[(int64_t)i * g->rsa + (int64_t)p * g->csa] * g->b[(int64_t)p * g->rsb + (int64_t)j * g->csb];
                float* cp = g->c + (int64_t)i * g->rsc + (int64_t)j * g->csc;
                *cp = (g->beta == 0.0f ? 0.0f : g->beta * (*cp)) + g->alpha * s;
            }
        }
        return;
    }
    gemm_f32_panel(g->m, g->k, g->a, g->rsa, g->csa, g->b, g->rsb, g->csb, g->beta, g->c, g->rsc, g->csc, jb, je, pa, pb);
    free(pa);
    free(pb);
}

void lak_gemm_f32(size_t m, size_t n, size_t k, float alpha, const float* a, int64_t rsa, int64_t csa,
    const float* b, int64_t rsb, int64_t csb, float beta, float* c, int64_t rsc, int64_t csc, int parallel)
{
    size_t i, j;
    unsigned nw = 1;
    if (m == 0 || n == 0)
        return;
    if (k == 0 || alpha == 0.0f) {
        for (i = 0; i < m; i++)
            for (j = 0; j < n; j++) {
                float* cp = c + (int64_t)i * rsc + (int64_t)j * csc;
                *cp = beta == 0.0f ? 0.0f : beta * (*cp);
            }
        return;
    }
    if (parallel && (m >= 128u || n >= 128u) && (double)m * (double)n * (double)k >= 2097152.0) {
        size_t nr_tiles = (n + 7u) / 8u;
        nw = dyn_par_plan(nr_tiles, 2u, 0);
    }
    if (nw > 1u && alpha == 1.0f) {
        gemm32_par_t ctx = { m, n, k, alpha, beta, a, rsa, csa, b, rsb, csb, c, rsc, csc };
        dyn_par_run(nw, gemm32_worker, &ctx);
        return;
    }
    if (alpha == 1.0f) {
        float* pa = (float*)malloc(LAK_MC * LAK_KC * sizeof(float));
        float* pb = (float*)malloc(LAK_KC * LAK_NC * sizeof(float));
        if (pa && pb) {
            gemm_f32_panel(m, k, a, rsa, csa, b, rsb, csb, beta, c, rsc, csc, 0, n, pa, pb);
            free(pa);
            free(pb);
            return;
        }
        free(pa);
        free(pb);
    }
    for (i = 0; i < m; i++)
        for (j = 0; j < n; j++) {
            float s = 0.0f;
            size_t p;
            for (p = 0; p < k; p++)
                s += a[(int64_t)i * rsa + (int64_t)p * csa] * b[(int64_t)p * rsb + (int64_t)j * csb];
            float* cp = c + (int64_t)i * rsc + (int64_t)j * csc;
            *cp = (beta == 0.0f ? 0.0f : beta * (*cp)) + alpha * s;
        }
}
