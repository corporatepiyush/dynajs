#include <float.h>
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#if defined(__clang__)
#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#endif
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

#include "veck-pq.h"
#include "veck-kern.h"
#include "../dyn-par.h"
#include "../dyn-prng.h"
#include "../dyn-sat.h"

#define VPQ_WORKERS 64u
#ifndef VPQ_SLAB_WORK
#define VPQ_SLAB_WORK ((uint64_t)1 << 30)
#endif
#define VPQ_CHUNK 256u
#define VPQ_WORKER_WORK ((uint64_t)1 << 21)

typedef struct {
    const dyn_vpq_t* q;
    const float* x;
    uint32_t* lists;
    uint8_t* codes;
    float* scratch;
    uint32_t hi, chunk;
    _Atomic uint32_t next;
} vpq_pass;

typedef struct {
    float *cent_rows, *cent, *books, *sub, *words;
    uint32_t *labels, *rows;
} vpq_mem;

static inline uint32_t vpq_lo(const dyn_vpq_t* q, uint32_t s)
{
    return (uint32_t)((uint64_t)s * q->dim / q->m);
}

static inline const float* vpq_centroid(const dyn_vpq_t* q, uint32_t list)
{
    return q->cent + (size_t)(list - list % VK_BLOCK) * q->dim + list % VK_BLOCK;
}

uint32_t dyn_vpq_default_nlist(uint32_t n)
{
    uint32_t a = (uint32_t)(4.0 * sqrt((double)n)), b = n / 39u, v = a < b ? a : b;
    return v < 1 ? 1 : v > DYN_VPQ_MAX_NLIST ? DYN_VPQ_MAX_NLIST : v;
}

uint32_t dyn_vpq_sample_size(uint32_t n, uint32_t nlist)
{
    uint64_t want = (uint64_t)nlist * 64u;
    if (want < DYN_VPQ_SUBSAMPLE)
        want = DYN_VPQ_SUBSAMPLE;
    return want < n ? (uint32_t)want : n;
}

void dyn_vpq_sample_rows(uint32_t n, uint32_t ns, uint64_t seed, uint32_t* rows)
{
    uint64_t rng = seed;
    uint32_t i, got = 0;
    for (i = 0; i < n && got < ns; i++)
        if (dyn_splitmix64(&rng) % (n - i) < ns - got)
            rows[got++] = i;
}

int dyn_vpq_init(dyn_vpq_t* q, uint32_t dim, uint32_t metric, uint32_t m)
{
    if (!q)
        return DYN_VPQ_EARG;
    memset(q, 0, sizeof(*q));
    if (dim < 1 || dim > DYN_VKM_MAX_DIM || metric > DYN_VEC_IP || m > dim)
        return DYN_VPQ_EARG;
    q->dim = dim;
    q->metric = metric;
    q->m = m ? m : dyn_vpq_default_m(dim);
    return DYN_VPQ_OK;
}

void dyn_vpq_free(dyn_vpq_t* q)
{
    free(q->cent);
    free(q->books);
    memset(q, 0, sizeof(*q));
}

int dyn_vpq_prepare(const dyn_vpq_t* q, const float* x, float* out)
{
    int cosine = q->metric == DYN_VEC_COSINE;
    float limit = cosine ? FLT_MAX : DYN_VKM_MAX_ABS;
    uint32_t j, dim = q->dim, bad = 0;
    double s = 0, inv;
    for (j = 0; j < dim; j++)
        bad |= (uint32_t) !(fabsf(x[j]) <= limit);
    if (bad)
        return DYN_VPQ_ERANGE;
    if (!cosine) {
        if (out != x)
            memcpy(out, x, (size_t)dim * sizeof(float));
        return DYN_VPQ_OK;
    }
    for (j = 0; j < dim; j++) {
        double t = (double)x[j] * (double)x[j];
        s += t;
    }
    if (!(s > 0))
        return DYN_VPQ_EZERO;
    inv = 1.0 / sqrt(s);
    for (j = 0; j < dim; j++)
        out[j] = (float)((double)x[j] * inv);
    return DYN_VPQ_OK;
}

typedef struct {
    float best[VK_BLOCK];
    uint32_t at[VK_BLOCK];
} vpq_min;

static inline void vpq_min_start(vpq_min* m)
{
    uint32_t i;
    for (i = 0; i < VK_BLOCK; i++) {
        m->best[i] = HUGE_VALF;
        m->at[i] = 0;
    }
}

static inline void vpq_min_block(float* restrict best, uint32_t* restrict at, const float* restrict d, uint32_t base)
{
    uint32_t i;
    for (i = 0; i < VK_BLOCK; i++) {
        float v = d[i], old = best[i];
        uint32_t was = at[i];
        best[i] = v < old ? v : old;
        at[i] = v < old ? base : was;
    }
}

static inline uint32_t vpq_min_end(const vpq_min* m)
{
    float best = HUGE_VALF;
    uint32_t i, arg = 0;
    for (i = 0; i < VK_BLOCK; i++) {
        uint32_t at = m->at[i] + i;
        if (m->best[i] < best || (m->best[i] == best && at < arg)) {
            best = m->best[i];
            arg = at;
        }
    }
    return arg;
}

static uint32_t vpq_nearest_list(const dyn_vpq_t* q, const float* x)
{
    float d[VK_BLOCK];
    vpq_min m;
    uint32_t c, i, dim = q->dim, nlist = q->nlist;
    int l2 = q->metric == DYN_VEC_L2;
    vpq_min_start(&m);
    for (c = 0; c < nlist; c += VK_BLOCK) {
        const float* blk = q->cent + (size_t)c * dim;
        if (l2)
            vk_block_l2(x, blk, dim, d);
        else
            vk_block_ndot(x, blk, dim, d);
        for (i = nlist - c; i < VK_BLOCK; i++)
            d[i] = HUGE_VALF;
        vpq_min_block(m.best, m.at, d, c);
    }
    return vpq_min_end(&m);
}

static void vpq_residual(const dyn_vpq_t* q, const float* x, uint32_t list, float* restrict out)
{
    const float* c = vpq_centroid(q, list);
    uint32_t j;
    for (j = 0; j < q->dim; j++)
        out[j] = x[j] - c[(size_t)j * VK_BLOCK];
}

static inline __attribute__((always_inline)) uint32_t vpq_nearest_word(const float* r, const float* book, uint32_t dsub)
{
    float d[VK_BLOCK];
    vpq_min m;
    uint32_t w;
    vpq_min_start(&m);
    for (w = 0; w < DYN_VPQ_KSUB; w += VK_BLOCK) {
        vk_block_l2(r, book + (size_t)w * dsub, dsub, d);
        vpq_min_block(m.best, m.at, d, w);
    }
    return vpq_min_end(&m);
}

static inline const float* vpq_word(const dyn_vpq_t* q, uint32_t lo, uint32_t dsub, uint32_t word)
{
    return q->books + (size_t)lo * DYN_VPQ_KSUB + (size_t)(word - word % VK_BLOCK) * dsub + word % VK_BLOCK;
}

static int vpq_within(const float* x, size_t n, float limit)
{
    size_t i;
    uint32_t bad = 0;
    for (i = 0; i < n; i++)
        bad |= (uint32_t) !(fabsf(x[i]) <= limit);
    return !bad;
}

void dyn_vpq_export(const dyn_vpq_t* q, float* cent, float* books)
{
    uint32_t c, s, w, j, dim = q->dim;
    for (c = 0; c < q->nlist; c++) {
        const float* from = vpq_centroid(q, c);
        for (j = 0; j < dim; j++)
            cent[(size_t)c * dim + j] = from[(size_t)j * VK_BLOCK];
    }
    for (s = 0; s < q->m; s++) {
        uint32_t lo = vpq_lo(q, s), dsub = vpq_lo(q, s + 1) - lo;
        for (w = 0; w < DYN_VPQ_KSUB; w++) {
            const float* from = vpq_word(q, lo, dsub, w);
            for (j = 0; j < dsub; j++)
                books[(size_t)lo * DYN_VPQ_KSUB + (size_t)w * dsub + j] = from[(size_t)j * VK_BLOCK];
        }
    }
}

int dyn_vpq_import(dyn_vpq_t* q, uint32_t nlist, const float* cent, const float* books)
{
    size_t lanes, cells;
    uint32_t c, s, w;
    float *ic, *ib;
    if (!q || !cent || !books || !q->dim || q->cent || nlist < 1 || nlist > DYN_VPQ_MAX_NLIST)
        return DYN_VPQ_EARG;
    if (!vpq_within(cent, (size_t)nlist * q->dim, DYN_VKM_MAX_ABS)
        || !vpq_within(books, (size_t)DYN_VPQ_KSUB * q->dim, 2.0f * DYN_VKM_MAX_ABS))
        return DYN_VPQ_ERANGE;
    lanes = ((size_t)nlist + VK_BLOCK - 1) / VK_BLOCK * VK_BLOCK;
    if (DYN_CKD_MUL(&cells, lanes, (size_t)q->dim) || cells > SIZE_MAX / sizeof(float))
        return DYN_VPQ_ENOMEM;
    ic = (float*)malloc(cells * sizeof(float));
    ib = (float*)malloc((size_t)DYN_VPQ_KSUB * q->dim * sizeof(float));
    if (!ic || !ib) {
        free(ic);
        free(ib);
        return DYN_VPQ_ENOMEM;
    }
    for (c = 0; c < nlist; c += VK_BLOCK)
        vk_interleave(cent, NULL, c, nlist - c < VK_BLOCK ? nlist - c : VK_BLOCK, q->dim, ic + (size_t)c * q->dim);
    for (s = 0; s < q->m; s++) {
        uint32_t lo = vpq_lo(q, s), dsub = vpq_lo(q, s + 1) - lo;
        const float* from = books + (size_t)lo * DYN_VPQ_KSUB;
        for (w = 0; w < DYN_VPQ_KSUB; w += VK_BLOCK)
            vk_interleave(from, NULL, w, VK_BLOCK, dsub, ib + (size_t)lo * DYN_VPQ_KSUB + (size_t)w * dsub);
    }
    q->nlist = nlist;
    q->cent = ic;
    q->books = ib;
    return DYN_VPQ_OK;
}

static void vpq_encode_residual(const dyn_vpq_t* q, const float* r, uint8_t* code)
{
    uint32_t s, m = q->m;
    for (s = 0; s < m; s++) {
        uint32_t lo = vpq_lo(q, s), dsub = vpq_lo(q, s + 1) - lo;
        const float* book = q->books + (size_t)lo * DYN_VPQ_KSUB;
        code[s] = (uint8_t)vpq_nearest_word(r + lo, book, dsub);
    }
}

static void vpq_worker(void* arg, unsigned w, unsigned nw, dyn_par_t* par)
{
    vpq_pass* p = (vpq_pass*)arg;
    const dyn_vpq_t* q = p->q;
    float* r = p->scratch + (size_t)w * q->dim;
    (void)nw;
    (void)par;
    for (;;) {
        uint32_t i = atomic_fetch_add_explicit(&p->next, p->chunk, memory_order_relaxed), end;
        if (i >= p->hi)
            break;
        end = p->hi - i < p->chunk ? p->hi : i + p->chunk;
        for (; i < end; i++) {
            const float* x = p->x + (size_t)i * q->dim;
            uint32_t list = vpq_nearest_list(q, x);
            p->lists[i] = list;
            vpq_residual(q, x, list, r);
            vpq_encode_residual(q, r, p->codes + (size_t)i * q->m);
        }
    }
}

int dyn_vpq_encode(const dyn_vpq_t* q, const float* x, uint32_t n, uint32_t* lists, uint8_t* codes,
    unsigned threads, int (*poll)(void* ud), void* ud)
{
    uint64_t per, rows;
    unsigned workers, got;
    uint32_t at = 0;
    vpq_pass p;
    if (!q || !q->cent || !x || !lists || !codes || n > DYN_VKM_MAX_N)
        return DYN_VPQ_EARG;
    per = ((uint64_t)q->nlist + DYN_VPQ_KSUB) * q->dim;
    workers = threads ? threads : dyn_par_plan((size_t)(n * per), VPQ_WORKER_WORK, 0);
    if (workers > VPQ_WORKERS)
        workers = VPQ_WORKERS;
    p.q = q;
    p.x = x;
    p.lists = lists;
    p.codes = codes;
    p.scratch = (float*)malloc(dyn_sat_mul3(workers, q->dim, sizeof(float)));
    if (!p.scratch)
        return DYN_VPQ_ENOMEM;
    atomic_init(&p.next, 0);
    rows = VPQ_SLAB_WORK / per;
    if (!rows)
        rows = 1;
    got = workers;
    while (at < n) {
        uint64_t slab = (uint64_t)got * rows;
        uint32_t m = n - at < slab ? n - at : (uint32_t)slab, chunk = m / (4u * got);
        if (poll && poll(ud)) {
            free(p.scratch);
            return DYN_VPQ_EINTR;
        }
        p.chunk = chunk < 1 ? 1 : chunk > VPQ_CHUNK ? VPQ_CHUNK : chunk;
        atomic_store_explicit(&p.next, at, memory_order_relaxed);
        p.hi = at + m;
        got = dyn_par_run(workers, vpq_worker, &p);
        at += m;
    }
    free(p.scratch);
    return DYN_VPQ_OK;
}

void dyn_vpq_decode(const dyn_vpq_t* q, uint32_t list, const uint8_t* code, float* out)
{
    const float* c = vpq_centroid(q, list);
    uint32_t s, j;
    for (s = 0; s < q->m; s++) {
        uint32_t lo = vpq_lo(q, s), dsub = vpq_lo(q, s + 1) - lo;
        const float* w = vpq_word(q, lo, dsub, code[s]);
        for (j = 0; j < dsub; j++)
            out[lo + j] = c[(size_t)(lo + j) * VK_BLOCK] + w[(size_t)j * VK_BLOCK];
    }
}

void dyn_vpq_coarse(const dyn_vpq_t* q, const float* x, float* dist)
{
    uint32_t c, dim = q->dim, nlist = q->nlist;
    int l2 = q->metric == DYN_VEC_L2;
    for (c = 0; c < nlist; c += VK_BLOCK) {
        const float* blk = q->cent + (size_t)c * dim;
        if (l2)
            vk_block_l2(x, blk, dim, dist + c);
        else
            vk_block_ndot(x, blk, dim, dist + c);
    }
}

double dyn_vpq_from(const dyn_vpq_t* q, const float* x, uint32_t list, float* tmp, const float** from)
{
    const float* c;
    float dot = 0;
    uint32_t j;
    if (q->metric == DYN_VEC_L2) {
        vpq_residual(q, x, list, tmp);
        *from = tmp;
        return 0;
    }
    c = vpq_centroid(q, list);
    for (j = 0; j < q->dim; j++)
        dot -= x[j] * c[(size_t)j * VK_BLOCK];
    *from = x;
    return q->metric == DYN_VEC_COSINE ? 1.0 + (double)dot : (double)dot;
}

double dyn_vpq_direct(const dyn_vpq_t* q, const float* from, const uint8_t* code, double bias)
{
    uint32_t s, j;
    double sum = bias;
    if (q->metric == DYN_VEC_L2) {
        for (s = 0; s < q->m; s++) {
            uint32_t lo = vpq_lo(q, s), dsub = vpq_lo(q, s + 1) - lo;
            const float* w = vpq_word(q, lo, dsub, code[s]);
            const float* x = from + lo;
            float acc = 0.0f;
            for (j = 0; j < dsub; j++) {
                float t = x[j] - w[(size_t)j * VK_BLOCK];
                acc += t * t;
            }
            sum += (double)acc;
        }
    } else {
        for (s = 0; s < q->m; s++) {
            uint32_t lo = vpq_lo(q, s), dsub = vpq_lo(q, s + 1) - lo;
            const float* w = vpq_word(q, lo, dsub, code[s]);
            const float* x = from + lo;
            float acc = 0.0f;
            for (j = 0; j < dsub; j++)
                acc -= x[j] * w[(size_t)j * VK_BLOCK];
            sum += (double)acc;
        }
    }
    return sum;
}

void dyn_vpq_direct_lanes(const dyn_vpq_t* q, const float* from, const uint8_t* const code[DYN_VPQ_LANES], double bias,
    double out[DYN_VPQ_LANES])
{
    uint32_t s, j, k;
    double sum[DYN_VPQ_LANES];
    int l2 = q->metric == DYN_VEC_L2;
    for (k = 0; k < DYN_VPQ_LANES; k++)
        sum[k] = bias;
    if (l2) {
        for (s = 0; s < q->m; s++) {
            uint32_t lo = vpq_lo(q, s), dsub = vpq_lo(q, s + 1) - lo;
            const float* w[DYN_VPQ_LANES];
            const float* x = from + lo;
            float acc[DYN_VPQ_LANES] = { 0 };
            for (k = 0; k < DYN_VPQ_LANES; k++)
                w[k] = vpq_word(q, lo, dsub, code[k][s]);
            for (j = 0; j < dsub; j++) {
                size_t at = (size_t)j * VK_BLOCK;
                float xj = x[j];
                for (k = 0; k < DYN_VPQ_LANES; k++) {
                    float t = xj - w[k][at];
                    acc[k] += t * t;
                }
            }
            for (k = 0; k < DYN_VPQ_LANES; k++)
                sum[k] += (double)acc[k];
        }
    } else {
        for (s = 0; s < q->m; s++) {
            uint32_t lo = vpq_lo(q, s), dsub = vpq_lo(q, s + 1) - lo;
            const float* w[DYN_VPQ_LANES];
            const float* x = from + lo;
            float acc[DYN_VPQ_LANES] = { 0 };
            for (k = 0; k < DYN_VPQ_LANES; k++)
                w[k] = vpq_word(q, lo, dsub, code[k][s]);
            for (j = 0; j < dsub; j++) {
                size_t at = (size_t)j * VK_BLOCK;
                float xj = x[j];
                for (k = 0; k < DYN_VPQ_LANES; k++)
                    acc[k] -= xj * w[k][at];
            }
            for (k = 0; k < DYN_VPQ_LANES; k++)
                sum[k] += (double)acc[k];
        }
    }
    memcpy(out, sum, sizeof sum);
}

double dyn_vpq_lut(const dyn_vpq_t* q, const float* x, uint32_t list, float* tmp, float* lut)
{
    int l2 = q->metric == DYN_VEC_L2;
    const float* from;
    double bias = dyn_vpq_from(q, x, list, tmp, &from);
    uint32_t s, w;
    for (s = 0; s < q->m; s++) {
        uint32_t lo = vpq_lo(q, s), dsub = vpq_lo(q, s + 1) - lo;
        const float* book = q->books + (size_t)lo * DYN_VPQ_KSUB;
        float* row = lut + (size_t)s * DYN_VPQ_KSUB;
        for (w = 0; w < DYN_VPQ_KSUB; w += VK_BLOCK) {
            if (l2)
                vk_block_l2(from + lo, book + (size_t)w * dsub, dsub, row + w);
            else
                vk_block_ndot(from + lo, book + (size_t)w * dsub, dsub, row + w);
        }
    }
    return bias;
}

DYN_MUST_USE static int vpq_train_books(const dyn_vpq_t* q, const dyn_vpq_train_t* t, const float* x, uint32_t ns,
    uint64_t* rng, vpq_mem* mem)
{
    uint32_t np = ns < DYN_VPQ_SUBSAMPLE ? ns : DYN_VPQ_SUBSAMPLE, s, w, i, j;
    dyn_vkm_params_t p;
    dyn_vpq_sample_rows(ns, np, dyn_splitmix64(rng), mem->rows);
    memset(&p, 0, sizeof p);
    p.k = DYN_VPQ_KSUB;
    p.niter = t->pq_niter ? t->pq_niter : DYN_VPQ_PQ_NITER;
    p.threads = t->threads;
    p.poll = t->poll;
    p.ud = t->ud;
    for (s = 0; s < q->m; s++) {
        uint32_t lo = vpq_lo(q, s), dsub = vpq_lo(q, s + 1) - lo;
        float* book = mem->books + (size_t)lo * DYN_VPQ_KSUB;
        int rc;
        for (i = 0; i < np; i++) {
            uint32_t r = mem->rows[i];
            const float* v = x + (size_t)r * q->dim + lo;
            const float* c = mem->cent_rows + (size_t)mem->labels[r] * q->dim + lo;
            for (j = 0; j < dsub; j++)
                mem->sub[(size_t)i * dsub + j] = (v[j] - c[j]) * 0.5f;
        }
        p.dim = dsub;
        p.seed = dyn_splitmix64(rng);
        rc = dyn_vkm_train(&p, mem->sub, NULL, np, mem->words, NULL);
        if (rc)
            return rc;
        for (i = 0; i < DYN_VPQ_KSUB * dsub; i++)
            mem->words[i] *= 2.0f;
        for (w = 0; w < DYN_VPQ_KSUB; w += VK_BLOCK)
            vk_interleave(mem->words, NULL, w, VK_BLOCK, dsub, book + (size_t)w * dsub);
    }
    return DYN_VPQ_OK;
}

DYN_MUST_USE static int vpq_train_run(const dyn_vpq_t* q, const dyn_vpq_train_t* t, const float* x, uint32_t ns,
    vpq_mem* mem)
{
    uint64_t rng = t->seed;
    dyn_vkm_params_t p;
    uint32_t c;
    int rc;
    memset(&p, 0, sizeof p);
    p.dim = q->dim;
    p.k = t->nlist;
    p.niter = t->coarse_niter ? t->coarse_niter : DYN_VPQ_COARSE_NITER;
    p.seed = dyn_splitmix64(&rng);
    p.spherical = q->metric != DYN_VEC_L2;
    p.threads = t->threads;
    p.poll = t->poll;
    p.ud = t->ud;
    rc = dyn_vkm_train(&p, x, NULL, ns, mem->cent_rows, mem->labels);
    if (rc)
        return rc;
    for (c = 0; c < t->nlist; c += VK_BLOCK)
        vk_interleave(mem->cent_rows, NULL, c, t->nlist - c < VK_BLOCK ? t->nlist - c : VK_BLOCK, q->dim,
            mem->cent + (size_t)c * q->dim);
    return vpq_train_books(q, t, x, ns, &rng, mem);
}

int dyn_vpq_train(dyn_vpq_t* q, const dyn_vpq_train_t* t, const float* x, uint32_t ns)
{
    size_t cells, lanes, maxd, np, sub_cells, label_bytes;
    vpq_mem mem;
    int rc = DYN_VPQ_ENOMEM;
    if (!q || !t || !x || !q->dim)
        return DYN_VPQ_EARG;
    if (q->cent)
        return DYN_VPQ_ETRAINED;
    if (t->nlist < 1 || t->nlist > DYN_VPQ_MAX_NLIST || ns < dyn_vpq_min_rows(t->nlist) || ns > DYN_VKM_MAX_N)
        return DYN_VPQ_EARG;
    lanes = ((size_t)t->nlist + VK_BLOCK - 1) / VK_BLOCK * VK_BLOCK;
    maxd = (q->dim + q->m - 1) / q->m;
    np = ns < DYN_VPQ_SUBSAMPLE ? ns : DYN_VPQ_SUBSAMPLE;
    if (DYN_CKD_MUL(&cells, lanes, (size_t)q->dim) || cells > SIZE_MAX / sizeof(float) || DYN_CKD_MUL(&sub_cells, np, maxd)
        || sub_cells > SIZE_MAX / sizeof(float) || DYN_CKD_MUL(&label_bytes, (size_t)ns, sizeof(uint32_t)))
        return DYN_VPQ_ENOMEM;
    mem.cent_rows = (float*)malloc((size_t)t->nlist * q->dim * sizeof(float));
    mem.cent = (float*)malloc(cells * sizeof(float));
    mem.books = (float*)malloc((size_t)DYN_VPQ_KSUB * q->dim * sizeof(float));
    mem.sub = (float*)malloc(sub_cells * sizeof(float));
    mem.words = (float*)malloc((size_t)DYN_VPQ_KSUB * maxd * sizeof(float));
    mem.labels = (uint32_t*)malloc(label_bytes);
    mem.rows = (uint32_t*)malloc(np * sizeof(uint32_t));
    if (mem.cent_rows && mem.cent && mem.books && mem.sub && mem.words && mem.labels && mem.rows)
        rc = vpq_train_run(q, t, x, ns, &mem);
    if (rc == DYN_VPQ_OK) {
        q->nlist = t->nlist;
        q->cent = mem.cent;
        q->books = mem.books;
    } else {
        free(mem.cent);
        free(mem.books);
    }
    free(mem.cent_rows);
    free(mem.sub);
    free(mem.words);
    free(mem.labels);
    free(mem.rows);
    return rc;
}
