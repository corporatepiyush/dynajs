#include "mds-rset-td.h"

#include <math.h>
#include <stdlib.h>

#define MDS_PI 3.14159265358979323846

// --- RangeSet (partitioned B+Tree mapping sortable f64 lo -> f64 hi) ---

static inline double mds_rset_norm_zero(double x)
{
    return (x == 0.0) ? 0.0 : x;
}

int mds_rset_init(mds_store_t* st)
{
    return mds_bpt_init(st, MDS_BPT_KV);
}

uint64_t mds_rset_size(const mds_store_t* st)
{
    return mds_bpt_size(st);
}

int mds_rset_clear(mds_store_t* st)
{
    return mds_bpt_clear(st);
}

int mds_rset_add(mds_store_t* st, double lo, double hi)
{
    if (!st || isnan(lo) || isnan(hi))
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    if (!(hi > lo))
        return MDS_OK;
    lo = mds_rset_norm_zero(lo);
    hi = mds_rset_norm_zero(hi);

    double mlo = lo;
    double mhi = hi;
    uint64_t klo = mds_f64_to_ord(lo);

    // Check predecessor interval whose hi >= lo (adjacent or overlapping)
    uint64_t pk = 0;
    dval_t pv = dval_undef();
    int found = 0;
    int rc = mds_bpt_floor(st, klo, &pk, &pv, &found);
    if (rc != MDS_OK)
        return rc;
    if (found) {
        double plo = mds_ord_to_f64(pk);
        double phi = dval_as_f64(pv);
        if (phi >= mlo) {
            mlo = plo < mlo ? plo : mlo;
            mhi = phi > mhi ? phi : mhi;
            int ex = 0;
            rc = mds_bpt_del(st, pk, &ex);
            if (rc != MDS_OK)
                return rc;
        }
    }

    // Absorb all subsequent intervals with key <= mhi
    for (;;) {
        uint64_t nk = 0;
        dval_t nv = dval_undef();
        int nf = 0;
        rc = mds_bpt_ceil(st, mds_f64_to_ord(mlo), &nk, &nv, &nf);
        if (rc != MDS_OK)
            return rc;
        if (!nf)
            break;
        double nlo = mds_ord_to_f64(nk);
        if (nlo > mhi)
            break;
        double nhi = dval_as_f64(nv);
        if (nhi > mhi)
            mhi = nhi;
        int ex = 0;
        rc = mds_bpt_del(st, nk, &ex);
        if (rc != MDS_OK)
            return rc;
    }

    int rep = 0;
    return mds_bpt_set(st, mds_f64_to_ord(mlo), dval_f64(mhi), 0u, &rep);
}

int mds_rset_remove(mds_store_t* st, double lo, double hi)
{
    if (!st || isnan(lo) || isnan(hi))
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    if (!(hi > lo))
        return MDS_OK;
    lo = mds_rset_norm_zero(lo);
    hi = mds_rset_norm_zero(hi);

    uint64_t klo = mds_f64_to_ord(lo);
    uint64_t pk = 0;
    dval_t pv = dval_undef();
    int found = 0;
    int rc = mds_bpt_floor(st, klo, &pk, &pv, &found);
    if (rc != MDS_OK)
        return rc;
    if (found) {
        double plo = mds_ord_to_f64(pk);
        double phi = dval_as_f64(pv);
        if (phi > lo) {
            int ex = 0;
            rc = mds_bpt_del(st, pk, &ex);
            if (rc != MDS_OK)
                return rc;
            if (plo < lo) {
                int rep = 0;
                rc = mds_bpt_set(st, mds_f64_to_ord(plo), dval_f64(lo), 0u, &rep);
                if (rc != MDS_OK)
                    return rc;
            }
            if (phi > hi) {
                int rep = 0;
                return mds_bpt_set(st, mds_f64_to_ord(hi), dval_f64(phi), 0u, &rep);
            }
        }
    }

    for (;;) {
        uint64_t nk = 0;
        dval_t nv = dval_undef();
        int nf = 0;
        rc = mds_bpt_ceil(st, klo, &nk, &nv, &nf);
        if (rc != MDS_OK)
            return rc;
        if (!nf)
            break;
        double nlo = mds_ord_to_f64(nk);
        if (nlo >= hi)
            break;
        double nhi = dval_as_f64(nv);
        int ex = 0;
        rc = mds_bpt_del(st, nk, &ex);
        if (rc != MDS_OK)
            return rc;
        if (nhi > hi) {
            int rep = 0;
            rc = mds_bpt_set(st, mds_f64_to_ord(hi), dval_f64(nhi), 0u, &rep);
            if (rc != MDS_OK)
                return rc;
            break;
        }
    }
    return MDS_OK;
}

int mds_rset_contains(mds_store_t* st, double x, int* out_has)
{
    if (!st || !out_has)
        return MDS_ERR_INVALID;
    *out_has = 0;
    if (isnan(x))
        return MDS_OK;
    x = mds_rset_norm_zero(x);
    uint64_t pk = 0;
    dval_t pv = dval_undef();
    int found = 0;
    int rc = mds_bpt_floor(st, mds_f64_to_ord(x), &pk, &pv, &found);
    if (rc != MDS_OK)
        return rc;
    if (found) {
        double plo = mds_ord_to_f64(pk);
        double phi = dval_as_f64(pv);
        if (plo <= x && x < phi)
            *out_has = 1;
    }
    return MDS_OK;
}

int mds_rset_encloses(mds_store_t* st, double lo, double hi, int* out_has)
{
    if (!st || !out_has)
        return MDS_ERR_INVALID;
    *out_has = 0;
    if (isnan(lo) || isnan(hi))
        return MDS_ERR_INVALID;
    if (!(hi > lo)) {
        *out_has = 1;
        return MDS_OK;
    }
    lo = mds_rset_norm_zero(lo);
    hi = mds_rset_norm_zero(hi);
    uint64_t pk = 0;
    dval_t pv = dval_undef();
    int found = 0;
    int rc = mds_bpt_floor(st, mds_f64_to_ord(lo), &pk, &pv, &found);
    if (rc != MDS_OK)
        return rc;
    if (found) {
        double plo = mds_ord_to_f64(pk);
        double phi = dval_as_f64(pv);
        if (plo <= lo && phi >= hi)
            *out_has = 1;
    }
    return MDS_OK;
}

int mds_rset_intersects(mds_store_t* st, double lo, double hi, int* out_has)
{
    if (!st || !out_has)
        return MDS_ERR_INVALID;
    *out_has = 0;
    if (isnan(lo) || isnan(hi))
        return MDS_ERR_INVALID;
    if (!(hi > lo))
        return MDS_OK;
    lo = mds_rset_norm_zero(lo);
    hi = mds_rset_norm_zero(hi);

    uint64_t klo = mds_f64_to_ord(lo);
    uint64_t pk = 0;
    dval_t pv = dval_undef();
    int found = 0;
    int rc = mds_bpt_floor(st, klo, &pk, &pv, &found);
    if (rc != MDS_OK)
        return rc;
    if (found && dval_as_f64(pv) > lo) {
        *out_has = 1;
        return MDS_OK;
    }
    rc = mds_bpt_ceil(st, klo, &pk, &pv, &found);
    if (rc != MDS_OK)
        return rc;
    if (found && mds_ord_to_f64(pk) < hi)
        *out_has = 1;
    return MDS_OK;
}

int mds_rset_measure(mds_store_t* st, double* out_measure)
{
    if (!st || !out_measure)
        return MDS_ERR_INVALID;
    double sum = 0.0;
    uint64_t keys[256];
    dval_t vals[256];
    int has_after = 0;
    uint64_t after = 0u;
    for (;;) {
        size_t n = 0;
        int more = 0;
        uint64_t next = 0u;
        int rc = mds_bpt_scan(st, 0u, UINT64_MAX, has_after, after, 256u, keys, vals, &n, &more, &next);
        if (rc != MDS_OK)
            return rc;
        for (size_t i = 0; i < n; i++)
            sum += dval_as_f64(vals[i]) - mds_ord_to_f64(keys[i]);
        if (!more || n == 0u)
            break;
        has_after = 1;
        after = next;
    }
    *out_measure = sum;
    return MDS_OK;
}

int mds_rset_ranges(mds_store_t* st, double** out_lo, double** out_hi, size_t* out_n)
{
    if (!st || !out_lo || !out_hi || !out_n)
        return MDS_ERR_INVALID;
    *out_lo = NULL;
    *out_hi = NULL;
    *out_n = 0;
    uint64_t sz = mds_bpt_size(st);
    if (sz == 0u)
        return MDS_OK;

    double* lo = (double*)malloc((size_t)sz * sizeof(double));
    double* hi = (double*)malloc((size_t)sz * sizeof(double));
    if (!lo || !hi) {
        free(lo);
        free(hi);
        return MDS_ERR_OOM;
    }

    uint64_t keys[256];
    dval_t vals[256];
    size_t pos = 0;
    int has_after = 0;
    uint64_t after = 0u;
    for (;;) {
        size_t n = 0;
        int more = 0;
        uint64_t next = 0u;
        int rc = mds_bpt_scan(st, 0u, UINT64_MAX, has_after, after, 256u, keys, vals, &n, &more, &next);
        if (rc != MDS_OK) {
            free(lo);
            free(hi);
            return rc;
        }
        for (size_t i = 0; i < n && pos < (size_t)sz; i++) {
            lo[pos] = mds_ord_to_f64(keys[i]);
            hi[pos] = dval_as_f64(vals[i]);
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
    return MDS_OK;
}

static int mds_rset_push_pair(double** lo, double** hi, size_t* n, size_t* cap, double a, double b)
{
    if (*n == *cap) {
        size_t nc = *cap ? (*cap << 1) : 16u;
        double* nl = (double*)realloc(*lo, nc * sizeof(double));
        if (!nl)
            return MDS_ERR_OOM;
        *lo = nl;
        double* nh = (double*)realloc(*hi, nc * sizeof(double));
        if (!nh)
            return MDS_ERR_OOM;
        *hi = nh;
        *cap = nc;
    }
    (*lo)[*n] = a;
    (*hi)[*n] = b;
    (*n)++;
    return MDS_OK;
}

int mds_rset_complement(mds_store_t* st, double lo, double hi, double** out_lo, double** out_hi, size_t* out_n)
{
    if (!st || !out_lo || !out_hi || !out_n || isnan(lo) || isnan(hi))
        return MDS_ERR_INVALID;
    *out_lo = NULL;
    *out_hi = NULL;
    *out_n = 0;
    if (!(hi > lo))
        return MDS_OK;

    double cur = mds_rset_norm_zero(lo);
    double end = mds_rset_norm_zero(hi);
    size_t n = 0, cap = 0;

    // Check predecessor interval that may already overlap `cur`
    uint64_t pk = 0;
    dval_t pv = dval_undef();
    int found = 0;
    int rc = mds_bpt_floor(st, mds_f64_to_ord(cur), &pk, &pv, &found);
    if (rc != MDS_OK)
        return rc;
    if (found) {
        double phi = dval_as_f64(pv);
        if (phi > cur)
            cur = phi;
    }

    if (cur < end) {
        uint64_t keys[256];
        dval_t vals[256];
        int has_after = 0;
        uint64_t after = 0u;
        uint64_t kstart = mds_f64_to_ord(cur);
        uint64_t kend = mds_f64_to_ord(end);
        for (;;) {
            size_t cnt = 0;
            int more = 0;
            uint64_t next = 0u;
            rc = mds_bpt_scan(st, kstart, kend, has_after, after, 256u, keys, vals, &cnt, &more, &next);
            if (rc != MDS_OK)
                goto fail;
            for (size_t i = 0; i < cnt; i++) {
                double rlo = mds_ord_to_f64(keys[i]);
                double rhi = dval_as_f64(vals[i]);
                if (rhi <= cur)
                    continue;
                if (rlo >= end) {
                    more = 0;
                    break;
                }
                if (rlo > cur) {
                    rc = mds_rset_push_pair(out_lo, out_hi, &n, &cap, cur, rlo);
                    if (rc != MDS_OK)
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
            if (rc != MDS_OK)
                goto fail;
        }
    }
    *out_n = n;
    return MDS_OK;

fail:
    free(*out_lo);
    free(*out_hi);
    *out_lo = NULL;
    *out_hi = NULL;
    *out_n = 0;
    return rc;
}

int mds_rset_scan(mds_store_t* st, double lo, double hi, int has_after, double after_lo, size_t limit,
    double* out_lo, double* out_hi, size_t* out_n, int* out_has_more, double* out_next_cursor)
{
    if (!st || !out_n || !out_has_more || isnan(lo) || isnan(hi) || (has_after && isnan(after_lo)))
        return MDS_ERR_INVALID;
    if (limit == 0u || lo > hi) {
        *out_n = 0u;
        *out_has_more = 0;
        return MDS_OK;
    }
    uint64_t* keys = (uint64_t*)malloc(limit * sizeof(uint64_t));
    dval_t* vals = (dval_t*)malloc(limit * sizeof(dval_t));
    if (!keys || !vals) {
        free(keys);
        free(vals);
        return MDS_ERR_OOM;
    }
    uint64_t next_u = 0u;
    int rc = mds_bpt_scan(st, mds_f64_to_ord(mds_rset_norm_zero(lo)),
        mds_f64_to_ord(mds_rset_norm_zero(hi)),
        has_after, has_after ? mds_f64_to_ord(mds_rset_norm_zero(after_lo)) : 0u,
        limit, keys, vals, out_n, out_has_more, &next_u);
    if (rc == MDS_OK) {
        for (size_t i = 0; i < *out_n; i++) {
            out_lo[i] = mds_ord_to_f64(keys[i]);
            out_hi[i] = dval_as_f64(vals[i]);
        }
        if (out_next_cursor && *out_n > 0u)
            *out_next_cursor = mds_ord_to_f64(next_u);
    }
    free(keys);
    free(vals);
    return rc;
}

// --- TDigest (k1 scale merging digest persisted in partitions) ---

static int mds_td_cent_cmp(const void* a, const void* b)
{
    const mds_td_cent_t* p = (const mds_td_cent_t*)a;
    const mds_td_cent_t* q = (const mds_td_cent_t*)b;
    int np = isnan(p->m), nq = isnan(q->m);
    if (np || nq)
        return np == nq ? 0 : (np ? 1 : -1);
    if (p->m != q->m)
        return (p->m > q->m) - (p->m < q->m);
    if (signbit(p->m) != signbit(q->m))
        return signbit(p->m) ? -1 : 1;
    return (p->w > q->w) - (p->w < q->w);
}

static inline double mds_td_k(double q, double d)
{
    if (q <= 0.0)
        q = 0.0;
    else if (q >= 1.0)
        q = 1.0;
    return d / (2.0 * MDS_PI) * asin(2.0 * q - 1.0);
}

static inline double mds_td_kinv(double k, double d)
{
    if (k <= -d / 4.0)
        return 0.0;
    if (k >= d / 4.0)
        return 1.0;
    return (sin(k * 2.0 * MDS_PI / d) + 1.0) / 2.0;
}

static inline double mds_td_clamp_mean(double m, double lo, double hi)
{
    return m < lo ? lo : m > hi ? hi : m == m ? m : (lo * 0.5 + hi * 0.5);
}

static uint32_t mds_td_pass(mds_td_cent_t* c, uint32_t n, double delta, double total)
{
    if (!c || n == 0u)
        return 0u;
    uint32_t out = 0u, run = 1u;
    double so_far = 0.0;
    double w = c[0].w;
    double mean = c[0].m;
    double m0 = c[0].m;
    double m1 = m0;
    double wlimit = mds_td_kinv(mds_td_k(0.0, delta) + 1.0, delta) * total;
    for (uint32_t i = 1u; i < n; i++) {
        double nw = c[i].w;
        if (so_far + w + nw <= wlimit) {
            // Convex combination in [min, max]: overflow-proof up to +-DBL_MAX
            double tw = w + nw;
            mean = mean * (w / tw) + c[i].m * (nw / tw);
            w = tw;
            m1 = c[i].m;
            run++;
        } else {
            c[out].m = (run == 1u) ? m0 : mds_td_clamp_mean(mean, m0, m1);
            c[out].w = w;
            out++;
            so_far += w;
            wlimit = mds_td_kinv(mds_td_k(so_far / total, delta) + 1.0, delta) * total;
            m0 = m1 = mean = c[i].m;
            w = nw;
            run = 1u;
        }
    }
    c[out].m = (run == 1u) ? m0 : mds_td_clamp_mean(mean, m0, m1);
    c[out].w = w;
    return out + 1u;
}

static inline int mds_td_below(double a, double b)
{
    return a < b || (a == b && signbit(a) && !signbit(b));
}

static int mds_td_read_all(mds_store_t* st, mds_td_cent_t** out_buf, uint32_t* out_len)
{
    const mds_td_smeta_t* sm = (const mds_td_smeta_t*)mds_store_smeta_const(st);
    uint32_t total_c = sm->n + sm->nbuf;
    *out_len = total_c;
    if (total_c == 0u) {
        *out_buf = NULL;
        return MDS_OK;
    }
    mds_td_cent_t* buf = (mds_td_cent_t*)calloc((size_t)total_c, sizeof(mds_td_cent_t));
    if (!buf)
        return MDS_ERR_OOM;
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t epp = sm->epp;
    uint32_t rem = total_c;
    uint32_t pos = 0u;
    for (uint32_t p = 0; p < sm->num_parts && rem > 0u; p++) {
        uint32_t take = rem < epp ? rem : epp;
        const void* pbase = NULL;
        int rc = mds_part_acquire_ro(st, pids[p], &pbase);
        if (rc != MDS_OK) {
            free(buf);
            return rc;
        }
        memcpy(buf + pos, pbase, (size_t)take * sizeof(mds_td_cent_t));
        mds_part_release_ro(st, pids[p]);
        pos += take;
        rem -= take;
    }
    *out_buf = buf;
    return MDS_OK;
}

static int mds_td_write_all(mds_store_t* st, const mds_td_cent_t* buf, uint32_t len)
{
    const mds_td_smeta_t* sm = (const mds_td_smeta_t*)mds_store_smeta_const(st);
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t epp = sm->epp;
    uint32_t rem = len;
    uint32_t pos = 0u;
    for (uint32_t p = 0; p < sm->num_parts && rem > 0u; p++) {
        uint32_t take = rem < epp ? rem : epp;
        void* pbase = NULL;
        int rc = mds_part_acquire_rw(st, pids[p], &pbase);
        if (rc != MDS_OK)
            return rc;
        memcpy(pbase, buf + pos, (size_t)take * sizeof(mds_td_cent_t));
        mds_part_release_rw(st, pids[p], 1);
        pos += take;
        rem -= take;
    }
    return MDS_OK;
}

static int mds_td_compress_store(mds_store_t* st)
{
    mds_td_smeta_t* sm = (mds_td_smeta_t*)mds_store_smeta(st);
    if (sm->nbuf == 0u)
        return MDS_OK;
    mds_td_cent_t* buf = NULL;
    uint32_t len = 0u;
    int rc = mds_td_read_all(st, &buf, &len);
    if (rc != MDS_OK)
        return rc;
    qsort(buf, len, sizeof(mds_td_cent_t), mds_td_cent_cmp);
    uint32_t nn = mds_td_pass(buf, len, sm->delta, sm->total);
    if (nn >= sm->cap)
        nn = mds_td_pass(buf, nn, sm->delta, sm->total);
    rc = mds_td_write_all(st, buf, nn);
    double s = 0.0;
    for (uint32_t i = 0; i < nn; i++)
        s += buf[i].w;
    free(buf);
    if (rc != MDS_OK)
        return rc;
    sm = (mds_td_smeta_t*)mds_store_smeta(st);
    sm->n = nn;
    sm->nbuf = 0u;
    sm->total = s;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_td_init(mds_store_t* st, double delta)
{
    if (!st || !(delta >= MDS_TDIGEST_MIN_DELTA && delta <= MDS_TDIGEST_MAX_DELTA))
        return MDS_ERR_INVALID;
    mds_td_smeta_t* sm = (mds_td_smeta_t*)mds_store_smeta(st);
    if (sm->magic == MDS_TDIGEST_MAGIC)
        return MDS_OK;

    uint32_t cap = (uint32_t)(delta * 6.0) + 64u;
    uint32_t epp = mds_store_part_size(st) / (uint32_t)sizeof(mds_td_cent_t);
    uint32_t nparts = (cap + epp - 1u) / epp;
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

    sm = (mds_td_smeta_t*)mds_store_smeta(st);
    sm->magic = MDS_TDIGEST_MAGIC;
    sm->n = 0u;
    sm->nbuf = 0u;
    sm->cap = cap;
    sm->num_parts = nparts;
    sm->epp = epp;
    sm->delta = delta;
    sm->total = 0.0;
    sm->min = (double)INFINITY;
    sm->max = -(double)INFINITY;
    sm->sum = 0.0;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

static int mds_td_put_one(mds_store_t* st, double x, double w)
{
    mds_td_smeta_t* sm = (mds_td_smeta_t*)mds_store_smeta(st);
    if (sm->n + sm->nbuf >= sm->cap) {
        int rc = mds_td_compress_store(st);
        if (rc != MDS_OK)
            return rc;
        sm = (mds_td_smeta_t*)mds_store_smeta(st);
        if (sm->n + sm->nbuf >= sm->cap)
            return MDS_ERR_FULL;
    }
    uint32_t idx = sm->n + sm->nbuf;
    const uint32_t* pids = (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
    uint32_t pid = pids[idx / sm->epp];
    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    mds_td_cent_t* arr = (mds_td_cent_t*)pbase;
    arr[idx % sm->epp].m = x;
    arr[idx % sm->epp].w = w;
    mds_part_release_rw(st, pid, 1);

    sm->nbuf++;
    sm->total += w;
    if (mds_td_below(x, sm->min))
        sm->min = x;
    if (mds_td_below(sm->max, x))
        sm->max = x;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_td_add(mds_store_t* st, double x, double w)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    if (!isfinite(x) || !(w > 0.0) || !isfinite(w))
        return MDS_ERR_INVALID;
    mds_td_smeta_t* sm = (mds_td_smeta_t*)mds_store_smeta(st);
    double xw = x * w;
    if (!(sm->total + w <= MDS_TDIGEST_MAX_TOTAL) || !isfinite(xw) || !isfinite(sm->sum + xw))
        return MDS_ERR_FULL;
    int rc = mds_td_put_one(st, x, w);
    if (rc == MDS_OK)
        ((mds_td_smeta_t*)mds_store_smeta(st))->sum += xw;
    return rc;
}

int mds_td_add_many(mds_store_t* st, const double* vals, const double* weights, size_t n)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    mds_td_smeta_t* sm = (mds_td_smeta_t*)mds_store_smeta(st);
    double nt = sm->total;
    double ns = sm->sum;
    for (size_t i = 0; i < n; i++) {
        double wi = weights ? weights[i] : 1.0;
        double xw = vals[i] * wi;
        if (!isfinite(vals[i]) || !(wi > 0.0) || !isfinite(wi))
            return MDS_ERR_INVALID;
        nt += wi;
        ns += xw;
        if (!(nt <= MDS_TDIGEST_MAX_TOTAL) || !isfinite(xw) || !isfinite(ns))
            return MDS_ERR_FULL;
    }
    for (size_t i = 0; i < n; i++) {
        double wi = weights ? weights[i] : 1.0;
        int rc = mds_td_put_one(st, vals[i], wi);
        if (rc != MDS_OK)
            return rc;
        ((mds_td_smeta_t*)mds_store_smeta(st))->sum += vals[i] * wi;
    }
    return MDS_OK;
}

// Build a non-mutating compressed view (safe on readOnly instances!)
static int mds_td_build_view(mds_store_t* st, mds_td_cent_t** out_c, uint32_t* out_n, double* out_total)
{
    const mds_td_smeta_t* sm = (const mds_td_smeta_t*)mds_store_smeta_const(st);
    *out_c = NULL;
    *out_n = 0u;
    *out_total = sm->total;
    uint32_t raw_n = 0u;
    mds_td_cent_t* buf = NULL;
    int rc = mds_td_read_all(st, &buf, &raw_n);
    if (rc != MDS_OK)
        return rc;
    if (raw_n == 0u)
        return MDS_OK;
    if (sm->nbuf > 0u) {
        qsort(buf, raw_n, sizeof(mds_td_cent_t), mds_td_cent_cmp);
        uint32_t cn = mds_td_pass(buf, raw_n, sm->delta, sm->total);
        *out_n = cn <= raw_n ? cn : raw_n;
    } else {
        *out_n = raw_n;
    }
    *out_c = buf;
    return MDS_OK;
}

static double mds_td_wavg(double x1, double w1, double x2, double w2)
{
    double lo = x1 < x2 ? x1 : x2;
    double hi = x1 < x2 ? x2 : x1;
    if (!(w1 + w2 > 0.0))
        return x1 / 2.0 + x2 / 2.0;
    double r = (x1 * w1 + x2 * w2) / (w1 + w2);
    if (!isfinite(r)) {
        double f = w2 / (w1 + w2);
        r = x1 * (1.0 - f) + x2 * f;
    }
    return r < lo ? lo : r > hi ? hi : r == r ? r : (lo / 2.0 + hi / 2.0);
}

static double mds_td_span(double lo, double hi, double r)
{
    return r < lo ? lo : r > hi ? hi : r == r ? r : (lo / 2.0 + hi / 2.0);
}

static double mds_td_tail(double edge, double m, double f)
{
    double r = edge + f * (m - edge);
    if (!isfinite(r)) {
        f = f > 0.0 ? (f < 1.0 ? f : 1.0) : 0.0;
        r = edge * (1.0 - f) + m * f;
    }
    return edge < m ? mds_td_span(edge, m, r) : mds_td_span(m, edge, r);
}

static double mds_td_q_eval(const mds_td_cent_t* c, size_t n, double W, double mn, double mx, double q)
{
    if (!c || n == 0u)
        return (double)NAN;
    if (n == 1u)
        return c[0].m;
    if (q <= 0.0)
        return mn;
    if (q >= 1.0)
        return mx;
    double u = 1.0;
    for (size_t i = 0; i < n; i++) {
        if (c[i].w < u)
            u = c[i].w;
    }
    double index = q * W;
    if (index < u)
        return mn;
    if (c[0].w > u && index < c[0].w / 2.0)
        return mds_td_tail(mn, c[0].m, (index - u) / (c[0].w / 2.0 - u));
    if (index > W - u)
        return mx;
    size_t last = n - 1u;
    if (c[last].w > u && W - index <= c[last].w / 2.0) {
        double d = c[last].w / 2.0 - u;
        if (!(d > 0.0))
            return mx;
        return mds_td_tail(mx, c[last].m, (W - index - u) / d);
    }
    double so_far = c[0].w / 2.0;
    for (size_t i = 0; i + 1u < n; i++) {
        double dw = (c[i].w + c[i + 1u].w) / 2.0;
        if (so_far + dw > index) {
            double lu = 0.0, ru = 0.0;
            if (c[i].w == u) {
                if (index - so_far < 0.5 * u)
                    return c[i].m;
                lu = 0.5 * u;
            }
            if (c[i + 1u].w == u) {
                if (so_far + dw - index <= 0.5 * u)
                    return c[i + 1u].m;
                ru = 0.5 * u;
            }
            double z1 = index - so_far - lu;
            double z2 = so_far + dw - index - ru;
            return mds_td_wavg(c[i].m, z2, c[i + 1u].m, z1);
        }
        so_far += dw;
    }
    double z1 = index - so_far;
    double z2 = c[last].w / 2.0 - z1;
    if (z1 < 0.0)
        z1 = 0.0;
    if (z2 < 0.0)
        z2 = 0.0;
    if (z1 + z2 == 0.0)
        return c[last].m;
    return mds_td_wavg(c[last].m, z2, mx, z1);
}

static double mds_td_lerp(double py, double ky, double x, double px, double kx)
{
    double r = py + (ky - py) * (x - px) / (kx - px);
    if (isfinite(r))
        return r;
    double f = (x / 2.0 - px / 2.0) / (kx / 2.0 - px / 2.0);
    f = f > 0.0 ? (f < 1.0 ? f : 1.0) : 0.0;
    return py + (ky - py) * f;
}

static double mds_td_cdf_eval(const mds_td_cent_t* c, uint32_t n, double total, double mn, double mx, double x)
{
    if (n == 0u)
        return (double)NAN;
    if (x < mn)
        return 0.0;
    if (x >= mx)
        return 1.0;
    if (n == 1u)
        return mx > mn ? (x / 2.0 - mn / 2.0) / (mx / 2.0 - mn / 2.0) : 0.5;
    double cum = 0.0;
    double px = mn;
    double py = 0.0;
    for (uint32_t i = 0; i < n; i++) {
        double kx = c[i].m;
        double ky = cum + c[i].w / 2.0;
        if (x < kx) {
            if (kx <= px)
                return ky / total;
            return mds_td_lerp(py, ky, x, px, kx) / total;
        }
        px = kx;
        py = ky;
        cum += c[i].w;
    }
    if (mx <= px)
        return 1.0;
    return mds_td_lerp(py, total, x, px, mx) / total;
}

int mds_td_quantile(mds_store_t* st, double q, double* out)
{
    if (!st || !out || isnan(q))
        return MDS_ERR_INVALID;
    return mds_td_quantiles(st, &q, out, 1u);
}

int mds_td_quantiles(mds_store_t* st, const double* qs, double* out, size_t n)
{
    if (!st || (n > 0u && (!qs || !out)))
        return MDS_ERR_INVALID;
    for (size_t i = 0; i < n; i++) {
        if (isnan(qs[i]))
            return MDS_ERR_INVALID;
    }
    const mds_td_smeta_t* sm = (const mds_td_smeta_t*)mds_store_smeta_const(st);
    mds_td_cent_t* c = NULL;
    uint32_t cn = 0u;
    double W = 0.0;
    int rc = mds_td_build_view(st, &c, &cn, &W);
    if (rc != MDS_OK)
        return rc;
    for (size_t i = 0; i < n; i++) {
        double r = mds_td_q_eval(c, cn, W, sm->min, sm->max, qs[i]);
        out[i] = (cn == 0u) ? (double)NAN : (r < sm->min ? sm->min : r > sm->max ? sm->max : r);
    }
    free(c);
    return MDS_OK;
}

int mds_td_cdf(mds_store_t* st, double x, double* out)
{
    if (!st || !out || isnan(x))
        return MDS_ERR_INVALID;
    return mds_td_cdfs(st, &x, out, 1u);
}

int mds_td_cdfs(mds_store_t* st, const double* xs, double* out, size_t n)
{
    if (!st || (n > 0u && (!xs || !out)))
        return MDS_ERR_INVALID;
    for (size_t i = 0; i < n; i++) {
        if (isnan(xs[i]))
            return MDS_ERR_INVALID;
    }
    const mds_td_smeta_t* sm = (const mds_td_smeta_t*)mds_store_smeta_const(st);
    mds_td_cent_t* c = NULL;
    uint32_t cn = 0u;
    double W = 0.0;
    int rc = mds_td_build_view(st, &c, &cn, &W);
    if (rc != MDS_OK)
        return rc;
    for (size_t i = 0; i < n; i++) {
        double r = mds_td_cdf_eval(c, cn, W, sm->min, sm->max, xs[i]);
        out[i] = (cn == 0u) ? (double)NAN : (r < 0.0 ? 0.0 : r > 1.0 ? 1.0 : r);
    }
    free(c);
    return MDS_OK;
}

int mds_td_merge(mds_store_t* dst, mds_store_t* src)
{
    if (!dst || !src)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(dst))
        return MDS_ERR_RDONLY;
    const mds_td_smeta_t* da = (const mds_td_smeta_t*)mds_store_smeta_const(dst);
    const mds_td_smeta_t* sb = (const mds_td_smeta_t*)mds_store_smeta_const(src);
    if (sb->n + sb->nbuf == 0u)
        return MDS_OK;
    if (!(da->total + sb->total <= MDS_TDIGEST_MAX_TOTAL) || !isfinite(da->sum + sb->sum))
        return MDS_ERR_FULL;

    double bmin = sb->min;
    double bmax = sb->max;
    double bsum = sb->sum;
    mds_td_cent_t* c = NULL;
    uint32_t cn = 0u;
    double W = 0.0;
    int rc = mds_td_build_view(src, &c, &cn, &W);
    if (rc != MDS_OK)
        return rc;
    for (uint32_t i = 0; i < cn; i++) {
        rc = mds_td_put_one(dst, c[i].m, c[i].w);
        if (rc != MDS_OK) {
            free(c);
            return rc;
        }
    }
    free(c);
    mds_td_smeta_t* d = (mds_td_smeta_t*)mds_store_smeta(dst);
    d->sum += bsum;
    if (mds_td_below(bmin, d->min))
        d->min = bmin;
    if (mds_td_below(d->max, bmax))
        d->max = bmax;
    mds_store_mark_meta_dirty(dst);
    return MDS_OK;
}

int mds_td_clear(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    mds_td_smeta_t* sm = (mds_td_smeta_t*)mds_store_smeta(st);
    sm->n = 0u;
    sm->nbuf = 0u;
    sm->total = 0.0;
    sm->sum = 0.0;
    sm->min = (double)INFINITY;
    sm->max = -(double)INFINITY;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

int mds_td_centroid_count(mds_store_t* st, uint32_t* out_n)
{
    if (!st || !out_n)
        return MDS_ERR_INVALID;
    mds_td_cent_t* c = NULL;
    uint32_t cn = 0u;
    double W = 0.0;
    int rc = mds_td_build_view(st, &c, &cn, &W);
    if (rc != MDS_OK)
        return rc;
    free(c);
    *out_n = cn;
    return MDS_OK;
}
