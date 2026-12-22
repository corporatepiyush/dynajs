#include "mds-bptree.h"

#include <stdlib.h>

// =========================================================================
// Standalone Partitioned SoA Numeric B+Tree (mds_bpt)
// - Data partition: 64B bpt_dpart_hdr_t + 64B mds_bp_part_hdr_t + leaf dir[] + 4 KiB SoA leaves
// - Pure SoA 4 KiB leaves:
//     KV       : 168 entries (64B hdr + keys[168] + vals[168] = 4096B)
//     SET      : 504 entries (64B hdr + keys[504] = 4096B)
//     INTERVAL : 126 entries (64B hdr + keys[126] + aux[126] + vals[126] = 4096B)
//     XARRAY   : 164 entries (64B hdr + mark_bits[3][3] + keys[164] + vals[164] = 4072B)
// - Meta-resident idx.mds SoA routing: min_keys[], max_keys[], cum_counts[], aux_agg[], part_ids[],
//   and 2 KiB (32 x 64B) Split-Block Bloom per partition (1 cache line / probe -> ~96% negative skip).
// =========================================================================

#define MDS_BPT_RT_MAGIC 0x42505254u
#define MDS_BP_LEAF_HDR_BYTES 64u
#define MDS_BP_KV_CAP 168u
#define MDS_BP_SET_CAP 504u
#define MDS_BP_IV_CAP 126u
#define MDS_BP_XA_CAP 164u
#define MDS_BP_XA_MARKS_BYTES 72u
#define MDS_BP_BLOOM_BLOCKS 32u
#define MDS_BP_BLOOM_BYTES (MDS_BP_BLOOM_BLOCKS * 64u)

typedef struct {
    uint32_t magic;
    uint32_t mode;
    uint32_t count;
    uint32_t num_leaves;
    uint32_t max_leaves;
    uint32_t dir_pages;
    uint32_t max_page_used;
    uint32_t flags;
    uint64_t min_key;
    uint64_t max_key;
    uint64_t aux_agg;
    uint64_t reserved;
} mds_bp_part_hdr_t;

_Static_assert(sizeof(mds_bp_part_hdr_t) == 64, "mds_bp_part_hdr_t must be 64 bytes");
_Static_assert(sizeof(bpt_dpart_hdr_t) + sizeof(mds_bp_part_hdr_t) == 128, "bpt part hdr offset");

typedef struct {
    uint32_t leaf_page;
    uint32_t count;
    uint64_t min_key;
    uint64_t max_key;
    uint64_t aux_agg;
} mds_bp_leaf_dir_t;

_Static_assert(sizeof(mds_bp_leaf_dir_t) == 32, "mds_bp_leaf_dir_t must be 32 bytes");

typedef struct {
    uint32_t magic;
    uint32_t count;
    uint64_t mark_mask;
    uint64_t reserved[6];
} mds_bp_leaf_hdr_t;

_Static_assert(sizeof(mds_bp_leaf_hdr_t) == 64, "mds_bp_leaf_hdr_t must be 64 bytes");
_Static_assert(MDS_BP_LEAF_HDR_BYTES + MDS_BP_KV_CAP * (sizeof(uint64_t) + sizeof(bpt_dval_t)) == BPT_PAGE_SIZE, "KV leaf");
_Static_assert(MDS_BP_LEAF_HDR_BYTES + MDS_BP_SET_CAP * sizeof(uint64_t) == BPT_PAGE_SIZE, "SET leaf");
_Static_assert(MDS_BP_LEAF_HDR_BYTES + MDS_BP_IV_CAP * (2u * sizeof(uint64_t) + sizeof(bpt_dval_t)) == BPT_PAGE_SIZE,
    "INTERVAL leaf");
_Static_assert(MDS_BP_LEAF_HDR_BYTES + MDS_BP_XA_MARKS_BYTES + MDS_BP_XA_CAP * (sizeof(uint64_t) + sizeof(bpt_dval_t))
        <= BPT_PAGE_SIZE, "XARRAY leaf");

typedef struct {
    uint32_t magic;
    uint32_t num_parts;
    uint32_t cap_parts;
    uint32_t mode;
    uint64_t reserved[2];
} mds_bp_rt_hdr_t;

_Static_assert(sizeof(mds_bp_rt_hdr_t) == 32, "mds_bp_rt_hdr_t must be 32 bytes");

typedef struct {
    mds_bp_rt_hdr_t* hdr;
    uint64_t* min_keys;
    uint64_t* max_keys;
    uint64_t* cum_counts;
    uint64_t* aux_agg;
    uint32_t* part_ids;
    uint8_t* blooms;
    size_t off_min;
    size_t off_max;
    size_t off_cum;
    size_t off_aux;
    size_t off_pids;
    size_t off_blooms;
    size_t total_bytes;
} mds_bp_rt_t;

static inline mds_bpt_smeta_t* mds_bpt_smeta(bpt_store_t* st)
{
    return (mds_bpt_smeta_t*)bpt_store_smeta(st);
}

static inline const mds_bpt_smeta_t* mds_bpt_smeta_const(const bpt_store_t* st)
{
    return (const mds_bpt_smeta_t*)bpt_store_smeta_const(st);
}

static inline bpt_dpart_hdr_t* mds_bp_dhdr(void* pbase)
{
    return (bpt_dpart_hdr_t*)pbase;
}

static inline const bpt_dpart_hdr_t* mds_bp_dhdr_const(const void* pbase)
{
    return (const bpt_dpart_hdr_t*)pbase;
}

static inline mds_bp_part_hdr_t* mds_bp_phdr(void* pbase)
{
    return (mds_bp_part_hdr_t*)(void*)((uint8_t*)pbase + sizeof(bpt_dpart_hdr_t));
}

static inline const mds_bp_part_hdr_t* mds_bp_phdr_const(const void* pbase)
{
    return (const mds_bp_part_hdr_t*)(const void*)((const uint8_t*)pbase + sizeof(bpt_dpart_hdr_t));
}

static inline mds_bp_leaf_dir_t* mds_bp_dir(void* pbase)
{
    return (mds_bp_leaf_dir_t*)(void*)((uint8_t*)pbase + sizeof(bpt_dpart_hdr_t) + sizeof(mds_bp_part_hdr_t));
}

static inline const mds_bp_leaf_dir_t* mds_bp_dir_const(const void* pbase)
{
    return (const mds_bp_leaf_dir_t*)(const void*)((const uint8_t*)pbase + sizeof(bpt_dpart_hdr_t)
        + sizeof(mds_bp_part_hdr_t));
}

static inline void* mds_bp_leaf_ptr(void* pbase, uint32_t page_idx)
{
    return (uint8_t*)pbase + (size_t)page_idx * BPT_PAGE_SIZE;
}

static inline const void* mds_bp_leaf_ptr_const(const void* pbase, uint32_t page_idx)
{
    return (const uint8_t*)pbase + (size_t)page_idx * BPT_PAGE_SIZE;
}

static inline uint32_t mds_bp_leaf_cap(uint32_t mode)
{
    if (mode == (uint32_t)MDS_BPT_SET)
        return MDS_BP_SET_CAP;
    if (mode == (uint32_t)MDS_BPT_INTERVAL)
        return MDS_BP_IV_CAP;
    if (mode == (uint32_t)MDS_BPT_XARRAY)
        return MDS_BP_XA_CAP;
    return MDS_BP_KV_CAP;
}

static inline uint32_t mds_bp_dir_pages(uint32_t psize)
{
    uint32_t total_pages = psize / BPT_PAGE_SIZE;
    uint64_t dbytes = (uint64_t)sizeof(bpt_dpart_hdr_t) + (uint64_t)sizeof(mds_bp_part_hdr_t)
        + (uint64_t)total_pages * (uint64_t)sizeof(mds_bp_leaf_dir_t);
    uint32_t dpages = (uint32_t)((dbytes + BPT_PAGE_SIZE - 1u) / BPT_PAGE_SIZE);
    if (dpages >= total_pages)
        dpages = 1u;
    return dpages;
}

// SoA leaf array accessors (100% 8-byte aligned)
static inline uint64_t* mds_bp_leaf_keys(void* leaf, uint32_t mode)
{
    size_t off = (mode == (uint32_t)MDS_BPT_XARRAY) ? (MDS_BP_LEAF_HDR_BYTES + MDS_BP_XA_MARKS_BYTES)
                                                    : MDS_BP_LEAF_HDR_BYTES;
    return (uint64_t*)(void*)((uint8_t*)leaf + off);
}

static inline const uint64_t* mds_bp_leaf_keys_const(const void* leaf, uint32_t mode)
{
    size_t off = (mode == (uint32_t)MDS_BPT_XARRAY) ? (MDS_BP_LEAF_HDR_BYTES + MDS_BP_XA_MARKS_BYTES)
                                                    : MDS_BP_LEAF_HDR_BYTES;
    return (const uint64_t*)(const void*)((const uint8_t*)leaf + off);
}

static inline uint64_t* mds_bp_leaf_aux(void* leaf)
{
    return (uint64_t*)(void*)((uint8_t*)leaf + MDS_BP_LEAF_HDR_BYTES + MDS_BP_IV_CAP * sizeof(uint64_t));
}

static inline const uint64_t* mds_bp_leaf_aux_const(const void* leaf)
{
    return (const uint64_t*)(const void*)((const uint8_t*)leaf + MDS_BP_LEAF_HDR_BYTES
        + MDS_BP_IV_CAP * sizeof(uint64_t));
}

static inline bpt_dval_t* mds_bp_leaf_vals(void* leaf, uint32_t mode)
{
    size_t off;
    if (mode == (uint32_t)MDS_BPT_INTERVAL)
        off = MDS_BP_LEAF_HDR_BYTES + MDS_BP_IV_CAP * 2u * sizeof(uint64_t);
    else if (mode == (uint32_t)MDS_BPT_XARRAY)
        off = MDS_BP_LEAF_HDR_BYTES + MDS_BP_XA_MARKS_BYTES + MDS_BP_XA_CAP * sizeof(uint64_t);
    else
        off = MDS_BP_LEAF_HDR_BYTES + MDS_BP_KV_CAP * sizeof(uint64_t);
    return (bpt_dval_t*)(void*)((uint8_t*)leaf + off);
}

static inline const bpt_dval_t* mds_bp_leaf_vals_const(const void* leaf, uint32_t mode)
{
    size_t off;
    if (mode == (uint32_t)MDS_BPT_INTERVAL)
        off = MDS_BP_LEAF_HDR_BYTES + MDS_BP_IV_CAP * 2u * sizeof(uint64_t);
    else if (mode == (uint32_t)MDS_BPT_XARRAY)
        off = MDS_BP_LEAF_HDR_BYTES + MDS_BP_XA_MARKS_BYTES + MDS_BP_XA_CAP * sizeof(uint64_t);
    else
        off = MDS_BP_LEAF_HDR_BYTES + MDS_BP_KV_CAP * sizeof(uint64_t);
    return (const bpt_dval_t*)(const void*)((const uint8_t*)leaf + off);
}

static inline uint64_t* mds_bp_xa_bm(void* leaf, uint32_t mark)
{
    return (uint64_t*)(void*)((uint8_t*)leaf + MDS_BP_LEAF_HDR_BYTES) + (size_t)mark * 3u;
}

static inline const uint64_t* mds_bp_xa_bm_const(const void* leaf, uint32_t mark)
{
    return (const uint64_t*)(const void*)((const uint8_t*)leaf + MDS_BP_LEAF_HDR_BYTES) + (size_t)mark * 3u;
}

// 192-bit leaf mark bitmap helpers (branch-light, zero UB on shift counts)
static inline int mds_bp_bm192_get(const uint64_t bm[3], uint32_t pos)
{
    return (int)((bm[pos >> 6] >> (pos & 63u)) & 1ull);
}

static inline void mds_bp_bm192_set(uint64_t bm[3], uint32_t pos, int on)
{
    uint64_t bit = 1ull << (pos & 63u);
    if (on)
        bm[pos >> 6] |= bit;
    else
        bm[pos >> 6] &= ~bit;
}

static inline void mds_bp_bm192_insert(uint64_t bm[3], uint32_t pos, int bit)
{
    uint32_t w = pos >> 6;
    uint32_t b = pos & 63u;
    uint64_t lo_mask = (b == 0u) ? 0ull : ((1ull << b) - 1ull);
    if (w == 0u) {
        uint64_t c0 = bm[0] >> 63;
        uint64_t c1 = bm[1] >> 63;
        bm[2] = (bm[2] << 1) | c1;
        bm[1] = (bm[1] << 1) | c0;
        bm[0] = (bm[0] & lo_mask) | ((uint64_t)(bit & 1) << b) | ((bm[0] & ~lo_mask) << 1);
    } else if (w == 1u) {
        uint64_t c1 = bm[1] >> 63;
        bm[2] = (bm[2] << 1) | c1;
        bm[1] = (bm[1] & lo_mask) | ((uint64_t)(bit & 1) << b) | ((bm[1] & ~lo_mask) << 1);
    } else {
        bm[2] = (bm[2] & lo_mask) | ((uint64_t)(bit & 1) << b) | ((bm[2] & ~lo_mask) << 1);
    }
}

static inline void mds_bp_bm192_delete(uint64_t bm[3], uint32_t pos)
{
    uint32_t w = pos >> 6;
    uint32_t b = pos & 63u;
    uint64_t lo_mask = (b == 0u) ? 0ull : ((1ull << b) - 1ull);
    uint64_t hi_mask = (b == 63u) ? 0ull : (~0ull << (b + 1u));
    if (w == 0u) {
        bm[0] = (bm[0] & lo_mask) | ((bm[0] & hi_mask) >> 1) | ((bm[1] & 1ull) << 63);
        bm[1] = (bm[1] >> 1) | ((bm[2] & 1ull) << 63);
        bm[2] >>= 1;
    } else if (w == 1u) {
        bm[1] = (bm[1] & lo_mask) | ((bm[1] & hi_mask) >> 1) | ((bm[2] & 1ull) << 63);
        bm[2] >>= 1;
    } else {
        bm[2] = (bm[2] & lo_mask) | ((bm[2] & hi_mask) >> 1);
    }
}

static inline uint32_t mds_bp_bm192_next(const uint64_t bm[3], uint32_t start, uint32_t count)
{
    if (start >= count)
        return count;
    uint32_t sw = start >> 6;
    for (uint32_t w = sw; w < 3u; w++) {
        uint64_t bits = bm[w];
        if (w == sw)
            bits &= (~0ull << (start & 63u));
        if (bits != 0u) {
            uint32_t idx = (w << 6) + (uint32_t)__builtin_ctzll(bits);
            return idx < count ? idx : count;
        }
    }
    return count;
}

static inline uint64_t mds_bp_xa_leaf_mask(const void* leaf)
{
    uint64_t mm = 0u;
    for (uint32_t m = 0u; m < 3u; m++) {
        const uint64_t* bm = mds_bp_xa_bm_const(leaf, m);
        if ((bm[0] | bm[1] | bm[2]) != 0u)
            mm |= (1ull << m);
    }
    return mm;
}

static inline uint64_t mds_bp_xa_get_3bits(const void* leaf, uint32_t idx)
{
    uint64_t v = 0u;
    for (uint32_t m = 0u; m < 3u; m++) {
        if (mds_bp_bm192_get(mds_bp_xa_bm_const(leaf, m), idx))
            v |= (1ull << m);
    }
    return v;
}

// 1-cache-line Split-Block Bloom (2 KiB = 32 x 64B blocks, 4 probes in 1 cache line)
static inline size_t mds_bp_bloom_add(uint8_t* bloom, uint64_t h, int* out_changed)
{
    uint32_t blk = (uint32_t)(h & (MDS_BP_BLOOM_BLOCKS - 1u));
    size_t off = (size_t)blk * 64u;
    uint8_t* b = bloom + off;
    uint32_t x = (uint32_t)(h >> 32);
    uint32_t delta = (uint32_t)((h * 0x9e3779b97f4a7c15ull) >> 32) | 1u;
    uint8_t diff = 0u;
    for (int i = 0; i < 4; i++) {
        uint32_t bi = (x >> 3) & 63u;
        uint8_t bit = (uint8_t)(1u << (x & 7u));
        uint8_t oldv = b[bi];
        uint8_t newv = (uint8_t)(oldv | bit);
        b[bi] = newv;
        diff |= (uint8_t)(oldv ^ newv);
        x += delta;
    }
    if (out_changed)
        *out_changed = (diff != 0u);
    return off;
}

static inline int mds_bp_bloom_may(const uint8_t* bloom, uint64_t h)
{
    uint32_t blk = (uint32_t)(h & (MDS_BP_BLOOM_BLOCKS - 1u));
    const uint8_t* b = bloom + (size_t)blk * 64u;
    uint32_t x = (uint32_t)(h >> 32);
    uint32_t delta = (uint32_t)((h * 0x9e3779b97f4a7c15ull) >> 32) | 1u;
    for (int i = 0; i < 4; i++) {
        if ((b[(x >> 3) & 63u] & (uint8_t)(1u << (x & 7u))) == 0u)
            return 0;
        x += delta;
    }
    return 1;
}

// Meta-resident idx.mds SoA routing layout & zero-copy bind
static inline int mds_bp_rt_layout(uint32_t cap_parts, mds_bp_rt_t* out)
{
    if (cap_parts == 0u || cap_parts > (1u << 21))
        return BPT_ERR_CORRUPT;
    size_t cap = (size_t)cap_parts;
    size_t off = sizeof(mds_bp_rt_hdr_t);
    out->off_min = off;
    off += cap * sizeof(uint64_t);
    out->off_max = off;
    off += cap * sizeof(uint64_t);
    out->off_cum = off;
    off += cap * sizeof(uint64_t);
    out->off_aux = off;
    off += cap * sizeof(uint64_t);
    out->off_pids = off;
    off += cap * sizeof(uint32_t);
    off = (off + 63u) & ~(size_t)63u;
    out->off_blooms = off;
    off += cap * MDS_BP_BLOOM_BYTES;
    out->total_bytes = off;
    return BPT_OK;
}

static inline int mds_bp_rt_bind(void* base, size_t rbytes, mds_bp_rt_t* out)
{
    if (__builtin_expect(!base || rbytes < sizeof(mds_bp_rt_hdr_t), 0))
        return BPT_ERR_CORRUPT;
    mds_bp_rt_hdr_t* h = (mds_bp_rt_hdr_t*)base;
    if (__builtin_expect(h->magic != MDS_BPT_RT_MAGIC || h->reserved[0] != 0u || h->reserved[1] != 0u
            || h->num_parts > h->cap_parts || h->mode > (uint32_t)MDS_BPT_XARRAY, 0))
        return BPT_ERR_CORRUPT;
    if (__builtin_expect(mds_bp_rt_layout(h->cap_parts, out) != BPT_OK || out->total_bytes > rbytes, 0))
        return BPT_ERR_CORRUPT;
    uint8_t* p = (uint8_t*)base;
    out->hdr = h;
    out->min_keys = (uint64_t*)(void*)(p + out->off_min);
    out->max_keys = (uint64_t*)(void*)(p + out->off_max);
    out->cum_counts = (uint64_t*)(void*)(p + out->off_cum);
    out->aux_agg = (uint64_t*)(void*)(p + out->off_aux);
    out->part_ids = (uint32_t*)(void*)(p + out->off_pids);
    out->blooms = p + out->off_blooms;
    return BPT_OK;
}

static inline int mds_bp_rt_get(bpt_store_t* st, mds_bp_rt_t* out)
{
    size_t rb = 0u;
    void* base = bpt_store_routing_ptr(st, &rb);
    return mds_bp_rt_bind(base, rb, out);
}

static inline int mds_bp_rt_get_const(const bpt_store_t* st, mds_bp_rt_t* out)
{
    size_t rb = 0u;
    const void* base = bpt_store_routing_ptr_const(st, &rb);
    return mds_bp_rt_bind((void*)(uintptr_t)base, rb, out);
}

static int mds_bp_rt_ensure(bpt_store_t* st, uint32_t min_parts)
{
    mds_bp_rt_t old_rt;
    int rc = mds_bp_rt_get(st, &old_rt);
    if (rc != BPT_OK)
        return rc;
    uint32_t np = old_rt.hdr->num_parts;
    uint32_t old_cap = old_rt.hdr->cap_parts;
    if (old_cap >= min_parts)
        return BPT_OK;
    uint32_t new_cap = old_cap;
    while (new_cap < min_parts) {
        if (new_cap > (1u << 20))
            return BPT_ERR_FULL;
        new_cap <<= 1;
    }
    mds_bp_rt_t nlay;
    rc = mds_bp_rt_layout(new_cap, &nlay);
    if (rc != BPT_OK)
        return rc;
    uint8_t* snap = (uint8_t*)malloc(old_rt.total_bytes);
    if (!snap)
        return BPT_ERR_OOM;
    memcpy(snap, old_rt.hdr, old_rt.total_bytes);
    uint32_t mode = old_rt.hdr->mode;
    rc = bpt_store_routing_resize(st, nlay.total_bytes);
    if (rc != BPT_OK) {
        free(snap);
        return rc;
    }
    mds_bp_rt_t src;
    rc = mds_bp_rt_bind(snap, old_rt.total_bytes, &src);
    if (rc != BPT_OK) {
        free(snap);
        return rc;
    }
    void* nbase = bpt_store_routing_ptr(st, NULL);
    memset(nbase, 0, nlay.total_bytes);
    mds_bp_rt_hdr_t* nh = (mds_bp_rt_hdr_t*)nbase;
    nh->magic = MDS_BPT_RT_MAGIC;
    nh->num_parts = np;
    nh->cap_parts = new_cap;
    nh->mode = mode;
    mds_bp_rt_t dst;
    rc = mds_bp_rt_bind(nbase, nlay.total_bytes, &dst);
    if (rc != BPT_OK) {
        free(snap);
        return rc;
    }
    if (np > 0u) {
        memcpy(dst.min_keys, src.min_keys, (size_t)np * sizeof(uint64_t));
        memcpy(dst.max_keys, src.max_keys, (size_t)np * sizeof(uint64_t));
        memcpy(dst.cum_counts, src.cum_counts, (size_t)np * sizeof(uint64_t));
        memcpy(dst.aux_agg, src.aux_agg, (size_t)np * sizeof(uint64_t));
        memcpy(dst.part_ids, src.part_ids, (size_t)np * sizeof(uint32_t));
        memcpy(dst.blooms, src.blooms, (size_t)np * MDS_BP_BLOOM_BYTES);
    }
    free(snap);
    bpt_store_mark_routing_dirty(st, 0u, dst.total_bytes);
    return BPT_OK;
}

static inline uint32_t mds_bp_expected_mode(uint32_t ds_kind)
{
    if (ds_kind == (uint32_t)BPT_KIND_SORTEDSET)
        return (uint32_t)MDS_BPT_SET;
    if (ds_kind == (uint32_t)BPT_KIND_RANGEMAP)
        return (uint32_t)MDS_BPT_INTERVAL;
    if (ds_kind == (uint32_t)BPT_KIND_XARRAY)
        return (uint32_t)MDS_BPT_XARRAY;
    if (ds_kind == (uint32_t)BPT_KIND_BTREE || ds_kind == (uint32_t)BPT_KIND_SORTEDMAP
        || ds_kind == (uint32_t)BPT_KIND_RANGESET || ds_kind == (uint32_t)BPT_KIND_RBTREE
        || ds_kind == (uint32_t)BPT_KIND_WBTREE || ds_kind == (uint32_t)BPT_KIND_SKIPLIST)
        return (uint32_t)MDS_BPT_KV;
    return UINT32_MAX;
}

static inline void mds_bp_release_val(bpt_store_t* st, bpt_dval_t v)
{
    if (!bpt_dval_is_ref(v))
        return;
    uint32_t bpid = bpt_dval_ref_part(v);
    bpt_dval_release(st, v);
    mds_bpt_smeta_t* sm = mds_bpt_smeta(st);
    if (sm->active_blob_part == bpid) {
        const bpt_part_entry_t* pe = bpt_store_part_entry_const(st, bpid);
        if (!pe || (pe->flags & BPT_PART_FREE) != 0u)
            sm->active_blob_part = BPT_INVALID_ID;
    }
}

static inline int mds_bp_part_valid(const bpt_store_t* st, uint32_t pid, const void* pbase)
{
    uint32_t psize = bpt_store_part_size(st);
    uint32_t total_pages = psize / BPT_PAGE_SIZE;
    uint32_t kind = bpt_store_hdr_const(st)->ds_kind;
    uint32_t sm_mode = mds_bpt_smeta_const(st)->mode;
    const bpt_dpart_hdr_t* dh = mds_bp_dhdr_const(pbase);
    const mds_bp_part_hdr_t* ph = mds_bp_phdr_const(pbase);
    if (__builtin_expect(dh->magic != BPT_DPART_MAGIC || dh->part_id != pid || dh->ds_kind != kind, 0))
        return 0;
    if (__builtin_expect(ph->magic != MDS_BPT_MAGIC || ph->mode > (uint32_t)MDS_BPT_XARRAY
            || ph->mode != sm_mode || ph->flags != 0u || ph->reserved != 0u, 0))
        return 0;
    if (__builtin_expect(ph->dir_pages == 0u || ph->dir_pages >= total_pages
            || ph->max_leaves > total_pages - ph->dir_pages
            || 128ull + (uint64_t)ph->max_leaves * sizeof(mds_bp_leaf_dir_t)
                > (uint64_t)ph->dir_pages * BPT_PAGE_SIZE
            || ph->num_leaves == 0u || ph->num_leaves > ph->max_leaves
            || ph->max_page_used < ph->dir_pages || ph->max_page_used >= total_pages
            || (uint64_t)ph->count > (uint64_t)ph->num_leaves * (uint64_t)mds_bp_leaf_cap(ph->mode), 0))
        return 0;
    return 1;
}

static inline int mds_bp_leaf_valid(const void* pbase, const mds_bp_part_hdr_t* ph, const mds_bp_leaf_dir_t* d)
{
    if (__builtin_expect(d->leaf_page < ph->dir_pages || d->leaf_page > ph->max_page_used
            || d->leaf_page >= ph->dir_pages + ph->max_leaves, 0))
        return 0;
    uint32_t lcap = mds_bp_leaf_cap(ph->mode);
    const mds_bp_leaf_hdr_t* lh = (const mds_bp_leaf_hdr_t*)mds_bp_leaf_ptr_const(pbase, d->leaf_page);
    return d->count <= lcap && lh->magic == MDS_BPT_MAGIC && lh->count == d->count;
}

static void mds_bp_init_part_buf(bpt_store_t* st, uint32_t pid, void* pbase, uint32_t psize, uint32_t mode)
{
    uint32_t total_pages = psize / BPT_PAGE_SIZE;
    uint32_t dpages = mds_bp_dir_pages(psize);
    uint32_t init_used = (dpages + 1u) * BPT_PAGE_SIZE;
    bpt_dpart_hdr_init(mds_bp_dhdr(pbase), pid, (bpt_kind_t)bpt_store_hdr_const(st)->ds_kind, init_used);
    mds_bp_part_hdr_t* ph = mds_bp_phdr(pbase);
    memset(ph, 0, sizeof(*ph));
    ph->magic = MDS_BPT_MAGIC;
    ph->mode = mode;
    ph->count = 0u;
    ph->num_leaves = 1u;
    ph->max_leaves = total_pages - dpages;
    ph->dir_pages = dpages;
    ph->max_page_used = dpages;
    mds_bp_leaf_dir_t* dir = mds_bp_dir(pbase);
    memset(&dir[0], 0, sizeof(dir[0]));
    dir[0].leaf_page = dpages;
    void* leaf0 = mds_bp_leaf_ptr(pbase, dpages);
    memset(leaf0, 0, (mode == (uint32_t)MDS_BPT_XARRAY) ? (MDS_BP_LEAF_HDR_BYTES + MDS_BP_XA_MARKS_BYTES)
                                                        : MDS_BP_LEAF_HDR_BYTES);
    ((mds_bp_leaf_hdr_t*)leaf0)->magic = MDS_BPT_MAGIC;
    bpt_part_set_used(st, pid, init_used);
}

// Contiguous SoA uint64_t binary search (8 keys per cache line!)
static inline uint32_t mds_bp_keys_lb(const uint64_t* keys, uint32_t n, uint64_t target)
{
    uint32_t lo = 0u, hi = n;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (keys[mid] < target)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo;
}

static inline uint32_t mds_bp_find_leaf_slot(const mds_bp_part_hdr_t* ph, const mds_bp_leaf_dir_t* dir, uint64_t key)
{
    uint32_t nl = ph->num_leaves;
    if (nl <= 1u)
        return 0u;
    uint32_t lo = 0u, hi = nl - 1u;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (dir[mid].count > 0u && dir[mid].max_key < key)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo;
}

// Meta-resident SoA partition routing: O(log P) over contiguous max_keys[] (8 keys / cache line!)
static inline uint32_t mds_bp_find_part_rt(const mds_bp_rt_t* rt, uint64_t key)
{
    uint32_t np = rt->hdr->num_parts;
    if (np <= 1u)
        return 0u;
    const uint64_t* maxk = rt->max_keys;
    uint32_t lo = 0u, hi = np - 1u;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (maxk[mid] < key)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo;
}

static void mds_bp_recalc_leaf_dir(void* pbase, uint32_t lslot)
{
    const mds_bp_part_hdr_t* ph = mds_bp_phdr_const(pbase);
    mds_bp_leaf_dir_t* d = &mds_bp_dir(pbase)[lslot];
    void* leaf = mds_bp_leaf_ptr(pbase, d->leaf_page);
    mds_bp_leaf_hdr_t* lh = (mds_bp_leaf_hdr_t*)leaf;
    uint32_t cnt = lh->count;
    d->count = cnt;
    if (cnt == 0u) {
        d->min_key = 0u;
        d->max_key = 0u;
        d->aux_agg = 0u;
        lh->mark_mask = 0u;
        return;
    }
    const uint64_t* keys = mds_bp_leaf_keys_const(leaf, ph->mode);
    d->min_key = keys[0];
    d->max_key = keys[cnt - 1u];
    if (ph->mode == (uint32_t)MDS_BPT_INTERVAL) {
        const uint64_t* aux = mds_bp_leaf_aux_const(leaf);
        uint64_t mh = 0u;
        for (uint32_t i = 0u; i < cnt; i++) {
            if (aux[i] > mh)
                mh = aux[i];
        }
        d->aux_agg = mh;
    } else if (ph->mode == (uint32_t)MDS_BPT_XARRAY) {
        uint64_t mm = mds_bp_xa_leaf_mask(leaf);
        lh->mark_mask = mm;
        d->aux_agg = mm;
    } else {
        d->aux_agg = d->max_key;
    }
}

static void mds_bp_recalc_part_bounds(void* pbase)
{
    mds_bp_part_hdr_t* ph = mds_bp_phdr(pbase);
    const mds_bp_leaf_dir_t* dir = mds_bp_dir_const(pbase);
    uint32_t nl = ph->num_leaves;
    if (nl == 0u || ph->count == 0u) {
        ph->min_key = 0u;
        ph->max_key = 0u;
        ph->aux_agg = 0u;
        return;
    }
    if (ph->mode != (uint32_t)MDS_BPT_INTERVAL && ph->mode != (uint32_t)MDS_BPT_XARRAY
        && dir[0].count > 0u && dir[nl - 1u].count > 0u) {
        ph->min_key = dir[0].min_key;
        ph->max_key = dir[nl - 1u].max_key;
        ph->aux_agg = ph->max_key;
        return;
    }
    uint64_t agg = 0u;
    int first = 1;
    for (uint32_t i = 0u; i < nl; i++) {
        if (dir[i].count == 0u)
            continue;
        if (first) {
            ph->min_key = dir[i].min_key;
            first = 0;
        }
        ph->max_key = dir[i].max_key;
        if (ph->mode == (uint32_t)MDS_BPT_XARRAY)
            agg |= dir[i].aux_agg;
        else if (dir[i].aux_agg > agg)
            agg = dir[i].aux_agg;
    }
    if (first) {
        ph->min_key = 0u;
        ph->max_key = 0u;
    }
    ph->aux_agg = agg;
}

static void mds_bp_sync_part_meta(bpt_store_t* st, mds_bp_rt_t* rt, uint32_t pslot, uint32_t pid,
    void* pbase, uint64_t b64, int set_b64)
{
    const mds_bp_part_hdr_t* ph = mds_bp_phdr_const(pbase);
    uint32_t used = (ph->max_page_used + 1u) * BPT_PAGE_SIZE;
    bpt_dpart_hdr_t* dh = mds_bp_dhdr(pbase);
    dh->item_count = ph->count;
    dh->used_bytes = used;
    dh->key_lo = ph->min_key;
    dh->key_hi = ph->max_key;
    if (set_b64)
        dh->bloom64 = b64;
    bpt_part_entry_t* pe = bpt_store_part_entry(st, pid);
    if (pe) {
        pe->item_count = ph->count;
        pe->used_bytes = used;
        pe->key_lo = ph->min_key;
        pe->key_hi = ph->max_key;
        pe->aux = ph->aux_agg;
        if (set_b64)
            pe->bloom64 = b64;
        pe->flags |= BPT_PART_HAS_BLOOM;
        bpt_store_mark_part_meta_dirty(st, pid);
    }
    if (rt && pslot < rt->hdr->num_parts) {
        if (rt->min_keys[pslot] != ph->min_key) {
            rt->min_keys[pslot] = ph->min_key;
            bpt_store_mark_routing_dirty(st, rt->off_min + (size_t)pslot * sizeof(uint64_t), sizeof(uint64_t));
        }
        if (rt->max_keys[pslot] != ph->max_key) {
            rt->max_keys[pslot] = ph->max_key;
            bpt_store_mark_routing_dirty(st, rt->off_max + (size_t)pslot * sizeof(uint64_t), sizeof(uint64_t));
        }
        if (rt->aux_agg[pslot] != ph->aux_agg) {
            rt->aux_agg[pslot] = ph->aux_agg;
            bpt_store_mark_routing_dirty(st, rt->off_aux + (size_t)pslot * sizeof(uint64_t), sizeof(uint64_t));
        }
    }
}

static uint32_t mds_bp_alloc_leaf_page(const void* pbase)
{
    const mds_bp_part_hdr_t* ph = mds_bp_phdr_const(pbase);
    uint32_t dpages = ph->dir_pages;
    uint32_t max_l = ph->max_leaves;
    const mds_bp_leaf_dir_t* dir = mds_bp_dir_const(pbase);
    // Up to 64 MiB partition -> max_l <= 16255 -> 256 x 64-bit words (2 KiB stack bitset)
    if (max_l <= 16384u) {
        uint64_t used[256];
        uint32_t nw = (max_l + 63u) >> 6;
        memset(used, 0, (size_t)nw * sizeof(uint64_t));
        uint32_t nl = ph->num_leaves;
        for (uint32_t i = 0u; i < nl; i++) {
            uint32_t lp = dir[i].leaf_page;
            if (lp >= dpages && lp - dpages < max_l) {
                uint32_t idx = lp - dpages;
                used[idx >> 6] |= 1ull << (idx & 63u);
            }
        }
        for (uint32_t w = 0u; w < nw; w++) {
            uint64_t inv = ~used[w];
            if (inv != 0u) {
                uint32_t idx = (w << 6) + (uint32_t)__builtin_ctzll(inv);
                if (idx < max_l)
                    return dpages + idx;
            }
        }
        return BPT_INVALID_ID;
    }
    return BPT_INVALID_ID;
}

// Split a full leaf; bias 7/8 left on sequential rightmost append to maximize leaf density and cut splits
static int mds_bp_split_leaf(void* pbase, uint32_t lslot, int seq_append)
{
    mds_bp_part_hdr_t* ph = mds_bp_phdr(pbase);
    if (ph->num_leaves >= ph->max_leaves)
        return BPT_ERR_FULL;
    uint32_t new_page = mds_bp_alloc_leaf_page(pbase);
    if (new_page == BPT_INVALID_ID)
        return BPT_ERR_FULL;

    uint32_t mode = ph->mode;
    mds_bp_leaf_dir_t* dir = mds_bp_dir(pbase);
    void* l0 = mds_bp_leaf_ptr(pbase, dir[lslot].leaf_page);
    void* l1 = mds_bp_leaf_ptr(pbase, new_page);
    mds_bp_leaf_hdr_t* lh0 = (mds_bp_leaf_hdr_t*)l0;
    mds_bp_leaf_hdr_t* lh1 = (mds_bp_leaf_hdr_t*)l1;
    memset(lh1, 0, sizeof(*lh1));
    lh1->magic = MDS_BPT_MAGIC;

    uint32_t cnt0 = lh0->count;
    uint32_t left_n = (seq_append && cnt0 >= 16u) ? (cnt0 - (cnt0 >> 3)) : (cnt0 / 2u);
    uint32_t right_n = cnt0 - left_n;
    uint64_t* k0 = mds_bp_leaf_keys(l0, mode);
    uint64_t* k1 = mds_bp_leaf_keys(l1, mode);
    memcpy(k1, k0 + left_n, (size_t)right_n * sizeof(uint64_t));

    if (mode != (uint32_t)MDS_BPT_SET) {
        bpt_dval_t* v0 = mds_bp_leaf_vals(l0, mode);
        bpt_dval_t* v1 = mds_bp_leaf_vals(l1, mode);
        memcpy(v1, v0 + left_n, (size_t)right_n * sizeof(bpt_dval_t));
    }
    if (mode == (uint32_t)MDS_BPT_INTERVAL) {
        uint64_t* a0 = mds_bp_leaf_aux(l0);
        uint64_t* a1 = mds_bp_leaf_aux(l1);
        memcpy(a1, a0 + left_n, (size_t)right_n * sizeof(uint64_t));
    } else if (mode == (uint32_t)MDS_BPT_XARRAY) {
        memset((uint8_t*)l1 + MDS_BP_LEAF_HDR_BYTES, 0, MDS_BP_XA_MARKS_BYTES);
        for (uint32_t m = 0u; m < 3u; m++) {
            uint64_t* bm0 = mds_bp_xa_bm(l0, m);
            uint64_t* bm1 = mds_bp_xa_bm(l1, m);
            for (uint32_t i = 0u; i < right_n; i++) {
                if (mds_bp_bm192_get(bm0, left_n + i))
                    mds_bp_bm192_set(bm1, i, 1);
                mds_bp_bm192_set(bm0, left_n + i, 0);
            }
        }
    }

    lh0->count = left_n;
    lh1->count = right_n;
    if (new_page > ph->max_page_used)
        ph->max_page_used = new_page;

    if (lslot + 1u < ph->num_leaves) {
        memmove(&dir[lslot + 2u], &dir[lslot + 1u],
            (size_t)(ph->num_leaves - lslot - 1u) * sizeof(mds_bp_leaf_dir_t));
    }
    ph->num_leaves++;
    memset(&dir[lslot + 1u], 0, sizeof(dir[lslot + 1u]));
    dir[lslot + 1u].leaf_page = new_page;
    mds_bp_recalc_leaf_dir(pbase, lslot);
    mds_bp_recalc_leaf_dir(pbase, lslot + 1u);
    return BPT_OK;
}

static int mds_bp_rebuild_part_bloom(const void* pbase, uint8_t* bloom, uint64_t* out_b64)
{
    memset(bloom, 0, MDS_BP_BLOOM_BYTES);
    uint64_t b64 = 0u;
    const mds_bp_part_hdr_t* ph = mds_bp_phdr_const(pbase);
    const mds_bp_leaf_dir_t* dir = mds_bp_dir_const(pbase);
    uint32_t mode = ph->mode;
    uint32_t nl = ph->num_leaves;
    for (uint32_t l = 0u; l < nl; l++) {
        if (!mds_bp_leaf_valid(pbase, ph, &dir[l]))
            return BPT_ERR_CORRUPT;
        uint32_t cnt = dir[l].count;
        if (cnt == 0u)
            continue;
        const uint64_t* keys = mds_bp_leaf_keys_const(mds_bp_leaf_ptr_const(pbase, dir[l].leaf_page), mode);
        for (uint32_t i = 0u; i < cnt; i++) {
            uint64_t h = bpt_mix64(keys[i]);
            (void)mds_bp_bloom_add(bloom, h, NULL);
            b64 |= bpt_bloom64_mask(h);
        }
    }
    *out_b64 = b64;
    return BPT_OK;
}

// Write packed sorted entries [0..n) sequentially into an initialized partition buffer
static void mds_bp_populate_part(bpt_store_t* st, uint32_t pid, void* pt, uint32_t psize, uint32_t mode,
    const uint64_t* keys, const bpt_dval_t* vals, const uint64_t* aux, uint32_t n)
{
    mds_bp_init_part_buf(st, pid, pt, psize, mode);
    mds_bp_part_hdr_t* ph = mds_bp_phdr(pt);
    mds_bp_leaf_dir_t* dir = mds_bp_dir(pt);
    uint32_t dpages = ph->dir_pages;
    uint32_t lcap = mds_bp_leaf_cap(mode);
    ph->count = n;
    uint32_t rem = n;
    uint32_t off = 0u;
    uint32_t li = 0u;
    while (rem > 0u) {
        uint32_t take = rem > lcap ? lcap : rem;
        uint32_t page = dpages + li;
        dir[li].leaf_page = page;
        void* leaf = mds_bp_leaf_ptr(pt, page);
        mds_bp_leaf_hdr_t* lh = (mds_bp_leaf_hdr_t*)leaf;
        memset(lh, 0, sizeof(*lh));
        lh->magic = MDS_BPT_MAGIC;
        lh->count = take;
        memcpy(mds_bp_leaf_keys(leaf, mode), keys + off, (size_t)take * sizeof(uint64_t));
        if (mode != (uint32_t)MDS_BPT_SET && vals)
            memcpy(mds_bp_leaf_vals(leaf, mode), vals + off, (size_t)take * sizeof(bpt_dval_t));
        if (mode == (uint32_t)MDS_BPT_INTERVAL && aux) {
            memcpy(mds_bp_leaf_aux(leaf), aux + off, (size_t)take * sizeof(uint64_t));
        } else if (mode == (uint32_t)MDS_BPT_XARRAY) {
            memset((uint8_t*)leaf + MDS_BP_LEAF_HDR_BYTES, 0, MDS_BP_XA_MARKS_BYTES);
            if (aux) {
                for (uint32_t k = 0u; k < take; k++) {
                    uint64_t mk = aux[off + k];
                    if (mk != 0u) {
                        for (uint32_t m = 0u; m < 3u; m++) {
                            if (mk & (1ull << m))
                                mds_bp_bm192_set(mds_bp_xa_bm(leaf, m), k, 1);
                        }
                    }
                }
            }
        }
        if (page > ph->max_page_used)
            ph->max_page_used = page;
        mds_bp_recalc_leaf_dir(pt, li);
        li++;
        off += take;
        rem -= take;
    }
    ph->num_leaves = li ? li : 1u;
    mds_bp_recalc_part_bounds(pt);
    bpt_part_set_used(st, pid, (ph->max_page_used + 1u) * BPT_PAGE_SIZE);
}

// Extract all entries of a partition into contiguous caller arrays (validates leaf headers)
static int mds_bp_extract_part(const bpt_store_t* st, uint32_t pid, const void* pbase,
    uint64_t* out_keys, bpt_dval_t* out_vals, uint64_t* out_aux, uint32_t cap, uint32_t* out_n)
{
    if (!mds_bp_part_valid(st, pid, pbase))
        return BPT_ERR_CORRUPT;
    const mds_bp_part_hdr_t* ph = mds_bp_phdr_const(pbase);
    const mds_bp_leaf_dir_t* dir = mds_bp_dir_const(pbase);
    uint32_t mode = ph->mode;
    uint32_t nl = ph->num_leaves;
    uint32_t pos = 0u;
    for (uint32_t i = 0u; i < nl; i++) {
        if (!mds_bp_leaf_valid(pbase, ph, &dir[i]))
            return BPT_ERR_CORRUPT;
        const void* leaf = mds_bp_leaf_ptr_const(pbase, dir[i].leaf_page);
        uint32_t c = dir[i].count;
        if (c == 0u)
            continue;
        if (c > cap - pos)
            return BPT_ERR_CORRUPT;
        memcpy(out_keys + pos, mds_bp_leaf_keys_const(leaf, mode), (size_t)c * sizeof(uint64_t));
        if (mode != (uint32_t)MDS_BPT_SET && out_vals)
            memcpy(out_vals + pos, mds_bp_leaf_vals_const(leaf, mode), (size_t)c * sizeof(bpt_dval_t));
        if (mode == (uint32_t)MDS_BPT_INTERVAL && out_aux) {
            memcpy(out_aux + pos, mds_bp_leaf_aux_const(leaf), (size_t)c * sizeof(uint64_t));
        } else if (mode == (uint32_t)MDS_BPT_XARRAY && out_aux) {
            for (uint32_t k = 0u; k < c; k++)
                out_aux[pos + k] = mds_bp_xa_get_3bits(leaf, k);
        }
        pos += c;
    }
    if (pos != ph->count)
        return BPT_ERR_CORRUPT;
    *out_n = pos;
    return BPT_OK;
}

// Split one full partition into two sorted partitions (7/8 left on sequential append) and update idx.mds routing
static int mds_bpt_split_part(bpt_store_t* st, uint32_t part_slot, int seq_append)
{
    uint32_t psize = bpt_store_part_size(st);
    mds_bp_rt_t rt;
    int rc = mds_bp_rt_get_const(st, &rt);
    if (rc != BPT_OK || part_slot >= rt.hdr->num_parts)
        return BPT_ERR_CORRUPT;
    uint32_t old_np = rt.hdr->num_parts;
    uint32_t pid0 = rt.part_ids[part_slot];

    // Reserve routing capacity BEFORE allocating or mutating p0
    rc = mds_bp_rt_ensure(st, old_np + 1u);
    if (rc != BPT_OK)
        return rc;

    void* p0 = NULL;
    rc = bpt_part_acquire_rw(st, pid0, &p0);
    if (rc != BPT_OK)
        return rc;
    if (!mds_bp_part_valid(st, pid0, p0)) {
        bpt_part_release_rw(st, pid0, 0);
        return BPT_ERR_CORRUPT;
    }

    const mds_bp_part_hdr_t* ph0 = mds_bp_phdr_const(p0);
    uint32_t mode = ph0->mode;
    uint32_t total_items = ph0->count;
    size_t alloc_n = total_items ? (size_t)total_items : 1u;
    // Scratch arrays overwritten in full by mds_bp_extract_part and freed before return
    uint64_t* all_keys = (uint64_t*)malloc(alloc_n * sizeof(uint64_t));
    bpt_dval_t* all_vals = (mode != (uint32_t)MDS_BPT_SET) ? (bpt_dval_t*)malloc(alloc_n * sizeof(bpt_dval_t)) : NULL;
    uint64_t* all_aux = (mode == (uint32_t)MDS_BPT_INTERVAL || mode == (uint32_t)MDS_BPT_XARRAY)
        ? (uint64_t*)malloc(alloc_n * sizeof(uint64_t)) : NULL;
    if (!all_keys || (mode != (uint32_t)MDS_BPT_SET && !all_vals)
        || ((mode == (uint32_t)MDS_BPT_INTERVAL || mode == (uint32_t)MDS_BPT_XARRAY) && !all_aux)) {
        free(all_keys);
        free(all_vals);
        free(all_aux);
        bpt_part_release_rw(st, pid0, 0);
        return BPT_ERR_OOM;
    }

    uint32_t pos = 0u;
    rc = mds_bp_extract_part(st, pid0, p0, all_keys, all_vals, all_aux, total_items, &pos);
    if (rc != BPT_OK || pos < 2u) {
        free(all_keys);
        free(all_vals);
        free(all_aux);
        bpt_part_release_rw(st, pid0, 0);
        return rc != BPT_OK ? rc : BPT_ERR_CORRUPT;
    }

    uint32_t pid1 = BPT_INVALID_ID;
    rc = bpt_part_alloc(st, BPT_PART_ACTIVE | BPT_PART_HAS_BLOOM, &pid1);
    if (rc != BPT_OK) {
        free(all_keys);
        free(all_vals);
        free(all_aux);
        bpt_part_release_rw(st, pid0, 0);
        return rc;
    }
    void* p1 = NULL;
    rc = bpt_part_acquire_rw(st, pid1, &p1);
    if (rc != BPT_OK) {
        free(all_keys);
        free(all_vals);
        free(all_aux);
        (void)bpt_part_free(st, pid1);
        bpt_part_release_rw(st, pid0, 0);
        return rc;
    }

    rc = mds_bp_rt_get(st, &rt);
    if (rc != BPT_OK || part_slot >= rt.hdr->num_parts || rt.hdr->num_parts != old_np) {
        free(all_keys);
        free(all_vals);
        free(all_aux);
        bpt_part_release_rw(st, pid1, 0);
        (void)bpt_part_free(st, pid1);
        bpt_part_release_rw(st, pid0, 0);
        return rc != BPT_OK ? rc : BPT_ERR_CORRUPT;
    }

    uint32_t left_n = (seq_append && pos >= 16u) ? (pos - (pos >> 3)) : (pos / 2u);
    uint32_t right_n = pos - left_n;
    mds_bp_populate_part(st, pid0, p0, psize, mode, all_keys, all_vals, all_aux, left_n);
    mds_bp_populate_part(st, pid1, p1, psize, mode, all_keys + left_n,
        all_vals ? all_vals + left_n : NULL, all_aux ? all_aux + left_n : NULL, right_n);
    free(all_keys);
    free(all_vals);
    free(all_aux);

    if (part_slot + 1u < old_np) {
        size_t mv = (size_t)(old_np - part_slot - 1u);
        memmove(&rt.min_keys[part_slot + 2u], &rt.min_keys[part_slot + 1u], mv * sizeof(uint64_t));
        memmove(&rt.max_keys[part_slot + 2u], &rt.max_keys[part_slot + 1u], mv * sizeof(uint64_t));
        memmove(&rt.cum_counts[part_slot + 2u], &rt.cum_counts[part_slot + 1u], mv * sizeof(uint64_t));
        memmove(&rt.aux_agg[part_slot + 2u], &rt.aux_agg[part_slot + 1u], mv * sizeof(uint64_t));
        memmove(&rt.part_ids[part_slot + 2u], &rt.part_ids[part_slot + 1u], mv * sizeof(uint32_t));
        memmove(rt.blooms + (size_t)(part_slot + 2u) * MDS_BP_BLOOM_BYTES,
            rt.blooms + (size_t)(part_slot + 1u) * MDS_BP_BLOOM_BYTES, mv * MDS_BP_BLOOM_BYTES);
    }
    uint32_t new_np = old_np + 1u;
    rt.hdr->num_parts = new_np;
    rt.part_ids[part_slot + 1u] = pid1;
    uint64_t prev_c = part_slot ? rt.cum_counts[part_slot - 1u] : 0u;
    rt.cum_counts[part_slot] = prev_c + left_n;
    rt.cum_counts[part_slot + 1u] = prev_c + left_n + right_n;

    uint64_t b64_0 = 0u, b64_1 = 0u;
    (void)mds_bp_rebuild_part_bloom(p0, rt.blooms + (size_t)part_slot * MDS_BP_BLOOM_BYTES, &b64_0);
    (void)mds_bp_rebuild_part_bloom(p1, rt.blooms + (size_t)(part_slot + 1u) * MDS_BP_BLOOM_BYTES, &b64_1);

    mds_bpt_smeta(st)->num_parts = new_np;
    mds_bp_sync_part_meta(st, &rt, part_slot, pid0, p0, b64_0, 1);
    mds_bp_sync_part_meta(st, &rt, part_slot + 1u, pid1, p1, b64_1, 1);
    bpt_store_mark_routing_dirty(st, 0u, rt.total_bytes);
    bpt_store_mark_meta_dirty(st);

    bpt_part_release_rw(st, pid1, 1);
    bpt_part_release_rw(st, pid0, 1);
    return BPT_OK;
}

int mds_bpt_init(bpt_store_t* st, mds_bpt_mode_t mode)
{
    if (!st || (uint32_t)mode > (uint32_t)MDS_BPT_XARRAY)
        return BPT_ERR_INVALID;
    mds_bpt_smeta_t* sm = mds_bpt_smeta(st);
    if (sm->magic == MDS_BPT_MAGIC)
        return BPT_OK;
    if (bpt_store_is_readonly(st))
        return BPT_ERR_RDONLY;

    uint32_t pid = BPT_INVALID_ID;
    int rc = bpt_part_alloc(st, BPT_PART_ACTIVE | BPT_PART_HAS_BLOOM, &pid);
    if (rc != BPT_OK)
        return rc;
    void* p0 = NULL;
    rc = bpt_part_acquire_rw(st, pid, &p0);
    if (rc != BPT_OK) {
        (void)bpt_part_free(st, pid);
        return rc;
    }
    mds_bp_init_part_buf(st, pid, p0, bpt_store_part_size(st), (uint32_t)mode);
    bpt_part_release_rw(st, pid, 1);

    mds_bp_rt_t lay;
    rc = mds_bp_rt_layout(4u, &lay);
    if (rc != BPT_OK) {
        (void)bpt_part_free(st, pid);
        return rc;
    }
    rc = bpt_store_routing_resize(st, lay.total_bytes);
    if (rc != BPT_OK) {
        (void)bpt_part_free(st, pid);
        return rc;
    }
    void* rbase = bpt_store_routing_ptr(st, NULL);
    memset(rbase, 0, lay.total_bytes);
    mds_bp_rt_hdr_t* rh = (mds_bp_rt_hdr_t*)rbase;
    rh->magic = MDS_BPT_RT_MAGIC;
    rh->num_parts = 1u;
    rh->cap_parts = 4u;
    rh->mode = (uint32_t)mode;

    mds_bp_rt_t rt;
    rc = mds_bp_rt_bind(rbase, lay.total_bytes, &rt);
    if (rc != BPT_OK) {
        (void)bpt_part_free(st, pid);
        return rc;
    }
    rt.part_ids[0] = pid;
    bpt_store_mark_routing_dirty(st, 0u, lay.total_bytes);

    sm = mds_bpt_smeta(st);
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_BPT_MAGIC;
    sm->mode = (uint32_t)mode;
    sm->size = 0u;
    sm->num_parts = 1u;
    sm->active_blob_part = BPT_INVALID_ID;
    bpt_store_mark_meta_dirty(st);
    return BPT_OK;
}

int mds_bpt_validate_open(const bpt_store_t* st)
{
    if (!st)
        return BPT_ERR_CORRUPT;
    const mds_bpt_smeta_t* sm = mds_bpt_smeta_const(st);
    uint32_t exp_mode = mds_bp_expected_mode(bpt_store_hdr_const(st)->ds_kind);
    if (sm->magic != MDS_BPT_MAGIC || exp_mode > (uint32_t)MDS_BPT_XARRAY
        || sm->mode != exp_mode || sm->num_parts == 0u)
        return BPT_ERR_CORRUPT;
    mds_bp_rt_t rt;
    if (mds_bp_rt_get_const(st, &rt) != BPT_OK)
        return BPT_ERR_CORRUPT;
    if (rt.hdr->num_parts != sm->num_parts || rt.hdr->mode != sm->mode)
        return BPT_ERR_CORRUPT;
    uint32_t pcnt = bpt_store_part_count(st);
    if (sm->active_blob_part != BPT_INVALID_ID && sm->active_blob_part >= pcnt)
        return BPT_ERR_CORRUPT;
    uint8_t* seen = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
    if (pcnt && !seen)
        return BPT_ERR_OOM;
    uint64_t prev_cum = 0u;
    uint64_t first_k = 0u;
    uint64_t prev_max = 0u;
    int prev_nonempty = 0;
    uint32_t np = sm->num_parts;
    for (uint32_t i = 0u; i < np; i++) {
        uint32_t pid = rt.part_ids[i];
        if (pid >= pcnt || seen[pid] || pid == sm->active_blob_part) {
            free(seen);
            return BPT_ERR_CORRUPT;
        }
        seen[pid] = 1u;
        const bpt_part_entry_t* pe = bpt_store_part_entry_const(st, pid);
        if (!pe || (pe->flags & BPT_PART_FREE) != 0u) {
            free(seen);
            return BPT_ERR_CORRUPT;
        }
        if (np > 1u && pe->item_count == 0u) {
            free(seen);
            return BPT_ERR_CORRUPT;
        }
        if (rt.cum_counts[i] < prev_cum || rt.cum_counts[i] - prev_cum != (uint64_t)pe->item_count
            || pe->key_lo != rt.min_keys[i] || pe->key_hi != rt.max_keys[i] || pe->aux != rt.aux_agg[i]) {
            free(seen);
            return BPT_ERR_CORRUPT;
        }
        prev_cum = rt.cum_counts[i];
        if (pe->item_count > 0u) {
            if (rt.min_keys[i] > rt.max_keys[i]) {
                free(seen);
                return BPT_ERR_CORRUPT;
            }
            if (!prev_nonempty)
                first_k = rt.min_keys[i];
            else if (prev_max >= rt.min_keys[i]) {
                free(seen);
                return BPT_ERR_CORRUPT;
            }
            if (sm->mode == (uint32_t)MDS_BPT_XARRAY && (rt.aux_agg[i] & ~7ull) != 0u) {
                free(seen);
                return BPT_ERR_CORRUPT;
            }
            prev_max = rt.max_keys[i];
            prev_nonempty = 1;
        } else {
            if (rt.min_keys[i] != 0u || rt.max_keys[i] != 0u || rt.aux_agg[i] != 0u) {
                free(seen);
                return BPT_ERR_CORRUPT;
            }
        }
    }
    free(seen);
    if (prev_cum != sm->size)
        return BPT_ERR_CORRUPT;
    if (sm->size == 0u) {
        if (sm->first_key != 0u || sm->last_key != 0u)
            return BPT_ERR_CORRUPT;
    } else if (!prev_nonempty || sm->first_key != first_k || sm->last_key != prev_max) {
        return BPT_ERR_CORRUPT;
    }
    return BPT_OK;
}

uint64_t mds_bpt_size(const bpt_store_t* st)
{
    return st ? mds_bpt_smeta_const(st)->size : 0u;
}

uint32_t* mds_bpt_blob_part_ptr(bpt_store_t* st)
{
    return &mds_bpt_smeta(st)->active_blob_part;
}

int mds_bpt_get(bpt_store_t* st, uint64_t key, bpt_dval_t* out_val, uint64_t* out_hi, int* out_found)
{
    if (!st || !out_found)
        return BPT_ERR_INVALID;
    *out_found = 0;
    const mds_bpt_smeta_t* sm = mds_bpt_smeta_const(st);
    if (sm->size == 0u || sm->num_parts == 0u)
        return BPT_OK;

    mds_bp_rt_t rt;
    int rc = mds_bp_rt_get_const(st, &rt);
    if (rc != BPT_OK)
        return rc;
    uint32_t pslot = mds_bp_find_part_rt(&rt, key);
    uint64_t prev_c = pslot ? rt.cum_counts[pslot - 1u] : 0u;
    if (rt.cum_counts[pslot] == prev_c || key < rt.min_keys[pslot] || key > rt.max_keys[pslot])
        return BPT_OK;

    // 1-cache-line 2 KiB Split-Block Bloom skip -> 0 data touches on ~96% of absent keys!
    uint64_t kh = bpt_mix64(key);
    if (!mds_bp_bloom_may(rt.blooms + (size_t)pslot * MDS_BP_BLOOM_BYTES, kh))
        return BPT_OK;

    uint32_t pid = rt.part_ids[pslot];
    const void* pbase = NULL;
    rc = bpt_part_acquire_ro(st, pid, &pbase);
    if (rc != BPT_OK)
        return rc;
    if (!mds_bp_part_valid(st, pid, pbase)) {
        bpt_part_release_ro(st, pid);
        return BPT_ERR_CORRUPT;
    }
    const mds_bp_part_hdr_t* ph = mds_bp_phdr_const(pbase);
    const mds_bp_leaf_dir_t* dir = mds_bp_dir_const(pbase);
    uint32_t lslot = mds_bp_find_leaf_slot(ph, dir, key);
    if (!mds_bp_leaf_valid(pbase, ph, &dir[lslot])) {
        bpt_part_release_ro(st, pid);
        return BPT_ERR_CORRUPT;
    }
    const void* leaf = mds_bp_leaf_ptr_const(pbase, dir[lslot].leaf_page);
    uint32_t mode = ph->mode;
    uint32_t lcnt = dir[lslot].count;
    const uint64_t* keys = mds_bp_leaf_keys_const(leaf, mode);
    uint32_t idx = mds_bp_keys_lb(keys, lcnt, key);
    if (idx < lcnt && keys[idx] == key) {
        *out_found = 1;
        if (mode != (uint32_t)MDS_BPT_SET && out_val)
            *out_val = mds_bp_leaf_vals_const(leaf, mode)[idx];
        if (out_hi) {
            if (mode == (uint32_t)MDS_BPT_INTERVAL)
                *out_hi = mds_bp_leaf_aux_const(leaf)[idx];
            else if (mode == (uint32_t)MDS_BPT_XARRAY)
                *out_hi = mds_bp_xa_get_3bits(leaf, idx);
            else
                *out_hi = 0u;
        }
    }
    bpt_part_release_ro(st, pid);
    return BPT_OK;
}

int mds_bpt_set(bpt_store_t* st, uint64_t key, bpt_dval_t val, uint64_t aux_hi, int* out_replaced)
{
    if (!st)
        return BPT_ERR_INVALID;
    if (bpt_store_is_readonly(st))
        return BPT_ERR_RDONLY;
    if (out_replaced)
        *out_replaced = 0;
    const mds_bpt_smeta_t* sm0 = mds_bpt_smeta_const(st);
    if (sm0->magic != MDS_BPT_MAGIC || sm0->num_parts == 0u)
        return BPT_ERR_CORRUPT;

    for (int attempt = 0; attempt < 8; attempt++) {
        mds_bp_rt_t rt;
        int rc = mds_bp_rt_get(st, &rt);
        if (rc != BPT_OK)
            return rc;
        uint32_t pslot = mds_bp_find_part_rt(&rt, key);
        uint32_t pid = rt.part_ids[pslot];

        void* pbase = NULL;
        rc = bpt_part_acquire_rw(st, pid, &pbase);
        if (rc != BPT_OK)
            return rc;
        if (!mds_bp_part_valid(st, pid, pbase)) {
            bpt_part_release_rw(st, pid, 0);
            return BPT_ERR_CORRUPT;
        }

        mds_bp_part_hdr_t* ph = mds_bp_phdr(pbase);
        mds_bp_leaf_dir_t* dir = mds_bp_dir(pbase);
        uint32_t mode = ph->mode;
        uint32_t lslot = mds_bp_find_leaf_slot(ph, dir, key);
        if (!mds_bp_leaf_valid(pbase, ph, &dir[lslot])) {
            bpt_part_release_rw(st, pid, 0);
            return BPT_ERR_CORRUPT;
        }
        void* leaf = mds_bp_leaf_ptr(pbase, dir[lslot].leaf_page);
        mds_bp_leaf_hdr_t* lh = (mds_bp_leaf_hdr_t*)leaf;
        uint64_t* keys = mds_bp_leaf_keys(leaf, mode);
        uint32_t lcnt = lh->count;
        uint32_t idx = mds_bp_keys_lb(keys, lcnt, key);

        // Update existing key with store-elision
        if (idx < lcnt && keys[idx] == key) {
            if (out_replaced)
                *out_replaced = 1;
            if (mode == (uint32_t)MDS_BPT_SET) {
                bpt_part_release_rw(st, pid, 0);
                return BPT_OK;
            }
            bpt_dval_t* vals = mds_bp_leaf_vals(leaf, mode);
            int same_val = (!bpt_dval_is_ref(vals[idx]) && !bpt_dval_is_ref(val))
                ? (vals[idx].lo == val.lo && vals[idx].hi == val.hi)
                : bpt_dval_eq(st, vals[idx], val);
            int same_aux = 1;
            if (mode == (uint32_t)MDS_BPT_INTERVAL) {
                same_aux = (mds_bp_leaf_aux(leaf)[idx] == aux_hi);
            } else if (mode == (uint32_t)MDS_BPT_XARRAY && aux_hi != MDS_BPT_KEEP_MARKS) {
                same_aux = (mds_bp_xa_get_3bits(leaf, idx) == (aux_hi & 7ull));
            }
            if (same_aux && same_val) {
                int rel_new = (bpt_dval_is_ref(val) && (val.lo != vals[idx].lo || val.hi != vals[idx].hi));
                bpt_part_release_rw(st, pid, 0);
                if (rel_new)
                    mds_bp_release_val(st, val);
                return BPT_OK;
            }
            bpt_dval_t old_val = vals[idx];
            vals[idx] = val;
            if (mode == (uint32_t)MDS_BPT_INTERVAL && !same_aux) {
                mds_bp_leaf_aux(leaf)[idx] = aux_hi;
                mds_bp_recalc_leaf_dir(pbase, lslot);
                mds_bp_recalc_part_bounds(pbase);
                mds_bp_sync_part_meta(st, &rt, pslot, pid, pbase, 0u, 0);
            } else if (mode == (uint32_t)MDS_BPT_XARRAY && aux_hi != MDS_BPT_KEEP_MARKS && !same_aux) {
                for (uint32_t m = 0u; m < 3u; m++)
                    mds_bp_bm192_set(mds_bp_xa_bm(leaf, m), idx, (aux_hi & (1ull << m)) != 0u);
                mds_bp_recalc_leaf_dir(pbase, lslot);
                mds_bp_recalc_part_bounds(pbase);
                mds_bp_sync_part_meta(st, &rt, pslot, pid, pbase, 0u, 0);
            }
            bpt_part_release_rw(st, pid, 1);
            if (bpt_dval_is_ref(old_val) && (old_val.lo != val.lo || old_val.hi != val.hi))
                mds_bp_release_val(st, old_val);
            return BPT_OK;
        }

        // Split leaf if full; bias split right on monotonic tail appends to keep leaves/partitions ~88% full
        uint32_t lcap = mds_bp_leaf_cap(mode);
        uint32_t prev_max_pg = ph->max_page_used;
        if (lcnt >= lcap) {
            int seq_leaf = (lslot + 1u == ph->num_leaves && idx == lcnt);
            int seq_part = seq_leaf && (pslot + 1u == rt.hdr->num_parts);
            rc = mds_bp_split_leaf(pbase, lslot, seq_leaf);
            if (rc == BPT_ERR_FULL) {
                bpt_part_release_rw(st, pid, 0);
                rc = mds_bpt_split_part(st, pslot, seq_part);
                if (rc != BPT_OK)
                    return rc;
                continue;
            }
            if (rc != BPT_OK) {
                bpt_part_release_rw(st, pid, 0);
                return rc;
            }
            if (lslot + 1u < ph->num_leaves && key > dir[lslot].max_key)
                lslot++;
            if (!mds_bp_leaf_valid(pbase, ph, &dir[lslot])) {
                bpt_part_release_rw(st, pid, 1);
                return BPT_ERR_CORRUPT;
            }
            leaf = mds_bp_leaf_ptr(pbase, dir[lslot].leaf_page);
            lh = (mds_bp_leaf_hdr_t*)leaf;
            keys = mds_bp_leaf_keys(leaf, mode);
            lcnt = lh->count;
            if (lcnt >= lcap) {
                bpt_part_release_rw(st, pid, 1);
                return BPT_ERR_CORRUPT;
            }
            idx = mds_bp_keys_lb(keys, lcnt, key);
        }

        if (idx < lcnt)
            memmove(&keys[idx + 1u], &keys[idx], (size_t)(lcnt - idx) * sizeof(uint64_t));
        keys[idx] = key;
        if (mode != (uint32_t)MDS_BPT_SET) {
            bpt_dval_t* vals = mds_bp_leaf_vals(leaf, mode);
            if (idx < lcnt)
                memmove(&vals[idx + 1u], &vals[idx], (size_t)(lcnt - idx) * sizeof(bpt_dval_t));
            vals[idx] = val;
        }
        uint64_t ins_aux = 0u;
        if (mode == (uint32_t)MDS_BPT_INTERVAL) {
            uint64_t* aux = mds_bp_leaf_aux(leaf);
            if (idx < lcnt)
                memmove(&aux[idx + 1u], &aux[idx], (size_t)(lcnt - idx) * sizeof(uint64_t));
            aux[idx] = aux_hi;
            ins_aux = aux_hi;
        } else if (mode == (uint32_t)MDS_BPT_XARRAY) {
            uint64_t mk = (aux_hi == MDS_BPT_KEEP_MARKS) ? 0u : (aux_hi & 7ull);
            for (uint32_t m = 0u; m < 3u; m++)
                mds_bp_bm192_insert(mds_bp_xa_bm(leaf, m), idx, (mk & (1ull << m)) != 0u);
            ins_aux = mk;
        }

        // O(1) incremental leaf dir + partition bounds update (zero O(L) scans on insert!)
        lh->count = lcnt + 1u;
        ph->count++;
        mds_bp_leaf_dir_t* ld = &dir[lslot];
        ld->count = lcnt + 1u;
        if (lcnt == 0u) {
            ld->min_key = key;
            ld->max_key = key;
            ld->aux_agg = (mode == (uint32_t)MDS_BPT_INTERVAL || mode == (uint32_t)MDS_BPT_XARRAY) ? ins_aux : key;
            if (mode == (uint32_t)MDS_BPT_XARRAY)
                lh->mark_mask = ins_aux;
        } else {
            if (idx == 0u)
                ld->min_key = key;
            if (idx == lcnt) {
                ld->max_key = key;
                if (mode != (uint32_t)MDS_BPT_INTERVAL && mode != (uint32_t)MDS_BPT_XARRAY)
                    ld->aux_agg = key;
            }
            if (mode == (uint32_t)MDS_BPT_INTERVAL) {
                if (ins_aux > ld->aux_agg)
                    ld->aux_agg = ins_aux;
            } else if (mode == (uint32_t)MDS_BPT_XARRAY && ins_aux != 0u) {
                lh->mark_mask |= ins_aux;
                ld->aux_agg = lh->mark_mask;
            }
        }
        if (ph->count == 1u) {
            ph->min_key = key;
            ph->max_key = key;
            ph->aux_agg = ld->aux_agg;
        } else {
            if (key < ph->min_key)
                ph->min_key = key;
            if (key > ph->max_key)
                ph->max_key = key;
            if (mode == (uint32_t)MDS_BPT_INTERVAL) {
                if (ins_aux > ph->aux_agg)
                    ph->aux_agg = ins_aux;
            } else if (mode == (uint32_t)MDS_BPT_XARRAY) {
                ph->aux_agg |= ins_aux;
            } else {
                ph->aux_agg = ph->max_key;
            }
        }

        uint64_t kh = bpt_mix64(key);
        bpt_dpart_hdr_t* dh = mds_bp_dhdr(pbase);
        uint64_t b64 = dh->bloom64 | bpt_bloom64_mask(kh);
        uint32_t used = (ph->max_page_used + 1u) * BPT_PAGE_SIZE;
        dh->item_count = ph->count;
        dh->used_bytes = used;
        dh->key_lo = ph->min_key;
        dh->key_hi = ph->max_key;
        dh->bloom64 = b64;
        if (ph->max_page_used != prev_max_pg)
            bpt_part_set_used(st, pid, used);

        int is_disk = bpt_store_is_disk(st);
        bpt_part_entry_t* pe = bpt_store_part_entry(st, pid);
        if (pe) {
            pe->item_count = ph->count;
            pe->used_bytes = used;
            pe->key_lo = ph->min_key;
            pe->key_hi = ph->max_key;
            pe->aux = ph->aux_agg;
            pe->bloom64 = b64;
            pe->flags |= BPT_PART_HAS_BLOOM;
            if (is_disk)
                bpt_store_mark_part_meta_dirty(st, pid);
        }
        // Coalesce contiguous min/max/cum/aux routing dirty updates into one range mark on disk stores
        uint32_t np = rt.hdr->num_parts;
        size_t rt_lo = rt.off_cum + (size_t)pslot * sizeof(uint64_t);
        size_t rt_hi = rt.off_cum + (size_t)np * sizeof(uint64_t);
        if (rt.min_keys[pslot] != ph->min_key) {
            rt.min_keys[pslot] = ph->min_key;
            size_t o = rt.off_min + (size_t)pslot * sizeof(uint64_t);
            if (o < rt_lo)
                rt_lo = o;
        }
        if (rt.max_keys[pslot] != ph->max_key) {
            rt.max_keys[pslot] = ph->max_key;
            size_t o = rt.off_max + (size_t)pslot * sizeof(uint64_t);
            if (o < rt_lo)
                rt_lo = o;
        }
        if (rt.aux_agg[pslot] != ph->aux_agg) {
            rt.aux_agg[pslot] = ph->aux_agg;
            size_t e = rt.off_aux + (size_t)(pslot + 1u) * sizeof(uint64_t);
            if (e > rt_hi)
                rt_hi = e;
        }
        bpt_part_release_rw(st, pid, 1);

        int bchg = 0;
        size_t boff = mds_bp_bloom_add(rt.blooms + (size_t)pslot * MDS_BP_BLOOM_BYTES, kh, &bchg);
        for (uint32_t i = pslot; i < np; i++)
            rt.cum_counts[i]++;
        if (is_disk) {
            bpt_store_mark_routing_dirty(st, rt_lo, rt_hi - rt_lo);
            if (bchg)
                bpt_store_mark_routing_dirty(st, rt.off_blooms + (size_t)pslot * MDS_BP_BLOOM_BYTES + boff, 64u);
        }

        mds_bpt_smeta_t* sm = mds_bpt_smeta(st);
        if (sm->size == 0u) {
            sm->first_key = key;
            sm->last_key = key;
        } else {
            if (key < sm->first_key)
                sm->first_key = key;
            if (key > sm->last_key)
                sm->last_key = key;
        }
        sm->size++;
        return BPT_OK;
    }
    return BPT_ERR_FULL;
}

int mds_bpt_set_aux(bpt_store_t* st, uint64_t key, uint64_t aux_hi, int* out_found)
{
    if (!st)
        return BPT_ERR_INVALID;
    if (bpt_store_is_readonly(st))
        return BPT_ERR_RDONLY;
    if (out_found)
        *out_found = 0;

    const mds_bpt_smeta_t* sm = mds_bpt_smeta_const(st);
    if (sm->size == 0u || sm->num_parts == 0u)
        return BPT_OK;

    mds_bp_rt_t rt;
    int rc = mds_bp_rt_get(st, &rt);
    if (rc != BPT_OK)
        return rc;
    uint32_t pslot = mds_bp_find_part_rt(&rt, key);
    uint64_t prev_c = pslot ? rt.cum_counts[pslot - 1u] : 0u;
    if (rt.cum_counts[pslot] == prev_c || key < rt.min_keys[pslot] || key > rt.max_keys[pslot])
        return BPT_OK;
    if (!mds_bp_bloom_may(rt.blooms + (size_t)pslot * MDS_BP_BLOOM_BYTES, bpt_mix64(key)))
        return BPT_OK;

    uint32_t pid = rt.part_ids[pslot];
    void* pbase = NULL;
    rc = bpt_part_acquire_rw(st, pid, &pbase);
    if (rc != BPT_OK)
        return rc;
    if (!mds_bp_part_valid(st, pid, pbase)) {
        bpt_part_release_rw(st, pid, 0);
        return BPT_ERR_CORRUPT;
    }

    mds_bp_part_hdr_t* ph = mds_bp_phdr(pbase);
    mds_bp_leaf_dir_t* dir = mds_bp_dir(pbase);
    uint32_t mode = ph->mode;
    uint32_t lslot = mds_bp_find_leaf_slot(ph, dir, key);
    if (!mds_bp_leaf_valid(pbase, ph, &dir[lslot])) {
        bpt_part_release_rw(st, pid, 0);
        return BPT_ERR_CORRUPT;
    }
    void* leaf = mds_bp_leaf_ptr(pbase, dir[lslot].leaf_page);
    const uint64_t* keys = mds_bp_leaf_keys_const(leaf, mode);
    uint32_t lcnt = dir[lslot].count;
    uint32_t idx = mds_bp_keys_lb(keys, lcnt, key);
    if (idx >= lcnt || keys[idx] != key) {
        bpt_part_release_rw(st, pid, 0);
        return BPT_OK;
    }
    if (out_found)
        *out_found = 1;
    if (mode == (uint32_t)MDS_BPT_INTERVAL) {
        uint64_t* aux = mds_bp_leaf_aux(leaf);
        if (aux[idx] == aux_hi) {
            bpt_part_release_rw(st, pid, 0);
            return BPT_OK;
        }
        aux[idx] = aux_hi;
    } else if (mode == (uint32_t)MDS_BPT_XARRAY) {
        uint64_t mk = aux_hi & 7ull;
        if (mds_bp_xa_get_3bits(leaf, idx) == mk) {
            bpt_part_release_rw(st, pid, 0);
            return BPT_OK;
        }
        for (uint32_t m = 0u; m < 3u; m++)
            mds_bp_bm192_set(mds_bp_xa_bm(leaf, m), idx, (mk & (1ull << m)) != 0u);
    } else {
        bpt_part_release_rw(st, pid, 0);
        return BPT_OK;
    }
    mds_bp_recalc_leaf_dir(pbase, lslot);
    mds_bp_recalc_part_bounds(pbase);
    mds_bp_sync_part_meta(st, &rt, pslot, pid, pbase, 0u, 0);
    bpt_part_release_rw(st, pid, 1);
    return BPT_OK;
}

int mds_bpt_del(bpt_store_t* st, uint64_t key, int* out_existed)
{
    if (!st)
        return BPT_ERR_INVALID;
    if (bpt_store_is_readonly(st))
        return BPT_ERR_RDONLY;
    if (out_existed)
        *out_existed = 0;

    mds_bpt_smeta_t* sm = mds_bpt_smeta(st);
    if (sm->size == 0u || sm->num_parts == 0u)
        return BPT_OK;

    mds_bp_rt_t rt;
    int rc = mds_bp_rt_get(st, &rt);
    if (rc != BPT_OK)
        return rc;
    uint32_t pslot = mds_bp_find_part_rt(&rt, key);
    uint64_t prev_c = pslot ? rt.cum_counts[pslot - 1u] : 0u;
    if (rt.cum_counts[pslot] == prev_c || key < rt.min_keys[pslot] || key > rt.max_keys[pslot])
        return BPT_OK;
    if (!mds_bp_bloom_may(rt.blooms + (size_t)pslot * MDS_BP_BLOOM_BYTES, bpt_mix64(key)))
        return BPT_OK;

    uint32_t pid = rt.part_ids[pslot];
    void* pbase = NULL;
    rc = bpt_part_acquire_rw(st, pid, &pbase);
    if (rc != BPT_OK)
        return rc;
    if (!mds_bp_part_valid(st, pid, pbase)) {
        bpt_part_release_rw(st, pid, 0);
        return BPT_ERR_CORRUPT;
    }

    mds_bp_part_hdr_t* ph = mds_bp_phdr(pbase);
    mds_bp_leaf_dir_t* dir = mds_bp_dir(pbase);
    uint32_t mode = ph->mode;
    uint32_t lslot = mds_bp_find_leaf_slot(ph, dir, key);
    if (!mds_bp_leaf_valid(pbase, ph, &dir[lslot])) {
        bpt_part_release_rw(st, pid, 0);
        return BPT_ERR_CORRUPT;
    }
    void* leaf = mds_bp_leaf_ptr(pbase, dir[lslot].leaf_page);
    mds_bp_leaf_hdr_t* lh = (mds_bp_leaf_hdr_t*)leaf;
    uint64_t* keys = mds_bp_leaf_keys(leaf, mode);
    uint32_t lcnt = lh->count;
    uint32_t idx = mds_bp_keys_lb(keys, lcnt, key);
    if (idx >= lcnt || keys[idx] != key) {
        bpt_part_release_rw(st, pid, 0);
        return BPT_OK;
    }

    uint64_t del_aux = 0u;
    bpt_dval_t old_val = bpt_dval_undef();
    if (idx + 1u < lcnt)
        memmove(&keys[idx], &keys[idx + 1u], (size_t)(lcnt - idx - 1u) * sizeof(uint64_t));
    if (mode != (uint32_t)MDS_BPT_SET) {
        bpt_dval_t* vals = mds_bp_leaf_vals(leaf, mode);
        old_val = vals[idx];
        if (idx + 1u < lcnt)
            memmove(&vals[idx], &vals[idx + 1u], (size_t)(lcnt - idx - 1u) * sizeof(bpt_dval_t));
    }
    if (mode == (uint32_t)MDS_BPT_INTERVAL) {
        uint64_t* aux = mds_bp_leaf_aux(leaf);
        del_aux = aux[idx];
        if (idx + 1u < lcnt)
            memmove(&aux[idx], &aux[idx + 1u], (size_t)(lcnt - idx - 1u) * sizeof(uint64_t));
    } else if (mode == (uint32_t)MDS_BPT_XARRAY) {
        del_aux = mds_bp_xa_get_3bits(leaf, idx);
        for (uint32_t m = 0u; m < 3u; m++)
            mds_bp_bm192_delete(mds_bp_xa_bm(leaf, m), idx);
    }

    lh->count = lcnt - 1u;
    ph->count--;
    uint32_t rem_cnt = ph->count;
    uint32_t np = rt.hdr->num_parts;
    if (rem_cnt == 0u && np > 1u) {
        bpt_part_release_rw(st, pid, 0);
    } else {
        int need_part_recalc = 0;
        if (lh->count == 0u && ph->num_leaves > 1u) {
            if (lslot + 1u < ph->num_leaves) {
                memmove(&dir[lslot], &dir[lslot + 1u],
                    (size_t)(ph->num_leaves - lslot - 1u) * sizeof(mds_bp_leaf_dir_t));
            }
            ph->num_leaves--;
            need_part_recalc = 1;
        } else {
            mds_bp_leaf_dir_t* ld = &dir[lslot];
            ld->count = lh->count;
            int extreme_key = (lh->count == 0u || idx == 0u || idx == lcnt - 1u);
            int affect_aux = (mode == (uint32_t)MDS_BPT_INTERVAL && del_aux == ld->aux_agg)
                || (mode == (uint32_t)MDS_BPT_XARRAY && del_aux != 0u);
            if (extreme_key || affect_aux) {
                mds_bp_recalc_leaf_dir(pbase, lslot);
                need_part_recalc = (rem_cnt == 0u || key == ph->min_key || key == ph->max_key || affect_aux);
            }
        }
        if (need_part_recalc)
            mds_bp_recalc_part_bounds(pbase);
        mds_bp_sync_part_meta(st, &rt, pslot, pid, pbase, 0u, rem_cnt == 0u);
        bpt_part_release_rw(st, pid, 1);
    }

    if (bpt_dval_is_ref(old_val))
        mds_bp_release_val(st, old_val);

    if (rem_cnt == 0u && np > 1u) {
        if (pslot + 1u < np) {
            size_t mv = (size_t)(np - pslot - 1u);
            memmove(&rt.min_keys[pslot], &rt.min_keys[pslot + 1u], mv * sizeof(uint64_t));
            memmove(&rt.max_keys[pslot], &rt.max_keys[pslot + 1u], mv * sizeof(uint64_t));
            memmove(&rt.cum_counts[pslot], &rt.cum_counts[pslot + 1u], mv * sizeof(uint64_t));
            memmove(&rt.aux_agg[pslot], &rt.aux_agg[pslot + 1u], mv * sizeof(uint64_t));
            memmove(&rt.part_ids[pslot], &rt.part_ids[pslot + 1u], mv * sizeof(uint32_t));
            memmove(rt.blooms + (size_t)pslot * MDS_BP_BLOOM_BYTES,
                rt.blooms + (size_t)(pslot + 1u) * MDS_BP_BLOOM_BYTES, mv * MDS_BP_BLOOM_BYTES);
        }
        np--;
        rt.hdr->num_parts = np;
        sm->num_parts = np;
        for (uint32_t i = pslot; i < np; i++)
            rt.cum_counts[i]--;
        (void)bpt_part_free(st, pid);
        bpt_store_mark_routing_dirty(st, 0u, rt.total_bytes);
    } else if (rem_cnt == 0u) {
        rt.min_keys[pslot] = 0u;
        rt.max_keys[pslot] = 0u;
        rt.aux_agg[pslot] = 0u;
        memset(rt.blooms + (size_t)pslot * MDS_BP_BLOOM_BYTES, 0, MDS_BP_BLOOM_BYTES);
        for (uint32_t i = pslot; i < np; i++)
            rt.cum_counts[i]--;
        bpt_store_mark_routing_dirty(st, 0u, rt.total_bytes);
    } else {
        for (uint32_t i = pslot; i < np; i++)
            rt.cum_counts[i]--;
        bpt_store_mark_routing_dirty(st, rt.off_cum + (size_t)pslot * sizeof(uint64_t),
            (size_t)(np - pslot) * sizeof(uint64_t));
    }

    if (sm->size > 0u)
        sm->size--;
    if (sm->size > 0u && np > 0u) {
        sm->first_key = rt.min_keys[0];
        sm->last_key = rt.max_keys[np - 1u];
    } else {
        sm->first_key = 0u;
        sm->last_key = 0u;
    }
    if (out_existed)
        *out_existed = 1;
    return BPT_OK;
}

int mds_bpt_clear(bpt_store_t* st)
{
    if (!st)
        return BPT_ERR_INVALID;
    if (bpt_store_is_readonly(st))
        return BPT_ERR_RDONLY;
    mds_bpt_smeta_t* sm = mds_bpt_smeta(st);
    mds_bpt_mode_t mode = (mds_bpt_mode_t)sm->mode;
    uint64_t cur_sz = sm->size;

    // Pin-safe clear: release live blob refs via bpt_dval_release and free ONLY tree partitions,
    // letting bpt_store_val_sweep respect any active val_epoch pins (re-entrant JS finish/entries).
    mds_bp_rt_t rt;
    uint32_t* pids = NULL;
    uint32_t np = 0u;
    if (mds_bp_rt_get_const(st, &rt) == BPT_OK && rt.hdr->num_parts > 0u) {
        np = rt.hdr->num_parts;
        pids = (uint32_t*)malloc((size_t)np * sizeof(uint32_t));
        if (!pids)
            return BPT_ERR_OOM;
        memcpy(pids, rt.part_ids, (size_t)np * sizeof(uint32_t));
    }
    if (mode != MDS_BPT_SET && cur_sz > 0u && pids) {
        bpt_dval_t* refs = NULL;
        size_t nrefs = 0u, caprefs = 0u;
        for (uint32_t i = 0u; i < np; i++) {
            const void* pbase = NULL;
            if (bpt_part_acquire_ro(st, pids[i], &pbase) != BPT_OK)
                continue;
            if (mds_bp_part_valid(st, pids[i], pbase)) {
                const mds_bp_part_hdr_t* ph = mds_bp_phdr_const(pbase);
                const mds_bp_leaf_dir_t* dir = mds_bp_dir_const(pbase);
                uint32_t nl = ph->num_leaves;
                for (uint32_t l = 0u; l < nl; l++) {
                    if (!mds_bp_leaf_valid(pbase, ph, &dir[l]))
                        continue;
                    const void* leaf = mds_bp_leaf_ptr_const(pbase, dir[l].leaf_page);
                    const bpt_dval_t* vals = mds_bp_leaf_vals_const(leaf, (uint32_t)mode);
                    uint32_t lcnt = dir[l].count;
                    for (uint32_t k = 0u; k < lcnt; k++) {
                        if (bpt_dval_is_ref(vals[k])) {
                            if (nrefs == caprefs) {
                                size_t nc = caprefs ? (caprefs << 1) : 64u;
                                bpt_dval_t* nr = refs ? (bpt_dval_t*)realloc(refs, nc * sizeof(bpt_dval_t))
                                                  : (bpt_dval_t*)malloc(nc * sizeof(bpt_dval_t));
                                if (!nr)
                                    break;
                                refs = nr;
                                caprefs = nc;
                            }
                            refs[nrefs++] = vals[k];
                        }
                    }
                }
            }
            bpt_part_release_ro(st, pids[i]);
            for (size_t r = 0u; r < nrefs; r++)
                bpt_dval_release(st, refs[r]);
            nrefs = 0u;
        }
        free(refs);
    }
    for (uint32_t i = 0u; i < np; i++)
        (void)bpt_part_free(st, pids[i]);
    free(pids);
    bpt_store_val_sweep(st, 0);

    size_t rb = 0u;
    void* rbase = bpt_store_routing_ptr(st, &rb);
    if (rbase && rb >= sizeof(mds_bp_rt_hdr_t)) {
        memset(rbase, 0, sizeof(mds_bp_rt_hdr_t));
        bpt_store_mark_routing_dirty(st, 0u, sizeof(mds_bp_rt_hdr_t));
    }
    memset(mds_bpt_smeta(st), 0, sizeof(mds_bpt_smeta_t));
    return mds_bpt_init(st, mode);
}

int mds_bpt_first(bpt_store_t* st, uint64_t* out_key, bpt_dval_t* out_val, int* out_found)
{
    return mds_bpt_at(st, 0u, out_key, out_val, out_found);
}

int mds_bpt_last(bpt_store_t* st, uint64_t* out_key, bpt_dval_t* out_val, int* out_found)
{
    uint64_t sz = mds_bpt_size(st);
    if (sz == 0u) {
        if (out_found)
            *out_found = 0;
        return BPT_OK;
    }
    return mds_bpt_at(st, sz - 1u, out_key, out_val, out_found);
}

// O(log P) rank using SoA max_keys[] + cum_counts[] in idx.mds (max 1 data partition touch!)
int mds_bpt_rank(bpt_store_t* st, uint64_t key, uint64_t* out_rank)
{
    if (!st || !out_rank)
        return BPT_ERR_INVALID;
    *out_rank = 0u;
    const mds_bpt_smeta_t* sm = mds_bpt_smeta_const(st);
    if (sm->size == 0u)
        return BPT_OK;

    mds_bp_rt_t rt;
    int rc = mds_bp_rt_get_const(st, &rt);
    if (rc != BPT_OK || rt.hdr->num_parts == 0u)
        return BPT_ERR_CORRUPT;
    uint32_t pslot = mds_bp_find_part_rt(&rt, key);
    if (key > rt.max_keys[pslot]) {
        *out_rank = rt.cum_counts[pslot];
        return BPT_OK;
    }
    uint64_t rank = pslot ? rt.cum_counts[pslot - 1u] : 0u;
    if (key <= rt.min_keys[pslot]) {
        *out_rank = rank;
        return BPT_OK;
    }

    uint32_t pid = rt.part_ids[pslot];
    const void* pbase = NULL;
    rc = bpt_part_acquire_ro(st, pid, &pbase);
    if (rc != BPT_OK)
        return rc;
    if (!mds_bp_part_valid(st, pid, pbase)) {
        bpt_part_release_ro(st, pid);
        return BPT_ERR_CORRUPT;
    }
    const mds_bp_part_hdr_t* ph = mds_bp_phdr_const(pbase);
    const mds_bp_leaf_dir_t* dir = mds_bp_dir_const(pbase);
    uint32_t nl = ph->num_leaves;
    uint32_t mode = ph->mode;
    for (uint32_t l = 0u; l < nl; l++) {
        uint32_t cnt = dir[l].count;
        if (cnt == 0u)
            continue;
        if (key > dir[l].max_key) {
            rank += cnt;
            continue;
        }
        if (!mds_bp_leaf_valid(pbase, ph, &dir[l])) {
            bpt_part_release_ro(st, pid);
            return BPT_ERR_CORRUPT;
        }
        const void* leaf = mds_bp_leaf_ptr_const(pbase, dir[l].leaf_page);
        rank += mds_bp_keys_lb(mds_bp_leaf_keys_const(leaf, mode), cnt, key);
        break;
    }
    bpt_part_release_ro(st, pid);
    *out_rank = rank;
    return BPT_OK;
}

// O(log P) order-statistic lookup via binary search over cum_counts[] in idx.mds!
int mds_bpt_at(bpt_store_t* st, uint64_t index, uint64_t* out_key, bpt_dval_t* out_val, int* out_found)
{
    if (!st || !out_found)
        return BPT_ERR_INVALID;
    *out_found = 0;
    const mds_bpt_smeta_t* sm = mds_bpt_smeta_const(st);
    if (index >= sm->size)
        return BPT_OK;

    mds_bp_rt_t rt;
    int rc = mds_bp_rt_get_const(st, &rt);
    if (rc != BPT_OK || rt.hdr->num_parts == 0u)
        return BPT_ERR_CORRUPT;
    uint32_t lo = 0u, hi = rt.hdr->num_parts - 1u;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (rt.cum_counts[mid] <= index)
            lo = mid + 1u;
        else
            hi = mid;
    }
    uint64_t prev = lo ? rt.cum_counts[lo - 1u] : 0u;
    uint64_t rem = index - prev;
    uint32_t pid = rt.part_ids[lo];
    const void* pbase = NULL;
    rc = bpt_part_acquire_ro(st, pid, &pbase);
    if (rc != BPT_OK)
        return rc;
    if (!mds_bp_part_valid(st, pid, pbase)) {
        bpt_part_release_ro(st, pid);
        return BPT_ERR_CORRUPT;
    }
    const mds_bp_part_hdr_t* ph = mds_bp_phdr_const(pbase);
    const mds_bp_leaf_dir_t* dir = mds_bp_dir_const(pbase);
    uint32_t nl = ph->num_leaves;
    uint32_t mode = ph->mode;
    for (uint32_t l = 0u; l < nl; l++) {
        uint32_t cnt = dir[l].count;
        if (rem >= cnt) {
            rem -= cnt;
            continue;
        }
        if (!mds_bp_leaf_valid(pbase, ph, &dir[l])) {
            bpt_part_release_ro(st, pid);
            return BPT_ERR_CORRUPT;
        }
        const void* leaf = mds_bp_leaf_ptr_const(pbase, dir[l].leaf_page);
        if (out_key)
            *out_key = mds_bp_leaf_keys_const(leaf, mode)[rem];
        if (out_val)
            *out_val = (mode == (uint32_t)MDS_BPT_SET) ? bpt_dval_undef() : mds_bp_leaf_vals_const(leaf, mode)[rem];
        *out_found = 1;
        break;
    }
    bpt_part_release_ro(st, pid);
    return BPT_OK;
}

int mds_bpt_scan_aux(bpt_store_t* st, uint64_t lo, uint64_t hi, int has_after, uint64_t after_key,
    size_t limit, uint64_t* out_keys, bpt_dval_t* out_vals, uint64_t* out_aux, size_t* out_n, int* out_has_more,
    uint64_t* out_next_cursor)
{
    if (!st || !out_n || !out_has_more)
        return BPT_ERR_INVALID;
    *out_n = 0u;
    *out_has_more = 0;
    if (out_next_cursor)
        *out_next_cursor = 0u;
    const mds_bpt_smeta_t* sm = mds_bpt_smeta_const(st);
    if (sm->size == 0u || limit == 0u || lo > hi)
        return BPT_OK;
    if (has_after) {
        if (after_key >= hi || after_key == UINT64_MAX)
            return BPT_OK;
        if (after_key + 1u > lo)
            lo = after_key + 1u;
    }

    mds_bp_rt_t rt;
    int rc = mds_bp_rt_get_const(st, &rt);
    if (rc != BPT_OK)
        return rc;
    uint32_t np = rt.hdr->num_parts;
    uint32_t pslot = mds_bp_find_part_rt(&rt, lo);
    size_t count = 0u;

    for (uint32_t p = pslot; p < np; p++) {
        uint64_t prev_c = p ? rt.cum_counts[p - 1u] : 0u;
        if (rt.cum_counts[p] == prev_c)
            continue;
        if (rt.max_keys[p] < lo)
            continue;
        if (rt.min_keys[p] > hi)
            break;

        uint32_t pid = rt.part_ids[p];
        const void* pbase = NULL;
        rc = bpt_part_acquire_ro(st, pid, &pbase);
        if (rc != BPT_OK)
            return rc;
        if (!mds_bp_part_valid(st, pid, pbase)) {
            bpt_part_release_ro(st, pid);
            return BPT_ERR_CORRUPT;
        }
        const mds_bp_part_hdr_t* ph = mds_bp_phdr_const(pbase);
        const mds_bp_leaf_dir_t* dir = mds_bp_dir_const(pbase);
        uint32_t mode = ph->mode;
        uint32_t nl = ph->num_leaves;
        uint32_t lstart = (rt.min_keys[p] < lo) ? mds_bp_find_leaf_slot(ph, dir, lo) : 0u;

        for (uint32_t l = lstart; l < nl; l++) {
            uint32_t lcnt = dir[l].count;
            if (lcnt == 0u || dir[l].max_key < lo)
                continue;
            if (dir[l].min_key > hi) {
                bpt_part_release_ro(st, pid);
                *out_n = count;
                return BPT_OK;
            }
            if (!mds_bp_leaf_valid(pbase, ph, &dir[l])) {
                bpt_part_release_ro(st, pid);
                return BPT_ERR_CORRUPT;
            }
            const void* leaf = mds_bp_leaf_ptr_const(pbase, dir[l].leaf_page);
            const uint64_t* keys = mds_bp_leaf_keys_const(leaf, mode);
            const bpt_dval_t* vals = (mode != (uint32_t)MDS_BPT_SET) ? mds_bp_leaf_vals_const(leaf, mode) : NULL;
            const uint64_t* aux = (mode == (uint32_t)MDS_BPT_INTERVAL) ? mds_bp_leaf_aux_const(leaf) : NULL;
            uint32_t idx = (dir[l].min_key < lo) ? mds_bp_keys_lb(keys, lcnt, lo) : 0u;
            for (; idx < lcnt; idx++) {
                uint64_t k = keys[idx];
                if (k > hi) {
                    bpt_part_release_ro(st, pid);
                    *out_n = count;
                    return BPT_OK;
                }
                if (count >= limit) {
                    *out_has_more = 1;
                    bpt_part_release_ro(st, pid);
                    *out_n = count;
                    return BPT_OK;
                }
                if (out_keys)
                    out_keys[count] = k;
                if (out_vals)
                    out_vals[count] = vals ? vals[idx] : bpt_dval_undef();
                if (out_aux) {
                    if (aux)
                        out_aux[count] = aux[idx];
                    else if (mode == (uint32_t)MDS_BPT_XARRAY)
                        out_aux[count] = mds_bp_xa_get_3bits(leaf, idx);
                    else
                        out_aux[count] = 0u;
                }
                if (out_next_cursor)
                    *out_next_cursor = k;
                count++;
            }
        }
        bpt_part_release_ro(st, pid);
    }
    *out_n = count;
    return BPT_OK;
}

int mds_bpt_scan(bpt_store_t* st, uint64_t lo, uint64_t hi, int has_after, uint64_t after_key,
    size_t limit, uint64_t* out_keys, bpt_dval_t* out_vals, size_t* out_n, int* out_has_more, uint64_t* out_next_cursor)
{
    return mds_bpt_scan_aux(st, lo, hi, has_after, after_key, limit, out_keys, out_vals, NULL, out_n, out_has_more,
        out_next_cursor);
}

int mds_bpt_ceil_aux(bpt_store_t* st, uint64_t key, uint64_t* out_key, bpt_dval_t* out_val, uint64_t* out_aux,
    int* out_found)
{
    if (!st || !out_found)
        return BPT_ERR_INVALID;
    *out_found = 0;
    size_t n = 0u;
    int more = 0;
    uint64_t k = 0u;
    bpt_dval_t v = bpt_dval_undef();
    uint64_t a = 0u;
    int rc = mds_bpt_scan_aux(st, key, UINT64_MAX, 0, 0u, 1u, &k, &v, out_aux ? &a : NULL, &n, &more, NULL);
    if (rc != BPT_OK)
        return rc;
    if (n > 0u) {
        if (out_key)
            *out_key = k;
        if (out_val)
            *out_val = v;
        if (out_aux)
            *out_aux = a;
        *out_found = 1;
    }
    return BPT_OK;
}

int mds_bpt_ceil(bpt_store_t* st, uint64_t key, uint64_t* out_key, bpt_dval_t* out_val, int* out_found)
{
    return mds_bpt_ceil_aux(st, key, out_key, out_val, NULL, out_found);
}

// Single-lookup O(log P) floor (eliminates previous double rank()+at() traversal!)
int mds_bpt_floor_aux(bpt_store_t* st, uint64_t key, uint64_t* out_key, bpt_dval_t* out_val, uint64_t* out_aux,
    int* out_found)
{
    if (!st || !out_found)
        return BPT_ERR_INVALID;
    *out_found = 0;
    if (mds_bpt_smeta_const(st)->size == 0u)
        return BPT_OK;

    mds_bp_rt_t rt;
    int rc = mds_bp_rt_get_const(st, &rt);
    if (rc != BPT_OK || rt.hdr->num_parts == 0u)
        return BPT_ERR_CORRUPT;
    uint32_t pslot = mds_bp_find_part_rt(&rt, key);

    for (uint32_t p = pslot + 1u; p-- > 0u;) {
        uint64_t prev_c = p ? rt.cum_counts[p - 1u] : 0u;
        if (rt.cum_counts[p] == prev_c)
            continue;
        if (rt.min_keys[p] > key)
            continue;
        uint32_t pid = rt.part_ids[p];
        const void* pbase = NULL;
        rc = bpt_part_acquire_ro(st, pid, &pbase);
        if (rc != BPT_OK)
            return rc;
        if (!mds_bp_part_valid(st, pid, pbase)) {
            bpt_part_release_ro(st, pid);
            return BPT_ERR_CORRUPT;
        }
        const mds_bp_part_hdr_t* ph = mds_bp_phdr_const(pbase);
        const mds_bp_leaf_dir_t* dir = mds_bp_dir_const(pbase);
        uint32_t mode = ph->mode;
        uint32_t lstart = (key >= rt.max_keys[p]) ? (ph->num_leaves - 1u) : mds_bp_find_leaf_slot(ph, dir, key);
        for (uint32_t l = lstart + 1u; l-- > 0u;) {
            uint32_t lcnt = dir[l].count;
            if (lcnt == 0u || dir[l].min_key > key)
                continue;
            if (!mds_bp_leaf_valid(pbase, ph, &dir[l])) {
                bpt_part_release_ro(st, pid);
                return BPT_ERR_CORRUPT;
            }
            const void* leaf = mds_bp_leaf_ptr_const(pbase, dir[l].leaf_page);
            const uint64_t* keys = mds_bp_leaf_keys_const(leaf, mode);
            uint32_t idx;
            if (key >= dir[l].max_key) {
                idx = lcnt - 1u;
            } else {
                uint32_t lb = mds_bp_keys_lb(keys, lcnt, key);
                if (lb < lcnt && keys[lb] == key) {
                    idx = lb;
                } else if (lb > 0u) {
                    idx = lb - 1u;
                } else {
                    continue;
                }
            }
            if (out_key)
                *out_key = keys[idx];
            if (out_val)
                *out_val = (mode == (uint32_t)MDS_BPT_SET) ? bpt_dval_undef() : mds_bp_leaf_vals_const(leaf, mode)[idx];
            if (out_aux) {
                if (mode == (uint32_t)MDS_BPT_INTERVAL)
                    *out_aux = mds_bp_leaf_aux_const(leaf)[idx];
                else if (mode == (uint32_t)MDS_BPT_XARRAY)
                    *out_aux = mds_bp_xa_get_3bits(leaf, idx);
                else
                    *out_aux = 0u;
            }
            *out_found = 1;
            bpt_part_release_ro(st, pid);
            return BPT_OK;
        }
        bpt_part_release_ro(st, pid);
    }
    return BPT_OK;
}

int mds_bpt_floor(bpt_store_t* st, uint64_t key, uint64_t* out_key, bpt_dval_t* out_val, int* out_found)
{
    return mds_bpt_floor_aux(st, key, out_key, out_val, NULL, out_found);
}

// =========================================================================
// Hierarchical 3-bit mark-skipping primitives for MDS_BPT_XARRAY
// =========================================================================

int mds_bpt_xarray_set_mark(bpt_store_t* st, uint64_t key, uint32_t mark, int on, int* out_ok)
{
    if (!st || mark > 2u || !out_ok)
        return BPT_ERR_INVALID;
    if (bpt_store_is_readonly(st))
        return BPT_ERR_RDONLY;
    *out_ok = 0;
    const mds_bpt_smeta_t* sm = mds_bpt_smeta_const(st);
    if (sm->mode != (uint32_t)MDS_BPT_XARRAY)
        return BPT_ERR_CORRUPT;
    if (sm->size == 0u)
        return BPT_OK;

    mds_bp_rt_t rt;
    int rc = mds_bp_rt_get(st, &rt);
    if (rc != BPT_OK)
        return rc;
    uint32_t pslot = mds_bp_find_part_rt(&rt, key);
    uint64_t prev_c = pslot ? rt.cum_counts[pslot - 1u] : 0u;
    if (rt.cum_counts[pslot] == prev_c || key < rt.min_keys[pslot] || key > rt.max_keys[pslot])
        return BPT_OK;
    if (!mds_bp_bloom_may(rt.blooms + (size_t)pslot * MDS_BP_BLOOM_BYTES, bpt_mix64(key)))
        return BPT_OK;

    uint32_t pid = rt.part_ids[pslot];
    void* pbase = NULL;
    rc = bpt_part_acquire_rw(st, pid, &pbase);
    if (rc != BPT_OK)
        return rc;
    if (!mds_bp_part_valid(st, pid, pbase)) {
        bpt_part_release_rw(st, pid, 0);
        return BPT_ERR_CORRUPT;
    }
    mds_bp_part_hdr_t* ph = mds_bp_phdr(pbase);
    mds_bp_leaf_dir_t* dir = mds_bp_dir(pbase);
    uint32_t lslot = mds_bp_find_leaf_slot(ph, dir, key);
    if (!mds_bp_leaf_valid(pbase, ph, &dir[lslot])) {
        bpt_part_release_rw(st, pid, 0);
        return BPT_ERR_CORRUPT;
    }
    void* leaf = mds_bp_leaf_ptr(pbase, dir[lslot].leaf_page);
    const uint64_t* keys = mds_bp_leaf_keys_const(leaf, (uint32_t)MDS_BPT_XARRAY);
    uint32_t lcnt = dir[lslot].count;
    uint32_t idx = mds_bp_keys_lb(keys, lcnt, key);
    if (idx >= lcnt || keys[idx] != key) {
        bpt_part_release_rw(st, pid, 0);
        return BPT_OK;
    }
    *out_ok = 1;
    uint64_t* bm = mds_bp_xa_bm(leaf, mark);
    int cur = mds_bp_bm192_get(bm, idx);
    int want = on ? 1 : 0;
    if (cur == want) {
        bpt_part_release_rw(st, pid, 0);
        return BPT_OK;
    }
    mds_bp_bm192_set(bm, idx, want);
    mds_bp_recalc_leaf_dir(pbase, lslot);
    mds_bp_recalc_part_bounds(pbase);
    mds_bp_sync_part_meta(st, &rt, pslot, pid, pbase, 0u, 0);
    bpt_part_release_rw(st, pid, 1);
    return BPT_OK;
}

int mds_bpt_xarray_is_marked(bpt_store_t* st, uint64_t key, uint32_t mark, int* out_marked)
{
    if (!st || mark > 2u || !out_marked)
        return BPT_ERR_INVALID;
    *out_marked = 0;
    const mds_bpt_smeta_t* sm = mds_bpt_smeta_const(st);
    if (sm->mode != (uint32_t)MDS_BPT_XARRAY)
        return BPT_ERR_CORRUPT;
    if (sm->size == 0u)
        return BPT_OK;
    mds_bp_rt_t rt;
    int rc = mds_bp_rt_get_const(st, &rt);
    if (rc != BPT_OK)
        return rc;
    uint32_t pslot = mds_bp_find_part_rt(&rt, key);
    // O(1) meta mark-mask skip: 0 data touches if no entry in this partition has this mark!
    if ((rt.aux_agg[pslot] & (1ull << mark)) == 0u)
        return BPT_OK;
    uint64_t marks = 0u;
    int found = 0;
    rc = mds_bpt_get(st, key, NULL, &marks, &found);
    if (rc != BPT_OK || !found)
        return rc;
    *out_marked = ((marks & (1ull << mark)) != 0u) ? 1 : 0;
    return BPT_OK;
}

// O(1) skip of unmarked partitions (idx.mds aux_agg) & unmarked leaves (dir.aux_agg) + ctzll bitmap scan!
int mds_bpt_xarray_next_marked(bpt_store_t* st, uint32_t mark, uint64_t from, uint64_t max,
    uint64_t* out_key, bpt_dval_t* out_val, int* out_found)
{
    if (!st || mark > 2u || !out_found)
        return BPT_ERR_INVALID;
    *out_found = 0;
    const mds_bpt_smeta_t* sm = mds_bpt_smeta_const(st);
    if (sm->mode != (uint32_t)MDS_BPT_XARRAY)
        return BPT_ERR_CORRUPT;
    if (from > max || sm->size == 0u)
        return BPT_OK;

    mds_bp_rt_t rt;
    int rc = mds_bp_rt_get_const(st, &rt);
    if (rc != BPT_OK)
        return rc;
    uint64_t bit = 1ull << mark;
    uint32_t np = rt.hdr->num_parts;
    uint32_t pstart = mds_bp_find_part_rt(&rt, from);

    for (uint32_t p = pstart; p < np; p++) {
        uint64_t prev_c = p ? rt.cum_counts[p - 1u] : 0u;
        if (rt.cum_counts[p] == prev_c)
            continue;
        if (rt.min_keys[p] > max)
            break;
        if (rt.max_keys[p] < from || (rt.aux_agg[p] & bit) == 0u)
            continue;

        uint32_t pid = rt.part_ids[p];
        const void* pbase = NULL;
        rc = bpt_part_acquire_ro(st, pid, &pbase);
        if (rc != BPT_OK)
            return rc;
        if (!mds_bp_part_valid(st, pid, pbase)) {
            bpt_part_release_ro(st, pid);
            return BPT_ERR_CORRUPT;
        }
        const mds_bp_part_hdr_t* ph = mds_bp_phdr_const(pbase);
        const mds_bp_leaf_dir_t* dir = mds_bp_dir_const(pbase);
        uint32_t nl = ph->num_leaves;
        uint32_t lstart = (rt.min_keys[p] < from) ? mds_bp_find_leaf_slot(ph, dir, from) : 0u;

        for (uint32_t l = lstart; l < nl; l++) {
            uint32_t lcnt = dir[l].count;
            if (lcnt == 0u || dir[l].max_key < from || (dir[l].aux_agg & bit) == 0u)
                continue;
            if (dir[l].min_key > max) {
                bpt_part_release_ro(st, pid);
                return BPT_OK;
            }
            if (!mds_bp_leaf_valid(pbase, ph, &dir[l])) {
                bpt_part_release_ro(st, pid);
                return BPT_ERR_CORRUPT;
            }
            const void* leaf = mds_bp_leaf_ptr_const(pbase, dir[l].leaf_page);
            const uint64_t* keys = mds_bp_leaf_keys_const(leaf, (uint32_t)MDS_BPT_XARRAY);
            uint32_t start_i = (dir[l].min_key < from) ? mds_bp_keys_lb(keys, lcnt, from) : 0u;
            uint32_t hit = mds_bp_bm192_next(mds_bp_xa_bm_const(leaf, mark), start_i, lcnt);
            if (hit < lcnt) {
                uint64_t k = keys[hit];
                if (k <= max) {
                    if (out_key)
                        *out_key = k;
                    if (out_val)
                        *out_val = mds_bp_leaf_vals_const(leaf, (uint32_t)MDS_BPT_XARRAY)[hit];
                    *out_found = 1;
                }
                bpt_part_release_ro(st, pid);
                return BPT_OK;
            }
        }
        bpt_part_release_ro(st, pid);
    }
    return BPT_OK;
}

int mds_bpt_xarray_find_marked(bpt_store_t* st, uint32_t mark, uint64_t from, uint64_t max, size_t limit,
    uint64_t** out_keys, size_t* out_n)
{
    if (!st || mark > 2u || !out_keys || !out_n)
        return BPT_ERR_INVALID;
    *out_keys = NULL;
    *out_n = 0u;
    const mds_bpt_smeta_t* sm = mds_bpt_smeta_const(st);
    if (sm->mode != (uint32_t)MDS_BPT_XARRAY)
        return BPT_ERR_CORRUPT;
    if (from > max || limit == 0u || sm->size == 0u)
        return BPT_OK;

    mds_bp_rt_t rt;
    int rc = mds_bp_rt_get_const(st, &rt);
    if (rc != BPT_OK)
        return rc;
    uint64_t bit = 1ull << mark;
    uint32_t np = rt.hdr->num_parts;
    uint32_t pstart = mds_bp_find_part_rt(&rt, from);

    uint64_t* res = NULL;
    size_t cnt = 0u, cap = 0u;
    for (uint32_t p = pstart; p < np && cnt < limit; p++) {
        uint64_t prev_c = p ? rt.cum_counts[p - 1u] : 0u;
        if (rt.cum_counts[p] == prev_c)
            continue;
        if (rt.min_keys[p] > max)
            break;
        if (rt.max_keys[p] < from || (rt.aux_agg[p] & bit) == 0u)
            continue;

        uint32_t pid = rt.part_ids[p];
        const void* pbase = NULL;
        rc = bpt_part_acquire_ro(st, pid, &pbase);
        if (rc != BPT_OK) {
            free(res);
            return rc;
        }
        if (!mds_bp_part_valid(st, pid, pbase)) {
            bpt_part_release_ro(st, pid);
            free(res);
            return BPT_ERR_CORRUPT;
        }
        const mds_bp_part_hdr_t* ph = mds_bp_phdr_const(pbase);
        const mds_bp_leaf_dir_t* dir = mds_bp_dir_const(pbase);
        uint32_t nl = ph->num_leaves;
        uint32_t lstart = (rt.min_keys[p] < from) ? mds_bp_find_leaf_slot(ph, dir, from) : 0u;

        int stop = 0;
        for (uint32_t l = lstart; l < nl && cnt < limit && !stop; l++) {
            uint32_t lcnt = dir[l].count;
            if (lcnt == 0u || dir[l].max_key < from || (dir[l].aux_agg & bit) == 0u)
                continue;
            if (dir[l].min_key > max) {
                stop = 1;
                break;
            }
            if (!mds_bp_leaf_valid(pbase, ph, &dir[l])) {
                bpt_part_release_ro(st, pid);
                free(res);
                return BPT_ERR_CORRUPT;
            }
            const void* leaf = mds_bp_leaf_ptr_const(pbase, dir[l].leaf_page);
            const uint64_t* keys = mds_bp_leaf_keys_const(leaf, (uint32_t)MDS_BPT_XARRAY);
            const uint64_t* bm = mds_bp_xa_bm_const(leaf, mark);
            uint32_t cur = (dir[l].min_key < from) ? mds_bp_keys_lb(keys, lcnt, from) : 0u;
            while (cur < lcnt && cnt < limit) {
                uint32_t hit = mds_bp_bm192_next(bm, cur, lcnt);
                if (hit >= lcnt)
                    break;
                uint64_t k = keys[hit];
                if (k > max) {
                    stop = 1;
                    break;
                }
                if (cnt == cap) {
                    size_t nc = cap ? (cap << 1) : 32u;
                    if (nc > limit)
                        nc = limit;
                    if (nc > SIZE_MAX / sizeof(uint64_t)) {
                        bpt_part_release_ro(st, pid);
                        free(res);
                        return BPT_ERR_OOM;
                    }
                    uint64_t* nr = res ? (uint64_t*)realloc(res, nc * sizeof(uint64_t))
                                       : (uint64_t*)malloc(nc * sizeof(uint64_t));
                    if (!nr) {
                        bpt_part_release_ro(st, pid);
                        free(res);
                        return BPT_ERR_OOM;
                    }
                    res = nr;
                    cap = nc;
                }
                res[cnt++] = k;
                cur = hit + 1u;
            }
        }
        bpt_part_release_ro(st, pid);
        if (stop)
            break;
    }
    *out_keys = res;
    *out_n = cnt;
    return BPT_OK;
}

// =========================================================================
// Structural compaction: pack sparse leaves, merge adjacent sparse partitions,
// defragment external value blobs, rebuild clean idx.mds SoA routing + Blooms
// =========================================================================

static int mds_bp_rebuild_routing(bpt_store_t* st, const uint32_t* pids, uint32_t np, uint32_t mode)
{
    if (np == 0u)
        return BPT_ERR_CORRUPT;
    uint32_t new_cap = 4u;
    while (new_cap < np) {
        if (new_cap > (1u << 20))
            return BPT_ERR_FULL;
        new_cap <<= 1;
    }
    mds_bp_rt_t lay;
    int rc = mds_bp_rt_layout(new_cap, &lay);
    if (rc != BPT_OK)
        return rc;

    // Stage complete routing image in heap memory before modifying idx.mds (atomic against corrupt parts!)
    uint8_t* stage = (uint8_t*)calloc(1u, lay.total_bytes);
    uint64_t* b64s = (uint64_t*)calloc((size_t)np, sizeof(uint64_t));
    if (!stage || !b64s) {
        free(stage);
        free(b64s);
        return BPT_ERR_OOM;
    }
    mds_bp_rt_hdr_t* srh = (mds_bp_rt_hdr_t*)(void*)stage;
    srh->magic = MDS_BPT_RT_MAGIC;
    srh->num_parts = np;
    srh->cap_parts = new_cap;
    srh->mode = mode;

    mds_bp_rt_t srt;
    rc = mds_bp_rt_bind(stage, lay.total_bytes, &srt);
    if (rc != BPT_OK) {
        free(stage);
        free(b64s);
        return rc;
    }

    uint64_t total_sz = 0u;
    uint64_t first_k = 0u, last_k = 0u;
    int have_first = 0;
    for (uint32_t i = 0u; i < np; i++) {
        uint32_t pid = pids[i];
        const void* pbase = NULL;
        rc = bpt_part_acquire_ro(st, pid, &pbase);
        if (rc != BPT_OK) {
            free(stage);
            free(b64s);
            return rc;
        }
        if (!mds_bp_part_valid(st, pid, pbase)) {
            bpt_part_release_ro(st, pid);
            free(stage);
            free(b64s);
            return BPT_ERR_CORRUPT;
        }
        rc = mds_bp_rebuild_part_bloom(pbase, srt.blooms + (size_t)i * MDS_BP_BLOOM_BYTES, &b64s[i]);
        if (rc != BPT_OK) {
            bpt_part_release_ro(st, pid);
            free(stage);
            free(b64s);
            return rc;
        }
        const mds_bp_part_hdr_t* ph = mds_bp_phdr_const(pbase);
        uint32_t cnt = ph->count;
        total_sz += cnt;
        srt.part_ids[i] = pid;
        srt.cum_counts[i] = total_sz;
        srt.min_keys[i] = ph->min_key;
        srt.max_keys[i] = ph->max_key;
        srt.aux_agg[i] = ph->aux_agg;
        if (cnt > 0u) {
            if (!have_first) {
                first_k = ph->min_key;
                have_first = 1;
            }
            last_k = ph->max_key;
        }
        bpt_part_release_ro(st, pid);
    }

    rc = bpt_store_routing_resize(st, lay.total_bytes);
    if (rc != BPT_OK) {
        free(stage);
        free(b64s);
        return rc;
    }
    void* rbase = bpt_store_routing_ptr(st, NULL);
    memcpy(rbase, stage, lay.total_bytes);
    free(stage);

    for (uint32_t i = 0u; i < np; i++) {
        uint32_t pid = pids[i];
        void* pbase = NULL;
        if (bpt_part_acquire_rw(st, pid, &pbase) == BPT_OK) {
            mds_bp_sync_part_meta(st, NULL, i, pid, pbase, b64s[i], 1);
            bpt_part_release_rw(st, pid, 1);
        }
    }
    free(b64s);

    mds_bpt_smeta_t* sm = mds_bpt_smeta(st);
    sm->num_parts = np;
    sm->size = total_sz;
    sm->first_key = have_first ? first_k : 0u;
    sm->last_key = have_first ? last_k : 0u;
    bpt_store_mark_routing_dirty(st, 0u, lay.total_bytes);
    bpt_store_mark_meta_dirty(st);
    return BPT_OK;
}

typedef struct {
    uint32_t part_idx;
    uint32_t leaf_page;
    uint32_t val_idx;
    uint32_t pad;
    bpt_dval_t old_dv;
    bpt_dval_t fresh_dv;
} mds_bp_swap_t;

_Static_assert(sizeof(mds_bp_swap_t) == 48, "mds_bp_swap_t must be 48 bytes");

int mds_bpt_compact(bpt_store_t* st)
{
    if (!st)
        return BPT_ERR_INVALID;
    if (bpt_store_is_readonly(st))
        return BPT_ERR_RDONLY;
    mds_bp_rt_t rt;
    int rc = mds_bp_rt_get_const(st, &rt);
    if (rc != BPT_OK || rt.hdr->num_parts == 0u)
        return rc;

    uint32_t psize = bpt_store_part_size(st);
    uint32_t mode = rt.hdr->mode;
    uint32_t lcap = mds_bp_leaf_cap(mode);
    uint32_t dpages = mds_bp_dir_pages(psize);
    uint32_t max_leaves = (psize / BPT_PAGE_SIZE) - dpages;
    uint64_t part_max_items = (uint64_t)max_leaves * (uint64_t)lcap;
    uint64_t merge_budget = (part_max_items * 85u) / 100u;
    int has_vals = (mode != (uint32_t)MDS_BPT_SET);
    int has_aux = (mode == (uint32_t)MDS_BPT_INTERVAL || mode == (uint32_t)MDS_BPT_XARRAY);

    uint32_t np = rt.hdr->num_parts;
    uint32_t* pids = (uint32_t*)calloc((size_t)np, sizeof(uint32_t));
    if (!pids)
        return BPT_ERR_OOM;
    memcpy(pids, rt.part_ids, (size_t)np * sizeof(uint32_t));

    int mutated_parts = 0;

    // Pass 1: Drop empty partitions and repack sparse leaves sequentially from page dpages
    uint32_t keep = 0u;
    for (uint32_t i = 0u; i < np; i++) {
        uint32_t pid = pids[i];
        void* pbase = NULL;
        rc = bpt_part_acquire_rw(st, pid, &pbase);
        if (rc != BPT_OK) {
            for (uint32_t j = i; j < np; j++)
                pids[keep++] = pids[j];
            np = keep;
            goto rebuild_rt;
        }
        if (!mds_bp_part_valid(st, pid, pbase)) {
            bpt_part_release_rw(st, pid, 0);
            for (uint32_t j = i; j < np; j++)
                pids[keep++] = pids[j];
            np = keep;
            rc = BPT_ERR_CORRUPT;
            goto rebuild_rt;
        }
        mds_bp_part_hdr_t* ph = mds_bp_phdr(pbase);
        uint32_t cnt = ph->count;
        if (cnt == 0u && (keep > 0u || i + 1u < np)) {
            bpt_part_release_rw(st, pid, 0);
            (void)bpt_part_free(st, pid);
            mutated_parts = 1;
            continue;
        }
        uint32_t min_leaves = cnt ? ((cnt + lcap - 1u) / lcap) : 1u;
        uint32_t min_page = dpages + min_leaves - 1u;
        if (ph->num_leaves > min_leaves || ph->max_page_used > min_page) {
            size_t an = cnt ? (size_t)cnt : 1u;
            uint64_t* ks = (uint64_t*)calloc(an, sizeof(uint64_t));
            bpt_dval_t* vs = has_vals ? (bpt_dval_t*)calloc(an, sizeof(bpt_dval_t)) : NULL;
            uint64_t* ax = has_aux ? (uint64_t*)calloc(an, sizeof(uint64_t)) : NULL;
            if (!ks || (has_vals && !vs) || (has_aux && !ax)) {
                free(ks);
                free(vs);
                free(ax);
                bpt_part_release_rw(st, pid, 0);
                for (uint32_t j = i; j < np; j++)
                    pids[keep++] = pids[j];
                np = keep;
                rc = BPT_ERR_OOM;
                goto rebuild_rt;
            }
            uint32_t got = 0u;
            rc = mds_bp_extract_part(st, pid, pbase, ks, vs, ax, cnt, &got);
            if (rc == BPT_OK) {
                mds_bp_populate_part(st, pid, pbase, psize, mode, ks, vs, ax, got);
                mutated_parts = 1;
            }
            free(ks);
            free(vs);
            free(ax);
            bpt_part_release_rw(st, pid, rc == BPT_OK);
            if (rc != BPT_OK) {
                for (uint32_t j = i; j < np; j++)
                    pids[keep++] = pids[j];
                np = keep;
                goto rebuild_rt;
            }
        } else {
            bpt_part_release_rw(st, pid, 0);
        }
        pids[keep++] = pid;
    }
    np = keep;

    // Pass 2: Merge adjacent sparse partitions whenever combined count <= 85% of partition capacity
    uint32_t out_n = 0u;
    for (uint32_t i = 0u; i < np; i++) {
        if (out_n == 0u) {
            pids[out_n++] = pids[i];
            continue;
        }
        uint32_t pid0 = pids[out_n - 1u];
        uint32_t pid1 = pids[i];
        void* p0 = NULL;
        void* p1 = NULL;
        rc = bpt_part_acquire_rw(st, pid0, &p0);
        if (rc != BPT_OK) {
            for (uint32_t j = i; j < np; j++)
                pids[out_n++] = pids[j];
            np = out_n;
            goto rebuild_rt;
        }
        rc = bpt_part_acquire_rw(st, pid1, &p1);
        if (rc != BPT_OK) {
            bpt_part_release_rw(st, pid0, 0);
            for (uint32_t j = i; j < np; j++)
                pids[out_n++] = pids[j];
            np = out_n;
            goto rebuild_rt;
        }
        if (!mds_bp_part_valid(st, pid0, p0) || !mds_bp_part_valid(st, pid1, p1)) {
            bpt_part_release_rw(st, pid1, 0);
            bpt_part_release_rw(st, pid0, 0);
            for (uint32_t j = i; j < np; j++)
                pids[out_n++] = pids[j];
            np = out_n;
            rc = BPT_ERR_CORRUPT;
            goto rebuild_rt;
        }
        uint32_t c0 = mds_bp_phdr_const(p0)->count;
        uint32_t c1 = mds_bp_phdr_const(p1)->count;
        uint64_t comb = (uint64_t)c0 + (uint64_t)c1;
        if (comb <= merge_budget && comb <= part_max_items) {
            size_t an = comb ? (size_t)comb : 1u;
            uint64_t* ks = (uint64_t*)calloc(an, sizeof(uint64_t));
            bpt_dval_t* vs = has_vals ? (bpt_dval_t*)calloc(an, sizeof(bpt_dval_t)) : NULL;
            uint64_t* ax = has_aux ? (uint64_t*)calloc(an, sizeof(uint64_t)) : NULL;
            if (!ks || (has_vals && !vs) || (has_aux && !ax)) {
                free(ks);
                free(vs);
                free(ax);
                bpt_part_release_rw(st, pid1, 0);
                bpt_part_release_rw(st, pid0, 0);
                for (uint32_t j = i; j < np; j++)
                    pids[out_n++] = pids[j];
                np = out_n;
                rc = BPT_ERR_OOM;
                goto rebuild_rt;
            }
            uint32_t g0 = 0u, g1 = 0u;
            rc = mds_bp_extract_part(st, pid0, p0, ks, vs, ax, c0, &g0);
            if (rc == BPT_OK)
                rc = mds_bp_extract_part(st, pid1, p1, ks + g0, vs ? vs + g0 : NULL, ax ? ax + g0 : NULL, c1, &g1);
            if (rc == BPT_OK)
                mds_bp_populate_part(st, pid0, p0, psize, mode, ks, vs, ax, g0 + g1);
            free(ks);
            free(vs);
            free(ax);
            bpt_part_release_rw(st, pid1, 0);
            bpt_part_release_rw(st, pid0, rc == BPT_OK);
            if (rc != BPT_OK) {
                for (uint32_t j = i; j < np; j++)
                    pids[out_n++] = pids[j];
                np = out_n;
                goto rebuild_rt;
            }
            (void)bpt_part_free(st, pid1);
            mutated_parts = 1;
        } else {
            bpt_part_release_rw(st, pid1, 0);
            bpt_part_release_rw(st, pid0, 0);
            pids[out_n++] = pid1;
        }
    }
    np = out_n;

    // Pass 3: Defragment external dval value blobs when fragmented (> 1 wasted blob partition)
    if (has_vals) {
        uint32_t pcnt = bpt_store_part_count(st);
        uint8_t* bseen = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
        uint64_t live_blob_bytes = 0u;
        uint64_t n_blob_parts = 0u;
        if (bseen) {
            for (uint32_t i = 0u; i < np && rc == BPT_OK; i++) {
                const void* pbase = NULL;
                rc = bpt_part_acquire_ro(st, pids[i], &pbase);
                if (rc != BPT_OK)
                    break;
                if (!mds_bp_part_valid(st, pids[i], pbase)) {
                    bpt_part_release_ro(st, pids[i]);
                    rc = BPT_ERR_CORRUPT;
                    break;
                }
                const mds_bp_part_hdr_t* ph = mds_bp_phdr_const(pbase);
                const mds_bp_leaf_dir_t* dir = mds_bp_dir_const(pbase);
                uint32_t nl = ph->num_leaves;
                for (uint32_t l = 0u; l < nl; l++) {
                    if (!mds_bp_leaf_valid(pbase, ph, &dir[l])) {
                        rc = BPT_ERR_CORRUPT;
                        break;
                    }
                    const void* leaf = mds_bp_leaf_ptr_const(pbase, dir[l].leaf_page);
                    const bpt_dval_t* vals = mds_bp_leaf_vals_const(leaf, mode);
                    uint32_t lcnt = dir[l].count;
                    for (uint32_t k = 0u; k < lcnt; k++) {
                        bpt_dval_t v = vals[k];
                        if (bpt_dval_is_ref(v)) {
                            uint32_t bpid = bpt_dval_ref_part(v);
                            uint32_t blen = bpt_dval_ref_len(v);
                            live_blob_bytes += (uint64_t)blen + 16u;
                            if (bpid < pcnt && !bseen[bpid]) {
                                bseen[bpid] = 1u;
                                n_blob_parts++;
                            }
                            if ((bpt_dval_meta(v) & BPT_VAL_META_CHUNKED) != 0u && blen > psize)
                                n_blob_parts += (uint64_t)(blen / psize);
                        }
                    }
                }
                bpt_part_release_ro(st, pids[i]);
            }
            free(bseen);
        }
        if (rc == BPT_OK && n_blob_parts > 0u && n_blob_parts * (uint64_t)psize > live_blob_bytes + (uint64_t)psize) {
            uint32_t new_active = BPT_INVALID_ID;
            mds_bp_swap_t* swaps = NULL;
            size_t n_swaps = 0u, cap_swaps = 0u;
            for (uint32_t i = 0u; i < np && rc == BPT_OK; i++) {
                uint32_t pid = pids[i];
                void* pbase = NULL;
                rc = bpt_part_acquire_rw(st, pid, &pbase);
                if (rc != BPT_OK)
                    break;
                if (!mds_bp_part_valid(st, pid, pbase)) {
                    bpt_part_release_rw(st, pid, 0);
                    rc = BPT_ERR_CORRUPT;
                    break;
                }
                mds_bp_part_hdr_t* ph = mds_bp_phdr(pbase);
                const mds_bp_leaf_dir_t* dir = mds_bp_dir_const(pbase);
                uint32_t nl = ph->num_leaves;
                int dirty = 0;
                for (uint32_t l = 0u; l < nl && rc == BPT_OK; l++) {
                    if (!mds_bp_leaf_valid(pbase, ph, &dir[l])) {
                        rc = BPT_ERR_CORRUPT;
                        break;
                    }
                    void* leaf = mds_bp_leaf_ptr(pbase, dir[l].leaf_page);
                    bpt_dval_t* vals = mds_bp_leaf_vals(leaf, mode);
                    uint32_t lcnt = dir[l].count;
                    for (uint32_t k = 0u; k < lcnt; k++) {
                        bpt_dval_t cur = vals[k];
                        if (bpt_dval_is_ref(cur)) {
                            if (n_swaps == cap_swaps) {
                                size_t nc = cap_swaps ? (cap_swaps << 1) : 64u;
                                if (nc > SIZE_MAX / sizeof(mds_bp_swap_t)) {
                                    rc = BPT_ERR_OOM;
                                    break;
                                }
                                mds_bp_swap_t* nr = swaps ? (mds_bp_swap_t*)realloc(swaps, nc * sizeof(mds_bp_swap_t))
                                                          : (mds_bp_swap_t*)malloc(nc * sizeof(mds_bp_swap_t));
                                if (!nr) {
                                    rc = BPT_ERR_OOM;
                                    break;
                                }
                                swaps = nr;
                                cap_swaps = nc;
                            }
                            bpt_dval_t fresh = bpt_dval_undef();
                            rc = bpt_dval_clone(st, &new_active, cur, &fresh);
                            if (rc != BPT_OK)
                                break;
                            swaps[n_swaps].part_idx = i;
                            swaps[n_swaps].leaf_page = dir[l].leaf_page;
                            swaps[n_swaps].val_idx = k;
                            swaps[n_swaps].pad = 0u;
                            swaps[n_swaps].old_dv = cur;
                            swaps[n_swaps].fresh_dv = fresh;
                            n_swaps++;
                            vals[k] = fresh;
                            dirty = 1;
                        }
                    }
                }
                bpt_part_release_rw(st, pid, dirty);
            }
            if (rc == BPT_OK) {
                for (size_t s = 0u; s < n_swaps; s++)
                    bpt_dval_release(st, swaps[s].old_dv);
                if (new_active != BPT_INVALID_ID)
                    mds_bpt_smeta(st)->active_blob_part = new_active;
            } else {
                for (size_t s = 0u; s < n_swaps; s++) {
                    void* pbase = NULL;
                    if (bpt_part_acquire_rw(st, pids[swaps[s].part_idx], &pbase) == BPT_OK) {
                        void* leaf = mds_bp_leaf_ptr(pbase, swaps[s].leaf_page);
                        mds_bp_leaf_vals(leaf, mode)[swaps[s].val_idx] = swaps[s].old_dv;
                        bpt_part_release_rw(st, pids[swaps[s].part_idx], 1);
                    }
                    bpt_dval_release(st, swaps[s].fresh_dv);
                }
            }
            free(swaps);
        }
    }

rebuild_rt:
    // Pass 4: Rebuild clean idx.mds SoA routing + fresh Split-Block Blooms
    {
        int rrc = (rc == BPT_OK || mutated_parts) ? mds_bp_rebuild_routing(st, pids, np, mode) : BPT_OK;
        free(pids);
        return (rc != BPT_OK) ? rc : rrc;
    }
}
