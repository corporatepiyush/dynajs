#include "mds-rset.h"

#include <math.h>
#include <stdlib.h>

#define MDS_PI 3.14159265358979323846

// --- RangeSet (partitioned B+Tree mapping sortable f64 lo -> f64 hi) ---

static inline double mds_rset_norm_zero(double x)
{
    return (x == 0.0) ? 0.0 : x;
}

static inline int mds_rset_val_hi(bpt_dval_t v, double* out_hi)
{
    if (bpt_dval_tag(v) != (uint8_t)BPT_VAL_F64)
        return BPT_ERR_CORRUPT;
    double hi = bpt_dval_as_f64(v);
    if (isnan(hi))
        return BPT_ERR_CORRUPT;
    *out_hi = hi;
    return BPT_OK;
}

int mds_rset_init(bpt_store_t* st)
{
    return mds_bpt_init(st, MDS_BPT_KV);
}

uint64_t mds_rset_size(const bpt_store_t* st)
{
    return mds_bpt_size(st);
}

int mds_rset_clear(bpt_store_t* st)
{
    return mds_bpt_clear(st);
}

int mds_rset_add(bpt_store_t* st, double lo, double hi)
{
    if (!st || isnan(lo) || isnan(hi))
        return BPT_ERR_INVALID;
    if (bpt_store_is_readonly(st))
        return BPT_ERR_RDONLY;
    if (!(hi > lo))
        return BPT_OK;
    lo = mds_rset_norm_zero(lo);
    hi = mds_rset_norm_zero(hi);

    double mlo = lo;
    double mhi = hi;
    uint64_t klo = bpt_f64_to_ord(lo);
    int keep_pk = 0;

    // Check predecessor interval whose hi >= lo (adjacent or overlapping)
    uint64_t pk = 0;
    bpt_dval_t pv = bpt_dval_undef();
    int found = 0;
    int rc = mds_bpt_floor(st, klo, &pk, &pv, &found);
    if (rc != BPT_OK)
        return rc;
    if (found) {
        double plo = bpt_ord_to_f64(pk);
        double phi = 0.0;
        rc = mds_rset_val_hi(pv, &phi);
        if (rc != BPT_OK)
            return rc;
        if (phi >= mlo) {
            if (plo <= mlo && phi >= mhi)
                return BPT_OK;
            mlo = plo < mlo ? plo : mlo;
            mhi = phi > mhi ? phi : mhi;
            if (plo == mlo) {
                keep_pk = 1;
            } else {
                int ex = 0;
                rc = mds_bpt_del(st, pk, &ex);
                if (rc != BPT_OK)
                    return rc;
                if (!ex)
                    return BPT_ERR_CORRUPT;
            }
        }
    }

    // Absorb all subsequent intervals with key <= mhi
    uint64_t scan_lo = keep_pk ? (pk + 1u) : bpt_f64_to_ord(mlo);
    if (!keep_pk || pk != UINT64_MAX) {
        for (;;) {
            uint64_t nk = 0;
            bpt_dval_t nv = bpt_dval_undef();
            int nf = 0;
            rc = mds_bpt_ceil(st, scan_lo, &nk, &nv, &nf);
            if (rc != BPT_OK)
                return rc;
            if (!nf)
                break;
            double nlo = bpt_ord_to_f64(nk);
            if (nlo > mhi)
                break;
            double nhi = 0.0;
            rc = mds_rset_val_hi(nv, &nhi);
            if (rc != BPT_OK)
                return rc;
            if (nhi > mhi)
                mhi = nhi;
            int ex = 0;
            rc = mds_bpt_del(st, nk, &ex);
            if (rc != BPT_OK)
                return rc;
            if (!ex)
                return BPT_ERR_CORRUPT;
        }
    }

    int rep = 0;
    return mds_bpt_set(st, bpt_f64_to_ord(mlo), bpt_dval_f64(mhi), 0u, &rep);
}

int mds_rset_remove(bpt_store_t* st, double lo, double hi)
{
    if (!st || isnan(lo) || isnan(hi))
        return BPT_ERR_INVALID;
    if (bpt_store_is_readonly(st))
        return BPT_ERR_RDONLY;
    if (!(hi > lo))
        return BPT_OK;
    lo = mds_rset_norm_zero(lo);
    hi = mds_rset_norm_zero(hi);

    uint64_t klo = bpt_f64_to_ord(lo);
    uint64_t khi = bpt_f64_to_ord(hi);
    uint64_t pk = 0;
    bpt_dval_t pv = bpt_dval_undef();
    int found = 0;
    int rc = mds_bpt_floor(st, klo, &pk, &pv, &found);
    if (rc != BPT_OK)
        return rc;
    if (found) {
        double plo = bpt_ord_to_f64(pk);
        double phi = 0.0;
        rc = mds_rset_val_hi(pv, &phi);
        if (rc != BPT_OK)
            return rc;
        if (phi > lo) {
            if (plo < lo) {
                // Insert surviving right tail first so failure cannot lose [hi, phi), then shrink plo in-place
                if (phi > hi) {
                    int rep = 0;
                    rc = mds_bpt_set(st, khi, bpt_dval_f64(phi), 0u, &rep);
                    if (rc != BPT_OK)
                        return rc;
                }
                int rep = 0;
                rc = mds_bpt_set(st, pk, bpt_dval_f64(lo), 0u, &rep);
                if (rc != BPT_OK) {
                    if (phi > hi) {
                        int rx = 0;
                        (void)mds_bpt_del(st, khi, &rx);
                    }
                    return rc;
                }
                if (phi > hi)
                    return BPT_OK;
            } else {
                if (phi > hi) {
                    int rep = 0;
                    rc = mds_bpt_set(st, khi, bpt_dval_f64(phi), 0u, &rep);
                    if (rc != BPT_OK)
                        return rc;
                }
                int ex = 0;
                rc = mds_bpt_del(st, pk, &ex);
                if (rc != BPT_OK || !ex) {
                    if (phi > hi) {
                        int rx = 0;
                        (void)mds_bpt_del(st, khi, &rx);
                    }
                    return rc != BPT_OK ? rc : BPT_ERR_CORRUPT;
                }
                if (phi > hi)
                    return BPT_OK;
            }
        }
    }

    for (;;) {
        uint64_t nk = 0;
        bpt_dval_t nv = bpt_dval_undef();
        int nf = 0;
        rc = mds_bpt_ceil(st, klo, &nk, &nv, &nf);
        if (rc != BPT_OK)
            return rc;
        if (!nf)
            break;
        double nlo = bpt_ord_to_f64(nk);
        if (nlo >= hi)
            break;
        double nhi = 0.0;
        rc = mds_rset_val_hi(nv, &nhi);
        if (rc != BPT_OK)
            return rc;
        if (nhi > hi) {
            int rep = 0;
            rc = mds_bpt_set(st, khi, bpt_dval_f64(nhi), 0u, &rep);
            if (rc != BPT_OK)
                return rc;
            int ex = 0;
            rc = mds_bpt_del(st, nk, &ex);
            if (rc != BPT_OK || !ex) {
                int rx = 0;
                (void)mds_bpt_del(st, khi, &rx);
                return rc != BPT_OK ? rc : BPT_ERR_CORRUPT;
            }
            break;
        }
        int ex = 0;
        rc = mds_bpt_del(st, nk, &ex);
        if (rc != BPT_OK)
            return rc;
        if (!ex)
            return BPT_ERR_CORRUPT;
    }
    return BPT_OK;
}

int mds_rset_contains(bpt_store_t* st, double x, int* out_has)
{
    if (!st || !out_has)
        return BPT_ERR_INVALID;
    *out_has = 0;
    if (isnan(x))
        return BPT_OK;
    x = mds_rset_norm_zero(x);
    uint64_t pk = 0;
    bpt_dval_t pv = bpt_dval_undef();
    int found = 0;
    int rc = mds_bpt_floor(st, bpt_f64_to_ord(x), &pk, &pv, &found);
    if (rc != BPT_OK)
        return rc;
    if (found) {
        double plo = bpt_ord_to_f64(pk);
        double phi = 0.0;
        rc = mds_rset_val_hi(pv, &phi);
        if (rc != BPT_OK)
            return rc;
        if (plo <= x && x < phi)
            *out_has = 1;
    }
    return BPT_OK;
}

int mds_rset_encloses(bpt_store_t* st, double lo, double hi, int* out_has)
{
    if (!st || !out_has)
        return BPT_ERR_INVALID;
    *out_has = 0;
    if (isnan(lo) || isnan(hi))
        return BPT_ERR_INVALID;
    if (!(hi > lo)) {
        *out_has = 1;
        return BPT_OK;
    }
    lo = mds_rset_norm_zero(lo);
    hi = mds_rset_norm_zero(hi);
    uint64_t pk = 0;
    bpt_dval_t pv = bpt_dval_undef();
    int found = 0;
    int rc = mds_bpt_floor(st, bpt_f64_to_ord(lo), &pk, &pv, &found);
    if (rc != BPT_OK)
        return rc;
    if (found) {
        double plo = bpt_ord_to_f64(pk);
        double phi = 0.0;
        rc = mds_rset_val_hi(pv, &phi);
        if (rc != BPT_OK)
            return rc;
        if (plo <= lo && phi >= hi)
            *out_has = 1;
    }
    return BPT_OK;
}

int mds_rset_intersects(bpt_store_t* st, double lo, double hi, int* out_has)
{
    if (!st || !out_has)
        return BPT_ERR_INVALID;
    *out_has = 0;
    if (isnan(lo) || isnan(hi))
        return BPT_ERR_INVALID;
    if (!(hi > lo))
        return BPT_OK;
    lo = mds_rset_norm_zero(lo);
    hi = mds_rset_norm_zero(hi);

    uint64_t klo = bpt_f64_to_ord(lo);
    uint64_t pk = 0;
    bpt_dval_t pv = bpt_dval_undef();
    int found = 0;
    int rc = mds_bpt_floor(st, klo, &pk, &pv, &found);
    if (rc != BPT_OK)
        return rc;
    if (found) {
        double phi = 0.0;
        rc = mds_rset_val_hi(pv, &phi);
        if (rc != BPT_OK)
            return rc;
        if (phi > lo) {
            *out_has = 1;
            return BPT_OK;
        }
    }
    rc = mds_bpt_ceil(st, klo, &pk, &pv, &found);
    if (rc != BPT_OK)
        return rc;
    if (found && bpt_ord_to_f64(pk) < hi)
        *out_has = 1;
    return BPT_OK;
}

int mds_rset_measure(bpt_store_t* st, double* out_measure)
{
    if (!st || !out_measure)
        return BPT_ERR_INVALID;
    double sum = 0.0;
    uint64_t keys[256];
    bpt_dval_t vals[256];
    int has_after = 0;
    uint64_t after = 0u;
    for (;;) {
        size_t n = 0;
        int more = 0;
        uint64_t next = 0u;
        int rc = mds_bpt_scan(st, 0u, UINT64_MAX, has_after, after, 256u, keys, vals, &n, &more, &next);
        if (rc != BPT_OK)
            return rc;
        for (size_t i = 0; i < n; i++) {
            double hi = 0.0;
            rc = mds_rset_val_hi(vals[i], &hi);
            if (rc != BPT_OK)
                return rc;
            sum += hi - bpt_ord_to_f64(keys[i]);
        }
        if (!more || n == 0u)
            break;
        has_after = 1;
        after = next;
    }
    *out_measure = sum;
    return BPT_OK;
}

int mds_rset_ranges(bpt_store_t* st, double** out_lo, double** out_hi, size_t* out_n)
{
    if (!st || !out_lo || !out_hi || !out_n)
        return BPT_ERR_INVALID;
    *out_lo = NULL;
    *out_hi = NULL;
    *out_n = 0;
    uint64_t sz = mds_bpt_size(st);
    if (sz == 0u)
        return BPT_OK;
    if (sz > SIZE_MAX / sizeof(double))
        return BPT_ERR_OOM;

    double* lo = (double*)malloc((size_t)sz * sizeof(double));
    double* hi = (double*)malloc((size_t)sz * sizeof(double));
    if (!lo || !hi) {
        free(lo);
        free(hi);
        return BPT_ERR_OOM;
    }

    uint64_t keys[256];
    bpt_dval_t vals[256];
    size_t pos = 0;
    int has_after = 0;
    uint64_t after = 0u;
    for (;;) {
        size_t n = 0;
        int more = 0;
        uint64_t next = 0u;
        int rc = mds_bpt_scan(st, 0u, UINT64_MAX, has_after, after, 256u, keys, vals, &n, &more, &next);
        if (rc != BPT_OK) {
            free(lo);
            free(hi);
            return rc;
        }
        for (size_t i = 0; i < n && pos < (size_t)sz; i++) {
            double rhi = 0.0;
            rc = mds_rset_val_hi(vals[i], &rhi);
            if (rc != BPT_OK) {
                free(lo);
                free(hi);
                return rc;
            }
            lo[pos] = bpt_ord_to_f64(keys[i]);
            hi[pos] = rhi;
            pos++;
        }
        if (!more || n == 0u)
            break;
        has_after = 1;
        after = next;
    }
    *out_lo = lo;
    *out_hi = hi;
    *out_n = pos;
    return BPT_OK;
}

static int mds_rset_push_pair(double** lo, double** hi, size_t* n, size_t* cap, double a, double b)
{
    if (*n == *cap) {
        size_t nc = *cap ? (*cap << 1) : 16u;
        if (nc > SIZE_MAX / sizeof(double))
            return BPT_ERR_OOM;
        double* nl = *lo ? (double*)realloc(*lo, nc * sizeof(double)) : (double*)malloc(nc * sizeof(double));
        if (!nl)
            return BPT_ERR_OOM;
        *lo = nl;
        double* nh = *hi ? (double*)realloc(*hi, nc * sizeof(double)) : (double*)malloc(nc * sizeof(double));
        if (!nh)
            return BPT_ERR_OOM;
        *hi = nh;
        *cap = nc;
    }
    (*lo)[*n] = a;
    (*hi)[*n] = b;
    (*n)++;
    return BPT_OK;
}

int mds_rset_complement(bpt_store_t* st, double lo, double hi, double** out_lo, double** out_hi, size_t* out_n)
{
    if (!st || !out_lo || !out_hi || !out_n || isnan(lo) || isnan(hi))
        return BPT_ERR_INVALID;
    *out_lo = NULL;
    *out_hi = NULL;
    *out_n = 0;
    if (!(hi > lo))
        return BPT_OK;

    double cur = mds_rset_norm_zero(lo);
    double end = mds_rset_norm_zero(hi);
    size_t n = 0, cap = 0;

    // Check predecessor interval that may already overlap `cur`
    uint64_t pk = 0;
    bpt_dval_t pv = bpt_dval_undef();
    int found = 0;
    int rc = mds_bpt_floor(st, bpt_f64_to_ord(cur), &pk, &pv, &found);
    if (rc != BPT_OK)
        return rc;
    if (found) {
        double phi = 0.0;
        rc = mds_rset_val_hi(pv, &phi);
        if (rc != BPT_OK)
            return rc;
        if (phi > cur)
            cur = phi;
    }

    if (cur < end) {
        uint64_t keys[256];
        bpt_dval_t vals[256];
        int has_after = 0;
        uint64_t after = 0u;
        uint64_t kstart = bpt_f64_to_ord(cur);
        uint64_t kend = bpt_f64_to_ord(end);
        for (;;) {
            size_t cnt = 0;
            int more = 0;
            uint64_t next = 0u;
            rc = mds_bpt_scan(st, kstart, kend, has_after, after, 256u, keys, vals, &cnt, &more, &next);
            if (rc != BPT_OK)
                goto fail;
            for (size_t i = 0; i < cnt; i++) {
                double rlo = bpt_ord_to_f64(keys[i]);
                double rhi = 0.0;
                rc = mds_rset_val_hi(vals[i], &rhi);
                if (rc != BPT_OK)
                    goto fail;
                if (rhi <= cur)
                    continue;
                if (rlo >= end) {
                    more = 0;
                    break;
                }
                if (rlo > cur) {
                    rc = mds_rset_push_pair(out_lo, out_hi, &n, &cap, cur, rlo);
                    if (rc != BPT_OK)
                        goto fail;
                }
                if (rhi > cur)
                    cur = rhi;
                if (cur >= end) {
                    more = 0;
                    break;
                }
            }
            if (!more || cnt == 0u || cur >= end)
                break;
            has_after = 1;
            after = next;
        }
        if (cur < end) {
            rc = mds_rset_push_pair(out_lo, out_hi, &n, &cap, cur, end);
            if (rc != BPT_OK)
                goto fail;
        }
    }
    *out_n = n;
    return BPT_OK;

fail:
    free(*out_lo);
    free(*out_hi);
    *out_lo = NULL;
    *out_hi = NULL;
    *out_n = 0;
    return rc;
}

int mds_rset_scan(bpt_store_t* st, double lo, double hi, int has_after, double after_lo, size_t limit,
    double* out_lo, double* out_hi, size_t* out_n, int* out_has_more, double* out_next_cursor)
{
    if (!st || !out_n || !out_has_more || isnan(lo) || isnan(hi) || (has_after && isnan(after_lo)))
        return BPT_ERR_INVALID;
    if (limit == 0u || lo > hi) {
        *out_n = 0u;
        *out_has_more = 0;
        return BPT_OK;
    }
    if (limit > SIZE_MAX / sizeof(bpt_dval_t))
        return BPT_ERR_OOM;
    uint64_t* keys = (uint64_t*)malloc(limit * sizeof(uint64_t));
    bpt_dval_t* vals = (bpt_dval_t*)malloc(limit * sizeof(bpt_dval_t));
    if (!keys || !vals) {
        free(keys);
        free(vals);
        return BPT_ERR_OOM;
    }
    uint64_t next_u = 0u;
    int rc = mds_bpt_scan(st, bpt_f64_to_ord(mds_rset_norm_zero(lo)),
        bpt_f64_to_ord(mds_rset_norm_zero(hi)),
        has_after, has_after ? bpt_f64_to_ord(mds_rset_norm_zero(after_lo)) : 0u,
        limit, keys, vals, out_n, out_has_more, &next_u);
    if (rc == BPT_OK) {
        for (size_t i = 0; i < *out_n; i++) {
            double rhi = 0.0;
            rc = mds_rset_val_hi(vals[i], &rhi);
            if (rc != BPT_OK)
                break;
            out_lo[i] = bpt_ord_to_f64(keys[i]);
            out_hi[i] = rhi;
        }
        if (rc == BPT_OK && out_next_cursor && *out_n > 0u)
            *out_next_cursor = bpt_ord_to_f64(next_u);
    }
    free(keys);
    free(vals);
    return rc;
}
