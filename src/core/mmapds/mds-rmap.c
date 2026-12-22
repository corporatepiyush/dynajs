#include "mds-rmap.h"

#include <math.h>
#include <stdlib.h>

static inline double mds_rng_norm_zero(double x)
{
    return (x == 0.0) ? 0.0 : x;
}

// =========================================================================
// RangeMap: disjoint numeric intervals [lo, hi) -> bpt_dval_t over MDS_BPT_INTERVAL
// =========================================================================

int mds_rmap_init(bpt_store_t* st)
{
    return mds_bpt_init(st, MDS_BPT_INTERVAL);
}

uint64_t mds_rmap_size(const bpt_store_t* st)
{
    return mds_bpt_size(st);
}

uint32_t* mds_rmap_blob_part_ptr(bpt_store_t* st)
{
    return mds_bpt_blob_part_ptr(st);
}

int mds_rmap_get(bpt_store_t* st, double x, bpt_dval_t* out_val, int* out_found)
{
    if (!st || !out_found)
        return BPT_ERR_INVALID;
    *out_found = 0;
    if (isnan(x) || mds_bpt_size(st) == 0u)
        return BPT_OK;
    x = mds_rng_norm_zero(x);
    uint64_t xk = bpt_f64_to_ord(x);
    uint64_t flo = 0u, fhi = 0u;
    bpt_dval_t fval = bpt_dval_undef();
    int fnd = 0;
    int rc = mds_bpt_floor_aux(st, xk, &flo, &fval, &fhi, &fnd);
    if (rc != BPT_OK || !fnd)
        return rc;
    if (xk < fhi) {
        if (out_val)
            *out_val = fval;
        *out_found = 1;
    }
    return BPT_OK;
}

int mds_rmap_remove(bpt_store_t* st, double lo, double hi)
{
    if (!st || isnan(lo) || isnan(hi))
        return BPT_ERR_INVALID;
    if (bpt_store_is_readonly(st))
        return BPT_ERR_RDONLY;
    if (hi <= lo || mds_bpt_size(st) == 0u)
        return BPT_OK;

    lo = mds_rng_norm_zero(lo);
    hi = mds_rng_norm_zero(hi);
    uint64_t lok = bpt_f64_to_ord(lo);
    uint64_t hik = bpt_f64_to_ord(hi);

    // Check if an existing interval starts strictly before lo and extends past lo
    uint64_t plo = 0u, phi = 0u;
    bpt_dval_t pval = bpt_dval_undef();
    int pfnd = 0;
    int rc = mds_bpt_floor_aux(st, lok, &plo, &pval, &phi, &pfnd);
    if (rc != BPT_OK)
        return rc;
    if (pfnd && plo < lok && phi > lok) {
        if (phi > hik) {
            bpt_dval_t clone_v = bpt_dval_undef();
            rc = bpt_dval_clone(st, mds_bpt_blob_part_ptr(st), pval, &clone_v);
            if (rc != BPT_OK)
                return rc;
            int upd = 0;
            rc = mds_bpt_set_aux(st, plo, lok, &upd);
            if (rc != BPT_OK) {
                if (bpt_dval_is_ref(clone_v))
                    bpt_dval_release(st, clone_v);
                return rc;
            }
            int rep = 0;
            rc = mds_bpt_set(st, hik, clone_v, phi, &rep);
            if (rc != BPT_OK) {
                if (bpt_dval_is_ref(clone_v))
                    bpt_dval_release(st, clone_v);
                (void)mds_bpt_set_aux(st, plo, phi, &upd);
                return rc;
            }
            return BPT_OK;
        }
        int upd = 0;
        rc = mds_bpt_set_aux(st, plo, lok, &upd);
        if (rc != BPT_OK)
            return rc;
    }

    // Delete or truncate all intervals with start in [lok, hik)
    for (;;) {
        uint64_t clo = 0u, chi = 0u;
        bpt_dval_t cval = bpt_dval_undef();
        int cf = 0;
        rc = mds_bpt_ceil_aux(st, lok, &clo, &cval, &chi, &cf);
        if (rc != BPT_OK || !cf || clo >= hik)
            break;
        if (chi > hik) {
            bpt_dval_t clone_v = bpt_dval_undef();
            rc = bpt_dval_clone(st, mds_bpt_blob_part_ptr(st), cval, &clone_v);
            if (rc != BPT_OK)
                return rc;
            // Insert surviving right tail [hik, chi) BEFORE deleting clo (disjoint keys, atomic rollback!)
            int rep = 0;
            rc = mds_bpt_set(st, hik, clone_v, chi, &rep);
            if (rc != BPT_OK) {
                if (bpt_dval_is_ref(clone_v))
                    bpt_dval_release(st, clone_v);
                return rc;
            }
            int ex = 0;
            rc = mds_bpt_del(st, clo, &ex);
            if (rc != BPT_OK || !ex) {
                int rx = 0;
                (void)mds_bpt_del(st, hik, &rx);
                return rc != BPT_OK ? rc : BPT_ERR_CORRUPT;
            }
            break;
        }
        int ex = 0;
        rc = mds_bpt_del(st, clo, &ex);
        if (rc != BPT_OK)
            return rc;
        if (!ex)
            return BPT_ERR_CORRUPT;
    }
    return BPT_OK;
}

int mds_rmap_put(bpt_store_t* st, double lo, double hi, bpt_dval_t val)
{
    if (!st || isnan(lo) || isnan(hi))
        return BPT_ERR_INVALID;
    if (bpt_store_is_readonly(st))
        return BPT_ERR_RDONLY;
    if (hi <= lo) {
        if (bpt_dval_is_ref(val))
            bpt_dval_release(st, val);
        return BPT_OK;
    }
    lo = mds_rng_norm_zero(lo);
    hi = mds_rng_norm_zero(hi);
    int rc = mds_rmap_remove(st, lo, hi);
    if (rc != BPT_OK)
        return rc;
    int rep = 0;
    return mds_bpt_set(st, bpt_f64_to_ord(lo), val, bpt_f64_to_ord(hi), &rep);
}

int mds_rmap_entries(bpt_store_t* st, mds_rmap_entry_t** out_items, size_t* out_n)
{
    if (!st || !out_items || !out_n)
        return BPT_ERR_INVALID;
    *out_items = NULL;
    *out_n = 0u;
    uint64_t sz = mds_bpt_size(st);
    if (sz == 0u)
        return BPT_OK;
    if (sz > SIZE_MAX / sizeof(mds_rmap_entry_t))
        return BPT_ERR_OOM;
    mds_rmap_entry_t* arr = (mds_rmap_entry_t*)malloc((size_t)sz * sizeof(mds_rmap_entry_t));
    if (!arr)
        return BPT_ERR_OOM;

    uint64_t kbuf[256];
    bpt_dval_t vbuf[256];
    uint64_t hbuf[256];
    int has_after = 0;
    uint64_t after = 0u;
    size_t pos = 0u;
    for (;;) {
        size_t got = 0u;
        int more = 0;
        uint64_t next_c = 0u;
        int rc = mds_bpt_scan_aux(st, 0u, UINT64_MAX, has_after, after, 256u, kbuf, vbuf, hbuf, &got, &more, &next_c);
        if (rc != BPT_OK) {
            free(arr);
            return rc;
        }
        for (size_t i = 0u; i < got && pos < (size_t)sz; i++) {
            arr[pos].lo = bpt_ord_to_f64(kbuf[i]);
            arr[pos].hi = bpt_ord_to_f64(hbuf[i]);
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
    return BPT_OK;
}

int mds_rmap_clear(bpt_store_t* st)
{
    return mds_bpt_clear(st);
}
