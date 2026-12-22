#include "mds-spatial.h"

#include <math.h>
#include <stdlib.h>

#define MDS_SP_PI 3.14159265358979323846
#define MDS_SP_HDR_OFF 64u
#define MDS_KD_RT_MAGIC 0x4D4B4452u
#define MDS_BKD_RT_MAGIC 0x4D424B44u

// Meta-resident KDTree idx.mds header: [hdr(16B) | nodes[num_nodes] | pids[perm_parts + inv_parts + pts_parts]]
typedef struct {
    uint32_t magic;
    uint32_t num_nodes;
    uint32_t total_parts;
    uint32_t pad0;
} mds_kd_rt_hdr_t;

_Static_assert(sizeof(mds_kd_rt_hdr_t) == 16, "mds_kd_rt_hdr_t must be 16 bytes");

// Meta-resident BKDTree idx.mds header: [hdr(32B) | pids[key+doc] | pad8 | split | sdim | lmin | lmax]
typedef struct {
    uint32_t magic;
    uint32_t total_parts;
    uint32_t nleaves;
    uint32_t split_off;
    uint32_t sdim_off;
    uint32_t lmin_off;
    uint32_t lmax_off;
    uint32_t pad0;
} mds_bkd_rt_hdr_t;

_Static_assert(sizeof(mds_bkd_rt_hdr_t) == 32, "mds_bkd_rt_hdr_t must be 32 bytes");

// --- Bounded direct-mapped partition reader cache (0 udiv + 0 fence on cache hit) ---

typedef struct {
    sp_store_t* st;
    const uint32_t* pids;
    const void* base;
    const void* ptrs[32];
    uint32_t slot_pids[32];
    uint64_t epp_inv;
    uint32_t max_parts;
    uint32_t epp;
    uint32_t mask;
    uint32_t pad0;
} mds_sp_rcache_t;

static inline void mds_sp_rc_init(mds_sp_rcache_t* rc, sp_store_t* st, const uint32_t* pids,
    uint32_t max_parts, uint32_t epp, uint64_t epp_inv)
{
    uint32_t psize = sp_store_part_size(st);
    rc->st = st;
    rc->pids = pids;
    rc->base = NULL;
    rc->epp_inv = epp_inv;
    rc->max_parts = max_parts;
    rc->epp = epp;
    uint32_t lim = (psize <= 262144u) ? 31u : (psize <= 1048576u) ? 7u : 1u;
    if (max_parts <= 1u)
        lim = 0u;
    rc->mask = lim;
    rc->pad0 = 0u;
    for (uint32_t i = 0u; i <= lim; i++) {
        rc->slot_pids[i] = SP_INVALID_ID;
        rc->ptrs[i] = NULL;
    }
}

static inline int mds_sp_pin(mds_sp_rcache_t* rc, uint32_t idx, uint32_t* out_off)
{
    if (__builtin_expect(rc->epp == 0u, 0))
        return SP_ERR_CORRUPT;
    uint32_t pslot = sp_fastdiv32_q(idx, rc->epp, rc->epp_inv);
    if (__builtin_expect(pslot >= rc->max_parts, 0))
        return SP_ERR_CORRUPT;
    uint32_t pid = rc->pids[pslot];
    if (__builtin_expect(pid == SP_INVALID_ID, 0))
        return SP_ERR_CORRUPT;
    uint32_t s = pslot & rc->mask;
    if (__builtin_expect(rc->slot_pids[s] == pid && rc->ptrs[s] != NULL, 1)) {
        rc->base = rc->ptrs[s];
        *out_off = idx - pslot * rc->epp;
        return SP_OK;
    }
    if (rc->slot_pids[s] != SP_INVALID_ID) {
        sp_part_release_ro(rc->st, rc->slot_pids[s]);
        rc->slot_pids[s] = SP_INVALID_ID;
        rc->ptrs[s] = NULL;
    }
    const void* b = NULL;
    int err = sp_part_acquire_ro(rc->st, pid, &b);
    if (__builtin_expect(err != SP_OK, 0))
        return err;
    rc->slot_pids[s] = pid;
    rc->ptrs[s] = b;
    rc->base = b;
    *out_off = idx - pslot * rc->epp;
    return SP_OK;
}

static inline void mds_sp_done(mds_sp_rcache_t* rc)
{
    for (uint32_t i = 0u; i <= rc->mask; i++) {
        if (rc->slot_pids[i] != SP_INVALID_ID) {
            sp_part_release_ro(rc->st, rc->slot_pids[i]);
            rc->slot_pids[i] = SP_INVALID_ID;
            rc->ptrs[i] = NULL;
        }
    }
    rc->base = NULL;
}

static inline const uint8_t* mds_sp_payload(const void* pbase)
{
    return (const uint8_t*)pbase + MDS_SP_HDR_OFF;
}

static void mds_sp_init_dpart(sp_store_t* st, uint32_t pid, void* pbase, uint32_t kind, uint32_t items, uint32_t used)
{
    sp_dpart_hdr_t* dh = (sp_dpart_hdr_t*)pbase;
    memset(dh, 0, sizeof(*dh));
    dh->magic = SP_DPART_MAGIC;
    dh->part_id = pid;
    dh->ds_kind = kind;
    dh->item_count = items;
    dh->used_bytes = used;
    sp_part_set_used(st, pid, used);
}

static int mds_sp_dpart_valid(const sp_store_t* st, uint32_t pid, const void* pbase, uint32_t kind)
{
    const sp_dpart_hdr_t* dh = (const sp_dpart_hdr_t*)pbase;
    uint32_t psize = sp_store_part_size(st);
    return dh->magic == SP_DPART_MAGIC && dh->part_id == pid && dh->ds_kind == kind
        && dh->used_bytes >= MDS_SP_HDR_OFF && dh->used_bytes <= psize;
}

// Overflow- and underflow-safe Euclidean L2 distance (zero extra pass on normal magnitudes)
static inline double mds_sp_l2_dist(const double* pt, const double* q, uint32_t dims)
{
    double s = 0.0;
    double mx = 0.0;
    for (uint32_t d = 0u; d < dims; d++) {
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
        for (uint32_t d = 0u; d < dims; d++) {
            double t = (pt[d] - q[d]) * inv;
            sc += t * t;
        }
        return mx * sqrt(sc);
    }
    return sqrt(s);
}

// Fast squared L2 sum; sets *out_exact = 0 if overflow/underflow scaling is required
static inline double mds_sp_l2_sq_fast(const double* pt, const double* q, uint32_t dims, int* out_exact)
{
    double s = 0.0;
    for (uint32_t d = 0u; d < dims; d++) {
        double df = pt[d] - q[d];
        s += df * df;
    }
    if (__builtin_expect(s >= 1e300 || !(s == s) || s <= 1e-290, 0)) {
        *out_exact = 0;
        return s;
    }
    *out_exact = 1;
    return s;
}

static inline void mds_bkd_copy_bpd(void* dst, const void* src, uint32_t bpd)
{
    if (__builtin_expect(bpd == 8u, 1))
        memcpy(dst, src, 8u);
    else if (bpd == 16u)
        memcpy(dst, src, 16u);
    else
        sp_copy_small_le16(dst, src, bpd);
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
// KDTree (meta-resident split tree in idx.mds + leaf-ordered points in sealed parts)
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

typedef struct {
    const mds_kd_rt_hdr_t* hdr;
    const mds_kd_node_t* nodes;
    const uint32_t* perm_pids;
    const uint32_t* inv_pids;
    const uint32_t* pts_pids;
} mds_kd_rt_t;

static inline int mds_kd_rt_get(const sp_store_t* st, const mds_kd_smeta_t* sm, mds_kd_rt_t* out)
{
    size_t rlen = 0u;
    const uint8_t* rbase = (const uint8_t*)sp_store_routing_ptr_const(st, &rlen);
    if (__builtin_expect(!rbase || rlen < sizeof(mds_kd_rt_hdr_t), 0))
        return SP_ERR_CORRUPT;
    const mds_kd_rt_hdr_t* h = (const mds_kd_rt_hdr_t*)(const void*)rbase;
    uint64_t tot_p = (uint64_t)sm->perm_parts + sm->inv_parts + sm->pts_parts;
    if (__builtin_expect(h->magic != MDS_KD_RT_MAGIC || h->num_nodes != sm->num_nodes
            || h->total_parts != tot_p, 0))
        return SP_ERR_CORRUPT;
    size_t nodes_bytes = (size_t)h->num_nodes * sizeof(mds_kd_node_t);
    size_t need = sizeof(mds_kd_rt_hdr_t) + nodes_bytes + (size_t)h->total_parts * sizeof(uint32_t);
    if (__builtin_expect(need > rlen, 0))
        return SP_ERR_CORRUPT;
    const mds_kd_node_t* nds = (const mds_kd_node_t*)(const void*)(rbase + sizeof(mds_kd_rt_hdr_t));
    const uint32_t* pids = (const uint32_t*)(const void*)(rbase + sizeof(mds_kd_rt_hdr_t) + nodes_bytes);
    out->hdr = h;
    out->nodes = nds;
    out->perm_pids = pids;
    out->inv_pids = pids + sm->perm_parts;
    out->pts_pids = pids + sm->perm_parts + sm->inv_parts;
    return SP_OK;
}

static int mds_kd_meta_ok(const sp_store_t* st, const mds_kd_smeta_t* sm, mds_kd_rt_t* out_rt)
{
    if (__builtin_expect(sm->magic != MDS_KD_MAGIC || sm->dims < 1u || sm->dims > MDS_KD_MAX_DIMS, 0))
        return 0;
    if (mds_kd_rt_get(st, sm, out_rt) != SP_OK)
        return 0;
    if (sm->n == 0u)
        return 1;
    return sm->num_nodes > 0u && sm->perm_epp > 0u && sm->pts_epp > 0u;
}

int mds_kd_init(sp_store_t* st, const double* pts, uint32_t n, uint32_t dims)
{
    if (!st || dims < 1u || dims > MDS_KD_MAX_DIMS || (n > 0u && !pts))
        return SP_ERR_INVALID;
    mds_kd_smeta_t* sm = (mds_kd_smeta_t*)sp_store_smeta(st);
    if (sm->magic == MDS_KD_MAGIC)
        return SP_OK;
    if (sp_store_is_readonly(st))
        return SP_ERR_RDONLY;

    uint32_t psize = sp_store_part_size(st);
    if (psize <= MDS_SP_HDR_OFF + dims * 8u)
        return SP_ERR_INVALID;
    uint32_t perm_epp = (psize - MDS_SP_HDR_OFF) >> 2;
    uint32_t pts_epp = (psize - MDS_SP_HDR_OFF) / (dims * 8u);
    if (perm_epp == 0u || pts_epp == 0u)
        return SP_ERR_INVALID;

    mds_kd_bctx_t b;
    memset(&b, 0, sizeof(b));
    b.pts = pts;
    b.n = n;
    b.dims = dims;
    b.rng = 0x9e3779b97f4a7c15ull;

    uint32_t* inv = NULL;
    uint32_t* alloc_pids = NULL;
    uint32_t alloc_cnt = 0u;
    int rc = SP_OK;

    if (n > 0u) {
        b.perm = (uint32_t*)malloc((size_t)n * sizeof(uint32_t));
        inv = (uint32_t*)malloc((size_t)n * sizeof(uint32_t));
        if (!b.perm || !inv) {
            rc = SP_ERR_OOM;
            goto out;
        }
        for (uint32_t i = 0u; i < n; i++)
            b.perm[i] = i;
        if (mds_kd_build_rec(&b, 0u, n) == -2) {
            rc = SP_ERR_OOM;
            goto out;
        }
        for (uint32_t i = 0u; i < n; i++)
            inv[b.perm[i]] = i;
    }

    uint64_t perm_p64 = n ? (((uint64_t)n + perm_epp - 1u) / perm_epp) : 0u;
    uint64_t pts_p64 = n ? (((uint64_t)n + pts_epp - 1u) / pts_epp) : 0u;
    uint64_t tot_p64 = perm_p64 + perm_p64 + pts_p64;
    if (tot_p64 > (1u << 24)) {
        rc = SP_ERR_FULL;
        goto out;
    }
    uint32_t perm_parts = (uint32_t)perm_p64;
    uint32_t inv_parts = perm_parts;
    uint32_t pts_parts = (uint32_t)pts_p64;
    uint32_t total_parts = (uint32_t)tot_p64;

    if (total_parts > 0u) {
        alloc_pids = (uint32_t*)calloc((size_t)total_parts, sizeof(uint32_t));
        if (!alloc_pids) {
            rc = SP_ERR_OOM;
            goto out;
        }
        for (uint32_t i = 0u; i < total_parts; i++) {
            uint32_t pid = SP_INVALID_ID;
            rc = sp_part_alloc(st, SP_PART_ACTIVE, &pid);
            if (rc != SP_OK)
                goto fail_parts;
            alloc_pids[alloc_cnt++] = pid;
        }
    }

    size_t nodes_bytes = (size_t)b.nn * sizeof(mds_kd_node_t);
    size_t rbytes = sizeof(mds_kd_rt_hdr_t) + nodes_bytes + (size_t)total_parts * sizeof(uint32_t);
    rc = sp_store_routing_resize(st, rbytes);
    if (rc != SP_OK)
        goto fail_parts;

    uint8_t* rbase = (uint8_t*)sp_store_routing_ptr(st, NULL);
    memset(rbase, 0, rbytes);
    mds_kd_rt_hdr_t* rh = (mds_kd_rt_hdr_t*)(void*)rbase;
    rh->magic = MDS_KD_RT_MAGIC;
    rh->num_nodes = b.nn;
    rh->total_parts = total_parts;
    if (b.nn > 0u && b.nodes)
        memcpy(rbase + sizeof(mds_kd_rt_hdr_t), b.nodes, nodes_bytes);
    if (total_parts > 0u && alloc_pids)
        memcpy(rbase + sizeof(mds_kd_rt_hdr_t) + nodes_bytes, alloc_pids, (size_t)total_parts * sizeof(uint32_t));
    sp_store_mark_routing_dirty(st, 0u, rbytes);

    for (uint32_t p = 0u; alloc_pids && p < perm_parts; p++) {
        uint32_t pid = alloc_pids[p];
        uint32_t off = p * perm_epp;
        uint32_t cnt = (off + perm_epp <= n) ? perm_epp : (n - off);
        uint32_t bytes = cnt * (uint32_t)sizeof(uint32_t);
        void* pbase = NULL;
        rc = sp_part_acquire_rw(st, pid, &pbase);
        if (rc != SP_OK)
            goto fail_parts;
        mds_sp_init_dpart(st, pid, pbase, (uint32_t)SP_KIND_KDTREE, cnt, MDS_SP_HDR_OFF + bytes);
        memcpy((uint8_t*)pbase + MDS_SP_HDR_OFF, b.perm + off, bytes);
        sp_part_release_rw(st, pid, 1);
        rc = sp_part_seal(st, pid);
        if (rc != SP_OK)
            goto fail_parts;
    }
    for (uint32_t p = 0u; alloc_pids && p < inv_parts; p++) {
        uint32_t pid = alloc_pids[perm_parts + p];
        uint32_t off = p * perm_epp;
        uint32_t cnt = (off + perm_epp <= n) ? perm_epp : (n - off);
        uint32_t bytes = cnt * (uint32_t)sizeof(uint32_t);
        void* pbase = NULL;
        rc = sp_part_acquire_rw(st, pid, &pbase);
        if (rc != SP_OK)
            goto fail_parts;
        mds_sp_init_dpart(st, pid, pbase, (uint32_t)SP_KIND_KDTREE, cnt, MDS_SP_HDR_OFF + bytes);
        memcpy((uint8_t*)pbase + MDS_SP_HDR_OFF, inv + off, bytes);
        sp_part_release_rw(st, pid, 1);
        rc = sp_part_seal(st, pid);
        if (rc != SP_OK)
            goto fail_parts;
    }
    // Store points in leaf order (b.perm[i]) for contiguous zero-fault leaf scans!
    for (uint32_t p = 0u; alloc_pids && p < pts_parts; p++) {
        uint32_t pid = alloc_pids[perm_parts + inv_parts + p];
        uint32_t off = p * pts_epp;
        uint32_t cnt = (off + pts_epp <= n) ? pts_epp : (n - off);
        uint32_t bytes = cnt * dims * (uint32_t)sizeof(double);
        void* pbase = NULL;
        rc = sp_part_acquire_rw(st, pid, &pbase);
        if (rc != SP_OK)
            goto fail_parts;
        mds_sp_init_dpart(st, pid, pbase, (uint32_t)SP_KIND_KDTREE, cnt, MDS_SP_HDR_OFF + bytes);
        double* dst = (double*)(void*)((uint8_t*)pbase + MDS_SP_HDR_OFF);
        for (uint32_t i = 0u; i < cnt; i++) {
            uint32_t orig = b.perm[off + i];
            memcpy(dst + (size_t)i * dims, pts + (size_t)orig * dims, (size_t)dims * sizeof(double));
        }
        sp_part_release_rw(st, pid, 1);
        rc = sp_part_seal(st, pid);
        if (rc != SP_OK)
            goto fail_parts;
    }

    sm = (mds_kd_smeta_t*)sp_store_smeta(st);
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_KD_MAGIC;
    sm->n = n;
    sm->dims = dims;
    sm->num_nodes = b.nn;
    sm->perm_parts = perm_parts;
    sm->inv_parts = inv_parts;
    sm->pts_parts = pts_parts;
    sm->perm_epp = perm_epp;
    sm->pts_epp = pts_epp;
    sm->perm_inv = sp_fastdiv32_inv(perm_epp);
    sm->pts_inv = sp_fastdiv32_inv(pts_epp);
    sp_store_mark_meta_dirty(st);
    goto out;

fail_parts:
    for (uint32_t k = 0u; k < alloc_cnt; k++)
        (void)sp_part_free(st, alloc_pids[k]);
out:
    free(alloc_pids);
    free(b.perm);
    free(inv);
    free(b.nodes);
    return rc;
}

int mds_kd_validate_open(sp_store_t* st)
{
    if (!st)
        return SP_ERR_CORRUPT;
    const mds_kd_smeta_t* sm = (const mds_kd_smeta_t*)sp_store_smeta_const(st);
    if (sm->magic != MDS_KD_MAGIC || sm->dims < 1u || sm->dims > MDS_KD_MAX_DIMS)
        return SP_ERR_CORRUPT;
    uint32_t psize = sp_store_part_size(st);
    if (psize <= MDS_SP_HDR_OFF + sm->dims * 8u)
        return SP_ERR_CORRUPT;
    uint32_t exp_perm = (psize - MDS_SP_HDR_OFF) >> 2;
    uint32_t exp_pts = (psize - MDS_SP_HDR_OFF) / (sm->dims * 8u);
    if (exp_perm == 0u || exp_pts == 0u || sm->perm_epp != exp_perm || sm->pts_epp != exp_pts
        || sm->perm_inv != sp_fastdiv32_inv(exp_perm) || sm->pts_inv != sp_fastdiv32_inv(exp_pts))
        return SP_ERR_CORRUPT;
    uint64_t exp_pp = sm->n ? (((uint64_t)sm->n + exp_perm - 1u) / exp_perm) : 0u;
    uint64_t exp_xp = sm->n ? (((uint64_t)sm->n + exp_pts - 1u) / exp_pts) : 0u;
    if (sm->perm_parts != exp_pp || sm->inv_parts != exp_pp || sm->pts_parts != exp_xp)
        return SP_ERR_CORRUPT;
    if (sm->n == 0u && sm->num_nodes != 0u)
        return SP_ERR_CORRUPT;
    if (sm->n > 0u && sm->num_nodes == 0u)
        return SP_ERR_CORRUPT;

    mds_kd_rt_t rt;
    if (mds_kd_rt_get(st, sm, &rt) != SP_OK)
        return SP_ERR_CORRUPT;

    for (uint32_t i = 0u; i < sm->num_nodes; i++) {
        const mds_kd_node_t* nd = &rt.nodes[i];
        if (nd->lo > nd->hi || nd->hi > sm->n)
            return SP_ERR_CORRUPT;
        if (nd->l < 0) {
            if (nd->r >= 0)
                return SP_ERR_CORRUPT;
        } else {
            if (nd->r < 0 || (uint32_t)nd->l >= sm->num_nodes || (uint32_t)nd->r >= sm->num_nodes
                || nd->l == nd->r || nd->dim >= sm->dims || !isfinite(nd->split))
                return SP_ERR_CORRUPT;
        }
    }
    if (sm->num_nodes > 0u) {
        uint8_t* vis = (uint8_t*)calloc(sm->num_nodes, 1u);
        if (!vis)
            return SP_ERR_OOM;
        uint32_t stk_n[64];
        uint32_t stk_d[64];
        uint32_t sp = 0u;
        stk_n[sp] = 0u;
        stk_d[sp] = 0u;
        sp++;
        while (sp > 0u) {
            sp--;
            uint32_t cur = stk_n[sp];
            uint32_t dep = stk_d[sp];
            if (dep >= 64u || vis[cur]) {
                free(vis);
                return SP_ERR_CORRUPT;
            }
            vis[cur] = 1u;
            const mds_kd_node_t* nd = &rt.nodes[cur];
            if (nd->l >= 0) {
                if (dep + 1u >= 64u || sp + 2u > 64u) {
                    free(vis);
                    return SP_ERR_CORRUPT;
                }
                stk_n[sp] = (uint32_t)nd->r;
                stk_d[sp] = dep + 1u;
                sp++;
                stk_n[sp] = (uint32_t)nd->l;
                stk_d[sp] = dep + 1u;
                sp++;
            }
        }
        free(vis);
    }

    uint32_t tot = rt.hdr->total_parts;
    uint32_t pcnt = sp_store_part_count(st);
    uint8_t* seen = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
    if (pcnt && !seen)
        return SP_ERR_OOM;
    for (uint32_t i = 0u; i < tot; i++) {
        uint32_t pid = rt.perm_pids[i];
        if (pid >= pcnt || seen[pid]) {
            free(seen);
            return SP_ERR_CORRUPT;
        }
        seen[pid] = 1u;
        const sp_part_entry_t* pe = sp_store_part_entry_const(st, pid);
        if (!pe || (pe->flags & SP_PART_FREE) != 0u) {
            free(seen);
            return SP_ERR_CORRUPT;
        }
        const void* pbase = NULL;
        int rc = sp_part_acquire_ro(st, pid, &pbase);
        if (rc != SP_OK) {
            free(seen);
            return rc;
        }
        int ok = mds_sp_dpart_valid(st, pid, pbase, (uint32_t)SP_KIND_KDTREE);
        sp_part_release_ro(st, pid);
        if (!ok) {
            free(seen);
            return SP_ERR_CORRUPT;
        }
    }
    free(seen);
    return SP_OK;
}

int mds_kd_point(sp_store_t* st, uint32_t orig_idx, double* out_coords)
{
    if (!st || !out_coords)
        return SP_ERR_INVALID;
    const mds_kd_smeta_t* sm = (const mds_kd_smeta_t*)sp_store_smeta_const(st);
    mds_kd_rt_t rt;
    if (!mds_kd_meta_ok(st, sm, &rt))
        return SP_ERR_CORRUPT;
    if (orig_idx >= sm->n)
        return SP_ERR_NOTFOUND;

    mds_sp_rcache_t irc;
    mds_sp_rc_init(&irc, st, rt.inv_pids, sm->inv_parts, sm->perm_epp, sm->perm_inv);
    uint32_t off = 0u;
    int rc = mds_sp_pin(&irc, orig_idx, &off);
    if (rc != SP_OK) {
        mds_sp_done(&irc);
        return rc;
    }
    uint32_t leaf_pos = ((const uint32_t*)(const void*)mds_sp_payload(irc.base))[off];
    mds_sp_done(&irc);
    if (leaf_pos >= sm->n)
        return SP_ERR_CORRUPT;

    mds_sp_rcache_t prc;
    mds_sp_rc_init(&prc, st, rt.pts_pids, sm->pts_parts, sm->pts_epp, sm->pts_inv);
    rc = mds_sp_pin(&prc, leaf_pos, &off);
    if (rc != SP_OK) {
        mds_sp_done(&prc);
        return rc;
    }
    memcpy(out_coords, ((const double*)(const void*)mds_sp_payload(prc.base)) + (size_t)off * sm->dims,
        (size_t)sm->dims * sizeof(double));
    mds_sp_done(&prc);
    return SP_OK;
}

typedef struct {
    double dist;
    uint32_t idx;
    uint32_t pad0;
} mds_kd_hit_t;

static inline int mds_kd_hit_worse(const mds_kd_hit_t* a, const mds_kd_hit_t* b)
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
    const mds_kd_node_t* nodes;
    const double* q;
    mds_sp_rcache_t* prc;
    mds_sp_rcache_t* xrc;
    mds_kd_hit_t* h;
    double best_sq;
    uint32_t n;
    uint32_t k;
    int err;
    int sq_valid;
} mds_kd_knn_ctx_t;

static inline void mds_kd_knn_update_best_sq(mds_kd_knn_ctx_t* c)
{
    double bd = c->h[0].dist;
    if (bd > 1e-150 && bd < 1e150) {
        double hi_d = nextafter(bd, (double)INFINITY);
        c->best_sq = nextafter(hi_d * hi_d, (double)INFINITY);
        c->sq_valid = 1;
    } else if (bd == 0.0) {
        c->best_sq = 0.0;
        c->sq_valid = 1;
    } else {
        c->sq_valid = 0;
    }
}

static void mds_kd_knn_push(mds_kd_knn_ctx_t* c, double dist, uint32_t idx)
{
    mds_kd_hit_t x = { dist, idx, 0u };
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
        if (c->n == c->k)
            mds_kd_knn_update_best_sq(c);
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
    mds_kd_knn_update_best_sq(c);
}

// 0-data-acquire internal descent directly in idx.mds + chunked squared-L2 leaf scan!
static void mds_kd_knn_rec(mds_kd_knn_ctx_t* c, int32_t ni, uint32_t depth)
{
    if (__builtin_expect(c->err != SP_OK, 0))
        return;
    if (__builtin_expect(depth >= 64u || ni < 0 || (uint32_t)ni >= c->sm->num_nodes, 0)) {
        c->err = SP_ERR_CORRUPT;
        return;
    }
    const mds_kd_node_t* nd = &c->nodes[ni];
    if (nd->l < 0) {
        if (__builtin_expect(nd->lo > nd->hi || nd->hi > c->sm->n, 0)) {
            c->err = SP_ERR_CORRUPT;
            return;
        }
        uint32_t dims = c->sm->dims;
        const double* q = c->q;
        uint32_t cur = nd->lo;
        uint32_t end = nd->hi;
        while (cur < end) {
            uint32_t xoff = 0u;
            c->err = mds_sp_pin(c->xrc, cur, &xoff);
            if (__builtin_expect(c->err != SP_OK, 0))
                return;
            uint32_t chunk = c->xrc->epp - xoff;
            if (chunk > end - cur)
                chunk = end - cur;
            const double* pts_base = ((const double*)(const void*)mds_sp_payload(c->xrc->base))
                + (size_t)xoff * dims;
            for (uint32_t j = 0u; j < chunk; j++) {
                const double* pt = pts_base + (size_t)j * dims;
                int exact = 0;
                double sq = mds_sp_l2_sq_fast(pt, q, dims, &exact);
                // Early reject strictly worse points without sqrt() OR perm partition lookup!
                if (exact && c->n == c->k && c->sq_valid && sq > c->best_sq)
                    continue;
                double dist = exact ? sqrt(sq) : mds_sp_l2_dist(pt, q, dims);
                if (c->n == c->k && dist > c->h[0].dist)
                    continue;
                uint32_t poff = 0u;
                c->err = mds_sp_pin(c->prc, cur + j, &poff);
                if (__builtin_expect(c->err != SP_OK, 0))
                    return;
                uint32_t orig = ((const uint32_t*)(const void*)mds_sp_payload(c->prc->base))[poff];
                mds_kd_knn_push(c, dist, orig);
            }
            cur += chunk;
        }
        return;
    }
    if (__builtin_expect(nd->dim >= c->sm->dims, 0)) {
        c->err = SP_ERR_CORRUPT;
        return;
    }
    double diff = c->q[nd->dim] - nd->split;
    int32_t first = diff < 0.0 ? nd->l : nd->r;
    int32_t second = diff < 0.0 ? nd->r : nd->l;
    mds_kd_knn_rec(c, first, depth + 1u);
    if (c->err == SP_OK && (c->n < c->k || fabs(diff) <= c->h[0].dist))
        mds_kd_knn_rec(c, second, depth + 1u);
}

int mds_kd_knn(sp_store_t* st, const double* query, uint32_t k, int32_t* out_idx, double* out_dist, uint32_t* out_n)
{
    if (!st || !query || !out_n)
        return SP_ERR_INVALID;
    const mds_kd_smeta_t* sm = (const mds_kd_smeta_t*)sp_store_smeta_const(st);
    mds_kd_rt_t rt;
    if (!mds_kd_meta_ok(st, sm, &rt))
        return SP_ERR_CORRUPT;
    for (uint32_t d = 0u; d < sm->dims; d++) {
        if (isnan(query[d]))
            return SP_ERR_INVALID;
    }
    if (sm->n == 0u || k == 0u) {
        *out_n = 0u;
        return SP_OK;
    }
    if (k > sm->n)
        k = sm->n;

    mds_kd_hit_t stack_h[32];
    mds_kd_hit_t* heap = (k <= 32u) ? stack_h : (mds_kd_hit_t*)malloc((size_t)k * sizeof(mds_kd_hit_t));
    if (!heap)
        return SP_ERR_OOM;

    mds_sp_rcache_t prc, xrc;
    mds_sp_rc_init(&prc, st, rt.perm_pids, sm->perm_parts, sm->perm_epp, sm->perm_inv);
    mds_sp_rc_init(&xrc, st, rt.pts_pids, sm->pts_parts, sm->pts_epp, sm->pts_inv);

    mds_kd_knn_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.sm = sm;
    ctx.nodes = rt.nodes;
    ctx.q = query;
    ctx.prc = &prc;
    ctx.xrc = &xrc;
    ctx.h = heap;
    ctx.k = k;
    ctx.err = SP_OK;
    mds_kd_knn_rec(&ctx, 0, 0u);
    mds_sp_done(&prc);
    mds_sp_done(&xrc);

    if (ctx.err == SP_OK) {
        if (ctx.n > 1u)
            qsort(heap, ctx.n, sizeof(mds_kd_hit_t), mds_kd_hit_cmp);
        for (uint32_t i = 0u; i < ctx.n; i++) {
            if (out_idx)
                out_idx[i] = (int32_t)heap[i].idx;
            if (out_dist)
                out_dist[i] = heap[i].dist;
        }
        *out_n = ctx.n;
    }
    if (heap != stack_h)
        free(heap);
    return ctx.err;
}

int mds_kd_knn_many(sp_store_t* st, const double* queries, uint32_t nq, uint32_t k,
    int32_t* out_idx, double* out_dist, uint32_t* out_k)
{
    if (!st || !out_k || (nq > 0u && !queries))
        return SP_ERR_INVALID;
    const mds_kd_smeta_t* sm = (const mds_kd_smeta_t*)sp_store_smeta_const(st);
    mds_kd_rt_t rt;
    if (!mds_kd_meta_ok(st, sm, &rt))
        return SP_ERR_CORRUPT;
    uint32_t eff_k = k < sm->n ? k : sm->n;
    *out_k = eff_k;
    if (nq == 0u || eff_k == 0u)
        return SP_OK;
    uint32_t dims = sm->dims;
    for (size_t i = 0u; i < (size_t)nq * dims; i++) {
        if (isnan(queries[i]))
            return SP_ERR_INVALID;
    }

    mds_kd_hit_t stack_h[32];
    mds_kd_hit_t* heap = (eff_k <= 32u) ? stack_h : (mds_kd_hit_t*)malloc((size_t)eff_k * sizeof(mds_kd_hit_t));
    if (!heap)
        return SP_ERR_OOM;

    mds_sp_rcache_t prc, xrc;
    mds_sp_rc_init(&prc, st, rt.perm_pids, sm->perm_parts, sm->perm_epp, sm->perm_inv);
    mds_sp_rc_init(&xrc, st, rt.pts_pids, sm->pts_parts, sm->pts_epp, sm->pts_inv);

    int rc = SP_OK;
    for (uint32_t qi = 0u; qi < nq; qi++) {
        mds_kd_knn_ctx_t ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.sm = sm;
        ctx.nodes = rt.nodes;
        ctx.q = queries + (size_t)qi * dims;
        ctx.prc = &prc;
        ctx.xrc = &xrc;
        ctx.h = heap;
        ctx.k = eff_k;
        ctx.err = SP_OK;
        mds_kd_knn_rec(&ctx, 0, 0u);
        if (ctx.err != SP_OK) {
            rc = ctx.err;
            break;
        }
        if (ctx.n > 1u)
            qsort(heap, ctx.n, sizeof(mds_kd_hit_t), mds_kd_hit_cmp);
        int32_t* oi = out_idx + (size_t)qi * eff_k;
        double* od = out_dist + (size_t)qi * eff_k;
        for (uint32_t i = 0u; i < ctx.n; i++) {
            oi[i] = (int32_t)heap[i].idx;
            od[i] = heap[i].dist;
        }
    }
    mds_sp_done(&prc);
    mds_sp_done(&xrc);
    if (heap != stack_h)
        free(heap);
    return rc;
}

int mds_kd_nearest(sp_store_t* st, const double* query, int32_t* out_idx)
{
    if (!st || !query || !out_idx)
        return SP_ERR_INVALID;
    *out_idx = -1;
    uint32_t got = 0u;
    int32_t idx = -1;
    double d = 0.0;
    int rc = mds_kd_knn(st, query, 1u, &idx, &d, &got);
    if (rc != SP_OK)
        return rc;
    if (got > 0u)
        *out_idx = idx;
    return SP_OK;
}

typedef struct {
    const mds_kd_smeta_t* sm;
    const mds_kd_node_t* nodes;
    const double* q;
    const double* lo;
    const double* hi;
    double r;
    double r_sq;
    mds_sp_rcache_t prc;
    mds_sp_rcache_t xrc;
    mds_kd_hit_t* h;
    uint32_t n;
    uint32_t cap;
    int err;
    int r_sq_valid;
} mds_kd_list_ctx_t;

static void mds_kd_list_push(mds_kd_list_ctx_t* c, double dist, uint32_t idx)
{
    if (c->err != SP_OK)
        return;
    if (c->n == c->cap) {
        uint32_t nc = c->cap ? (c->cap << 1) : 32u;
        mds_kd_hit_t* nh = (mds_kd_hit_t*)realloc(c->h, (size_t)nc * sizeof(mds_kd_hit_t));
        if (!nh) {
            c->err = SP_ERR_OOM;
            return;
        }
        c->h = nh;
        c->cap = nc;
    }
    c->h[c->n].dist = dist;
    c->h[c->n].idx = idx;
    c->h[c->n].pad0 = 0u;
    c->n++;
}

static void mds_kd_radius_rec(mds_kd_list_ctx_t* c, int32_t ni, uint32_t depth)
{
    if (__builtin_expect(c->err != SP_OK, 0))
        return;
    if (__builtin_expect(depth >= 64u || ni < 0 || (uint32_t)ni >= c->sm->num_nodes, 0)) {
        c->err = SP_ERR_CORRUPT;
        return;
    }
    const mds_kd_node_t* nd = &c->nodes[ni];
    if (nd->l < 0) {
        if (__builtin_expect(nd->lo > nd->hi || nd->hi > c->sm->n, 0)) {
            c->err = SP_ERR_CORRUPT;
            return;
        }
        uint32_t dims = c->sm->dims;
        const double* q = c->q;
        uint32_t cur = nd->lo;
        uint32_t end = nd->hi;
        while (cur < end && c->err == SP_OK) {
            uint32_t xoff = 0u;
            c->err = mds_sp_pin(&c->xrc, cur, &xoff);
            if (__builtin_expect(c->err != SP_OK, 0))
                return;
            uint32_t chunk = c->xrc.epp - xoff;
            if (chunk > end - cur)
                chunk = end - cur;
            const double* pts_base = ((const double*)(const void*)mds_sp_payload(c->xrc.base))
                + (size_t)xoff * dims;
            for (uint32_t j = 0u; j < chunk && c->err == SP_OK; j++) {
                const double* pt = pts_base + (size_t)j * dims;
                int exact = 0;
                double sq = mds_sp_l2_sq_fast(pt, q, dims, &exact);
                if (exact && c->r_sq_valid && sq > c->r_sq)
                    continue;
                double dist = exact ? sqrt(sq) : mds_sp_l2_dist(pt, q, dims);
                if (dist <= c->r) {
                    uint32_t poff = 0u;
                    c->err = mds_sp_pin(&c->prc, cur + j, &poff);
                    if (__builtin_expect(c->err != SP_OK, 0))
                        return;
                    uint32_t orig = ((const uint32_t*)(const void*)mds_sp_payload(c->prc.base))[poff];
                    mds_kd_list_push(c, dist, orig);
                }
            }
            cur += chunk;
        }
        return;
    }
    if (__builtin_expect(nd->dim >= c->sm->dims, 0)) {
        c->err = SP_ERR_CORRUPT;
        return;
    }
    double diff = c->q[nd->dim] - nd->split;
    if (diff <= 0.0 || fabs(diff) <= c->r)
        mds_kd_radius_rec(c, nd->l, depth + 1u);
    if (c->err == SP_OK && (diff >= 0.0 || fabs(diff) <= c->r))
        mds_kd_radius_rec(c, nd->r, depth + 1u);
}

int mds_kd_radius(sp_store_t* st, const double* query, double r, int32_t** out_idx, double** out_dist, uint32_t* out_n)
{
    if (!st || !query || !out_idx || !out_dist || !out_n || isnan(r) || r < 0.0)
        return SP_ERR_INVALID;
    *out_idx = NULL;
    *out_dist = NULL;
    *out_n = 0u;
    const mds_kd_smeta_t* sm = (const mds_kd_smeta_t*)sp_store_smeta_const(st);
    mds_kd_rt_t rt;
    if (!mds_kd_meta_ok(st, sm, &rt))
        return SP_ERR_CORRUPT;
    for (uint32_t d = 0u; d < sm->dims; d++) {
        if (isnan(query[d]))
            return SP_ERR_INVALID;
    }
    if (sm->n == 0u)
        return SP_OK;

    mds_kd_list_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.sm = sm;
    ctx.nodes = rt.nodes;
    ctx.q = query;
    ctx.r = r;
    if (r == 0.0) {
        ctx.r_sq = 0.0;
        ctx.r_sq_valid = 1;
    } else if (r > 1e-150 && r < 1e150) {
        double hi_r = nextafter(r, (double)INFINITY);
        ctx.r_sq = nextafter(hi_r * hi_r, (double)INFINITY);
        ctx.r_sq_valid = 1;
    }
    mds_sp_rc_init(&ctx.prc, st, rt.perm_pids, sm->perm_parts, sm->perm_epp, sm->perm_inv);
    mds_sp_rc_init(&ctx.xrc, st, rt.pts_pids, sm->pts_parts, sm->pts_epp, sm->pts_inv);
    ctx.err = SP_OK;
    mds_kd_radius_rec(&ctx, 0, 0u);
    mds_sp_done(&ctx.prc);
    mds_sp_done(&ctx.xrc);

    if (ctx.err != SP_OK) {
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
            return SP_ERR_OOM;
        }
        for (uint32_t i = 0u; i < ctx.n; i++) {
            idx[i] = (int32_t)ctx.h[i].idx;
            dist[i] = ctx.h[i].dist;
        }
        *out_idx = idx;
        *out_dist = dist;
        *out_n = ctx.n;
    }
    free(ctx.h);
    return SP_OK;
}

static void mds_kd_box_rec(mds_kd_list_ctx_t* c, int32_t ni, uint32_t depth)
{
    if (__builtin_expect(c->err != SP_OK, 0))
        return;
    if (__builtin_expect(depth >= 64u || ni < 0 || (uint32_t)ni >= c->sm->num_nodes, 0)) {
        c->err = SP_ERR_CORRUPT;
        return;
    }
    const mds_kd_node_t* nd = &c->nodes[ni];
    if (nd->l < 0) {
        if (__builtin_expect(nd->lo > nd->hi || nd->hi > c->sm->n, 0)) {
            c->err = SP_ERR_CORRUPT;
            return;
        }
        uint32_t dims = c->sm->dims;
        const double* lo = c->lo;
        const double* hi = c->hi;
        uint32_t cur = nd->lo;
        uint32_t end = nd->hi;
        while (cur < end && c->err == SP_OK) {
            uint32_t xoff = 0u;
            c->err = mds_sp_pin(&c->xrc, cur, &xoff);
            if (__builtin_expect(c->err != SP_OK, 0))
                return;
            uint32_t chunk = c->xrc.epp - xoff;
            if (chunk > end - cur)
                chunk = end - cur;
            const double* pts_base = ((const double*)(const void*)mds_sp_payload(c->xrc.base))
                + (size_t)xoff * dims;
            for (uint32_t j = 0u; j < chunk && c->err == SP_OK; j++) {
                const double* pt = pts_base + (size_t)j * dims;
                uint32_t d = 0u;
                for (; d < dims; d++) {
                    if (pt[d] < lo[d] || pt[d] > hi[d])
                        break;
                }
                if (d == dims) {
                    uint32_t poff = 0u;
                    c->err = mds_sp_pin(&c->prc, cur + j, &poff);
                    if (__builtin_expect(c->err != SP_OK, 0))
                        return;
                    uint32_t orig = ((const uint32_t*)(const void*)mds_sp_payload(c->prc.base))[poff];
                    mds_kd_list_push(c, (double)orig, orig);
                }
            }
            cur += chunk;
        }
        return;
    }
    if (__builtin_expect(nd->dim >= c->sm->dims, 0)) {
        c->err = SP_ERR_CORRUPT;
        return;
    }
    if (c->lo[nd->dim] <= nd->split)
        mds_kd_box_rec(c, nd->l, depth + 1u);
    if (c->err == SP_OK && c->hi[nd->dim] >= nd->split)
        mds_kd_box_rec(c, nd->r, depth + 1u);
}

int mds_kd_box(sp_store_t* st, const double* lo, const double* hi, int32_t** out_idx, uint32_t* out_n)
{
    if (!st || !lo || !hi || !out_idx || !out_n)
        return SP_ERR_INVALID;
    *out_idx = NULL;
    *out_n = 0u;
    const mds_kd_smeta_t* sm = (const mds_kd_smeta_t*)sp_store_smeta_const(st);
    mds_kd_rt_t rt;
    if (!mds_kd_meta_ok(st, sm, &rt))
        return SP_ERR_CORRUPT;
    for (uint32_t d = 0u; d < sm->dims; d++) {
        if (isnan(lo[d]) || isnan(hi[d]))
            return SP_ERR_INVALID;
    }
    if (sm->n == 0u)
        return SP_OK;
    for (uint32_t d = 0u; d < sm->dims; d++) {
        if (lo[d] > hi[d])
            return SP_OK;
    }

    mds_kd_list_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.sm = sm;
    ctx.nodes = rt.nodes;
    ctx.lo = lo;
    ctx.hi = hi;
    mds_sp_rc_init(&ctx.prc, st, rt.perm_pids, sm->perm_parts, sm->perm_epp, sm->perm_inv);
    mds_sp_rc_init(&ctx.xrc, st, rt.pts_pids, sm->pts_parts, sm->pts_epp, sm->pts_inv);
    ctx.err = SP_OK;
    mds_kd_box_rec(&ctx, 0, 0u);
    mds_sp_done(&ctx.prc);
    mds_sp_done(&ctx.xrc);

    if (ctx.err != SP_OK) {
        free(ctx.h);
        return ctx.err;
    }
    if (ctx.n > 0u) {
        qsort(ctx.h, ctx.n, sizeof(mds_kd_hit_t), mds_kd_hit_cmp);
        int32_t* idx = (int32_t*)malloc((size_t)ctx.n * sizeof(int32_t));
        if (!idx) {
            free(ctx.h);
            return SP_ERR_OOM;
        }
        for (uint32_t i = 0u; i < ctx.n; i++)
            idx[i] = (int32_t)ctx.h[i].idx;
        *out_idx = idx;
        *out_n = ctx.n;
    }
    free(ctx.h);
    return SP_OK;
}

// ============================================================================
// BKDTree (meta-resident split tree + tight per-leaf bboxes + zero-indirection leaf scan)
// ============================================================================

void mds_bkd_enc_f64(double x, uint8_t* out)
{
    uint64_t u;
    if (x != x) {
        u = 0x7FF8000000000000ull;
    } else {
        if (x == 0.0)
            x = 0.0;
        memcpy(&u, &x, 8u);
    }
    u = (u >> 63) ? ~u : (u ^ 0x8000000000000000ull);
    uint64_t be = __builtin_bswap64(u);
    memcpy(out, &be, 8u);
}

void mds_bkd_enc_i64(int64_t x, uint8_t* out)
{
    uint64_t u = (uint64_t)x ^ 0x8000000000000000ull;
    uint64_t be = __builtin_bswap64(u);
    memcpy(out, &be, 8u);
}

double mds_bkd_dec_f64(const uint8_t* p)
{
    uint64_t be = 0u;
    memcpy(&be, p, 8u);
    uint64_t u = __builtin_bswap64(be);
    u = (u >> 63) ? (u ^ 0x8000000000000000ull) : ~u;
    double x;
    memcpy(&x, &u, 8u);
    return x;
}

int64_t mds_bkd_dec_i64(const uint8_t* p)
{
    uint64_t be = 0u;
    memcpy(&be, p, 8u);
    return (int64_t)(__builtin_bswap64(be) ^ 0x8000000000000000ull);
}

static inline uint32_t mds_bkd_leaf_start(uint32_t n, uint32_t shift, uint32_t leaf)
{
    return (uint32_t)(((uint64_t)n * leaf) >> shift);
}

typedef struct {
    uint8_t* rec;
    uint8_t* split;
    uint8_t* sdim;
    uint64_t rng;
    uint32_t rs;
    uint32_t kb;
    uint32_t bpd;
    uint32_t dims;
    uint32_t n;
    uint32_t nleaves;
    uint32_t nleaves_shift;
    uint8_t tmp[MDS_BKD_MAX_KEY + 4u];
    uint8_t piv[MDS_BKD_MAX_BPD];
} mds_bkd_bctx_t;

static inline int mds_bkd_type_dims_ok(uint32_t type, uint32_t dims, uint32_t bpd)
{
    if (type == (uint32_t)MDS_BKD_F64 || type == (uint32_t)MDS_BKD_I64)
        return bpd == 8u && dims >= 1u && dims <= MDS_BKD_MAX_DIMS;
    if (type == (uint32_t)MDS_BKD_IP)
        return dims == 1u && bpd == 16u;
    if (type == (uint32_t)MDS_BKD_LATLON)
        return dims == 2u && bpd == 8u;
    return 0;
}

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
        for (uint32_t d = 0u; d < b->dims; d++) {
            const uint8_t* k = mds_bkd_rk(b, i, d);
            uint32_t off = d * b->bpd;
            if (mds_bkd_cmp_bpd(k, mn + off, b->bpd) < 0)
                mds_bkd_copy_bpd(mn + off, k, b->bpd);
            else if (mds_bkd_cmp_bpd(k, mx + off, b->bpd) > 0)
                mds_bkd_copy_bpd(mx + off, k, b->bpd);
        }
    }
    uint32_t bd = 0u;
    for (uint32_t d = 0u; d < b->dims; d++) {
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
    uint32_t lo = mds_bkd_leaf_start(b->n, b->nleaves_shift, la);
    uint32_t hi = mds_bkd_leaf_start(b->n, b->nleaves_shift, lz);
    uint32_t lm = la + ((lz - la) >> 1);
    uint32_t mid = mds_bkd_leaf_start(b->n, b->nleaves_shift, lm);
    uint32_t dim = mds_bkd_pick_dim(b, lo, hi);
    mds_bkd_select(b, lo, hi, mid, dim);
    b->sdim[node] = (uint8_t)dim;
    memcpy(b->split + (size_t)node * b->bpd, mds_bkd_rk(b, mid, dim), b->bpd);
    mds_bkd_build_node(b, 2u * node, la, lm);
    mds_bkd_build_node(b, 2u * node + 1u, lm, lz);
}

typedef struct {
    const mds_bkd_rt_hdr_t* hdr;
    const uint32_t* key_pids;
    const uint32_t* doc_pids;
    const uint8_t* splits;
    const uint8_t* sdims;
    const uint8_t* lmin;
    const uint8_t* lmax;
} mds_bkd_rt_t;

static inline int mds_bkd_rt_get(const sp_store_t* st, const mds_bkd_smeta_t* sm, mds_bkd_rt_t* out)
{
    size_t rlen = 0u;
    const uint8_t* rbase = (const uint8_t*)sp_store_routing_ptr_const(st, &rlen);
    if (__builtin_expect(!rbase || rlen < sizeof(mds_bkd_rt_hdr_t), 0))
        return SP_ERR_CORRUPT;
    const mds_bkd_rt_hdr_t* h = (const mds_bkd_rt_hdr_t*)(const void*)rbase;
    uint64_t tot_p = (uint64_t)sm->key_parts + sm->doc_parts;
    if (__builtin_expect(h->magic != MDS_BKD_RT_MAGIC || h->total_parts != tot_p || h->nleaves != sm->nleaves
            || h->split_off != sm->split_off || h->sdim_off != sm->sdim_off
            || h->lmin_off != sm->lmin_off || h->lmax_off != sm->lmax_off, 0))
        return SP_ERR_CORRUPT;
    uint64_t pids_end = sizeof(mds_bkd_rt_hdr_t) + tot_p * sizeof(uint32_t);
    if (__builtin_expect(pids_end > rlen
            || (uint64_t)sm->split_off + (uint64_t)sm->nleaves * sm->bpd > rlen
            || (uint64_t)sm->sdim_off + sm->nleaves > rlen
            || (uint64_t)sm->lmin_off + (uint64_t)sm->nleaves * sm->kb > rlen
            || (uint64_t)sm->lmax_off + (uint64_t)sm->nleaves * sm->kb > rlen, 0))
        return SP_ERR_CORRUPT;
    const uint32_t* pids = (const uint32_t*)(const void*)(rbase + sizeof(mds_bkd_rt_hdr_t));
    out->hdr = h;
    out->key_pids = pids;
    out->doc_pids = pids + sm->key_parts;
    out->splits = rbase + sm->split_off;
    out->sdims = rbase + sm->sdim_off;
    out->lmin = rbase + sm->lmin_off;
    out->lmax = rbase + sm->lmax_off;
    return SP_OK;
}

int mds_bkd_init(sp_store_t* st, mds_bkd_type_t type, uint32_t dims, uint32_t bpd, uint32_t leaf_size,
    const uint8_t* keys, const uint32_t* docs, uint32_t n)
{
    if (!st || !mds_bkd_type_dims_ok((uint32_t)type, dims, bpd) || dims * bpd > MDS_BKD_MAX_KEY
        || leaf_size < 2u || leaf_size > MDS_BKD_MAX_LEAF || (n > 0u && (!keys || !docs)))
        return SP_ERR_INVALID;
    mds_bkd_smeta_t* sm = (mds_bkd_smeta_t*)sp_store_smeta(st);
    if (sm->magic == MDS_BKD_MAGIC)
        return SP_OK;
    if (sp_store_is_readonly(st))
        return SP_ERR_RDONLY;

    uint32_t kb = dims * bpd;
    uint32_t psize = sp_store_part_size(st);
    if (psize <= MDS_SP_HDR_OFF + kb)
        return SP_ERR_INVALID;
    uint32_t keys_epp = (psize - MDS_SP_HDR_OFF) / kb;
    uint32_t docs_epp = (psize - MDS_SP_HDR_OFF) >> 2;
    if (keys_epp == 0u || docs_epp == 0u)
        return SP_ERR_INVALID;

    uint32_t L = 0u;
    uint32_t lshift = 0u;
    if (n > 0u) {
        L = 1u;
        while ((uint64_t)L * leaf_size < n) {
            if (lshift >= 30u)
                return SP_ERR_FULL;
            L <<= 1;
            lshift++;
        }
    }

    mds_bkd_bctx_t b;
    memset(&b, 0, sizeof(b));
    b.rs = kb + 4u;
    b.kb = kb;
    b.bpd = bpd;
    b.dims = dims;
    b.n = n;
    b.nleaves = L;
    b.nleaves_shift = lshift;
    b.rng = 0x9e3779b97f4a7c15ull;

    uint8_t minp[MDS_BKD_MAX_KEY];
    uint8_t maxp[MDS_BKD_MAX_KEY];
    memset(minp, 0, sizeof(minp));
    memset(maxp, 0, sizeof(maxp));

    uint8_t* lmin = NULL;
    uint8_t* lmax = NULL;
    uint32_t* alloc_pids = NULL;
    uint32_t alloc_cnt = 0u;
    int rc = SP_OK;

    if (n > 0u) {
        if (b.rs == 0u || kb == 0u || (size_t)n > SIZE_MAX / b.rs || (size_t)L > SIZE_MAX / kb)
            return SP_ERR_OOM;
        size_t lbytes = (size_t)L * (size_t)kb;
        b.rec = (uint8_t*)malloc((size_t)n * b.rs);
        b.split = (uint8_t*)calloc((size_t)L, bpd);
        b.sdim = (uint8_t*)calloc((size_t)L, 1u);
        lmin = (uint8_t*)calloc(lbytes, 1u);
        lmax = (uint8_t*)calloc(lbytes, 1u);
        if (!b.rec || !b.split || !b.sdim || !lmin || !lmax) {
            rc = SP_ERR_OOM;
            goto out;
        }
        for (uint32_t i = 0u; i < n; i++) {
            memcpy(b.rec + (size_t)i * b.rs, keys + (size_t)i * kb, kb);
            memcpy(b.rec + (size_t)i * b.rs + kb, &docs[i], 4u);
        }
        mds_bkd_build_node(&b, 1u, 0u, L);

        // Compute tight per-leaf bounding boxes + global [minp, maxp] in a single linear pass!
        int have_global = 0;
        for (uint32_t li = 0u; li < L; li++) {
            uint32_t a = mds_bkd_leaf_start(n, lshift, li);
            uint32_t z = mds_bkd_leaf_start(n, lshift, li + 1u);
            uint8_t* lmn = lmin + (size_t)li * kb;
            uint8_t* lmx = lmax + (size_t)li * kb;
            if (a < z) {
                memcpy(lmn, b.rec + (size_t)a * b.rs, kb);
                memcpy(lmx, lmn, kb);
                for (uint32_t i = a + 1u; i < z; i++) {
                    for (uint32_t d = 0u; d < dims; d++) {
                        const uint8_t* k = mds_bkd_rk(&b, i, d);
                        uint32_t off = d * bpd;
                        if (mds_bkd_cmp_bpd(k, lmn + off, bpd) < 0)
                            mds_bkd_copy_bpd(lmn + off, k, bpd);
                        else if (mds_bkd_cmp_bpd(k, lmx + off, bpd) > 0)
                            mds_bkd_copy_bpd(lmx + off, k, bpd);
                    }
                }
                if (!have_global) {
                    memcpy(minp, lmn, kb);
                    memcpy(maxp, lmx, kb);
                    have_global = 1;
                } else {
                    for (uint32_t d = 0u; d < dims; d++) {
                        uint32_t off = d * bpd;
                        if (mds_bkd_cmp_bpd(lmn + off, minp + off, bpd) < 0)
                            mds_bkd_copy_bpd(minp + off, lmn + off, bpd);
                        if (mds_bkd_cmp_bpd(lmx + off, maxp + off, bpd) > 0)
                            mds_bkd_copy_bpd(maxp + off, lmx + off, bpd);
                    }
                }
            }
        }
    }

    uint64_t kp64 = n ? (((uint64_t)n + keys_epp - 1u) / keys_epp) : 0u;
    uint64_t dp64 = n ? (((uint64_t)n + docs_epp - 1u) / docs_epp) : 0u;
    uint64_t tot_p64 = kp64 + dp64;
    if (tot_p64 > (1u << 24)) {
        rc = SP_ERR_FULL;
        goto out;
    }
    uint32_t key_parts = (uint32_t)kp64;
    uint32_t doc_parts = (uint32_t)dp64;
    uint32_t total_parts = (uint32_t)tot_p64;

    uint64_t pids_end = sizeof(mds_bkd_rt_hdr_t) + (uint64_t)total_parts * sizeof(uint32_t);
    uint64_t split_off64 = (pids_end + 7u) & ~7ull;
    uint64_t split_bytes = (uint64_t)L * bpd;
    uint64_t sdim_off64 = split_off64 + split_bytes;
    uint64_t lmin_off64 = (sdim_off64 + L + 7u) & ~7ull;
    uint64_t lbox_bytes = (uint64_t)L * kb;
    uint64_t lmax_off64 = lmin_off64 + lbox_bytes;
    uint64_t rout_bytes64 = lmax_off64 + lbox_bytes;
    if (rout_bytes64 > UINT32_MAX) {
        rc = SP_ERR_FULL;
        goto out;
    }
    uint32_t split_off = (uint32_t)split_off64;
    uint32_t sdim_off = (uint32_t)sdim_off64;
    uint32_t lmin_off = (uint32_t)lmin_off64;
    uint32_t lmax_off = (uint32_t)lmax_off64;
    size_t rout_bytes = (size_t)rout_bytes64;

    if (total_parts > 0u) {
        alloc_pids = (uint32_t*)calloc((size_t)total_parts, sizeof(uint32_t));
        if (!alloc_pids) {
            rc = SP_ERR_OOM;
            goto out;
        }
        for (uint32_t i = 0u; i < total_parts; i++) {
            uint32_t pid = SP_INVALID_ID;
            rc = sp_part_alloc(st, SP_PART_ACTIVE, &pid);
            if (rc != SP_OK)
                goto fail_parts;
            alloc_pids[alloc_cnt++] = pid;
        }
    }

    rc = sp_store_routing_resize(st, rout_bytes);
    if (rc != SP_OK)
        goto fail_parts;

    uint8_t* rbase = (uint8_t*)sp_store_routing_ptr(st, NULL);
    memset(rbase, 0, rout_bytes);
    mds_bkd_rt_hdr_t* rh = (mds_bkd_rt_hdr_t*)(void*)rbase;
    rh->magic = MDS_BKD_RT_MAGIC;
    rh->total_parts = total_parts;
    rh->nleaves = L;
    rh->split_off = split_off;
    rh->sdim_off = sdim_off;
    rh->lmin_off = lmin_off;
    rh->lmax_off = lmax_off;
    if (total_parts > 0u && alloc_pids)
        memcpy(rbase + sizeof(mds_bkd_rt_hdr_t), alloc_pids, (size_t)total_parts * sizeof(uint32_t));
    if (L > 0u) {
        memcpy(rbase + split_off, b.split, (size_t)split_bytes);
        memcpy(rbase + sdim_off, b.sdim, L);
        memcpy(rbase + lmin_off, lmin, (size_t)lbox_bytes);
        memcpy(rbase + lmax_off, lmax, (size_t)lbox_bytes);
    }
    sp_store_mark_routing_dirty(st, 0u, rout_bytes);

    for (uint32_t p = 0u; alloc_pids && p < key_parts; p++) {
        uint32_t pid = alloc_pids[p];
        uint32_t off = p * keys_epp;
        uint32_t cnt = (off + keys_epp <= n) ? keys_epp : (n - off);
        uint32_t bytes = cnt * kb;
        void* pbase = NULL;
        rc = sp_part_acquire_rw(st, pid, &pbase);
        if (rc != SP_OK)
            goto fail_parts;
        mds_sp_init_dpart(st, pid, pbase, (uint32_t)SP_KIND_BKDTREE, cnt, MDS_SP_HDR_OFF + bytes);
        uint8_t* dst = (uint8_t*)pbase + MDS_SP_HDR_OFF;
        for (uint32_t i = 0u; i < cnt; i++)
            memcpy(dst + (size_t)i * kb, b.rec + (size_t)(off + i) * b.rs, kb);
        sp_part_release_rw(st, pid, 1);
        rc = sp_part_seal(st, pid);
        if (rc != SP_OK)
            goto fail_parts;
    }
    for (uint32_t p = 0u; alloc_pids && p < doc_parts; p++) {
        uint32_t pid = alloc_pids[key_parts + p];
        uint32_t off = p * docs_epp;
        uint32_t cnt = (off + docs_epp <= n) ? docs_epp : (n - off);
        uint32_t bytes = cnt * (uint32_t)sizeof(uint32_t);
        void* pbase = NULL;
        rc = sp_part_acquire_rw(st, pid, &pbase);
        if (rc != SP_OK)
            goto fail_parts;
        mds_sp_init_dpart(st, pid, pbase, (uint32_t)SP_KIND_BKDTREE, cnt, MDS_SP_HDR_OFF + bytes);
        uint32_t* dst = (uint32_t*)(void*)((uint8_t*)pbase + MDS_SP_HDR_OFF);
        for (uint32_t i = 0u; i < cnt; i++)
            memcpy(&dst[i], b.rec + (size_t)(off + i) * b.rs + kb, 4u);
        sp_part_release_rw(st, pid, 1);
        rc = sp_part_seal(st, pid);
        if (rc != SP_OK)
            goto fail_parts;
    }

    sm = (mds_bkd_smeta_t*)sp_store_smeta(st);
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_BKD_MAGIC;
    sm->type = (uint32_t)type;
    sm->dims = dims;
    sm->bpd = bpd;
    sm->kb = kb;
    sm->leaf_size = leaf_size;
    sm->n = n;
    sm->nleaves = L;
    sm->nleaves_shift = lshift;
    sm->key_parts = key_parts;
    sm->doc_parts = doc_parts;
    sm->keys_epp = keys_epp;
    sm->docs_epp = docs_epp;
    sm->split_off = split_off;
    sm->sdim_off = sdim_off;
    sm->lmin_off = lmin_off;
    sm->lmax_off = lmax_off;
    sm->keys_inv = sp_fastdiv32_inv(keys_epp);
    sm->docs_inv = sp_fastdiv32_inv(docs_epp);
    memcpy(sm->minp, minp, kb);
    memcpy(sm->maxp, maxp, kb);
    sp_store_mark_meta_dirty(st);
    goto out;

fail_parts:
    for (uint32_t k = 0u; k < alloc_cnt; k++)
        (void)sp_part_free(st, alloc_pids[k]);
out:
    free(alloc_pids);
    free(lmin);
    free(lmax);
    free(b.rec);
    free(b.split);
    free(b.sdim);
    return rc;
}

int mds_bkd_validate_open(sp_store_t* st)
{
    if (!st)
        return SP_ERR_CORRUPT;
    const mds_bkd_smeta_t* sm = (const mds_bkd_smeta_t*)sp_store_smeta_const(st);
    if (sm->magic != MDS_BKD_MAGIC || !mds_bkd_type_dims_ok(sm->type, sm->dims, sm->bpd)
        || sm->kb != sm->dims * sm->bpd || sm->kb > MDS_BKD_MAX_KEY
        || sm->leaf_size < 2u || sm->leaf_size > MDS_BKD_MAX_LEAF)
        return SP_ERR_CORRUPT;
    uint32_t psize = sp_store_part_size(st);
    if (psize <= MDS_SP_HDR_OFF + sm->kb)
        return SP_ERR_CORRUPT;
    uint32_t exp_ke = (psize - MDS_SP_HDR_OFF) / sm->kb;
    uint32_t exp_de = (psize - MDS_SP_HDR_OFF) >> 2;
    if (exp_ke == 0u || exp_de == 0u || sm->keys_epp != exp_ke || sm->docs_epp != exp_de
        || sm->keys_inv != sp_fastdiv32_inv(exp_ke) || sm->docs_inv != sp_fastdiv32_inv(exp_de))
        return SP_ERR_CORRUPT;
    uint64_t exp_kp = sm->n ? (((uint64_t)sm->n + exp_ke - 1u) / exp_ke) : 0u;
    uint64_t exp_dp = sm->n ? (((uint64_t)sm->n + exp_de - 1u) / exp_de) : 0u;
    if (sm->key_parts != exp_kp || sm->doc_parts != exp_dp)
        return SP_ERR_CORRUPT;
    if (sm->n == 0u) {
        if (sm->nleaves != 0u || sm->nleaves_shift != 0u)
            return SP_ERR_CORRUPT;
    } else {
        if (sm->nleaves == 0u || sm->nleaves > (1u << 30) || !sp_is_pow2_u32(sm->nleaves)
            || sm->nleaves_shift > 30u || (1u << sm->nleaves_shift) != sm->nleaves)
            return SP_ERR_CORRUPT;
    }

    mds_bkd_rt_t rt;
    if (mds_bkd_rt_get(st, sm, &rt) != SP_OK)
        return SP_ERR_CORRUPT;
    for (uint32_t i = 1u; i < sm->nleaves; i++) {
        if (rt.sdims[i] >= sm->dims)
            return SP_ERR_CORRUPT;
    }
    if (sm->n > 0u) {
        for (uint32_t d = 0u; d < sm->dims; d++) {
            uint32_t off = d * sm->bpd;
            if (mds_bkd_cmp_bpd(sm->minp + off, sm->maxp + off, sm->bpd) > 0)
                return SP_ERR_CORRUPT;
        }
        if (sm->type == (uint32_t)MDS_BKD_LATLON) {
            double la = mds_bkd_dec_f64(sm->minp);
            double lb = mds_bkd_dec_f64(sm->maxp);
            double oa = mds_bkd_dec_f64(sm->minp + 8u);
            double ob = mds_bkd_dec_f64(sm->maxp + 8u);
            if (!(la >= -90.0 && lb <= 90.0 && la <= lb && oa >= -180.0 && ob <= 180.0 && oa <= ob))
                return SP_ERR_CORRUPT;
        }
        for (uint32_t li = 0u; li < sm->nleaves; li++) {
            uint32_t a = mds_bkd_leaf_start(sm->n, sm->nleaves_shift, li);
            uint32_t z = mds_bkd_leaf_start(sm->n, sm->nleaves_shift, li + 1u);
            if (a >= z)
                continue;
            const uint8_t* lm = rt.lmin + (size_t)li * sm->kb;
            const uint8_t* lx = rt.lmax + (size_t)li * sm->kb;
            for (uint32_t d = 0u; d < sm->dims; d++) {
                uint32_t off = d * sm->bpd;
                if (mds_bkd_cmp_bpd(lm + off, lx + off, sm->bpd) > 0)
                    return SP_ERR_CORRUPT;
            }
            if (sm->type == (uint32_t)MDS_BKD_LATLON) {
                double la = mds_bkd_dec_f64(lm);
                double lb = mds_bkd_dec_f64(lx);
                double oa = mds_bkd_dec_f64(lm + 8u);
                double ob = mds_bkd_dec_f64(lx + 8u);
                if (!(la >= -90.0 && lb <= 90.0 && la <= lb && oa >= -180.0 && ob <= 180.0 && oa <= ob))
                    return SP_ERR_CORRUPT;
            }
        }
    }

    uint32_t tot = rt.hdr->total_parts;
    uint32_t pcnt = sp_store_part_count(st);
    uint8_t* seen = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
    if (pcnt && !seen)
        return SP_ERR_OOM;
    for (uint32_t i = 0u; i < tot; i++) {
        uint32_t pid = rt.key_pids[i];
        if (pid >= pcnt || seen[pid]) {
            free(seen);
            return SP_ERR_CORRUPT;
        }
        seen[pid] = 1u;
        const sp_part_entry_t* pe = sp_store_part_entry_const(st, pid);
        if (!pe || (pe->flags & SP_PART_FREE) != 0u) {
            free(seen);
            return SP_ERR_CORRUPT;
        }
        const void* pbase = NULL;
        int rc = sp_part_acquire_ro(st, pid, &pbase);
        if (rc != SP_OK) {
            free(seen);
            return rc;
        }
        int ok = mds_sp_dpart_valid(st, pid, pbase, (uint32_t)SP_KIND_BKDTREE);
        sp_part_release_ro(st, pid);
        if (!ok) {
            free(seen);
            return SP_ERR_CORRUPT;
        }
    }
    free(seen);
    return SP_OK;
}

enum { MDS_BKD_OUTSIDE = 0, MDS_BKD_CROSSES = 1, MDS_BKD_INSIDE = 2 };
enum { MDS_BKD_MODE_RANGE = 0, MDS_BKD_MODE_GBOX = 1, MDS_BKD_MODE_GDIST = 2 };

typedef struct {
    const uint8_t* lo;
    const uint8_t* hi;
    uint32_t dims;
    uint32_t bpd;
} mds_bkd_rq_t;

typedef struct {
    double min_lat;
    double max_lat;
    double min_lon;
    double max_lon;
} mds_bkd_gbox_t;

typedef struct {
    double lat;
    double lon;
    double meters;
    double bmin_lat;
    double bmax_lat;
    double bmin_lon;
    double bmax_lon;
} mds_bkd_gdist_t;

typedef struct {
    uint32_t* v;
    size_t n;
    size_t cap;
    uint64_t count_only;
    int is_count_only;
    int pad0;
} mds_bkd_sink_t;

static int mds_bkd_sink_reserve(mds_bkd_sink_t* s, size_t add)
{
    if (s->n + add <= s->cap)
        return SP_OK;
    size_t nc = s->cap ? s->cap : 64u;
    while (nc < s->n + add) {
        if (nc > SIZE_MAX / (2u * sizeof(uint32_t)))
            return SP_ERR_OOM;
        nc <<= 1;
    }
    uint32_t* nv = (uint32_t*)realloc(s->v, nc * sizeof(uint32_t));
    if (!nv)
        return SP_ERR_OOM;
    s->v = nv;
    s->cap = nc;
    return SP_OK;
}

static inline int mds_bkd_sink_push_one(mds_bkd_sink_t* s, uint32_t doc)
{
    if (s->is_count_only) {
        s->count_only++;
        return SP_OK;
    }
    if (__builtin_expect(s->n == s->cap, 0)) {
        int rc = mds_bkd_sink_reserve(s, 1u);
        if (rc != SP_OK)
            return rc;
    }
    s->v[s->n++] = doc;
    return SP_OK;
}

static inline int mds_bkd_range_rel(const mds_bkd_rq_t* q, const uint8_t* cmin, const uint8_t* cmax)
{
    int cross = 0;
    for (uint32_t d = 0u; d < q->dims; d++) {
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

static inline int mds_bkd_range_hit(const mds_bkd_rq_t* q, const uint8_t* key)
{
    for (uint32_t d = 0u; d < q->dims; d++) {
        uint32_t off = d * q->bpd;
        if (mds_bkd_cmp_bpd(key + off, q->lo + off, q->bpd) < 0
            || mds_bkd_cmp_bpd(key + off, q->hi + off, q->bpd) > 0)
            return 0;
    }
    return 1;
}

static inline int mds_bkd_lon_rel(double a, double b, double mn, double mx)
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

static inline int mds_bkd_gbox_rel(const mds_bkd_gbox_t* q, const uint8_t* cmin, const uint8_t* cmax)
{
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

static inline int mds_bkd_gbox_hit(const mds_bkd_gbox_t* q, const uint8_t* key)
{
    double lat = mds_bkd_dec_f64(key);
    double lon = mds_bkd_dec_f64(key + 8);
    int lon_ok = q->min_lon <= q->max_lon ? (lon >= q->min_lon && lon <= q->max_lon)
                                          : (lon >= q->min_lon || lon <= q->max_lon);
    return lat >= q->min_lat && lat <= q->max_lat && lon_ok;
}

static double mds_bkd_haversine(double lat1, double lon1, double lat2, double lon2)
{
    if ((lat1 == 90.0 && lat2 == 90.0) || (lat1 == -90.0 && lat2 == -90.0))
        return 0.0;
    double dlon = lon2 - lon1;
    if (dlon > 180.0)
        dlon -= 360.0;
    else if (dlon < -180.0)
        dlon += 360.0;
    double r = MDS_SP_PI / 180.0;
    double p1 = lat1 * r, p2 = lat2 * r;
    double c1 = (lat1 == 90.0 || lat1 == -90.0) ? 0.0 : cos(p1);
    double c2 = (lat2 == 90.0 || lat2 == -90.0) ? 0.0 : cos(p2);
    double s1 = sin((p2 - p1) * 0.5);
    double s2 = sin(dlon * r * 0.5);
    double h = s1 * s1 + c1 * c2 * s2 * s2;
    if (h > 1.0)
        h = 1.0;
    return 2.0 * MDS_BKD_EARTH_M * asin(sqrt(h));
}

static inline int mds_bkd_lon_near(double a, double b, double c)
{
    double da = a - c, db = b - c;
    return (da >= -90.0 && db <= 90.0) || (da + 360.0 >= -90.0 && db + 360.0 <= 90.0)
        || (da - 360.0 >= -90.0 && db - 360.0 <= 90.0);
}

static int mds_bkd_gdist_rel(const mds_bkd_gdist_t* q, const uint8_t* cmin, const uint8_t* cmax)
{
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

static inline int mds_bkd_gdist_hit(const mds_bkd_gdist_t* q, const uint8_t* key)
{
    return mds_bkd_haversine(q->lat, q->lon, mds_bkd_dec_f64(key), mds_bkd_dec_f64(key + 8)) <= q->meters;
}

typedef struct {
    const mds_bkd_smeta_t* sm;
    const uint8_t* splits;
    const uint8_t* sdims;
    const uint8_t* lmin;
    const uint8_t* lmax;
    mds_sp_rcache_t krc;
    mds_sp_rcache_t drc;
    const void* q;
    mds_bkd_sink_t* sink;
    int mode;
    int pad0;
    uint8_t cmin[MDS_BKD_MAX_KEY];
    uint8_t cmax[MDS_BKD_MAX_KEY];
} mds_bkd_qctx_t;

static inline int mds_bkd_eval_rel(const mds_bkd_qctx_t* c, const uint8_t* cmin, const uint8_t* cmax)
{
    if (__builtin_expect(c->mode == MDS_BKD_MODE_RANGE, 1))
        return mds_bkd_range_rel((const mds_bkd_rq_t*)c->q, cmin, cmax);
    if (c->mode == MDS_BKD_MODE_GBOX)
        return mds_bkd_gbox_rel((const mds_bkd_gbox_t*)c->q, cmin, cmax);
    return mds_bkd_gdist_rel((const mds_bkd_gdist_t*)c->q, cmin, cmax);
}

static int mds_bkd_emit_range_docs(mds_bkd_qctx_t* c, uint32_t a, uint32_t z)
{
    uint32_t take_tot = z - a;
    if (take_tot == 0u)
        return SP_OK;
    if (c->sink->is_count_only) {
        c->sink->count_only += take_tot;
        return SP_OK;
    }
    int rc = mds_bkd_sink_reserve(c->sink, take_tot);
    if (rc != SP_OK)
        return rc;
    uint32_t cur = a;
    while (cur < z) {
        uint32_t doff = 0u;
        rc = mds_sp_pin(&c->drc, cur, &doff);
        if (rc != SP_OK)
            return rc;
        uint32_t chunk = c->drc.epp - doff;
        if (chunk > z - cur)
            chunk = z - cur;
        memcpy(c->sink->v + c->sink->n, ((const uint32_t*)(const void*)mds_sp_payload(c->drc.base)) + doff,
            (size_t)chunk * sizeof(uint32_t));
        c->sink->n += chunk;
        cur += chunk;
    }
    return SP_OK;
}

// Chunked, zero-indirection leaf scanner (1 partition pin per chunk instead of 512 per leaf!)
static int mds_bkd_scan_leaf(mds_bkd_qctx_t* c, uint32_t a, uint32_t z)
{
    const mds_bkd_smeta_t* sm = c->sm;
    uint32_t kb = sm->kb;
    int count_only = c->sink->is_count_only;
    uint32_t cur = a;

    if (c->mode == MDS_BKD_MODE_RANGE) {
        const mds_bkd_rq_t* rq = (const mds_bkd_rq_t*)c->q;
        if (rq->bpd == 8u && rq->dims == 2u) {
            uint64_t lo0, hi0, lo1, hi1;
            memcpy(&lo0, rq->lo, 8u);
            memcpy(&hi0, rq->hi, 8u);
            memcpy(&lo1, rq->lo + 8u, 8u);
            memcpy(&hi1, rq->hi + 8u, 8u);
            lo0 = __builtin_bswap64(lo0);
            hi0 = __builtin_bswap64(hi0);
            lo1 = __builtin_bswap64(lo1);
            hi1 = __builtin_bswap64(hi1);
            while (cur < z) {
                uint32_t koff = 0u;
                int rc = mds_sp_pin(&c->krc, cur, &koff);
                if (rc != SP_OK)
                    return rc;
                uint32_t chunk = c->krc.epp - koff;
                if (chunk > z - cur)
                    chunk = z - cur;
                const uint8_t* kp = mds_sp_payload(c->krc.base) + (size_t)koff * 16u;
                if (count_only) {
                    uint64_t hits = 0u;
                    for (uint32_t j = 0u; j < chunk; j++, kp += 16u) {
                        uint64_t k0, k1;
                        memcpy(&k0, kp, 8u);
                        k0 = __builtin_bswap64(k0);
                        if (k0 < lo0 || k0 > hi0)
                            continue;
                        memcpy(&k1, kp + 8u, 8u);
                        k1 = __builtin_bswap64(k1);
                        if (k1 >= lo1 && k1 <= hi1)
                            hits++;
                    }
                    c->sink->count_only += hits;
                } else {
                    for (uint32_t j = 0u; j < chunk; j++, kp += 16u) {
                        uint64_t k0, k1;
                        memcpy(&k0, kp, 8u);
                        k0 = __builtin_bswap64(k0);
                        if (k0 < lo0 || k0 > hi0)
                            continue;
                        memcpy(&k1, kp + 8u, 8u);
                        k1 = __builtin_bswap64(k1);
                        if (k1 < lo1 || k1 > hi1)
                            continue;
                        uint32_t doff = 0u;
                        rc = mds_sp_pin(&c->drc, cur + j, &doff);
                        if (rc != SP_OK)
                            return rc;
                        uint32_t doc = ((const uint32_t*)(const void*)mds_sp_payload(c->drc.base))[doff];
                        rc = mds_bkd_sink_push_one(c->sink, doc);
                        if (rc != SP_OK)
                            return rc;
                    }
                }
                cur += chunk;
            }
            return SP_OK;
        }
        while (cur < z) {
            uint32_t koff = 0u;
            int rc = mds_sp_pin(&c->krc, cur, &koff);
            if (rc != SP_OK)
                return rc;
            uint32_t chunk = c->krc.epp - koff;
            if (chunk > z - cur)
                chunk = z - cur;
            const uint8_t* kp = mds_sp_payload(c->krc.base) + (size_t)koff * kb;
            for (uint32_t j = 0u; j < chunk; j++, kp += kb) {
                if (!mds_bkd_range_hit(rq, kp))
                    continue;
                if (count_only) {
                    c->sink->count_only++;
                } else {
                    uint32_t doff = 0u;
                    rc = mds_sp_pin(&c->drc, cur + j, &doff);
                    if (rc != SP_OK)
                        return rc;
                    uint32_t doc = ((const uint32_t*)(const void*)mds_sp_payload(c->drc.base))[doff];
                    rc = mds_bkd_sink_push_one(c->sink, doc);
                    if (rc != SP_OK)
                        return rc;
                }
            }
            cur += chunk;
        }
        return SP_OK;
    }

    if (c->mode == MDS_BKD_MODE_GBOX) {
        const mds_bkd_gbox_t* gq = (const mds_bkd_gbox_t*)c->q;
        while (cur < z) {
            uint32_t koff = 0u;
            int rc = mds_sp_pin(&c->krc, cur, &koff);
            if (rc != SP_OK)
                return rc;
            uint32_t chunk = c->krc.epp - koff;
            if (chunk > z - cur)
                chunk = z - cur;
            const uint8_t* kp = mds_sp_payload(c->krc.base) + (size_t)koff * kb;
            for (uint32_t j = 0u; j < chunk; j++, kp += kb) {
                if (!mds_bkd_gbox_hit(gq, kp))
                    continue;
                uint32_t doff = 0u;
                rc = mds_sp_pin(&c->drc, cur + j, &doff);
                if (rc != SP_OK)
                    return rc;
                uint32_t doc = ((const uint32_t*)(const void*)mds_sp_payload(c->drc.base))[doff];
                rc = mds_bkd_sink_push_one(c->sink, doc);
                if (rc != SP_OK)
                    return rc;
            }
            cur += chunk;
        }
        return SP_OK;
    }

    const mds_bkd_gdist_t* gd = (const mds_bkd_gdist_t*)c->q;
    while (cur < z) {
        uint32_t koff = 0u;
        int rc = mds_sp_pin(&c->krc, cur, &koff);
        if (rc != SP_OK)
            return rc;
        uint32_t chunk = c->krc.epp - koff;
        if (chunk > z - cur)
            chunk = z - cur;
        const uint8_t* kp = mds_sp_payload(c->krc.base) + (size_t)koff * kb;
        for (uint32_t j = 0u; j < chunk; j++, kp += kb) {
            if (!mds_bkd_gdist_hit(gd, kp))
                continue;
            uint32_t doff = 0u;
            rc = mds_sp_pin(&c->drc, cur + j, &doff);
            if (rc != SP_OK)
                return rc;
            uint32_t doc = ((const uint32_t*)(const void*)mds_sp_payload(c->drc.base))[doff];
            rc = mds_bkd_sink_push_one(c->sink, doc);
            if (rc != SP_OK)
                return rc;
        }
        cur += chunk;
    }
    return SP_OK;
}

static int mds_bkd_visit(mds_bkd_qctx_t* c, uint32_t node, uint32_t depth)
{
    const mds_bkd_smeta_t* sm = c->sm;
    if (__builtin_expect(depth >= 32u, 0))
        return SP_ERR_CORRUPT;
    int r = mds_bkd_eval_rel(c, c->cmin, c->cmax);
    if (r == MDS_BKD_OUTSIDE)
        return SP_OK;
    if (r == MDS_BKD_INSIDE) {
        uint32_t a = node, z = node;
        while (a < sm->nleaves) {
            a <<= 1;
            z = (z << 1) + 1u;
        }
        a = mds_bkd_leaf_start(sm->n, sm->nleaves_shift, a - sm->nleaves);
        z = mds_bkd_leaf_start(sm->n, sm->nleaves_shift, z - sm->nleaves + 1u);
        return mds_bkd_emit_range_docs(c, a, z);
    }
    if (node >= sm->nleaves) {
        uint32_t li = node - sm->nleaves;
        uint32_t a = mds_bkd_leaf_start(sm->n, sm->nleaves_shift, li);
        uint32_t z = mds_bkd_leaf_start(sm->n, sm->nleaves_shift, li + 1u);
        if (a >= z)
            return SP_OK;
        // Meta-resident tight leaf bbox test in idx.mds (0 data touches if OUTSIDE or count-only INSIDE!)
        int lr = mds_bkd_eval_rel(c, c->lmin + (size_t)li * sm->kb, c->lmax + (size_t)li * sm->kb);
        if (lr == MDS_BKD_OUTSIDE)
            return SP_OK;
        if (lr == MDS_BKD_INSIDE)
            return mds_bkd_emit_range_docs(c, a, z);
        return mds_bkd_scan_leaf(c, a, z);
    }
    uint32_t dim = c->sdims[node];
    if (__builtin_expect(dim >= sm->dims, 0))
        return SP_ERR_CORRUPT;
    uint32_t off = dim * sm->bpd;
    uint8_t save[MDS_BKD_MAX_BPD] = { 0 };
    const uint8_t* sp = c->splits + (size_t)node * sm->bpd;
    mds_bkd_copy_bpd(save, c->cmax + off, sm->bpd);
    mds_bkd_copy_bpd(c->cmax + off, sp, sm->bpd);
    int rc = mds_bkd_visit(c, 2u * node, depth + 1u);
    mds_bkd_copy_bpd(c->cmax + off, save, sm->bpd);
    if (rc != SP_OK)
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
        return SP_OK;
    }
    if (n == 1u) {
        *out_v = v;
        *out_n = 1u;
        return SP_OK;
    }
    if (n <= 64u) {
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
        return SP_OK;
    }
    if (n <= 512u) {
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
        return SP_OK;
    }
    uint32_t* tmp = (uint32_t*)malloc(n * sizeof(uint32_t));
    if (!tmp) {
        free(v);
        return SP_ERR_OOM;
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
        for (size_t i = 0u; i < n; i++)
            cnt[((src[i] >> sh) & 0xFFu) + 1u]++;
        for (size_t i = 1u; i <= 256u; i++)
            cnt[i] += cnt[i - 1u];
        for (size_t i = 0u; i < n; i++)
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
    return SP_OK;
}

static int mds_bkd_run_query(sp_store_t* st, int mode, const void* q, int count_only,
    uint32_t** out_docs, size_t* out_n, uint64_t* out_cnt)
{
    const mds_bkd_smeta_t* sm = (const mds_bkd_smeta_t*)sp_store_smeta_const(st);
    if (out_docs)
        *out_docs = NULL;
    if (out_n)
        *out_n = 0u;
    if (out_cnt)
        *out_cnt = 0u;
    if (__builtin_expect(sm->magic != MDS_BKD_MAGIC || !mds_bkd_type_dims_ok(sm->type, sm->dims, sm->bpd)
            || sm->kb != sm->dims * sm->bpd || sm->kb > MDS_BKD_MAX_KEY, 0))
        return SP_ERR_CORRUPT;
    if (sm->n == 0u)
        return SP_OK;
    if (__builtin_expect(sm->nleaves == 0u || sm->nleaves > (1u << 30) || !sp_is_pow2_u32(sm->nleaves)
            || sm->nleaves_shift > 30u || (1u << sm->nleaves_shift) != sm->nleaves
            || sm->keys_epp == 0u || sm->docs_epp == 0u, 0))
        return SP_ERR_CORRUPT;

    mds_bkd_rt_t rt;
    int rc = mds_bkd_rt_get(st, sm, &rt);
    if (rc != SP_OK)
        return rc;

    mds_bkd_sink_t sink = { NULL, 0u, 0u, 0u, count_only, 0 };
    mds_bkd_qctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.sm = sm;
    ctx.splits = rt.splits;
    ctx.sdims = rt.sdims;
    ctx.lmin = rt.lmin;
    ctx.lmax = rt.lmax;
    mds_sp_rc_init(&ctx.krc, st, rt.key_pids, sm->key_parts, sm->keys_epp, sm->keys_inv);
    mds_sp_rc_init(&ctx.drc, st, rt.doc_pids, sm->doc_parts, sm->docs_epp, sm->docs_inv);
    ctx.q = q;
    ctx.sink = &sink;
    ctx.mode = mode;
    memcpy(ctx.cmin, sm->minp, sm->kb);
    memcpy(ctx.cmax, sm->maxp, sm->kb);
    rc = mds_bkd_visit(&ctx, 1u, 0u);
    mds_sp_done(&ctx.krc);
    mds_sp_done(&ctx.drc);
    if (rc != SP_OK) {
        free(sink.v);
        return rc;
    }
    if (count_only) {
        free(sink.v);
        if (out_cnt)
            *out_cnt = sink.count_only;
        return SP_OK;
    }
    return mds_bkd_dedup_sort(sink.v, sink.n, out_docs, out_n);
}

int mds_bkd_range(sp_store_t* st, const uint8_t* lo, const uint8_t* hi, uint32_t** out_docs, size_t* out_n)
{
    if (!st || !lo || !hi || !out_docs || !out_n)
        return SP_ERR_INVALID;
    *out_docs = NULL;
    *out_n = 0u;
    const mds_bkd_smeta_t* sm = (const mds_bkd_smeta_t*)sp_store_smeta_const(st);
    if (__builtin_expect(sm->magic != MDS_BKD_MAGIC || !mds_bkd_type_dims_ok(sm->type, sm->dims, sm->bpd)
            || sm->kb != sm->dims * sm->bpd || sm->kb > MDS_BKD_MAX_KEY, 0))
        return SP_ERR_CORRUPT;
    for (uint32_t d = 0u; d < sm->dims; d++) {
        if (memcmp(lo + (size_t)d * sm->bpd, hi + (size_t)d * sm->bpd, sm->bpd) > 0)
            return SP_OK;
    }
    mds_bkd_rq_t q = { lo, hi, sm->dims, sm->bpd };
    return mds_bkd_run_query(st, MDS_BKD_MODE_RANGE, &q, 0, out_docs, out_n, NULL);
}

int mds_bkd_range_count(sp_store_t* st, const uint8_t* lo, const uint8_t* hi, uint64_t* out_count)
{
    if (!st || !lo || !hi || !out_count)
        return SP_ERR_INVALID;
    *out_count = 0u;
    const mds_bkd_smeta_t* sm = (const mds_bkd_smeta_t*)sp_store_smeta_const(st);
    if (__builtin_expect(sm->magic != MDS_BKD_MAGIC || !mds_bkd_type_dims_ok(sm->type, sm->dims, sm->bpd)
            || sm->kb != sm->dims * sm->bpd || sm->kb > MDS_BKD_MAX_KEY, 0))
        return SP_ERR_CORRUPT;
    for (uint32_t d = 0u; d < sm->dims; d++) {
        if (memcmp(lo + (size_t)d * sm->bpd, hi + (size_t)d * sm->bpd, sm->bpd) > 0)
            return SP_OK;
    }
    mds_bkd_rq_t q = { lo, hi, sm->dims, sm->bpd };
    return mds_bkd_run_query(st, MDS_BKD_MODE_RANGE, &q, 1, NULL, NULL, out_count);
}

int mds_bkd_geo_box(sp_store_t* st, double min_lat, double max_lat, double min_lon, double max_lon,
    uint32_t** out_docs, size_t* out_n)
{
    if (!st || !out_docs || !out_n)
        return SP_ERR_INVALID;
    *out_docs = NULL;
    *out_n = 0u;
    const mds_bkd_smeta_t* sm = (const mds_bkd_smeta_t*)sp_store_smeta_const(st);
    if (__builtin_expect(sm->magic != MDS_BKD_MAGIC || sm->type != (uint32_t)MDS_BKD_LATLON
            || sm->dims != 2u || sm->bpd != 8u || sm->kb != 16u, 0))
        return SP_ERR_CORRUPT;
    if (!(min_lat >= -90.0 && min_lat <= 90.0 && max_lat >= -90.0 && max_lat <= 90.0
            && min_lon >= -180.0 && min_lon <= 180.0 && max_lon >= -180.0 && max_lon <= 180.0))
        return SP_ERR_INVALID;
    if (min_lat > max_lat)
        return SP_OK;
    mds_bkd_gbox_t q = { min_lat, max_lat, min_lon, max_lon };
    return mds_bkd_run_query(st, MDS_BKD_MODE_GBOX, &q, 0, out_docs, out_n, NULL);
}

int mds_bkd_geo_dist(sp_store_t* st, double lat, double lon, double meters, uint32_t** out_docs, size_t* out_n)
{
    if (!st || !out_docs || !out_n)
        return SP_ERR_INVALID;
    *out_docs = NULL;
    *out_n = 0u;
    const mds_bkd_smeta_t* sm = (const mds_bkd_smeta_t*)sp_store_smeta_const(st);
    if (__builtin_expect(sm->magic != MDS_BKD_MAGIC || sm->type != (uint32_t)MDS_BKD_LATLON
            || sm->dims != 2u || sm->bpd != 8u || sm->kb != 16u, 0))
        return SP_ERR_CORRUPT;
    if (!(lat >= -90.0 && lat <= 90.0 && lon >= -180.0 && lon <= 180.0 && isfinite(meters) && meters >= 0.0))
        return SP_ERR_INVALID;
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
    if (mnl > -MDS_SP_PI * 0.5 && mxl < MDS_SP_PI * 0.5) {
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
        if (mnl < -MDS_SP_PI * 0.5)
            mnl = -MDS_SP_PI * 0.5;
        if (mxl > MDS_SP_PI * 0.5)
            mxl = MDS_SP_PI * 0.5;
        a = -MDS_SP_PI;
        b = MDS_SP_PI;
    }
    q.bmin_lat = mnl * deg;
    q.bmax_lat = mxl * deg;
    q.bmin_lon = a * deg;
    q.bmax_lon = b * deg;
    return mds_bkd_run_query(st, MDS_BKD_MODE_GDIST, &q, 0, out_docs, out_n, NULL);
}
