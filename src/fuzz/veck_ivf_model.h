#ifndef VECK_IVF_MODEL_H
#define VECK_IVF_MODEL_H

#include "veck_pq_model.h"

typedef struct {
    uint64_t id;
    uint32_t list;
    int live;
    uint8_t* code;
    float* vec;
} vivf_ref_row;

typedef struct {
    vpq_ref_t pq;
    uint32_t factor;
    int rerank, exact;
    vivf_ref_row* rows;
    uint32_t n, cap, live, slots;
} vivf_ref_t;

typedef struct {
    double d;
    uint64_t id;
    uint32_t row;
} vivf_ref_hit;

static inline int vivf_ref_before(const void* a, const void* b)
{
    const vivf_ref_hit* x = (const vivf_ref_hit*)a;
    const vivf_ref_hit* y = (const vivf_ref_hit*)b;
    if (x->d != y->d)
        return x->d < y->d ? -1 : 1;
    return x->id < y->id ? -1 : x->id > y->id ? 1 : 0;
}

static inline void vivf_ref_prepare(uint32_t metric, uint32_t dim, const float* x, float* out)
{
    memcpy(out, x, (size_t)dim * sizeof(float));
    if (metric == DYN_VEC_COSINE)
        vpq_ref_normalize(out, dim);
}

static inline void vivf_ref_train(vivf_ref_t* r, uint32_t dim, uint32_t metric, uint32_t m, uint32_t nlist,
    uint32_t coarse_niter, uint32_t pq_niter, uint64_t index_seed, const float* x, uint32_t n)
{
    uint64_t s = index_seed, seed = dyn_splitmix64(&s), state = seed ^ 0x53616D706C655253ull;
    uint64_t want = (uint64_t)nlist * 64u;
    uint32_t ns, i;
    uint32_t* rows;
    float* sample;
    dyn_vpq_train_t t;
    if (want < 65536u)
        want = 65536u;
    ns = n < want ? n : (uint32_t)want;
    rows = (uint32_t*)vpq_ref_alloc((size_t)ns * sizeof(uint32_t));
    sample = (float*)vpq_ref_alloc((size_t)ns * dim * sizeof(float));
    vpq_ref_sample(n, ns, dyn_splitmix64(&state), rows);
    for (i = 0; i < ns; i++)
        vivf_ref_prepare(metric, dim, x + (size_t)rows[i] * dim, sample + (size_t)i * dim);
    memset(&t, 0, sizeof t);
    t.nlist = nlist;
    t.coarse_niter = coarse_niter;
    t.pq_niter = pq_niter;
    t.seed = seed;
    vpq_ref_train(&r->pq, dim, metric, m, &t, sample, ns);
    free(rows);
    free(sample);
}

static inline void vivf_ref_clear(vivf_ref_t* r)
{
    uint32_t i;
    for (i = 0; i < r->n; i++) {
        free(r->rows[i].code);
        free(r->rows[i].vec);
    }
    free(r->rows);
    r->rows = NULL;
    r->n = r->cap = r->live = r->slots = 0;
}

static inline void vivf_ref_free(vivf_ref_t* r)
{
    vivf_ref_clear(r);
    vpq_ref_free(&r->pq);
}

static inline vivf_ref_row* vivf_ref_find(const vivf_ref_t* r, uint64_t id)
{
    uint32_t i;
    for (i = 0; i < r->n; i++)
        if (r->rows[i].live && r->rows[i].id == id)
            return &r->rows[i];
    return NULL;
}

static inline void vivf_ref_add(vivf_ref_t* r, uint64_t id, const float* x)
{
    vivf_ref_row* w;
    if (r->n == r->cap) {
        r->cap = r->cap ? r->cap * 2 : 64;
        r->rows = (vivf_ref_row*)realloc(r->rows, (size_t)r->cap * sizeof(*r->rows));
        if (!r->rows)
            abort();
    }
    w = &r->rows[r->n++];
    w->id = id;
    w->live = 1;
    if (++r->live > r->slots)
        r->slots = r->live;
    w->vec = (float*)vpq_ref_alloc((size_t)r->pq.dim * sizeof(float));
    w->code = (uint8_t*)vpq_ref_alloc(r->pq.m);
    vivf_ref_prepare(r->pq.metric, r->pq.dim, x, w->vec);
    w->list = vpq_ref_list(&r->pq, w->vec);
    vpq_ref_code(&r->pq, w->vec, w->list, w->code);
}

static inline int vivf_ref_remove(vivf_ref_t* r, uint64_t id)
{
    vivf_ref_row* w = vivf_ref_find(r, id);
    if (!w)
        return 0;
    w->live = 0;
    r->live--;
    return 1;
}

static inline double vivf_ref_exact(uint32_t metric, uint32_t dim, const float* a, const float* b)
{
    double s = 0;
    uint32_t j;
    for (j = 0; j < dim; j++) {
        if (metric == DYN_VEC_L2) {
            double t = (double)a[j] - (double)b[j];
            s += t * t;
        } else {
            s += (double)a[j] * (double)b[j];
        }
    }
    return metric == DYN_VEC_L2 ? s : metric == DYN_VEC_COSINE ? 1.0 - s : -s;
}

static inline uint32_t vivf_ref_search(const vivf_ref_t* r, const float* query, uint32_t k, uint32_t ef,
    uint32_t nprobe, const uint64_t* allowed, uint32_t nallowed, uint64_t* ids, double* dist)
{
    const vpq_ref_t* q = &r->pq;
    float* x = (float*)vpq_ref_alloc((size_t)q->dim * sizeof(float));
    uint8_t* used = (uint8_t*)vpq_ref_alloc(q->nlist);
    vivf_ref_hit* hit = (vivf_ref_hit*)vpq_ref_alloc((size_t)(r->n ? r->n : 1) * sizeof(*hit));
    uint32_t p, i, a, nh = 0, take;
    vivf_ref_prepare(q->metric, q->dim, query, x);
    if (k && allowed && r->exact) {
        uint64_t e = ef > k ? ef : k, live = 0, most;
        for (i = 0; i < r->n; i++)
            live += (uint64_t)r->rows[i].live;
        if (r->rerank) {
            e = ef < 4ull * k ? 4ull * k : ef;
            most = r->slots > e ? r->slots : e;
            e = e * r->factor < most ? e * r->factor : most;
        }
        if (nallowed <= e || nallowed <= live / 16)
            nprobe = q->nlist;
    }
    for (p = 0; k && p < q->nlist && (p < nprobe || nh < k); p++) {
        uint32_t c, best = 0;
        float bd = 0;
        int have = 0;
        for (c = 0; c < q->nlist; c++) {
            float d;
            if (used[c])
                continue;
            d = vkm_ref_dist(x, q->cent + (size_t)c * q->dim, q->dim, q->metric != DYN_VEC_L2);
            if (!have || d < bd) {
                bd = d;
                best = c;
                have = 1;
            }
        }
        used[best] = 1;
        for (i = 0; i < r->n; i++) {
            const vivf_ref_row* w = &r->rows[i];
            if (!w->live || w->list != best)
                continue;
            for (a = 0; allowed && a < nallowed && allowed[a] != w->id; a++)
                ;
            if (allowed && a == nallowed)
                continue;
            hit[nh].d = vpq_ref_adc(q, x, best, w->code);
            hit[nh].id = w->id;
            hit[nh].row = i;
            nh++;
        }
    }
    qsort(hit, nh, sizeof(*hit), vivf_ref_before);
    take = nh;
    if (r->rerank) {
        uint64_t e = ef < 4ull * k ? 4ull * k : ef, pool = e * r->factor, most = r->slots > e ? r->slots : e;
        if (pool > most)
            pool = most;
        if (take > pool)
            take = (uint32_t)pool;
        for (i = 0; i < take; i++)
            hit[i].d = vivf_ref_exact(q->metric, q->dim, x, r->rows[hit[i].row].vec);
        qsort(hit, take, sizeof(*hit), vivf_ref_before);
    }
    if (take > k)
        take = k;
    for (i = 0; i < take; i++) {
        ids[i] = hit[i].id;
        dist[i] = hit[i].d;
    }
    free(x);
    free(used);
    free(hit);
    return take;
}

#endif
