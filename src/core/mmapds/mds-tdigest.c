#include "mds-tdigest.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>

#define MDS_PI 3.14159265358979323846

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

#define MDS_TD_DATA_OFF 64u

static inline mds_td_cent_t* mds_td_cents(void* pbase)
{
    return (mds_td_cent_t*)(void*)((uint8_t*)pbase + MDS_TD_DATA_OFF);
}

static inline const mds_td_cent_t* mds_td_cents_const(const void* pbase)
{
    return (const mds_td_cent_t*)(const void*)((const uint8_t*)pbase + MDS_TD_DATA_OFF);
}

static inline int mds_td_part_valid(uint32_t pid, const void* pbase)
{
    const td_dpart_hdr_t* dh = (const td_dpart_hdr_t*)pbase;
    return dh->magic == TD_DPART_MAGIC && dh->part_id == pid && dh->ds_kind == (uint32_t)TD_KIND_TDIGEST;
}

static int mds_td_read_all(td_store_t* st, mds_td_cent_t** out_buf, uint32_t* out_len)
{
    const mds_td_smeta_t* sm = (const mds_td_smeta_t*)td_store_smeta_const(st);
    uint32_t total_c = sm->n + sm->nbuf;
    *out_len = total_c;
    if (total_c == 0u) {
        *out_buf = NULL;
        return TD_OK;
    }
    mds_td_cent_t* buf = (mds_td_cent_t*)calloc((size_t)total_c, sizeof(mds_td_cent_t));
    if (!buf)
        return TD_ERR_OOM;
    const uint32_t* pids = (const uint32_t*)td_store_routing_ptr_const(st, NULL);
    uint32_t epp = sm->epp;
    uint32_t np = sm->num_parts;
    uint32_t rem = total_c;
    uint32_t pos = 0u;
    for (uint32_t p = 0u; p < np && rem > 0u; p++) {
        uint32_t take = rem < epp ? rem : epp;
        const void* pbase = NULL;
        int rc = td_part_acquire_ro(st, pids[p], &pbase);
        if (rc != TD_OK) {
            free(buf);
            return rc;
        }
        if (!mds_td_part_valid(pids[p], pbase)) {
            td_part_release_ro(st, pids[p]);
            free(buf);
            return TD_ERR_CORRUPT;
        }
        const mds_td_cent_t* src = mds_td_cents_const(pbase);
        for (uint32_t i = 0u; i < take; i++) {
            if (!isfinite(src[i].m) || !isfinite(src[i].w) || !(src[i].w > 0.0)) {
                td_part_release_ro(st, pids[p]);
                free(buf);
                return TD_ERR_CORRUPT;
            }
            buf[pos + i] = src[i];
        }
        td_part_release_ro(st, pids[p]);
        pos += take;
        rem -= take;
    }
    *out_buf = buf;
    return TD_OK;
}

static int mds_td_write_all(td_store_t* st, const mds_td_cent_t* buf, uint32_t len)
{
    const mds_td_smeta_t* sm = (const mds_td_smeta_t*)td_store_smeta_const(st);
    const uint32_t* pids = (const uint32_t*)td_store_routing_ptr_const(st, NULL);
    uint32_t epp = sm->epp;
    uint32_t np = sm->num_parts;
    // Validate all target partition headers BEFORE mutating any partition
    for (uint32_t p = 0u; p < np; p++) {
        const void* pbase = NULL;
        int rc = td_part_acquire_ro(st, pids[p], &pbase);
        if (rc != TD_OK)
            return rc;
        int ok = mds_td_part_valid(pids[p], pbase);
        td_part_release_ro(st, pids[p]);
        if (!ok)
            return TD_ERR_CORRUPT;
    }
    uint32_t rem = len;
    uint32_t pos = 0u;
    for (uint32_t p = 0u; p < np; p++) {
        uint32_t take = rem < epp ? rem : epp;
        void* pbase = NULL;
        int rc = td_part_acquire_rw(st, pids[p], &pbase);
        if (rc != TD_OK)
            return rc;
        if (!mds_td_part_valid(pids[p], pbase)) {
            td_part_release_rw(st, pids[p], 0);
            return TD_ERR_CORRUPT;
        }
        if (take > 0u)
            memcpy(mds_td_cents(pbase), buf + pos, (size_t)take * sizeof(mds_td_cent_t));
        uint32_t used = MDS_TD_DATA_OFF + take * (uint32_t)sizeof(mds_td_cent_t);
        td_dpart_hdr_t* dh = (td_dpart_hdr_t*)pbase;
        dh->item_count = take;
        dh->used_bytes = used;
        td_part_set_used(st, pids[p], used);
        td_part_release_rw(st, pids[p], 1);
        pos += take;
        rem -= take;
    }
    return TD_OK;
}

static double mds_td_sum_weights(const mds_td_cent_t* buf, uint32_t len)
{
    double sum = 0.0;
    double comp = 0.0;
    for (uint32_t i = 0u; i < len; i++) {
        double y = buf[i].w - comp;
        double t = sum + y;
        comp = (t - sum) - y;
        sum = t;
    }
    return sum;
}

static int mds_td_compress_store(td_store_t* st)
{
    mds_td_smeta_t* sm = (mds_td_smeta_t*)td_store_smeta(st);
    if (sm->nbuf == 0u)
        return TD_OK;
    mds_td_cent_t* buf = NULL;
    uint32_t len = 0u;
    int rc = mds_td_read_all(st, &buf, &len);
    if (rc != TD_OK)
        return rc;
    qsort(buf, len, sizeof(mds_td_cent_t), mds_td_cent_cmp);
    double exact_total = mds_td_sum_weights(buf, len);
    uint32_t nn = mds_td_pass(buf, len, sm->delta, exact_total);
    if (nn >= sm->cap)
        nn = mds_td_pass(buf, nn, sm->delta, exact_total);
    rc = mds_td_write_all(st, buf, nn);
    double s = mds_td_sum_weights(buf, nn);
    free(buf);
    if (rc != TD_OK)
        return rc;
    sm = (mds_td_smeta_t*)td_store_smeta(st);
    sm->n = nn;
    sm->nbuf = 0u;
    sm->total = s;
    td_store_mark_meta_dirty(st);
    return TD_OK;
}

int mds_td_init(td_store_t* st, double delta)
{
    if (!st || !(delta >= MDS_TDIGEST_MIN_DELTA && delta <= MDS_TDIGEST_MAX_DELTA))
        return TD_ERR_INVALID;
    mds_td_smeta_t* sm = (mds_td_smeta_t*)td_store_smeta(st);
    if (sm->magic == MDS_TDIGEST_MAGIC)
        return TD_OK;
    if (td_store_is_readonly(st))
        return TD_ERR_RDONLY;

    uint32_t cap = (uint32_t)(delta * 6.0) + 64u;
    uint32_t psize = td_store_part_size(st);
    uint32_t epp = (psize - MDS_TD_DATA_OFF) / (uint32_t)sizeof(mds_td_cent_t);
    uint32_t nparts = (cap + epp - 1u) / epp;
    int rc = td_store_routing_resize(st, (size_t)nparts * sizeof(uint32_t));
    if (rc != TD_OK)
        return rc;
    uint32_t alloc_n = 0u;
    for (uint32_t p = 0u; p < nparts; p++) {
        uint32_t pid = TD_INVALID_ID;
        rc = td_part_alloc(st, TD_PART_ACTIVE, &pid);
        if (rc != TD_OK)
            break;
        void* pbase = NULL;
        rc = td_part_acquire_rw(st, pid, &pbase);
        if (rc != TD_OK) {
            (void)td_part_free(st, pid);
            break;
        }
        td_dpart_hdr_init((td_dpart_hdr_t*)pbase, pid, TD_KIND_TDIGEST, MDS_TD_DATA_OFF);
        td_part_set_used(st, pid, MDS_TD_DATA_OFF);
        td_part_release_rw(st, pid, 1);
        ((uint32_t*)td_store_routing_ptr(st, NULL))[alloc_n++] = pid;
    }
    if (rc != TD_OK) {
        const uint32_t* pids = (const uint32_t*)td_store_routing_ptr_const(st, NULL);
        for (uint32_t i = 0u; i < alloc_n; i++)
            (void)td_part_free(st, pids[i]);
        return rc;
    }
    td_store_mark_routing_dirty(st, 0u, (size_t)nparts * sizeof(uint32_t));

    sm = (mds_td_smeta_t*)td_store_smeta(st);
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
    td_store_mark_meta_dirty(st);
    return TD_OK;
}

int mds_td_validate_open(const td_store_t* st)
{
    if (!st)
        return TD_ERR_CORRUPT;
    const mds_td_smeta_t* sm = (const mds_td_smeta_t*)td_store_smeta_const(st);
    uint32_t psize = td_store_part_size(st);
    uint32_t max_epp = (psize > MDS_TD_DATA_OFF) ? ((psize - MDS_TD_DATA_OFF) / (uint32_t)sizeof(mds_td_cent_t)) : 0u;
    if (sm->magic != MDS_TDIGEST_MAGIC
        || !(sm->delta >= MDS_TDIGEST_MIN_DELTA && sm->delta <= MDS_TDIGEST_MAX_DELTA))
        return TD_ERR_CORRUPT;
    uint32_t exp_cap = (uint32_t)(sm->delta * 6.0) + 64u;
    if (sm->cap != exp_cap || sm->epp == 0u || sm->epp > max_epp || sm->num_parts == 0u
        || (uint64_t)sm->num_parts != ((uint64_t)sm->cap + (uint64_t)sm->epp - 1ull) / (uint64_t)sm->epp
        || (uint64_t)sm->n + (uint64_t)sm->nbuf > (uint64_t)sm->cap)
        return TD_ERR_CORRUPT;
    uint64_t cnt = (uint64_t)sm->n + (uint64_t)sm->nbuf;
    if (!isfinite(sm->total) || !isfinite(sm->sum) || sm->total < 0.0 || sm->total > MDS_TDIGEST_MAX_TOTAL)
        return TD_ERR_CORRUPT;
    if (cnt == 0u) {
        if (sm->total != 0.0)
            return TD_ERR_CORRUPT;
    } else {
        if (!(sm->total > 0.0) || !isfinite(sm->min) || !isfinite(sm->max) || sm->min > sm->max)
            return TD_ERR_CORRUPT;
    }
    size_t rb = 0u;
    const uint32_t* pids = (const uint32_t*)td_store_routing_ptr_const(st, &rb);
    if (!pids || rb < (size_t)sm->num_parts * sizeof(uint32_t))
        return TD_ERR_CORRUPT;
    uint32_t pcnt = td_store_part_count(st);
    uint8_t* seen = pcnt ? (uint8_t*)calloc(pcnt, 1u) : NULL;
    if (pcnt && !seen)
        return TD_ERR_OOM;
    uint32_t np = sm->num_parts;
    for (uint32_t i = 0u; i < np; i++) {
        uint32_t pid = pids[i];
        if (pid >= pcnt || seen[pid]) {
            free(seen);
            return TD_ERR_CORRUPT;
        }
        seen[pid] = 1u;
        const td_part_entry_t* pe = td_store_part_entry_const(st, pid);
        if (!pe || (pe->flags & TD_PART_FREE) != 0u) {
            free(seen);
            return TD_ERR_CORRUPT;
        }
    }
    free(seen);
    return TD_OK;
}

int mds_td_compact(td_store_t* st)
{
    if (!st)
        return TD_ERR_INVALID;
    if (td_store_is_readonly(st))
        return TD_ERR_RDONLY;
    return mds_td_compress_store(st);
}

static int mds_td_put_one(td_store_t* st, double x, double w)
{
    mds_td_smeta_t* sm = (mds_td_smeta_t*)td_store_smeta(st);
    if (sm->n + sm->nbuf >= sm->cap) {
        int rc = mds_td_compress_store(st);
        if (rc != TD_OK)
            return rc;
        sm = (mds_td_smeta_t*)td_store_smeta(st);
        if (sm->n + sm->nbuf >= sm->cap)
            return TD_ERR_FULL;
    }
    uint32_t idx = sm->n + sm->nbuf;
    const uint32_t* pids = (const uint32_t*)td_store_routing_ptr_const(st, NULL);
    uint32_t pi = idx / sm->epp;
    uint32_t slot = idx - pi * sm->epp;
    uint32_t pid = pids[pi];
    void* pbase = NULL;
    int rc = td_part_acquire_rw(st, pid, &pbase);
    if (rc != TD_OK)
        return rc;
    if (!mds_td_part_valid(pid, pbase)) {
        td_part_release_rw(st, pid, 0);
        return TD_ERR_CORRUPT;
    }
    mds_td_cent_t* arr = mds_td_cents(pbase);
    arr[slot].m = x;
    arr[slot].w = w;
    uint32_t used = MDS_TD_DATA_OFF + (slot + 1u) * (uint32_t)sizeof(mds_td_cent_t);
    td_dpart_hdr_t* dh = (td_dpart_hdr_t*)pbase;
    if (slot + 1u > dh->item_count)
        dh->item_count = slot + 1u;
    if (used > dh->used_bytes) {
        dh->used_bytes = used;
        td_part_set_used(st, pid, used);
    }
    td_part_release_rw(st, pid, 1);

    sm->nbuf++;
    sm->total += w;
    if (mds_td_below(x, sm->min))
        sm->min = x;
    if (mds_td_below(sm->max, x))
        sm->max = x;
    td_store_mark_part_meta_dirty(st, pid);
    return TD_OK;
}

int mds_td_add(td_store_t* st, double x, double w)
{
    if (!st)
        return TD_ERR_INVALID;
    if (td_store_is_readonly(st))
        return TD_ERR_RDONLY;
    if (!isfinite(x) || !(w > 0.0) || !isfinite(w))
        return TD_ERR_INVALID;
    mds_td_smeta_t* sm = (mds_td_smeta_t*)td_store_smeta(st);
    double xw = x * w;
    if (!(sm->total + w <= MDS_TDIGEST_MAX_TOTAL) || !isfinite(xw) || !isfinite(sm->sum + xw))
        return TD_ERR_FULL;
    int rc = mds_td_put_one(st, x, w);
    if (rc == TD_OK)
        ((mds_td_smeta_t*)td_store_smeta(st))->sum += xw;
    return rc;
}

int mds_td_add_many(td_store_t* st, const double* vals, const double* weights, size_t n)
{
    if (!st || (n > 0u && !vals))
        return TD_ERR_INVALID;
    if (td_store_is_readonly(st))
        return TD_ERR_RDONLY;
    mds_td_smeta_t* sm = (mds_td_smeta_t*)td_store_smeta(st);
    double nt = sm->total;
    double ns = sm->sum;
    for (size_t i = 0; i < n; i++) {
        double wi = weights ? weights[i] : 1.0;
        double xw = vals[i] * wi;
        if (!isfinite(vals[i]) || !(wi > 0.0) || !isfinite(wi))
            return TD_ERR_INVALID;
        nt += wi;
        ns += xw;
        if (!(nt <= MDS_TDIGEST_MAX_TOTAL) || !isfinite(xw) || !isfinite(ns))
            return TD_ERR_FULL;
    }
    for (size_t i = 0; i < n; i++) {
        double wi = weights ? weights[i] : 1.0;
        int rc = mds_td_put_one(st, vals[i], wi);
        if (rc != TD_OK)
            return rc;
        ((mds_td_smeta_t*)td_store_smeta(st))->sum += vals[i] * wi;
    }
    return TD_OK;
}

// Build a non-mutating compressed view (safe on readOnly instances!)
static int mds_td_build_view(td_store_t* st, mds_td_cent_t** out_c, uint32_t* out_n, double* out_total)
{
    const mds_td_smeta_t* sm = (const mds_td_smeta_t*)td_store_smeta_const(st);
    *out_c = NULL;
    *out_n = 0u;
    *out_total = sm->total;
    uint32_t raw_n = 0u;
    mds_td_cent_t* buf = NULL;
    int rc = mds_td_read_all(st, &buf, &raw_n);
    if (rc != TD_OK)
        return rc;
    if (raw_n == 0u)
        return TD_OK;
    if (sm->nbuf > 0u) {
        qsort(buf, raw_n, sizeof(mds_td_cent_t), mds_td_cent_cmp);
        double exact_total = mds_td_sum_weights(buf, raw_n);
        uint32_t cn = mds_td_pass(buf, raw_n, sm->delta, exact_total);
        *out_n = cn <= raw_n ? cn : raw_n;
        *out_total = exact_total;
    } else {
        *out_n = raw_n;
    }
    *out_c = buf;
    return TD_OK;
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

int mds_td_quantile(td_store_t* st, double q, double* out)
{
    if (!st || !out || isnan(q))
        return TD_ERR_INVALID;
    return mds_td_quantiles(st, &q, out, 1u);
}

int mds_td_quantiles(td_store_t* st, const double* qs, double* out, size_t n)
{
    if (!st || (n > 0u && (!qs || !out)))
        return TD_ERR_INVALID;
    if (n == 0u)
        return TD_OK;
    for (size_t i = 0; i < n; i++) {
        if (isnan(qs[i]))
            return TD_ERR_INVALID;
    }
    const mds_td_smeta_t* sm = (const mds_td_smeta_t*)td_store_smeta_const(st);
    mds_td_cent_t* c = NULL;
    uint32_t cn = 0u;
    double W = 0.0;
    int rc = mds_td_build_view(st, &c, &cn, &W);
    if (rc != TD_OK)
        return rc;
    for (size_t i = 0; i < n; i++) {
        double r = mds_td_q_eval(c, cn, W, sm->min, sm->max, qs[i]);
        out[i] = (cn == 0u) ? (double)NAN : (r < sm->min ? sm->min : r > sm->max ? sm->max : r);
    }
    free(c);
    return TD_OK;
}

int mds_td_cdf(td_store_t* st, double x, double* out)
{
    if (!st || !out || isnan(x))
        return TD_ERR_INVALID;
    return mds_td_cdfs(st, &x, out, 1u);
}

int mds_td_cdfs(td_store_t* st, const double* xs, double* out, size_t n)
{
    if (!st || (n > 0u && (!xs || !out)))
        return TD_ERR_INVALID;
    if (n == 0u)
        return TD_OK;
    for (size_t i = 0; i < n; i++) {
        if (isnan(xs[i]))
            return TD_ERR_INVALID;
    }
    const mds_td_smeta_t* sm = (const mds_td_smeta_t*)td_store_smeta_const(st);
    mds_td_cent_t* c = NULL;
    uint32_t cn = 0u;
    double W = 0.0;
    int rc = mds_td_build_view(st, &c, &cn, &W);
    if (rc != TD_OK)
        return rc;
    for (size_t i = 0; i < n; i++) {
        double r = mds_td_cdf_eval(c, cn, W, sm->min, sm->max, xs[i]);
        out[i] = (cn == 0u) ? (double)NAN : (r < 0.0 ? 0.0 : r > 1.0 ? 1.0 : r);
    }
    free(c);
    return TD_OK;
}

int mds_td_merge(td_store_t* dst, td_store_t* src)
{
    if (!dst || !src)
        return TD_ERR_INVALID;
    if (td_store_is_readonly(dst))
        return TD_ERR_RDONLY;
    const mds_td_smeta_t* da = (const mds_td_smeta_t*)td_store_smeta_const(dst);
    const mds_td_smeta_t* sb = (const mds_td_smeta_t*)td_store_smeta_const(src);
    if (sb->n + sb->nbuf == 0u)
        return TD_OK;
    if (!(da->total + sb->total <= MDS_TDIGEST_MAX_TOTAL) || !isfinite(da->sum + sb->sum))
        return TD_ERR_FULL;

    double bmin = sb->min;
    double bmax = sb->max;
    double bsum = sb->sum;
    double orig_sum = da->sum;
    mds_td_cent_t* c = NULL;
    uint32_t cn = 0u;
    double W = 0.0;
    int rc = mds_td_build_view(src, &c, &cn, &W);
    if (rc != TD_OK)
        return rc;
    for (uint32_t i = 0; i < cn; i++) {
        rc = mds_td_put_one(dst, c[i].m, c[i].w);
        if (rc != TD_OK) {
            free(c);
            return rc;
        }
        ((mds_td_smeta_t*)td_store_smeta(dst))->sum += c[i].m * c[i].w;
    }
    free(c);
    mds_td_smeta_t* d = (mds_td_smeta_t*)td_store_smeta(dst);
    // Restore exact sum (eliminating centroid-weighted rounding drift) once all centroids succeeded
    d->sum = orig_sum + bsum;
    if (mds_td_below(bmin, d->min))
        d->min = bmin;
    if (mds_td_below(d->max, bmax))
        d->max = bmax;
    td_store_mark_meta_dirty(dst);
    return TD_OK;
}

int mds_td_clear(td_store_t* st)
{
    if (!st)
        return TD_ERR_INVALID;
    if (td_store_is_readonly(st))
        return TD_ERR_RDONLY;
    mds_td_smeta_t* sm = (mds_td_smeta_t*)td_store_smeta(st);
    const uint32_t* pids = (const uint32_t*)td_store_routing_ptr_const(st, NULL);
    uint32_t np = sm->num_parts;
    for (uint32_t p = 0u; p < np; p++) {
        void* pbase = NULL;
        if (td_part_acquire_rw(st, pids[p], &pbase) == TD_OK) {
            if (mds_td_part_valid(pids[p], pbase)) {
                td_dpart_hdr_t* dh = (td_dpart_hdr_t*)pbase;
                dh->item_count = 0u;
                dh->used_bytes = MDS_TD_DATA_OFF;
                td_part_set_used(st, pids[p], MDS_TD_DATA_OFF);
            }
            td_part_release_rw(st, pids[p], 1);
        }
    }
    sm->n = 0u;
    sm->nbuf = 0u;
    sm->total = 0.0;
    sm->sum = 0.0;
    sm->min = (double)INFINITY;
    sm->max = -(double)INFINITY;
    td_store_mark_meta_dirty(st);
    return TD_OK;
}

int mds_td_centroid_count(td_store_t* st, uint32_t* out_n)
{
    if (!st || !out_n)
        return TD_ERR_INVALID;
    mds_td_cent_t* c = NULL;
    uint32_t cn = 0u;
    double W = 0.0;
    int rc = mds_td_build_view(st, &c, &cn, &W);
    if (rc != TD_OK)
        return rc;
    free(c);
    *out_n = cn;
    return TD_OK;
}
