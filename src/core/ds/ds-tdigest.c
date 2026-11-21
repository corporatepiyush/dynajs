#include "ds-internal.h"
#include "ds-tdigest.h"

#define DS_PI 3.14159265358979323846

int dyn_tdigest_init(dyn_tdigest_t* t, double delta)
{
    memset(t, 0, sizeof(*t));
    t->min = HUGE_VAL;
    t->max = -HUGE_VAL;
    if (!(delta >= DYN_TDIGEST_MIN_DELTA && delta <= DYN_TDIGEST_MAX_DELTA))
        return DYN_TDIGEST_EINVAL;
    t->delta = delta;
    t->cap = (uint32_t)(delta * 6) + 64;
    t->c = (dyn_tdigest_cent*)DYN_DS_MALLOC(sizeof(dyn_tdigest_cent) * t->cap);
    return t->c ? DYN_TDIGEST_OK : DYN_TDIGEST_ENOMEM;
}

void dyn_tdigest_free(dyn_tdigest_t* t)
{
    DYN_DS_FREE(t->c);
    DYN_DS_FREE(t->view);
    DYN_DS_FREE(t->vbuf);
    t->c = NULL;
    t->view = NULL;
    t->vbuf = NULL;
}

static int dyn_tdigest_cent_cmp(const void* a, const void* b)
{
    const dyn_tdigest_cent* p = (const dyn_tdigest_cent*)a;
    const dyn_tdigest_cent* q = (const dyn_tdigest_cent*)b;
    if (p->m != q->m)
        return (p->m > q->m) - (p->m < q->m);
    if (signbit(p->m) != signbit(q->m))
        return signbit(p->m) ? -1 : 1;
    return (p->w > q->w) - (p->w < q->w);
}

static double dyn_tdigest_k(double q, double d)
{
    return d / (2 * DS_PI) * asin(2 * q - 1);
}

static double dyn_tdigest_kinv(double k, double d)
{
    if (k <= -d / 4)
        return 0;
    if (k >= d / 4)
        return 1;
    return (sin(k * 2 * DS_PI / d) + 1) / 2;
}

static double dyn_tdigest_cmean(double sw, double w, double lo, double hi)
{
    double r = sw / w;
    return r < lo ? lo : r > hi ? hi : r == r ? r : lo / 2 + hi / 2;
}

static uint32_t dyn_tdigest_pass(dyn_tdigest_cent* c, uint32_t n, double delta, double total)
{
    uint32_t i, out = 0, run = 1;
    double so_far = 0, wlimit, sw = c[0].m * c[0].w, w = c[0].w, m0 = c[0].m, m1 = m0;
    wlimit = dyn_tdigest_kinv(dyn_tdigest_k(0, delta) + 1, delta) * total;
    for (i = 1; i < n; i++) {
        double nw = c[i].w;
        if (so_far + w + nw <= wlimit) {
            sw += c[i].m * nw;
            w += nw;
            m1 = c[i].m;
            run++;
        } else {
            c[out].m = run == 1 ? m0 : dyn_tdigest_cmean(sw, w, m0, m1);
            c[out].w = w;
            out++;
            so_far += w;
            wlimit = dyn_tdigest_kinv(dyn_tdigest_k(so_far / total, delta) + 1, delta) * total;
            m0 = m1 = c[i].m;
            sw = m0 * nw;
            w = nw;
            run = 1;
        }
    }
    c[out].m = run == 1 ? m0 : dyn_tdigest_cmean(sw, w, m0, m1);
    c[out].w = w;
    return out + 1;
}

static uint32_t dyn_tdigest_pass2(dyn_tdigest_cent* out, const dyn_tdigest_cent* a, uint32_t na,
    const dyn_tdigest_cent* b, uint32_t nb, double delta, double total)
{
    uint32_t i = 0, j = 0, k, o = 0, run = 0, n = na + nb;
    double so_far = 0, wlimit, sw = 0, w = 0, m0 = 0, m1 = 0;
    wlimit = dyn_tdigest_kinv(dyn_tdigest_k(0, delta) + 1, delta) * total;
    for (k = 0; k < n; k++) {
        const dyn_tdigest_cent* x;
        double nw;
        if (j < nb && (i >= na || dyn_tdigest_cent_cmp(&b[j], &a[i]) < 0))
            x = &b[j++];
        else
            x = &a[i++];
        nw = x->w;
        if (run && so_far + w + nw <= wlimit) {
            sw += x->m * nw;
            w += nw;
            m1 = x->m;
            run++;
            continue;
        }
        if (run) {
            out[o].m = run == 1 ? m0 : dyn_tdigest_cmean(sw, w, m0, m1);
            out[o].w = w;
            o++;
            so_far += w;
            wlimit = dyn_tdigest_kinv(dyn_tdigest_k(so_far / total, delta) + 1, delta) * total;
        }
        m0 = m1 = x->m;
        sw = m0 * nw;
        w = nw;
        run = 1;
    }
    if (run) {
        out[o].m = run == 1 ? m0 : dyn_tdigest_cmean(sw, w, m0, m1);
        out[o].w = w;
        o++;
    }
    return o;
}

static int dyn_tdigest_sync(dyn_tdigest_t* t)
{
    uint32_t i = t->vbuf_n, j = t->nbuf - t->vbuf_n, k = t->nbuf;
    if (!t->view)
        t->view = (dyn_tdigest_cent*)DYN_DS_MALLOC(sizeof(dyn_tdigest_cent) * t->cap);
    if (!t->vbuf)
        t->vbuf = (dyn_tdigest_cent*)DYN_DS_MALLOC(sizeof(dyn_tdigest_cent) * t->cap);
    if (!t->view || !t->vbuf)
        return -1;
    memcpy(t->view, t->c + t->n + t->vbuf_n, sizeof(dyn_tdigest_cent) * j);
    qsort(t->view, j, sizeof(dyn_tdigest_cent), dyn_tdigest_cent_cmp);
    while (j > 0) {
        if (i > 0 && dyn_tdigest_cent_cmp(&t->vbuf[i - 1], &t->view[j - 1]) > 0)
            t->vbuf[--k] = t->vbuf[--i];
        else
            t->vbuf[--k] = t->view[--j];
    }
    t->vbuf_n = t->nbuf;
    return 0;
}

static void dyn_tdigest_refold(dyn_tdigest_t* t)
{
    double s = 0;
    uint32_t i;
    for (i = 0; i < t->n + t->nbuf; i++)
        s += t->c[i].w;
    t->total = s;
}

void dyn_tdigest_compress(dyn_tdigest_t* t)
{
    if (t->nbuf == 0)
        return;
    if (dyn_tdigest_sync(t) == 0) {
        dyn_tdigest_cent* old = t->c;
        uint32_t n = dyn_tdigest_pass2(t->view, t->c, t->n, t->vbuf, t->nbuf, t->delta, t->total);
        t->c = t->view;
        t->view = old;
        t->n = n;
    } else {
        qsort(t->c, t->n + t->nbuf, sizeof(dyn_tdigest_cent), dyn_tdigest_cent_cmp);
        t->n = dyn_tdigest_pass(t->c, t->n + t->nbuf, t->delta, t->total);
    }
    t->nbuf = 0;
    t->view_ok = 0;
    t->vbuf_n = 0;
    dyn_tdigest_refold(t);
}

static const dyn_tdigest_cent* dyn_tdigest_view_ex(dyn_tdigest_t* t, uint32_t* n, double* total, int may_flush)
{
    if (t->nbuf == 0) {
        *n = t->n;
        *total = t->total;
        return t->c;
    }
    if (!t->view_ok) {
        if (dyn_tdigest_sync(t) < 0) {
            if (!may_flush)
                return NULL;
            dyn_tdigest_compress(t);
            *n = t->n;
            *total = t->total;
            return t->c;
        }
        t->view_total = t->total;
        t->view_n = dyn_tdigest_pass2(t->view, t->c, t->n, t->vbuf, t->nbuf, t->delta, t->total);
        t->view_ok = 1;
    }
    *n = t->view_n;
    *total = t->view_total;
    return t->view;
}

const dyn_tdigest_cent* dyn_tdigest_view(dyn_tdigest_t* t, uint32_t* n, double* total)
{
    return dyn_tdigest_view_ex(t, n, total, 1);
}

static void dyn_tdigest_room(dyn_tdigest_t* t)
{
    if (t->n + t->nbuf < t->cap)
        return;
    dyn_tdigest_compress(t);
    if (t->n + t->nbuf < t->cap)
        return;
    t->n = dyn_tdigest_pass(t->c, t->n, t->delta, t->total);
    t->view_ok = 0;
    dyn_tdigest_refold(t);
}

static int dyn_tdigest_below(double a, double b)
{
    return a < b || (a == b && signbit(a) && !signbit(b));
}

static void dyn_tdigest_put(dyn_tdigest_t* t, double x, double w)
{
    t->c[t->n + t->nbuf].m = x;
    t->c[t->n + t->nbuf].w = w;
    t->nbuf++;
    t->view_ok = 0;
    t->total += w;
    if (dyn_tdigest_below(x, t->min))
        t->min = x;
    if (dyn_tdigest_below(t->max, x))
        t->max = x;
}

static int dyn_tdigest_ok(double x, double w)
{
    return isfinite(x) && w > 0 && isfinite(w);
}

int dyn_tdigest_add(dyn_tdigest_t* t, double x, double w)
{
    double xw = x * w;
    if (!dyn_tdigest_ok(x, w))
        return DYN_TDIGEST_EINVAL;
    if (!(t->total + w <= DYN_TDIGEST_MAX_TOTAL) || !isfinite(xw) || !isfinite(t->sum + xw))
        return DYN_TDIGEST_EOVERFLOW;
    dyn_tdigest_room(t);
    dyn_tdigest_put(t, x, w);
    t->sum += xw;
    return DYN_TDIGEST_OK;
}

int dyn_tdigest_add_many(dyn_tdigest_t* t, const double* v, const double* w, uint32_t n, uint32_t* bad)
{
    uint32_t i;
    double nt = t->total, ns = t->sum;
    *bad = 0;
    for (i = 0; i < n; i++) {
        double wi = w ? w[i] : 1, xw = v[i] * wi;
        *bad = i;
        if (!dyn_tdigest_ok(v[i], wi))
            return DYN_TDIGEST_EINVAL;
        nt += wi;
        ns += xw;
        if (!(nt <= DYN_TDIGEST_MAX_TOTAL) || !isfinite(xw) || !isfinite(ns))
            return DYN_TDIGEST_EOVERFLOW;
    }
    *bad = 0;
    for (i = 0; i < n; i++) {
        double wi = w ? w[i] : 1;
        dyn_tdigest_room(t);
        dyn_tdigest_put(t, v[i], wi);
        t->sum += v[i] * wi;
    }
    return DYN_TDIGEST_OK;
}

static double dyn_tdigest_wavg(double x1, double w1, double x2, double w2)
{
    double lo = x1 < x2 ? x1 : x2, hi = x1 < x2 ? x2 : x1;
    double r;
    if (!(w1 + w2 > 0))
        return x1 / 2 + x2 / 2;
    r = (x1 * w1 + x2 * w2) / (w1 + w2);
    if (!isfinite(r)) {
        double f = w2 / (w1 + w2);
        r = x1 * (1 - f) + x2 * f;
    }
    return r < lo ? lo : r > hi ? hi : r == r ? r : lo / 2 + hi / 2;
}

static double dyn_tdigest_span(double lo, double hi, double r)
{
    return r < lo ? lo : r > hi ? hi : r == r ? r : lo / 2 + hi / 2;
}

static double dyn_tdigest_tail(double edge, double m, double f)
{
    double r = edge + f * (m - edge);
    if (!isfinite(r)) {
        f = f > 0 ? (f < 1 ? f : 1) : 0;
        r = edge * (1 - f) + m * f;
    }
    return edge < m ? dyn_tdigest_span(edge, m, r) : dyn_tdigest_span(m, edge, r);
}

static double dyn_tdigest_qraw(dyn_tdigest_t* t, double q)
{
    double W, index, so_far, u = 1;
    uint32_t i, n;
    const dyn_tdigest_cent* c = dyn_tdigest_view(t, &n, &W);
    if (n == 0)
        return (double)NAN;
    if (n == 1)
        return c[0].m;
    if (q <= 0)
        return t->min;
    if (q >= 1)
        return t->max;
    for (i = 0; i < n; i++)
        if (c[i].w < u)
            u = c[i].w;
    index = q * W;
    if (index < u)
        return t->min;
    if (c[0].w > u && index < c[0].w / 2)
        return dyn_tdigest_tail(t->min, c[0].m, (index - u) / (c[0].w / 2 - u));
    if (index > W - u)
        return t->max;
    if (c[n - 1].w > u && W - index <= c[n - 1].w / 2) {
        double d = c[n - 1].w / 2 - u;
        if (!(d > 0))
            return t->max;
        return dyn_tdigest_tail(t->max, c[n - 1].m, (W - index - u) / d);
    }
    so_far = c[0].w / 2;
    for (i = 0; i + 1 < n; i++) {
        double dw = (c[i].w + c[i + 1].w) / 2;
        if (so_far + dw > index) {
            double lu = 0, ru = 0, z1, z2;
            if (c[i].w == u) {
                if (index - so_far < 0.5 * u)
                    return c[i].m;
                lu = 0.5 * u;
            }
            if (c[i + 1].w == u) {
                if (so_far + dw - index <= 0.5 * u)
                    return c[i + 1].m;
                ru = 0.5 * u;
            }
            z1 = index - so_far - lu;
            z2 = so_far + dw - index - ru;
            return dyn_tdigest_wavg(c[i].m, z2, c[i + 1].m, z1);
        }
        so_far += dw;
    }
    {
        double z1 = index - so_far, z2 = c[n - 1].w / 2 - z1;
        if (z1 < 0)
            z1 = 0;
        if (z2 < 0)
            z2 = 0;
        if (z1 + z2 == 0)
            return c[n - 1].m;
        return dyn_tdigest_wavg(c[n - 1].m, z2, t->max, z1);
    }
}

double dyn_tdigest_quantile(dyn_tdigest_t* t, double q)
{
    double r = dyn_tdigest_qraw(t, q);
    return r < t->min ? t->min : r > t->max ? t->max : r;
}

static double dyn_tdigest_lerp(double py, double ky, double x, double px, double kx)
{
    double r = py + (ky - py) * (x - px) / (kx - px), f;
    if (isfinite(r))
        return r;
    f = (x / 2 - px / 2) / (kx / 2 - px / 2);
    f = f > 0 ? (f < 1 ? f : 1) : 0;
    return py + (ky - py) * f;
}

static double dyn_tdigest_cdf_raw(dyn_tdigest_t* t, double x)
{
    uint32_t i, n;
    double cum = 0, px, py, total;
    const dyn_tdigest_cent* c = dyn_tdigest_view(t, &n, &total);
    if (n == 0)
        return (double)NAN;
    if (x < t->min)
        return 0;
    if (x >= t->max)
        return 1;
    if (n == 1)
        return t->max > t->min ? (x / 2 - t->min / 2) / (t->max / 2 - t->min / 2) : 0.5;
    px = t->min;
    py = 0;
    for (i = 0; i < n; i++) {
        double kx = c[i].m, ky = cum + c[i].w / 2;
        if (x < kx) {
            if (kx <= px)
                return ky / total;
            return dyn_tdigest_lerp(py, ky, x, px, kx) / total;
        }
        px = kx;
        py = ky;
        cum += c[i].w;
    }
    if (t->max <= px)
        return 1;
    return dyn_tdigest_lerp(py, total, x, px, t->max) / total;
}

double dyn_tdigest_cdf(dyn_tdigest_t* t, double x)
{
    double r = dyn_tdigest_cdf_raw(t, x);
    return r < 0 ? 0 : r > 1 ? 1 : r;
}

void dyn_tdigest_query_many(dyn_tdigest_t* t, const double* q, double* out, uint32_t n, int cdf)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        out[i] = cdf ? dyn_tdigest_cdf(t, q[i]) : dyn_tdigest_quantile(t, q[i]);
}

int dyn_tdigest_merge(dyn_tdigest_t* a, dyn_tdigest_t* b)
{
    uint32_t i, n = b->n + b->nbuf;
    double total, bmin = b->min, bmax = b->max, bsum = b->sum;
    const dyn_tdigest_cent* bc;
    dyn_tdigest_cent* tmp;
    if (n == 0)
        return DYN_TDIGEST_OK;
    if (!(a->total + b->total <= DYN_TDIGEST_MAX_TOTAL) || !isfinite(a->sum + bsum))
        return DYN_TDIGEST_EOVERFLOW;
    tmp = (dyn_tdigest_cent*)DYN_DS_MALLOC(sizeof(dyn_tdigest_cent) * n);
    if (!tmp)
        return DYN_TDIGEST_ENOMEM;
    bc = dyn_tdigest_view_ex(b, &n, &total, 0);
    if (!bc) {
        DYN_DS_FREE(tmp);
        return DYN_TDIGEST_ENOMEM;
    }
    memcpy(tmp, bc, sizeof(dyn_tdigest_cent) * n);
    for (i = 0; i < n; i++) {
        dyn_tdigest_room(a);
        dyn_tdigest_put(a, tmp[i].m, tmp[i].w);
    }
    a->sum += bsum;
    if (dyn_tdigest_below(bmin, a->min))
        a->min = bmin;
    if (dyn_tdigest_below(a->max, bmax))
        a->max = bmax;
    DYN_DS_FREE(tmp);
    return DYN_TDIGEST_OK;
}

int dyn_tdigest_clone(dyn_tdigest_t* dst, const dyn_tdigest_t* src)
{
    int rc = dyn_tdigest_init(dst, src->delta);
    if (rc)
        return rc;
    memcpy(dst->c, src->c, sizeof(dyn_tdigest_cent) * (src->n + src->nbuf));
    dst->n = src->n;
    dst->nbuf = src->nbuf;
    dst->total = src->total;
    dst->min = src->min;
    dst->max = src->max;
    dst->sum = src->sum;
    return DYN_TDIGEST_OK;
}

static int dyn_tdigest_same(double a, double b)
{
    return memcmp(&a, &b, sizeof(a)) == 0;
}

int dyn_tdigest_equals(const dyn_tdigest_t* a, const dyn_tdigest_t* b)
{
    return dyn_tdigest_same(a->delta, b->delta) && a->n == b->n && a->nbuf == b->nbuf && dyn_tdigest_same(a->total, b->total)
        && dyn_tdigest_same(a->min, b->min) && dyn_tdigest_same(a->max, b->max) && dyn_tdigest_same(a->sum, b->sum)
        && memcmp(a->c, b->c, sizeof(dyn_tdigest_cent) * (a->n + a->nbuf)) == 0;
}

void dyn_tdigest_clear(dyn_tdigest_t* t)
{
    t->n = t->nbuf = t->vbuf_n = t->view_n = t->view_ok = 0;
    t->total = t->sum = t->view_total = 0;
    t->min = HUGE_VAL;
    t->max = -HUGE_VAL;
}

double dyn_tdigest_mean(const dyn_tdigest_t* t)
{
    return t->total > 0 ? t->sum / t->total : (double)NAN;
}

uint64_t dyn_tdigest_bytes(const dyn_tdigest_t* t)
{
    uint64_t arrays = (uint64_t)(t->c != NULL) + (t->view != NULL) + (t->vbuf != NULL);
    return (uint64_t)sizeof(*t) + arrays * t->cap * sizeof(dyn_tdigest_cent);
}

uint32_t dyn_tdigest_copy_into(dyn_tdigest_t* t, uint64_t start, const dyn_tview_t* d)
{
    uint32_t n, k = 0, m = 0;
    double total, chunk[64];
    const dyn_tdigest_cent* c = dyn_tdigest_view(t, &n, &total);
    const double* cells = (const double*)c;
    uint64_t i, end = (uint64_t)n * 2;
    size_t cap = d->n;
    if (start >= end)
        return 0;
    if (end - start < cap)
        cap = (size_t)(end - start);
    for (i = start; k + m < cap; i++) {
        chunk[m++] = cells[i];
        if (m == 64) {
            dyn_tview_put_f64s(d, k, chunk, m);
            k += m;
            m = 0;
        }
    }
    dyn_tview_put_f64s(d, k, chunk, m);
    return k + m;
}

static void dyn_tdigest_put_f64(dyn_ds_wbuf* w, double v)
{
    uint64_t u;
    memcpy(&u, &v, sizeof(u));
    dyn_ds_wbuf_put(w, u, 8);
}

int dyn_tdigest_encode(const dyn_tdigest_t* t, const dyn_ds_sink* s)
{
    dyn_ds_wbuf w;
    uint32_t i, all = t->n + t->nbuf;
    dyn_ds_wbuf_init(&w, s);
    dyn_tdigest_put_f64(&w, -t->delta);
    dyn_tdigest_put_f64(&w, t->min);
    dyn_tdigest_put_f64(&w, t->max);
    dyn_tdigest_put_f64(&w, t->sum);
    dyn_ds_wbuf_put(&w, t->n, 4);
    dyn_ds_wbuf_put(&w, t->nbuf, 4);
    for (i = 0; i < all; i++) {
        dyn_tdigest_put_f64(&w, t->c[i].m);
        dyn_tdigest_put_f64(&w, t->c[i].w);
    }
    return dyn_ds_wbuf_end(&w);
}

static int dyn_tdigest_get_f64(const dyn_ds_source* s, double* out)
{
    uint64_t u;
    if (dyn_ds_src_le(s, 8, &u) < 0)
        return -1;
    memcpy(out, &u, sizeof(u));
    return 0;
}

int dyn_tdigest_decode(dyn_tdigest_t* t, const dyn_ds_source* s)
{
    double delta, mn, mx, sum, total = 0;
    uint64_t n, nbuf = 0, cap;
    uint32_t i;
    int with_buffer;
    memset(t, 0, sizeof(*t));
    if (dyn_tdigest_get_f64(s, &delta) < 0 || dyn_tdigest_get_f64(s, &mn) < 0 || dyn_tdigest_get_f64(s, &mx) < 0
        || dyn_tdigest_get_f64(s, &sum) < 0 || dyn_ds_src_le(s, 4, &n) < 0)
        return -1;
    with_buffer = delta < 0;
    if (with_buffer) {
        delta = -delta;
        if (dyn_ds_src_le(s, 4, &nbuf) < 0)
            return -1;
    }
    if (!(delta >= DYN_TDIGEST_MIN_DELTA && delta <= DYN_TDIGEST_MAX_DELTA) || !isfinite(sum))
        return -1;
    cap = (uint64_t)(delta * 6) + 64;
    if (n > cap || nbuf > cap - n || (n + nbuf) * 16 > s->left(s->ud) || (n + nbuf && !(mn <= mx && isfinite(mn) && isfinite(mx))))
        return -1;
    if (s->charge(s->ud, 3 * cap * sizeof(dyn_tdigest_cent)) < 0)
        return -1;
    if (dyn_tdigest_init(t, delta) < 0)
        return -2;
    for (i = 0; i < n + nbuf; i++) {
        double m, w;
        if (dyn_tdigest_get_f64(s, &m) < 0 || dyn_tdigest_get_f64(s, &w) < 0 || !isfinite(m) || !(w > 0) || !isfinite(w)
            || m < mn || m > mx || (i && i < n && m < t->c[i - 1].m)) {
            dyn_tdigest_free(t);
            return -1;
        }
        t->c[i].m = m;
        t->c[i].w = w;
        total += w;
    }
    if (!(total <= DYN_TDIGEST_MAX_TOTAL * (1 + 0x1p-20))) {
        dyn_tdigest_free(t);
        return -1;
    }
    t->n = (uint32_t)n;
    t->nbuf = (uint32_t)nbuf;
    t->total = total;
    t->sum = sum;
    t->min = n + nbuf ? mn : HUGE_VAL;
    t->max = n + nbuf ? mx : -HUGE_VAL;
    return 0;
}
