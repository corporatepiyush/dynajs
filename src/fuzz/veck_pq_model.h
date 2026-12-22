#ifndef VECK_PQ_MODEL_H
#define VECK_PQ_MODEL_H

#if defined(__clang__)
#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#endif
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

#include "veck_model.h"
#include "../core/vec/veck-pq.h"

typedef struct {
    uint32_t dim, metric, m, nlist;
    float* cent;
    float* books;
} vpq_ref_t;

static inline void* vpq_ref_alloc(size_t n)
{
    void* p = calloc(n ? n : 1, 1);
    if (!p)
        abort();
    return p;
}

static inline uint32_t vpq_ref_lo(const vpq_ref_t* r, uint32_t s)
{
    uint64_t at = 0;
    at = (uint64_t)r->dim * s;
    return (uint32_t)(at / r->m);
}

static inline void vpq_ref_normalize(float* x, uint32_t dim)
{
    double s = 0;
    uint32_t j;
    for (j = 0; j < dim; j++)
        s += (double)x[j] * (double)x[j];
    s = 1.0 / sqrt(s);
    for (j = 0; j < dim; j++)
        x[j] = (float)((double)x[j] * s);
}

static inline void vpq_ref_sample(uint32_t n, uint32_t ns, uint64_t seed, uint32_t* rows)
{
    uint64_t rng = seed;
    uint32_t i, need = ns;
    for (i = 0; need; i++)
        if (dyn_splitmix64(&rng) % (n - i) < need) {
            rows[ns - need] = i;
            need--;
        }
}

static inline void vpq_ref_free(vpq_ref_t* r)
{
    free(r->cent);
    free(r->books);
    memset(r, 0, sizeof(*r));
}

static inline void vpq_ref_train(vpq_ref_t* r, uint32_t dim, uint32_t metric, uint32_t m,
    const dyn_vpq_train_t* t, const float* x, uint32_t ns)
{
    uint64_t rng = t->seed;
    uint32_t np = ns < 65536u ? ns : 65536u, s, i, j;
    uint32_t* labels = (uint32_t*)vpq_ref_alloc((size_t)ns * sizeof(uint32_t));
    uint32_t* rows = (uint32_t*)vpq_ref_alloc((size_t)np * sizeof(uint32_t));
    uint32_t* none = (uint32_t*)vpq_ref_alloc((size_t)np * sizeof(uint32_t));
    dyn_vkm_params_t p;
    r->dim = dim;
    r->metric = metric;
    r->m = m;
    r->nlist = t->nlist;
    r->cent = (float*)vpq_ref_alloc((size_t)t->nlist * dim * sizeof(float));
    r->books = (float*)vpq_ref_alloc((size_t)256 * dim * sizeof(float));
    memset(&p, 0, sizeof p);
    p.dim = dim;
    p.k = t->nlist;
    p.niter = t->coarse_niter ? t->coarse_niter : 10;
    p.seed = dyn_splitmix64(&rng);
    p.spherical = metric != DYN_VEC_L2;
    (void)vkm_ref_train(&p, x, NULL, ns, r->cent, labels, NULL);
    vpq_ref_sample(ns, np, dyn_splitmix64(&rng), rows);
    for (s = 0; s < m; s++) {
        uint32_t lo = vpq_ref_lo(r, s), dsub = vpq_ref_lo(r, s + 1) - lo;
        float* sub = (float*)vpq_ref_alloc((size_t)np * dsub * sizeof(float));
        float* words = r->books + (size_t)256 * lo;
        for (i = 0; i < np; i++)
            for (j = 0; j < dsub; j++) {
                float v = x[(size_t)rows[i] * dim + lo + j] - r->cent[(size_t)labels[rows[i]] * dim + lo + j];
                sub[(size_t)i * dsub + j] = v / 2.0f;
            }
        memset(&p, 0, sizeof p);
        p.dim = dsub;
        p.k = 256;
        p.niter = t->pq_niter ? t->pq_niter : 25;
        p.seed = dyn_splitmix64(&rng);
        (void)vkm_ref_train(&p, sub, NULL, np, words, none, NULL);
        for (i = 0; i < 256 * dsub; i++)
            words[i] = words[i] + words[i];
        free(sub);
    }
    free(labels);
    free(rows);
    free(none);
}

static inline uint32_t vpq_ref_list(const vpq_ref_t* r, const float* x)
{
    return vkm_ref_nearest(x, r->cent, r->nlist, r->dim, r->metric != DYN_VEC_L2);
}

static inline void vpq_ref_code(const vpq_ref_t* r, const float* x, uint32_t list, uint8_t* code)
{
    float* res = (float*)vpq_ref_alloc((size_t)r->dim * sizeof(float));
    uint32_t s, j;
    for (j = 0; j < r->dim; j++)
        res[j] = x[j] - r->cent[(size_t)list * r->dim + j];
    for (s = 0; s < r->m; s++) {
        uint32_t lo = vpq_ref_lo(r, s), dsub = vpq_ref_lo(r, s + 1) - lo;
        code[s] = (uint8_t)vkm_ref_nearest(res + lo, r->books + (size_t)256 * lo, 256, dsub, 0);
    }
    free(res);
}

static inline void vpq_ref_decode(const vpq_ref_t* r, uint32_t list, const uint8_t* code, float* out)
{
    uint32_t s, j;
    for (s = 0; s < r->m; s++) {
        uint32_t lo = vpq_ref_lo(r, s), dsub = vpq_ref_lo(r, s + 1) - lo;
        for (j = 0; j < dsub; j++)
            out[lo + j] = r->cent[(size_t)list * r->dim + lo + j] + r->books[(size_t)256 * lo + (size_t)code[s] * dsub + j];
    }
}

static inline double vpq_ref_adc(const vpq_ref_t* r, const float* q, uint32_t list, const uint8_t* code)
{
    float* from = (float*)vpq_ref_alloc((size_t)r->dim * sizeof(float));
    const float* c = r->cent + (size_t)list * r->dim;
    double sum = 0;
    uint32_t s, j;
    int ip = r->metric != DYN_VEC_L2;
    for (j = 0; j < r->dim; j++)
        from[j] = ip ? q[j] : q[j] - c[j];
    if (ip)
        sum = (double)vkm_ref_dist(q, c, r->dim, 1);
    if (r->metric == DYN_VEC_COSINE)
        sum = 1.0 + sum;
    for (s = 0; s < r->m; s++) {
        uint32_t lo = vpq_ref_lo(r, s), dsub = vpq_ref_lo(r, s + 1) - lo;
        sum += (double)vkm_ref_dist(from + lo, r->books + (size_t)256 * lo + (size_t)code[s] * dsub, dsub, ip);
    }
    free(from);
    return sum;
}

static inline int vpq_ref_same_model(const vpq_ref_t* r, const dyn_vpq_t* q)
{
    uint32_t c, s, w, j;
    if (q->nlist != r->nlist || q->m != r->m || q->dim != r->dim || !q->cent || !q->books)
        return 0;
    for (c = 0; c < (r->nlist + 31u) / 32u * 32u; c++)
        for (j = 0; j < r->dim; j++) {
            float got = q->cent[(size_t)(c / 32) * 32 * r->dim + (size_t)j * 32 + c % 32];
            float want = c < r->nlist ? r->cent[(size_t)c * r->dim + j] : 0;
            if (memcmp(&got, &want, sizeof got))
                return 0;
        }
    for (s = 0; s < r->m; s++) {
        uint32_t lo = vpq_ref_lo(r, s), dsub = vpq_ref_lo(r, s + 1) - lo;
        for (w = 0; w < 256; w++)
            for (j = 0; j < dsub; j++) {
                float got = q->books[(size_t)256 * lo + (size_t)(w / 32) * 32 * dsub + (size_t)j * 32 + w % 32];
                if (memcmp(&got, &r->books[(size_t)256 * lo + (size_t)w * dsub + j], sizeof got))
                    return 0;
            }
    }
    return 1;
}

#endif
