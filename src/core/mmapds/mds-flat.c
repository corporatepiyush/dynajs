#include "mds-flat.h"

#include <math.h>
#include <stdlib.h>

// --- Fenwick (2-level blocked: top-level block_bit[] + partition-local Fenwick) ---

static uint32_t* mds_fw_pids(mds_store_t* st)
{
    return (uint32_t*)mds_store_routing_ptr(st, NULL);
}

static const uint32_t* mds_fw_pids_const(const mds_store_t* st)
{
    return (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
}

static double* mds_fw_block_bit(mds_store_t* st, uint32_t num_parts)
{
    size_t off = (((size_t)num_parts * sizeof(uint32_t)) + 7u) & ~7u;
    return (double*)(void*)((uint8_t*)mds_store_routing_ptr(st, NULL) + off);
}

static const double* mds_fw_block_bit_const(const mds_store_t* st, uint32_t num_parts)
{
    size_t off = (((size_t)num_parts * sizeof(uint32_t)) + 7u) & ~7u;
    return (const double*)(const void*)((const uint8_t*)mds_store_routing_ptr_const(st, NULL) + off);
}

int mds_fenwick_init(mds_store_t* st, uint32_t n, const double* init_vals)
{
    if (!st || n > (1u << 26))
        return MDS_ERR_INVALID;
    mds_fenwick_smeta_t* sm = (mds_fenwick_smeta_t*)mds_store_smeta(st);
    if (sm->magic == MDS_FENWICK_MAGIC)
        return MDS_OK;

    uint32_t epp = mds_store_part_size(st) / 8u;
    uint32_t nparts = n ? ((n + epp - 1u) / epp) : 0u;
    size_t pids_bytes = (((size_t)nparts * sizeof(uint32_t)) + 7u) & ~7u;
    size_t rout_bytes = pids_bytes + (size_t)nparts * sizeof(double);

    int rc = mds_store_routing_resize(st, rout_bytes);
    if (rc != MDS_OK)
        return rc;
    if (rout_bytes > 0)
        memset(mds_store_routing_ptr(st, NULL), 0, rout_bytes);

    for (uint32_t p = 0; p < nparts; p++) {
        uint32_t pid = MDS_INVALID_ID;
        rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pid);
        if (rc != MDS_OK)
            return rc;
        mds_fw_pids(st)[p] = pid;
    }

    double total = 0.0;
    if (init_vals && n > 0u) {
        double* bbit = mds_fw_block_bit(st, nparts);
        for (uint32_t p = 0; p < nparts; p++) {
            uint32_t pid = mds_fw_pids_const(st)[p];
            uint32_t start = p * epp;
            uint32_t len = (start + epp <= n) ? epp : (n - start);
            void* pbase = NULL;
            rc = mds_part_acquire_rw(st, pid, &pbase);
            if (rc != MDS_OK)
                return rc;
            double* bit = (double*)pbase;
            double bsum = 0.0;
            for (uint32_t i = 0; i < len; i++) {
                bit[i] = init_vals[start + i];
                bsum += init_vals[start + i];
            }
            for (uint32_t i = 1u; i <= len; i++) {
                uint32_t j = i + (i & (~i + 1u));
                if (j <= len)
                    bit[j - 1u] += bit[i - 1u];
            }
            mds_part_release_rw(st, pid, 1);
            total += bsum;
            for (uint32_t k = p + 1u; k <= nparts; k += (k & (~k + 1u)))
                bbit[k - 1u] += bsum;
        }
    }

    sm = (mds_fenwick_smeta_t*)mds_store_smeta(st);
    sm->magic = MDS_FENWICK_MAGIC;
    sm->n = n;
    sm->elems_per_part = epp;
    sm->num_parts = nparts;
    sm->total_sum = total;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_fenwick_update(mds_store_t* st, uint32_t idx, double delta)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    mds_fenwick_smeta_t* sm = (mds_fenwick_smeta_t*)mds_store_smeta(st);
    if (idx >= sm->n)
        return MDS_ERR_INVALID;
    if (delta == 0.0)
        return MDS_OK;

    uint32_t sh = mds_store_part_shift(st) - 3u;
    uint32_t epp = 1u << sh;
    uint32_t p = idx >> sh;
    if (__builtin_expect(p >= sm->num_parts, 0))
        return MDS_ERR_CORRUPT;
    uint32_t local = idx & (epp - 1u);
    uint32_t start = p << sh;
    uint32_t len = (start + epp <= sm->n) ? epp : (sm->n - start);
    uint32_t pid = mds_fw_pids_const(st)[p];

    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    double* bit = (double*)pbase;
    for (uint32_t i = local + 1u; i <= len; i += (i & (~i + 1u)))
        bit[i - 1u] += delta;
    mds_part_release_rw(st, pid, 1);

    double* bbit = mds_fw_block_bit(st, sm->num_parts);
    for (uint32_t k = p + 1u; k <= sm->num_parts; k += (k & (~k + 1u)))
        bbit[k - 1u] += delta;
    sm->total_sum += delta;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_fenwick_prefix_sum(mds_store_t* st, uint32_t idx, double* out)
{
    if (!st || !out)
        return MDS_ERR_INVALID;
    const mds_fenwick_smeta_t* sm = (const mds_fenwick_smeta_t*)mds_store_smeta_const(st);
    if (idx >= sm->n)
        return MDS_ERR_INVALID;

    uint32_t sh = mds_store_part_shift(st) - 3u;
    uint32_t p = idx >> sh;
    if (__builtin_expect(p >= sm->num_parts, 0))
        return MDS_ERR_CORRUPT;
    uint32_t local = idx & ((1u << sh) - 1u);

    double s = 0.0;
    const double* bbit = mds_fw_block_bit_const(st, sm->num_parts);
    for (uint32_t k = p; k > 0u; k -= (k & (~k + 1u)))
        s += bbit[k - 1u];

    uint32_t pid = mds_fw_pids_const(st)[p];
    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    const double* bit = (const double*)pbase;
    for (uint32_t i = local + 1u; i > 0u; i -= (i & (~i + 1u)))
        s += bit[i - 1u];
    mds_part_release_ro(st, pid);
    *out = s;
    return MDS_OK;
}

int mds_fenwick_range_query(mds_store_t* st, uint32_t lo, uint32_t hi, double* out)
{
    if (!st || !out)
        return MDS_ERR_INVALID;
    const mds_fenwick_smeta_t* sm = (const mds_fenwick_smeta_t*)mds_store_smeta_const(st);
    if (lo > hi) {
        *out = 0.0;
        return MDS_OK;
    }
    if (hi >= sm->n)
        return MDS_ERR_INVALID;
    double sh = 0.0, sl = 0.0;
    int rc = mds_fenwick_prefix_sum(st, hi, &sh);
    if (rc != MDS_OK)
        return rc;
    if (lo > 0u) {
        rc = mds_fenwick_prefix_sum(st, lo - 1u, &sl);
        if (rc != MDS_OK)
            return rc;
    }
    *out = sh - sl;
    return MDS_OK;
}

int mds_fenwick_get(mds_store_t* st, uint32_t idx, double* out)
{
    return mds_fenwick_range_query(st, idx, idx, out);
}

int mds_fenwick_lower_bound(mds_store_t* st, double target, int upper, uint32_t* out)
{
    if (!st || !out || isnan(target))
        return MDS_ERR_INVALID;
    const mds_fenwick_smeta_t* sm = (const mds_fenwick_smeta_t*)mds_store_smeta_const(st);
    if (sm->n == 0u) {
        *out = 0u;
        return MDS_OK;
    }
    if (!upper && target <= 0.0) {
        *out = 0u;
        return MDS_OK;
    }

    // Step 1: binary lift over top-level block_bit[] in meta.mds (0 partition I/O)
    const double* bbit = mds_fw_block_bit_const(st, sm->num_parts);
    uint32_t bpos = 0u;
    double acc = 0.0;
    uint32_t step = 1u;
    while (step <= (sm->num_parts >> 1))
        step <<= 1;
    for (; step > 0u; step >>= 1) {
        uint32_t nxt = bpos + step;
        if (nxt <= sm->num_parts) {
            double cand = acc + bbit[nxt - 1u];
            if (upper ? (cand <= target) : (cand < target)) {
                acc = cand;
                bpos = nxt;
            }
        }
    }
    if (bpos >= sm->num_parts) {
        *out = sm->n;
        return MDS_OK;
    }

    // Step 2: binary lift inside the single owning partition
    uint32_t epp = sm->elems_per_part;
    uint32_t start = bpos * epp;
    uint32_t len = (start + epp <= sm->n) ? epp : (sm->n - start);
    uint32_t pid = mds_fw_pids_const(st)[bpos];
    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    const double* bit = (const double*)pbase;
    uint32_t lpos = 0u;
    uint32_t lstep = 1u;
    while (lstep <= (len >> 1))
        lstep <<= 1;
    for (; lstep > 0u; lstep >>= 1) {
        uint32_t nxt = lpos + lstep;
        if (nxt <= len) {
            double cand = acc + bit[nxt - 1u];
            if (upper ? (cand <= target) : (cand < target)) {
                acc = cand;
                lpos = nxt;
            }
        }
    }
    mds_part_release_ro(st, pid);
    *out = start + lpos;
    return MDS_OK;
}

int mds_fenwick_clear(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    mds_fenwick_smeta_t* sm = (mds_fenwick_smeta_t*)mds_store_smeta(st);
    uint32_t psize = mds_store_part_size(st);
    const uint32_t* pids = mds_fw_pids_const(st);
    for (uint32_t p = 0; p < sm->num_parts; p++) {
        void* pbase = NULL;
        int rc = mds_part_acquire_rw(st, pids[p], &pbase);
        if (rc != MDS_OK)
            return rc;
        memset(pbase, 0, psize);
        mds_part_release_rw(st, pids[p], 1);
    }
    if (sm->num_parts > 0u)
        memset(mds_fw_block_bit(st, sm->num_parts), 0, (size_t)sm->num_parts * sizeof(double));
    sm->total_sum = 0.0;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

// --- SegTree (8-ary cache-line-aligned segment tree: sum / min / max) ---

static inline double mds_seg_identity(uint32_t op)
{
    if (op == (uint32_t)MDS_SEG_MIN)
        return (double)INFINITY;
    if (op == (uint32_t)MDS_SEG_MAX)
        return -(double)INFINITY;
    return 0.0;
}

static inline double mds_seg_combine(uint32_t op, double a, double b)
{
    if (op == (uint32_t)MDS_SEG_SUM)
        return a + b;
    if (isnan(a) || isnan(b))
        return (double)NAN;
    if (op == (uint32_t)MDS_SEG_MIN) {
        if (a == b && a == 0.0)
            return (signbit(a) || signbit(b)) ? -0.0 : 0.0;
        return a < b ? a : b;
    }
    if (a == b && a == 0.0)
        return (!signbit(a) || !signbit(b)) ? 0.0 : -0.0;
    return a > b ? a : b;
}

// Cached single-partition reader for SegTree inner loops (0 hardware udiv + pinned RO cursor)
typedef struct {
    mds_part_rc_t rc;
    const uint32_t* pids;
    uint32_t max_parts;
    uint32_t sh;
} mds_seg_rcache_t;

static inline void mds_seg_rcache_init(mds_seg_rcache_t* rc, mds_store_t* st, const uint32_t* pids, uint32_t max_parts)
{
    mds_part_rc_init(&rc->rc, st);
    rc->pids = pids;
    rc->max_parts = max_parts;
    rc->sh = mds_store_part_shift(st) - 3u;
}

static inline int mds_seg_rcache_read(mds_seg_rcache_t* rc, uint64_t flat_idx, double* out)
{
    uint64_t pi = flat_idx >> rc->sh;
    if (__builtin_expect(pi >= rc->max_parts, 0))
        return MDS_ERR_CORRUPT;
    int err = mds_part_rc_pin(&rc->rc, rc->pids[pi]);
    if (__builtin_expect(err != MDS_OK, 0))
        return err;
    *out = ((const double*)rc->rc.base)[flat_idx & ((1ull << rc->sh) - 1ull)];
    return MDS_OK;
}

static inline void mds_seg_rcache_done(mds_seg_rcache_t* rc)
{
    mds_part_rc_done(&rc->rc);
}

static int mds_seg_read_node(mds_store_t* st, uint64_t flat_idx, double* out)
{
    const mds_segtree_smeta_t* sm = (const mds_segtree_smeta_t*)mds_store_smeta_const(st);
    uint32_t sh = mds_store_part_shift(st) - 3u;
    uint64_t pi = flat_idx >> sh;
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return MDS_ERR_CORRUPT;
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t pid = pids[pi];
    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    *out = ((const double*)pbase)[flat_idx & ((1ull << sh) - 1ull)];
    mds_part_release_ro(st, pid);
    return MDS_OK;
}

static int mds_seg_write_node(mds_store_t* st, uint64_t flat_idx, double val)
{
    const mds_segtree_smeta_t* sm = (const mds_segtree_smeta_t*)mds_store_smeta_const(st);
    uint32_t sh = mds_store_part_shift(st) - 3u;
    uint64_t pi = flat_idx >> sh;
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return MDS_ERR_CORRUPT;
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t pid = pids[pi];
    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    double* dst = &((double*)pbase)[flat_idx & ((1ull << sh) - 1ull)];
    uint64_t a, b;
    memcpy(&a, dst, 8);
    memcpy(&b, &val, 8);
    int ch = (a != b);
    if (ch)
        *dst = val;
    mds_part_release_rw(st, pid, ch);
    return MDS_OK;
}

int mds_segtree_init(mds_store_t* st, uint32_t n, mds_seg_op_t op, const double* init_vals)
{
    if (!st || n == 0u || n > (1u << 26) || (uint32_t)op > 2u)
        return MDS_ERR_INVALID;
    mds_segtree_smeta_t* sm = (mds_segtree_smeta_t*)mds_store_smeta(st);
    if (sm->magic == MDS_SEGTREE_MAGIC)
        return MDS_OK;

    uint64_t level_off[MDS_SEG_MAX_LEVELS];
    uint32_t level_len[MDS_SEG_MAX_LEVELS];
    uint32_t nlev = 0u;
    uint64_t total = 0u;
    uint32_t cur = n;
    while (nlev < MDS_SEG_MAX_LEVELS) {
        level_off[nlev] = total;
        level_len[nlev] = cur;
        total += cur;
        nlev++;
        if (cur <= 1u)
            break;
        cur = (cur + 7u) >> 3;
    }

    uint32_t epp = mds_store_part_size(st) / 8u;
    uint32_t nparts = (uint32_t)((total + epp - 1u) / epp);
    int rc = mds_store_routing_resize(st, (size_t)nparts * sizeof(uint32_t));
    if (rc != MDS_OK)
        return rc;
    for (uint32_t p = 0; p < nparts; p++) {
        uint32_t pid = MDS_INVALID_ID;
        rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pid);
        if (rc != MDS_OK)
            return rc;
        ((uint32_t*)mds_store_routing_ptr(st, NULL))[p] = pid;
    }

    sm = (mds_segtree_smeta_t*)mds_store_smeta(st);
    sm->magic = MDS_SEGTREE_MAGIC;
    sm->n = n;
    sm->op = (uint32_t)op;
    sm->num_levels = nlev;
    sm->elems_per_part = epp;
    sm->num_parts = nparts;
    sm->total_nodes = total;
    for (uint32_t l = 0; l < MDS_SEG_MAX_LEVELS; l++) {
        sm->level_off[l] = (l < nlev) ? level_off[l] : 0u;
        sm->level_len[l] = (l < nlev) ? level_len[l] : 0u;
    }

    double id = mds_seg_identity((uint32_t)op);
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    // Initialize leaves
    for (uint32_t p = 0; p < nparts; p++) {
        void* pbase = NULL;
        rc = mds_part_acquire_rw(st, pids[p], &pbase);
        if (rc != MDS_OK)
            return rc;
        double* arr = (double*)pbase;
        uint64_t base_i = (uint64_t)p * epp;
        uint32_t cnt = (base_i + epp <= total) ? epp : (uint32_t)(total - base_i);
        for (uint32_t i = 0; i < cnt; i++) {
            uint64_t gi = base_i + i;
            if (gi < n)
                arr[i] = init_vals ? init_vals[gi] : id;
            else
                arr[i] = id;
        }
        mds_part_release_rw(st, pids[p], 1);
    }

    // Build internal 8-ary levels bottom-up if init_vals supplied
    if (init_vals) {
        mds_seg_rcache_t rcache;
        mds_seg_rcache_init(&rcache, st, pids, nparts);
        uint32_t sh = rcache.sh;
        for (uint32_t l = 1u; l < nlev; l++) {
            uint32_t plen = level_len[l - 1u];
            uint32_t clen = level_len[l];
            for (uint32_t j = 0; j < clen; j++) {
                uint32_t c0 = j << 3;
                uint32_t c1 = c0 + 8u;
                if (c1 > plen)
                    c1 = plen;
                double acc = id;
                for (uint32_t c = c0; c < c1; c++) {
                    double v = 0.0;
                    rc = mds_seg_rcache_read(&rcache, level_off[l - 1u] + c, &v);
                    if (rc != MDS_OK) {
                        mds_seg_rcache_done(&rcache);
                        return rc;
                    }
                    acc = mds_seg_combine((uint32_t)op, acc, v);
                }
                // Release reader before writing if parent lands in the same partition
                uint32_t wpid = pids[(uint32_t)((level_off[l] + j) >> sh)];
                if (wpid == rcache.rc.pid)
                    mds_seg_rcache_done(&rcache);
                rc = mds_seg_write_node(st, level_off[l] + j, acc);
                if (rc != MDS_OK) {
                    mds_seg_rcache_done(&rcache);
                    return rc;
                }
            }
        }
        mds_seg_rcache_done(&rcache);
    }
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_segtree_update(mds_store_t* st, uint32_t idx, double val)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    const mds_segtree_smeta_t* sm = (const mds_segtree_smeta_t*)mds_store_smeta_const(st);
    if (sm->num_levels > MDS_SEG_MAX_LEVELS)
        return MDS_ERR_CORRUPT;
    if (idx >= sm->n)
        return MDS_ERR_INVALID;

    int rc = mds_seg_write_node(st, idx, val);
    if (rc != MDS_OK)
        return rc;
    uint32_t op = sm->op;
    double id = mds_seg_identity(op);
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    mds_seg_rcache_t rcache;
    mds_seg_rcache_init(&rcache, st, pids, sm->num_parts);
    uint32_t sh = rcache.sh;
    uint32_t cur = idx;
    for (uint32_t l = 1u; l < sm->num_levels; l++) {
        uint32_t parent = cur >> 3;
        uint32_t c0 = parent << 3;
        uint32_t c1 = c0 + 8u;
        if (c1 > sm->level_len[l - 1u])
            c1 = sm->level_len[l - 1u];
        double acc = id;
        for (uint32_t c = c0; c < c1; c++) {
            double v = 0.0;
            rc = mds_seg_rcache_read(&rcache, sm->level_off[l - 1u] + c, &v);
            if (rc != MDS_OK) {
                mds_seg_rcache_done(&rcache);
                return rc;
            }
            acc = mds_seg_combine(op, acc, v);
        }
        uint64_t wpi = (sm->level_off[l] + parent) >> sh;
        if (wpi >= sm->num_parts) {
            mds_seg_rcache_done(&rcache);
            return MDS_ERR_CORRUPT;
        }
        uint32_t wpid = pids[wpi];
        if (wpid == rcache.rc.pid)
            mds_seg_rcache_done(&rcache);
        rc = mds_seg_write_node(st, sm->level_off[l] + parent, acc);
        if (rc != MDS_OK) {
            mds_seg_rcache_done(&rcache);
            return rc;
        }
        cur = parent;
    }
    mds_seg_rcache_done(&rcache);
    return MDS_OK;
}

int mds_segtree_get(mds_store_t* st, uint32_t idx, double* out)
{
    if (!st || !out)
        return MDS_ERR_INVALID;
    const mds_segtree_smeta_t* sm = (const mds_segtree_smeta_t*)mds_store_smeta_const(st);
    if (idx >= sm->n)
        return MDS_ERR_INVALID;
    return mds_seg_read_node(st, idx, out);
}

int mds_segtree_range_query(mds_store_t* st, uint32_t lo, uint32_t hi, double* out)
{
    if (!st || !out)
        return MDS_ERR_INVALID;
    const mds_segtree_smeta_t* sm = (const mds_segtree_smeta_t*)mds_store_smeta_const(st);
    uint32_t op = sm->op;
    double acc = mds_seg_identity(op);
    if (lo > hi) {
        *out = acc;
        return MDS_OK;
    }
    if (sm->num_levels > MDS_SEG_MAX_LEVELS)
        return MDS_ERR_CORRUPT;
    if (hi >= sm->n)
        return MDS_ERR_INVALID;

    mds_seg_rcache_t rcache;
    mds_seg_rcache_init(&rcache, st, (const uint32_t*)mds_store_routing_ptr_const(st, NULL), sm->num_parts);
    uint32_t l = 0u;
    uint32_t left = lo;
    uint32_t right = hi;
    while (left <= right && l < sm->num_levels) {
        uint64_t loff = sm->level_off[l];
        while (left <= right && (left & 7u) != 0u) {
            double v = 0.0;
            int rc = mds_seg_rcache_read(&rcache, loff + left, &v);
            if (rc != MDS_OK) {
                mds_seg_rcache_done(&rcache);
                return rc;
            }
            acc = mds_seg_combine(op, acc, v);
            left++;
        }
        while (left <= right && (right & 7u) != 7u) {
            double v = 0.0;
            int rc = mds_seg_rcache_read(&rcache, loff + right, &v);
            if (rc != MDS_OK) {
                mds_seg_rcache_done(&rcache);
                return rc;
            }
            acc = mds_seg_combine(op, acc, v);
            if (right == 0u)
                goto done;
            right--;
        }
        if (left > right)
            break;
        left >>= 3;
        right >>= 3;
        l++;
    }
done:
    mds_seg_rcache_done(&rcache);
    *out = acc;
    return MDS_OK;
}

int mds_segtree_clear(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    const mds_segtree_smeta_t* sm = (const mds_segtree_smeta_t*)mds_store_smeta_const(st);
    double id = mds_seg_identity(sm->op);
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t epp = sm->elems_per_part;
    for (uint32_t p = 0; p < sm->num_parts; p++) {
        void* pbase = NULL;
        int rc = mds_part_acquire_rw(st, pids[p], &pbase);
        if (rc != MDS_OK)
            return rc;
        double* arr = (double*)pbase;
        for (uint32_t i = 0; i < epp; i++)
            arr[i] = id;
        mds_part_release_rw(st, pids[p], 1);
    }
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

// --- UnionFind (4B negative-size parent_or_size[], non-mutating readOnly find) ---

static int mds_uf_read_cell(mds_store_t* st, uint32_t x, int32_t* out)
{
    const mds_uf_smeta_t* sm = (const mds_uf_smeta_t*)mds_store_smeta_const(st);
    uint32_t sh = mds_store_part_shift(st) - 2u;
    uint32_t pi = x >> sh;
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return MDS_ERR_CORRUPT;
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t pid = pids[pi];
    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    *out = ((const int32_t*)pbase)[x & ((1u << sh) - 1u)];
    mds_part_release_ro(st, pid);
    return MDS_OK;
}

static int mds_uf_write_cell(mds_store_t* st, uint32_t x, int32_t val)
{
    const mds_uf_smeta_t* sm = (const mds_uf_smeta_t*)mds_store_smeta_const(st);
    uint32_t sh = mds_store_part_shift(st) - 2u;
    uint32_t pi = x >> sh;
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return MDS_ERR_CORRUPT;
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t pid = pids[pi];
    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    int32_t* cell = &((int32_t*)pbase)[x & ((1u << sh) - 1u)];
    int ch = (*cell != val);
    if (ch)
        *cell = val;
    mds_part_release_rw(st, pid, ch);
    return MDS_OK;
}

int mds_uf_init(mds_store_t* st, uint32_t n)
{
    if (!st || n > (1u << 26))
        return MDS_ERR_INVALID;
    mds_uf_smeta_t* sm = (mds_uf_smeta_t*)mds_store_smeta(st);
    if (sm->magic == MDS_UF_MAGIC)
        return MDS_OK;

    uint32_t epp = mds_store_part_size(st) / 4u;
    uint32_t nparts = n ? ((n + epp - 1u) / epp) : 0u;
    int rc = mds_store_routing_resize(st, (size_t)nparts * sizeof(uint32_t));
    if (rc != MDS_OK)
        return rc;
    for (uint32_t p = 0; p < nparts; p++) {
        uint32_t pid = MDS_INVALID_ID;
        rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pid);
        if (rc != MDS_OK)
            return rc;
        ((uint32_t*)mds_store_routing_ptr(st, NULL))[p] = pid;
        void* pbase = NULL;
        rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK)
            return rc;
        int32_t* arr = (int32_t*)pbase;
        for (uint32_t i = 0; i < epp; i++)
            arr[i] = -1;
        mds_part_release_rw(st, pid, 1);
    }

    sm = (mds_uf_smeta_t*)mds_store_smeta(st);
    sm->magic = MDS_UF_MAGIC;
    sm->n = n;
    sm->count = n;
    sm->elems_per_part = epp;
    sm->num_parts = nparts;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_uf_find(mds_store_t* st, uint32_t x, uint32_t* out_root)
{
    if (!st || !out_root)
        return MDS_ERR_INVALID;
    const mds_uf_smeta_t* sm = (const mds_uf_smeta_t*)mds_store_smeta_const(st);
    if (x >= sm->n)
        return MDS_ERR_INVALID;

    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t sh = mds_store_part_shift(st) - 2u;
    uint32_t mask = (1u << sh) - 1u;
    int ro = mds_store_is_readonly(st);
    uint32_t cur = x;

    if (ro) {
        mds_part_rc_t prc;
        mds_part_rc_init(&prc, st);
        uint32_t steps = 0u;
        for (;;) {
            uint32_t pi = cur >> sh;
            if (__builtin_expect(pi >= sm->num_parts, 0)) {
                mds_part_rc_done(&prc);
                return MDS_ERR_CORRUPT;
            }
            int rc = mds_part_rc_pin(&prc, pids[pi]);
            if (rc != MDS_OK) {
                mds_part_rc_done(&prc);
                return rc;
            }
            int32_t p = ((const int32_t*)prc.base)[cur & mask];
            if (p < 0) {
                mds_part_rc_done(&prc);
                *out_root = cur;
                return MDS_OK;
            }
            if ((uint32_t)p >= sm->n || ++steps > sm->n) {
                mds_part_rc_done(&prc);
                return MDS_ERR_CORRUPT;
            }
            cur = (uint32_t)p;
        }
    }

    uint32_t cur_pid = MDS_INVALID_ID;
    int32_t* cur_base = NULL;
    int cur_mod = 0;
    uint32_t steps = 0u;
    for (;;) {
        uint32_t pi = cur >> sh;
        if (__builtin_expect(pi >= sm->num_parts, 0)) {
            if (cur_pid != MDS_INVALID_ID)
                mds_part_release_rw(st, cur_pid, cur_mod);
            return MDS_ERR_CORRUPT;
        }
        uint32_t pid = pids[pi];
        if (pid != cur_pid || !cur_base) {
            if (cur_pid != MDS_INVALID_ID)
                mds_part_release_rw(st, cur_pid, cur_mod);
            void* pbase = NULL;
            int rc = mds_part_acquire_rw(st, pid, &pbase);
            if (rc != MDS_OK)
                return rc;
            cur_pid = pid;
            cur_base = (int32_t*)pbase;
            cur_mod = 0;
        }
        uint32_t cur_off = cur & mask;
        int32_t p = cur_base[cur_off];
        if (p < 0) {
            mds_part_release_rw(st, cur_pid, cur_mod);
            *out_root = cur;
            return MDS_OK;
        }
        uint32_t pu = (uint32_t)p;
        if (pu >= sm->n || ++steps > sm->n) {
            mds_part_release_rw(st, cur_pid, cur_mod);
            return MDS_ERR_CORRUPT;
        }
        uint32_t pu_pid = pids[pu >> sh];
        if (pu_pid == cur_pid) {
            int32_t gp = cur_base[pu & mask];
            if (gp >= 0) {
                if ((uint32_t)gp >= sm->n) {
                    mds_part_release_rw(st, cur_pid, cur_mod);
                    return MDS_ERR_CORRUPT;
                }
                cur_base[cur_off] = gp;
                cur_mod = 1;
                cur = (uint32_t)gp;
                continue;
            }
            cur = pu;
        } else {
            mds_part_release_rw(st, cur_pid, cur_mod);
            cur_pid = MDS_INVALID_ID;
            cur_base = NULL;
            cur_mod = 0;
            int32_t gp = 0;
            int rc = mds_uf_read_cell(st, pu, &gp);
            if (rc != MDS_OK)
                return rc;
            if (gp >= 0) {
                if ((uint32_t)gp >= sm->n)
                    return MDS_ERR_CORRUPT;
                rc = mds_uf_write_cell(st, cur, gp);
                if (rc != MDS_OK)
                    return rc;
                cur = (uint32_t)gp;
                continue;
            }
            cur = pu;
        }
    }
}

int mds_uf_union(mds_store_t* st, uint32_t x, uint32_t y, int* out_merged)
{
    if (!st || !out_merged)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_merged = 0;
    uint32_t rx = 0, ry = 0;
    int rc = mds_uf_find(st, x, &rx);
    if (rc != MDS_OK)
        return rc;
    rc = mds_uf_find(st, y, &ry);
    if (rc != MDS_OK)
        return rc;
    if (rx == ry)
        return MDS_OK;

    int32_t sx = 0, sy = 0;
    rc = mds_uf_read_cell(st, rx, &sx);
    if (rc != MDS_OK)
        return rc;
    rc = mds_uf_read_cell(st, ry, &sy);
    if (rc != MDS_OK)
        return rc;

    // Union by size (negative counts: more negative = larger tree)
    if (sx > sy) {
        uint32_t tr = rx;
        rx = ry;
        ry = tr;
        int32_t ts = sx;
        sx = sy;
        sy = ts;
    }
    int64_t comb = (int64_t)sx + (int64_t)sy;
    if (comb < INT32_MIN || comb >= 0)
        return MDS_ERR_CORRUPT;
    rc = mds_uf_write_cell(st, rx, (int32_t)comb);
    if (rc != MDS_OK)
        return rc;
    rc = mds_uf_write_cell(st, ry, (int32_t)rx);
    if (rc != MDS_OK)
        return rc;
    mds_uf_smeta_t* sm = (mds_uf_smeta_t*)mds_store_smeta(st);
    if (sm->count > 0u)
        sm->count--;
    mds_store_mark_meta_dirty(st);
    *out_merged = 1;
    return MDS_OK;
}

int mds_uf_connected(mds_store_t* st, uint32_t x, uint32_t y, int* out)
{
    if (!st || !out)
        return MDS_ERR_INVALID;
    uint32_t rx = 0, ry = 0;
    int rc = mds_uf_find(st, x, &rx);
    if (rc != MDS_OK)
        return rc;
    rc = mds_uf_find(st, y, &ry);
    if (rc != MDS_OK)
        return rc;
    *out = (rx == ry) ? 1 : 0;
    return MDS_OK;
}

int mds_uf_set_size(mds_store_t* st, uint32_t x, uint32_t* out_sz)
{
    if (!st || !out_sz)
        return MDS_ERR_INVALID;
    uint32_t rx = 0;
    int rc = mds_uf_find(st, x, &rx);
    if (rc != MDS_OK)
        return rc;
    int32_t neg_sz = 0;
    rc = mds_uf_read_cell(st, rx, &neg_sz);
    if (rc != MDS_OK)
        return rc;
    *out_sz = (neg_sz < 0) ? (uint32_t)(-neg_sz) : 1u;
    return MDS_OK;
}

int mds_uf_clear(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    mds_uf_smeta_t* sm = (mds_uf_smeta_t*)mds_store_smeta(st);
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t epp = sm->elems_per_part;
    for (uint32_t p = 0; p < sm->num_parts; p++) {
        void* pbase = NULL;
        int rc = mds_part_acquire_rw(st, pids[p], &pbase);
        if (rc != MDS_OK)
            return rc;
        int32_t* arr = (int32_t*)pbase;
        for (uint32_t i = 0; i < epp; i++)
            arr[i] = -1;
        mds_part_release_rw(st, pids[p], 1);
    }
    sm->count = sm->n;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}
