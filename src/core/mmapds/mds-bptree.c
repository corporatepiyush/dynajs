#include "mds-bptree.h"

#include <stdlib.h>

// Partition-local B+Tree page layout:
// Page 0: mds_bp_part_hdr_t (64B) + sorted leaf directory (entries = (part_size / 4096) - 1)
// Pages 1..max_leaves: 4 KiB sorted leaf pages (KV: 126 entries/leaf; SET: 504 entries/leaf)
#define MDS_BP_LEAF_HDR_BYTES 64u
#define MDS_BP_KV_CAP 126u
#define MDS_BP_SET_CAP 504u
#define MDS_BP_MAX_LEAVES_INLINE 160u

typedef struct {
    uint32_t magic;
    uint32_t mode;
    uint32_t count;
    uint32_t num_leaves;
    uint32_t max_leaves;
    uint32_t reserved0;
    uint64_t min_key;
    uint64_t max_key;
    uint64_t max_hi;
    uint64_t reserved[2];
} mds_bp_part_hdr_t;

_Static_assert(sizeof(mds_bp_part_hdr_t) == 64, "mds_bp_part_hdr_t must be 64 bytes");

typedef struct {
    uint32_t leaf_page;
    uint32_t count;
    uint64_t min_key;
    uint64_t max_key;
    uint64_t max_hi;
} mds_bp_leaf_dir_t;

_Static_assert(sizeof(mds_bp_leaf_dir_t) == 32, "mds_bp_leaf_dir_t must be 32 bytes");

typedef struct {
    uint32_t magic;
    uint32_t count;
    uint32_t reserved[14];
} mds_bp_leaf_hdr_t;

_Static_assert(sizeof(mds_bp_leaf_hdr_t) == 64, "mds_bp_leaf_hdr_t must be 64 bytes");

typedef struct {
    uint64_t key;
    uint64_t aux_hi;
    dval_t val;
} mds_bp_kv_t;

_Static_assert(sizeof(mds_bp_kv_t) == 32, "mds_bp_kv_t must be 32 bytes");

static mds_bpt_smeta_t* mds_bpt_smeta(mds_store_t* st)
{
    return (mds_bpt_smeta_t*)mds_store_smeta(st);
}

static const mds_bpt_smeta_t* mds_bpt_smeta_const(const mds_store_t* st)
{
    return (const mds_bpt_smeta_t*)mds_store_smeta_const(st);
}

static uint32_t mds_bp_leaf_cap(uint32_t mode)
{
    return (mode == (uint32_t)MDS_BPT_SET) ? MDS_BP_SET_CAP : MDS_BP_KV_CAP;
}

static uint32_t mds_bp_dir_pages(uint32_t psize)
{
    uint32_t total_pages = psize / MDS_PAGE_SIZE;
    // Dir header (64B) + up to total_pages * 32B fits in 1 page up to 126 leaves, or N dir pages for large partitions
    uint32_t dbytes = (uint32_t)sizeof(mds_bp_part_hdr_t) + total_pages * (uint32_t)sizeof(mds_bp_leaf_dir_t);
    uint32_t dpages = (dbytes + MDS_PAGE_SIZE - 1u) / MDS_PAGE_SIZE;
    if (dpages >= total_pages)
        dpages = 1u;
    return dpages;
}

static mds_bp_leaf_dir_t* mds_bp_dir(void* pbase)
{
    return (mds_bp_leaf_dir_t*)(void*)((uint8_t*)pbase + sizeof(mds_bp_part_hdr_t));
}

static const mds_bp_leaf_dir_t* mds_bp_dir_const(const void* pbase)
{
    return (const mds_bp_leaf_dir_t*)(const void*)((const uint8_t*)pbase + sizeof(mds_bp_part_hdr_t));
}

static void* mds_bp_leaf_ptr(void* pbase, uint32_t page_idx)
{
    return (uint8_t*)pbase + (size_t)page_idx * MDS_PAGE_SIZE;
}

static const void* mds_bp_leaf_ptr_const(const void* pbase, uint32_t page_idx)
{
    return (const uint8_t*)pbase + (size_t)page_idx * MDS_PAGE_SIZE;
}

static mds_bp_kv_t* mds_bp_leaf_kvs(void* leaf)
{
    return (mds_bp_kv_t*)(void*)((uint8_t*)leaf + MDS_BP_LEAF_HDR_BYTES);
}

static const mds_bp_kv_t* mds_bp_leaf_kvs_const(const void* leaf)
{
    return (const mds_bp_kv_t*)(const void*)((const uint8_t*)leaf + MDS_BP_LEAF_HDR_BYTES);
}

static uint64_t* mds_bp_leaf_set_keys(void* leaf)
{
    return (uint64_t*)(void*)((uint8_t*)leaf + MDS_BP_LEAF_HDR_BYTES);
}

static const uint64_t* mds_bp_leaf_set_keys_const(const void* leaf)
{
    return (const uint64_t*)(const void*)((const uint8_t*)leaf + MDS_BP_LEAF_HDR_BYTES);
}

static uint64_t mds_bp_leaf_key_at(const void* leaf, uint32_t mode, uint32_t i)
{
    return (mode == (uint32_t)MDS_BPT_SET) ? mds_bp_leaf_set_keys_const(leaf)[i] : mds_bp_leaf_kvs_const(leaf)[i].key;
}

static void mds_bp_init_part_buf(void* pbase, uint32_t psize, uint32_t mode)
{
    mds_bp_part_hdr_t* ph = (mds_bp_part_hdr_t*)pbase;
    memset(ph, 0, sizeof(*ph));
    uint32_t total_pages = psize / MDS_PAGE_SIZE;
    uint32_t dpages = mds_bp_dir_pages(psize);
    ph->magic = MDS_BPT_MAGIC;
    ph->mode = mode;
    ph->count = 0u;
    ph->num_leaves = 1u;
    ph->max_leaves = total_pages - dpages;
    ph->reserved0 = dpages;
    mds_bp_leaf_dir_t* dir = mds_bp_dir(pbase);
    memset(&dir[0], 0, sizeof(dir[0]));
    dir[0].leaf_page = dpages;
    mds_bp_leaf_hdr_t* lh = (mds_bp_leaf_hdr_t*)mds_bp_leaf_ptr(pbase, dpages);
    memset(lh, 0, sizeof(*lh));
    lh->magic = MDS_BPT_MAGIC;
}

// Binary search first index i in [0, n) with key[i] >= target
static uint32_t mds_bp_leaf_lower_bound(const void* leaf, uint32_t mode, uint32_t n, uint64_t target)
{
    uint32_t lo = 0u, hi = n;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (mds_bp_leaf_key_at(leaf, mode, mid) < target)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo;
}

// Binary search leaf directory inside partition for leaf slot owning target
static uint32_t mds_bp_find_leaf_slot(const mds_bp_part_hdr_t* ph, const mds_bp_leaf_dir_t* dir, uint64_t key)
{
    uint32_t lo = 0u, hi = ph->num_leaves;
    while (lo + 1u < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (dir[mid].count > 0u && dir[mid].min_key <= key)
            lo = mid;
        else
            hi = mid;
    }
    return lo;
}

// Binary search meta.mds order_idx[] for partition slot owning key
static uint32_t mds_bpt_find_part_slot(const mds_store_t* st, uint64_t key)
{
    const mds_bpt_smeta_t* sm = mds_bpt_smeta_const(st);
    const uint32_t* order = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t lo = 0u, hi = sm->num_parts;
    while (lo + 1u < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        const mds_part_entry_t* pe = mds_store_part_entry_const(st, order[mid]);
        if (pe && pe->item_count > 0u && pe->key_lo <= key)
            lo = mid;
        else
            hi = mid;
    }
    return lo;
}

static void mds_bp_refresh_part_meta(mds_store_t* st, uint32_t pid, const void* pbase)
{
    const mds_bp_part_hdr_t* ph = (const mds_bp_part_hdr_t*)pbase;
    mds_part_entry_t* pe = mds_store_part_entry(st, pid);
    if (!pe)
        return;
    pe->item_count = ph->count;
    pe->key_lo = ph->min_key;
    pe->key_hi = ph->max_key;
    pe->aux = ph->max_hi;
}

static void mds_bp_recalc_part_bounds(void* pbase)
{
    mds_bp_part_hdr_t* ph = (mds_bp_part_hdr_t*)pbase;
    const mds_bp_leaf_dir_t* dir = mds_bp_dir_const(pbase);
    uint32_t nl = ph->num_leaves;
    if (nl == 0u || ph->count == 0u) {
        ph->min_key = 0u;
        ph->max_key = 0u;
        ph->max_hi = 0u;
        return;
    }
    if (ph->mode != (uint32_t)MDS_BPT_INTERVAL && dir[0].count > 0u && dir[nl - 1u].count > 0u) {
        ph->min_key = dir[0].min_key;
        ph->max_key = dir[nl - 1u].max_key;
        ph->max_hi = ph->max_key;
        return;
    }
    uint64_t mhi = 0u;
    int first = 1;
    for (uint32_t i = 0; i < nl; i++) {
        if (dir[i].count == 0u)
            continue;
        if (first) {
            ph->min_key = dir[i].min_key;
            first = 0;
        }
        ph->max_key = dir[i].max_key;
        if (dir[i].max_hi > mhi)
            mhi = dir[i].max_hi;
    }
    if (first) {
        ph->min_key = 0u;
        ph->max_key = 0u;
    }
    ph->max_hi = mhi;
}

static void mds_bp_recalc_leaf_dir(void* pbase, uint32_t lslot)
{
    mds_bp_part_hdr_t* ph = (mds_bp_part_hdr_t*)pbase;
    mds_bp_leaf_dir_t* d = &mds_bp_dir(pbase)[lslot];
    const void* leaf = mds_bp_leaf_ptr_const(pbase, d->leaf_page);
    const mds_bp_leaf_hdr_t* lh = (const mds_bp_leaf_hdr_t*)leaf;
    d->count = lh->count;
    if (lh->count == 0u) {
        d->min_key = 0u;
        d->max_key = 0u;
        d->max_hi = 0u;
        return;
    }
    d->min_key = mds_bp_leaf_key_at(leaf, ph->mode, 0u);
    d->max_key = mds_bp_leaf_key_at(leaf, ph->mode, lh->count - 1u);
    if (ph->mode == (uint32_t)MDS_BPT_INTERVAL) {
        const mds_bp_kv_t* kvs = mds_bp_leaf_kvs_const(leaf);
        uint64_t mh = 0u;
        for (uint32_t i = 0; i < lh->count; i++) {
            if (kvs[i].aux_hi > mh)
                mh = kvs[i].aux_hi;
        }
        d->max_hi = mh;
    } else {
        d->max_hi = d->max_key;
    }
}

static uint32_t mds_bp_alloc_leaf_page(const void* pbase)
{
    const mds_bp_part_hdr_t* ph = (const mds_bp_part_hdr_t*)pbase;
    uint32_t dpages = ph->reserved0;
    if (dpages == 0u)
        dpages = mds_bp_dir_pages((ph->max_leaves + 1u) * MDS_PAGE_SIZE);
    uint32_t max_l = ph->max_leaves;
    const mds_bp_leaf_dir_t* dir = mds_bp_dir_const(pbase);
    // O(max_leaves) bitset scan (max_leaves <= 4096 at 16 MiB partition -> 64 uint64_t words)
    if (max_l <= 4096u) {
        uint64_t used[64];
        uint32_t nw = (max_l + 63u) >> 6;
        memset(used, 0, (size_t)nw * sizeof(uint64_t));
        uint32_t nl = ph->num_leaves;
        for (uint32_t i = 0; i < nl; i++) {
            uint32_t lp = dir[i].leaf_page;
            if (lp >= dpages && lp - dpages < max_l) {
                uint32_t idx = lp - dpages;
                used[idx >> 6] |= 1ull << (idx & 63u);
            }
        }
        for (uint32_t w = 0; w < nw; w++) {
            uint64_t inv = ~used[w];
            if (inv != 0u) {
                uint32_t idx = (w << 6) + (uint32_t)__builtin_ctzll(inv);
                if (idx < max_l)
                    return dpages + idx;
            }
        }
        return MDS_INVALID_ID;
    }
    for (uint32_t p = dpages; p < dpages + max_l; p++) {
        int used = 0;
        for (uint32_t i = 0; i < ph->num_leaves; i++) {
            if (dir[i].leaf_page == p) {
                used = 1;
                break;
            }
        }
        if (!used)
            return p;
    }
    return MDS_INVALID_ID;
}

static int mds_bp_split_leaf(void* pbase, uint32_t lslot)
{
    mds_bp_part_hdr_t* ph = (mds_bp_part_hdr_t*)pbase;
    if (ph->num_leaves >= ph->max_leaves)
        return MDS_ERR_FULL;
    uint32_t new_page = mds_bp_alloc_leaf_page(pbase);
    if (new_page == MDS_INVALID_ID)
        return MDS_ERR_FULL;

    mds_bp_leaf_dir_t* dir = mds_bp_dir(pbase);
    void* l0 = mds_bp_leaf_ptr(pbase, dir[lslot].leaf_page);
    void* l1 = mds_bp_leaf_ptr(pbase, new_page);
    mds_bp_leaf_hdr_t* lh0 = (mds_bp_leaf_hdr_t*)l0;
    mds_bp_leaf_hdr_t* lh1 = (mds_bp_leaf_hdr_t*)l1;
    memset(lh1, 0, sizeof(*lh1));
    lh1->magic = MDS_BPT_MAGIC;

    uint32_t left_n = lh0->count / 2u;
    uint32_t right_n = lh0->count - left_n;
    if (ph->mode == (uint32_t)MDS_BPT_SET) {
        uint64_t* k0 = mds_bp_leaf_set_keys(l0);
        uint64_t* k1 = mds_bp_leaf_set_keys(l1);
        memcpy(k1, k0 + left_n, (size_t)right_n * sizeof(uint64_t));
    } else {
        mds_bp_kv_t* kv0 = mds_bp_leaf_kvs(l0);
        mds_bp_kv_t* kv1 = mds_bp_leaf_kvs(l1);
        memcpy(kv1, kv0 + left_n, (size_t)right_n * sizeof(mds_bp_kv_t));
    }
    lh0->count = left_n;
    lh1->count = right_n;

    if (lslot + 1u < ph->num_leaves) {
        memmove(&dir[lslot + 2u], &dir[lslot + 1u],
            (size_t)(ph->num_leaves - lslot - 1u) * sizeof(mds_bp_leaf_dir_t));
    }
    ph->num_leaves++;
    memset(&dir[lslot + 1u], 0, sizeof(dir[lslot + 1u]));
    dir[lslot + 1u].leaf_page = new_page;
    mds_bp_recalc_leaf_dir(pbase, lslot);
    mds_bp_recalc_leaf_dir(pbase, lslot + 1u);
    return MDS_OK;
}

// Split ONLY one full partition into two half-full sorted partitions and update meta.mds order_idx[]
static int mds_bpt_split_part(mds_store_t* st, uint32_t part_slot)
{
    uint32_t psize = mds_store_part_size(st);
    const uint32_t* order_ro = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t pid0 = order_ro[part_slot];

    void* p0 = NULL;
    int rc = mds_part_acquire_rw(st, pid0, &p0);
    if (rc != MDS_OK)
        return rc;

    mds_bp_part_hdr_t* ph0 = (mds_bp_part_hdr_t*)p0;
    uint32_t mode = ph0->mode;
    uint32_t total_items = ph0->count;
    mds_bp_kv_t* all_kv = NULL;
    uint64_t* all_set = NULL;
    if (mode == (uint32_t)MDS_BPT_SET) {
        all_set = (uint64_t*)calloc((size_t)(total_items ? total_items : 1u), sizeof(uint64_t));
        if (!all_set) {
            mds_part_release_rw(st, pid0, 0);
            return MDS_ERR_OOM;
        }
    } else {
        all_kv = (mds_bp_kv_t*)calloc((size_t)(total_items ? total_items : 1u), sizeof(mds_bp_kv_t));
        if (!all_kv) {
            mds_part_release_rw(st, pid0, 0);
            return MDS_ERR_OOM;
        }
    }

    const mds_bp_leaf_dir_t* dir0 = mds_bp_dir_const(p0);
    uint32_t total_pages = psize / MDS_PAGE_SIZE;
    uint32_t lcap = mds_bp_leaf_cap(mode);
    uint32_t pos = 0u;
    for (uint32_t i = 0; i < ph0->num_leaves; i++) {
        if (dir0[i].leaf_page >= total_pages || dir0[i].count > lcap || dir0[i].count > total_items - pos) {
            free(all_kv);
            free(all_set);
            mds_part_release_rw(st, pid0, 0);
            return MDS_ERR_CORRUPT;
        }
        const void* leaf = mds_bp_leaf_ptr_const(p0, dir0[i].leaf_page);
        uint32_t c = dir0[i].count;
        if (c == 0u)
            continue;
        if (mode == (uint32_t)MDS_BPT_SET)
            memcpy(all_set + pos, mds_bp_leaf_set_keys_const(leaf), (size_t)c * sizeof(uint64_t));
        else
            memcpy(all_kv + pos, mds_bp_leaf_kvs_const(leaf), (size_t)c * sizeof(mds_bp_kv_t));
        pos += c;
    }

    uint32_t pid1 = MDS_INVALID_ID;
    rc = mds_part_alloc(st, MDS_PART_ACTIVE | MDS_PART_HAS_BLOOM, &pid1);
    if (rc != MDS_OK) {
        free(all_kv);
        free(all_set);
        mds_part_release_rw(st, pid0, 0);
        return rc;
    }
    void* p1 = NULL;
    rc = mds_part_acquire_rw(st, pid1, &p1);
    if (rc != MDS_OK) {
        free(all_kv);
        free(all_set);
        (void)mds_part_free(st, pid1);
        mds_part_release_rw(st, pid0, 0);
        return rc;
    }

    // Reserve routing table slot BEFORE mutating p0 so resize failure leaves p0 intact
    mds_bpt_smeta_t* sm = mds_bpt_smeta(st);
    uint32_t old_np = sm->num_parts;
    uint32_t new_np = old_np + 1u;
    rc = mds_store_routing_resize(st, (size_t)new_np * sizeof(uint32_t));
    if (rc != MDS_OK) {
        free(all_kv);
        free(all_set);
        mds_part_release_rw(st, pid1, 0);
        (void)mds_part_free(st, pid1);
        mds_part_release_rw(st, pid0, 0);
        return rc;
    }

    mds_bp_init_part_buf(p0, psize, mode);
    mds_bp_init_part_buf(p1, psize, mode);

    uint32_t left_n = pos / 2u;
    uint32_t dpages = mds_bp_dir_pages(psize);

    // Populate half into p0 and half into p1 sequentially
    uint64_t blooms[2] = { 0u, 0u };
    void* targets[2] = { p0, p1 };
    uint32_t starts[2] = { 0u, left_n };
    uint32_t counts[2] = { left_n, pos - left_n };

    for (int side = 0; side < 2; side++) {
        void* pt = targets[side];
        mds_bp_part_hdr_t* ph = (mds_bp_part_hdr_t*)pt;
        mds_bp_leaf_dir_t* dir = mds_bp_dir(pt);
        uint32_t rem = counts[side];
        uint32_t off = starts[side];
        uint32_t li = 0u;
        ph->count = rem;
        while (rem > 0u) {
            uint32_t take = rem > lcap ? lcap : rem;
            uint32_t page = dpages + li;
            dir[li].leaf_page = page;
            void* leaf = mds_bp_leaf_ptr(pt, page);
            mds_bp_leaf_hdr_t* lh = (mds_bp_leaf_hdr_t*)leaf;
            memset(lh, 0, sizeof(*lh));
            lh->magic = MDS_BPT_MAGIC;
            lh->count = take;
            if (mode == (uint32_t)MDS_BPT_SET) {
                memcpy(mds_bp_leaf_set_keys(leaf), all_set + off, (size_t)take * sizeof(uint64_t));
                for (uint32_t k = 0; k < take; k++)
                    (void)mds_bloom64_add(&blooms[side], mds_mix64(all_set[off + k]));
            } else {
                memcpy(mds_bp_leaf_kvs(leaf), all_kv + off, (size_t)take * sizeof(mds_bp_kv_t));
                for (uint32_t k = 0; k < take; k++)
                    (void)mds_bloom64_add(&blooms[side], mds_mix64(all_kv[off + k].key));
            }
            mds_bp_recalc_leaf_dir(pt, li);
            li++;
            off += take;
            rem -= take;
        }
        ph->num_leaves = li ? li : 1u;
        mds_bp_recalc_part_bounds(pt);
    }

    free(all_kv);
    free(all_set);

    uint32_t* order = (uint32_t*)mds_store_routing_ptr(st, NULL);
    if (part_slot + 1u < old_np)
        memmove(&order[part_slot + 2u], &order[part_slot + 1u],
            (size_t)(old_np - part_slot - 1u) * sizeof(uint32_t));
    order[part_slot + 1u] = pid1;
    sm = mds_bpt_smeta(st);
    sm->num_parts = new_np;

    mds_bp_refresh_part_meta(st, pid0, p0);
    mds_bp_refresh_part_meta(st, pid1, p1);
    mds_store_part_entry(st, pid0)->bloom64 = blooms[0];
    mds_store_part_entry(st, pid1)->bloom64 = blooms[1];
    mds_store_mark_meta_dirty(st);

    mds_part_release_rw(st, pid1, 1);
    mds_part_release_rw(st, pid0, 1);
    return MDS_OK;
}

int mds_bpt_init(mds_store_t* st, mds_bpt_mode_t mode)
{
    if (!st)
        return MDS_ERR_INVALID;
    mds_bpt_smeta_t* sm = mds_bpt_smeta(st);
    if (sm->magic == MDS_BPT_MAGIC)
        return MDS_OK;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;

    uint32_t pid = MDS_INVALID_ID;
    int rc = mds_part_alloc(st, MDS_PART_ACTIVE | MDS_PART_HAS_BLOOM, &pid);
    if (rc != MDS_OK)
        return rc;
    void* p0 = NULL;
    rc = mds_part_acquire_rw(st, pid, &p0);
    if (rc != MDS_OK)
        return rc;
    mds_bp_init_part_buf(p0, mds_store_part_size(st), (uint32_t)mode);
    mds_part_release_rw(st, pid, 1);

    rc = mds_store_routing_resize(st, sizeof(uint32_t));
    if (rc != MDS_OK)
        return rc;
    uint32_t* order = (uint32_t*)mds_store_routing_ptr(st, NULL);
    order[0] = pid;

    sm = mds_bpt_smeta(st);
    sm->magic = MDS_BPT_MAGIC;
    sm->mode = (uint32_t)mode;
    sm->size = 0u;
    sm->num_parts = 1u;
    sm->active_blob_part = MDS_INVALID_ID;
    sm->first_key = 0u;
    sm->last_key = 0u;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

uint64_t mds_bpt_size(const mds_store_t* st)
{
    return st ? mds_bpt_smeta_const(st)->size : 0u;
}

uint32_t* mds_bpt_blob_part_ptr(mds_store_t* st)
{
    return &mds_bpt_smeta(st)->active_blob_part;
}

int mds_bpt_get(mds_store_t* st, uint64_t key, dval_t* out_val, uint64_t* out_hi, int* out_found)
{
    if (!st || !out_found)
        return MDS_ERR_INVALID;
    *out_found = 0;
    const mds_bpt_smeta_t* sm = mds_bpt_smeta_const(st);
    if (sm->size == 0u || sm->num_parts == 0u)
        return MDS_OK;

    uint32_t pslot = mds_bpt_find_part_slot(st, key);
    const uint32_t* order = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t pid = order[pslot];
    const mds_part_entry_t* pe = mds_store_part_entry_const(st, pid);
    if (!pe || pe->item_count == 0u || key < pe->key_lo || key > pe->key_hi
        || !mds_bloom64_may_contain(pe->bloom64, mds_mix64(key)))
        return MDS_OK;

    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    const mds_bp_part_hdr_t* ph = (const mds_bp_part_hdr_t*)pbase;
    const mds_bp_leaf_dir_t* dir = mds_bp_dir_const(pbase);
    uint32_t lslot = mds_bp_find_leaf_slot(ph, dir, key);
    const void* leaf = mds_bp_leaf_ptr_const(pbase, dir[lslot].leaf_page);
    uint32_t idx = mds_bp_leaf_lower_bound(leaf, ph->mode, dir[lslot].count, key);
    if (idx < dir[lslot].count && mds_bp_leaf_key_at(leaf, ph->mode, idx) == key) {
        *out_found = 1;
        if (ph->mode != (uint32_t)MDS_BPT_SET) {
            const mds_bp_kv_t* kv = &mds_bp_leaf_kvs_const(leaf)[idx];
            if (out_val)
                *out_val = kv->val;
            if (out_hi)
                *out_hi = kv->aux_hi;
        }
    }
    mds_part_release_ro(st, pid);
    return MDS_OK;
}

int mds_bpt_set(mds_store_t* st, uint64_t key, dval_t val, uint64_t aux_hi, int* out_replaced)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    if (out_replaced)
        *out_replaced = 0;

    for (int attempt = 0; attempt < 8; attempt++) {
        uint32_t pslot = mds_bpt_find_part_slot(st, key);
        const uint32_t* order = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
        uint32_t pid = order[pslot];

        void* pbase = NULL;
        int rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK)
            return rc;

        mds_bp_part_hdr_t* ph = (mds_bp_part_hdr_t*)pbase;
        mds_bp_leaf_dir_t* dir = mds_bp_dir(pbase);
        uint32_t lslot = mds_bp_find_leaf_slot(ph, dir, key);
        void* leaf = mds_bp_leaf_ptr(pbase, dir[lslot].leaf_page);
        mds_bp_leaf_hdr_t* lh = (mds_bp_leaf_hdr_t*)leaf;
        uint32_t idx = mds_bp_leaf_lower_bound(leaf, ph->mode, lh->count, key);

        // Update existing key with store-elision
        if (idx < lh->count && mds_bp_leaf_key_at(leaf, ph->mode, idx) == key) {
            if (out_replaced)
                *out_replaced = 1;
            if (ph->mode == (uint32_t)MDS_BPT_SET) {
                mds_part_release_rw(st, pid, 0);
                return MDS_OK;
            }
            mds_bp_kv_t* kvs = mds_bp_leaf_kvs(leaf);
            int same_val = (!dval_is_ref(kvs[idx].val) && !dval_is_ref(val))
                ? (kvs[idx].val.lo == val.lo && kvs[idx].val.hi == val.hi)
                : dval_eq(st, kvs[idx].val, val);
            if (kvs[idx].aux_hi == aux_hi && same_val) {
                if (dval_is_ref(val) && (val.lo != kvs[idx].val.lo || val.hi != kvs[idx].val.hi))
                    dval_release(st, val);
                mds_part_release_rw(st, pid, 0);
                return MDS_OK;
            }
            dval_t old_val = kvs[idx].val;
            kvs[idx].val = val;
            kvs[idx].aux_hi = aux_hi;
            mds_bp_recalc_leaf_dir(pbase, lslot);
            mds_bp_recalc_part_bounds(pbase);
            mds_bp_refresh_part_meta(st, pid, pbase);
            mds_store_mark_meta_dirty(st);
            mds_part_release_rw(st, pid, 1);
            if (dval_is_ref(old_val) && (old_val.lo != val.lo || old_val.hi != val.hi))
                dval_release(st, old_val);
            return MDS_OK;
        }

        // Split leaf if full; if partition is full, split ONLY this 1 partition
        uint32_t lcap = mds_bp_leaf_cap(ph->mode);
        if (lh->count >= lcap) {
            rc = mds_bp_split_leaf(pbase, lslot);
            if (rc == MDS_ERR_FULL) {
                mds_part_release_rw(st, pid, 0);
                rc = mds_bpt_split_part(st, pslot);
                if (rc != MDS_OK)
                    return rc;
                continue;
            }
            if (rc != MDS_OK) {
                mds_part_release_rw(st, pid, 0);
                return rc;
            }
            lslot = mds_bp_find_leaf_slot(ph, dir, key);
            leaf = mds_bp_leaf_ptr(pbase, dir[lslot].leaf_page);
            lh = (mds_bp_leaf_hdr_t*)leaf;
            idx = mds_bp_leaf_lower_bound(leaf, ph->mode, lh->count, key);
        }

        if (ph->mode == (uint32_t)MDS_BPT_SET) {
            uint64_t* keys = mds_bp_leaf_set_keys(leaf);
            if (idx < lh->count)
                memmove(&keys[idx + 1u], &keys[idx], (size_t)(lh->count - idx) * sizeof(uint64_t));
            keys[idx] = key;
        } else {
            mds_bp_kv_t* kvs = mds_bp_leaf_kvs(leaf);
            if (idx < lh->count)
                memmove(&kvs[idx + 1u], &kvs[idx], (size_t)(lh->count - idx) * sizeof(mds_bp_kv_t));
            kvs[idx].key = key;
            kvs[idx].aux_hi = aux_hi;
            kvs[idx].val = val;
        }
        lh->count++;
        ph->count++;
        mds_bp_recalc_leaf_dir(pbase, lslot);
        mds_bp_recalc_part_bounds(pbase);
        mds_bp_refresh_part_meta(st, pid, pbase);
        (void)mds_bloom64_add(&mds_store_part_entry(st, pid)->bloom64, mds_mix64(key));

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
        mds_store_mark_meta_dirty(st);
        mds_part_release_rw(st, pid, 1);
        return MDS_OK;
    }
    return MDS_ERR_FULL;
}

int mds_bpt_set_aux(mds_store_t* st, uint64_t key, uint64_t aux_hi, int* out_found)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    if (out_found)
        *out_found = 0;

    mds_bpt_smeta_t* sm = mds_bpt_smeta(st);
    if (sm->size == 0u || sm->num_parts == 0u)
        return MDS_OK;

    uint32_t pslot = mds_bpt_find_part_slot(st, key);
    const uint32_t* order = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t pid = order[pslot];
    const mds_part_entry_t* pe = mds_store_part_entry_const(st, pid);
    if (!pe || pe->item_count == 0u || key < pe->key_lo || key > pe->key_hi
        || !mds_bloom64_may_contain(pe->bloom64, mds_mix64(key)))
        return MDS_OK;

    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;

    mds_bp_part_hdr_t* ph = (mds_bp_part_hdr_t*)pbase;
    mds_bp_leaf_dir_t* dir = mds_bp_dir(pbase);
    uint32_t lslot = mds_bp_find_leaf_slot(ph, dir, key);
    void* leaf = mds_bp_leaf_ptr(pbase, dir[lslot].leaf_page);
    mds_bp_leaf_hdr_t* lh = (mds_bp_leaf_hdr_t*)leaf;
    uint32_t idx = mds_bp_leaf_lower_bound(leaf, ph->mode, lh->count, key);
    if (idx >= lh->count || mds_bp_leaf_key_at(leaf, ph->mode, idx) != key) {
        mds_part_release_rw(st, pid, 0);
        return MDS_OK;
    }
    if (out_found)
        *out_found = 1;
    if (ph->mode == (uint32_t)MDS_BPT_SET) {
        mds_part_release_rw(st, pid, 0);
        return MDS_OK;
    }
    mds_bp_kv_t* kvs = mds_bp_leaf_kvs(leaf);
    if (kvs[idx].aux_hi == aux_hi) {
        mds_part_release_rw(st, pid, 0);
        return MDS_OK;
    }
    kvs[idx].aux_hi = aux_hi;
    mds_bp_recalc_leaf_dir(pbase, lslot);
    mds_bp_recalc_part_bounds(pbase);
    mds_bp_refresh_part_meta(st, pid, pbase);
    mds_store_mark_meta_dirty(st);
    mds_part_release_rw(st, pid, 1);
    return MDS_OK;
}

int mds_bpt_del(mds_store_t* st, uint64_t key, int* out_existed)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    if (out_existed)
        *out_existed = 0;

    mds_bpt_smeta_t* sm = mds_bpt_smeta(st);
    if (sm->size == 0u || sm->num_parts == 0u)
        return MDS_OK;

    uint32_t pslot = mds_bpt_find_part_slot(st, key);
    uint32_t* order = (uint32_t*)mds_store_routing_ptr(st, NULL);
    uint32_t pid = order[pslot];
    const mds_part_entry_t* pe = mds_store_part_entry_const(st, pid);
    if (!pe || pe->item_count == 0u || key < pe->key_lo || key > pe->key_hi
        || !mds_bloom64_may_contain(pe->bloom64, mds_mix64(key)))
        return MDS_OK;

    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;

    mds_bp_part_hdr_t* ph = (mds_bp_part_hdr_t*)pbase;
    mds_bp_leaf_dir_t* dir = mds_bp_dir(pbase);
    uint32_t lslot = mds_bp_find_leaf_slot(ph, dir, key);
    void* leaf = mds_bp_leaf_ptr(pbase, dir[lslot].leaf_page);
    mds_bp_leaf_hdr_t* lh = (mds_bp_leaf_hdr_t*)leaf;
    uint32_t idx = mds_bp_leaf_lower_bound(leaf, ph->mode, lh->count, key);
    if (idx >= lh->count || mds_bp_leaf_key_at(leaf, ph->mode, idx) != key) {
        mds_part_release_rw(st, pid, 0);
        return MDS_OK;
    }

    dval_t old_val = dval_undef();
    if (ph->mode == (uint32_t)MDS_BPT_SET) {
        uint64_t* keys = mds_bp_leaf_set_keys(leaf);
        if (idx + 1u < lh->count)
            memmove(&keys[idx], &keys[idx + 1u], (size_t)(lh->count - idx - 1u) * sizeof(uint64_t));
    } else {
        mds_bp_kv_t* kvs = mds_bp_leaf_kvs(leaf);
        old_val = kvs[idx].val;
        if (idx + 1u < lh->count)
            memmove(&kvs[idx], &kvs[idx + 1u], (size_t)(lh->count - idx - 1u) * sizeof(mds_bp_kv_t));
    }
    lh->count--;
    ph->count--;

    if (lh->count == 0u && ph->num_leaves > 1u) {
        if (lslot + 1u < ph->num_leaves)
            memmove(&dir[lslot], &dir[lslot + 1u],
                (size_t)(ph->num_leaves - lslot - 1u) * sizeof(mds_bp_leaf_dir_t));
        ph->num_leaves--;
    } else {
        mds_bp_recalc_leaf_dir(pbase, lslot);
    }
    mds_bp_recalc_part_bounds(pbase);
    mds_bp_refresh_part_meta(st, pid, pbase);

    int part_empty = (ph->count == 0u);
    mds_part_release_rw(st, pid, 1);

    if (dval_is_ref(old_val))
        dval_release(st, old_val);

    if (part_empty && sm->num_parts > 1u) {
        order = (uint32_t*)mds_store_routing_ptr(st, NULL);
        if (pslot + 1u < sm->num_parts)
            memmove(&order[pslot], &order[pslot + 1u],
                (size_t)(sm->num_parts - pslot - 1u) * sizeof(uint32_t));
        sm->num_parts--;
        (void)mds_part_free(st, pid);
    }

    if (sm->size > 0u)
        sm->size--;
    if (sm->size > 0u && sm->num_parts > 0u) {
        order = (uint32_t*)mds_store_routing_ptr(st, NULL);
        const mds_part_entry_t* pe0 = mds_store_part_entry_const(st, order[0]);
        const mds_part_entry_t* pe1 = mds_store_part_entry_const(st, order[sm->num_parts - 1u]);
        sm->first_key = pe0 ? pe0->key_lo : 0u;
        sm->last_key = pe1 ? pe1->key_hi : 0u;
    } else {
        sm->first_key = 0u;
        sm->last_key = 0u;
    }
    mds_store_mark_meta_dirty(st);
    if (out_existed)
        *out_existed = 1;
    return MDS_OK;
}

int mds_bpt_clear(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    mds_bpt_mode_t mode = (mds_bpt_mode_t)mds_bpt_smeta(st)->mode;
    uint32_t pc = mds_store_part_count(st);
    for (uint32_t p = 0; p < pc; p++)
        (void)mds_part_free(st, p);
    memset(mds_bpt_smeta(st), 0, sizeof(mds_bpt_smeta_t));
    return mds_bpt_init(st, mode);
}

int mds_bpt_first(mds_store_t* st, uint64_t* out_key, dval_t* out_val, int* out_found)
{
    return mds_bpt_at(st, 0u, out_key, out_val, out_found);
}

int mds_bpt_last(mds_store_t* st, uint64_t* out_key, dval_t* out_val, int* out_found)
{
    uint64_t sz = mds_bpt_size(st);
    if (sz == 0u) {
        if (out_found)
            *out_found = 0;
        return MDS_OK;
    }
    return mds_bpt_at(st, sz - 1u, out_key, out_val, out_found);
}

int mds_bpt_rank(mds_store_t* st, uint64_t key, uint64_t* out_rank)
{
    if (!st || !out_rank)
        return MDS_ERR_INVALID;
    *out_rank = 0u;
    const mds_bpt_smeta_t* sm = mds_bpt_smeta_const(st);
    if (sm->size == 0u)
        return MDS_OK;

    const uint32_t* order = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint64_t rank = 0u;
    for (uint32_t p = 0; p < sm->num_parts; p++) {
        uint32_t pid = order[p];
        const mds_part_entry_t* pe = mds_store_part_entry_const(st, pid);
        if (!pe || pe->item_count == 0u)
            continue;
        if (key > pe->key_hi) {
            rank += pe->item_count;
            continue;
        }
        if (key <= pe->key_lo)
            break;
        const void* pbase = NULL;
        int rc = mds_part_acquire_ro(st, pid, &pbase);
        if (rc != MDS_OK)
            return rc;
        const mds_bp_part_hdr_t* ph = (const mds_bp_part_hdr_t*)pbase;
        const mds_bp_leaf_dir_t* dir = mds_bp_dir_const(pbase);
        for (uint32_t l = 0; l < ph->num_leaves; l++) {
            if (dir[l].count == 0u)
                continue;
            if (key > dir[l].max_key) {
                rank += dir[l].count;
                continue;
            }
            const void* leaf = mds_bp_leaf_ptr_const(pbase, dir[l].leaf_page);
            rank += mds_bp_leaf_lower_bound(leaf, ph->mode, dir[l].count, key);
            break;
        }
        mds_part_release_ro(st, pid);
        break;
    }
    *out_rank = rank;
    return MDS_OK;
}

int mds_bpt_at(mds_store_t* st, uint64_t index, uint64_t* out_key, dval_t* out_val, int* out_found)
{
    if (!st || !out_found)
        return MDS_ERR_INVALID;
    *out_found = 0;
    const mds_bpt_smeta_t* sm = mds_bpt_smeta_const(st);
    if (index >= sm->size)
        return MDS_OK;

    const uint32_t* order = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint64_t rem = index;
    for (uint32_t p = 0; p < sm->num_parts; p++) {
        uint32_t pid = order[p];
        const mds_part_entry_t* pe = mds_store_part_entry_const(st, pid);
        if (!pe || pe->item_count == 0u)
            continue;
        if (rem >= pe->item_count) {
            rem -= pe->item_count;
            continue;
        }
        const void* pbase = NULL;
        int rc = mds_part_acquire_ro(st, pid, &pbase);
        if (rc != MDS_OK)
            return rc;
        const mds_bp_part_hdr_t* ph = (const mds_bp_part_hdr_t*)pbase;
        const mds_bp_leaf_dir_t* dir = mds_bp_dir_const(pbase);
        for (uint32_t l = 0; l < ph->num_leaves; l++) {
            if (rem >= dir[l].count) {
                rem -= dir[l].count;
                continue;
            }
            const void* leaf = mds_bp_leaf_ptr_const(pbase, dir[l].leaf_page);
            if (out_key)
                *out_key = mds_bp_leaf_key_at(leaf, ph->mode, (uint32_t)rem);
            if (out_val)
                *out_val = (ph->mode == (uint32_t)MDS_BPT_SET)
                    ? dval_undef()
                    : mds_bp_leaf_kvs_const(leaf)[rem].val;
            *out_found = 1;
            break;
        }
        mds_part_release_ro(st, pid);
        return MDS_OK;
    }
    return MDS_OK;
}

int mds_bpt_scan(mds_store_t* st, uint64_t lo, uint64_t hi, int has_after, uint64_t after_key,
    size_t limit, uint64_t* out_keys, dval_t* out_vals, size_t* out_n, int* out_has_more, uint64_t* out_next_cursor)
{
    if (!st || !out_n || !out_has_more)
        return MDS_ERR_INVALID;
    *out_n = 0;
    *out_has_more = 0;
    if (out_next_cursor)
        *out_next_cursor = 0u;
    const mds_bpt_smeta_t* sm = mds_bpt_smeta_const(st);
    if (sm->size == 0u || limit == 0u || lo > hi)
        return MDS_OK;
    if (has_after) {
        if (after_key >= hi || after_key == UINT64_MAX)
            return MDS_OK;
        if (after_key + 1u > lo)
            lo = after_key + 1u;
    }

    const uint32_t* order = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t pslot = mds_bpt_find_part_slot(st, lo);
    size_t count = 0;

    for (uint32_t p = pslot; p < sm->num_parts; p++) {
        uint32_t pid = order[p];
        const mds_part_entry_t* pe = mds_store_part_entry_const(st, pid);
        if (!pe || pe->item_count == 0u)
            continue;
        if (pe->key_hi < lo)
            continue;
        if (pe->key_lo > hi)
            break;

        const void* pbase = NULL;
        int rc = mds_part_acquire_ro(st, pid, &pbase);
        if (rc != MDS_OK)
            return rc;
        const mds_bp_part_hdr_t* ph = (const mds_bp_part_hdr_t*)pbase;
        const mds_bp_leaf_dir_t* dir = mds_bp_dir_const(pbase);
        uint32_t lstart = (pe->key_lo < lo) ? mds_bp_find_leaf_slot(ph, dir, lo) : 0u;

        for (uint32_t l = lstart; l < ph->num_leaves; l++) {
            if (dir[l].count == 0u || dir[l].max_key < lo)
                continue;
            if (dir[l].min_key > hi) {
                mds_part_release_ro(st, pid);
                *out_n = count;
                return MDS_OK;
            }
            const void* leaf = mds_bp_leaf_ptr_const(pbase, dir[l].leaf_page);
            uint32_t idx = (dir[l].min_key < lo) ? mds_bp_leaf_lower_bound(leaf, ph->mode, dir[l].count, lo) : 0u;
            for (; idx < dir[l].count; idx++) {
                uint64_t k = mds_bp_leaf_key_at(leaf, ph->mode, idx);
                if (k > hi) {
                    mds_part_release_ro(st, pid);
                    *out_n = count;
                    return MDS_OK;
                }
                if (count >= limit) {
                    *out_has_more = 1;
                    mds_part_release_ro(st, pid);
                    *out_n = count;
                    return MDS_OK;
                }
                if (out_keys)
                    out_keys[count] = k;
                if (out_vals)
                    out_vals[count] = (ph->mode == (uint32_t)MDS_BPT_SET)
                        ? dval_undef()
                        : mds_bp_leaf_kvs_const(leaf)[idx].val;
                if (out_next_cursor)
                    *out_next_cursor = k;
                count++;
            }
        }
        mds_part_release_ro(st, pid);
    }
    *out_n = count;
    return MDS_OK;
}

int mds_bpt_ceil(mds_store_t* st, uint64_t key, uint64_t* out_key, dval_t* out_val, int* out_found)
{
    if (!st || !out_found)
        return MDS_ERR_INVALID;
    *out_found = 0;
    size_t n = 0;
    int more = 0;
    uint64_t k = 0;
    dval_t v = dval_undef();
    int rc = mds_bpt_scan(st, key, UINT64_MAX, 0, 0u, 1u, &k, &v, &n, &more, NULL);
    if (rc != MDS_OK)
        return rc;
    if (n > 0u) {
        if (out_key)
            *out_key = k;
        if (out_val)
            *out_val = v;
        *out_found = 1;
    }
    return MDS_OK;
}

int mds_bpt_floor(mds_store_t* st, uint64_t key, uint64_t* out_key, dval_t* out_val, int* out_found)
{
    if (!st || !out_found)
        return MDS_ERR_INVALID;
    *out_found = 0;
    uint64_t sz = mds_bpt_size(st);
    if (sz == 0u)
        return MDS_OK;
    uint64_t r = 0u;
    int rc = mds_bpt_rank(st, key, &r);
    if (rc != MDS_OK)
        return rc;
    if (r < sz) {
        uint64_t k = 0;
        dval_t v = dval_undef();
        int f = 0;
        rc = mds_bpt_at(st, r, &k, &v, &f);
        if (rc != MDS_OK)
            return rc;
        if (f && k == key) {
            if (out_key)
                *out_key = k;
            if (out_val)
                *out_val = v;
            *out_found = 1;
            return MDS_OK;
        }
    }
    if (r == 0u)
        return MDS_OK;
    return mds_bpt_at(st, r - 1u, out_key, out_val, out_found);
}
