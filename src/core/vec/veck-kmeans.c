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

#include "veck-kmeans.h"
#include "veck-kern.h"
#include "../dyn-par.h"
#include "../dyn-prng.h"

#define VKM_WORKERS 64u
#ifndef VKM_SLAB_WORK
#define VKM_SLAB_WORK ((uint64_t)1 << 27)
#endif
#define VKM_CHUNK 256u
#ifndef VKM_WORKER_WORK
#define VKM_WORKER_WORK ((uint64_t)1 << 21)
#endif
#define VKM_SPLIT_EPS (1.0f / 1024.0f)

typedef struct {
    const float* x;
    const uint32_t* rows;
    const float* cent;
    float* scratch;
    uint32_t dim, k, hi, chunk;
    unsigned got;
    _Atomic uint32_t next;
    int spherical;
    uint32_t* assign;
    uint32_t changed[VKM_WORKERS];
} vkm_pass;

typedef struct {
    float *cent, *scratch;
    double* sum;
    uint32_t *assign, *count, *heap;
    unsigned workers;
} vkm_mem;

static inline const float* vkm_row(const float* x, const uint32_t* rows, uint32_t i, uint32_t dim)
{
    return x + (size_t)(rows ? rows[i] : i) * dim;
}

static void vkm_assign_range(vkm_pass* s, float* restrict pts, uint32_t lo, uint32_t hi, uint32_t* changed)
{
    uint32_t r0, c, i, nch = 0, dim = s->dim;
    for (r0 = lo; r0 < hi; r0 += VK_BLOCK) {
        uint32_t nr = hi - r0 < VK_BLOCK ? hi - r0 : VK_BLOCK;
        float best[VK_BLOCK];
        uint32_t arg[VK_BLOCK];
        vk_interleave(s->x, s->rows, r0, nr, dim, pts);
        for (i = 0; i < VK_BLOCK; i++) {
            best[i] = HUGE_VALF;
            arg[i] = 0;
        }
        for (c = 0; c < s->k; c++) {
            float d[VK_BLOCK];
            if (s->spherical)
                vk_block_ndot(s->cent + (size_t)c * dim, pts, dim, d);
            else
                vk_block_l2(s->cent + (size_t)c * dim, pts, dim, d);
            for (i = 0; i < VK_BLOCK; i++) {
                int closer = d[i] < best[i];
                best[i] = closer ? d[i] : best[i];
                arg[i] = closer ? c : arg[i];
            }
        }
        for (i = 0; i < nr; i++) {
            nch += s->assign[r0 + i] != arg[i];
            s->assign[r0 + i] = arg[i];
        }
    }
    *changed = nch;
}

static void vkm_worker(void* arg, unsigned w, unsigned nw, dyn_par_t* par)
{
    vkm_pass* s = (vkm_pass*)arg;
    float* pts = s->scratch + (size_t)w * VK_BLOCK * s->dim;
    uint32_t total = 0;
    (void)nw;
    (void)par;
    for (;;) {
        uint32_t lo = atomic_fetch_add_explicit(&s->next, s->chunk, memory_order_relaxed), n = 0;
        if (lo >= s->hi)
            break;
        vkm_assign_range(s, pts, lo, s->hi - lo < s->chunk ? s->hi : lo + s->chunk, &n);
        total += n;
    }
    s->changed[w] = total;
}

DYN_MUST_USE static int vkm_stop(const dyn_vkm_params_t* p)
{
    return p->poll && p->poll(p->ud);
}

DYN_MUST_USE static int vkm_assign(const dyn_vkm_params_t* p, vkm_pass* s, uint32_t n, unsigned workers, uint64_t* changed)
{
    uint64_t per = (uint64_t)p->k * p->dim, rows = VKM_SLAB_WORK / per;
    uint32_t at = 0;
    unsigned w;
    *changed = 0;
    while (at < n) {
        uint64_t slab = (uint64_t)s->got * (rows < VK_BLOCK ? VK_BLOCK : rows);
        uint32_t m = n - at < slab ? n - at : (uint32_t)slab;
        unsigned nw = p->threads ? workers : dyn_par_plan((size_t)((uint64_t)m * per), VKM_WORKER_WORK, workers);
        uint32_t chunk = m / (4u * nw) & ~(VK_BLOCK - 1u);
        if (vkm_stop(p))
            return DYN_VKM_EINTR;
        s->chunk = chunk < VK_BLOCK ? VK_BLOCK : chunk > VKM_CHUNK ? VKM_CHUNK : chunk;
        atomic_store_explicit(&s->next, at, memory_order_relaxed);
        s->hi = at + m;
        memset(s->changed, 0, sizeof s->changed);
        {
            unsigned ran = dyn_par_run(nw, vkm_worker, s);
            if (nw > 1)
                s->got = ran < nw ? ran : workers;
        }
        for (w = 0; w < VKM_WORKERS; w++)
            *changed += s->changed[w];
        at += m;
    }
    return DYN_VKM_OK;
}

static void vkm_unit(float* c, uint32_t dim)
{
    double s = 0, inv;
    uint32_t j;
    for (j = 0; j < dim; j++)
        s += (double)c[j] * (double)c[j];
    if (!(s > 0))
        return;
    inv = 1.0 / sqrt(s);
    for (j = 0; j < dim; j++)
        c[j] = (float)((double)c[j] * inv);
}

DYN_MUST_USE static int vkm_init(const dyn_vkm_params_t* p, const float* x, const uint32_t* rows, uint32_t n,
    float* cent)
{
    uint32_t *perm = (uint32_t*)malloc((size_t)n * sizeof(uint32_t)), c, i;
    uint64_t rng = p->seed;
    if (!perm)
        return DYN_VKM_ENOMEM;
    for (i = 0; i < n; i++)
        perm[i] = i;
    for (c = 0; c < p->k; c++) {
        uint32_t j = c + (uint32_t)(dyn_splitmix64(&rng) % (n - c)), pick = perm[j];
        perm[j] = perm[c];
        perm[c] = pick;
        memcpy(cent + (size_t)c * p->dim, vkm_row(x, rows, pick, p->dim), (size_t)p->dim * sizeof(float));
        if (p->spherical)
            vkm_unit(cent + (size_t)c * p->dim, p->dim);
    }
    free(perm);
    return DYN_VKM_OK;
}

static inline float vkm_clamp(float v)
{
    return v > DYN_VKM_MAX_ABS ? DYN_VKM_MAX_ABS : v < -DYN_VKM_MAX_ABS ? -DYN_VKM_MAX_ABS : v;
}

static inline int vkm_bigger(const uint32_t* count, uint32_t a, uint32_t b)
{
    return count[a] > count[b] || (count[a] == count[b] && a < b);
}

static void vkm_sift_down(uint32_t* heap, uint32_t len, uint32_t i, const uint32_t* count)
{
    uint32_t v = heap[i], c;
    for (; (c = 2 * i + 1) < len; i = c) {
        if (c + 1 < len && vkm_bigger(count, heap[c + 1], heap[c]))
            c++;
        if (!vkm_bigger(count, heap[c], v))
            break;
        heap[i] = heap[c];
    }
    heap[i] = v;
}

static void vkm_split_empty(const dyn_vkm_params_t* p, float* cent, uint32_t* count, uint32_t* heap)
{
    uint32_t c, i, j, len = 0, dim = p->dim;
    for (c = 0; c < p->k; c++)
        if (count[c])
            heap[len++] = c;
    if (len == p->k)
        return;
    for (i = len / 2; i-- > 0;)
        vkm_sift_down(heap, len, i, count);
    for (c = 0; c < p->k; c++) {
        uint32_t big = heap[0];
        float *a, *b;
        if (count[c])
            continue;
        a = cent + (size_t)c * dim;
        b = cent + (size_t)big * dim;
        for (j = 0; j < dim; j++) {
            float v = b[j], e = j & 1 ? -VKM_SPLIT_EPS : VKM_SPLIT_EPS;
            a[j] = vkm_clamp(v * (1.0f + e));
            b[j] = vkm_clamp(v * (1.0f - e));
        }
        if (p->spherical) {
            vkm_unit(a, dim);
            vkm_unit(b, dim);
        }
        count[c] = count[big] / 2;
        count[big] -= count[c];
        vkm_sift_down(heap, len, 0, count);
        for (i = len++; i && vkm_bigger(count, c, heap[(i - 1) / 2]); i = (i - 1) / 2)
            heap[i] = heap[(i - 1) / 2];
        heap[i] = c;
    }
}

static void vkm_update(const dyn_vkm_params_t* p, const float* x, const uint32_t* rows, uint32_t n, vkm_mem* m)
{
    uint32_t i, c, j, dim = p->dim;
    memset(m->sum, 0, (size_t)p->k * dim * sizeof(double));
    memset(m->count, 0, (size_t)p->k * sizeof(uint32_t));
    for (i = 0; i < n; i++) {
        const float* v = vkm_row(x, rows, i, dim);
        double* s = m->sum + (size_t)m->assign[i] * dim;
        m->count[m->assign[i]]++;
        for (j = 0; j < dim; j++)
            s[j] += (double)v[j];
    }
    for (c = 0; c < p->k; c++) {
        const double* s = m->sum + (size_t)c * dim;
        float* out = m->cent + (size_t)c * dim;
        double scale;
        if (!m->count[c])
            continue;
        if (p->spherical) {
            double q = 0;
            for (j = 0; j < dim; j++)
                q += s[j] * s[j];
            if (!(q > 0))
                continue;
            scale = 1.0 / sqrt(q);
        } else {
            scale = 1.0 / (double)m->count[c];
        }
        for (j = 0; j < dim; j++)
            out[j] = (float)(s[j] * scale);
    }
    vkm_split_empty(p, m->cent, m->count, m->heap);
}

DYN_MUST_USE static int vkm_values_ok(const dyn_vkm_params_t* p, const float* x, const uint32_t* rows, uint32_t n)
{
    uint32_t i, j;
    for (i = 0; i < n; i++) {
        const float* v = vkm_row(x, rows, i, p->dim);
        uint32_t bad = 0;
        for (j = 0; j < p->dim; j++)
            bad |= (uint32_t) !(fabsf(v[j]) <= DYN_VKM_MAX_ABS);
        if (bad)
            return 0;
    }
    return 1;
}

DYN_MUST_USE static int vkm_run(const dyn_vkm_params_t* p, const float* x, const uint32_t* rows, uint32_t n,
    vkm_mem* m)
{
    vkm_pass s;
    uint64_t changed = 0;
    uint32_t it, i;
    int rc = vkm_init(p, x, rows, n, m->cent);
    if (rc)
        return rc;
    memset(&s, 0, sizeof s);
    s.x = x;
    s.rows = rows;
    s.cent = m->cent;
    s.scratch = m->scratch;
    s.dim = p->dim;
    s.k = p->k;
    s.spherical = p->spherical;
    s.assign = m->assign;
    s.got = m->workers;
    for (i = 0; i < n; i++)
        m->assign[i] = UINT32_MAX;
    for (it = 0; it < p->niter; it++) {
        rc = vkm_assign(p, &s, n, m->workers, &changed);
        if (rc)
            return rc;
        if (!changed)
            return DYN_VKM_OK;
        vkm_update(p, x, rows, n, m);
    }
    return vkm_assign(p, &s, n, m->workers, &changed);
}

int dyn_vkm_train(const dyn_vkm_params_t* p, const float* x, const uint32_t* rows, uint32_t n,
    float* centroids, uint32_t* assign)
{
    vkm_mem m;
    size_t cells, wide;
    int rc = DYN_VKM_ENOMEM;
    if (!p || !x || !centroids || p->dim < 1 || p->dim > DYN_VKM_MAX_DIM || p->k < 1 || p->k > DYN_VKM_MAX_K
        || p->niter < 1 || n < p->k || n > DYN_VKM_MAX_N)
        return DYN_VKM_EARG;
    if (!vkm_values_ok(p, x, rows, n))
        return DYN_VKM_ERANGE;
    if (DYN_CKD_MUL(&cells, (size_t)p->k, (size_t)p->dim) || DYN_CKD_MUL(&wide, cells, sizeof(double)))
        return DYN_VKM_ENOMEM;
    m.cent = (float*)malloc(cells * sizeof(float));
    m.workers = p->threads ? p->threads : dyn_par_plan((size_t)n * cells, VKM_WORKER_WORK, 0);
    if (m.workers > VKM_WORKERS)
        m.workers = VKM_WORKERS;
    m.scratch = (float*)malloc((size_t)m.workers * VK_BLOCK * p->dim * sizeof(float));
    m.sum = (double*)malloc(cells * sizeof(double));
    m.assign = (uint32_t*)malloc((size_t)n * sizeof(uint32_t));
    m.count = (uint32_t*)malloc((size_t)p->k * 2 * sizeof(uint32_t));
    if (m.cent && m.scratch && m.sum && m.assign && m.count) {
        m.heap = m.count + p->k;
        rc = vkm_run(p, x, rows, n, &m);
    }
    if (rc == DYN_VKM_OK) {
        memcpy(centroids, m.cent, cells * sizeof(float));
        if (assign)
            memcpy(assign, m.assign, (size_t)n * sizeof(uint32_t));
    }
    free(m.cent);
    free(m.scratch);
    free(m.sum);
    free(m.assign);
    free(m.count);
    return rc;
}
