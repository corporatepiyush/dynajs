#include "mds-spatial.h"

#include <math.h>
#include <stdlib.h>

#define MDS_SP_PI 3.14159265358979323846

// --- Shared partition reader cache (0 hardware udiv + pinned RO cursor) ---

typedef struct {
    mds_part_rc_t rc;
    const uint32_t* pids;
    uint32_t max_parts;
    uint32_t epp;
    uint64_t epp_inv;
} mds_sp_rcache_t;

static inline void mds_sp_rc_init(mds_sp_rcache_t* rc, mds_store_t* st, const uint32_t* pids,
    uint32_t max_parts, uint32_t epp)
{
    mds_part_rc_init(&rc->rc, st);
    rc->pids = pids;
    rc->max_parts = max_parts;
    rc->epp = epp;
    rc->epp_inv = mds_fastdiv32_inv(epp);
}

static inline int mds_sp_pin(mds_sp_rcache_t* rc, uint32_t idx, uint32_t* out_off)
{
    uint32_t pslot = mds_fastdiv32_q(idx, rc->epp, rc->epp_inv);
    if (__builtin_expect(pslot >= rc->max_parts, 0))
        return MDS_ERR_CORRUPT;
    int err = mds_part_rc_pin(&rc->rc, rc->pids[pslot]);
    if (__builtin_expect(err != MDS_OK, 0))
        return err;
    *out_off = idx - pslot * rc->epp;
    return MDS_OK;
}

static inline void mds_sp_done(mds_sp_rcache_t* rc)
{
    mds_part_rc_done(&rc->rc);
}

// Overflow- and underflow-safe Euclidean L2 distance (zero extra pass on normal magnitudes)
static inline double mds_sp_l2_dist(const double* pt, const double* q, uint32_t dims)
{
    double s = 0.0;
    double mx = 0.0;
    for (uint32_t d = 0; d < dims; d++) {
        double diff = fabs(pt[d] - q[d]);
        if (diff > mx)
            mx = diff;
        s += diff * diff;
    }
    if (__builtin_expect(mx > 1e150 || (mx > 0.0 && mx < 1e-150), 0)) {
        if (!isfinite(mx))
            return mx;
        double inv = 1.0 / mx;
        double sc = 0.0;
        for (uint32_t d = 0; d < dims; d++) {
            double t = (pt[d] - q[d]) * inv;
            sc += t * t;
        }
        return mx * sqrt(sc);
    }
    return sqrt(s);
}

static inline void mds_bkd_copy_bpd(void* dst, const void* src, uint32_t bpd)
{
    if (__builtin_expect(bpd == 8u, 1))
        memcpy(dst, src, 8u);
    else if (bpd == 16u)
        memcpy(dst, src, 16u);
    else
        mds_copy_small_le16(dst, src, bpd);
}

static inline int mds_bkd_cmp_bpd(const uint8_t* a, const uint8_t* b, uint32_t bpd)
{
    if (__builtin_expect(bpd == 8u, 1)) {
        uint64_t ua, ub;
        memcpy(&ua, a, 8u);
        memcpy(&ub, b, 8u);
        ua = __builtin_bswap64(ua);
        ub = __builtin_bswap64(ub);
        return (ua > ub) - (ua < ub);
    }
    if (bpd == 16u) {
        uint64_t a0, b0, a1, b1;
        memcpy(&a0, a, 8u);
        memcpy(&b0, b, 8u);
        a0 = __builtin_bswap64(a0);
        b0 = __builtin_bswap64(b0);
        if (a0 != b0)
            return a0 < b0 ? -1 : 1;
        memcpy(&a1, a + 8u, 8u);
        memcpy(&b1, b + 8u, 8u);
        a1 = __builtin_bswap64(a1);
        b1 = __builtin_bswap64(b1);
        return (a1 > b1) - (a1 < b1);
    }
    return memcmp(a, b, bpd);
}

static inline uint64_t mds_sp_rng(uint64_t* s)
{
    uint64_t z = (*s += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

// ============================================================================
// KDTree (leaf-ordered points + partitioned nodes + orig->leaf inverse index)
// ============================================================================

typedef struct {
    const double* pts;
    uint32_t* perm;
    mds_kd_node_t* nodes;
    uint32_t n;
    uint32_t dims;
    uint32_t nn;
    uint32_t ncap;
    uint64_t rng;
} mds_kd_bctx_t;

static void mds_kd_select(mds_kd_bctx_t* b, uint32_t lo, uint32_t hi, uint32_t k, uint32_t dim)
{
    uint32_t* p = b->perm;
    while (hi - lo > 1u) {
        uint32_t piv = lo + (uint32_t)(mds_sp_rng(&b->rng) % (hi - lo));
        double pv = b->pts[(size_t)p[piv] * b->dims + dim];
        uint32_t lt = lo, i = lo, gt = hi;
        while (i < gt) {
            double v = b->pts[(size_t)p[i] * b->dims + dim];
            if (v < pv) {
                uint32_t x = p[lt];
                p[lt++] = p[i];
                p[i++] = x;
            } else if (v > pv) {
                uint32_t x = p[--gt];
                p[gt] = p[i];
                p[i] = x;
            } else {
                i++;
            }
        }
        if (k < lt)
            hi = lt;
        else if (k >= gt)
            lo = gt;
        else
            return;
    }
}

static int32_t mds_kd_build_rec(mds_kd_bctx_t* b, uint32_t lo, uint32_t hi)
{
    if (b->nn == b->ncap) {
        uint32_t nc = b->ncap ? (b->ncap << 1) : 64u;
        mds_kd_node_t* nn = (mds_kd_node_t*)realloc(b->nodes, (size_t)nc * sizeof(mds_kd_node_t));
        if (!nn)
            return -2;
        b->nodes = nn;
        b->ncap = nc;
    }
    int32_t id = (int32_t)b->nn++;
    mds_kd_node_t* nd = &b->nodes[id];
    nd->lo = lo;
    nd->hi = hi;
    nd->l = -1;
    nd->r = -1;
    nd->dim = 0u;
    nd->pad0 = 0u;
    nd->split = 0.0;

    if (hi - lo > MDS_KD_LEAF) {
        uint32_t best = 0u;
        double spread = -1.0;
        for (uint32_t dim = 0u; dim < b->dims; dim++) {
            double mn = (double)INFINITY;
            double mx = -(double)INFINITY;
            for (uint32_t i = lo; i < hi; i++) {
                double v = b->pts[(size_t)b->perm[i] * b->dims + dim];
                if (v < mn)
                    mn = v;
                if (v > mx)
                    mx = v;
            }
            double half_spread = (mx * 0.5) - (mn * 0.5);
            if (half_spread > spread) {
                spread = half_spread;
                best = dim;
            }
        }
        if (spread <= 0.0)
            return id;
        uint32_t mid = lo + ((hi - lo) >> 1);
        mds_kd_select(b, lo, hi, mid, best);
        b->nodes[id].dim = best;
        b->nodes[id].split = b->pts[(size_t)b->perm[mid] * b->dims + best];
        int32_t l = mds_kd_build_rec(b, lo, mid);
        if (l == -2)
            return -2;
        int32_t r = mds_kd_build_rec(b, mid, hi);
        if (r == -2)
            return -2;
        b->nodes[id].l = l;
        b->nodes[id].r = r;
    }
    return id;
}

static const uint32_t* mds_kd_node_pids(const mds_store_t* st)
{
    return (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
}

static const uint32_t* mds_kd_perm_pids(const mds_store_t* st, const mds_kd_smeta_t* sm)
{
    return mds_kd_node_pids(st) + sm->node_parts;
}

static const uint32_t* mds_kd_inv_pids(const mds_store_t* st, const mds_kd_smeta_t* sm)
{
    return mds_kd_perm_pids(st, sm) + sm->perm_parts;
}

static const uint32_t* mds_kd_pts_pids(const mds_store_t* st, const mds_kd_smeta_t* sm)
{
    return mds_kd_inv_pids(st, sm) + sm->inv_parts;
}

int mds_kd_init(mds_store_t* st, const double* pts, uint32_t n, uint32_t dims)
{
    if (!st || dims < 1u || dims > MDS_KD_MAX_DIMS)
        return MDS_ERR_INVALID;
    mds_kd_smeta_t* sm = (mds_kd_smeta_t*)mds_store_smeta(st);
    if (sm->magic == MDS_KD_MAGIC)
        return MDS_OK;

    mds_kd_bctx_t b;
    memset(&b, 0, sizeof(b));
    b.pts = pts;
    b.n = n;
    b.dims = dims;
    b.rng = 0x9e3779b97f4a7c15ull;

    uint32_t* inv = NULL;
    if (n > 0u) {
        b.perm = (uint32_t*)malloc((size_t)n * sizeof(uint32_t));
        inv = (uint32_t*)malloc((size_t)n * sizeof(uint32_t));
        if (!b.perm || !inv) {
            free(b.perm);
            free(inv);
            return MDS_ERR_OOM;
        }
        for (uint32_t i = 0; i < n; i++)
            b.perm[i] = i;
        if (mds_kd_build_rec(&b, 0u, n) == -2) {
            free(b.perm);
            free(inv);
            free(b.nodes);
            return MDS_ERR_OOM;
        }
        for (uint32_t i = 0; i < n; i++)
            inv[b.perm[i]] = i;
    }

    uint32_t psize = mds_store_part_size(st);
    uint32_t nodes_epp = psize / (uint32_t)sizeof(mds_kd_node_t);
    uint32_t perm_epp = psize / 4u;
    uint32_t pts_epp = psize / (dims * 8u);
    uint32_t node_parts = b.nn ? ((b.nn + nodes_epp - 1u) / nodes_epp) : 0u;
    uint32_t perm_parts = n ? ((n + perm_epp - 1u) / perm_epp) : 0u;
    uint32_t inv_parts = perm_parts;
    uint32_t pts_parts = n ? ((n + pts_epp - 1u) / pts_epp) : 0u;
    uint32_t total_parts = node_parts + perm_parts + inv_parts + pts_parts;

    int rc = mds_store_routing_resize(st, (size_t)total_parts * sizeof(uint32_t));
    if (rc != MDS_OK)
        goto out;
    for (uint32_t i = 0; i < total_parts; i++) {
        uint32_t pid = MDS_INVALID_ID;
        rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pid);
        if (rc != MDS_OK)
            goto out;
        ((uint32_t*)mds_store_routing_ptr(st, NULL))[i] = pid;
    }

    const uint32_t* all = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    for (uint32_t p = 0; p < node_parts; p++) {
        uint32_t pid = all[p];
        uint32_t off = p * nodes_epp;
        uint32_t cnt = (off + nodes_epp <= b.nn) ? nodes_epp : (b.nn - off);
        void* pbase = NULL;
        rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK)
            goto out;
        memcpy(pbase, b.nodes + off, (size_t)cnt * sizeof(mds_kd_node_t));
        mds_part_release_rw(st, pid, 1);
    }
    for (uint32_t p = 0; p < perm_parts; p++) {
        uint32_t pid = all[node_parts + p];
        uint32_t off = p * perm_epp;
        uint32_t cnt = (off + perm_epp <= n) ? perm_epp : (n - off);
        void* pbase = NULL;
        rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK)
            goto out;
        memcpy(pbase, b.perm + off, (size_t)cnt * sizeof(uint32_t));
        mds_part_release_rw(st, pid, 1);
    }
    for (uint32_t p = 0; p < inv_parts; p++) {
        uint32_t pid = all[node_parts + perm_parts + p];
        uint32_t off = p * perm_epp;
        uint32_t cnt = (off + perm_epp <= n) ? perm_epp : (n - off);
        void* pbase = NULL;
        rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK)
            goto out;
        memcpy(pbase, inv + off, (size_t)cnt * sizeof(uint32_t));
        mds_part_release_rw(st, pid, 1);
    }
    // Store points in leaf order (b.perm[i]) for sequential zero-fault leaf scans!
    for (uint32_t p = 0; p < pts_parts; p++) {
        uint32_t pid = all[node_parts + perm_parts + inv_parts + p];
        uint32_t off = p * pts_epp;
        uint32_t cnt = (off + pts_epp <= n) ? pts_epp : (n - off);
        void* pbase = NULL;
        rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK)
            goto out;
        double* dst = (double*)pbase;
        for (uint32_t i = 0; i < cnt; i++) {
            uint32_t orig = b.perm[off + i];
            memcpy(dst + (size_t)i * dims, pts + (size_t)orig * dims, (size_t)dims * sizeof(double));
        }
        mds_part_release_rw(st, pid, 1);
    }

    sm = (mds_kd_smeta_t*)mds_store_smeta(st);
    sm->magic = MDS_KD_MAGIC;
    sm->n = n;
    sm->dims = dims;
    sm->num_nodes = b.nn;
    sm->node_parts = node_parts;
    sm->perm_parts = perm_parts;
    sm->inv_parts = inv_parts;
    sm->pts_parts = pts_parts;
    sm->nodes_epp = nodes_epp;
    sm->perm_epp = perm_epp;
    sm->pts_epp = pts_epp;
    mds_store_mark_meta_dirty(st);

out:
    free(b.perm);
    free(inv);
    free(b.nodes);
    return rc;
}

static int mds_kd_meta_ok(const mds_store_t* st, const mds_kd_smeta_t* sm)
{
    if (sm->magic != MDS_KD_MAGIC || sm->dims < 1u || sm->dims > MDS_KD_MAX_DIMS)
        return 0;
    if (sm->n == 0u)
        return 1;
    if (sm->num_nodes == 0u || sm->nodes_epp == 0u || sm->perm_epp == 0u || sm->pts_epp == 0u)
        return 0;
    size_t rlen = 0u;
    (void)mds_store_routing_ptr_const(st, &rlen);
    uint64_t need = ((uint64_t)sm->node_parts + sm->perm_parts + sm->inv_parts + sm->pts_parts) * 4ull;
    return need <= rlen;
}

int mds_kd_point(mds_store_t* st, uint32_t orig_idx, double* out_coords)
{
    if (!st || !out_coords)
        return MDS_ERR_INVALID;
    const mds_kd_smeta_t* sm = (const mds_kd_smeta_t*)mds_store_smeta_const(st);
    if (!mds_kd_meta_ok(st, sm))
        return MDS_ERR_CORRUPT;
    if (orig_idx >= sm->n)
        return MDS_ERR_NOTFOUND;

    mds_sp_rcache_t irc;
    mds_sp_rc_init(&irc, st, mds_kd_inv_pids(st, sm), sm->inv_parts, sm->perm_epp);
    uint32_t off = 0;
    int rc = mds_sp_pin(&irc, orig_idx, &off);
    if (rc != MDS_OK)
        return rc;
    uint32_t leaf_pos = ((const uint32_t*)irc.rc.base)[off];
    mds_sp_done(&irc);
    if (leaf_pos >= sm->n)
        return MDS_ERR_CORRUPT;

    mds_sp_rcache_t prc;
    mds_sp_rc_init(&prc, st, mds_kd_pts_pids(st, sm), sm->pts_parts, sm->pts_epp);
    rc = mds_sp_pin(&prc, leaf_pos, &off);
    if (rc != MDS_OK)
        return rc;
    memcpy(out_coords, ((const double*)prc.rc.base) + (size_t)off * sm->dims, (size_t)sm->dims * sizeof(double));
    mds_sp_done(&prc);
    return MDS_OK;
}

typedef struct {
    double dist;
    uint32_t idx;
} mds_kd_hit_t;

static int mds_kd_hit_worse(const mds_kd_hit_t* a, const mds_kd_hit_t* b)
{
    return a->dist > b->dist || (a->dist == b->dist && a->idx > b->idx);
}

static int mds_kd_hit_cmp(const void* a, const void* b)
{
    const mds_kd_hit_t* x = (const mds_kd_hit_t*)a;
    const mds_kd_hit_t* y = (const mds_kd_hit_t*)b;
    if (x->dist != y->dist)
        return x->dist < y->dist ? -1 : 1;
    return (x->idx > y->idx) - (x->idx < y->idx);
}

typedef struct {
    const mds_kd_smeta_t* sm;
    const double* q;
    mds_sp_rcache_t nrc;
    mds_sp_rcache_t prc;
    mds_sp_rcache_t xrc;
    mds_kd_hit_t* h;
    uint32_t n;
    uint32_t k;
    int err;
} mds_kd_knn_ctx_t;

static void mds_kd_knn_push(mds_kd_knn_ctx_t* c, double dist, uint32_t idx)
{
    mds_kd_hit_t x = { dist, idx };
    if (c->n < c->k) {
        uint32_t i = c->n++;
        while (i > 0u) {
            uint32_t p = (i - 1u) >> 1;
            if (!mds_kd_hit_worse(&x, &c->h[p]))
                break;
            c->h[i] = c->h[p];
            i = p;
        }
        c->h[i] = x;
        return;
    }
    if (!mds_kd_hit_worse(&c->h[0], &x))
        return;
    uint32_t i = 0u;
    for (;;) {
        uint32_t l = (i << 1) + 1u;
        uint32_t r = l + 1u;
        uint32_t m = i;
        const mds_kd_hit_t* mv = &x;
        if (l < c->n && mds_kd_hit_worse(&c->h[l], mv)) {
            m = l;
            mv = &c->h[l];
        }
        if (r < c->n && mds_kd_hit_worse(&c->h[r], mv))
            m = r;
        if (m == i)
            break;
        c->h[i] = c->h[m];
        i = m;
    }
    c->h[i] = x;
}

static void mds_kd_knn_rec(mds_kd_knn_ctx_t* c, int32_t ni, uint32_t depth)
{
    if (c->err != MDS_OK)
        return;
    if (depth >= 64u || ni < 0 || (uint32_t)ni >= c->sm->num_nodes) {
        c->err = MDS_ERR_CORRUPT;
        return;
    }
    uint32_t noff = 0;
    c->err = mds_sp_pin(&c->nrc, (uint32_t)ni, &noff);
    if (c->err != MDS_OK)
        return;
    mds_kd_node_t nd = ((const mds_kd_node_t*)c->nrc.rc.base)[noff];
    if (nd.l < 0) {
        if (nd.lo > nd.hi || nd.hi > c->sm->n) {
            c->err = MDS_ERR_CORRUPT;
            return;
        }
        uint32_t dims = c->sm->dims;
        for (uint32_t i = nd.lo; i < nd.hi; i++) {
            uint32_t poff = 0, xoff = 0;
            c->err = mds_sp_pin(&c->prc, i, &poff);
            if (c->err != MDS_OK)
                return;
            c->err = mds_sp_pin(&c->xrc, i, &xoff);
            if (c->err != MDS_OK)
                return;
            const double* pt = ((const double*)c->xrc.rc.base) + (size_t)xoff * dims;
            double dist = mds_sp_l2_dist(pt, c->q, dims);
            mds_kd_knn_push(c, dist, ((const uint32_t*)c->prc.rc.base)[poff]);
        }
        return;
    }
    if (nd.dim >= c->sm->dims) {
        c->err = MDS_ERR_CORRUPT;
        return;
    }
    double diff = c->q[nd.dim] - nd.split;
    int32_t first = diff < 0.0 ? nd.l : nd.r;
    int32_t second = diff < 0.0 ? nd.r : nd.l;
    mds_kd_knn_rec(c, first, depth + 1u);
    if (c->err == MDS_OK && (c->n < c->k || fabs(diff) <= c->h[0].dist))
        mds_kd_knn_rec(c, second, depth + 1u);
}

int mds_kd_knn(mds_store_t* st, const double* query, uint32_t k, int32_t* out_idx, double* out_dist, uint32_t* out_n)
{
    if (!st || !query || !out_n)
        return MDS_ERR_INVALID;
    const mds_kd_smeta_t* sm = (const mds_kd_smeta_t*)mds_store_smeta_const(st);
    if (!mds_kd_meta_ok(st, sm))
        return MDS_ERR_CORRUPT;
    for (uint32_t d = 0; d < sm->dims; d++) {
        if (isnan(query[d]))
            return MDS_ERR_INVALID;
    }
    if (sm->n == 0u || k == 0u) {
        *out_n = 0u;
        return MDS_OK;
    }
    if (k > sm->n)
        k = sm->n;
    mds_kd_hit_t* heap = (mds_kd_hit_t*)malloc((size_t)k * sizeof(mds_kd_hit_t));
    if (!heap)
        return MDS_ERR_OOM;

    mds_kd_knn_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.sm = sm;
    ctx.q = query;
    mds_sp_rc_init(&ctx.nrc, st, mds_kd_node_pids(st), sm->node_parts, sm->nodes_epp);
    mds_sp_rc_init(&ctx.prc, st, mds_kd_perm_pids(st, sm), sm->perm_parts, sm->perm_epp);
    mds_sp_rc_init(&ctx.xrc, st, mds_kd_pts_pids(st, sm), sm->pts_parts, sm->pts_epp);
    ctx.h = heap;
    ctx.k = k;
    ctx.err = MDS_OK;
    mds_kd_knn_rec(&ctx, 0, 0u);
    mds_sp_done(&ctx.nrc);
    mds_sp_done(&ctx.prc);
    mds_sp_done(&ctx.xrc);

    if (ctx.err == MDS_OK) {
        qsort(heap, ctx.n, sizeof(mds_kd_hit_t), mds_kd_hit_cmp);
        for (uint32_t i = 0; i < ctx.n; i++) {
            if (out_idx)
                out_idx[i] = (int32_t)heap[i].idx;
            if (out_dist)
                out_dist[i] = heap[i].dist;
        }
        *out_n = ctx.n;
    }
    free(heap);
    return ctx.err;
}

int mds_kd_nearest(mds_store_t* st, const double* query, int32_t* out_idx)
{
    if (!st || !query || !out_idx)
        return MDS_ERR_INVALID;
    *out_idx = -1;
    uint32_t got = 0u;
    int32_t idx = -1;
    double d = 0.0;
    int rc = mds_kd_knn(st, query, 1u, &idx, &d, &got);
    if (rc != MDS_OK)
        return rc;
    if (got > 0u)
        *out_idx = idx;
    return MDS_OK;
}

typedef struct {
    const mds_kd_smeta_t* sm;
    const double* q;
    const double* lo;
    const double* hi;
    double r;
    mds_sp_rcache_t nrc;
    mds_sp_rcache_t prc;
    mds_sp_rcache_t xrc;
    mds_kd_hit_t* h;
    uint32_t n;
    uint32_t cap;
    int err;
} mds_kd_list_ctx_t;

static void mds_kd_list_push(mds_kd_list_ctx_t* c, double dist, uint32_t idx)
{
    if (c->err != MDS_OK)
        return;
    if (c->n == c->cap) {
        uint32_t nc = c->cap ? (c->cap << 1) : 32u;
        mds_kd_hit_t* nh = (mds_kd_hit_t*)realloc(c->h, (size_t)nc * sizeof(mds_kd_hit_t));
        if (!nh) {
            c->err = MDS_ERR_OOM;
            return;
        }
        c->h = nh;
        c->cap = nc;
    }
    c->h[c->n].dist = dist;
    c->h[c->n].idx = idx;
    c->n++;
}

static void mds_kd_radius_rec(mds_kd_list_ctx_t* c, int32_t ni, uint32_t depth)
{
    if (c->err != MDS_OK)
        return;
    if (depth >= 64u || ni < 0 || (uint32_t)ni >= c->sm->num_nodes) {
        c->err = MDS_ERR_CORRUPT;
        return;
    }
    uint32_t noff = 0;
    c->err = mds_sp_pin(&c->nrc, (uint32_t)ni, &noff);
    if (c->err != MDS_OK)
        return;
    mds_kd_node_t nd = ((const mds_kd_node_t*)c->nrc.rc.base)[noff];
    if (nd.l < 0) {
        if (nd.lo > nd.hi || nd.hi > c->sm->n) {
            c->err = MDS_ERR_CORRUPT;
            return;
        }
        uint32_t dims = c->sm->dims;
        for (uint32_t i = nd.lo; i < nd.hi && c->err == MDS_OK; i++) {
            uint32_t poff = 0, xoff = 0;
            c->err = mds_sp_pin(&c->prc, i, &poff);
            if (c->err != MDS_OK)
                return;
            c->err = mds_sp_pin(&c->xrc, i, &xoff);
            if (c->err != MDS_OK)
                return;
            const double* pt = ((const double*)c->xrc.rc.base) + (size_t)xoff * dims;
            double dist = mds_sp_l2_dist(pt, c->q, dims);
            if (dist <= c->r)
                mds_kd_list_push(c, dist, ((const uint32_t*)c->prc.rc.base)[poff]);
        }
        return;
    }
    if (nd.dim >= c->sm->dims) {
        c->err = MDS_ERR_CORRUPT;
        return;
    }
    double diff = c->q[nd.dim] - nd.split;
    if (diff <= 0.0 || fabs(diff) <= c->r)
        mds_kd_radius_rec(c, nd.l, depth + 1u);
    if (c->err == MDS_OK && (diff >= 0.0 || fabs(diff) <= c->r))
        mds_kd_radius_rec(c, nd.r, depth + 1u);
}

int mds_kd_radius(mds_store_t* st, const double* query, double r, int32_t** out_idx, double** out_dist, uint32_t* out_n)
{
    if (!st || !query || !out_idx || !out_dist || !out_n || isnan(r) || r < 0.0)
        return MDS_ERR_INVALID;
    *out_idx = NULL;
    *out_dist = NULL;
    *out_n = 0u;
    const mds_kd_smeta_t* sm = (const mds_kd_smeta_t*)mds_store_smeta_const(st);
    if (!mds_kd_meta_ok(st, sm))
        return MDS_ERR_CORRUPT;
    for (uint32_t d = 0; d < sm->dims; d++) {
        if (isnan(query[d]))
            return MDS_ERR_INVALID;
    }
    if (sm->n == 0u)
        return MDS_OK;

    mds_kd_list_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.sm = sm;
    ctx.q = query;
    ctx.r = r;
    mds_sp_rc_init(&ctx.nrc, st, mds_kd_node_pids(st), sm->node_parts, sm->nodes_epp);
    mds_sp_rc_init(&ctx.prc, st, mds_kd_perm_pids(st, sm), sm->perm_parts, sm->perm_epp);
    mds_sp_rc_init(&ctx.xrc, st, mds_kd_pts_pids(st, sm), sm->pts_parts, sm->pts_epp);
    ctx.err = MDS_OK;
    mds_kd_radius_rec(&ctx, 0, 0u);
    mds_sp_done(&ctx.nrc);
    mds_sp_done(&ctx.prc);
    mds_sp_done(&ctx.xrc);

    if (ctx.err != MDS_OK) {
        free(ctx.h);
        return ctx.err;
    }
    if (ctx.n > 0u) {
        qsort(ctx.h, ctx.n, sizeof(mds_kd_hit_t), mds_kd_hit_cmp);
        int32_t* idx = (int32_t*)malloc((size_t)ctx.n * sizeof(int32_t));
        double* dist = (double*)malloc((size_t)ctx.n * sizeof(double));
        if (!idx || !dist) {
            free(idx);
            free(dist);
            free(ctx.h);
            return MDS_ERR_OOM;
        }
        for (uint32_t i = 0; i < ctx.n; i++) {
            idx[i] = (int32_t)ctx.h[i].idx;
            dist[i] = ctx.h[i].dist;
        }
        *out_idx = idx;
        *out_dist = dist;
        *out_n = ctx.n;
    }
    free(ctx.h);
    return MDS_OK;
}

static void mds_kd_box_rec(mds_kd_list_ctx_t* c, int32_t ni, uint32_t depth)
{
    if (c->err != MDS_OK)
        return;
    if (depth >= 64u || ni < 0 || (uint32_t)ni >= c->sm->num_nodes) {
        c->err = MDS_ERR_CORRUPT;
        return;
    }
    uint32_t noff = 0;
    c->err = mds_sp_pin(&c->nrc, (uint32_t)ni, &noff);
    if (c->err != MDS_OK)
        return;
    mds_kd_node_t nd = ((const mds_kd_node_t*)c->nrc.rc.base)[noff];
    if (nd.l < 0) {
        if (nd.lo > nd.hi || nd.hi > c->sm->n) {
            c->err = MDS_ERR_CORRUPT;
            return;
        }
        uint32_t dims = c->sm->dims;
        for (uint32_t i = nd.lo; i < nd.hi && c->err == MDS_OK; i++) {
            uint32_t poff = 0, xoff = 0;
            c->err = mds_sp_pin(&c->prc, i, &poff);
            if (c->err != MDS_OK)
                return;
            c->err = mds_sp_pin(&c->xrc, i, &xoff);
            if (c->err != MDS_OK)
                return;
            const double* pt = ((const double*)c->xrc.rc.base) + (size_t)xoff * dims;
            uint32_t d = 0;
            for (; d < dims; d++) {
                if (pt[d] < c->lo[d] || pt[d] > c->hi[d])
                    break;
            }
            if (d == dims) {
                uint32_t orig = ((const uint32_t*)c->prc.rc.base)[poff];
                mds_kd_list_push(c, (double)orig, orig);
            }
        }
        return;
    }
    if (nd.dim >= c->sm->dims) {
        c->err = MDS_ERR_CORRUPT;
        return;
    }
    if (c->lo[nd.dim] <= nd.split)
        mds_kd_box_rec(c, nd.l, depth + 1u);
    if (c->err == MDS_OK && c->hi[nd.dim] >= nd.split)
        mds_kd_box_rec(c, nd.r, depth + 1u);
}

int mds_kd_box(mds_store_t* st, const double* lo, const double* hi, int32_t** out_idx, uint32_t* out_n)
{
    if (!st || !lo || !hi || !out_idx || !out_n)
        return MDS_ERR_INVALID;
    *out_idx = NULL;
    *out_n = 0u;
    const mds_kd_smeta_t* sm = (const mds_kd_smeta_t*)mds_store_smeta_const(st);
    if (!mds_kd_meta_ok(st, sm))
        return MDS_ERR_CORRUPT;
    if (sm->n == 0u)
        return MDS_OK;
    for (uint32_t d = 0; d < sm->dims; d++) {
        if (isnan(lo[d]) || isnan(hi[d]))
            return MDS_ERR_INVALID;
        if (lo[d] > hi[d])
            return MDS_OK;
    }

    mds_kd_list_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.sm = sm;
    ctx.lo = lo;
    ctx.hi = hi;
    mds_sp_rc_init(&ctx.nrc, st, mds_kd_node_pids(st), sm->node_parts, sm->nodes_epp);
    mds_sp_rc_init(&ctx.prc, st, mds_kd_perm_pids(st, sm), sm->perm_parts, sm->perm_epp);
    mds_sp_rc_init(&ctx.xrc, st, mds_kd_pts_pids(st, sm), sm->pts_parts, sm->pts_epp);
    ctx.err = MDS_OK;
    mds_kd_box_rec(&ctx, 0, 0u);
    mds_sp_done(&ctx.nrc);
    mds_sp_done(&ctx.prc);
    mds_sp_done(&ctx.xrc);

    if (ctx.err != MDS_OK) {
        free(ctx.h);
        return ctx.err;
    }
    if (ctx.n > 0u) {
        qsort(ctx.h, ctx.n, sizeof(mds_kd_hit_t), mds_kd_hit_cmp);
        int32_t* idx = (int32_t*)malloc((size_t)ctx.n * sizeof(int32_t));
        if (!idx) {
            free(ctx.h);
            return MDS_ERR_OOM;
        }
        for (uint32_t i = 0; i < ctx.n; i++)
            idx[i] = (int32_t)ctx.h[i].idx;
        *out_idx = idx;
        *out_n = ctx.n;
    }
    free(ctx.h);
    return MDS_OK;
}

// ============================================================================
// BKDTree (Lucene-compatible partitioned BKD: f64 / i64 / ip / latlon)
// ============================================================================

void mds_bkd_enc_f64(double x, uint8_t* out)
{
    uint64_t u;
    if (x != x) {
        u = 0x7FF8000000000000ull;
    } else {
        if (x == 0.0)
            x = 0.0;
        memcpy(&u, &x, 8);
    }
    u = (u >> 63) ? ~u : (u ^ 0x8000000000000000ull);
    for (int i = 7; i >= 0; i--) {
        out[i] = (uint8_t)u;
        u >>= 8;
    }
}

void mds_bkd_enc_i64(int64_t x, uint8_t* out)
{
    uint64_t u = (uint64_t)x ^ 0x8000000000000000ull;
    for (int i = 7; i >= 0; i--) {
        out[i] = (uint8_t)u;
        u >>= 8;
    }
}

double mds_bkd_dec_f64(const uint8_t* p)
{
    uint64_t u = 0;
    for (int i = 0; i < 8; i++)
        u = (u << 8) | p[i];
    u = (u >> 63) ? (u ^ 0x8000000000000000ull) : ~u;
    double x;
    memcpy(&x, &u, 8);
    return x;
}

int64_t mds_bkd_dec_i64(const uint8_t* p)
{
    uint64_t u = 0;
    for (int i = 0; i < 8; i++)
        u = (u << 8) | p[i];
    return (int64_t)(u ^ 0x8000000000000000ull);
}

static inline uint32_t mds_bkd_leaf_start(uint32_t n, uint32_t nleaves, uint32_t leaf)
{
    return (uint32_t)(((uint64_t)n * leaf) / nleaves);
}

typedef struct {
    uint8_t* rec;
    uint8_t* split;
    uint8_t* sdim;
    uint32_t rs;
    uint32_t kb;
    uint32_t bpd;
    uint32_t dims;
    uint32_t n;
    uint32_t nleaves;
    uint64_t rng;
    uint8_t tmp[MDS_BKD_MAX_KEY + 4u];
    uint8_t piv[MDS_BKD_MAX_BPD];
} mds_bkd_bctx_t;

static inline const uint8_t* mds_bkd_rk(const mds_bkd_bctx_t* b, uint32_t i, uint32_t dim)
{
    return b->rec + (size_t)i * b->rs + (size_t)dim * b->bpd;
}

static void mds_bkd_swap(mds_bkd_bctx_t* b, uint32_t i, uint32_t j)
{
    if (i == j)
        return;
    memcpy(b->tmp, b->rec + (size_t)i * b->rs, b->rs);
    memcpy(b->rec + (size_t)i * b->rs, b->rec + (size_t)j * b->rs, b->rs);
    memcpy(b->rec + (size_t)j * b->rs, b->tmp, b->rs);
}

static void mds_bkd_select(mds_bkd_bctx_t* b, uint32_t lo, uint32_t hi, uint32_t k, uint32_t dim)
{
    while (hi - lo > 1u) {
        uint32_t p = lo + (uint32_t)(mds_sp_rng(&b->rng) % (hi - lo));
        uint32_t lt = lo, i = lo, gt = hi;
        mds_bkd_copy_bpd(b->piv, mds_bkd_rk(b, p, dim), b->bpd);
        while (i < gt) {
            int c = mds_bkd_cmp_bpd(mds_bkd_rk(b, i, dim), b->piv, b->bpd);
            if (c < 0)
                mds_bkd_swap(b, lt++, i++);
            else if (c > 0)
                mds_bkd_swap(b, i, --gt);
            else
                i++;
        }
        if (k < lt)
            hi = lt;
        else if (k >= gt)
            lo = gt;
        else
            return;
    }
}

static void mds_bkd_span(const uint8_t* lo, const uint8_t* hi, uint32_t n, uint8_t* out)
{
    int borrow = 0;
    uint32_t i = n;
    while (i-- > 0u) {
        int v = (int)hi[i] - (int)lo[i] - borrow;
        borrow = v < 0;
        out[i] = (uint8_t)(v + (borrow ? 256 : 0));
    }
}

static uint32_t mds_bkd_pick_dim(const mds_bkd_bctx_t* b, uint32_t lo, uint32_t hi)
{
    if (b->dims == 1u)
        return 0u;
    uint8_t mn[MDS_BKD_MAX_KEY], mx[MDS_BKD_MAX_KEY], best[MDS_BKD_MAX_BPD], cur[MDS_BKD_MAX_BPD];
    memcpy(mn, b->rec + (size_t)lo * b->rs, b->kb);
    memcpy(mx, mn, b->kb);
    for (uint32_t i = lo + 1u; i < hi; i++) {
        for (uint32_t d = 0; d < b->dims; d++) {
            const uint8_t* k = mds_bkd_rk(b, i, d);
            uint32_t off = d * b->bpd;
            if (mds_bkd_cmp_bpd(k, mn + off, b->bpd) < 0)
                mds_bkd_copy_bpd(mn + off, k, b->bpd);
            else if (mds_bkd_cmp_bpd(k, mx + off, b->bpd) > 0)
                mds_bkd_copy_bpd(mx + off, k, b->bpd);
        }
    }
    uint32_t bd = 0u;
    for (uint32_t d = 0; d < b->dims; d++) {
        mds_bkd_span(mn + d * b->bpd, mx + d * b->bpd, b->bpd, cur);
        if (d == 0u || mds_bkd_cmp_bpd(cur, best, b->bpd) > 0) {
            mds_bkd_copy_bpd(best, cur, b->bpd);
            bd = d;
        }
    }
    return bd;
}

static void mds_bkd_build_node(mds_bkd_bctx_t* b, uint32_t node, uint32_t la, uint32_t lz)
{
    if (node >= b->nleaves)
        return;
    uint32_t lo = mds_bkd_leaf_start(b->n, b->nleaves, la);
    uint32_t hi = mds_bkd_leaf_start(b->n, b->nleaves, lz);
    uint32_t lm = la + ((lz - la) >> 1);
    uint32_t mid = mds_bkd_leaf_start(b->n, b->nleaves, lm);
    uint32_t dim = mds_bkd_pick_dim(b, lo, hi);
    mds_bkd_select(b, lo, hi, mid, dim);
    b->sdim[node] = (uint8_t)dim;
    memcpy(b->split + (size_t)node * b->bpd, mds_bkd_rk(b, mid, dim), b->bpd);
    mds_bkd_build_node(b, 2u * node, la, lm);
    mds_bkd_build_node(b, 2u * node + 1u, lm, lz);
}

static const uint32_t* mds_bkd_key_pids(const mds_store_t* st)
{
    return (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
}

static const uint32_t* mds_bkd_doc_pids(const mds_store_t* st, const mds_bkd_smeta_t* sm)
{
    return mds_bkd_key_pids(st) + sm->key_parts;
}

static const uint8_t* mds_bkd_splits(const mds_store_t* st, const mds_bkd_smeta_t* sm)
{
    return ((const uint8_t*)mds_store_routing_ptr_const(st, NULL)) + sm->split_off;
}

static const uint8_t* mds_bkd_sdims(const mds_store_t* st, const mds_bkd_smeta_t* sm)
{
    return ((const uint8_t*)mds_store_routing_ptr_const(st, NULL)) + sm->sdim_off;
}

int mds_bkd_init(mds_store_t* st, mds_bkd_type_t type, uint32_t dims, uint32_t bpd, uint32_t leaf_size,
    const uint8_t* keys, const uint32_t* docs, uint32_t n)
{
    if (!st || dims < 1u || dims > MDS_BKD_MAX_DIMS || bpd < 1u || bpd > MDS_BKD_MAX_BPD
        || dims * bpd > MDS_BKD_MAX_KEY || leaf_size < 2u || leaf_size > MDS_BKD_MAX_LEAF)
        return MDS_ERR_INVALID;
    mds_bkd_smeta_t* sm = (mds_bkd_smeta_t*)mds_store_smeta(st);
    if (sm->magic == MDS_BKD_MAGIC)
        return MDS_OK;

    uint32_t kb = dims * bpd;
    uint32_t L = 0u;
    if (n > 0u) {
        L = 1u;
        while ((uint64_t)L * leaf_size < n)
            L <<= 1;
    }

    mds_bkd_bctx_t b;
    memset(&b, 0, sizeof(b));
    b.rs = kb + 4u;
    b.kb = kb;
    b.bpd = bpd;
    b.dims = dims;
    b.n = n;
    b.nleaves = L;
    b.rng = 0x9e3779b97f4a7c15ull;

    uint8_t minp[MDS_BKD_MAX_KEY];
    uint8_t maxp[MDS_BKD_MAX_KEY];
    memset(minp, 0, sizeof(minp));
    memset(maxp, 0, sizeof(maxp));

    if (n > 0u) {
        if ((size_t)n > SIZE_MAX / (b.rs ? b.rs : 1u))
            return MDS_ERR_OOM;
        b.rec = (uint8_t*)malloc((size_t)n * b.rs);
        b.split = (uint8_t*)calloc((size_t)L, bpd);
        b.sdim = (uint8_t*)calloc((size_t)L, 1u);
        if (!b.rec || !b.split || !b.sdim) {
            free(b.rec);
            free(b.split);
            free(b.sdim);
            return MDS_ERR_OOM;
        }
        for (uint32_t i = 0; i < n; i++) {
            memcpy(b.rec + (size_t)i * b.rs, keys + (size_t)i * kb, kb);
            memcpy(b.rec + (size_t)i * b.rs + kb, &docs[i], 4u);
        }
        mds_bkd_build_node(&b, 1u, 0u, L);
        memcpy(minp, b.rec, kb);
        memcpy(maxp, b.rec, kb);
        for (uint32_t i = 1u; i < n; i++) {
            for (uint32_t d = 0; d < dims; d++) {
                const uint8_t* k = mds_bkd_rk(&b, i, d);
                uint32_t off = d * bpd;
                if (memcmp(k, minp + off, bpd) < 0)
                    memcpy(minp + off, k, bpd);
                if (memcmp(k, maxp + off, bpd) > 0)
                    memcpy(maxp + off, k, bpd);
            }
        }
    }

    uint32_t psize = mds_store_part_size(st);
    uint32_t keys_epp = psize / kb;
    uint32_t docs_epp = psize / 4u;
    uint32_t key_parts = n ? ((n + keys_epp - 1u) / keys_epp) : 0u;
    uint32_t doc_parts = n ? ((n + docs_epp - 1u) / docs_epp) : 0u;
    uint32_t pids_bytes = (key_parts + doc_parts) * 4u;
    uint32_t split_off = (pids_bytes + 7u) & ~7u;
    uint32_t split_bytes = L * bpd;
    uint32_t sdim_off = split_off + split_bytes;
    size_t rout_bytes = (size_t)sdim_off + L;

    int rc = mds_store_routing_resize(st, rout_bytes);
    if (rc != MDS_OK)
        goto out;
    for (uint32_t i = 0; i < key_parts + doc_parts; i++) {
        uint32_t pid = MDS_INVALID_ID;
        rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pid);
        if (rc != MDS_OK)
            goto out;
        ((uint32_t*)mds_store_routing_ptr(st, NULL))[i] = pid;
    }

    if (L > 0u) {
        uint8_t* rbase = (uint8_t*)mds_store_routing_ptr(st, NULL);
        memcpy(rbase + split_off, b.split, split_bytes);
        memcpy(rbase + sdim_off, b.sdim, L);
    }

    const uint32_t* all = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    for (uint32_t p = 0; p < key_parts; p++) {
        uint32_t pid = all[p];
        uint32_t off = p * keys_epp;
        uint32_t cnt = (off + keys_epp <= n) ? keys_epp : (n - off);
        void* pbase = NULL;
        rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK)
            goto out;
        uint8_t* dst = (uint8_t*)pbase;
        for (uint32_t i = 0; i < cnt; i++)
            memcpy(dst + (size_t)i * kb, b.rec + (size_t)(off + i) * b.rs, kb);
        mds_part_release_rw(st, pid, 1);
    }
    for (uint32_t p = 0; p < doc_parts; p++) {
        uint32_t pid = all[key_parts + p];
        uint32_t off = p * docs_epp;
        uint32_t cnt = (off + docs_epp <= n) ? docs_epp : (n - off);
        void* pbase = NULL;
        rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK)
            goto out;
        uint32_t* dst = (uint32_t*)pbase;
        for (uint32_t i = 0; i < cnt; i++)
            memcpy(&dst[i], b.rec + (size_t)(off + i) * b.rs + kb, 4u);
        mds_part_release_rw(st, pid, 1);
    }

    sm = (mds_bkd_smeta_t*)mds_store_smeta(st);
    sm->magic = MDS_BKD_MAGIC;
    sm->type = (uint32_t)type;
    sm->dims = dims;
    sm->bpd = bpd;
    sm->kb = kb;
    sm->leaf_size = leaf_size;
    sm->n = n;
    sm->nleaves = L;
    sm->key_parts = key_parts;
    sm->doc_parts = doc_parts;
    sm->keys_epp = keys_epp;
    sm->docs_epp = docs_epp;
    sm->split_off = split_off;
    sm->sdim_off = sdim_off;
    memcpy(sm->minp, minp, kb);
    memcpy(sm->maxp, maxp, kb);
    mds_store_mark_meta_dirty(st);

out:
    free(b.rec);
    free(b.split);
    free(b.sdim);
    return rc;
}

enum { MDS_BKD_OUTSIDE = 0, MDS_BKD_CROSSES = 1, MDS_BKD_INSIDE = 2 };

typedef int (*mds_bkd_rel_fn)(const void* q, const uint8_t* cmin, const uint8_t* cmax);
typedef int (*mds_bkd_hit_fn)(const void* q, const uint8_t* key);

typedef struct {
    uint32_t* v;
    size_t n;
    size_t cap;
    uint64_t count_only;
    int is_count_only;
} mds_bkd_sink_t;

static int mds_bkd_sink_push_one(mds_bkd_sink_t* s, uint32_t doc)
{
    if (s->is_count_only) {
        s->count_only++;
        return MDS_OK;
    }
    if (s->n == s->cap) {
        size_t nc = s->cap ? (s->cap << 1) : 256u;
        uint32_t* nv = (uint32_t*)realloc(s->v, nc * sizeof(uint32_t));
        if (!nv)
            return MDS_ERR_OOM;
        s->v = nv;
        s->cap = nc;
    }
    s->v[s->n++] = doc;
    return MDS_OK;
}

typedef struct {
    const mds_bkd_smeta_t* sm;
    const uint8_t* splits;
    const uint8_t* sdims;
    mds_sp_rcache_t krc;
    mds_sp_rcache_t drc;
    mds_bkd_rel_fn rel;
    mds_bkd_hit_fn hit;
    const void* q;
    mds_bkd_sink_t* sink;
    uint8_t cmin[MDS_BKD_MAX_KEY];
    uint8_t cmax[MDS_BKD_MAX_KEY];
} mds_bkd_qctx_t;

static int mds_bkd_meta_ok(const mds_store_t* st, const mds_bkd_smeta_t* sm)
{
    if (sm->magic != MDS_BKD_MAGIC || sm->dims < 1u || sm->dims > MDS_BKD_MAX_DIMS
        || sm->bpd < 1u || sm->bpd > MDS_BKD_MAX_BPD || sm->kb != sm->dims * sm->bpd
        || sm->kb > MDS_BKD_MAX_KEY)
        return 0;
    if (sm->n == 0u)
        return 1;
    if (sm->nleaves == 0u || sm->nleaves > (1u << 30) || !mds_is_pow2_u32(sm->nleaves)
        || sm->keys_epp == 0u || sm->docs_epp == 0u)
        return 0;
    size_t rlen = 0u;
    (void)mds_store_routing_ptr_const(st, &rlen);
    uint64_t pids_bytes = ((uint64_t)sm->key_parts + sm->doc_parts) * 4ull;
    if (pids_bytes > rlen)
        return 0;
    if ((uint64_t)sm->split_off + (uint64_t)sm->nleaves * sm->bpd > rlen)
        return 0;
    if ((uint64_t)sm->sdim_off + sm->nleaves > rlen)
        return 0;
    return 1;
}

static int mds_bkd_visit(mds_bkd_qctx_t* c, uint32_t node, uint32_t depth)
{
    const mds_bkd_smeta_t* sm = c->sm;
    if (depth >= 32u)
        return MDS_ERR_CORRUPT;
    int r = c->rel(c->q, c->cmin, c->cmax);
    if (r == MDS_BKD_OUTSIDE)
        return MDS_OK;
    if (r == MDS_BKD_INSIDE) {
        uint32_t a = node, z = node;
        while (a < sm->nleaves) {
            a <<= 1;
            z = (z << 1) + 1u;
        }
        a = mds_bkd_leaf_start(sm->n, sm->nleaves, a - sm->nleaves);
        z = mds_bkd_leaf_start(sm->n, sm->nleaves, z - sm->nleaves + 1u);
        uint32_t take_tot = z - a;
        if (c->sink->is_count_only) {
            c->sink->count_only += take_tot;
            return MDS_OK;
        }
        if (take_tot == 0u)
            return MDS_OK;
        if (c->sink->n + take_tot > c->sink->cap) {
            size_t nc = c->sink->cap ? c->sink->cap : 64u;
            while (nc < c->sink->n + take_tot) {
                if (nc > SIZE_MAX / (2u * sizeof(uint32_t)))
                    return MDS_ERR_OOM;
                nc <<= 1;
            }
            uint32_t* nv = (uint32_t*)realloc(c->sink->v, nc * sizeof(uint32_t));
            if (!nv)
                return MDS_ERR_OOM;
            c->sink->v = nv;
            c->sink->cap = nc;
        }
        uint32_t cur = a;
        while (cur < z) {
            uint32_t doff = 0;
            int rc = mds_sp_pin(&c->drc, cur, &doff);
            if (rc != MDS_OK)
                return rc;
            uint32_t chunk = c->drc.epp - doff;
            if (chunk > z - cur)
                chunk = z - cur;
            memcpy(c->sink->v + c->sink->n, ((const uint32_t*)c->drc.rc.base) + doff,
                (size_t)chunk * sizeof(uint32_t));
            c->sink->n += chunk;
            cur += chunk;
        }
        return MDS_OK;
    }
    if (node >= sm->nleaves) {
        uint32_t a = mds_bkd_leaf_start(sm->n, sm->nleaves, node - sm->nleaves);
        uint32_t z = mds_bkd_leaf_start(sm->n, sm->nleaves, node - sm->nleaves + 1u);
        for (uint32_t i = a; i < z; i++) {
            uint32_t koff = 0;
            int rc = mds_sp_pin(&c->krc, i, &koff);
            if (rc != MDS_OK)
                return rc;
            const uint8_t* kp = ((const uint8_t*)c->krc.rc.base) + (size_t)koff * sm->kb;
            if (c->hit(c->q, kp)) {
                if (c->sink->is_count_only) {
                    c->sink->count_only++;
                } else {
                    uint32_t doff = 0;
                    rc = mds_sp_pin(&c->drc, i, &doff);
                    if (rc != MDS_OK)
                        return rc;
                    rc = mds_bkd_sink_push_one(c->sink, ((const uint32_t*)c->drc.rc.base)[doff]);
                    if (rc != MDS_OK)
                        return rc;
                }
            }
        }
        return MDS_OK;
    }
    uint32_t dim = c->sdims[node];
    if (dim >= sm->dims)
        return MDS_ERR_CORRUPT;
    uint32_t off = dim * sm->bpd;
    uint8_t save[MDS_BKD_MAX_BPD] = { 0 };
    const uint8_t* sp = c->splits + (size_t)node * sm->bpd;
    mds_bkd_copy_bpd(save, c->cmax + off, sm->bpd);
    mds_bkd_copy_bpd(c->cmax + off, sp, sm->bpd);
    int rc = mds_bkd_visit(c, 2u * node, depth + 1u);
    mds_bkd_copy_bpd(c->cmax + off, save, sm->bpd);
    if (rc != MDS_OK)
        return rc;
    mds_bkd_copy_bpd(save, c->cmin + off, sm->bpd);
    mds_bkd_copy_bpd(c->cmin + off, sp, sm->bpd);
    rc = mds_bkd_visit(c, 2u * node + 1u, depth + 1u);
    mds_bkd_copy_bpd(c->cmin + off, save, sm->bpd);
    return rc;
}

static int mds_bkd_dedup_sort(uint32_t* v, size_t n, uint32_t** out_v, size_t* out_n)
{
    if (n == 0u) {
        free(v);
        *out_v = NULL;
        *out_n = 0u;
        return MDS_OK;
    }
    if (n == 1u) {
        *out_v = v;
        *out_n = 1u;
        return MDS_OK;
    }
    if (n <= 64u) {
        // Zero-allocation insertion sort in L1 for small range hits
        for (size_t i = 1u; i < n; i++) {
            uint32_t key = v[i];
            size_t j = i;
            while (j > 0u && v[j - 1u] > key) {
                v[j] = v[j - 1u];
                j--;
            }
            v[j] = key;
        }
        size_t out_len = 1u;
        for (size_t i = 1u; i < n; i++) {
            if (v[i] != v[out_len - 1u])
                v[out_len++] = v[i];
        }
        *out_v = v;
        *out_n = out_len;
        return MDS_OK;
    }
    if (n <= 512u) {
        // Zero-allocation in-place heapsort for medium range hits
        for (size_t i = n >> 1; i-- > 0u;) {
            size_t r = i;
            uint32_t x = v[r];
            for (;;) {
                size_t l = (r << 1) + 1u;
                if (l >= n)
                    break;
                size_t c = (l + 1u < n && v[l + 1u] > v[l]) ? (l + 1u) : l;
                if (v[c] <= x)
                    break;
                v[r] = v[c];
                r = c;
            }
            v[r] = x;
        }
        for (size_t end = n; end-- > 1u;) {
            uint32_t x = v[end];
            v[end] = v[0];
            size_t r = 0u;
            for (;;) {
                size_t l = (r << 1) + 1u;
                if (l >= end)
                    break;
                size_t c = (l + 1u < end && v[l + 1u] > v[l]) ? (l + 1u) : l;
                if (v[c] <= x)
                    break;
                v[r] = v[c];
                r = c;
            }
            v[r] = x;
        }
        size_t out_len = 1u;
        for (size_t i = 1u; i < n; i++) {
            if (v[i] != v[out_len - 1u])
                v[out_len++] = v[i];
        }
        *out_v = v;
        *out_n = out_len;
        return MDS_OK;
    }
    // 4-pass 8-bit stack radix sort (1 KiB L1 buckets, zero heap bucket alloc, skips constant bytes)
    uint32_t* tmp = (uint32_t*)malloc(n * sizeof(uint32_t));
    if (!tmp) {
        free(v);
        return MDS_ERR_OOM;
    }
    uint32_t or_diff = 0u;
    uint32_t first = v[0];
    for (size_t i = 1u; i < n; i++)
        or_diff |= (v[i] ^ first);
    uint32_t* src = v;
    uint32_t* dst = tmp;
    uint32_t cnt[257];
    for (int pass = 0; pass < 4; pass++) {
        int sh = pass * 8;
        if (((or_diff >> sh) & 0xFFu) == 0u)
            continue;
        memset(cnt, 0, sizeof(cnt));
        for (size_t i = 0; i < n; i++)
            cnt[((src[i] >> sh) & 0xFFu) + 1u]++;
        for (size_t i = 1u; i <= 256u; i++)
            cnt[i] += cnt[i - 1u];
        for (size_t i = 0; i < n; i++)
            dst[cnt[(src[i] >> sh) & 0xFFu]++] = src[i];
        uint32_t* sw = src;
        src = dst;
        dst = sw;
    }
    if (src != v)
        memcpy(v, src, n * sizeof(uint32_t));
    free(tmp);
    size_t out_len = 1u;
    for (size_t i = 1u; i < n; i++) {
        if (v[i] != v[out_len - 1u])
            v[out_len++] = v[i];
    }
    *out_v = v;
    *out_n = out_len;
    return MDS_OK;
}

static int mds_bkd_run_query(mds_store_t* st, mds_bkd_rel_fn rel, mds_bkd_hit_fn hit, const void* q,
    int count_only, uint32_t** out_docs, size_t* out_n, uint64_t* out_cnt)
{
    const mds_bkd_smeta_t* sm = (const mds_bkd_smeta_t*)mds_store_smeta_const(st);
    if (out_docs)
        *out_docs = NULL;
    if (out_n)
        *out_n = 0u;
    if (out_cnt)
        *out_cnt = 0u;
    if (!mds_bkd_meta_ok(st, sm))
        return MDS_ERR_CORRUPT;
    if (sm->n == 0u)
        return MDS_OK;

    mds_bkd_sink_t sink = { NULL, 0u, 0u, 0u, count_only };
    mds_bkd_qctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.sm = sm;
    ctx.splits = mds_bkd_splits(st, sm);
    ctx.sdims = mds_bkd_sdims(st, sm);
    mds_sp_rc_init(&ctx.krc, st, mds_bkd_key_pids(st), sm->key_parts, sm->keys_epp);
    mds_sp_rc_init(&ctx.drc, st, mds_bkd_doc_pids(st, sm), sm->doc_parts, sm->docs_epp);
    ctx.rel = rel;
    ctx.hit = hit;
    ctx.q = q;
    ctx.sink = &sink;
    memcpy(ctx.cmin, sm->minp, sm->kb);
    memcpy(ctx.cmax, sm->maxp, sm->kb);
    int rc = mds_bkd_visit(&ctx, 1u, 0u);
    mds_sp_done(&ctx.krc);
    mds_sp_done(&ctx.drc);
    if (rc != MDS_OK) {
        free(sink.v);
        return rc;
    }
    if (count_only) {
        if (out_cnt)
            *out_cnt = sink.count_only;
        return MDS_OK;
    }
    return mds_bkd_dedup_sort(sink.v, sink.n, out_docs, out_n);
}

typedef struct {
    const uint8_t* lo;
    const uint8_t* hi;
    uint32_t dims;
    uint32_t bpd;
} mds_bkd_rq_t;

static int mds_bkd_range_rel(const void* qv, const uint8_t* cmin, const uint8_t* cmax)
{
    const mds_bkd_rq_t* q = (const mds_bkd_rq_t*)qv;
    int cross = 0;
    for (uint32_t d = 0; d < q->dims; d++) {
        uint32_t off = d * q->bpd;
        if (mds_bkd_cmp_bpd(cmax + off, q->lo + off, q->bpd) < 0
            || mds_bkd_cmp_bpd(cmin + off, q->hi + off, q->bpd) > 0)
            return MDS_BKD_OUTSIDE;
        if (mds_bkd_cmp_bpd(cmin + off, q->lo + off, q->bpd) < 0
            || mds_bkd_cmp_bpd(cmax + off, q->hi + off, q->bpd) > 0)
            cross = 1;
    }
    return cross ? MDS_BKD_CROSSES : MDS_BKD_INSIDE;
}

static int mds_bkd_range_hit(const void* qv, const uint8_t* key)
{
    const mds_bkd_rq_t* q = (const mds_bkd_rq_t*)qv;
    for (uint32_t d = 0; d < q->dims; d++) {
        uint32_t off = d * q->bpd;
        if (mds_bkd_cmp_bpd(key + off, q->lo + off, q->bpd) < 0
            || mds_bkd_cmp_bpd(key + off, q->hi + off, q->bpd) > 0)
            return 0;
    }
    return 1;
}

int mds_bkd_range(mds_store_t* st, const uint8_t* lo, const uint8_t* hi, uint32_t** out_docs, size_t* out_n)
{
    if (!st || !lo || !hi || !out_docs || !out_n)
        return MDS_ERR_INVALID;
    const mds_bkd_smeta_t* sm = (const mds_bkd_smeta_t*)mds_store_smeta_const(st);
    for (uint32_t d = 0; d < sm->dims; d++) {
        if (memcmp(lo + (size_t)d * sm->bpd, hi + (size_t)d * sm->bpd, sm->bpd) > 0) {
            *out_docs = NULL;
            *out_n = 0u;
            return MDS_OK;
        }
    }
    mds_bkd_rq_t q = { lo, hi, sm->dims, sm->bpd };
    return mds_bkd_run_query(st, mds_bkd_range_rel, mds_bkd_range_hit, &q, 0, out_docs, out_n, NULL);
}

int mds_bkd_range_count(mds_store_t* st, const uint8_t* lo, const uint8_t* hi, uint64_t* out_count)
{
    if (!st || !lo || !hi || !out_count)
        return MDS_ERR_INVALID;
    const mds_bkd_smeta_t* sm = (const mds_bkd_smeta_t*)mds_store_smeta_const(st);
    for (uint32_t d = 0; d < sm->dims; d++) {
        if (memcmp(lo + (size_t)d * sm->bpd, hi + (size_t)d * sm->bpd, sm->bpd) > 0) {
            *out_count = 0u;
            return MDS_OK;
        }
    }
    mds_bkd_rq_t q = { lo, hi, sm->dims, sm->bpd };
    return mds_bkd_run_query(st, mds_bkd_range_rel, mds_bkd_range_hit, &q, 1, NULL, NULL, out_count);
}

typedef struct {
    double min_lat;
    double max_lat;
    double min_lon;
    double max_lon;
} mds_bkd_gbox_t;

static int mds_bkd_lon_rel(double a, double b, double mn, double mx)
{
    if (mn <= mx) {
        if (b < mn || a > mx)
            return MDS_BKD_OUTSIDE;
        return (a >= mn && b <= mx) ? MDS_BKD_INSIDE : MDS_BKD_CROSSES;
    }
    if (a > mx && b < mn)
        return MDS_BKD_OUTSIDE;
    return (a >= mn || b <= mx) ? MDS_BKD_INSIDE : MDS_BKD_CROSSES;
}

static int mds_bkd_gbox_rel(const void* qv, const uint8_t* cmin, const uint8_t* cmax)
{
    const mds_bkd_gbox_t* q = (const mds_bkd_gbox_t*)qv;
    double la = mds_bkd_dec_f64(cmin);
    double lb = mds_bkd_dec_f64(cmax);
    if (lb < q->min_lat || la > q->max_lat)
        return MDS_BKD_OUTSIDE;
    int r = mds_bkd_lon_rel(mds_bkd_dec_f64(cmin + 8), mds_bkd_dec_f64(cmax + 8), q->min_lon, q->max_lon);
    if (r == MDS_BKD_OUTSIDE)
        return r;
    if (la < q->min_lat || lb > q->max_lat)
        return MDS_BKD_CROSSES;
    return r;
}

static int mds_bkd_gbox_hit(const void* qv, const uint8_t* key)
{
    const mds_bkd_gbox_t* q = (const mds_bkd_gbox_t*)qv;
    double lat = mds_bkd_dec_f64(key);
    double lon = mds_bkd_dec_f64(key + 8);
    int lon_ok = q->min_lon <= q->max_lon ? (lon >= q->min_lon && lon <= q->max_lon)
                                          : (lon >= q->min_lon || lon <= q->max_lon);
    return lat >= q->min_lat && lat <= q->max_lat && lon_ok;
}

int mds_bkd_geo_box(mds_store_t* st, double min_lat, double max_lat, double min_lon, double max_lon,
    uint32_t** out_docs, size_t* out_n)
{
    if (!st || !out_docs || !out_n)
        return MDS_ERR_INVALID;
    if (!(min_lat >= -90.0 && min_lat <= 90.0 && max_lat >= -90.0 && max_lat <= 90.0
            && min_lon >= -180.0 && min_lon <= 180.0 && max_lon >= -180.0 && max_lon <= 180.0))
        return MDS_ERR_INVALID;
    if (min_lat > max_lat) {
        *out_docs = NULL;
        *out_n = 0u;
        return MDS_OK;
    }
    mds_bkd_gbox_t q = { min_lat, max_lat, min_lon, max_lon };
    return mds_bkd_run_query(st, mds_bkd_gbox_rel, mds_bkd_gbox_hit, &q, 0, out_docs, out_n, NULL);
}

typedef struct {
    double lat;
    double lon;
    double meters;
    double bmin_lat;
    double bmax_lat;
    double bmin_lon;
    double bmax_lon;
} mds_bkd_gdist_t;

static double mds_bkd_haversine(double lat1, double lon1, double lat2, double lon2)
{
    double r = MDS_SP_PI / 180.0;
    double p1 = lat1 * r, p2 = lat2 * r;
    double s1 = sin((p2 - p1) / 2.0);
    double s2 = sin((lon2 - lon1) * r / 2.0);
    double h = s1 * s1 + cos(p1) * cos(p2) * s2 * s2;
    if (h > 1.0)
        h = 1.0;
    return 2.0 * MDS_BKD_EARTH_M * asin(sqrt(h));
}

static int mds_bkd_lon_near(double a, double b, double c)
{
    double da = a - c, db = b - c;
    return (da >= -90.0 && db <= 90.0) || (da + 360.0 >= -90.0 && db + 360.0 <= 90.0)
        || (da - 360.0 >= -90.0 && db - 360.0 <= 90.0);
}

static int mds_bkd_gdist_rel(const void* qv, const uint8_t* cmin, const uint8_t* cmax)
{
    const mds_bkd_gdist_t* q = (const mds_bkd_gdist_t*)qv;
    double la = mds_bkd_dec_f64(cmin);
    double lb = mds_bkd_dec_f64(cmax);
    double oa = mds_bkd_dec_f64(cmin + 8);
    double ob = mds_bkd_dec_f64(cmax + 8);
    double lim = q->meters * (1.0 - 1e-9);
    if (lb < q->bmin_lat || la > q->bmax_lat || mds_bkd_lon_rel(oa, ob, q->bmin_lon, q->bmax_lon) == MDS_BKD_OUTSIDE)
        return MDS_BKD_OUTSIDE;
    if (mds_bkd_lon_near(oa, ob, q->lon)
        && mds_bkd_haversine(q->lat, q->lon, la, oa) <= lim
        && mds_bkd_haversine(q->lat, q->lon, la, ob) <= lim
        && mds_bkd_haversine(q->lat, q->lon, lb, oa) <= lim
        && mds_bkd_haversine(q->lat, q->lon, lb, ob) <= lim)
        return MDS_BKD_INSIDE;
    return MDS_BKD_CROSSES;
}

static int mds_bkd_gdist_hit(const void* qv, const uint8_t* key)
{
    const mds_bkd_gdist_t* q = (const mds_bkd_gdist_t*)qv;
    return mds_bkd_haversine(q->lat, q->lon, mds_bkd_dec_f64(key), mds_bkd_dec_f64(key + 8)) <= q->meters;
}

int mds_bkd_geo_dist(mds_store_t* st, double lat, double lon, double meters, uint32_t** out_docs, size_t* out_n)
{
    if (!st || !out_docs || !out_n)
        return MDS_ERR_INVALID;
    if (!(lat >= -90.0 && lat <= 90.0 && lon >= -180.0 && lon <= 180.0 && isfinite(meters) && meters >= 0.0))
        return MDS_ERR_INVALID;
    mds_bkd_gdist_t q;
    memset(&q, 0, sizeof(q));
    q.lat = lat;
    q.lon = lon;
    q.meters = meters;
    double r = meters / MDS_BKD_EARTH_M + 1e-9;
    double deg = 180.0 / MDS_SP_PI;
    double phi = lat / deg;
    double lam = lon / deg;
    double mnl = phi - r;
    double mxl = phi + r;
    double a, b;
    if (mnl > -MDS_SP_PI / 2.0 && mxl < MDS_SP_PI / 2.0) {
        double s = sin(r) / cos(phi);
        double dl = s >= 1.0 ? MDS_SP_PI : asin(s);
        if (dl >= MDS_SP_PI) {
            a = -MDS_SP_PI;
            b = MDS_SP_PI;
        } else {
            a = lam - dl;
            b = lam + dl;
            if (a < -MDS_SP_PI)
                a += 2.0 * MDS_SP_PI;
            if (b > MDS_SP_PI)
                b -= 2.0 * MDS_SP_PI;
        }
    } else {
        if (mnl < -MDS_SP_PI / 2.0)
            mnl = -MDS_SP_PI / 2.0;
        if (mxl > MDS_SP_PI / 2.0)
            mxl = MDS_SP_PI / 2.0;
        a = -MDS_SP_PI;
        b = MDS_SP_PI;
    }
    q.bmin_lat = mnl * deg;
    q.bmax_lat = mxl * deg;
    q.bmin_lon = a * deg;
    q.bmax_lon = b * deg;
    return mds_bkd_run_query(st, mds_bkd_gdist_rel, mds_bkd_gdist_hit, &q, 0, out_docs, out_n, NULL);
}
