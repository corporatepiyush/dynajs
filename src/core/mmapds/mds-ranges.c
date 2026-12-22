#include "mds-ranges.h"

#include <math.h>
#include <stdlib.h>

// =========================================================================
// RangeMap: disjoint numeric intervals [lo, hi) -> dval_t over B+Tree
// =========================================================================

int mds_rmap_init(mds_store_t* st)
{
    return mds_bpt_init(st, MDS_BPT_KV);
}

uint64_t mds_rmap_size(const mds_store_t* st)
{
    return mds_bpt_size(st);
}

uint32_t* mds_rmap_blob_part_ptr(mds_store_t* st)
{
    return mds_bpt_blob_part_ptr(st);
}

int mds_rmap_get(mds_store_t* st, double x, dval_t* out_val, int* out_found)
{
    if (!st || !out_found)
        return MDS_ERR_INVALID;
    *out_found = 0;
    if (isnan(x) || mds_bpt_size(st) == 0u)
        return MDS_OK;
    uint64_t xk = mds_f64_to_ord(x);
    uint64_t flo = 0u;
    dval_t fval = dval_undef();
    int fnd = 0;
    int rc = mds_bpt_floor(st, xk, &flo, &fval, &fnd);
    if (rc != MDS_OK || !fnd)
        return rc;
    uint64_t fhi = 0u;
    int gf = 0;
    rc = mds_bpt_get(st, flo, &fval, &fhi, &gf);
    if (rc != MDS_OK || !gf)
        return rc;
    if (xk < fhi) {
        if (out_val)
            *out_val = fval;
        *out_found = 1;
    }
    return MDS_OK;
}

int mds_rmap_remove(mds_store_t* st, double lo, double hi)
{
    if (!st || isnan(lo) || isnan(hi))
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    if (hi <= lo || mds_bpt_size(st) == 0u)
        return MDS_OK;

    uint64_t lok = mds_f64_to_ord(lo);
    uint64_t hik = mds_f64_to_ord(hi);

    // Check if an existing interval starts strictly before lo and extends past lo
    uint64_t plo = 0u;
    int pfnd = 0;
    int rc = mds_bpt_floor(st, lok, &plo, NULL, &pfnd);
    if (rc != MDS_OK)
        return rc;
    if (pfnd && plo < lok) {
        dval_t pval = dval_undef();
        uint64_t phi = 0u;
        int gf = 0;
        rc = mds_bpt_get(st, plo, &pval, &phi, &gf);
        if (rc != MDS_OK)
            return rc;
        if (gf && phi > lok) {
            // Trim left half [plo, lok)
            int upd = 0;
            rc = mds_bpt_set_aux(st, plo, lok, &upd);
            if (rc != MDS_OK)
                return rc;
            // If interval also extends past hi, insert right tail [hik, phi) with cloned value
            if (phi > hik) {
                dval_t clone_v = dval_undef();
                rc = dval_clone(st, mds_bpt_blob_part_ptr(st), pval, &clone_v);
                if (rc != MDS_OK)
                    return rc;
                int rep = 0;
                rc = mds_bpt_set(st, hik, clone_v, phi, &rep);
                if (rc != MDS_OK) {
                    if (dval_is_ref(clone_v))
                        dval_release(st, clone_v);
                    return rc;
                }
                return MDS_OK;
            }
        }
    }

    // Delete or truncate all intervals with start in [lok, hik)
    for (;;) {
        uint64_t clo = 0u;
        int cf = 0;
        rc = mds_bpt_ceil(st, lok, &clo, NULL, &cf);
        if (rc != MDS_OK || !cf || clo >= hik)
            break;
        dval_t cval = dval_undef();
        uint64_t chi = 0u;
        int gf = 0;
        rc = mds_bpt_get(st, clo, &cval, &chi, &gf);
        if (rc != MDS_OK || !gf)
            return rc;
        if (chi > hik) {
            dval_t clone_v = dval_undef();
            rc = dval_clone(st, mds_bpt_blob_part_ptr(st), cval, &clone_v);
            if (rc != MDS_OK)
                return rc;
            int ex = 0;
            rc = mds_bpt_del(st, clo, &ex);
            if (rc != MDS_OK) {
                if (dval_is_ref(clone_v))
                    dval_release(st, clone_v);
                return rc;
            }
            int rep = 0;
            rc = mds_bpt_set(st, hik, clone_v, chi, &rep);
            if (rc != MDS_OK) {
                if (dval_is_ref(clone_v))
                    dval_release(st, clone_v);
                return rc;
            }
            break;
        }
        int ex = 0;
        rc = mds_bpt_del(st, clo, &ex);
        if (rc != MDS_OK)
            return rc;
    }
    return MDS_OK;
}

int mds_rmap_put(mds_store_t* st, double lo, double hi, dval_t val)
{
    if (!st || isnan(lo) || isnan(hi))
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    if (hi <= lo) {
        if (dval_is_ref(val))
            dval_release(st, val);
        return MDS_OK;
    }
    int rc = mds_rmap_remove(st, lo, hi);
    if (rc != MDS_OK)
        return rc;
    int rep = 0;
    return mds_bpt_set(st, mds_f64_to_ord(lo), val, mds_f64_to_ord(hi), &rep);
}

int mds_rmap_entries(mds_store_t* st, mds_rmap_entry_t** out_items, size_t* out_n)
{
    *out_items = NULL;
    *out_n = 0u;
    uint64_t sz = mds_bpt_size(st);
    if (sz == 0u)
        return MDS_OK;
    mds_rmap_entry_t* arr = (mds_rmap_entry_t*)malloc((size_t)sz * sizeof(mds_rmap_entry_t));
    if (!arr)
        return MDS_ERR_OOM;

    uint64_t kbuf[256];
    dval_t vbuf[256];
    int has_after = 0;
    uint64_t after = 0u;
    size_t pos = 0u;
    for (;;) {
        size_t got = 0u;
        int more = 0;
        uint64_t next_c = 0u;
        int rc = mds_bpt_scan(st, 0u, UINT64_MAX, has_after, after, 256u, kbuf, vbuf, &got, &more, &next_c);
        if (rc != MDS_OK) {
            free(arr);
            return rc;
        }
        for (size_t i = 0; i < got && pos < sz; i++) {
            uint64_t hi_ord = 0u;
            int gf = 0;
            rc = mds_bpt_get(st, kbuf[i], NULL, &hi_ord, &gf);
            if (rc != MDS_OK) {
                free(arr);
                return rc;
            }
            arr[pos].lo = mds_ord_to_f64(kbuf[i]);
            arr[pos].hi = mds_ord_to_f64(hi_ord);
            arr[pos].val = vbuf[i];
            pos++;
        }
        if (!more || got == 0u)
            break;
        has_after = 1;
        after = next_c;
    }
    *out_items = arr;
    *out_n = pos;
    return MDS_OK;
}

int mds_rmap_clear(mds_store_t* st)
{
    return mds_bpt_clear(st);
}

// =========================================================================
// IntervalTree: closed [lo, hi] -> dval_t with meta.mds min_lo/max_hi pruning
// =========================================================================

typedef struct {
    uint32_t magic;
    uint32_t count;
    uint32_t cap;
    uint32_t reserved;
} mds_ivt_phdr_t;

static mds_ivt_smeta_t* mds_iv_sm(mds_store_t* st)
{
    return (mds_ivt_smeta_t*)mds_store_smeta(st);
}

static const mds_ivt_smeta_t* mds_iv_sm_const(const mds_store_t* st)
{
    return (const mds_ivt_smeta_t*)mds_store_smeta_const(st);
}

static mds_ivt_entry_t* mds_iv_ents(void* pbase)
{
    return (mds_ivt_entry_t*)(void*)((uint8_t*)pbase + sizeof(mds_ivt_phdr_t));
}

static const mds_ivt_entry_t* mds_iv_ents_const(const void* pbase)
{
    return (const mds_ivt_entry_t*)(const void*)((const uint8_t*)pbase + sizeof(mds_ivt_phdr_t));
}

static uint32_t mds_iv_max_cap(const mds_store_t* st)
{
    uint32_t ps = mds_store_part_size(st);
    return (ps > sizeof(mds_ivt_phdr_t))
        ? ((ps - (uint32_t)sizeof(mds_ivt_phdr_t)) / (uint32_t)sizeof(mds_ivt_entry_t)) : 0u;
}

static int mds_iv_part_valid(const mds_store_t* st, const void* pbase)
{
    const mds_ivt_phdr_t* ph = (const mds_ivt_phdr_t*)pbase;
    uint32_t mc = mds_iv_max_cap(st);
    return ph->magic == MDS_IVT_MAGIC && ph->cap <= mc && ph->count <= ph->cap;
}

static void mds_iv_init_part(void* pbase, uint32_t psize)
{
    mds_ivt_phdr_t* ph = (mds_ivt_phdr_t*)pbase;
    memset(ph, 0, sizeof(*ph));
    ph->magic = MDS_IVT_MAGIC;
    ph->count = 0u;
    ph->cap = (psize - (uint32_t)sizeof(mds_ivt_phdr_t)) / (uint32_t)sizeof(mds_ivt_entry_t);
}

static void mds_iv_refresh_meta(mds_store_t* st, uint32_t pid, const void* pbase)
{
    const mds_ivt_phdr_t* ph = (const mds_ivt_phdr_t*)pbase;
    const mds_ivt_entry_t* ents = mds_iv_ents_const(pbase);
    mds_part_entry_t* pe = mds_store_part_entry(st, pid);
    if (!pe)
        return;
    pe->item_count = ph->count;
    if (ph->count == 0u) {
        pe->key_lo = 0u;
        pe->key_hi = 0u;
        return;
    }
    uint64_t min_lo = mds_f64_to_ord(ents[0].lo);
    uint64_t max_hi = mds_f64_to_ord(ents[0].hi);
    for (uint32_t i = 1u; i < ph->count; i++) {
        uint64_t h = mds_f64_to_ord(ents[i].hi);
        if (h > max_hi)
            max_hi = h;
    }
    pe->key_lo = min_lo;
    pe->key_hi = max_hi;
}

static uint32_t mds_iv_find_part(const mds_store_t* st, double lo)
{
    const mds_ivt_smeta_t* sm = mds_iv_sm_const(st);
    if (sm->num_parts <= 1u)
        return 0u;
    const uint32_t* order = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint64_t lok = mds_f64_to_ord(lo);
    uint32_t l = 0u, r = sm->num_parts - 1u;
    while (l < r) {
        uint32_t mid = l + ((r - l + 1u) >> 1);
        const mds_part_entry_t* pe = mds_store_part_entry_const(st, order[mid]);
        if (pe && pe->item_count > 0u && pe->key_lo <= lok)
            l = mid;
        else
            r = mid - 1u;
    }
    return l;
}

static int mds_iv_split_part(mds_store_t* st, uint32_t pslot)
{
    uint32_t np = mds_iv_sm_const(st)->num_parts;
    uint32_t pid0 = ((const uint32_t*)mds_store_routing_ptr_const(st, NULL))[pslot];
    uint32_t pid1 = MDS_INVALID_ID;
    int rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pid1);
    if (rc != MDS_OK)
        return rc;
    void* p0 = NULL;
    void* p1 = NULL;
    rc = mds_part_acquire_rw(st, pid0, &p0);
    if (rc != MDS_OK) {
        (void)mds_part_free(st, pid1);
        return rc;
    }
    if (!mds_iv_part_valid(st, p0) || !mds_store_part_entry(st, pid0) || !mds_store_part_entry(st, pid1)) {
        mds_part_release_rw(st, pid0, 0);
        (void)mds_part_free(st, pid1);
        return MDS_ERR_CORRUPT;
    }
    rc = mds_part_acquire_rw(st, pid1, &p1);
    if (rc != MDS_OK) {
        mds_part_release_rw(st, pid0, 0);
        (void)mds_part_free(st, pid1);
        return rc;
    }
    // Reserve routing slot BEFORE mutating p0 so failure leaves p0 intact
    rc = mds_store_routing_resize(st, (size_t)(np + 1u) * sizeof(uint32_t));
    if (rc != MDS_OK) {
        mds_part_release_rw(st, pid1, 0);
        (void)mds_part_free(st, pid1);
        mds_part_release_rw(st, pid0, 0);
        return rc;
    }
    mds_iv_init_part(p1, mds_store_part_size(st));
    mds_ivt_phdr_t* h0 = (mds_ivt_phdr_t*)p0;
    mds_ivt_phdr_t* h1 = (mds_ivt_phdr_t*)p1;
    uint32_t left = h0->count / 2u;
    uint32_t right = h0->count - left;
    memcpy(mds_iv_ents(p1), mds_iv_ents(p0) + left, (size_t)right * sizeof(mds_ivt_entry_t));
    h0->count = left;
    h1->count = right;
    mds_iv_refresh_meta(st, pid0, p0);
    mds_iv_refresh_meta(st, pid1, p1);
    mds_part_release_rw(st, pid1, 1);
    mds_part_release_rw(st, pid0, 1);

    uint32_t* order = (uint32_t*)mds_store_routing_ptr(st, NULL);
    if (pslot + 1u < np)
        memmove(&order[pslot + 2u], &order[pslot + 1u], (size_t)(np - pslot - 1u) * sizeof(uint32_t));
    order[pslot + 1u] = pid1;
    mds_iv_sm(st)->num_parts = np + 1u;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_ivt_init(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    mds_ivt_smeta_t* sm = mds_iv_sm(st);
    if (sm->magic == MDS_IVT_MAGIC)
        return MDS_OK;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    uint32_t pid = MDS_INVALID_ID;
    int rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pid);
    if (rc != MDS_OK)
        return rc;
    void* pbase = NULL;
    rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    mds_iv_init_part(pbase, mds_store_part_size(st));
    mds_part_release_rw(st, pid, 1);

    rc = mds_store_routing_resize(st, sizeof(uint32_t));
    if (rc != MDS_OK)
        return rc;
    ((uint32_t*)mds_store_routing_ptr(st, NULL))[0] = pid;
    sm = mds_iv_sm(st);
    memset(sm, 0, sizeof(*sm));
    sm->magic = MDS_IVT_MAGIC;
    sm->num_parts = 1u;
    sm->active_blob_part = MDS_INVALID_ID;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

uint64_t mds_ivt_size(const mds_store_t* st)
{
    return st ? mds_iv_sm_const(st)->size : 0u;
}

uint32_t* mds_ivt_blob_part_ptr(mds_store_t* st)
{
    return &mds_iv_sm(st)->active_blob_part;
}

int mds_ivt_insert(mds_store_t* st, double lo, double hi, dval_t val)
{
    if (!st || isnan(lo) || isnan(hi) || lo > hi)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    if (mds_iv_sm_const(st)->num_parts == 0u)
        return MDS_ERR_CORRUPT;

    for (int attempt = 0; attempt < 8; attempt++) {
        uint32_t pslot = mds_iv_find_part(st, lo);
        uint32_t pid = ((const uint32_t*)mds_store_routing_ptr_const(st, NULL))[pslot];
        void* pbase = NULL;
        int rc = mds_part_acquire_rw(st, pid, &pbase);
        if (rc != MDS_OK)
            return rc;
        mds_ivt_phdr_t* ph = (mds_ivt_phdr_t*)pbase;
        if (!mds_iv_part_valid(st, pbase)) {
            mds_part_release_rw(st, pid, 0);
            return MDS_ERR_CORRUPT;
        }
        if (ph->count >= ph->cap) {
            mds_part_release_rw(st, pid, 0);
            rc = mds_iv_split_part(st, pslot);
            if (rc != MDS_OK)
                return rc;
            continue;
        }
        mds_ivt_entry_t* ents = mds_iv_ents(pbase);
        uint32_t l = 0u, r = ph->count;
        while (l < r) {
            uint32_t mid = l + ((r - l) >> 1);
            if (ents[mid].lo < lo || (ents[mid].lo == lo && ents[mid].hi <= hi))
                l = mid + 1u;
            else
                r = mid;
        }
        if (l < ph->count)
            memmove(&ents[l + 1u], &ents[l], (size_t)(ph->count - l) * sizeof(mds_ivt_entry_t));
        ents[l].lo = lo;
        ents[l].hi = hi;
        ents[l].val = val;
        ph->count++;
        mds_part_entry_t* pe = mds_store_part_entry(st, pid);
        if (!pe) {
            mds_part_release_rw(st, pid, 1);
            return MDS_ERR_CORRUPT;
        }
        uint64_t lok = mds_f64_to_ord(lo);
        uint64_t hik = mds_f64_to_ord(hi);
        if (ph->count == 1u) {
            pe->key_lo = lok;
            pe->key_hi = hik;
        } else {
            if (lok < pe->key_lo)
                pe->key_lo = lok;
            if (hik > pe->key_hi)
                pe->key_hi = hik;
        }
        pe->item_count = ph->count;
        mds_iv_sm(st)->size++;
        mds_store_mark_meta_dirty(st);
        mds_part_release_rw(st, pid, 1);
        return MDS_OK;
    }
    return MDS_ERR_FULL;
}

int mds_ivt_overlapping(mds_store_t* st, double lo, double hi, mds_ivt_entry_t** out_items, size_t* out_n)
{
    *out_items = NULL;
    *out_n = 0u;
    if (!st || isnan(lo) || isnan(hi) || lo > hi)
        return MDS_OK;
    const mds_ivt_smeta_t* sm = mds_iv_sm_const(st);
    if (sm->size == 0u)
        return MDS_OK;

    uint64_t lok = mds_f64_to_ord(lo);
    uint64_t hik = mds_f64_to_ord(hi);
    const uint32_t* order = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    mds_ivt_entry_t* arr = NULL;
    size_t n = 0u, cap = 0u;

    for (uint32_t p = 0; p < sm->num_parts; p++) {
        const mds_part_entry_t* pe = mds_store_part_entry_const(st, order[p]);
        if (!pe || pe->item_count == 0u)
            continue;
        // Partition pruning directly in meta.mds: zero page faults on disjoint partitions!
        if (pe->key_lo > hik)
            break;
        if (pe->key_hi < lok)
            continue;
        const void* pbase = NULL;
        int rc = mds_part_acquire_ro(st, order[p], &pbase);
        if (rc != MDS_OK) {
            free(arr);
            return rc;
        }
        const mds_ivt_phdr_t* ph = (const mds_ivt_phdr_t*)pbase;
        if (!mds_iv_part_valid(st, pbase)) {
            mds_part_release_ro(st, order[p]);
            free(arr);
            return MDS_ERR_CORRUPT;
        }
        const mds_ivt_entry_t* ents = mds_iv_ents_const(pbase);
        for (uint32_t i = 0; i < ph->count; i++) {
            if (ents[i].lo > hi)
                break;
            if (ents[i].hi >= lo) {
                if (n == cap) {
                    size_t nc = cap ? (cap << 1) : 32u;
                    mds_ivt_entry_t* na = arr ? (mds_ivt_entry_t*)realloc(arr, nc * sizeof(mds_ivt_entry_t))
                                              : (mds_ivt_entry_t*)malloc(nc * sizeof(mds_ivt_entry_t));
                    if (!na) {
                        mds_part_release_ro(st, order[p]);
                        free(arr);
                        return MDS_ERR_OOM;
                    }
                    arr = na;
                    cap = nc;
                }
                arr[n++] = ents[i];
            }
        }
        mds_part_release_ro(st, order[p]);
    }
    *out_items = arr;
    *out_n = n;
    return MDS_OK;
}

int mds_ivt_clear(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    uint32_t pc = mds_store_part_count(st);
    for (uint32_t p = 0; p < pc; p++)
        (void)mds_part_free(st, p);
    memset(mds_iv_sm(st), 0, sizeof(mds_ivt_smeta_t));
    return mds_ivt_init(st);
}
