/*
 * test_veck_pq.c -- src/core/vec/veck-pq.c (IVF-PQ model: train once, encode, decode, LUT, ADC) as a C library.
 * Oracles: the sequential model in src/fuzz/veck_pq_model.h (same centroid, codeword, code and distance bytes),
 * brute-force nearest centroid and codeword with ties to the lower index, and the distance to the decoded vector
 * computed in double. The .c files are included so every allocation can be refused in turn.
 * PQ always trains on half residuals and doubles the codewords, so residuals up to 2e16 fit the k-means limit and
 * codewords may reach 2e16 (a loader must accept that). Seeded: DYN_FUZZ_SEED / DYN_FUZZ_ITERS.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../lib/dyn-fuzzkit.h"

static long oom_at, oom_calls;

static void* t_malloc(size_t n)
{
    if (oom_at && ++oom_calls == oom_at)
        return NULL;
    return malloc(n);
}

#define VKM_SLAB_WORK ((uint64_t)1 << 14)
#define VPQ_SLAB_WORK ((uint64_t)1 << 14)
#define malloc(n) t_malloc(n)
#include "../../src/core/vec/veck-kmeans.c"
#include "../../src/core/vec/veck-pq.c"
#undef malloc

#include "../../src/fuzz/veck_pq_model.h"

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
        else if (kind == 4)
            x[i] = fk_chance(r, 50) ? 1e16f : -1e16f;
        else
            x[i] = unit_rand(r);
    }
}

static void no_zero_rows(float* x, uint32_t n, uint32_t dim)
{
    uint32_t i, j;
    for (i = 0; i < n; i++) {
        int any = 0;
        for (j = 0; j < dim; j++)
            any |= x[(size_t)i * dim + j] != 0;
        if (!any)
            x[(size_t)i * dim] = 1.0f;
    }
}

static dyn_vpq_train_t tparams(uint32_t nlist, uint32_t cn, uint32_t pn, uint64_t seed, unsigned threads)
{
    dyn_vpq_train_t t;
    memset(&t, 0, sizeof t);
    t.nlist = nlist;
    t.coarse_niter = cn;
    t.pq_niter = pn;
    t.seed = seed;
    t.threads = threads;
    return t;
}

typedef struct {
    dyn_vpq_t q;
    vpq_ref_t ref;
    float *x, *raw;
    uint32_t ns;
} fix_t;

static void fix_make(fix_t* f, fk_rng_t* r, uint32_t dim, uint32_t metric, uint32_t m, uint32_t nlist, uint32_t ns,
    int kind, uint32_t cn, uint32_t pn, unsigned threads)
{
    dyn_vpq_train_t t = tparams(nlist, cn, pn, fk_next(r), threads);
    uint32_t i;
    int rc;
    memset(f, 0, sizeof *f);
    f->ns = ns;
    f->raw = xm((size_t)ns * dim * sizeof(float));
    f->x = xm((size_t)ns * dim * sizeof(float));
    gen(r, f->raw, (size_t)ns * dim, kind);
    if (metric == DYN_VEC_COSINE)
        no_zero_rows(f->raw, ns, dim);
    FK_CHECK(dyn_vpq_init(&f->q, dim, metric, m) == DYN_VPQ_OK, "init dim %u m %u", dim, m);
    for (i = 0; i < ns; i++)
        FK_CHECK(dyn_vpq_prepare(&f->q, f->raw + (size_t)i * dim, f->x + (size_t)i * dim) == DYN_VPQ_OK, "prepare row %u", i);
    rc = dyn_vpq_train(&f->q, &t, f->x, ns);
    FK_CHECK(rc == DYN_VPQ_OK, "train rc %d (dim %u m %u nlist %u ns %u metric %u)", rc, dim, m, nlist, ns, metric);
    for (i = 0; metric == DYN_VEC_COSINE && i < ns; i++)
        vpq_ref_normalize(f->raw + (size_t)i * dim, dim);
    FK_CHECK(!memcmp(f->raw, f->x, (size_t)ns * dim * sizeof(float)), "prepared rows differ from the model, or train wrote to them (metric %u)", metric);
    vpq_ref_train(&f->ref, dim, metric, f->q.m, &t, f->raw, ns);
}

static void fix_free(fix_t* f)
{
    dyn_vpq_free(&f->q);
    vpq_ref_free(&f->ref);
    free(f->x);
    free(f->raw);
}

static float* queries(fk_rng_t* r, const dyn_vpq_t* q, uint32_t n, int kind)
{
    float* x = xm((size_t)n * q->dim * sizeof(float));
    uint32_t i;
    gen(r, x, (size_t)n * q->dim, kind);
    if (q->metric == DYN_VEC_COSINE)
        no_zero_rows(x, n, q->dim);
    for (i = 0; i < n; i++)
        FK_CHECK(dyn_vpq_prepare(q, x + (size_t)i * q->dim, x + (size_t)i * q->dim) == DYN_VPQ_OK, "prepare query");
    return x;
}

static void check_encode(const fix_t* f, const float* x, uint32_t n, unsigned threads)
{
    const dyn_vpq_t* q = &f->q;
    uint32_t* lists = xm((size_t)n * sizeof(uint32_t));
    uint8_t* codes = xm((size_t)n * q->m);
    uint8_t* want = xm(q->m);
    uint32_t i, badl = 0, badc = 0;
    int rc = dyn_vpq_encode(q, x, n, lists, codes, threads, NULL, NULL);
    FK_CHECK(rc == DYN_VPQ_OK, "encode rc %d", rc);
    for (i = 0; !rc && i < n; i++) {
        const float* v = x + (size_t)i * q->dim;
        uint32_t list = vpq_ref_list(&f->ref, v);
        vpq_ref_code(&f->ref, v, list, want);
        badl += lists[i] != list;
        badc += lists[i] == list && memcmp(want, codes + (size_t)i * q->m, q->m) != 0;
    }
    FK_CHECK(!badl && !badc, "encode: %u lists, %u codes of %u differ from brute force (dim %u m %u nlist %u metric %u)",
        badl, badc, n, q->dim, q->m, q->nlist, q->metric);
    free(lists);
    free(codes);
    free(want);
}

static void check_adc(const fix_t* f, fk_rng_t* r, const float* x, uint32_t n)
{
    const dyn_vpq_t* q = &f->q;
    uint32_t dim = q->dim, i, j, k;
    float* lut = xm((size_t)q->m * 256 * sizeof(float));
    float* tmp = xm((size_t)dim * sizeof(float));
    float* dec = xm((size_t)dim * sizeof(float));
    float* want = xm((size_t)dim * sizeof(float));
    uint8_t* code = xm(q->m);
    for (i = 0; i < n; i++) {
        const float* v = x + (size_t)i * dim;
        uint32_t list = fk_below(r, q->nlist);
        double bias = dyn_vpq_lut(q, v, list, tmp, lut);
        for (k = 0; k < 8; k++) {
            double got, exact = 0, scale = 0, ref;
            for (j = 0; j < q->m; j++)
                code[j] = (uint8_t)(k == 0 ? 0 : k == 1 ? 255 : fk_next(r));
            got = dyn_vpq_adc(lut, q->m, code, bias);
            ref = vpq_ref_adc(&f->ref, v, list, code);
            FK_CHECK(!memcmp(&got, &ref, sizeof got), "adc %a differs from the model %a (dim %u m %u metric %u)", got, ref, dim, q->m, q->metric);
            dyn_vpq_decode(q, list, code, dec);
            vpq_ref_decode(&f->ref, list, code, want);
            FK_CHECK(!memcmp(dec, want, (size_t)dim * sizeof(float)), "decode differs from the model (dim %u m %u)", dim, q->m);
            for (j = 0; j < dim; j++) {
                double a = (double)v[j], b = (double)dec[j], c = (double)f->ref.cent[(size_t)list * dim + j];
                if (q->metric == DYN_VEC_L2) {
                    exact += (a - b) * (a - b);
                    scale += a * a + c * c;
                } else {
                    exact -= a * b;
                    scale += fabs(a) * (fabs(c) + fabs(b - c));
                }
            }
            if (q->metric == DYN_VEC_L2)
                scale = exact + 0.1 * sqrt(exact * scale) + 1e-8 * scale;
            if (q->metric == DYN_VEC_COSINE) {
                exact += 1.0;
                scale += 1.0;
            }
            FK_CHECK(fabs(got - exact) <= 1e-5 * scale + 1e-36, "adc %.12g, distance to the decoded vector %.12g (dim %u m %u metric %u list %u)",
                got, exact, dim, q->m, q->metric, list);
        }
    }
    free(lut);
    free(tmp);
    free(dec);
    free(want);
    free(code);
}

static void test_dims(void)
{
    fk_rng_t r = fk_stream("dims");
    const uint32_t dims[] = { 1, 3, 70 };
    uint32_t di, mi, metric;
    for (di = 0; di < 3; di++)
        for (mi = 0; mi < 3; mi++)
            for (metric = 0; metric < 3; metric++) {
                uint32_t dim = dims[di], m = mi == 0 ? 1 : mi == 1 ? dim : 0, nlist = mi == 1 ? 33 : mi == 2 ? 4 : 1;
                fix_t f;
                float* x;
                fix_make(&f, &r, dim, metric, m, nlist, 264, 0, 2, 2, 1);
                FK_CHECK(f.q.m == (m ? m : (dim + 3) / 4), "default m for dim %u is %u", dim, f.q.m);
                FK_CHECK(vpq_ref_same_model(&f.ref, &f.q), "model bytes differ (dim %u m %u nlist %u metric %u)", dim, f.q.m, nlist, metric);
                x = queries(&r, &f.q, 64, 0);
                check_encode(&f, x, 64, 1);
                check_encode(&f, f.x, 64, 1);
                check_adc(&f, &r, x, 4);
                free(x);
                fix_free(&f);
            }
}

static void test_model(void)
{
    fk_rng_t r = fk_stream("model");
    uint32_t it;
    for (it = 0; it < fk_iters(24); it++) {
        uint32_t dim = 1 + fk_below(&r, 12), metric = fk_below(&r, 3), m = 1 + fk_below(&r, dim);
        uint32_t nlist = 1 + fk_below(&r, 40), ns = 256 + fk_below(&r, 200), n = 1 + fk_below(&r, 200);
        int kind = (int)fk_below(&r, 5), def = it % 20 == 19;
        fix_t f;
        float* x;
        fix_make(&f, &r, dim, metric, m, nlist, ns, kind, def ? 0 : 1 + fk_below(&r, 3), def ? 0 : 1 + fk_below(&r, 3), 1 + fk_below(&r, 3));
        FK_CHECK(vpq_ref_same_model(&f.ref, &f.q), "model bytes differ: dim %u m %u nlist %u ns %u metric %u kind %d", dim, m, nlist, ns, metric, kind);
        x = queries(&r, &f.q, n, kind);
        check_encode(&f, x, n, 1 + fk_below(&r, 3));
        check_adc(&f, &r, x, n < 3 ? n : 3);
        free(x);
        fix_free(&f);
    }
}

static void test_encode_is_brute_force(void)
{
    fk_rng_t r = fk_stream("encode");
    uint32_t metric, dim;
    for (metric = 0; metric < 3; metric++)
        for (dim = 5; dim <= 36; dim += 31) {
            fix_t f;
            float* x;
            fix_make(&f, &r, dim, metric, 2 + dim / 9, 70, 320, 1, 3, 3, 1);
            x = queries(&r, &f.q, 300, 1);
            check_encode(&f, x, 300, 1);
            check_encode(&f, x, 300, 4);
            check_encode(&f, f.x, f.ns, 3);
            free(x);
            fix_free(&f);
        }
}

static void test_adc_is_decoded_distance(void)
{
    fk_rng_t r = fk_stream("adc");
    uint32_t it;
    for (it = 0; it < fk_iters(7); it++) {
        uint32_t dim = 1 + fk_below(&r, 96), metric = it % 3, m = 1 + fk_below(&r, dim < 24 ? dim : 24);
        fix_t f;
        float* x;
        fix_make(&f, &r, dim, metric, m, 1 + fk_below(&r, 20), 260, 0, 2, 2, 1);
        x = queries(&r, &f.q, 40, 0);
        check_adc(&f, &r, x, 40);
        check_adc(&f, &r, f.x, 20);
        free(x);
        fix_free(&f);
    }
}

static void test_defaults(void)
{
    const struct {
        uint32_t n, nlist;
    } nl[] = { { 1, 1 }, { 38, 1 }, { 78, 2 }, { 256, 6 }, { 10000, 256 }, { 10100, 258 }, { 1000000, 4000 }, { 1u << 20, 4096 },
        { 100000000u, 40000 }, { DYN_VKM_MAX_N, 65536 } };
    uint32_t i;
    fk_case = "defaults";
    for (i = 0; i < sizeof nl / sizeof nl[0]; i++)
        FK_CHECK(dyn_vpq_default_nlist(nl[i].n) == nl[i].nlist, "default nlist(%u) = %u, want %u", nl[i].n, dyn_vpq_default_nlist(nl[i].n), nl[i].nlist);
    FK_CHECK(dyn_vpq_default_m(1) == 1 && dyn_vpq_default_m(4) == 1 && dyn_vpq_default_m(5) == 2 && dyn_vpq_default_m(70) == 18
            && dyn_vpq_default_m(128) == 32 && dyn_vpq_default_m(65536) == 16384,
        "default m");
    FK_CHECK(dyn_vpq_min_rows(1) == 256 && dyn_vpq_min_rows(256) == 256 && dyn_vpq_min_rows(257) == 257, "min rows");
    FK_CHECK(dyn_vpq_sample_size(100, 6) == 100, "sample of a small set is the set");
    FK_CHECK(dyn_vpq_sample_size(1u << 20, 6) == 65536, "sample floor");
    FK_CHECK(dyn_vpq_sample_size(1u << 20, 4096) == 262144, "64 rows per list");
    FK_CHECK(dyn_vpq_sample_size(DYN_VKM_MAX_N, 65536) == 4194304u, "largest sample");
}

static void test_sample_rows(void)
{
    fk_rng_t r = fk_stream("sample");
    uint32_t it, i, hits[50] = { 0 };
    for (it = 0; it < fk_iters(300); it++) {
        uint32_t n = 1 + fk_below(&r, 3000), ns = it % 7 == 0 ? n : fk_below(&r, n + 1);
        uint32_t *a = xm(((size_t)ns + 1) * sizeof(uint32_t)), *b = xm(((size_t)ns + 1) * sizeof(uint32_t));
        uint32_t* c = xm(((size_t)ns + 1) * sizeof(uint32_t));
        uint64_t seed = fk_next(&r);
        uint32_t bad = 0;
        a[ns] = 0xABABABABu;
        dyn_vpq_sample_rows(n, ns, seed, a);
        dyn_vpq_sample_rows(n, ns, seed, b);
        vpq_ref_sample(n, ns, seed, c);
        FK_CHECK(a[ns] == 0xABABABABu, "sample wrote past %u rows", ns);
        for (i = 0; i < ns; i++)
            bad |= a[i] >= n || (i && a[i] <= a[i - 1]) || (ns == n && a[i] != i);
        FK_CHECK(!bad, "sample of %u from %u is not ascending and distinct", ns, n);
        FK_CHECK(!ns || (!memcmp(a, b, ns * sizeof(uint32_t)) && !memcmp(a, c, ns * sizeof(uint32_t))), "sample is not deterministic or not the model's");
        free(a);
        free(b);
        free(c);
    }
    for (it = 0; it < 4000; it++) {
        uint32_t rows[10];
        dyn_vpq_sample_rows(50, 10, fk_next(&r), rows);
        for (i = 0; i < 10; i++)
            hits[rows[i] % 50]++;
    }
    for (i = 0; i < 50; i++)
        FK_CHECK(hits[i] > 600 && hits[i] < 1000, "row %u sampled %u times of 4000, expected about 800", i, hits[i]);
}

static void test_prepare_and_limits(void)
{
    dyn_vpq_t q, z;
    float x[8], out[8];
    const float bad[] = { (float)NAN, (float)INFINITY, -(float)INFINITY };
    uint32_t metric, i, j;
    fk_case = "prepare";
    memset(&z, 0, sizeof z);
    FK_CHECK(dyn_vpq_init(NULL, 8, 0, 0) == DYN_VPQ_EARG, "init NULL");
    FK_CHECK(dyn_vpq_init(&q, 0, 0, 0) == DYN_VPQ_EARG, "dim 0");
    FK_CHECK(dyn_vpq_init(&q, DYN_VKM_MAX_DIM + 1, 0, 0) == DYN_VPQ_EARG, "dim max+1");
    FK_CHECK(dyn_vpq_init(&q, 8, DYN_VEC_IP + 1, 0) == DYN_VPQ_EARG, "unknown metric");
    FK_CHECK(dyn_vpq_init(&q, 8, 0, 9) == DYN_VPQ_EARG, "m = dim+1");
    FK_CHECK(!memcmp(&q, &z, sizeof q), "refused init left fields set");
    FK_CHECK(dyn_vpq_init(&q, 1, 0, 0) == DYN_VPQ_OK && q.m == 1 && !q.cent, "dim 1");
    dyn_vpq_free(&q);
    FK_CHECK(dyn_vpq_init(&q, DYN_VKM_MAX_DIM, 0, DYN_VKM_MAX_DIM) == DYN_VPQ_OK && q.m == DYN_VKM_MAX_DIM, "dim and m at their limit");
    dyn_vpq_free(&q);
    for (metric = 0; metric < 3; metric++) {
        int cos = metric == DYN_VEC_COSINE;
        FK_CHECK(dyn_vpq_init(&q, 8, metric, 8) == DYN_VPQ_OK && q.m == 8, "m = dim");
        for (i = 0; i < 3; i++)
            for (j = 0; j < 8; j += 7) {
                uint32_t t;
                for (t = 0; t < 8; t++)
                    x[t] = 1.0f;
                x[j] = bad[i];
                FK_CHECK(dyn_vpq_prepare(&q, x, out) == DYN_VPQ_ERANGE, "non-finite accepted (metric %u)", metric);
            }
        for (j = 0; j < 8; j++)
            x[j] = (float)j - 3.0f;
        x[5] = 1e16f;
        x[6] = -1e16f;
        FK_CHECK(dyn_vpq_prepare(&q, x, out) == DYN_VPQ_OK, "1e16 refused (metric %u)", metric);
        FK_CHECK(cos || !memcmp(x, out, sizeof x), "l2/ip prepare changed the vector");
        x[5] = 1.001e16f;
        FK_CHECK(dyn_vpq_prepare(&q, x, out) == (cos ? DYN_VPQ_OK : DYN_VPQ_ERANGE), "above 1e16 (metric %u)", metric);
        x[5] = 1.0f;
        x[6] = -1.001e16f;
        FK_CHECK(dyn_vpq_prepare(&q, x, out) == (cos ? DYN_VPQ_OK : DYN_VPQ_ERANGE), "below -1e16 (metric %u)", metric);
        memset(x, 0, sizeof x);
        FK_CHECK(dyn_vpq_prepare(&q, x, out) == (cos ? DYN_VPQ_EZERO : DYN_VPQ_OK), "zero vector (metric %u)", metric);
        x[3] = 1e-45f;
        x[4] = 0;
        FK_CHECK(dyn_vpq_prepare(&q, x, out) == DYN_VPQ_OK && (!cos || out[3] == 1.0f), "smallest subnormal (metric %u)", metric);
        for (j = 0; j < 8; j++)
            x[j] = 3e38f;
        FK_CHECK(dyn_vpq_prepare(&q, x, x) == (cos ? DYN_VPQ_OK : DYN_VPQ_ERANGE), "FLT_MAX-sized input in place");
        if (cos) {
            double s = 0;
            for (j = 0; j < 8; j++)
                s += (double)x[j] * (double)x[j];
            FK_CHECK(fabs(s - 1.0) < 1e-6, "cosine did not normalize in place (norm^2 %g)", s);
        }
        dyn_vpq_free(&q);
    }
}

typedef struct {
    int calls, stop_at;
} poll_t;

static int poll_fn(void* ud)
{
    poll_t* s = ud;
    return ++s->calls == s->stop_at;
}

static void test_too_few_rows_and_args(void)
{
    fk_rng_t r = fk_stream("rows");
    const uint32_t nlists[] = { 1, 4, 256, 300 };
    dyn_vpq_t q, before;
    float* x = xm(65536 * sizeof(float));
    dyn_vpq_train_t t;
    poll_t s;
    uint32_t i;
    gen(&r, x, 65536, 0);
    for (i = 0; i < 4; i++) {
        uint32_t need = nlists[i] > 256 ? nlists[i] : 256;
        FK_CHECK(dyn_vpq_init(&q, 2, 0, 1) == DYN_VPQ_OK, "init");
        before = q;
        t = tparams(nlists[i], 1, 1, 1, 1);
        FK_CHECK(dyn_vpq_train(&q, &t, x, need - 1) == DYN_VPQ_EARG, "nlist %u trained on %u rows", nlists[i], need - 1);
        FK_CHECK(!memcmp(&q, &before, sizeof q), "refused train changed the state");
        dyn_vpq_free(&q);
        FK_CHECK(dyn_vpq_init(&q, 2, 0, 1) == DYN_VPQ_OK, "init");
        s.calls = 0;
        s.stop_at = 1;
        t.poll = poll_fn;
        t.ud = &s;
        FK_CHECK(dyn_vpq_train(&q, &t, x, need - 1) == DYN_VPQ_EARG && !s.calls, "too few rows were refused only after work (nlist %u, %d polls)", nlists[i], s.calls);
        t.poll = NULL;
        dyn_vpq_free(&q);
        FK_CHECK(dyn_vpq_init(&q, 2, 0, 1) == DYN_VPQ_OK, "init");
        FK_CHECK(dyn_vpq_train(&q, &t, x, need) == DYN_VPQ_OK && q.nlist == nlists[i], "nlist %u refused %u rows", nlists[i], need);
        dyn_vpq_free(&q);
    }
    FK_CHECK(dyn_vpq_init(&q, 1, 0, 1) == DYN_VPQ_OK, "init");
    before = q;
    t = tparams(0, 1, 1, 1, 1);
    FK_CHECK(dyn_vpq_train(&q, &t, x, 1000) == DYN_VPQ_EARG, "nlist 0");
    t.nlist = DYN_VPQ_MAX_NLIST + 1;
    FK_CHECK(dyn_vpq_train(&q, &t, x, 70000) == DYN_VPQ_EARG, "nlist max+1");
    t.nlist = 1;
    FK_CHECK(dyn_vpq_train(&q, &t, x, DYN_VKM_MAX_N + 1u) == DYN_VPQ_EARG, "too many rows");
    FK_CHECK(dyn_vpq_train(&q, &t, x, 0) == DYN_VPQ_EARG, "no rows");
    FK_CHECK(dyn_vpq_train(NULL, &t, x, 300) == DYN_VPQ_EARG && dyn_vpq_train(&q, NULL, x, 300) == DYN_VPQ_EARG
            && dyn_vpq_train(&q, &t, NULL, 300) == DYN_VPQ_EARG,
        "NULL arguments");
    FK_CHECK(!memcmp(&q, &before, sizeof q), "refused train changed the state");
    s.calls = 0;
    s.stop_at = 1;
    t = tparams(DYN_VPQ_MAX_NLIST, 1, 1, 1, 1);
    t.poll = poll_fn;
    t.ud = &s;
    FK_CHECK(dyn_vpq_train(&q, &t, x, 65536) == DYN_VPQ_EINTR, "nlist at its limit was refused");
    FK_CHECK(!memcmp(&q, &before, sizeof q), "interrupted train changed the state");
    free(x);
    x = xm((size_t)DYN_VKM_MAX_DIM * 256 * sizeof(float));
    gen(&r, x, (size_t)DYN_VKM_MAX_DIM * 256, 0);
    FK_CHECK(dyn_vpq_init(&q, DYN_VKM_MAX_DIM, 0, 0) == DYN_VPQ_OK, "init max dim");
    before = q;
    s.calls = 0;
    t.nlist = 1;
    FK_CHECK(dyn_vpq_train(&q, &t, x, 256) == DYN_VPQ_EINTR, "dim at its limit was refused");
    FK_CHECK(!memcmp(&q, &before, sizeof q), "interrupted train changed the state");
    free(x);
}

static void test_failed_train_untouched(void)
{
    fk_rng_t r = fk_stream("failed");
    enum { N = 320, D = 7, NL = 9 };
    float raw[N * D], x[N * D], keep[N * D];
    dyn_vpq_t q, before;
    fix_t good;
    dyn_vpq_train_t t = tparams(NL, 2, 2, 0, 1);
    uint32_t metric, seen_oom, polls;
    long n;
    for (metric = 0; metric < 3; metric++) {
        int rc;
        gen(&r, raw, N * D, 0);
        t.seed = fk_next(&r);
        FK_CHECK(dyn_vpq_init(&q, D, metric, 3) == DYN_VPQ_OK, "init");
        before = q;
        for (n = 0; n < N; n++)
            FK_CHECK(dyn_vpq_prepare(&q, raw + n * D, x + n * D) == DYN_VPQ_OK, "prepare");
        memcpy(keep, x, sizeof x);
        seen_oom = 0;
        for (n = 1; n < 200; n++) {
            FK_CHECK(!memcmp(keep, x, sizeof x), "train wrote to its rows");
            oom_calls = 0;
            oom_at = n;
            rc = dyn_vpq_train(&q, &t, x, N);
            oom_at = 0;
            if (rc == DYN_VPQ_OK)
                break;
            seen_oom++;
            FK_CHECK(rc == DYN_VPQ_ENOMEM, "allocation %ld refused: rc %d", n, rc);
            FK_CHECK(!memcmp(&q, &before, sizeof q), "allocation %ld refused: state changed", n);
            if (q.cent)
                dyn_vpq_free(&q);
        }
        FK_CHECK(seen_oom >= 7 + 6 * 4, "only %u allocations were refused", seen_oom);
        dyn_vpq_free(&q);
        FK_CHECK(dyn_vpq_init(&q, D, metric, 3) == DYN_VPQ_OK, "init");
        for (polls = 1; polls < 200; polls++) {
            poll_t s = { 0, 0 };
            s.stop_at = (int)polls;
            FK_CHECK(!memcmp(keep, x, sizeof x), "train wrote to its rows");
            t.poll = poll_fn;
            t.ud = &s;
            rc = dyn_vpq_train(&q, &t, x, N);
            t.poll = NULL;
            if (rc == DYN_VPQ_OK)
                break;
            FK_CHECK(rc == DYN_VPQ_EINTR && s.calls == (int)polls, "poll %u: rc %d after %d calls", polls, rc, s.calls);
            FK_CHECK(!memcmp(&q, &before, sizeof q), "interrupted at poll %u: state changed", polls);
            if (q.cent)
                dyn_vpq_free(&q);
        }
        FK_CHECK(polls > 8, "only %u polls in a whole training", polls - 1);
        dyn_vpq_free(&q);
        FK_CHECK(dyn_vpq_init(&q, D, metric, 3) == DYN_VPQ_OK, "init");
        FK_CHECK(!memcmp(keep, x, sizeof x), "train wrote to its rows");
        x[(N - 1) * D + 2] = (float)NAN;
        FK_CHECK(dyn_vpq_train(&q, &t, x, N) == DYN_VPQ_ERANGE, "NaN in the last row");
        FK_CHECK(!memcmp(&q, &before, sizeof q), "ERANGE changed the state");
        x[(N - 1) * D + 2] = -1.001e16f;
        FK_CHECK(dyn_vpq_train(&q, &t, x, N) == DYN_VPQ_ERANGE, "a value above 1e16 in the last row");
        FK_CHECK(!memcmp(&q, &before, sizeof q), "ERANGE changed the state");
        memcpy(x, keep, sizeof x);
        memset(&good, 0, sizeof good);
        FK_CHECK(!memcmp(keep, x, sizeof x), "train wrote to its rows");
        oom_calls = 0;
        oom_at = 3;
        FK_CHECK(dyn_vpq_train(&q, &t, x, N) == DYN_VPQ_ENOMEM, "refused allocation");
        oom_at = 0;
        FK_CHECK(!memcmp(keep, x, sizeof x), "train wrote to its rows");
        FK_CHECK(dyn_vpq_train(&q, &t, x, N) == DYN_VPQ_OK, "retry after a failure");
        vpq_ref_train(&good.ref, D, metric, 3, &t, x, N);
        FK_CHECK(vpq_ref_same_model(&good.ref, &q), "retry after failures differs from a first-time train");
        vpq_ref_free(&good.ref);
        dyn_vpq_free(&q);
    }
}

static void test_second_train_refused(void)
{
    fk_rng_t r = fk_stream("second");
    float x[300 * 4], keep[300 * 4];
    dyn_vpq_t q, before;
    fix_t f;
    dyn_vpq_train_t t = tparams(5, 2, 2, 11, 1);
    fix_make(&f, &r, 4, DYN_VEC_COSINE, 2, 5, 300, 0, 2, 2, 1);
    gen(&r, x, 300 * 4, 0);
    memcpy(keep, x, sizeof x);
    before = f.q;
    FK_CHECK(dyn_vpq_train(&f.q, &t, x, 300) == DYN_VPQ_ETRAINED, "second train accepted");
    FK_CHECK(!memcmp(&f.q, &before, sizeof before) && vpq_ref_same_model(&f.ref, &f.q), "second train changed the model");
    FK_CHECK(!memcmp(keep, x, sizeof x), "second train touched the rows");
    t.nlist = 0;
    FK_CHECK(dyn_vpq_train(&f.q, &t, x, 3) == DYN_VPQ_ETRAINED, "trained is reported before argument errors");
    fix_free(&f);
    FK_CHECK(dyn_vpq_init(&q, 4, 0, 0) == DYN_VPQ_OK, "init");
    {
        uint32_t list;
        uint8_t code;
        FK_CHECK(dyn_vpq_encode(&q, x, 1, &list, &code, 1, NULL, NULL) == DYN_VPQ_EARG, "encode on an untrained model");
    }
    dyn_vpq_free(&q);
}

static void test_encode_errors(void)
{
    fk_rng_t r = fk_stream("encode-errors");
    fix_t f;
    enum { N = 900 };
    float* x;
    uint32_t* lists = xm(N * sizeof(uint32_t));
    uint8_t* codes = xm(N * 2);
    unsigned threads;
    fix_make(&f, &r, 8, DYN_VEC_L2, 2, 40, 300, 0, 2, 2, 1);
    x = queries(&r, &f.q, N, 0);
    FK_CHECK(dyn_vpq_encode(NULL, x, 1, lists, codes, 1, NULL, NULL) == DYN_VPQ_EARG, "NULL model");
    FK_CHECK(dyn_vpq_encode(&f.q, NULL, 1, lists, codes, 1, NULL, NULL) == DYN_VPQ_EARG, "NULL rows");
    FK_CHECK(dyn_vpq_encode(&f.q, x, 1, NULL, codes, 1, NULL, NULL) == DYN_VPQ_EARG, "NULL lists");
    FK_CHECK(dyn_vpq_encode(&f.q, x, 1, lists, NULL, 1, NULL, NULL) == DYN_VPQ_EARG, "NULL codes");
    FK_CHECK(dyn_vpq_encode(&f.q, x, DYN_VKM_MAX_N + 1u, lists, codes, 1, NULL, NULL) == DYN_VPQ_EARG, "too many rows");
    FK_CHECK(dyn_vpq_encode(&f.q, x, 0, lists, codes, 0, NULL, NULL) == DYN_VPQ_OK, "no rows");
    oom_calls = 0;
    oom_at = 1;
    FK_CHECK(dyn_vpq_encode(&f.q, x, N, lists, codes, 1, NULL, NULL) == DYN_VPQ_ENOMEM, "refused scratch");
    oom_at = 0;
    for (threads = 1; threads <= 4; threads += 3) {
        uint64_t per = ((uint64_t)40 + 256) * 8, rows = VPQ_SLAB_WORK / per, slab = threads * rows;
        int slabs = (int)((N + slab - 1) / slab), stop;
        int most = threads == 1 || slab >= N ? slabs : 1 + (int)((N - slab + rows - 1) / rows);
        poll_t s = { 0, 0 };
        FK_CHECK(dyn_vpq_encode(&f.q, x, N, lists, codes, threads, poll_fn, &s) == DYN_VPQ_OK && s.calls >= slabs && s.calls <= most,
            "%d polls, want %d to %d (threads %u)", s.calls, slabs, most, threads);
        for (stop = 1; stop <= slabs; stop++) {
            s.calls = 0;
            s.stop_at = stop;
            FK_CHECK(dyn_vpq_encode(&f.q, x, N, lists, codes, threads, poll_fn, &s) == DYN_VPQ_EINTR && s.calls == stop,
                "poll %d ignored", stop);
        }
        check_encode(&f, x, N, threads);
    }
    {
        uint64_t per = ((uint64_t)40 + 256) * 8, rows = VPQ_SLAB_WORK / per;
        int serial = 1 + (int)((N - 4 * rows + rows - 1) / rows);
        poll_t s = { 0, 0 };
        dyn_par_set_spawn_limit(0);
        FK_CHECK(dyn_vpq_encode(&f.q, x, N, lists, codes, 4, poll_fn, &s) == DYN_VPQ_OK && s.calls == serial,
            "with no helper thread %d polls, want %d: later slabs must be sized for one worker", s.calls, serial);
        dyn_par_set_spawn_limit(-1);
        check_encode(&f, x, N, 4);
    }
    free(lists);
    free(codes);
    free(x);
    fix_free(&f);
}

static void test_threads(void)
{
    fk_rng_t r = fk_stream("threads");
    uint32_t metric;
    for (metric = 0; metric < 3; metric++) {
        enum { N = 400, D = 24, NL = 40 };
        float *raw = xm(N * D * sizeof(float)), *x = xm(N * D * sizeof(float));
        uint32_t *l1 = xm(N * sizeof(uint32_t)), *l2 = xm(N * sizeof(uint32_t));
        uint8_t *c1 = xm(N * 6), *c2 = xm(N * 6);
        dyn_vpq_t a, b;
        dyn_vpq_train_t t = tparams(NL, 3, 3, fk_next(&r), 1);
        dyn_par_stats_t st0, st1;
        unsigned th;
        gen(&r, raw, N * D, 0);
        FK_CHECK(dyn_vpq_init(&a, D, metric, 6) == DYN_VPQ_OK, "init");
        memcpy(x, raw, N * D * sizeof(float));
        FK_CHECK(dyn_vpq_train(&a, &t, x, N) == DYN_VPQ_OK, "train");
        FK_CHECK(dyn_vpq_encode(&a, x, N, l1, c1, 1, NULL, NULL) == DYN_VPQ_OK, "encode");
        for (th = 0; th <= 5; th += th < 2 ? 2 : 3) {
            t.threads = th;
            FK_CHECK(dyn_vpq_init(&b, D, metric, 6) == DYN_VPQ_OK, "init");
            memcpy(x, raw, N * D * sizeof(float));
            dyn_par_stats(&st0);
            FK_CHECK(dyn_vpq_train(&b, &t, x, N) == DYN_VPQ_OK, "train %u", th);
            FK_CHECK(!memcmp(a.cent, b.cent, 64 * D * sizeof(float)) && !memcmp(a.books, b.books, 256 * D * sizeof(float)), "threads %u changed the model", th);
            FK_CHECK(dyn_vpq_encode(&b, x, N, l2, c2, th, NULL, NULL) == DYN_VPQ_OK, "encode %u", th);
            FK_CHECK(!memcmp(l1, l2, N * sizeof(uint32_t)) && !memcmp(c1, c2, N * 6), "threads %u changed the codes", th);
            dyn_par_stats(&st1);
            FK_CHECK(th < 2 || !st1.budget || st1.spawn_failures > st0.spawn_failures || st1.spawned > st0.spawned, "no helper ran: nothing was compared");
            dyn_vpq_free(&b);
        }
        t.threads = 1;
        t.seed++;
        FK_CHECK(dyn_vpq_init(&b, D, metric, 6) == DYN_VPQ_OK, "init");
        memcpy(x, raw, N * D * sizeof(float));
        FK_CHECK(dyn_vpq_train(&b, &t, x, N) == DYN_VPQ_OK, "train");
        FK_CHECK(memcmp(a.books, b.books, 256 * D * sizeof(float)) != 0, "the seed has no effect");
        dyn_vpq_free(&b);
        dyn_vpq_free(&a);
        free(raw);
        free(x);
        free(l1);
        free(l2);
        free(c1);
        free(c2);
    }
}

static void test_large_subsample(void)
{
    fk_rng_t r = fk_stream("subsample");
    uint32_t ns = DYN_VPQ_SUBSAMPLE + 500;
    fix_t f;
    fix_make(&f, &r, 2, DYN_VEC_L2, 1, 3, ns, 0, 1, 1, 0);
    FK_CHECK(vpq_ref_same_model(&f.ref, &f.q), "model bytes differ when PQ trains on a subsample of the rows");
    fix_free(&f);
}

static void check_finite_use(const dyn_vpq_t* q, const float* x, uint32_t n)
{
    float* lut = xm((size_t)q->m * 256 * sizeof(float));
    float* tmp = xm((size_t)q->dim * sizeof(float));
    uint32_t* lists = xm((size_t)n * sizeof(uint32_t));
    uint8_t* codes = xm((size_t)n * q->m);
    uint32_t i, k, bad = 0;
    FK_CHECK(dyn_vpq_encode(q, x, n, lists, codes, 1, NULL, NULL) == DYN_VPQ_OK, "encode at the limit");
    for (i = 0; i < n; i++) {
        const float* v = x + (size_t)i * q->dim;
        double bias = dyn_vpq_lut(q, v, lists[i], tmp, lut);
        for (k = 0; k < q->m * 256; k++)
            bad += !isfinite(lut[k]);
        bad += !isfinite(dyn_vpq_adc(lut, q->m, codes + (size_t)i * q->m, bias));
        dyn_vpq_decode(q, lists[i], codes + (size_t)i * q->m, tmp);
        for (k = 0; k < q->dim; k++)
            bad += !isfinite(tmp[k]);
    }
    FK_CHECK(!bad, "%u non-finite values at the limit (dim %u m %u metric %u)", bad, q->dim, q->m, q->metric);
    free(lut);
    free(tmp);
    free(lists);
    free(codes);
}

static void test_extremes(void)
{
    fk_rng_t r = fk_stream("extremes");
    uint32_t metric, round, i;
    for (metric = 0; metric < 3; metric++)
        for (round = 0; round < 2; round++) {
            fix_t f;
            float* x;
            fix_make(&f, &r, 16, metric, round ? 3 : 1, round ? 1 : 7, 300, 4, 3, 3, 1);
            FK_CHECK(vpq_ref_same_model(&f.ref, &f.q), "model bytes differ at the value limit (metric %u)", metric);
            for (i = 0; i < 16 * 256; i++)
                FK_CHECK(fabsf(f.q.books[i]) <= 2.0f * DYN_VKM_MAX_ABS, "codeword cell %u out of range: %a", i, (double)f.q.books[i]);
            x = queries(&r, &f.q, 50, 4);
            check_finite_use(&f.q, x, 50);
            check_encode(&f, x, 50, 1);
            free(x);
            fix_free(&f);
        }
    {
        dyn_vpq_t q;
        float* x = xm((size_t)DYN_VKM_MAX_DIM * sizeof(float));
        FK_CHECK(dyn_vpq_init(&q, DYN_VKM_MAX_DIM, DYN_VEC_L2, 1) == DYN_VPQ_OK, "init");
        q.nlist = 1;
        q.cent = xm((size_t)32 * DYN_VKM_MAX_DIM * sizeof(float));
        q.books = xm((size_t)256 * DYN_VKM_MAX_DIM * sizeof(float));
        for (i = 0; i < 32 * DYN_VKM_MAX_DIM; i++)
            q.cent[i] = -DYN_VKM_MAX_ABS;
        for (i = 0; i < 256 * DYN_VKM_MAX_DIM; i++)
            q.books[i] = -2.0f * DYN_VKM_MAX_ABS;
        for (i = 0; i < DYN_VKM_MAX_DIM; i++)
            x[i] = DYN_VKM_MAX_ABS;
        check_finite_use(&q, x, 1);
        q.metric = DYN_VEC_IP;
        check_finite_use(&q, x, 1);
        dyn_vpq_free(&q);
        free(x);
    }
}

static void test_padded_lists_never_win(void)
{
    fk_rng_t r = fk_stream("padded");
    enum { N = 400, D = 6 };
    float x[N * D], zero[D * 3];
    uint32_t metric, i, nlist;
    for (metric = 0; metric < 3; metric += 2)
        for (nlist = 1; nlist <= 65; nlist += 16) {
            dyn_vpq_t q;
            dyn_vpq_train_t t = tparams(nlist, 2, 2, 3, 1);
            uint32_t lists[3];
            uint8_t codes[3 * 2];
            for (i = 0; i < N * D; i++)
                x[i] = 100.0f + unit_rand(&r);
            FK_CHECK(dyn_vpq_init(&q, D, metric, 2) == DYN_VPQ_OK, "init");
            FK_CHECK(dyn_vpq_train(&q, &t, x, N) == DYN_VPQ_OK, "train");
            memset(zero, 0, sizeof zero);
            for (i = D; i < D * 3; i++)
                zero[i] = i < D * 2 ? -1.0f : -1000.0f;
            FK_CHECK(dyn_vpq_encode(&q, zero, 3, lists, codes, 1, NULL, NULL) == DYN_VPQ_OK, "encode");
            for (i = 0; i < 3; i++)
                FK_CHECK(lists[i] < nlist, "row %u went to padded list %u of %u (metric %u)", i, lists[i], nlist, metric);
            dyn_vpq_free(&q);
        }
}

static void test_ties(void)
{
    enum { N = 300, D = 4 };
    float x[N * D], v[D];
    uint32_t i, list;
    uint8_t code[2];
    dyn_vpq_t q;
    dyn_vpq_train_t t = tparams(40, 2, 2, 9, 1);
    fk_case = "ties";
    for (i = 0; i < N * D; i++)
        x[i] = 0.25f;
    FK_CHECK(dyn_vpq_init(&q, D, DYN_VEC_L2, 2) == DYN_VPQ_OK, "init");
    FK_CHECK(dyn_vpq_train(&q, &t, x, N) == DYN_VPQ_OK, "train on identical rows");
    for (i = 0; i < 40 * D; i++)
        q.cent[(size_t)(i / D / 32) * 32 * D + (size_t)(i % D) * 32 + i / D % 32] = 0.5f;
    for (i = 0; i < 256 * D; i++)
        q.books[i] = 0.25f;
    for (i = 0; i < D; i++)
        v[i] = 1.0f;
    FK_CHECK(dyn_vpq_encode(&q, v, 1, &list, code, 1, NULL, NULL) == DYN_VPQ_OK, "encode");
    FK_CHECK(list == 0 && code[0] == 0 && code[1] == 0, "ties did not go to the lowest index: list %u codes %u %u", list, code[0], code[1]);
    for (i = 0; i < 40 * D; i++)
        q.cent[(size_t)(i / D / 32) * 32 * D + (size_t)(i % D) * 32 + i / D % 32] = i / D == 9 || i / D == 36 ? 0.5f : 5.0f;
    for (i = 0; i < 256 * D; i++) {
        uint32_t cell = i % (256 * 2), word = cell / 2;
        q.books[(size_t)(i / (256 * 2)) * 512 + (size_t)(word / 32) * 64 + (size_t)(cell % 2) * 32 + word % 32] = word == 9 || word == 36 ? 0.5f : 5.0f;
    }
    FK_CHECK(dyn_vpq_encode(&q, v, 1, &list, code, 1, NULL, NULL) == DYN_VPQ_OK, "encode");
    FK_CHECK(list == 9 && code[0] == 9 && code[1] == 9, "a tie across blocks went to list %u codes %u %u, want 9", list, code[0], code[1]);
    dyn_vpq_free(&q);
}

int main(void)
{
    fk_init("test_veck_pq");
    if (fk_only("defaults"))
        test_defaults();
    if (fk_only("sample"))
        test_sample_rows();
    if (fk_only("prepare"))
        test_prepare_and_limits();
    if (fk_only("rows"))
        test_too_few_rows_and_args();
    if (fk_only("failed"))
        test_failed_train_untouched();
    if (fk_only("second"))
        test_second_train_refused();
    if (fk_only("dims"))
        test_dims();
    if (fk_only("encode"))
        test_encode_is_brute_force();
    if (fk_only("adc"))
        test_adc_is_decoded_distance();
    if (fk_only("model"))
        test_model();
    if (fk_only("encode-errors"))
        test_encode_errors();
    if (fk_only("threads"))
        test_threads();
    if (fk_only("subsample"))
        test_large_subsample();
    if (fk_only("extremes"))
        test_extremes();
    if (fk_only("padded"))
        test_padded_lists_never_win();
    if (fk_only("ties"))
        test_ties();
    return fk_done("test_veck_pq");
}
