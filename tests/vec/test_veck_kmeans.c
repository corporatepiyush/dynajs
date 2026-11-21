/*
 * test_veck_kmeans.c -- src/core/vec/veck-kern.h and veck-kmeans.c as a standalone C library.
 * Oracles: a naive sequential distance loop (the kernels must equal it bit for bit), the sequential k-means model
 * in src/fuzz/veck_model.h (same centroid bytes, labels and pass count), brute-force nearest centroid with ties to
 * the lower index, the member mean recomputed in row order, and the k-means objective. The .c is included so
 * every allocation can be refused in turn. Seeded: DYN_FUZZ_SEED / DYN_FUZZ_ITERS.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../lib/dyn-fuzzkit.h"

#if defined(__SANITIZE_THREAD__)
#define T_ROWS 1300u
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define T_ROWS 1300u
#endif
#endif
#ifndef T_ROWS
#define T_ROWS 5000u
#endif

static long oom_at, oom_calls;

static void* t_malloc(size_t n)
{
    if (oom_at && ++oom_calls == oom_at)
        return NULL;
    return malloc(n);
}

#define VKM_SLAB_WORK ((uint64_t)1 << 14)
#define VKM_WORKER_WORK ((uint64_t)1 << 14)
#define malloc(n) t_malloc(n)
#include "../../src/core/vec/veck-kmeans.c"
#undef malloc

#include "dyn-par.h"
#include "../../src/fuzz/veck_model.h"

static void* xm(size_t n)
{
    void* p = malloc(n ? n : 1);
    if (!p) {
        printf("test out of memory\n");
        exit(2);
    }
    return p;
}

static float unit_rand(fk_rng_t* r)
{
    return (float)((double)(fk_next(r) >> 11) * 0x1p-53 * 2.0 - 1.0);
}

static void gen(fk_rng_t* r, float* x, size_t n, int kind)
{
    size_t i;
    for (i = 0; i < n; i++) {
        if (kind == 1)
            x[i] = (float)((int)fk_below(r, 3) - 1);
        else if (kind == 2)
            x[i] = unit_rand(r) * 1e16f;
        else if (kind == 3)
            x[i] = unit_rand(r) * 1e-30f;
        else
            x[i] = unit_rand(r);
    }
}

static void test_kernels(void)
{
    fk_rng_t r = fk_stream("kernels");
    uint32_t dim, round;
    for (round = 0; round < fk_iters(3); round++)
        for (dim = 1; dim <= 130; dim++) {
            uint32_t k = 1 + fk_below(&r, 96), c, i, j, off = fk_below(&r, 4), count = 1 + fk_below(&r, VK_BLOCK);
            uint32_t first = fk_below(&r, k), pick[VK_BLOCK];
            int kind = (int)fk_below(&r, 4), listed = (int)fk_below(&r, 2);
            float* rows = xm((size_t)k * dim * sizeof(float));
            float* xbuf = xm((dim + 4) * sizeof(float));
            float* blk = xm((size_t)VK_BLOCK * dim * sizeof(float));
            float l2[VK_BLOCK], nd[VK_BLOCK];
            uint32_t list[VK_BLOCK * 2];
            gen(&r, rows, (size_t)k * dim, kind);
            gen(&r, xbuf + off, dim, kind);
            if (!listed && count > k - first)
                count = k - first;
            for (i = 0; i < VK_BLOCK * 2; i++)
                list[i] = fk_below(&r, k);
            for (i = 0; i < count; i++)
                pick[i] = listed ? list[3 + i] : first + i;
            for (i = 0; i < VK_BLOCK * dim; i++)
                blk[i] = 99.0f;
            vk_interleave(rows, listed ? list : NULL, listed ? 3 : first, count, dim, blk);
            for (i = 0; i < VK_BLOCK; i++)
                for (j = 0; j < dim; j++) {
                    float want = i < count ? rows[(size_t)pick[i] * dim + j] : 0;
                    FK_CHECK(blk[(size_t)j * VK_BLOCK + i] == want, "interleave dim %u lane %u cell %u", dim, i, j);
                }
            vk_block_l2(xbuf + off, blk, dim, l2);
            vk_block_ndot(xbuf + off, blk, dim, nd);
            for (c = 0; c < count; c++) {
                float a = vkm_ref_dist(rows + (size_t)pick[c] * dim, xbuf + off, dim, 0);
                float b = vkm_ref_dist(rows + (size_t)pick[c] * dim, xbuf + off, dim, 1);
                FK_CHECK(!memcmp(&a, &l2[c], sizeof a), "l2 dim %u lane %u: %a != %a", dim, c, (double)l2[c], (double)a);
                FK_CHECK(b == nd[c], "ndot dim %u lane %u: %a != %a", dim, c, (double)nd[c], (double)b);
            }
            free(rows);
            free(xbuf);
            free(blk);
        }
}

static dyn_vkm_params_t params(uint32_t dim, uint32_t k, uint32_t niter, int sph, uint64_t seed, unsigned threads)
{
    dyn_vkm_params_t p;
    memset(&p, 0, sizeof p);
    p.dim = dim;
    p.k = k;
    p.niter = niter;
    p.spherical = sph;
    p.seed = seed;
    p.threads = threads;
    return p;
}

static void check_labels(const float* x, const uint32_t* rows, uint32_t n, const float* cent, uint32_t k,
    uint32_t dim, int sph, const uint32_t* a)
{
    uint32_t i, bad = 0, first = 0;
    for (i = 0; i < n; i++) {
        const float* v = x + (size_t)(rows ? rows[i] : i) * dim;
        if (a[i] >= k || a[i] != vkm_ref_nearest(v, cent, k, dim, sph)) {
            if (!bad)
                first = i;
            bad++;
        }
    }
    FK_CHECK(!bad, "labels: %u of %u wrong (first %u) k %u dim %u sph %d", bad, n, first, k, dim, sph);
}

static void test_assign_oracle(void)
{
    fk_rng_t r = fk_stream("assign");
    uint32_t it;
    for (it = 0; it < fk_iters(250); it++) {
        uint32_t dim = 1 + fk_below(&r, 24), k = 1 + fk_below(&r, 80), n = k + fk_below(&r, 300);
        uint32_t niter = 1 + fk_below(&r, 6), i;
        int sph = (int)fk_below(&r, 2), kind = (int)fk_below(&r, 4), rc;
        float* x = xm((size_t)n * dim * sizeof(float));
        float* cent = xm((size_t)k * dim * sizeof(float));
        uint32_t* a = xm((size_t)n * sizeof(uint32_t));
        dyn_vkm_params_t p = params(dim, k, niter, sph, fk_next(&r), 1);
        gen(&r, x, (size_t)n * dim, kind);
        rc = dyn_vkm_train(&p, x, NULL, n, cent, a);
        FK_CHECK(rc == DYN_VKM_OK, "rc %d", rc);
        if (!rc) {
            check_labels(x, NULL, n, cent, k, dim, sph, a);
            for (i = 0; i < k * dim; i++)
                FK_CHECK(isfinite(cent[i]), "centroid cell %u not finite", i);
            for (i = 0; sph && i < k; i++) {
                double s = 0;
                uint32_t j;
                for (j = 0; j < dim; j++)
                    s += (double)cent[i * dim + j] * (double)cent[i * dim + j];
                FK_CHECK(s == 0 || fabs(s - 1.0) < 1e-5, "spherical centroid %u has squared norm %g (kind %d)", i, s, kind);
            }
        }
        free(x);
        free(cent);
        free(a);
    }
}

static float* blobs(fk_rng_t* r, uint32_t n, uint32_t dim, uint32_t nc, float spread)
{
    float* x = xm((size_t)n * dim * sizeof(float));
    float* c = xm((size_t)nc * dim * sizeof(float));
    uint32_t i, j;
    for (i = 0; i < nc * dim; i++)
        c[i] = unit_rand(r) * 10.0f;
    for (i = 0; i < n; i++) {
        uint32_t b = fk_below(r, nc);
        for (j = 0; j < dim; j++)
            x[i * dim + j] = c[b * dim + j] + unit_rand(r) * spread;
    }
    free(c);
    return x;
}

static double objective(const float* x, uint32_t n, const float* cent, uint32_t dim, int sph, const uint32_t* a)
{
    double s = 0;
    uint32_t i;
    for (i = 0; i < n; i++)
        s += (double)vkm_ref_dist(x + (size_t)i * dim, cent + (size_t)a[i] * dim, dim, sph);
    return s;
}

static void test_fixed_point_and_monotone(void)
{
    fk_rng_t r = fk_stream("fixed-point");
    uint32_t it;
    for (it = 0; it < fk_iters(12); it++) {
        uint32_t dim = 1 + fk_below(&r, 12), k = 2 + fk_below(&r, 6), n = 400, c, i, j, niter, splits = 0;
        int sph = (int)(it & 1);
        float* x = blobs(&r, n, dim, k + 3, 3.0f);
        float* cent = xm((size_t)k * dim * sizeof(float));
        uint32_t* a = xm(n * sizeof(uint32_t));
        uint64_t seed = fk_next(&r);
        double prev = HUGE_VAL;
        {
            dyn_vkm_params_t p = params(dim, k, 300, sph, seed, 1);
            (void)vkm_ref_train(&p, x, NULL, n, cent, a, &splits);
        }
        for (niter = 1; niter <= 8; niter++) {
            dyn_vkm_params_t p = params(dim, k, niter, sph, seed, 1);
            double o;
            FK_CHECK(dyn_vkm_train(&p, x, NULL, n, cent, a) == DYN_VKM_OK, "train");
            o = objective(x, n, cent, dim, sph, a);
            FK_CHECK(splits || o <= prev + 1e-6 * (fabs(prev) + 1), "objective rose at niter %u: %.9g -> %.9g (sph %d)", niter, prev, o, sph);
            prev = o;
        }
        {
            dyn_vkm_params_t p = params(dim, k, 300, sph, seed, 1);
            FK_CHECK(dyn_vkm_train(&p, x, NULL, n, cent, a) == DYN_VKM_OK, "train");
        }
        for (c = 0; c < k && !splits; c++) {
            double sum[16] = { 0 }, q = 0, scale;
            uint32_t m = 0;
            for (i = 0; i < n; i++)
                if (a[i] == c) {
                    m++;
                    for (j = 0; j < dim; j++)
                        sum[j] += (double)x[i * dim + j];
                }
            if (!m)
                continue;
            for (j = 0; j < dim; j++)
                q += sum[j] * sum[j];
            scale = sph ? 1.0 / sqrt(q) : 1.0 / (double)m;
            for (j = 0; j < dim; j++) {
                float want = (float)(sum[j] * scale);
                FK_CHECK(cent[c * dim + j] == want, "converged centroid %u dim %u is %a, member mean %a", c, j, (double)cent[c * dim + j], (double)want);
            }
        }
        free(x);
        free(cent);
        free(a);
    }
}

static void test_determinism_and_threads(void)
{
    fk_rng_t r = fk_stream("threads");
    uint32_t it;
    dyn_par_stats_t st0, st1;
    for (it = 0; it < fk_iters(3); it++) {
        uint32_t dim = 17 + it % 3 * 8, k = 96 + it % 3 * 40, n = T_ROWS, t, rows_n = T_ROWS - 300, i;
        int sph = (int)(it & 1);
        float* x = blobs(&r, n, dim, 50, 2.0f);
        uint32_t* rows = xm(rows_n * sizeof(uint32_t));
        float* gather = xm((size_t)rows_n * dim * sizeof(float));
        float *c1 = xm((size_t)k * dim * sizeof(float)), *c2 = xm((size_t)k * dim * sizeof(float));
        uint32_t *a1 = xm(n * sizeof(uint32_t)), *a2 = xm(n * sizeof(uint32_t));
        uint64_t seed = fk_next(&r);
        dyn_vkm_params_t p = params(dim, k, 5, sph, seed, 1);
        FK_CHECK(dyn_vkm_train(&p, x, NULL, n, c1, a1) == DYN_VKM_OK, "train");
        check_labels(x, NULL, n, c1, k, dim, sph, a1);
        for (t = 0; t <= 8; t += t < 2 ? 1 : 3) {
            p.threads = t;
            FK_CHECK(dyn_vkm_train(&p, x, NULL, n, c2, a2) == DYN_VKM_OK, "train threads %u", t);
            FK_CHECK(!memcmp(c1, c2, (size_t)k * dim * sizeof(float)) && !memcmp(a1, a2, n * sizeof(uint32_t)), "threads %u changed the result", t);
        }
        p.seed = seed + 1;
        FK_CHECK(dyn_vkm_train(&p, x, NULL, n, c2, a2) == DYN_VKM_OK, "train");
        FK_CHECK(memcmp(c1, c2, (size_t)k * dim * sizeof(float)) != 0, "the seed has no effect");
        for (i = 0; i < rows_n; i++) {
            rows[i] = fk_below(&r, n);
            memcpy(gather + (size_t)i * dim, x + (size_t)rows[i] * dim, dim * sizeof(float));
        }
        p.seed = seed;
        p.threads = 4;
        dyn_par_stats(&st0);
        FK_CHECK(dyn_vkm_train(&p, x, rows, rows_n, c1, a1) == DYN_VKM_OK, "train rows");
        dyn_par_stats(&st1);
        FK_CHECK(!st1.budget || st1.spawn_failures > st0.spawn_failures || st1.spawned > st0.spawned, "4 threads asked, no helper ran: the thread comparison proves nothing");
        FK_CHECK(dyn_vkm_train(&p, gather, NULL, rows_n, c2, a2) == DYN_VKM_OK, "train gathered");
        FK_CHECK(!memcmp(c1, c2, (size_t)k * dim * sizeof(float)) && !memcmp(a1, a2, rows_n * sizeof(uint32_t)), "row list differs from the gathered copy");
        check_labels(x, rows, rows_n, c1, k, dim, sph, a1);
        free(x);
        free(rows);
        free(gather);
        free(c1);
        free(c2);
        free(a1);
        free(a2);
    }
}

static void test_split_clamp(void)
{
    float x[24], cent[6], again[6];
    uint32_t a[8], i, sign;
    for (sign = 0; sign < 2; sign++) {
        dyn_vkm_params_t p = params(3, 2, 4, 0, 1, 1);
        for (i = 0; i < 24; i++)
            x[i] = sign ? -DYN_VKM_MAX_ABS : DYN_VKM_MAX_ABS;
        FK_CHECK(dyn_vkm_train(&p, x, NULL, 8, cent, a) == DYN_VKM_OK, "rows at the value limit");
        for (i = 0; i < 6; i++)
            FK_CHECK(fabsf(cent[i]) <= DYN_VKM_MAX_ABS, "centroid cell %u left the accepted range: %a", i, (double)cent[i]);
        FK_CHECK(dyn_vkm_train(&p, cent, NULL, 2, again, NULL) == DYN_VKM_OK, "centroids are not valid input");
    }
}

static void test_edges(void)
{
    fk_rng_t r = fk_stream("edges");
    enum { N = 200, D = 3 };
    float x[N * D], cent[N * D];
    uint32_t a[N], i, k;
    dyn_vkm_params_t p;
    for (i = 0; i < N * D; i++)
        x[i] = 0.5f;
    p = params(D, 40, 5, 0, 7, 1);
    FK_CHECK(dyn_vkm_train(&p, x, NULL, N, cent, a) == DYN_VKM_OK, "identical rows");
    check_labels(x, NULL, N, cent, 40, D, 0, a);
    for (i = 0; i < N * D; i++)
        x[i] = (float)(i / D % 4);
    for (k = 1; k <= 48; k += 7) {
        uint32_t used[N] = { 0 }, distinct = 0;
        p = params(D, k, 25, 0, k, 1);
        FK_CHECK(dyn_vkm_train(&p, x, NULL, N, cent, a) == DYN_VKM_OK, "4 distinct rows k %u", k);
        check_labels(x, NULL, N, cent, k, D, 0, a);
        for (i = 0; i < N; i++)
            distinct += !used[a[i]]++;
        FK_CHECK(distinct == (k < 4 ? k : 4), "k %u over 4 distinct rows used %u clusters", k, distinct);
    }
    gen(&r, x, N * D, 0);
    p = params(D, N, 3, 0, 1, 1);
    FK_CHECK(dyn_vkm_train(&p, x, NULL, N, cent, a) == DYN_VKM_OK, "k == n");
    for (i = 0; i < N; i++)
        FK_CHECK(!memcmp(cent + (size_t)a[i] * D, x + (size_t)i * D, D * sizeof(float)), "k == n: row %u is not its own centroid", i);
    memset(x, 0, sizeof x);
    p = params(D, 5, 4, 1, 1, 1);
    FK_CHECK(dyn_vkm_train(&p, x, NULL, N, cent, NULL) == DYN_VKM_OK, "all-zero spherical, no labels");
    for (i = 0; i < 5 * D; i++)
        FK_CHECK(cent[i] == 0, "all-zero data gave a non-zero centroid");
    test_split_clamp();
}

typedef struct {
    int calls, stop_at;
} poll_t;

static int poll_fn(void* ud)
{
    poll_t* s = ud;
    return ++s->calls == s->stop_at;
}

static int untouched(const float* c, size_t nc, const uint32_t* a, size_t na)
{
    size_t i;
    for (i = 0; i < nc; i++)
        if (c[i] != -77.0f)
            return 0;
    for (i = 0; i < na; i++)
        if (a[i] != 0xABABABABu)
            return 0;
    return 1;
}

static void test_errors_poll_oom(void)
{
    fk_rng_t r = fk_stream("errors");
    enum { N = 300, D = 8, K = 10 };
    float x[N * D], cent[K * D], save;
    uint32_t a[N], i;
    dyn_vkm_params_t p = params(D, K, 6, 0, 3, 1);
    const float bad[] = { (float)NAN, (float)INFINITY, -(float)INFINITY, 1.001e16f, -1.001e16f };
    int rc, stop;
    long n;
    gen(&r, x, N * D, 0);
#define RESET()                  \
    do {                         \
        for (i = 0; i < K * D; i++) \
            cent[i] = -77.0f;    \
        memset(a, 0xAB, sizeof a); \
    } while (0)
#define REFUSED(expr, want)                                                              \
    do {                                                                                 \
        RESET();                                                                         \
        rc = (expr);                                                                     \
        FK_CHECK(rc == (want), "%s: rc %d", #expr, rc);                                  \
        FK_CHECK(untouched(cent, K * D, a, N), "%s: outputs written on failure", #expr); \
    } while (0)
    REFUSED(dyn_vkm_train(NULL, x, NULL, N, cent, a), DYN_VKM_EARG);
    REFUSED(dyn_vkm_train(&p, NULL, NULL, N, cent, a), DYN_VKM_EARG);
    FK_CHECK(dyn_vkm_train(&p, x, NULL, N, NULL, a) == DYN_VKM_EARG, "NULL centroids");
    p.dim = 0;
    REFUSED(dyn_vkm_train(&p, x, NULL, N, cent, a), DYN_VKM_EARG);
    p.dim = DYN_VKM_MAX_DIM + 1;
    REFUSED(dyn_vkm_train(&p, x, NULL, N, cent, a), DYN_VKM_EARG);
    p.dim = D;
    p.k = 0;
    REFUSED(dyn_vkm_train(&p, x, NULL, N, cent, a), DYN_VKM_EARG);
    p.k = DYN_VKM_MAX_K + 1;
    REFUSED(dyn_vkm_train(&p, x, NULL, DYN_VKM_MAX_K + 1, cent, a), DYN_VKM_EARG);
    p.k = K;
    REFUSED(dyn_vkm_train(&p, x, NULL, K - 1, cent, a), DYN_VKM_EARG);
    REFUSED(dyn_vkm_train(&p, x, NULL, DYN_VKM_MAX_N + 1u, cent, a), DYN_VKM_EARG);
    p.niter = 0;
    REFUSED(dyn_vkm_train(&p, x, NULL, N, cent, a), DYN_VKM_EARG);
    p.niter = 6;
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        uint32_t at = fk_below(&r, N * D), b = i;
        save = x[at];
        x[at] = bad[b];
        REFUSED(dyn_vkm_train(&p, x, NULL, N, cent, a), DYN_VKM_ERANGE);
        i = b;
        x[at] = save;
    }
    save = x[5];
    x[5] = 1e16f;
    FK_CHECK(dyn_vkm_train(&p, x, NULL, N, cent, a) == DYN_VKM_OK, "1e16 is allowed");
    x[5] = save;
    for (stop = 1; stop <= 4; stop++) {
        poll_t s = { 0, stop };
        p.poll = poll_fn;
        p.ud = &s;
        REFUSED(dyn_vkm_train(&p, x, NULL, N, cent, a), DYN_VKM_EINTR);
        FK_CHECK(s.calls == stop, "poll kept running after it asked to stop (%d calls, stop at %d)", s.calls, stop);
    }
    p.poll = NULL;
    for (n = 1; n <= 12; n++) {
        RESET();
        oom_calls = 0;
        oom_at = n;
        rc = dyn_vkm_train(&p, x, NULL, N, cent, a);
        oom_at = 0;
        if (n <= 6) {
            FK_CHECK(rc == DYN_VKM_ENOMEM, "allocation %ld refused: rc %d", n, rc);
            FK_CHECK(untouched(cent, K * D, a, N), "allocation %ld refused: outputs written", n);
        } else {
            FK_CHECK(rc == DYN_VKM_OK, "past the last allocation: rc %d", rc);
        }
    }
}

static int slabs(const dyn_vkm_params_t* p, uint32_t n)
{
    uint64_t rows = VKM_SLAB_WORK / ((uint64_t)p->k * p->dim);
    uint64_t slab = (uint64_t)p->threads * (rows < VK_BLOCK ? VK_BLOCK : rows);
    return (int)((n + slab - 1) / slab);
}

static void test_model(void)
{
    fk_rng_t r = fk_stream("model");
    uint32_t it;
    for (it = 0; it < fk_iters(200); it++) {
        int big = it % 16 == 15, sph = (int)fk_below(&r, 2), kind = (int)fk_below(&r, 4), listed = (int)fk_below(&r, 2);
        uint32_t dim = 1 + fk_below(&r, big ? 3 : 16), k = 1 + fk_below(&r, big ? 8 : 40), i;
        uint32_t n = k + (big ? 256 + fk_below(&r, 600) : fk_below(&r, 120)), nx = 1 + fk_below(&r, n);
        float* x = xm((size_t)n * dim * sizeof(float));
        float *cent = xm((size_t)k * dim * sizeof(float)), *want = xm((size_t)k * dim * sizeof(float));
        uint32_t *a = xm(n * sizeof(uint32_t)), *b = xm(n * sizeof(uint32_t)), *rows = xm(n * sizeof(uint32_t));
        dyn_vkm_params_t p = params(dim, k, 1 + fk_below(&r, big ? 3 : 20), sph, fk_next(&r), 1 + fk_below(&r, 3));
        poll_t s = { 0, 0 };
        int passes;
        gen(&r, x, (size_t)n * dim, kind);
        for (i = 0; i < n; i++)
            rows[i] = listed ? fk_below(&r, nx) : i;
        p.poll = poll_fn;
        p.ud = &s;
        passes = vkm_ref_train(&p, x, rows, n, want, b, NULL);
        FK_CHECK(dyn_vkm_train(&p, x, listed ? rows : NULL, n, cent, a) == DYN_VKM_OK, "train");
        {
            dyn_vkm_params_t one = p;
            int least = passes * slabs(&p, n), most;
            one.threads = 1;
            most = passes * slabs(&one, n);
            FK_CHECK(s.calls >= least && s.calls <= most, "%d polls, want %d to %d: the model made %d passes (n %u k %u dim %u threads %u)", s.calls, least, most, passes, n, k, dim, p.threads);
        }
        FK_CHECK(!memcmp(cent, want, (size_t)k * dim * sizeof(float)), "centroids differ from the model: n %u k %u dim %u sph %d kind %d", n, k, dim, sph, kind);
        FK_CHECK(!memcmp(a, b, n * sizeof(uint32_t)), "labels differ from the model: n %u k %u dim %u sph %d kind %d", n, k, dim, sph, kind);
        free(x);
        free(cent);
        free(want);
        free(a);
        free(b);
        free(rows);
    }
}

static void test_limits(void)
{
    float* x = xm((size_t)DYN_VKM_MAX_DIM * 4 * sizeof(float));
    float* big = xm((size_t)DYN_VKM_MAX_K * sizeof(float));
    float *cent = xm((size_t)DYN_VKM_MAX_DIM * 2 * sizeof(float)), *want = xm((size_t)DYN_VKM_MAX_DIM * 2 * sizeof(float));
    fk_rng_t r = fk_stream("limits");
    uint32_t a[3], b[3];
    dyn_vkm_params_t p = params(DYN_VKM_MAX_DIM, 2, 3, 0, 5, 1);
    poll_t s = { 0, 1 };
    gen(&r, x, (size_t)DYN_VKM_MAX_DIM * 3, 0);
    (void)vkm_ref_train(&p, x, NULL, 3, want, b, NULL);
    FK_CHECK(dyn_vkm_train(&p, x, NULL, 3, cent, a) == DYN_VKM_OK, "dim at its limit");
    FK_CHECK(!memcmp(cent, want, (size_t)DYN_VKM_MAX_DIM * 2 * sizeof(float)) && !memcmp(a, b, sizeof a), "dim at its limit differs from the model");
    gen(&r, big, DYN_VKM_MAX_K, 0);
    p = params(1, DYN_VKM_MAX_K, 1, 0, 5, 1);
    p.poll = poll_fn;
    p.ud = &s;
    FK_CHECK(dyn_vkm_train(&p, big, NULL, DYN_VKM_MAX_K, big, NULL) == DYN_VKM_EINTR, "k at its limit was refused");
    free(x);
    free(big);
    free(cent);
    free(want);
}

static void test_slab_poll(void)
{
    enum { N = 900, D = 8, K = 64 };
    fk_rng_t r = fk_stream("slab-poll");
    float x[N * D], cent[K * D], one[K * D];
    uint32_t a[N], b[N];
    unsigned t;
    gen(&r, x, N * D, 0);
    for (t = 1; t <= 4; t += 3) {
        poll_t s = { 0, 0 };
        dyn_par_stats_t st0, st1;
        dyn_vkm_params_t p = params(D, K, 1, 0, 1, t);
        p.poll = poll_fn;
        p.ud = &s;
        dyn_par_stats(&st0);
        FK_CHECK(dyn_vkm_train(&p, x, NULL, N, t == 1 ? one : cent, t == 1 ? b : a) == DYN_VKM_OK, "train");
        dyn_par_stats(&st1);
        FK_CHECK(t == 1 || st1.budget < t - 1 || st1.spawn_failures != st0.spawn_failures || s.calls == 2 * (int)((N + 32 * t - 1) / (32 * t)),
            "%u threads all ran but %d polls: slabs are not sized for them", t, s.calls);
        FK_CHECK(s.calls >= 2 * (int)((N + 32 * t - 1) / (32 * t)) && s.calls <= 2 * (int)((N + 31) / 32) && (t > 1 || s.calls == 2 * (int)((N + 31) / 32)),
            "threads %u: %d polls over two passes of 32-row-per-running-thread slabs", t, s.calls);
    }
    FK_CHECK(!memcmp(one, cent, sizeof cent) && !memcmp(a, b, sizeof a), "4 threads over several slabs differ from 1");
    check_labels(x, NULL, N, cent, K, D, 0, a);
    {
        poll_t s = { 0, 0 };
        dyn_vkm_params_t p = params(D, K, 1, 0, 1, 4);
        int want = 1 + (N - 4 * 32 + 31) / 32 + (N + 31) / 32;
        p.poll = poll_fn;
        p.ud = &s;
        dyn_par_set_spawn_limit(0);
        FK_CHECK(dyn_vkm_train(&p, x, NULL, N, cent, a) == DYN_VKM_OK && s.calls == want,
            "with no helper thread %d polls, want %d: later slabs must be sized for one worker", s.calls, want);
        dyn_par_set_spawn_limit(-1);
        FK_CHECK(!memcmp(one, cent, sizeof cent) && !memcmp(a, b, sizeof a), "no helper thread changed the result");
    }
    {
        poll_t s = { 0, 0 };
        dyn_vkm_params_t p = params(D, K, 1, 0, 1, 0);
        unsigned w = dyn_par_plan((size_t)N * K * D, VKM_WORKER_WORK, 0);
        int want = w > 1 ? 1 + (int)((N - w * 32 + 31) / 32) + (N + 31) / 32 : 2 * ((N + 31) / 32);
        p.poll = poll_fn;
        p.ud = &s;
        dyn_par_set_spawn_limit(0);
        FK_CHECK(dyn_vkm_train(&p, x, NULL, N, cent, a) == DYN_VKM_OK && s.calls == want,
            "auto threads (%u), no helper: %d polls, want %d: a serial plan must not reset the slab size", w, s.calls, want);
        dyn_par_set_spawn_limit(-1);
    }
}

int main(void)
{
    fk_init("test_veck_kmeans");
    if (fk_only("kernels"))
        test_kernels();
    if (fk_only("assign"))
        test_assign_oracle();
    if (fk_only("fixed-point"))
        test_fixed_point_and_monotone();
    if (fk_only("threads"))
        test_determinism_and_threads();
    if (fk_only("edges"))
        test_edges();
    if (fk_only("errors"))
        test_errors_poll_oom();
    if (fk_only("model"))
        test_model();
    if (fk_only("limits"))
        test_limits();
    if (fk_only("slab-poll"))
        test_slab_poll();
    return fk_done("test_veck_kmeans");
}
