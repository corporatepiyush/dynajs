#include "mds-flat.h"

#include <math.h>
#include <stdlib.h>

static inline uint64_t mds_flat_fastdiv_inv(uint32_t d)
{
    return (UINT64_MAX / (uint64_t)d) + 1ull;
}

static inline uint32_t mds_flat_div_u32(uint32_t x, uint32_t d, uint64_t inv, uint32_t* out_rem)
{
    uint32_t q = (uint32_t)(((__uint128_t)x * (__uint128_t)inv) >> 64);
    *out_rem = x - q * d;
    return q;
}

static inline uint32_t mds_flat_div_u64(uint64_t x, uint32_t d, uint64_t inv, uint32_t* out_rem)
{
    uint32_t q = (uint32_t)(((__uint128_t)x * (__uint128_t)inv) >> 64);
    *out_rem = (uint32_t)(x - (uint64_t)q * (uint64_t)d);
    return q;
}

static inline int mds_flat_dpart_valid(const flt_store_t* st, uint32_t pid, flt_kind_t kind, const void* pbase)
{
    const flt_dpart_hdr_t* dh = (const flt_dpart_hdr_t*)pbase;
    uint32_t psize = flt_store_part_size(st);
    return dh->magic == FLT_DPART_MAGIC && dh->part_id == pid && dh->ds_kind == (uint32_t)kind
        && dh->used_bytes >= MDS_FLAT_DPART_HDR_OFF && dh->used_bytes <= psize;
}

// =========================================================================
// Fenwick (2-level blocked: block_bit[] in idx.mds + 64B-hdr data parts)
// =========================================================================

static uint32_t* mds_fw_pids(flt_store_t* st)
{
    return (uint32_t*)flt_store_routing_ptr(st, NULL);
}

static const uint32_t* mds_fw_pids_const(const flt_store_t* st)
{
    return (const uint32_t*)flt_store_routing_ptr_const(st, NULL);
}

static inline size_t mds_fw_bbit_off(uint32_t num_parts)
{
    return (((size_t)num_parts * sizeof(uint32_t)) + 7u) & ~7u;
}

static double* mds_fw_block_bit(flt_store_t* st, uint32_t num_parts)
{
    return (double*)(void*)((uint8_t*)flt_store_routing_ptr(st, NULL) + mds_fw_bbit_off(num_parts));
}

static const double* mds_fw_block_bit_const(const flt_store_t* st, uint32_t num_parts)
{
    return (const double*)(const void*)((const uint8_t*)flt_store_routing_ptr_const(st, NULL)
        + mds_fw_bbit_off(num_parts));
}

int mds_fenwick_init(flt_store_t* st, uint32_t n, const double* init_vals)
{
    if (!st || n > (1u << 26))
        return FLT_ERR_INVALID;
    mds_fenwick_smeta_t* sm = (mds_fenwick_smeta_t*)flt_store_smeta(st);
    if (sm->magic == MDS_FENWICK_MAGIC)
        return FLT_OK;
    if (flt_store_is_readonly(st))
        return FLT_ERR_RDONLY;

    uint32_t psize = flt_store_part_size(st);
    if (psize <= MDS_FLAT_DPART_HDR_OFF + 16u)
        return FLT_ERR_INVALID;
    uint32_t epp = (psize - MDS_FLAT_DPART_HDR_OFF) >> 3;
    uint32_t nparts = n ? ((n + epp - 1u) / epp) : 0u;
    size_t rout_bytes = mds_fw_bbit_off(nparts) + (size_t)nparts * sizeof(double);

    int rc = flt_store_routing_resize(st, rout_bytes);
    if (rc != FLT_OK)
        return rc;
    if (rout_bytes > 0u)
        memset(flt_store_routing_ptr(st, NULL), 0, rout_bytes);

    for (uint32_t p = 0u; p < nparts; p++) {
        uint32_t pid = FLT_INVALID_ID;
        rc = flt_part_alloc(st, FLT_PART_ACTIVE, &pid);
        if (rc != FLT_OK)
            return rc;
        mds_fw_pids(st)[p] = pid;
        void* pbase = NULL;
        rc = flt_part_acquire_rw(st, pid, &pbase);
        if (rc != FLT_OK)
            return rc;
        flt_dpart_hdr_init((flt_dpart_hdr_t*)pbase, pid, FLT_KIND_FENWICK, MDS_FLAT_DPART_HDR_OFF);
        flt_part_set_used(st, pid, MDS_FLAT_DPART_HDR_OFF);
        flt_part_release_rw(st, pid, 1);
    }

    double total = 0.0;
    if (init_vals && n > 0u) {
        double* bbit = mds_fw_block_bit(st, nparts);
        for (uint32_t p = 0u; p < nparts; p++) {
            uint32_t pid = mds_fw_pids_const(st)[p];
            uint32_t start = p * epp;
            uint32_t len = (start + epp <= n) ? epp : (n - start);
            void* pbase = NULL;
            rc = flt_part_acquire_rw(st, pid, &pbase);
            if (rc != FLT_OK)
                return rc;
            flt_dpart_hdr_t* dh = (flt_dpart_hdr_t*)pbase;
            double* bit = (double*)(void*)((uint8_t*)pbase + MDS_FLAT_DPART_HDR_OFF);
            double bsum = 0.0;
            for (uint32_t i = 0u; i < len; i++) {
                bit[i] = init_vals[start + i];
                bsum += init_vals[start + i];
            }
            for (uint32_t i = 1u; i <= len; i++) {
                uint32_t j = i + (i & (~i + 1u));
                if (j <= len)
                    bit[j - 1u] += bit[i - 1u];
            }
            uint32_t used = MDS_FLAT_DPART_HDR_OFF + len * 8u;
            dh->used_bytes = used;
            flt_part_set_used(st, pid, used);
            flt_part_release_rw(st, pid, 1);
            total += bsum;
            for (uint32_t k = p + 1u; k <= nparts; k += (k & (~k + 1u)))
                bbit[k - 1u] += bsum;
        }
        flt_store_mark_routing_dirty(st, 0u, rout_bytes);
    }

    sm = (mds_fenwick_smeta_t*)flt_store_smeta(st);
    sm->magic = MDS_FENWICK_MAGIC;
    sm->n = n;
    sm->elems_per_part = epp;
    sm->num_parts = nparts;
    sm->total_sum = total;
    sm->epp_inv = mds_flat_fastdiv_inv(epp);
    flt_store_mark_meta_dirty(st);
    return FLT_OK;
}

int mds_fenwick_validate_open(flt_store_t* st)
{
    if (!st)
        return FLT_ERR_CORRUPT;
    const mds_fenwick_smeta_t* sm = (const mds_fenwick_smeta_t*)flt_store_smeta_const(st);
    uint32_t psize = flt_store_part_size(st);
    uint32_t exp_epp = (psize > MDS_FLAT_DPART_HDR_OFF) ? ((psize - MDS_FLAT_DPART_HDR_OFF) >> 3) : 0u;
    if (sm->magic != MDS_FENWICK_MAGIC || sm->n > (1u << 26) || exp_epp == 0u || sm->elems_per_part != exp_epp
        || sm->epp_inv != mds_flat_fastdiv_inv(exp_epp))
        return FLT_ERR_CORRUPT;
    uint32_t exp_np = sm->n ? ((sm->n + exp_epp - 1u) / exp_epp) : 0u;
    if (sm->num_parts != exp_np)
        return FLT_ERR_CORRUPT;
    size_t rb = 0u;
    const uint32_t* pids = (const uint32_t*)flt_store_routing_ptr_const(st, &rb);
    size_t need_rb = mds_fw_bbit_off(exp_np) + (size_t)exp_np * sizeof(double);
    if (need_rb > 0u && (!pids || rb < need_rb))
        return FLT_ERR_CORRUPT;
    uint32_t pcnt = flt_store_part_count(st);
    uint8_t* seen = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
    if (pcnt && !seen)
        return FLT_ERR_OOM;
    for (uint32_t p = 0u; p < exp_np; p++) {
        uint32_t pid = pids[p];
        if (pid >= pcnt || seen[pid]) {
            free(seen);
            return FLT_ERR_CORRUPT;
        }
        seen[pid] = 1u;
        const flt_part_entry_t* pe = flt_store_part_entry_const(st, pid);
        if (!pe || (pe->flags & FLT_PART_FREE) != 0u) {
            free(seen);
            return FLT_ERR_CORRUPT;
        }
        const void* pbase = NULL;
        int rc = flt_part_acquire_ro(st, pid, &pbase);
        if (rc != FLT_OK) {
            free(seen);
            return rc;
        }
        int ok = mds_flat_dpart_valid(st, pid, FLT_KIND_FENWICK, pbase);
        flt_part_release_ro(st, pid);
        if (!ok) {
            free(seen);
            return FLT_ERR_CORRUPT;
        }
    }
    free(seen);
    return FLT_OK;
}

int mds_fenwick_update(flt_store_t* st, uint32_t idx, double delta)
{
    if (!st)
        return FLT_ERR_INVALID;
    if (flt_store_is_readonly(st))
        return FLT_ERR_RDONLY;
    mds_fenwick_smeta_t* sm = (mds_fenwick_smeta_t*)flt_store_smeta(st);
    if (idx >= sm->n)
        return FLT_ERR_INVALID;
    if (delta == 0.0)
        return FLT_OK;

    uint32_t epp = sm->elems_per_part;
    uint32_t local = 0u;
    uint32_t p = mds_flat_div_u32(idx, epp, sm->epp_inv, &local);
    if (__builtin_expect(p >= sm->num_parts, 0))
        return FLT_ERR_CORRUPT;
    uint32_t start = p * epp;
    uint32_t len = (start + epp <= sm->n) ? epp : (sm->n - start);
    uint32_t pid = mds_fw_pids_const(st)[p];

    void* pbase = NULL;
    int rc = flt_part_acquire_rw(st, pid, &pbase);
    if (rc != FLT_OK)
        return rc;
    flt_dpart_hdr_t* dh = (flt_dpart_hdr_t*)pbase;
    double* bit = (double*)(void*)((uint8_t*)pbase + MDS_FLAT_DPART_HDR_OFF);
    uint32_t last_i = 0u;
    for (uint32_t i = local + 1u; i <= len; i += (i & (~i + 1u))) {
        bit[i - 1u] += delta;
        last_i = i;
    }
    uint32_t need_used = MDS_FLAT_DPART_HDR_OFF + last_i * 8u;
    if (need_used > dh->used_bytes) {
        dh->used_bytes = need_used;
        flt_part_set_used(st, pid, need_used);
    }
    flt_part_release_rw(st, pid, 1);

    double* bbit = mds_fw_block_bit(st, sm->num_parts);
    for (uint32_t k = p + 1u; k <= sm->num_parts; k += (k & (~k + 1u)))
        bbit[k - 1u] += delta;
    flt_store_mark_routing_dirty(st, mds_fw_bbit_off(sm->num_parts), (size_t)sm->num_parts * sizeof(double));
    sm->total_sum += delta;
    flt_store_mark_meta_dirty(st);
    return FLT_OK;
}

int mds_fenwick_prefix_sum(flt_store_t* st, uint32_t idx, double* out)
{
    if (!st || !out)
        return FLT_ERR_INVALID;
    const mds_fenwick_smeta_t* sm = (const mds_fenwick_smeta_t*)flt_store_smeta_const(st);
    if (idx >= sm->n)
        return FLT_ERR_INVALID;

    uint32_t local = 0u;
    uint32_t p = mds_flat_div_u32(idx, sm->elems_per_part, sm->epp_inv, &local);
    if (__builtin_expect(p >= sm->num_parts, 0))
        return FLT_ERR_CORRUPT;

    double s = 0.0;
    const double* bbit = mds_fw_block_bit_const(st, sm->num_parts);
    for (uint32_t k = p; k > 0u; k -= (k & (~k + 1u)))
        s += bbit[k - 1u];

    uint32_t pid = mds_fw_pids_const(st)[p];
    const void* pbase = NULL;
    int rc = flt_part_acquire_ro(st, pid, &pbase);
    if (rc != FLT_OK)
        return rc;
    const flt_dpart_hdr_t* dh = (const flt_dpart_hdr_t*)pbase;
    uint32_t used_e = (dh->used_bytes > MDS_FLAT_DPART_HDR_OFF)
        ? ((dh->used_bytes - MDS_FLAT_DPART_HDR_OFF) >> 3) : 0u;
    const double* bit = (const double*)(const void*)((const uint8_t*)pbase + MDS_FLAT_DPART_HDR_OFF);
    for (uint32_t i = local + 1u; i > 0u; i -= (i & (~i + 1u))) {
        if (i <= used_e)
            s += bit[i - 1u];
    }
    flt_part_release_ro(st, pid);
    *out = s;
    return FLT_OK;
}

int mds_fenwick_range_query(flt_store_t* st, uint32_t lo, uint32_t hi, double* out)
{
    if (!st || !out)
        return FLT_ERR_INVALID;
    const mds_fenwick_smeta_t* sm = (const mds_fenwick_smeta_t*)flt_store_smeta_const(st);
    if (lo > hi) {
        *out = 0.0;
        return FLT_OK;
    }
    if (hi >= sm->n)
        return FLT_ERR_INVALID;
    double sh = 0.0, sl = 0.0;
    int rc = mds_fenwick_prefix_sum(st, hi, &sh);
    if (rc != FLT_OK)
        return rc;
    if (lo > 0u) {
        rc = mds_fenwick_prefix_sum(st, lo - 1u, &sl);
        if (rc != FLT_OK)
            return rc;
    }
    *out = sh - sl;
    return FLT_OK;
}

int mds_fenwick_get(flt_store_t* st, uint32_t idx, double* out)
{
    return mds_fenwick_range_query(st, idx, idx, out);
}

int mds_fenwick_lower_bound(flt_store_t* st, double target, int upper, uint32_t* out)
{
    if (!st || !out || isnan(target))
        return FLT_ERR_INVALID;
    const mds_fenwick_smeta_t* sm = (const mds_fenwick_smeta_t*)flt_store_smeta_const(st);
    if (sm->n == 0u) {
        *out = 0u;
        return FLT_OK;
    }
    if (!upper && target <= 0.0) {
        *out = 0u;
        return FLT_OK;
    }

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
        return FLT_OK;
    }

    uint32_t epp = sm->elems_per_part;
    uint32_t start = bpos * epp;
    uint32_t len = (start + epp <= sm->n) ? epp : (sm->n - start);
    uint32_t pid = mds_fw_pids_const(st)[bpos];
    const void* pbase = NULL;
    int rc = flt_part_acquire_ro(st, pid, &pbase);
    if (rc != FLT_OK)
        return rc;
    const flt_dpart_hdr_t* dh = (const flt_dpart_hdr_t*)pbase;
    uint32_t used_e = (dh->used_bytes > MDS_FLAT_DPART_HDR_OFF)
        ? ((dh->used_bytes - MDS_FLAT_DPART_HDR_OFF) >> 3) : 0u;
    const double* bit = (const double*)(const void*)((const uint8_t*)pbase + MDS_FLAT_DPART_HDR_OFF);
    uint32_t lpos = 0u;
    uint32_t lstep = 1u;
    while (lstep <= (len >> 1))
        lstep <<= 1;
    for (; lstep > 0u; lstep >>= 1) {
        uint32_t nxt = lpos + lstep;
        if (nxt <= len) {
            double bv = (nxt <= used_e) ? bit[nxt - 1u] : 0.0;
            double cand = acc + bv;
            if (upper ? (cand <= target) : (cand < target)) {
                acc = cand;
                lpos = nxt;
            }
        }
    }
    flt_part_release_ro(st, pid);
    *out = start + lpos;
    return FLT_OK;
}

int mds_fenwick_clear(flt_store_t* st)
{
    if (!st)
        return FLT_ERR_INVALID;
    if (flt_store_is_readonly(st))
        return FLT_ERR_RDONLY;
    mds_fenwick_smeta_t* sm = (mds_fenwick_smeta_t*)flt_store_smeta(st);
    const uint32_t* pids = mds_fw_pids_const(st);
    for (uint32_t p = 0u; p < sm->num_parts; p++) {
        void* pbase = NULL;
        int rc = flt_part_acquire_rw(st, pids[p], &pbase);
        if (rc != FLT_OK)
            return rc;
        flt_dpart_hdr_t* dh = (flt_dpart_hdr_t*)pbase;
        if (dh->used_bytes > MDS_FLAT_DPART_HDR_OFF) {
            memset((uint8_t*)pbase + MDS_FLAT_DPART_HDR_OFF, 0, dh->used_bytes - MDS_FLAT_DPART_HDR_OFF);
            dh->used_bytes = MDS_FLAT_DPART_HDR_OFF;
            flt_part_release_rw(st, pids[p], 1);
        } else {
            flt_part_release_rw(st, pids[p], 0);
        }
    }
    if (sm->num_parts > 0u) {
        memset(mds_fw_block_bit(st, sm->num_parts), 0, (size_t)sm->num_parts * sizeof(double));
        flt_store_mark_routing_dirty(st, mds_fw_bbit_off(sm->num_parts), (size_t)sm->num_parts * sizeof(double));
    }
    sm->total_sum = 0.0;
    flt_store_mark_meta_dirty(st);
    return FLT_OK;
}

// =========================================================================
// SegTree (8-ary tree: meta-resident upper tree + XOR-identity 0-fault parts)
// =========================================================================

#define MDS_SEG_META_MAX_NODES 65536u

static inline uint64_t mds_seg_id_xor(uint32_t op)
{
    if (op == (uint32_t)MDS_SEG_MIN)
        return 0x7FF0000000000000ull;
    if (op == (uint32_t)MDS_SEG_MAX)
        return 0xFFF0000000000000ull;
    return 0ull;
}

static inline double mds_seg_identity(uint32_t op)
{
    if (op == (uint32_t)MDS_SEG_MIN)
        return (double)INFINITY;
    if (op == (uint32_t)MDS_SEG_MAX)
        return -(double)INFINITY;
    return 0.0;
}

static inline uint64_t mds_seg_enc(double v, uint64_t id_xor)
{
    uint64_t raw = 0u;
    memcpy(&raw, &v, 8u);
    return raw ^ id_xor;
}

static inline double mds_seg_dec(uint64_t enc, uint64_t id_xor)
{
    uint64_t raw = enc ^ id_xor;
    double v = 0.0;
    memcpy(&v, &raw, 8u);
    return v;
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

static inline size_t mds_seg_mtree_off(uint32_t num_parts)
{
    return (((size_t)num_parts * sizeof(uint32_t)) + 7u) & ~7u;
}

static inline uint32_t* mds_seg_pids(flt_store_t* st)
{
    return (uint32_t*)flt_store_routing_ptr(st, NULL);
}

static inline const uint32_t* mds_seg_pids_const(const flt_store_t* st)
{
    return (const uint32_t*)flt_store_routing_ptr_const(st, NULL);
}

static inline uint64_t* mds_seg_mtree(flt_store_t* st, uint32_t num_parts)
{
    return (uint64_t*)(void*)((uint8_t*)flt_store_routing_ptr(st, NULL) + mds_seg_mtree_off(num_parts));
}

static inline const uint64_t* mds_seg_mtree_const(const flt_store_t* st, uint32_t num_parts)
{
    return (const uint64_t*)(const void*)((const uint8_t*)flt_store_routing_ptr_const(st, NULL)
        + mds_seg_mtree_off(num_parts));
}

static inline uint32_t mds_seg_expected_epp(const flt_store_t* st)
{
    uint32_t psize = flt_store_part_size(st);
    if (psize <= MDS_FLAT_DPART_HDR_OFF + 64u)
        return 0u;
    // Align epp to multiple of 8 so every 8-child sibling group stays inside ONE data partition
    return ((psize - MDS_FLAT_DPART_HDR_OFF) >> 3) & ~7u;
}

static int mds_seg_read_data_node(flt_store_t* st, const mds_segtree_smeta_t* sm, uint64_t flat_idx, double* out)
{
    uint32_t local = 0u;
    uint32_t pi = mds_flat_div_u64(flat_idx, sm->elems_per_part, sm->epp_inv, &local);
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return FLT_ERR_CORRUPT;
    uint32_t pid = mds_seg_pids_const(st)[pi];
    const void* pbase = NULL;
    int rc = flt_part_acquire_ro(st, pid, &pbase);
    if (rc != FLT_OK)
        return rc;
    const flt_dpart_hdr_t* dh = (const flt_dpart_hdr_t*)pbase;
    uint32_t need = MDS_FLAT_DPART_HDR_OFF + (local + 1u) * 8u;
    uint64_t id_xor = mds_seg_id_xor(sm->op);
    if (need > dh->used_bytes) {
        *out = mds_seg_identity(sm->op);
    } else {
        const uint64_t* arr = (const uint64_t*)(const void*)((const uint8_t*)pbase + MDS_FLAT_DPART_HDR_OFF);
        *out = mds_seg_dec(arr[local], id_xor);
    }
    flt_part_release_ro(st, pid);
    return FLT_OK;
}

// Compute level layout (shared by init and validate_open)
static void mds_seg_compute_layout(uint32_t n, uint32_t* out_nlev, uint32_t* out_mlev,
    uint64_t level_off[MDS_SEG_MAX_LEVELS], uint32_t level_len[MDS_SEG_MAX_LEVELS],
    uint64_t* out_data_nodes, uint32_t* out_meta_nodes)
{
    uint32_t nlev = 0u;
    uint32_t cur = n;
    while (nlev < MDS_SEG_MAX_LEVELS) {
        level_len[nlev] = cur;
        nlev++;
        if (cur <= 1u)
            break;
        cur = (cur + 7u) >> 3;
    }
    uint32_t mlev = nlev;
    uint64_t tail_sum = 0u;
    for (uint32_t l = nlev; l-- > 1u;) {
        if (tail_sum + level_len[l] <= MDS_SEG_META_MAX_NODES) {
            tail_sum += level_len[l];
            mlev = l;
        } else {
            break;
        }
    }
    uint64_t dpos = 0u;
    for (uint32_t l = 0u; l < mlev; l++) {
        level_off[l] = dpos;
        dpos += ((uint64_t)level_len[l] + 7ull) & ~7ull;
    }
    uint64_t mpos = 0u;
    for (uint32_t l = mlev; l < nlev; l++) {
        level_off[l] = mpos;
        mpos += (uint64_t)level_len[l];
    }
    for (uint32_t l = nlev; l < MDS_SEG_MAX_LEVELS; l++) {
        level_off[l] = 0u;
        level_len[l] = 0u;
    }
    *out_nlev = nlev;
    *out_mlev = mlev;
    *out_data_nodes = dpos;
    *out_meta_nodes = (uint32_t)mpos;
}

int mds_segtree_init(flt_store_t* st, uint32_t n, mds_seg_op_t op, const double* init_vals)
{
    if (!st || n == 0u || n > (1u << 26) || (uint32_t)op > 2u)
        return FLT_ERR_INVALID;
    mds_segtree_smeta_t* sm = (mds_segtree_smeta_t*)flt_store_smeta(st);
    if (sm->magic == MDS_SEGTREE_MAGIC)
        return FLT_OK;
    if (flt_store_is_readonly(st))
        return FLT_ERR_RDONLY;

    uint32_t epp = mds_seg_expected_epp(st);
    if (epp == 0u)
        return FLT_ERR_INVALID;

    uint32_t nlev = 0u, mlev = 0u, mnodes = 0u;
    uint64_t dnodes = 0u;
    uint64_t level_off[MDS_SEG_MAX_LEVELS];
    uint32_t level_len[MDS_SEG_MAX_LEVELS];
    mds_seg_compute_layout(n, &nlev, &mlev, level_off, level_len, &dnodes, &mnodes);

    uint32_t nparts = (uint32_t)((dnodes + epp - 1u) / epp);
    if (nparts == 0u)
        nparts = 1u;
    size_t moff = mds_seg_mtree_off(nparts);
    size_t rout_bytes = moff + (size_t)mnodes * sizeof(uint64_t);

    int rc = flt_store_routing_resize(st, rout_bytes);
    if (rc != FLT_OK)
        return rc;
    memset(flt_store_routing_ptr(st, NULL), 0, rout_bytes);

    for (uint32_t p = 0u; p < nparts; p++) {
        uint32_t pid = FLT_INVALID_ID;
        rc = flt_part_alloc(st, FLT_PART_ACTIVE, &pid);
        if (rc != FLT_OK)
            return rc;
        mds_seg_pids(st)[p] = pid;
        void* pbase = NULL;
        rc = flt_part_acquire_rw(st, pid, &pbase);
        if (rc != FLT_OK)
            return rc;
        flt_dpart_hdr_init((flt_dpart_hdr_t*)pbase, pid, FLT_KIND_SEGTREE, MDS_FLAT_DPART_HDR_OFF);
        flt_part_set_used(st, pid, MDS_FLAT_DPART_HDR_OFF);
        flt_part_release_rw(st, pid, 1);
    }

    uint64_t epp_inv = mds_flat_fastdiv_inv(epp);
    sm = (mds_segtree_smeta_t*)flt_store_smeta(st);
    memset(sm, 0, sizeof(*sm));
    sm->n = n;
    sm->op = (uint32_t)op;
    sm->num_levels = nlev;
    sm->meta_level = mlev;
    sm->elems_per_part = epp;
    sm->num_parts = nparts;
    sm->meta_nodes = mnodes;
    sm->data_nodes = dnodes;
    sm->epp_inv = epp_inv;
    for (uint32_t l = 0u; l < MDS_SEG_MAX_LEVELS; l++) {
        sm->level_off[l] = level_off[l];
        sm->level_len[l] = level_len[l];
    }

    // With XOR-encoded identity, zeroed storage IS already identity for SUM, MIN, and MAX!
    if (init_vals) {
        uint64_t id_xor = mds_seg_id_xor((uint32_t)op);
        double id = mds_seg_identity((uint32_t)op);
        const uint32_t* pids = mds_seg_pids_const(st);

        // Write leaves into level 0 partitions
        uint32_t l0_parts = (n + epp - 1u) / epp;
        for (uint32_t p = 0u; p < l0_parts; p++) {
            uint32_t start = p * epp;
            uint32_t take = (start + epp <= n) ? epp : (n - start);
            void* pbase = NULL;
            rc = flt_part_acquire_rw(st, pids[p], &pbase);
            if (rc != FLT_OK)
                return rc;
            flt_dpart_hdr_t* dh = (flt_dpart_hdr_t*)pbase;
            uint64_t* arr = (uint64_t*)(void*)((uint8_t*)pbase + MDS_FLAT_DPART_HDR_OFF);
            for (uint32_t i = 0u; i < take; i++)
                arr[i] = mds_seg_enc(init_vals[start + i], id_xor);
            uint32_t used = MDS_FLAT_DPART_HDR_OFF + take * 8u;
            if (used > dh->used_bytes) {
                dh->used_bytes = used;
                flt_part_set_used(st, pids[p], used);
            }
            flt_part_release_rw(st, pids[p], 1);
        }

        // Build internal levels bottom-up (data levels < mlev, then RAM meta_tree levels >= mlev)
        uint64_t* mtree = mds_seg_mtree(st, nparts);
        flt_part_rc_t prc;
        flt_part_rc_init(&prc, st);
        for (uint32_t l = 1u; l < nlev; l++) {
            uint32_t plen = level_len[l - 1u];
            uint32_t clen = level_len[l];
            for (uint32_t j = 0u; j < clen; j++) {
                uint32_t c0 = j << 3;
                uint32_t c1 = c0 + 8u;
                if (c1 > plen)
                    c1 = plen;
                double acc = id;
                if (l - 1u >= mlev) {
                    const uint64_t* src = mtree + level_off[l - 1u];
                    for (uint32_t c = c0; c < c1; c++)
                        acc = mds_seg_combine((uint32_t)op, acc, mds_seg_dec(src[c], id_xor));
                } else {
                    uint32_t loff = 0u;
                    uint32_t pi = mds_flat_div_u64(level_off[l - 1u] + c0, epp, epp_inv, &loff);
                    rc = flt_part_rc_pin(&prc, pids[pi]);
                    if (rc != FLT_OK) {
                        flt_part_rc_done(&prc);
                        return rc;
                    }
                    const uint64_t* src = (const uint64_t*)(const void*)((const uint8_t*)prc.base
                        + MDS_FLAT_DPART_HDR_OFF);
                    for (uint32_t c = 0u; c < c1 - c0; c++)
                        acc = mds_seg_combine((uint32_t)op, acc, mds_seg_dec(src[loff + c], id_xor));
                }
                if (l >= mlev) {
                    mtree[level_off[l] + j] = mds_seg_enc(acc, id_xor);
                } else {
                    uint32_t woff = 0u;
                    uint32_t wpi = mds_flat_div_u64(level_off[l] + j, epp, epp_inv, &woff);
                    uint32_t wpid = pids[wpi];
                    if (wpid == prc.pid)
                        flt_part_rc_done(&prc);
                    void* wbase = NULL;
                    rc = flt_part_acquire_rw(st, wpid, &wbase);
                    if (rc != FLT_OK) {
                        flt_part_rc_done(&prc);
                        return rc;
                    }
                    flt_dpart_hdr_t* wdh = (flt_dpart_hdr_t*)wbase;
                    uint64_t* dst = (uint64_t*)(void*)((uint8_t*)wbase + MDS_FLAT_DPART_HDR_OFF);
                    dst[woff] = mds_seg_enc(acc, id_xor);
                    uint32_t wused = MDS_FLAT_DPART_HDR_OFF + (woff + 1u) * 8u;
                    if (wused > wdh->used_bytes) {
                        wdh->used_bytes = wused;
                        flt_part_set_used(st, wpid, wused);
                    }
                    flt_part_release_rw(st, wpid, 1);
                }
            }
        }
        flt_part_rc_done(&prc);
    }

    ((mds_segtree_smeta_t*)flt_store_smeta(st))->magic = MDS_SEGTREE_MAGIC;
    flt_store_mark_routing_dirty(st, 0u, rout_bytes);
    flt_store_mark_meta_dirty(st);
    return FLT_OK;
}

int mds_segtree_validate_open(flt_store_t* st)
{
    if (!st)
        return FLT_ERR_CORRUPT;
    const mds_segtree_smeta_t* sm = (const mds_segtree_smeta_t*)flt_store_smeta_const(st);
    uint32_t exp_epp = mds_seg_expected_epp(st);
    if (sm->magic != MDS_SEGTREE_MAGIC || sm->n == 0u || sm->n > (1u << 26) || sm->op > 2u
        || exp_epp == 0u || sm->elems_per_part != exp_epp || sm->epp_inv != mds_flat_fastdiv_inv(exp_epp))
        return FLT_ERR_CORRUPT;

    uint32_t nlev = 0u, mlev = 0u, mnodes = 0u;
    uint64_t dnodes = 0u;
    uint64_t loff[MDS_SEG_MAX_LEVELS];
    uint32_t llen[MDS_SEG_MAX_LEVELS];
    mds_seg_compute_layout(sm->n, &nlev, &mlev, loff, llen, &dnodes, &mnodes);
    uint32_t exp_np = (uint32_t)((dnodes + exp_epp - 1u) / exp_epp);
    if (exp_np == 0u)
        exp_np = 1u;
    if (sm->num_levels != nlev || sm->meta_level != mlev || sm->num_parts != exp_np
        || sm->meta_nodes != mnodes || sm->data_nodes != dnodes)
        return FLT_ERR_CORRUPT;
    for (uint32_t l = 0u; l < MDS_SEG_MAX_LEVELS; l++) {
        if (sm->level_off[l] != loff[l] || sm->level_len[l] != llen[l])
            return FLT_ERR_CORRUPT;
    }

    size_t rb = 0u;
    const uint32_t* pids = (const uint32_t*)flt_store_routing_ptr_const(st, &rb);
    size_t need_rb = mds_seg_mtree_off(exp_np) + (size_t)mnodes * sizeof(uint64_t);
    if (!pids || rb < need_rb)
        return FLT_ERR_CORRUPT;
    uint32_t pcnt = flt_store_part_count(st);
    uint8_t* seen = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
    if (pcnt && !seen)
        return FLT_ERR_OOM;
    for (uint32_t p = 0u; p < exp_np; p++) {
        uint32_t pid = pids[p];
        if (pid >= pcnt || seen[pid]) {
            free(seen);
            return FLT_ERR_CORRUPT;
        }
        seen[pid] = 1u;
        const flt_part_entry_t* pe = flt_store_part_entry_const(st, pid);
        if (!pe || (pe->flags & FLT_PART_FREE) != 0u) {
            free(seen);
            return FLT_ERR_CORRUPT;
        }
        const void* pbase = NULL;
        int rc = flt_part_acquire_ro(st, pid, &pbase);
        if (rc != FLT_OK) {
            free(seen);
            return rc;
        }
        int ok = mds_flat_dpart_valid(st, pid, FLT_KIND_SEGTREE, pbase);
        flt_part_release_ro(st, pid);
        if (!ok) {
            free(seen);
            return FLT_ERR_CORRUPT;
        }
    }
    free(seen);
    return FLT_OK;
}

int mds_segtree_update(flt_store_t* st, uint32_t idx, double val)
{
    if (!st)
        return FLT_ERR_INVALID;
    if (flt_store_is_readonly(st))
        return FLT_ERR_RDONLY;
    const mds_segtree_smeta_t* sm = (const mds_segtree_smeta_t*)flt_store_smeta_const(st);
    if (sm->num_levels > MDS_SEG_MAX_LEVELS)
        return FLT_ERR_CORRUPT;
    if (idx >= sm->n)
        return FLT_ERR_INVALID;

    uint32_t op = sm->op;
    uint64_t id_xor = mds_seg_id_xor(op);
    double id = mds_seg_identity(op);
    uint32_t epp = sm->elems_per_part;
    uint64_t epp_inv = sm->epp_inv;
    uint32_t mlev = sm->meta_level;
    const uint32_t* pids = mds_seg_pids_const(st);

    uint32_t cur = idx;
    double cur_val = val;
    uint32_t l = 0u;

    // Walk data levels (for N <= 524k, mlev == 1 -> ONLY 1 SINGLE DATA PARTITION ACQUIRE!)
    while (l < mlev) {
        uint64_t flat = sm->level_off[l] + (uint64_t)cur;
        uint32_t loff = 0u;
        uint32_t pi = mds_flat_div_u64(flat, epp, epp_inv, &loff);
        if (__builtin_expect(pi >= sm->num_parts, 0))
            return FLT_ERR_CORRUPT;
        uint32_t pid = pids[pi];
        void* pbase = NULL;
        int rc = flt_part_acquire_rw(st, pid, &pbase);
        if (rc != FLT_OK)
            return rc;
        flt_dpart_hdr_t* dh = (flt_dpart_hdr_t*)pbase;
        uint64_t* arr = (uint64_t*)(void*)((uint8_t*)pbase + MDS_FLAT_DPART_HDR_OFF);
        uint64_t enc = mds_seg_enc(cur_val, id_xor);
        uint32_t need = MDS_FLAT_DPART_HDR_OFF + (loff + 1u) * 8u;
        uint64_t cur_enc = (need <= dh->used_bytes) ? arr[loff] : 0ull;
        int ch = (cur_enc != enc);
        if (ch) {
            arr[loff] = enc;
            if (need > dh->used_bytes) {
                dh->used_bytes = need;
                flt_part_set_used(st, pid, need);
            }
        }
        // Reduce 8-child sibling group inside the EXACT same pinned partition!
        double next_acc = id;
        if (l + 1u < sm->num_levels) {
            uint32_t parent = cur >> 3;
            uint32_t c0 = parent << 3;
            uint32_t c1 = c0 + 8u;
            if (c1 > sm->level_len[l])
                c1 = sm->level_len[l];
            uint32_t base_off = loff & ~7u;
            uint32_t used_e = (dh->used_bytes > MDS_FLAT_DPART_HDR_OFF)
                ? ((dh->used_bytes - MDS_FLAT_DPART_HDR_OFF) >> 3) : 0u;
            for (uint32_t c = 0u; c < c1 - c0; c++) {
                double v = (base_off + c < used_e) ? mds_seg_dec(arr[base_off + c], id_xor) : id;
                next_acc = mds_seg_combine(op, next_acc, v);
            }
        }
        flt_part_release_rw(st, pid, ch);
        if (!ch && l == 0u)
            return FLT_OK;
        cur >>= 3;
        cur_val = next_acc;
        l++;
    }

    // Walk remaining upper levels purely in RAM inside idx.mds (0 partition I/O!)
    if (l < sm->num_levels) {
        uint64_t* mtree = mds_seg_mtree(st, sm->num_parts);
        int m_dirty = 0;
        while (l < sm->num_levels) {
            uint64_t pos = sm->level_off[l] + (uint64_t)cur;
            uint64_t enc = mds_seg_enc(cur_val, id_xor);
            if (mtree[pos] == enc)
                break;
            mtree[pos] = enc;
            m_dirty = 1;
            if (l + 1u >= sm->num_levels)
                break;
            uint32_t parent = cur >> 3;
            uint32_t c0 = parent << 3;
            uint32_t c1 = c0 + 8u;
            if (c1 > sm->level_len[l])
                c1 = sm->level_len[l];
            const uint64_t* lvl = mtree + sm->level_off[l];
            double acc = id;
            for (uint32_t c = c0; c < c1; c++)
                acc = mds_seg_combine(op, acc, mds_seg_dec(lvl[c], id_xor));
            cur = parent;
            cur_val = acc;
            l++;
        }
        if (m_dirty) {
            flt_store_mark_routing_dirty(st, mds_seg_mtree_off(sm->num_parts),
                (size_t)sm->meta_nodes * sizeof(uint64_t));
        }
    }
    return FLT_OK;
}

int mds_segtree_get(flt_store_t* st, uint32_t idx, double* out)
{
    if (!st || !out)
        return FLT_ERR_INVALID;
    const mds_segtree_smeta_t* sm = (const mds_segtree_smeta_t*)flt_store_smeta_const(st);
    if (idx >= sm->n)
        return FLT_ERR_INVALID;
    return mds_seg_read_data_node(st, sm, (uint64_t)idx, out);
}

int mds_segtree_range_query(flt_store_t* st, uint32_t lo, uint32_t hi, double* out)
{
    if (!st || !out)
        return FLT_ERR_INVALID;
    const mds_segtree_smeta_t* sm = (const mds_segtree_smeta_t*)flt_store_smeta_const(st);
    uint32_t op = sm->op;
    double acc = mds_seg_identity(op);
    if (lo > hi) {
        *out = acc;
        return FLT_OK;
    }
    if (sm->num_levels > MDS_SEG_MAX_LEVELS)
        return FLT_ERR_CORRUPT;
    if (hi >= sm->n)
        return FLT_ERR_INVALID;

    uint64_t id_xor = mds_seg_id_xor(op);
    uint32_t epp = sm->elems_per_part;
    uint64_t epp_inv = sm->epp_inv;
    uint32_t mlev = sm->meta_level;
    const uint32_t* pids = mds_seg_pids_const(st);
    const uint64_t* mtree = mds_seg_mtree_const(st, sm->num_parts);

    flt_part_rc_t prc;
    flt_part_rc_init(&prc, st);

    uint32_t l = 0u;
    uint32_t left = lo;
    uint32_t right = hi;
    while (left <= right && l < sm->num_levels) {
        if (l >= mlev) {
            // Pure RAM walk inside idx.mds (0 partition acquires!)
            const uint64_t* lvl = mtree + sm->level_off[l];
            while (left <= right && (left & 7u) != 0u) {
                acc = mds_seg_combine(op, acc, mds_seg_dec(lvl[left], id_xor));
                left++;
            }
            while (left <= right && (right & 7u) != 7u) {
                acc = mds_seg_combine(op, acc, mds_seg_dec(lvl[right], id_xor));
                if (right == 0u)
                    goto done;
                right--;
            }
        } else {
            uint64_t loff_base = sm->level_off[l];
            if (left <= right && (left & 7u) != 0u) {
                uint32_t loc = 0u;
                uint32_t pi = mds_flat_div_u64(loff_base + left, epp, epp_inv, &loc);
                if (__builtin_expect(pi >= sm->num_parts, 0)) {
                    flt_part_rc_done(&prc);
                    return FLT_ERR_CORRUPT;
                }
                int rc = flt_part_rc_pin(&prc, pids[pi]);
                if (rc != FLT_OK) {
                    flt_part_rc_done(&prc);
                    return rc;
                }
                const flt_dpart_hdr_t* dh = (const flt_dpart_hdr_t*)prc.base;
                uint32_t used_e = (dh->used_bytes > MDS_FLAT_DPART_HDR_OFF)
                    ? ((dh->used_bytes - MDS_FLAT_DPART_HDR_OFF) >> 3) : 0u;
                const uint64_t* arr = (const uint64_t*)(const void*)((const uint8_t*)prc.base
                    + MDS_FLAT_DPART_HDR_OFF);
                while (left <= right && (left & 7u) != 0u) {
                    double v = (loc < used_e) ? mds_seg_dec(arr[loc], id_xor) : mds_seg_identity(op);
                    acc = mds_seg_combine(op, acc, v);
                    left++;
                    loc++;
                }
            }
            if (left <= right && (right & 7u) != 7u) {
                uint32_t loc = 0u;
                uint32_t pi = mds_flat_div_u64(loff_base + right, epp, epp_inv, &loc);
                if (__builtin_expect(pi >= sm->num_parts, 0)) {
                    flt_part_rc_done(&prc);
                    return FLT_ERR_CORRUPT;
                }
                int rc = flt_part_rc_pin(&prc, pids[pi]);
                if (rc != FLT_OK) {
                    flt_part_rc_done(&prc);
                    return rc;
                }
                const flt_dpart_hdr_t* dh = (const flt_dpart_hdr_t*)prc.base;
                uint32_t used_e = (dh->used_bytes > MDS_FLAT_DPART_HDR_OFF)
                    ? ((dh->used_bytes - MDS_FLAT_DPART_HDR_OFF) >> 3) : 0u;
                const uint64_t* arr = (const uint64_t*)(const void*)((const uint8_t*)prc.base
                    + MDS_FLAT_DPART_HDR_OFF);
                while (left <= right && (right & 7u) != 7u) {
                    double v = (loc < used_e) ? mds_seg_dec(arr[loc], id_xor) : mds_seg_identity(op);
                    acc = mds_seg_combine(op, acc, v);
                    if (right == 0u)
                        goto done;
                    right--;
                    loc--;
                }
            }
        }
        if (left > right)
            break;
        left >>= 3;
        right >>= 3;
        l++;
    }
done:
    flt_part_rc_done(&prc);
    *out = acc;
    return FLT_OK;
}

int mds_segtree_clear(flt_store_t* st)
{
    if (!st)
        return FLT_ERR_INVALID;
    if (flt_store_is_readonly(st))
        return FLT_ERR_RDONLY;
    const mds_segtree_smeta_t* sm = (const mds_segtree_smeta_t*)flt_store_smeta_const(st);
    const uint32_t* pids = mds_seg_pids_const(st);
    for (uint32_t p = 0u; p < sm->num_parts; p++) {
        void* pbase = NULL;
        int rc = flt_part_acquire_rw(st, pids[p], &pbase);
        if (rc != FLT_OK)
            return rc;
        flt_dpart_hdr_t* dh = (flt_dpart_hdr_t*)pbase;
        if (dh->used_bytes > MDS_FLAT_DPART_HDR_OFF) {
            memset((uint8_t*)pbase + MDS_FLAT_DPART_HDR_OFF, 0, dh->used_bytes - MDS_FLAT_DPART_HDR_OFF);
            dh->used_bytes = MDS_FLAT_DPART_HDR_OFF;
            flt_part_release_rw(st, pids[p], 1);
        } else {
            flt_part_release_rw(st, pids[p], 0);
        }
    }
    if (sm->meta_nodes > 0u) {
        memset(mds_seg_mtree(st, sm->num_parts), 0, (size_t)sm->meta_nodes * sizeof(uint64_t));
        flt_store_mark_routing_dirty(st, mds_seg_mtree_off(sm->num_parts),
            (size_t)sm->meta_nodes * sizeof(uint64_t));
    }
    flt_store_mark_meta_dirty(st);
    return FLT_OK;
}

// =========================================================================
// UnionFind (zero-is-singleton 4B encoding: 0=root(1), <0=root(1-v), >0=parent(v-1))
// =========================================================================

static inline int32_t mds_uf_cell_ro(const void* pbase, uint32_t loc)
{
    const flt_dpart_hdr_t* dh = (const flt_dpart_hdr_t*)pbase;
    if (MDS_FLAT_DPART_HDR_OFF + (loc + 1u) * 4u > dh->used_bytes)
        return 0;
    return ((const int32_t*)(const void*)((const uint8_t*)pbase + MDS_FLAT_DPART_HDR_OFF))[loc];
}

static inline int mds_uf_cell_write(flt_store_t* st, uint32_t pid, void* pbase, uint32_t loc, int32_t val)
{
    flt_dpart_hdr_t* dh = (flt_dpart_hdr_t*)pbase;
    uint32_t need = MDS_FLAT_DPART_HDR_OFF + (loc + 1u) * 4u;
    int32_t* arr = (int32_t*)(void*)((uint8_t*)pbase + MDS_FLAT_DPART_HDR_OFF);
    if (need > dh->used_bytes) {
        if (val == 0)
            return 0;
        arr[loc] = val;
        dh->used_bytes = need;
        flt_part_set_used(st, pid, need);
        return 1;
    }
    if (arr[loc] == val)
        return 0;
    arr[loc] = val;
    return 1;
}

static int mds_uf_read_cell(flt_store_t* st, uint32_t x, int32_t* out)
{
    const mds_uf_smeta_t* sm = (const mds_uf_smeta_t*)flt_store_smeta_const(st);
    uint32_t loc = 0u;
    uint32_t pi = mds_flat_div_u32(x, sm->elems_per_part, sm->epp_inv, &loc);
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return FLT_ERR_CORRUPT;
    uint32_t pid = ((const uint32_t*)flt_store_routing_ptr_const(st, NULL))[pi];
    const void* pbase = NULL;
    int rc = flt_part_acquire_ro(st, pid, &pbase);
    if (rc != FLT_OK)
        return rc;
    *out = mds_uf_cell_ro(pbase, loc);
    flt_part_release_ro(st, pid);
    return FLT_OK;
}

static int mds_uf_write_cell(flt_store_t* st, uint32_t x, int32_t val)
{
    const mds_uf_smeta_t* sm = (const mds_uf_smeta_t*)flt_store_smeta_const(st);
    uint32_t loc = 0u;
    uint32_t pi = mds_flat_div_u32(x, sm->elems_per_part, sm->epp_inv, &loc);
    if (__builtin_expect(pi >= sm->num_parts, 0))
        return FLT_ERR_CORRUPT;
    uint32_t pid = ((const uint32_t*)flt_store_routing_ptr_const(st, NULL))[pi];
    void* pbase = NULL;
    int rc = flt_part_acquire_rw(st, pid, &pbase);
    if (rc != FLT_OK)
        return rc;
    int ch = mds_uf_cell_write(st, pid, pbase, loc, val);
    flt_part_release_rw(st, pid, ch);
    return FLT_OK;
}

int mds_uf_init(flt_store_t* st, uint32_t n)
{
    if (!st || n > (1u << 26))
        return FLT_ERR_INVALID;
    mds_uf_smeta_t* sm = (mds_uf_smeta_t*)flt_store_smeta(st);
    if (sm->magic == MDS_UF_MAGIC)
        return FLT_OK;
    if (flt_store_is_readonly(st))
        return FLT_ERR_RDONLY;

    uint32_t psize = flt_store_part_size(st);
    if (psize <= MDS_FLAT_DPART_HDR_OFF + 8u)
        return FLT_ERR_INVALID;
    uint32_t epp = (psize - MDS_FLAT_DPART_HDR_OFF) >> 2;
    uint32_t nparts = n ? ((n + epp - 1u) / epp) : 0u;
    int rc = flt_store_routing_resize(st, (size_t)nparts * sizeof(uint32_t));
    if (rc != FLT_OK)
        return rc;
    for (uint32_t p = 0u; p < nparts; p++) {
        uint32_t pid = FLT_INVALID_ID;
        rc = flt_part_alloc(st, FLT_PART_ACTIVE, &pid);
        if (rc != FLT_OK)
            return rc;
        ((uint32_t*)flt_store_routing_ptr(st, NULL))[p] = pid;
        void* pbase = NULL;
        rc = flt_part_acquire_rw(st, pid, &pbase);
        if (rc != FLT_OK)
            return rc;
        // Zero-is-singleton: 0 page faults on 64 MiB partitions!
        flt_dpart_hdr_init((flt_dpart_hdr_t*)pbase, pid, FLT_KIND_UNIONFIND, MDS_FLAT_DPART_HDR_OFF);
        flt_part_set_used(st, pid, MDS_FLAT_DPART_HDR_OFF);
        flt_part_release_rw(st, pid, 1);
    }

    sm = (mds_uf_smeta_t*)flt_store_smeta(st);
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_UF_MAGIC;
    sm->n = n;
    sm->count = n;
    sm->elems_per_part = epp;
    sm->num_parts = nparts;
    sm->epp_inv = mds_flat_fastdiv_inv(epp);
    flt_store_mark_meta_dirty(st);
    return FLT_OK;
}

int mds_uf_validate_open(flt_store_t* st)
{
    if (!st)
        return FLT_ERR_CORRUPT;
    const mds_uf_smeta_t* sm = (const mds_uf_smeta_t*)flt_store_smeta_const(st);
    uint32_t psize = flt_store_part_size(st);
    uint32_t exp_epp = (psize > MDS_FLAT_DPART_HDR_OFF) ? ((psize - MDS_FLAT_DPART_HDR_OFF) >> 2) : 0u;
    if (sm->magic != MDS_UF_MAGIC || sm->n > (1u << 26) || sm->count > sm->n
        || (sm->n > 0u && sm->count == 0u) || exp_epp == 0u
        || sm->elems_per_part != exp_epp || sm->epp_inv != mds_flat_fastdiv_inv(exp_epp))
        return FLT_ERR_CORRUPT;
    uint32_t exp_np = sm->n ? ((sm->n + exp_epp - 1u) / exp_epp) : 0u;
    if (sm->num_parts != exp_np)
        return FLT_ERR_CORRUPT;
    size_t rb = 0u;
    const uint32_t* pids = (const uint32_t*)flt_store_routing_ptr_const(st, &rb);
    if (exp_np > 0u && (!pids || rb < (size_t)exp_np * sizeof(uint32_t)))
        return FLT_ERR_CORRUPT;
    uint32_t pcnt = flt_store_part_count(st);
    uint8_t* seen = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
    if (pcnt && !seen)
        return FLT_ERR_OOM;
    for (uint32_t p = 0u; p < exp_np; p++) {
        uint32_t pid = pids[p];
        if (pid >= pcnt || seen[pid]) {
            free(seen);
            return FLT_ERR_CORRUPT;
        }
        seen[pid] = 1u;
        const flt_part_entry_t* pe = flt_store_part_entry_const(st, pid);
        if (!pe || (pe->flags & FLT_PART_FREE) != 0u) {
            free(seen);
            return FLT_ERR_CORRUPT;
        }
        const void* pbase = NULL;
        int rc = flt_part_acquire_ro(st, pid, &pbase);
        if (rc != FLT_OK) {
            free(seen);
            return rc;
        }
        int ok = mds_flat_dpart_valid(st, pid, FLT_KIND_UNIONFIND, pbase);
        flt_part_release_ro(st, pid);
        if (!ok) {
            free(seen);
            return FLT_ERR_CORRUPT;
        }
    }
    free(seen);
    return FLT_OK;
}

// Single-partition inline find helper (caller holds pbase RW or RO)
static inline int mds_uf_find_p0_rw(flt_store_t* st, uint32_t pid0, void* pbase, uint32_t n, uint32_t x,
    uint32_t* out_root, int32_t* out_val, int* io_mod)
{
    uint32_t cur = x;
    uint32_t steps = 0u;
    for (;;) {
        int32_t v = mds_uf_cell_ro(pbase, cur);
        if (v <= 0) {
            *out_root = cur;
            if (out_val)
                *out_val = v;
            return FLT_OK;
        }
        uint32_t par = (uint32_t)(v - 1);
        if (par >= n || ++steps > n)
            return FLT_ERR_CORRUPT;
        int32_t gp = mds_uf_cell_ro(pbase, par);
        if (gp > 0) {
            uint32_t gpu = (uint32_t)(gp - 1);
            if (gpu >= n)
                return FLT_ERR_CORRUPT;
            if (mds_uf_cell_write(st, pid0, pbase, cur, gp))
                *io_mod = 1;
            cur = gpu;
            continue;
        }
        *out_root = par;
        if (out_val)
            *out_val = gp;
        return FLT_OK;
    }
}

static int mds_uf_find_with_val(flt_store_t* st, uint32_t x, uint32_t* out_root, int32_t* out_val)
{
    const mds_uf_smeta_t* sm = (const mds_uf_smeta_t*)flt_store_smeta_const(st);
    if (x >= sm->n)
        return FLT_ERR_INVALID;

    const uint32_t* pids = (const uint32_t*)flt_store_routing_ptr_const(st, NULL);
    int ro = flt_store_is_readonly(st);
    uint32_t epp = sm->elems_per_part;
    uint64_t inv = sm->epp_inv;

    if (__builtin_expect(sm->num_parts == 1u, 1)) {
        uint32_t pid0 = pids[0];
        if (ro) {
            const void* pbase = NULL;
            int rc = flt_part_acquire_ro(st, pid0, &pbase);
            if (rc != FLT_OK)
                return rc;
            uint32_t cur = x, steps = 0u;
            for (;;) {
                int32_t v = mds_uf_cell_ro(pbase, cur);
                if (v <= 0) {
                    flt_part_release_ro(st, pid0);
                    *out_root = cur;
                    if (out_val)
                        *out_val = v;
                    return FLT_OK;
                }
                uint32_t par = (uint32_t)(v - 1);
                if (par >= sm->n || ++steps > sm->n) {
                    flt_part_release_ro(st, pid0);
                    return FLT_ERR_CORRUPT;
                }
                cur = par;
            }
        }
        void* pbase = NULL;
        int rc = flt_part_acquire_rw(st, pid0, &pbase);
        if (rc != FLT_OK)
            return rc;
        int mod = 0;
        rc = mds_uf_find_p0_rw(st, pid0, pbase, sm->n, x, out_root, out_val, &mod);
        flt_part_release_rw(st, pid0, mod);
        return rc;
    }

    if (ro) {
        flt_part_rc_t prc;
        flt_part_rc_init(&prc, st);
        uint32_t cur = x, steps = 0u;
        for (;;) {
            uint32_t loc = 0u;
            uint32_t pi = mds_flat_div_u32(cur, epp, inv, &loc);
            if (__builtin_expect(pi >= sm->num_parts, 0)) {
                flt_part_rc_done(&prc);
                return FLT_ERR_CORRUPT;
            }
            int rc = flt_part_rc_pin(&prc, pids[pi]);
            if (rc != FLT_OK) {
                flt_part_rc_done(&prc);
                return rc;
            }
            int32_t v = mds_uf_cell_ro(prc.base, loc);
            if (v <= 0) {
                flt_part_rc_done(&prc);
                *out_root = cur;
                if (out_val)
                    *out_val = v;
                return FLT_OK;
            }
            uint32_t par = (uint32_t)(v - 1);
            if (par >= sm->n || ++steps > sm->n) {
                flt_part_rc_done(&prc);
                return FLT_ERR_CORRUPT;
            }
            cur = par;
        }
    }

    uint32_t cur = x;
    uint32_t cur_pid = FLT_INVALID_ID;
    void* cur_base = NULL;
    int cur_mod = 0;
    uint32_t steps = 0u;
    for (;;) {
        uint32_t cur_off = 0u;
        uint32_t pi = mds_flat_div_u32(cur, epp, inv, &cur_off);
        if (__builtin_expect(pi >= sm->num_parts, 0)) {
            if (cur_pid != FLT_INVALID_ID)
                flt_part_release_rw(st, cur_pid, cur_mod);
            return FLT_ERR_CORRUPT;
        }
        uint32_t pid = pids[pi];
        if (pid != cur_pid || !cur_base) {
            if (cur_pid != FLT_INVALID_ID)
                flt_part_release_rw(st, cur_pid, cur_mod);
            int rc = flt_part_acquire_rw(st, pid, &cur_base);
            if (rc != FLT_OK)
                return rc;
            cur_pid = pid;
            cur_mod = 0;
        }
        int32_t v = mds_uf_cell_ro(cur_base, cur_off);
        if (v <= 0) {
            flt_part_release_rw(st, cur_pid, cur_mod);
            *out_root = cur;
            if (out_val)
                *out_val = v;
            return FLT_OK;
        }
        uint32_t pu = (uint32_t)(v - 1);
        if (pu >= sm->n || ++steps > sm->n) {
            flt_part_release_rw(st, cur_pid, cur_mod);
            return FLT_ERR_CORRUPT;
        }
        uint32_t pu_off = 0u;
        uint32_t pu_pi = mds_flat_div_u32(pu, epp, inv, &pu_off);
        if (pu_pi >= sm->num_parts) {
            flt_part_release_rw(st, cur_pid, cur_mod);
            return FLT_ERR_CORRUPT;
        }
        uint32_t pu_pid = pids[pu_pi];
        if (pu_pid == cur_pid) {
            int32_t gp = mds_uf_cell_ro(cur_base, pu_off);
            if (gp > 0) {
                uint32_t gpu = (uint32_t)(gp - 1);
                if (gpu >= sm->n) {
                    flt_part_release_rw(st, cur_pid, cur_mod);
                    return FLT_ERR_CORRUPT;
                }
                if (mds_uf_cell_write(st, cur_pid, cur_base, cur_off, gp))
                    cur_mod = 1;
                cur = gpu;
                continue;
            }
            flt_part_release_rw(st, cur_pid, cur_mod);
            *out_root = pu;
            if (out_val)
                *out_val = gp;
            return FLT_OK;
        }
        flt_part_release_rw(st, cur_pid, cur_mod);
        cur_pid = FLT_INVALID_ID;
        cur_base = NULL;
        cur_mod = 0;
        int32_t gp = 0;
        int rc = mds_uf_read_cell(st, pu, &gp);
        if (rc != FLT_OK)
            return rc;
        if (gp > 0) {
            uint32_t gpu = (uint32_t)(gp - 1);
            if (gpu >= sm->n)
                return FLT_ERR_CORRUPT;
            rc = mds_uf_write_cell(st, cur, gp);
            if (rc != FLT_OK)
                return rc;
            cur = gpu;
            continue;
        }
        *out_root = pu;
        if (out_val)
            *out_val = gp;
        return FLT_OK;
    }
}

int mds_uf_find(flt_store_t* st, uint32_t x, uint32_t* out_root)
{
    if (!st || !out_root)
        return FLT_ERR_INVALID;
    return mds_uf_find_with_val(st, x, out_root, NULL);
}

int mds_uf_union(flt_store_t* st, uint32_t x, uint32_t y, int* out_merged)
{
    if (!st || !out_merged)
        return FLT_ERR_INVALID;
    if (flt_store_is_readonly(st))
        return FLT_ERR_RDONLY;
    *out_merged = 0;
    mds_uf_smeta_t* sm = (mds_uf_smeta_t*)flt_store_smeta(st);
    if (x >= sm->n || y >= sm->n)
        return FLT_ERR_INVALID;

    const uint32_t* pids = (const uint32_t*)flt_store_routing_ptr_const(st, NULL);
    // Single-partition fast path: 1 RW pin covers find(x) + find(y) + union!
    if (__builtin_expect(sm->num_parts == 1u, 1)) {
        uint32_t pid0 = pids[0];
        void* pbase = NULL;
        int rc = flt_part_acquire_rw(st, pid0, &pbase);
        if (rc != FLT_OK)
            return rc;
        int mod = 0;
        uint32_t rx = 0u, ry = 0u;
        int32_t vx = 0, vy = 0;
        rc = mds_uf_find_p0_rw(st, pid0, pbase, sm->n, x, &rx, &vx, &mod);
        if (rc == FLT_OK)
            rc = mds_uf_find_p0_rw(st, pid0, pbase, sm->n, y, &ry, &vy, &mod);
        if (rc != FLT_OK || rx == ry) {
            flt_part_release_rw(st, pid0, mod);
            return rc;
        }
        // Union by size (more negative = larger tree; 0 = size 1)
        if (vx > vy) {
            uint32_t tr = rx;
            rx = ry;
            ry = tr;
            int32_t tv = vx;
            vx = vy;
            vy = tv;
        }
        int64_t new_sz = (1 - (int64_t)vx) + (1 - (int64_t)vy);
        if (new_sz < 2 || new_sz > (int64_t)sm->n) {
            flt_part_release_rw(st, pid0, mod);
            return FLT_ERR_CORRUPT;
        }
        (void)mds_uf_cell_write(st, pid0, pbase, rx, (int32_t)(1 - new_sz));
        (void)mds_uf_cell_write(st, pid0, pbase, ry, (int32_t)(rx + 1u));
        flt_part_release_rw(st, pid0, 1);
        if (sm->count > 0u)
            sm->count--;
        flt_store_mark_meta_dirty(st);
        *out_merged = 1;
        return FLT_OK;
    }

    uint32_t rx = 0u, ry = 0u;
    int32_t vx = 0, vy = 0;
    int rc = mds_uf_find_with_val(st, x, &rx, &vx);
    if (rc != FLT_OK)
        return rc;
    rc = mds_uf_find_with_val(st, y, &ry, &vy);
    if (rc != FLT_OK)
        return rc;
    if (rx == ry)
        return FLT_OK;

    if (vx > vy) {
        uint32_t tr = rx;
        rx = ry;
        ry = tr;
        int32_t tv = vx;
        vx = vy;
        vy = tv;
    }
    int64_t new_sz = (1 - (int64_t)vx) + (1 - (int64_t)vy);
    if (new_sz < 2 || new_sz > (int64_t)sm->n)
        return FLT_ERR_CORRUPT;

    uint32_t lx = 0u, ly = 0u;
    uint32_t px = mds_flat_div_u32(rx, sm->elems_per_part, sm->epp_inv, &lx);
    uint32_t py = mds_flat_div_u32(ry, sm->elems_per_part, sm->epp_inv, &ly);
    if (px == py) {
        uint32_t pid = pids[px];
        void* pbase = NULL;
        rc = flt_part_acquire_rw(st, pid, &pbase);
        if (rc != FLT_OK)
            return rc;
        (void)mds_uf_cell_write(st, pid, pbase, lx, (int32_t)(1 - new_sz));
        (void)mds_uf_cell_write(st, pid, pbase, ly, (int32_t)(rx + 1u));
        flt_part_release_rw(st, pid, 1);
    } else {
        rc = mds_uf_write_cell(st, rx, (int32_t)(1 - new_sz));
        if (rc != FLT_OK)
            return rc;
        rc = mds_uf_write_cell(st, ry, (int32_t)(rx + 1u));
        if (rc != FLT_OK)
            return rc;
    }
    if (sm->count > 0u)
        sm->count--;
    flt_store_mark_meta_dirty(st);
    *out_merged = 1;
    return FLT_OK;
}

int mds_uf_connected(flt_store_t* st, uint32_t x, uint32_t y, int* out)
{
    if (!st || !out)
        return FLT_ERR_INVALID;
    const mds_uf_smeta_t* sm = (const mds_uf_smeta_t*)flt_store_smeta_const(st);
    if (x >= sm->n || y >= sm->n)
        return FLT_ERR_INVALID;
    if (__builtin_expect(sm->num_parts == 1u && !flt_store_is_readonly(st), 1)) {
        uint32_t pid0 = ((const uint32_t*)flt_store_routing_ptr_const(st, NULL))[0];
        void* pbase = NULL;
        int rc = flt_part_acquire_rw(st, pid0, &pbase);
        if (rc != FLT_OK)
            return rc;
        int mod = 0;
        uint32_t rx = 0u, ry = 0u;
        rc = mds_uf_find_p0_rw(st, pid0, pbase, sm->n, x, &rx, NULL, &mod);
        if (rc == FLT_OK)
            rc = mds_uf_find_p0_rw(st, pid0, pbase, sm->n, y, &ry, NULL, &mod);
        flt_part_release_rw(st, pid0, mod);
        if (rc != FLT_OK)
            return rc;
        *out = (rx == ry) ? 1 : 0;
        return FLT_OK;
    }
    uint32_t rx = 0u, ry = 0u;
    int rc = mds_uf_find_with_val(st, x, &rx, NULL);
    if (rc != FLT_OK)
        return rc;
    rc = mds_uf_find_with_val(st, y, &ry, NULL);
    if (rc != FLT_OK)
        return rc;
    *out = (rx == ry) ? 1 : 0;
    return FLT_OK;
}

int mds_uf_set_size(flt_store_t* st, uint32_t x, uint32_t* out_sz)
{
    if (!st || !out_sz)
        return FLT_ERR_INVALID;
    uint32_t rx = 0u;
    int32_t v = 0;
    int rc = mds_uf_find_with_val(st, x, &rx, &v);
    if (rc != FLT_OK)
        return rc;
    *out_sz = (v <= 0) ? (uint32_t)(1 - (int64_t)v) : 1u;
    return FLT_OK;
}

int mds_uf_union_many(flt_store_t* st, const uint32_t* xs, const uint32_t* ys, size_t n, uint64_t* out_merges)
{
    if (!st || !out_merges)
        return FLT_ERR_INVALID;
    if (flt_store_is_readonly(st))
        return FLT_ERR_RDONLY;
    *out_merges = 0u;
    if (n == 0u)
        return FLT_OK;
    mds_uf_smeta_t* sm = (mds_uf_smeta_t*)flt_store_smeta(st);
    if (sm->num_parts == 1u) {
        uint32_t pid0 = ((const uint32_t*)flt_store_routing_ptr_const(st, NULL))[0];
        void* pbase = NULL;
        int rc = flt_part_acquire_rw(st, pid0, &pbase);
        if (rc != FLT_OK)
            return rc;
        int mod = 0;
        uint64_t merges = 0u;
        for (size_t i = 0u; i < n; i++) {
            if (xs[i] >= sm->n || ys[i] >= sm->n) {
                rc = FLT_ERR_INVALID;
                break;
            }
            uint32_t rx = 0u, ry = 0u;
            int32_t vx = 0, vy = 0;
            rc = mds_uf_find_p0_rw(st, pid0, pbase, sm->n, xs[i], &rx, &vx, &mod);
            if (rc != FLT_OK)
                break;
            rc = mds_uf_find_p0_rw(st, pid0, pbase, sm->n, ys[i], &ry, &vy, &mod);
            if (rc != FLT_OK)
                break;
            if (rx == ry)
                continue;
            if (vx > vy) {
                uint32_t tr = rx;
                rx = ry;
                ry = tr;
                int32_t tv = vx;
                vx = vy;
                vy = tv;
            }
            int64_t new_sz = (1 - (int64_t)vx) + (1 - (int64_t)vy);
            if (new_sz < 2 || new_sz > (int64_t)sm->n) {
                rc = FLT_ERR_CORRUPT;
                break;
            }
            (void)mds_uf_cell_write(st, pid0, pbase, rx, (int32_t)(1 - new_sz));
            (void)mds_uf_cell_write(st, pid0, pbase, ry, (int32_t)(rx + 1u));
            mod = 1;
            merges++;
            if (sm->count > 0u)
                sm->count--;
        }
        flt_part_release_rw(st, pid0, mod);
        if (merges > 0u)
            flt_store_mark_meta_dirty(st);
        *out_merges = merges;
        return rc;
    }
    uint64_t merges = 0u;
    for (size_t i = 0u; i < n; i++) {
        int m = 0;
        int rc = mds_uf_union(st, xs[i], ys[i], &m);
        if (rc != FLT_OK) {
            *out_merges = merges;
            return rc;
        }
        if (m)
            merges++;
    }
    *out_merges = merges;
    return FLT_OK;
}

int mds_uf_connected_many(flt_store_t* st, const uint32_t* xs, const uint32_t* ys, size_t n, uint8_t* out_u8)
{
    if (!st)
        return FLT_ERR_INVALID;
    if (n == 0u)
        return FLT_OK;
    const mds_uf_smeta_t* sm = (const mds_uf_smeta_t*)flt_store_smeta_const(st);
    if (sm->num_parts == 1u && !flt_store_is_readonly(st)) {
        uint32_t pid0 = ((const uint32_t*)flt_store_routing_ptr_const(st, NULL))[0];
        void* pbase = NULL;
        int rc = flt_part_acquire_rw(st, pid0, &pbase);
        if (rc != FLT_OK)
            return rc;
        int mod = 0;
        for (size_t i = 0u; i < n; i++) {
            if (xs[i] >= sm->n || ys[i] >= sm->n) {
                rc = FLT_ERR_INVALID;
                break;
            }
            uint32_t rx = 0u, ry = 0u;
            rc = mds_uf_find_p0_rw(st, pid0, pbase, sm->n, xs[i], &rx, NULL, &mod);
            if (rc != FLT_OK)
                break;
            rc = mds_uf_find_p0_rw(st, pid0, pbase, sm->n, ys[i], &ry, NULL, &mod);
            if (rc != FLT_OK)
                break;
            out_u8[i] = (uint8_t)(rx == ry);
        }
        flt_part_release_rw(st, pid0, mod);
        return rc;
    }
    for (size_t i = 0u; i < n; i++) {
        int c = 0;
        int rc = mds_uf_connected(st, xs[i], ys[i], &c);
        if (rc != FLT_OK)
            return rc;
        out_u8[i] = (uint8_t)c;
    }
    return FLT_OK;
}

int mds_uf_find_many(flt_store_t* st, const uint32_t* xs, size_t n, uint32_t* out_roots)
{
    if (!st)
        return FLT_ERR_INVALID;
    if (n == 0u)
        return FLT_OK;
    const mds_uf_smeta_t* sm = (const mds_uf_smeta_t*)flt_store_smeta_const(st);
    if (sm->num_parts == 1u && !flt_store_is_readonly(st)) {
        uint32_t pid0 = ((const uint32_t*)flt_store_routing_ptr_const(st, NULL))[0];
        void* pbase = NULL;
        int rc = flt_part_acquire_rw(st, pid0, &pbase);
        if (rc != FLT_OK)
            return rc;
        int mod = 0;
        for (size_t i = 0u; i < n; i++) {
            if (xs[i] >= sm->n) {
                rc = FLT_ERR_INVALID;
                break;
            }
            uint32_t r = 0u;
            rc = mds_uf_find_p0_rw(st, pid0, pbase, sm->n, xs[i], &r, NULL, &mod);
            if (rc != FLT_OK)
                break;
            out_roots[i] = r;
        }
        flt_part_release_rw(st, pid0, mod);
        return rc;
    }
    for (size_t i = 0u; i < n; i++) {
        uint32_t r = 0u;
        int rc = mds_uf_find(st, xs[i], &r);
        if (rc != FLT_OK)
            return rc;
        out_roots[i] = r;
    }
    return FLT_OK;
}

int mds_uf_clear(flt_store_t* st)
{
    if (!st)
        return FLT_ERR_INVALID;
    if (flt_store_is_readonly(st))
        return FLT_ERR_RDONLY;
    mds_uf_smeta_t* sm = (mds_uf_smeta_t*)flt_store_smeta(st);
    const uint32_t* pids = (const uint32_t*)flt_store_routing_ptr_const(st, NULL);
    for (uint32_t p = 0u; p < sm->num_parts; p++) {
        void* pbase = NULL;
        int rc = flt_part_acquire_rw(st, pids[p], &pbase);
        if (rc != FLT_OK)
            return rc;
        flt_dpart_hdr_t* dh = (flt_dpart_hdr_t*)pbase;
        if (dh->used_bytes > MDS_FLAT_DPART_HDR_OFF) {
            memset((uint8_t*)pbase + MDS_FLAT_DPART_HDR_OFF, 0, dh->used_bytes - MDS_FLAT_DPART_HDR_OFF);
            dh->used_bytes = MDS_FLAT_DPART_HDR_OFF;
            flt_part_release_rw(st, pids[p], 1);
        } else {
            flt_part_release_rw(st, pids[p], 0);
        }
    }
    sm->count = sm->n;
    flt_store_mark_meta_dirty(st);
    return FLT_OK;
}
