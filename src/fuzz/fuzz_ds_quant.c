#include "../core/ds/ds-internal.h"
#include "../core/ds/ds-alloc.h"
#include "../core/ds/ds-typed.h"
#include "../core/ds/ds-tdigest.h"
#include "../core/ds/ds-topk.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

#define FZ_KEYS 64u
#define FZ_BUDGET (1u << 20)

typedef struct {
    const uint8_t* p;
    size_t n, i;
} fz_in;

typedef struct {
    uint8_t* p;
    size_t n, cap;
} fz_out;

typedef struct {
    const uint8_t* p;
    size_t n, r;
    uint64_t budget;
} fz_src;

static long fz_calls, fz_fail_at;
static size_t fz_maxalloc;
static uint8_t fz_b1[1u << 15], fz_b2[1u << 15];
static char fz_key[FZ_KEYS][3];
static uint32_t fz_klen[FZ_KEYS];
static double fz_ex[FZ_KEYS], fz_ex2[FZ_KEYS];
static double fz_v[32], fz_w[32];
static uint8_t fz_kbuf[32 * 3];
static uint32_t fz_koff[33];
static double fz_q[16], fz_o[16];

static void* fz_malloc(size_t n)
{
    if (fz_fail_at && ++fz_calls == fz_fail_at)
        return NULL;
    if (n > fz_maxalloc)
        fz_maxalloc = n;
    return malloc(n);
}

static void* fz_realloc(void* p, size_t n)
{
    if (fz_fail_at && ++fz_calls == fz_fail_at)
        return NULL;
    return realloc(p, n);
}

static void fz_die(const char* cls, const char* why)
{
    fprintf(stderr, "fuzz_ds_quant oracle [%s]: %s\n", cls, why);
    abort();
}

static unsigned fz_u8(fz_in* in)
{
    return in->i < in->n ? in->p[in->i++] : 0u;
}

static void fz_arm(fz_in* in)
{
    fz_calls = 0;
    fz_fail_at = 1 + (long)(fz_u8(in) % 4);
}

static int fz_put(void* ud, const uint8_t* p, size_t n)
{
    fz_out* o = (fz_out*)ud;
    if (o->n + n > o->cap)
        return -1;
    memcpy(o->p + o->n, p, n);
    o->n += n;
    return 0;
}

static int fz_get(void* ud, uint8_t* p, size_t n)
{
    fz_src* s = (fz_src*)ud;
    if (n > s->n - s->r)
        return -1;
    memcpy(p, s->p + s->r, n);
    s->r += n;
    return 0;
}

static size_t fz_left(void* ud)
{
    fz_src* s = (fz_src*)ud;
    return s->n - s->r;
}

static int fz_charge(void* ud, uint64_t n)
{
    fz_src* s = (fz_src*)ud;
    if (n > s->budget)
        return -1;
    s->budget -= n;
    return 0;
}

static double fz_val(fz_in* in)
{
    static const double sp[] = { 0.0, -0.0, 1e300, -1e300, 1.5, -2.25, 1e-300, 7 };
    unsigned b = fz_u8(in);
    if (b >= 0xF8)
        return sp[b & 7];
    return (double)(int)(b + (fz_u8(in) << 8)) / 64.0 - 512.0;
}

static double fz_wt(fz_in* in)
{
    static const double sp[] = { 1, 1, 2, 3, 0.5, 0.001, 1e308, 0, -1, NAN, INFINITY, 1, 4, 0x1p1022, 0.1, 0.25 };
    return sp[fz_u8(in) & 15];
}

static int fz_below(double a, double b)
{
    return a < b || (a == b && signbit(a) && !signbit(b));
}

typedef struct {
    double total, sum, min, max;
} fz_tdm;

static void fz_tdm_reset(fz_tdm* m)
{
    m->total = m->sum = 0;
    m->min = HUGE_VAL;
    m->max = -HUGE_VAL;
}

static int fz_tdm_add(fz_tdm* m, double x, double w, double* ct)
{
    double xw = x * w;
    if (!isfinite(x) || !(w > 0) || !isfinite(w))
        return DYN_TDIGEST_EINVAL;
    if (!(*ct + w <= DYN_TDIGEST_MAX_TOTAL) || !isfinite(xw) || !isfinite(m->sum + xw))
        return DYN_TDIGEST_EOVERFLOW;
    *ct += w;
    m->total += w;
    m->sum += xw;
    if (fz_below(x, m->min))
        m->min = x;
    if (fz_below(m->max, x))
        m->max = x;
    return 0;
}

static void fz_td_check(dyn_tdigest_t* t, const fz_tdm* m)
{
    double prev = -HUGE_VAL, pc = 0;
    uint32_t i, n;
    double total;
    const dyn_tdigest_cent* c;
    double fold = 0;
    for (i = 0; i < t->n + t->nbuf; i++)
        fold += t->c[i].w;
    if (memcmp(&t->total, &fold, 8))
        fz_die("td", "total is not the fold of the stored weights");
    for (i = 0; i < t->n + t->nbuf; i++)
        if (fz_below(t->c[i].m, t->min) || fz_below(t->max, t->c[i].m))
            fz_die("td", "a stored centroid lies outside [min, max]");
    if (!(fabs(t->total - m->total) <= 1e-9 * m->total) || memcmp(&t->sum, &m->sum, 8))
        fz_die("td", "total or sum differs from the model");
    if (m->total > 0 && (memcmp(&t->min, &m->min, 8) || memcmp(&t->max, &m->max, 8)))
        fz_die("td", "min or max differs from the model");
    if (t->n + t->nbuf > t->cap)
        fz_die("td", "buffer past its cap");
    c = dyn_tdigest_view(t, &n, &total);
    for (i = 1; i < n; i++)
        if (c[i].m < c[i - 1].m)
            fz_die("td", "view not sorted");
    if (m->total == 0) {
        if (!isnan(dyn_tdigest_quantile(t, 0.5)))
            fz_die("td", "empty quantile is not NaN");
        return;
    }
    for (i = 0; i <= 8; i++) {
        double q = dyn_tdigest_quantile(t, i / 8.0), cd = dyn_tdigest_cdf(t, prev > -HUGE_VAL ? prev : t->min);
        if (!(q >= t->min && q <= t->max))
            fz_die("td", "quantile outside [min, max]");
        if (q < prev)
            fz_die("td", "quantile not monotone");
        if (!(cd >= 0 && cd <= 1) || cd < pc)
            fz_die("td", "cdf outside 0..1 or not monotone");
        prev = q;
        pc = cd;
    }
    if (n >= 2 && (dyn_tdigest_quantile(t, 0) != t->min || dyn_tdigest_quantile(t, 1) != t->max))
        fz_die("td", "q0/q1 are not min/max");
}

static size_t fz_td_enc(const dyn_tdigest_t* t, uint8_t* to)
{
    fz_out o = { to, 0, sizeof(fz_b1) };
    dyn_ds_sink s = { &o, fz_put };
    if (dyn_tdigest_encode(t, &s) < 0)
        fz_die("td", "encode failed");
    return o.n;
}

static int fz_td_dec(dyn_tdigest_t* t, const uint8_t* p, size_t n)
{
    fz_src fs = { p, n, 0, FZ_BUDGET };
    dyn_ds_source src = { &fs, fz_get, fz_left, fz_charge };
    int rc;
    fz_maxalloc = 0;
    rc = dyn_tdigest_decode(t, &src);
    if (fz_maxalloc > FZ_BUDGET + 4096u)
        fz_die("td", "decode allocated past its budget");
    if (rc < 0 && t->c)
        fz_die("td", "a failed decode left an object");
    return rc;
}

static void fz_td_roundtrip(dyn_tdigest_t* t)
{
    dyn_tdigest_t u;
    size_t n = fz_td_enc(t, fz_b1), n2;
    if (fz_td_dec(&u, fz_b1, n) != 0)
        fz_die("td", "own record rejected");
    if (!dyn_tdigest_equals(t, &u))
        fz_die("td", "decode != source");
    n2 = fz_td_enc(&u, fz_b2);
    if (n2 != n || memcmp(fz_b1, fz_b2, n))
        fz_die("td", "re-encode differs");
    if (dyn_tdigest_quantile(t, 0.3) != dyn_tdigest_quantile(&u, 0.3) && !isnan(dyn_tdigest_quantile(t, 0.3)))
        fz_die("td", "decoded digest estimates differently");
    dyn_tdigest_free(&u);
}

static void fz_tdigest(fz_in* in)
{
    dyn_tdigest_t t, twin, o;
    fz_tdm m, om;
    double delta = 10 + fz_u8(in) % 11;
    uint32_t i, ops = 0;
    if (dyn_tdigest_init(&t, delta) || dyn_tdigest_init(&twin, delta))
        fz_die("td", "init");
    fz_tdm_reset(&m);
    while (in->i < in->n && ops++ < 96) {
        unsigned op = fz_u8(in) % 11;
        if (op == 0) {
            double x = fz_val(in), w = fz_wt(in);
            double ct = t.total;
            int e = fz_tdm_add(&m, x, w, &ct), rc = dyn_tdigest_add(&t, x, w);
            if (rc != e)
                fz_die("td", "add result differs from the model");
            if (!rc && dyn_tdigest_add(&twin, x, w))
                fz_die("td", "twin add");
        } else if (op == 1) {
            uint32_t n = fz_u8(in) % 17, bad, want_bad = 0;
            int withw = fz_u8(in) & 1, e = 0;
            fz_tdm mm = m;
            double ct = t.total;
            for (i = 0; i < n; i++) {
                fz_v[i] = fz_val(in);
                fz_w[i] = withw ? fz_wt(in) : 1;
                if (!e && (e = fz_tdm_add(&mm, fz_v[i], fz_w[i], &ct)) != 0)
                    want_bad = i;
            }
            i = (uint32_t)dyn_tdigest_add_many(&t, fz_v, withw ? fz_w : NULL, n, &bad);
            if ((int)i != e || (e && bad != want_bad))
                fz_die("td", "add_many result differs from the model");
            if (!e) {
                m = mm;
                dyn_tdigest_add_many(&twin, fz_v, withw ? fz_w : NULL, n, &bad);
            }
        } else if (op == 2) {
            uint32_t n = 1 + fz_u8(in) % 15;
            for (i = 0; i < n; i++)
                fz_q[i] = fz_u8(in) / 255.0;
            dyn_tdigest_query_many(&t, fz_q, fz_o, n, fz_u8(in) & 1);
        } else if (op == 3) {
            fz_td_check(&t, &m);
        } else if (op == 4) {
            if (!dyn_tdigest_equals(&t, &twin))
                fz_die("td", "reads changed the state (twin differs)");
            if (memcmp(&(double){ dyn_tdigest_quantile(&t, 0.9) }, &(double){ dyn_tdigest_quantile(&twin, 0.9) }, 8))
                fz_die("td", "queried digest estimates unlike its twin");
        } else if (op == 5) {
            fz_td_roundtrip(&t);
        } else if (op == 6) {
            dyn_tdigest_t c;
            if (dyn_tdigest_clone(&c, &t) || !dyn_tdigest_equals(&c, &t))
                fz_die("td", "clone");
            dyn_tdigest_free(&c);
        } else if (op == 7 || op == 8) {
            uint32_t k = fz_u8(in) % 12;
            int self = fz_u8(in) % 5 == 0, rc, arm = op == 8;
            dyn_tdigest_t keep, keep_o;
            fz_tdm want = m;
            dyn_tdigest_init(&o, 10 + fz_u8(in) % 20);
            fz_tdm_reset(&om);
            for (i = 0; i < k; i++) {
                double x = fz_val(in), w = fz_wt(in);
                double oc = o.total;
                if (fz_tdm_add(&om, x, w, &oc) == 0)
                    dyn_tdigest_add(&o, x, w);
            }
            if (dyn_tdigest_clone(&keep, &t) || dyn_tdigest_clone(&keep_o, &o))
                fz_die("td", "clone");
            if (self)
                om = m;
            if (om.total > 0) {
                if (!(t.total + (self ? t.total : o.total) <= DYN_TDIGEST_MAX_TOTAL) || !isfinite(want.sum + om.sum)) {
                    want.total = -1;
                } else {
                    want.total += om.total;
                    want.sum += om.sum;
                    if (fz_below(om.min, want.min))
                        want.min = om.min;
                    if (fz_below(want.max, om.max))
                        want.max = om.max;
                }
            }
            if (arm)
                fz_arm(in);
            rc = dyn_tdigest_merge(&t, self ? &t : &o);
            fz_fail_at = 0;
            if (rc == DYN_TDIGEST_ENOMEM && !arm)
                fz_die("td", "merge out of memory without a fault");
            if (rc && !dyn_tdigest_equals(&t, &keep))
                fz_die("td", "a failed merge changed the digest");
            if (!self && !dyn_tdigest_equals(&o, &keep_o))
                fz_die("td", "merge changed its source");
            dyn_tdigest_free(&keep_o);
            if ((rc == DYN_TDIGEST_EOVERFLOW) != (want.total < 0))
                fz_die("td", "merge overflow differs from the model");
            if (!rc && om.total > 0) {
                m = want;
                dyn_tdigest_free(&twin);
                if (dyn_tdigest_clone(&twin, &t))
                    fz_die("td", "clone");
            }
            dyn_tdigest_free(&keep);
            dyn_tdigest_free(&o);
        } else if (op == 9) {
            size_t n = fz_u8(in) * 2u, j;
            dyn_tdigest_t h;
            int arm = fz_u8(in) & 1;
            for (j = 0; j < n; j++)
                fz_b2[j] = (uint8_t)fz_u8(in);
            if (n >= 8 && fz_u8(in) & 1) {
                memcpy(fz_b2, &(double){ -(10.0 + fz_u8(in) % 20) }, 8);
                memset(fz_b2 + 32, 0, 8);
                fz_b2[32] = (uint8_t)((n - 40) / 16);
            }
            if (arm)
                fz_arm(in);
            if (fz_td_dec(&h, fz_b2, n) == 0) {
                fz_fail_at = 0;
                if (h.n + h.nbuf > h.cap || !isfinite(h.total))
                    fz_die("td", "decoded digest breaks its invariants");
                fz_td_roundtrip(&h);
                if (dyn_tdigest_add(&h, 1, 1) == DYN_TDIGEST_OK && h.n + h.nbuf > h.cap)
                    fz_die("td", "decoded digest overflows its buffer");
                dyn_tdigest_free(&h);
            }
            fz_fail_at = 0;
        } else {
            dyn_tdigest_clear(&t);
            dyn_tdigest_clear(&twin);
            fz_tdm_reset(&m);
        }
    }
    fz_td_check(&t, &m);
    fz_td_roundtrip(&t);
    dyn_tdigest_free(&t);
    dyn_tdigest_free(&twin);
}

static void fz_tk_check(const dyn_topk_t* t, const double* ex)
{
    uint32_t i, ord[8];
    double total = 0, floor_ = dyn_topk_floor(t);
    for (i = 0; i < FZ_KEYS; i++)
        total += ex[i];
    if (t->total != total)
        fz_die("tk", "total differs from the model");
    if (t->n > t->k || t->idx.n != t->n)
        fz_die("tk", "counter count");
    for (i = 0; i < FZ_KEYS; i++) {
        const dyn_topk_slot* s = dyn_topk_find(t, fz_key[i], fz_klen[i]);
        if (s && !(s->count - s->err <= ex[i] && ex[i] <= s->count))
            fz_die("tk", "count bounds broken");
        if (!s && ex[i] > floor_)
            fz_die("tk", "untracked key above the floor");
        if (!s && ex[i] * t->k > total)
            fz_die("tk", "heavy hitter above total/k not listed");
    }
    for (i = 0; i < t->n; i++)
        if (t->s[i].hpos >= t->n || t->heap[t->s[i].hpos] != i || (t->s[i].hpos && t->s[t->heap[(t->s[i].hpos - 1) / 2]].count > t->s[i].count))
            fz_die("tk", "heap broken");
    if (dyn_topk_sorted(t, ord) == 0)
        for (i = 0; i + 1 < t->n; i++)
            if (t->s[ord[i]].count < t->s[ord[i + 1]].count)
                fz_die("tk", "sorted order");
}

static size_t fz_tk_enc(const dyn_topk_t* t, uint8_t* to)
{
    fz_out o = { to, 0, sizeof(fz_b1) };
    dyn_ds_sink s = { &o, fz_put };
    if (dyn_topk_encode(t, &s) < 0)
        fz_die("tk", "encode failed");
    return o.n;
}

static int fz_tk_dec(dyn_topk_t* t, const uint8_t* p, size_t n, uint64_t seed)
{
    fz_src fs = { p, n, 0, FZ_BUDGET };
    dyn_ds_source src = { &fs, fz_get, fz_left, fz_charge };
    int rc;
    fz_maxalloc = 0;
    rc = dyn_topk_decode(t, &src, seed);
    if (fz_maxalloc > FZ_BUDGET + 4096u)
        fz_die("tk", "decode allocated past its budget");
    if (rc < 0 && t->s)
        fz_die("tk", "a failed decode left an object");
    return rc;
}

static void fz_tk_roundtrip(const dyn_topk_t* t, uint64_t seed)
{
    dyn_topk_t u;
    size_t n = fz_tk_enc(t, fz_b1), n2;
    if (fz_tk_dec(&u, fz_b1, n, seed) != 0)
        fz_die("tk", "own record rejected");
    if (!dyn_topk_equals(t, &u))
        fz_die("tk", "decode != source");
    n2 = fz_tk_enc(&u, fz_b2);
    if (n2 != n || memcmp(fz_b1, fz_b2, n))
        fz_die("tk", "re-encode differs");
    {
        dyn_topk_t v;
        char *e1, *e2;
        size_t l1, l2;
        int r1, r2;
        if (dyn_topk_clone(&v, t, seed + 77))
            fz_die("tk", "clone");
        r1 = dyn_topk_add(&v, "\x01evict", 6, 1, &e1, &l1);
        r2 = dyn_topk_add(&u, "\x01evict", 6, 1, &e2, &l2);
        if (r1 != r2 || (e1 == NULL) != (e2 == NULL) || (e1 && (l1 != l2 || memcmp(e1, e2, l1))) || !dyn_topk_equals(&v, &u))
            fz_die("tk", "a clone or a decoded copy evicts differently from the source");
        dyn_ds_free(e1);
        dyn_ds_free(e2);
        dyn_topk_free(&v);
    }
    dyn_topk_free(&u);
}

static void fz_tk_batch(fz_in* in, uint32_t* n)
{
    uint32_t j, at = 0;
    *n = fz_u8(in) % 17;
    for (j = 0; j < *n; j++) {
        unsigned id = fz_u8(in) % FZ_KEYS;
        fz_koff[j] = at;
        memcpy(fz_kbuf + at, fz_key[id], fz_klen[id]);
        at += fz_klen[id];
        fz_v[j] = id;
    }
    fz_koff[*n] = at;
}

static void fz_topk(fz_in* in)
{
    dyn_topk_t t, o;
    uint32_t k = 1 + fz_u8(in) % 8, i, ops = 0;
    uint64_t seed = fz_u8(in) * 0x9E3779B97F4A7C15ULL;
    if (dyn_topk_init(&t, k, seed))
        fz_die("tk", "init");
    memset(fz_ex, 0, sizeof fz_ex);
    while (in->i < in->n && ops++ < 96) {
        unsigned op = fz_u8(in) % 9;
        if (op == 0 || op == 1) {
            unsigned id = fz_u8(in) % FZ_KEYS, cb = fz_u8(in);
            double c = cb == 0xFF ? 1e308 : cb == 0xFE ? 0 : cb == 0xFD ? NAN : (double)(1 + cb % 4);
            char* ev;
            size_t evn;
            int arm = op == 1, rc, want = !(c > 0) || !isfinite(c) ? DYN_TOPK_EINVAL : !isfinite(t.total + c) ? DYN_TOPK_EOVERFLOW : 0;
            dyn_topk_t keep;
            if (arm && dyn_topk_clone(&keep, &t, seed + 1))
                fz_die("tk", "clone");
            const dyn_topk_slot* vs = dyn_topk_victim(&t, fz_key[id], fz_klen[id], dyn_topk_key_hash(&t, fz_key[id], fz_klen[id]));
            char vk[64];
            uint32_t vl = vs ? vs->klen : 0;
            int vcmp = !vs || vl <= sizeof vk;
            if (vs && vcmp)
                memcpy(vk, vs->key, vl);
            if (arm)
                fz_arm(in);
            rc = dyn_topk_add(&t, fz_key[id], fz_klen[id], c, &ev, &evn);
            fz_fail_at = 0;
            if (!rc && vcmp && ((ev != NULL) != (vs != NULL) || (ev && (evn != vl || memcmp(ev, vk, vl)))))
                fz_die("tk", "victim() differs from the key add() evicted");
            if (rc == DYN_TOPK_ENOMEM && arm) {
                if (!dyn_topk_equals(&t, &keep))
                    fz_die("tk", "a failed add changed the summary");
            } else if (rc != want) {
                fz_die("tk", "add result differs from the model");
            }
            if (!rc)
                fz_ex[id] += c;
            if (ev) {
                if (dyn_topk_find(&t, ev, evn))
                    fz_die("tk", "evicted key still tracked");
                dyn_ds_free(ev);
            }
            if (arm)
                dyn_topk_free(&keep);
        } else if (op == 2) {
            uint32_t n, done;
            int bad = fz_u8(in) % 4 == 0, rc;
            double tot = t.total;
            fz_tk_batch(in, &n);
            for (i = 0; i < n; i++) {
                fz_w[i] = 1 + fz_u8(in) % 3;
                tot += fz_w[i];
            }
            if (bad && n)
                fz_w[n - 1] = -1;
            rc = dyn_topk_add_many(&t, fz_kbuf, fz_koff, fz_w, n, &done);
            if (rc != (bad && n ? DYN_TOPK_EINVAL : 0) || (rc && done != n - 1))
                fz_die("tk", "add_many result differs from the model");
            if (!rc)
                for (i = 0; i < n; i++)
                    fz_ex[(uint32_t)fz_v[i]] += fz_w[i];
            (void)tot;
        } else if (op == 3) {
            uint32_t n;
            uint8_t has[17];
            fz_tk_batch(in, &n);
            dyn_topk_query_many(&t, fz_kbuf, fz_koff, n, fz_o, has);
            for (i = 0; i < n; i++) {
                const dyn_topk_slot* s = dyn_topk_find(&t, (const char*)fz_kbuf + fz_koff[i], fz_koff[i + 1] - fz_koff[i]);
                if (has[i] != (s != NULL) || fz_o[i] != (s ? s->count : 0))
                    fz_die("tk", "query_many differs from find");
            }
        } else if (op == 4) {
            fz_tk_check(&t, fz_ex);
        } else if (op == 5) {
            fz_tk_roundtrip(&t, seed ^ 5);
        } else if (op == 6) {
            uint32_t n = fz_u8(in) % 24;
            int arm = fz_u8(in) & 1, rc;
            dyn_topk_t keep;
            memset(fz_ex2, 0, sizeof fz_ex2);
            dyn_topk_init(&o, fz_u8(in) % 7 == 0 ? k % 8 + 1 : k, seed ^ 77);
            for (i = 0; i < n; i++) {
                unsigned id = fz_u8(in) % FZ_KEYS;
                double c = 1 + fz_u8(in) % 5;
                char* ev;
                size_t evn;
                if (dyn_topk_add(&o, fz_key[id], fz_klen[id], c, &ev, &evn))
                    fz_die("tk", "add");
                fz_ex2[id] += c;
                dyn_ds_free(ev);
            }
            if (dyn_topk_clone(&keep, &t, seed))
                fz_die("tk", "clone");
            if (arm)
                fz_arm(in);
            rc = dyn_topk_merge(&t, &o);
            fz_fail_at = 0;
            if (rc && !dyn_topk_equals(&t, &keep))
                fz_die("tk", "a failed merge changed the summary");
            if ((o.k != t.k) != (rc == DYN_TOPK_EK) || (rc == DYN_TOPK_ENOMEM && !arm) || (rc && rc != DYN_TOPK_EK && rc != DYN_TOPK_ENOMEM))
                fz_die("tk", "merge result unexpected");
            if (!rc)
                for (i = 0; i < FZ_KEYS; i++)
                    fz_ex[i] += fz_ex2[i];
            dyn_topk_free(&keep);
            dyn_topk_free(&o);
        } else if (op == 7) {
            size_t n = fz_u8(in) * 2u, j;
            dyn_topk_t h;
            int arm = fz_u8(in) & 1;
            for (j = 0; j < n; j++)
                fz_b2[j] = (uint8_t)fz_u8(in);
            if (n >= 16 && fz_u8(in) & 1) {
                memcpy(fz_b2, &(uint32_t){ 1 + fz_b2[0] % 8 }, 4);
                memcpy(fz_b2 + 4, &(uint32_t){ fz_b2[4] % 9 }, 4);
            }
            if (arm)
                fz_arm(in);
            if (fz_tk_dec(&h, fz_b2, n, seed) == 0) {
                fz_fail_at = 0;
                if (h.n > h.k)
                    fz_die("tk", "decoded summary breaks its invariants");
                fz_tk_roundtrip(&h, seed + 9);
                dyn_topk_free(&h);
            }
            fz_fail_at = 0;
        } else {
            dyn_topk_t c;
            if (dyn_topk_clone(&c, &t, seed + 3) || !dyn_topk_equals(&c, &t))
                fz_die("tk", "clone");
            dyn_topk_free(&c);
        }
    }
    fz_tk_check(&t, fz_ex);
    fz_tk_roundtrip(&t, seed);
    dyn_topk_free(&t);
}

static void fz_topk_merge(fz_in* in)
{
    dyn_topk_t a, b;
    uint32_t k = 1 + fz_u8(in) % 8, i, na = fz_u8(in) % 48, nb = fz_u8(in) % 48;
    memset(fz_ex, 0, sizeof fz_ex);
    if (dyn_topk_init(&a, k, 1) || dyn_topk_init(&b, k, 2))
        fz_die("tk", "init");
    for (i = 0; i < na + nb; i++) {
        unsigned id = fz_u8(in) % FZ_KEYS;
        double c = 1 + fz_u8(in) % 4;
        char* ev;
        size_t evn;
        if (dyn_topk_add(i < na ? &a : &b, fz_key[id], fz_klen[id], c, &ev, &evn))
            fz_die("tk", "add");
        dyn_ds_free(ev);
        fz_ex[id] += c;
    }
    if (dyn_topk_merge(&a, &b))
        fz_die("tk", "merge");
    fz_tk_check(&a, fz_ex);
    fz_tk_roundtrip(&a, 4);
    dyn_topk_free(&a);
    dyn_topk_free(&b);
}

static void fz_keys_init(void)
{
    uint32_t i;
    for (i = 0; i < FZ_KEYS; i++) {
        fz_klen[i] = i % 3;
        fz_key[i][0] = (char)i;
        fz_key[i][1] = (char)(i * 7 + 1);
        fz_key[i][2] = 0;
        if (i < 3)
            fz_klen[i] = 0;
    }
    fz_klen[0] = 0;
    fz_klen[1] = 1;
    fz_key[1][0] = 0;
    fz_klen[2] = 2;
    fz_key[2][0] = 0;
    fz_key[2][1] = 0;
    for (i = 3; i < FZ_KEYS; i++)
        fz_klen[i] = 1 + (i % 2);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    fz_in in;
    if (size < 1)
        return 0;
    fz_keys_init();
    in.p = data + 1;
    in.n = size - 1 < 1024 ? size - 1 : 1024;
    in.i = 0;
    dyn_ds_set_allocator(fz_malloc, fz_realloc, free);
    switch (data[0] % 3) {
    case 0:
        fz_tdigest(&in);
        break;
    case 1:
        fz_topk(&in);
        break;
    default:
        fz_topk_merge(&in);
        break;
    }
    fz_fail_at = 0;
    dyn_ds_set_allocator(NULL, NULL, NULL);
    return 0;
}
