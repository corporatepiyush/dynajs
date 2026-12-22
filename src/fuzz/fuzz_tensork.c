#include "core/dyn-tensork.h"
#include "attn_bound.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define FZ_MAXA 60000u

static float fa[FZ_MAXA], fb[FZ_MAXA], fc0[FZ_MAXA], fc[FZ_MAXA], fr[FZ_MAXA], fad[FZ_MAXA], fbd[FZ_MAXA];
static uint8_t ba[FZ_MAXA * 4], bb[FZ_MAXA * 4];

typedef struct {
    const uint8_t* p;
    size_t n, i;
} rd_t;

static uint8_t rd8(rd_t* r)
{
    uint8_t v = r->n ? r->p[r->i % r->n] : 0;
    r->i++;
    return v;
}

static float rdf(rd_t* r, int nonfinite)
{
    uint8_t v = rd8(r);
    if (nonfinite && v == 0x80)
        return NAN;
    if (nonfinite && v == 0x81)
        return INFINITY;
    return (float)(int8_t)v / 32.0f;
}

static const tk_kern_t* pick(rd_t* r)
{
    int t, n = 0, want;
    const tk_kern_t* k[TK_T_COUNT];
    for (t = 0; t < TK_T_COUNT; t++)
        if (tk_kern_tier(t))
            k[n++] = tk_kern_tier(t);
    want = rd8(r) % n;
    return k[want];
}

typedef struct {
    unsigned n;
} srun_t;

static unsigned rev_run(void* ctx, unsigned nw, tk_task_fn fn, void* arg)
{
    unsigned i;
    (void)ctx;
    for (i = 0; i < nw; i++)
        fn(arg, nw - 1 - i, nw);
    return nw;
}

typedef struct {
    unsigned left;
    int fired;
} fz_stop_t;

static int fz_stop(void* p)
{
    fz_stop_t* s = (fz_stop_t*)p;
    if (s->left == 0 || --s->left)
        return 0;
    s->fired = 1;
    return 1;
}

static void gemm_mode(rd_t* r)
{
    static const int dts[3] = { TK_F32, TK_F16, TK_BF16 };
    const tk_kern_t* k = pick(r);
    uint8_t fl = rd8(r), ext = rd8(r);
    int ta = fl & 1, tb = (fl >> 1) & 1, adt = dts[((fl >> 2) & 3) % 3], bdt = dts[((fl >> 4) & 3) % 3], nonfinite = (ext >> 1) & 1;
    size_t m = rd8(r) % 70u + ((ext & 1) ? 100u : 0), n = rd8(r) % 70u + ((ext & 4) ? 100u : 0), kd = rd8(r) % 70u + ((ext & 8) ? 250u : 0);
    while (m * n * kd > 300000u && kd > 1)
        kd /= 2;
    size_t lda = (ta ? m : kd) + (size_t)(rd8(r) & 3), ldb = (tb ? kd : n) + (size_t)(rd8(r) & 3), ldc = n + (size_t)(rd8(r) & 3);
    size_t ar = ta ? kd : m, br = tb ? n : kd, na = ar * lda, nb = br * ldb, nc = m * ldc, i, j, p, off = (fl >> 6) & 3;
    float alpha = (float)((int)(rd8(r) % 5u) - 1) * 0.5f, beta = (float)((int)(rd8(r) % 5u) - 1) * 0.5f;
    tk_opts_t o;
    tk_runner_t run;
    fz_stop_t st;
    static float fs[FZ_MAXA];
    int rc;
    if (na + 4 > FZ_MAXA || nb + 4 > FZ_MAXA || nc + 4 > FZ_MAXA)
        return;
    for (i = 0; i < na; i++)
        fa[i] = rdf(r, nonfinite);
    for (i = 0; i < nb; i++)
        fb[i] = rdf(r, nonfinite);
    for (i = 0; i < nc; i++)
        fc0[i] = beta == 0.0f ? NAN : rdf(r, nonfinite);
    memcpy(fad, fa, na * sizeof(float));
    memcpy(fbd, fb, nb * sizeof(float));
    for (i = 0; i < na; i++) {
        if (adt == TK_F32) {
            memcpy(ba + off + 4 * i, &fa[i], 4);
        } else {
            uint16_t h = adt == TK_F16 ? tk_f32_to_f16(fa[i]) : tk_f32_to_bf16(fa[i]);
            memcpy(ba + off + 2 * i, &h, 2);
            fad[i] = adt == TK_F16 ? tk_f16_to_f32(h) : tk_bf16_to_f32(h);
        }
    }
    for (i = 0; i < nb; i++) {
        if (bdt == TK_F32) {
            memcpy(bb + off + 4 * i, &fb[i], 4);
        } else {
            uint16_t h = bdt == TK_F16 ? tk_f32_to_f16(fb[i]) : tk_f32_to_bf16(fb[i]);
            memcpy(bb + off + 2 * i, &h, 2);
            fbd[i] = bdt == TK_F16 ? tk_f16_to_f32(h) : tk_bf16_to_f32(h);
        }
    }
    memset(&o, 0, sizeof o);
    o.kern = k;
    if (ext & 16) {
        run.run = rev_run;
        run.ctx = NULL;
        run.max_workers = 1 + (ext >> 5);
        o.runner = &run;
        o.nthreads = 1 + (ext >> 5);
    }
    memcpy(fc, fc0, nc * sizeof(float));
    memcpy(fr, fc0, nc * sizeof(float));
    rc = tk_gemm(&o, ta, tb, m, n, kd, alpha, ba + off, adt, lda, bb + off, bdt, ldb, beta, fc, ldc);
    if (rc != TK_OK)
        abort();
    st.left = 1u + (rd8(r) & 7u);
    st.fired = 0;
    o.stop = fz_stop;
    o.stop_ctx = &st;
    memcpy(fs, fc0, nc * sizeof(float));
    rc = tk_gemm(&o, ta, tb, m, n, kd, alpha, ba + off, adt, lda, bb + off, bdt, ldb, beta, fs, ldc);
    if (st.fired ? rc != TK_ECANCEL : rc != TK_OK || memcmp(fs, fc, nc * sizeof(float)) != 0)
        abort();
    if (m == 0 || n == 0)
        return;
    (void)tk_gemm_ref(ta, tb, m, n, kd, alpha, fad, lda, fbd, ldb, beta, fr, ldc);
    if (nonfinite)
        return;
    for (i = 0; i < m; i++)
        for (j = 0; j < n; j++) {
            double s = 0, tol, g = (double)fc[i * ldc + j], w = (double)fr[i * ldc + j];
            for (p = 0; p < kd; p++)
                s += fabs((double)fad[ta ? p * lda + i : i * lda + p] * (double)fbd[tb ? j * ldb + p : p * ldb + j]);
            tol = 2.0 * ((double)kd + 8.0) * 6.0e-8 * (fabs((double)alpha) * s + (beta == 0.0f ? 0.0 : fabs((double)beta) * fabs((double)fc0[i * ldc + j]))) + 1e-30;
            if (!(fabs(g - w) <= tol))
                abort();
        }
    for (i = 0; i < m; i++)
        for (j = n; j < ldc; j++)
            if (memcmp(&fc[i * ldc + j], &fc0[i * ldc + j], 4) != 0)
                abort();
}

static void gemmq_mode(rd_t* r)
{
    const tk_kern_t* k = pick(r);
    uint8_t fl = rd8(r);
    int wdt = (fl & 1) ? TK_Q4_0 : TK_Q8_0;
    size_t m = 1 + rd8(r) % 9u, n = 1 + rd8(r) % 40u, nb = 1 + rd8(r) % 6u, kd = nb * TK_QBLOCK, i, j, p, es = wdt == TK_Q8_0 ? sizeof(tk_q8_0_t) : sizeof(tk_q4_0_t);
    static float wd[40 * 192], ad[9 * 192], c[9 * 40];
    static float a[9 * 192], w[40 * 192];
    static tk_q8_0_t aq[9 * 6];
    static uint8_t wq[40 * 6 * 34];
    static float cs[9 * 40];
    tk_opts_t o;
    fz_stop_t st;
    int rc;
    memset(&o, 0, sizeof o);
    o.kern = k;
    for (i = 0; i < m * kd; i++)
        a[i] = rdf(r, 0);
    for (i = 0; i < n * kd; i++)
        w[i] = rdf(r, 0);
    for (i = 0; i < n; i++) {
        if (wdt == TK_Q8_0) {
            if (tk_quantize_q8_0(w + i * kd, kd, (tk_q8_0_t*)(void*)(wq + i * nb * es)) || tk_dequantize_q8_0((const tk_q8_0_t*)(const void*)(wq + i * nb * es), kd, wd + i * kd))
                abort();
        } else if (tk_quantize_q4_0(w + i * kd, kd, (tk_q4_0_t*)(void*)(wq + i * nb * es)) || tk_dequantize_q4_0((const tk_q4_0_t*)(const void*)(wq + i * nb * es), kd, wd + i * kd)) {
            abort();
        }
    }
    for (i = 0; i < m; i++)
        if (tk_quantize_q8_0(a + i * kd, kd, aq + i * nb) || tk_dequantize_q8_0(aq + i * nb, kd, ad + i * kd))
            abort();
    rc = tk_gemm_q(&o, m, n, kd, 1.0f, a, kd, wq, wdt, 0.0f, c, n);
    if (rc != TK_OK)
        abort();
    for (i = 0; i < m; i++)
        for (j = 0; j < n; j++) {
            double acc = 0, ab = 0;
            for (p = 0; p < kd; p++) {
                acc += (double)ad[i * kd + p] * (double)wd[j * kd + p];
                ab += fabs((double)ad[i * kd + p] * (double)wd[j * kd + p]);
            }
            if (!(fabs((double)c[i * n + j] - acc) <= 1e-5 * ab + 1e-9))
                abort();
        }
    st.left = 1u + (rd8(r) & 7u);
    st.fired = 0;
    o.stop = fz_stop;
    o.stop_ctx = &st;
    rc = tk_gemm_q(&o, m, n, kd, 1.0f, a, kd, wq, wdt, 0.0f, cs, n);
    if (st.fired ? rc != TK_ECANCEL : rc != TK_OK || memcmp(cs, c, m * n * sizeof(float)) != 0)
        abort();
}

static void dots_mode(rd_t* r)
{
    static int8_t x[700], y[700];
    static tk_q8_0_t x8[20], y8[20];
    static tk_q4_0_t x4[20];
    size_t n = rd8(r) % 200u + ((rd8(r) & 1) ? 500u : 0), nb = rd8(r) % 20u, i, j;
    uint8_t ext = rd8(r);
    int t;
    for (i = 0; i < 700; i++) {
        x[i] = (int8_t)rd8(r);
        y[i] = (ext & 1) ? (int8_t)-128 : (int8_t)rd8(r);
    }
    for (i = 0; i < nb; i++) {
        x8[i].d = 0x3C00;
        y8[i].d = 0x3C00;
        x4[i].d = 0x3C00;
        for (j = 0; j < 32; j++) {
            x8[i].qs[j] = (int8_t)rd8(r);
            y8[i].qs[j] = (ext & 2) ? (int8_t)-128 : (int8_t)rd8(r);
        }
        for (j = 0; j < 16; j++)
            x4[i].qs[j] = rd8(r);
    }
    {
        const tk_kern_t* s = tk_kern_tier(TK_T_SCALAR);
        int32_t wd = s->dot_i8(x, y, n);
        float w8 = s->dot_q8_0(nb, x8, y8), w4 = s->dot_q4_0(nb, x4, y8);
        for (t = 0; t < TK_T_COUNT; t++) {
            const tk_kern_t* k = tk_kern_tier(t);
            if (!k)
                continue;
            if (k->dot_i8(x, y, n) != wd || k->dot_q8_0(nb, x8, y8) != w8 || k->dot_q4_0(nb, x4, y8) != w4)
                abort();
        }
    }
}

static void conv_mode(rd_t* r)
{
    static float f[300], g[300], h[300];
    static uint16_t u[300], v[300], w[300];
    size_t n = rd8(r) % 200u, off = rd8(r) & 3u, i;
    int t;
    for (i = 0; i < n + 8; i++) {
        uint32_t bits = (uint32_t)rd8(r) | (uint32_t)rd8(r) << 8 | (uint32_t)rd8(r) << 16 | (uint32_t)rd8(r) << 24;
        memcpy(&f[i], &bits, 4);
        u[i] = (uint16_t)(bits >> 7);
    }
    for (t = 0; t < TK_T_COUNT; t++) {
        const tk_kern_t* k = tk_kern_tier(t);
        if (!k)
            continue;
        k->f32_to_f16(v + off, f + off, n);
        k->f16_to_f32(g + off, u + off, n);
        for (i = 0; i < n; i++) {
            uint32_t a, b;
            float want = tk_f16_to_f32(u[off + i]);
            memcpy(&a, &want, 4);
            memcpy(&b, &g[off + i], 4);
            if (v[off + i] != tk_f32_to_f16(f[off + i]) || a != b)
                abort();
        }
    }
    tk_f32_to_bf16_n(w, f, n);
    tk_bf16_to_f32_n(h, w, n);
    for (i = 0; i < n; i++)
        if (w[i] != tk_f32_to_bf16(f[i]))
            abort();
}

static const tk_ops_t* pick_ops(rd_t* r)
{
    int t, n = 0, want;
    const tk_ops_t* k[TK_T_COUNT];
    for (t = 0; t < TK_T_COUNT; t++)
        if (tk_ops_tier(t))
            k[n++] = tk_ops_tier(t);
    want = rd8(r) % n;
    return k[want];
}

static int fz_close(float a, float b, double rel, double abs_)
{
    if (isnan(a) || isnan(b))
        return isnan(a) && isnan(b);
    if (isinf(a) || isinf(b))
        return a == b;
    return fabs((double)a - (double)b) <= rel * fabs((double)b) + abs_;
}

static void ops_mode(rd_t* r)
{
    const tk_ops_t *o = pick_ops(r), *s = tk_ops_tier(TK_T_SCALAR);
    uint8_t sel = rd8(r), fl = rd8(r);
    size_t n = rd8(r) % 70u, rows = 1 + rd8(r) % 3u, i, tot;
    int nonfinite = fl & 1;
    float eps = (fl & 2) ? 1e-5f : 1e-12f;
    if (rows * n + 4 > FZ_MAXA)
        return;
    tot = rows * n;
    for (i = 0; i < tot; i++)
        fa[i] = rdf(r, nonfinite) * (float)(1 + ((fl >> 2) & 7));
    for (i = 0; i < n; i++) {
        fb[i] = 0.5f + (float)(rd8(r) & 63) / 64.0f;
        fc0[i] = (float)(int8_t)rd8(r) / 64.0f;
    }
    memcpy(fc, fa, tot * sizeof(float));
    switch (sel % 6) {
    case 0:
        o->vexp(fr, fa, tot);
        s->vexp(fad, fa, tot);
        for (i = 0; i < tot; i++)
            if (!fz_close(fr[i], fad[i], 2e-6, 1e-37))
                abort();
        o->vexp(fc, fc, tot);
        if (memcmp(fc, fr, tot * sizeof(float)) != 0)
            abort();
        break;
    case 1:
        o->gelu_erf(fr, fa, tot);
        s->gelu_erf(fad, fa, tot);
        for (i = 0; i < tot; i++)
            if (!fz_close(fr[i], fad[i], 2e-5, 3e-6 * (fabs((double)fa[i]) + 1.0)))
                abort();
        break;
    case 2:
        o->softmax(fr, fa, rows, n);
        s->softmax(fad, fa, rows, n);
        for (i = 0; i < tot; i++)
            if (!fz_close(fr[i], fad[i], 5e-5, 1e-6))
                abort();
        o->softmax(fc, fc, rows, n);
        if (memcmp(fc, fr, tot * sizeof(float)) != 0)
            abort();
        break;
    case 3:
        o->layernorm(fr, fa, fb, fc0, fb, fc0, rows, n, eps);
        s->layernorm(fad, fa, fb, fc0, fb, fc0, rows, n, eps);
        if (!nonfinite)
            for (i = 0; i < tot; i++)
                if (!fz_close(fr[i], fad[i], 1e-4, 1e-4 * (1.0 + fabs((double)fad[i]))))
                    abort();
        break;
    case 4:
        o->rmsnorm(fr, fa, fb, rows, n, eps);
        s->rmsnorm(fad, fa, fb, rows, n, eps);
        if (!nonfinite)
            for (i = 0; i < tot; i++)
                if (!fz_close(fr[i], fad[i], 1e-4, 1e-5))
                    abort();
        break;
    default:
        memcpy(fr, fa, tot * sizeof(float));
        memcpy(fad, fa, tot * sizeof(float));
        o->l2norm(fr, rows, n, 1e-12f);
        s->l2norm(fad, rows, n, 1e-12f);
        if (!nonfinite)
            for (i = 0; i < tot; i++)
                if (!fz_close(fr[i], fad[i], 1e-4, 1e-6))
                    abort();
        break;
    }
}

static void attn_mode(rd_t* r)
{
    const tk_ops_t* o = pick_ops(r);
    const tk_kern_t* k = tk_kern_best();
    uint8_t fl = rd8(r);
    size_t nq = rd8(r) % 40u, nk = rd8(r) % 150u, dh = 1 + rd8(r) % 40u, pad = fl & 3, ldq = dh + pad, ldk = dh + ((fl >> 2) & 3), ldv = dh + ((fl >> 4) & 3), ldo = dh + 1, i, j, d;
    float scale = 0.05f + (float)(rd8(r) & 31) / 16.0f;
    double vmax = 0;
    static uint8_t keep[160];
    tk_attn_t a;
    if (nq * ldq + 4 > FZ_MAXA || nk * ldk + 4 > FZ_MAXA || nk * ldv + 4 > FZ_MAXA || nq * ldo + 4 > FZ_MAXA)
        return;
    for (i = 0; i < nq * ldq; i++)
        fa[i] = rdf(r, 0);
    for (i = 0; i < nk * ldk; i++)
        fb[i] = rdf(r, 0);
    for (i = 0; i < nk * ldv; i++)
        fc0[i] = rdf(r, 0);
    for (j = 0; j < nk; j++)
        keep[j] = (fl & 0x40) ? 1 : (uint8_t)(rd8(r) & 1);
    for (i = 0; i < nq * ldo; i++)
        fc[i] = 777.0f;
    memset(&a, 0, sizeof a);
    a.q = fa;
    a.k = fb;
    a.v = fc0;
    a.o = fc;
    a.ldq = ldq;
    a.ldk = ldk;
    a.ldv = ldv;
    a.ldo = ldo;
    a.nq = nq;
    a.nk = nk;
    a.dh = dh;
    a.scale = scale;
    a.keep = keep;
    if (tk_attention(k, o, &a) != TK_OK)
        abort();
    for (i = 0; i < nk * ldv; i++)
        vmax = fmax(vmax, fabs((double)fc0[i]));
    for (i = 0; i < nq; i++) {
        double mx = -INFINITY, den = 0, sc[160], smax = 0;
        for (j = 0; j < nk; j++) {
            double s = 0, sa = 0;
            for (d = 0; d < dh; d++) {
                double p = (double)fa[i * ldq + d] * (double)fb[j * ldk + d];
                s += p;
                sa += fabs(p);
            }
            sc[j] = keep[j] ? s * (double)scale : -INFINITY;
            if (keep[j])
                smax = fmax(smax, sa * (double)scale);
            mx = fmax(mx, sc[j]);
        }
        for (j = 0; j < nk; j++)
            den += mx == -INFINITY ? 0.0 : exp(sc[j] - mx);
        for (d = 0; d < dh; d++) {
            double acc = 0, w;
            for (j = 0; j < nk; j++)
                acc += (mx == -INFINITY ? 0.0 : exp(sc[j] - mx)) * (double)fc0[j * ldv + d];
            w = den > 0 ? acc / den : 0.0;
            if (!(fabs((double)fc[i * ldo + d] - w) <= attn_bound(dh, nk, smax, vmax)))
                abort();
        }
        if (fc[i * ldo + dh] != 777.0f)
            abort();
    }
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    rd_t r;
    if (size < 2 || size > 8192)
        return 0;
    r.p = data;
    r.n = size;
    r.i = 0;
    switch (rd8(&r) & 7) {
    case 0:
        gemm_mode(&r);
        break;
    case 1:
        gemmq_mode(&r);
        break;
    case 2:
        dots_mode(&r);
        break;
    case 3:
        conv_mode(&r);
        break;
    case 4:
    case 5:
        ops_mode(&r);
        break;
    default:
        attn_mode(&r);
        break;
    }
    return 0;
}
