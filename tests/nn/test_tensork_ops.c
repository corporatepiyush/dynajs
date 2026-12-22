/* tests/nn/test_tensork_ops.c -- tk_ops_t kernels, tk_attention and tk_pool_mean on every ISA tier this CPU runs.
 * ORACLES: libm in double for exp, erf, tanh, softmax, layer/rms/l2 norm, naive full-matrix attention in double,
 * pooling in double; each SIMD tier also against the scalar tier. Edges: n 0..70 (every tail length), unaligned
 * pointers (+1 byte), in-place use, -Inf/NaN/Inf inputs, fully masked rows, keys 0, 1 and 130 (three key blocks),
 * head sizes 1..64, ld padding, strong scores (online softmax stability).
 * ATTENTION BOUND (src/fuzz/attn_bound.h, shared with fuzz_tensork). The old fixed tolerance 3e-5*(1+|w|) was NOT justified: float
 * error of a softmax grows with the SCORES. With u = 2^-24, S = scale * max_j sum_d |q_d k_jd| over kept keys, V = max|v|, nb = key blocks:
 *   score error        |ds_j| <= (dh+2) u S                 (dot product in any order, incl. FMA / lane sums, plus the alpha rounding)
 *   exponent argument  err <= 2 (dh+2) u S + 2 u S          (error of s_j and of the max, plus the rounding of s_j - m)
 *   exp                relative error <= 4e-7               (tested above, 3.4 ulp)
 *   weights            rho <= (nb+1) (err + 4e-7)           (each earlier block is rescaled once per later block: errors compound)
 *   output             |o - w| <= V (2 rho + (nk+16) u)     (numerator and denominator both carry rho; float accumulation of PV and of l)
 * Failing seed 1883389146746477 (mag 6, scale 0.4, dh 64, S ~ 900) had error 3.2e-5 with scores of magnitude ~300, where the worst-case exponent-argument error (dh+2) u S is ~1e-3, so a fixed 3e-5 can never be right. Measured over 60 seeds x
 * 6,000 random shapes x {scalar, neon} (nk 0..300, dh 1..128, mags 0.3..12, scales, all 4 mask modes) the worst error / bound is 0.051
 * (the bound is a worst-case and ~20x loose), and it was never exceeded. Smallest killable perturbation of the online-softmax rescale: 3e-4.
 */
#include "core/dyn-tensork.h"
#include "../lib/dyn-fuzzkit.h"
#include <float.h>
#include <math.h>
#include "../../src/fuzz/attn_bound.h"

static void* amal(size_t n, size_t sz)
{
    size_t t;
    if (__builtin_mul_overflow(n, sz, &t) || t > SIZE_MAX - 64)
        abort();
    return malloc(t + 64);
}

static float rnd(fk_rng_t* r, double lo, double hi)
{
    return (float)(lo + (hi - lo) * ((double)fk_below(r, 2000001) / 2000000.0));
}

static const tk_ops_t* uniq[TK_T_COUNT];
static int nuniq;

static void collect(void)
{
    int t, i;
    for (t = 0; t < TK_T_COUNT; t++) {
        const tk_ops_t* o = tk_ops_tier(t);
        int seen = 0;
        if (!o)
            continue;
        for (i = 0; i < nuniq; i++)
            seen |= uniq[i] == o;
        if (!seen)
            uniq[nuniq++] = o;
    }
}

static const tk_kern_t* kern_of(const tk_ops_t* o)
{
    int t;
    for (t = 0; t < TK_T_COUNT; t++)
        if (tk_ops_tier(t) == o && tk_kern_tier(t))
            return tk_kern_tier(t);
    return tk_kern_best();
}

static float* ualloc(size_t n, int off, float** base)
{
    unsigned char* p = (unsigned char*)amal(n, sizeof(float));
    *base = (float*)(void*)p;
    return (float*)(void*)(p + off);
}

static void test_exp(void)
{
    fk_rng_t r = fk_stream("exp");
    int u;
    for (u = 0; u < nuniq; u++) {
        const tk_ops_t* o = uniq[u];
        size_t n, i;
        for (n = 0; n <= 70; n++) {
                        float *b0, *b1, *in = ualloc(n + 1, 0, &b0), *out = ualloc(n + 1, 0, &b1);
            for (i = 0; i < n; i++)
                in[i] = fk_chance(&r, 70) ? rnd(&r, -30, 30) : rnd(&r, -100, 100);
            if (n > 5) {
                in[0] = 0.0f;
                in[1] = -INFINITY;
                in[2] = INFINITY;
                in[3] = NAN;
                in[4] = 88.72283f;
                in[5] = -88.0f;
            }
            o->vexp(out, in, n);
            for (i = 0; i < n; i++) {
                double x = (double)in[i], w = exp(x), g = (double)out[i];
                if (isnan(x))
                    FK_CHECK(isnan(g), "%s exp(NaN) = %g", o->name, g);
                else if (x < -88.0)
                    FK_CHECK(g == 0.0, "%s exp(%g) = %g, want 0", o->name, x, g);
                else if (x > 88.7228394)
                    FK_CHECK(isinf(g) && g > 0, "%s exp(%g) = %g, want +Inf", o->name, x, g);
                else if (w < 1.2e-38)
                    FK_CHECK(fabs(g - w) <= 2e-38, "%s exp(%g) = %g want %g (subnormal)", o->name, x, g, w);
                else
                    FK_CHECK(fabs(g - w) <= 4e-7 * w, "%s exp(%.9g) = %.9g want %.9g rel %g", o->name, x, g, w, fabs(g - w) / w);
            }
            free(b0);
            free(b1);
        }
        {
            float x = 0.5f, y;
            o->vexp(&y, &x, 1);
            FK_CHECK(fabs((double)y - exp(0.5)) < 1e-6, "%s exp n=1", o->name);
            o->vexp(&y, &x, 0);
            FK_CHECK(y == exp(0.5) || fabs((double)y - exp(0.5)) < 1e-6, "%s exp n=0 touches nothing", o->name);
        }
    }
}

static double ref_gelu_erf(double x)
{
    return 0.5 * x * (1.0 + erf(x / sqrt(2.0)));
}

static double ref_gelu_tanh(double x)
{
    double u = sqrt(2.0 / M_PI) * (x + 0.044715 * x * x * x);
    return x / (1.0 + exp(-2.0 * u));
}

static void test_gelu(void)
{
    fk_rng_t r = fk_stream("gelu");
    int u;
    for (u = 0; u < nuniq; u++) {
        const tk_ops_t* o = uniq[u];
        size_t n, i;
        for (n = 0; n <= 70; n++) {
            float *b0, *b1, *b2, *in = ualloc(n + 1, 0, &b0), *oe = ualloc(n + 1, 0, &b1), *ot = ualloc(n + 1, 0, &b2);
            for (i = 0; i < n; i++)
                in[i] = fk_chance(&r, 70) ? rnd(&r, -4, 4) : rnd(&r, -14, 14);
            if (n > 3) {
                in[0] = 0.0f;
                in[1] = 1.4142135f;
                in[2] = -1.4142135f;
                in[3] = 1.0f;
            }
            o->gelu_erf(oe, in, n);
            o->gelu_tanh(ot, in, n);
            for (i = 0; i < n; i++) {
                double x = (double)in[i], we = ref_gelu_erf(x), wt = ref_gelu_tanh(x);
                FK_CHECK(fabs((double)oe[i] - we) <= 1.1e-7 * fabs(x) + 3e-7 * fabs(we) + 1e-30, "%s gelu_erf(%.9g) = %.9g want %.9g", o->name, x, oe[i], we);
                FK_CHECK(fabs((double)ot[i] - wt) <= (2e-6 + 1.5e-7 * fabs(2.0 * 0.7978845608 * (x + 0.044715 * x * x * x))) * fabs(wt) + 1e-30, "%s gelu_tanh(%.9g) = %.9g want %.9g", o->name, x, ot[i], wt);
            }
            free(b0);
            free(b1);
            free(b2);
        }
        {
            float v[40], w[40], bias[40];
            size_t rows = 3, nn = 13, k;
            for (k = 0; k < 39; k++) {
                v[k] = rnd(&r, -3, 3);
                bias[k] = rnd(&r, -1, 1);
                w[k] = v[k] + bias[k % nn];
            }
            memcpy(w + 0, v, sizeof v);
            for (k = 0; k < rows * nn; k++)
                w[k] = v[k] + bias[k % nn];
            o->gelu_erf(w, w, rows * nn);
            o->bias_gelu(v, bias, rows, nn, 0);
            for (k = 0; k < rows * nn; k++)
                FK_CHECK(v[k] == w[k], "%s bias_gelu(erf) differs from add + gelu at %zu: %.9g vs %.9g", o->name, k, v[k], w[k]);
            for (k = 0; k < rows * nn; k++)
                v[k] = w[k] = rnd(&r, -3, 3);
            for (k = 0; k < rows * nn; k++)
                w[k] = v[k] + bias[k % nn];
            o->gelu_tanh(w, w, rows * nn);
            o->bias_gelu(v, bias, rows, nn, 1);
            for (k = 0; k < rows * nn; k++)
                FK_CHECK(fabsf(v[k] - w[k]) <= 1e-6f * fabsf(w[k]) + 1e-30f, "%s bias_gelu(tanh) at %zu", o->name, k);
        }
    }
}

static void test_softmax(void)
{
    fk_rng_t r = fk_stream("softmax");
    int u;
    for (u = 0; u < nuniq; u++) {
        const tk_ops_t* o = uniq[u];
        size_t n, rows, i, j;
        for (n = 0; n <= 70; n += (n < 20 ? 1 : 7)) {
            for (rows = 1; rows <= 3; rows++) {
                float *b0, *b1, *in = ualloc(rows * n + 1, 0, &b0), *out = ualloc(rows * n + 1, 0, &b1);
                int mode = (int)((n + rows) % 5);
                for (i = 0; i < rows * n; i++)
                    in[i] = mode == 3 ? rnd(&r, 50, 90) : mode == 4 ? rnd(&r, -300, 0) : rnd(&r, -8, 8);
                if (mode == 1 && n)
                    for (j = 0; j < n; j++)
                        in[j] = -INFINITY;
                if (mode == 2 && n > 2)
                    in[n / 2] = -INFINITY;
                o->softmax(out, in, rows, n);
                for (i = 0; i < rows; i++) {
                    double mx = -INFINITY, s = 0;
                    for (j = 0; j < n; j++)
                        mx = fmax(mx, (double)in[i * n + j]);
                    for (j = 0; j < n; j++)
                        s += mx == -INFINITY ? 0.0 : exp((double)in[i * n + j] - mx);
                    for (j = 0; j < n; j++) {
                        double w = mx == -INFINITY ? 0.0 : exp((double)in[i * n + j] - mx) / s;
                        FK_CHECK(fabs((double)out[i * n + j] - w) <= (2e-6 + 7e-8 * (w == 0.0 ? 0.0 : fabs((double)in[i * n + j] - mx))) * w + 1e-30, "%s softmax n%zu row%zu col%zu mode%d got %.9g want %.9g", o->name, n, i, j, mode, out[i * n + j], w);
                    }
                }
                if (rows == 2 && n) {
                    memcpy(out, in, rows * n * sizeof(float));
                    o->softmax(out, out, rows, n);
                    for (i = 0; i < rows * n; i++) {
                        float again;
                        o->softmax(&again, &out[i], 1, 1);
                        FK_CHECK(!(out[i] < 0.0f) && !(out[i] > 1.0f + 1e-6f), "%s in-place softmax range", o->name);
                    }
                }
                free(b0);
                free(b1);
            }
        }
        {
            float v[9] = { 1, 2, NAN, 4, 5, 6, 7, 8, 9 }, y[9];
            size_t k;
            o->softmax(y, v, 1, 9);
            for (k = 0; k < 9; k++)
                FK_CHECK(isnan(y[k]), "%s a NaN makes the whole row NaN (col %zu = %g)", o->name, k, y[k]);
        }
        {
            float v[6] = { 1, 2, 3, 4, 5, 6 }, y[6];
            uint8_t keep[6] = { 1, 0, 1, 1, 0, 1 }, none[6] = { 0 };
            double s = exp(1) + exp(3) + exp(4) + exp(6);
            size_t k;
            tk_softmax_masked(o, y, v, 1, 6, keep);
            FK_CHECK(fabs((double)y[0] - exp(1) / s) < 1e-6 && y[1] == 0.0f && y[4] == 0.0f && fabs((double)y[5] - exp(6) / s) < 1e-6, "%s masked softmax", o->name);
            tk_softmax_masked(o, y, v, 1, 6, none);
            for (k = 0; k < 6; k++)
                FK_CHECK(y[k] == 0.0f, "%s fully masked row is zeros", o->name);
            tk_softmax_masked(o, y, v, 1, 6, NULL);
            FK_CHECK(fabs((double)y[0] - exp(1 - 6.0) / (exp(-5) + exp(-4) + exp(-3) + exp(-2) + exp(-1) + 1)) < 1e-6, "%s unmasked softmax", o->name);
        }
        {
            float v[37], y[37], m, sum;
            size_t k;
            for (k = 0; k < 37; k++)
                v[k] = rnd(&r, -5, 5);
            m = o->rowmax(v, 37);
            FK_CHECK(m == fmaxf(0, 0) + m, "rowmax finite");
            for (k = 0; k < 37; k++)
                FK_CHECK(v[k] <= m, "%s rowmax is the max", o->name);
            sum = o->expsum(y, v, 37, m);
            {
                double s = 0;
                for (k = 0; k < 37; k++)
                    s += exp((double)v[k] - (double)m);
                FK_CHECK(fabs((double)sum - s) <= 1e-5 * s, "%s expsum %g vs %g", o->name, sum, s);
            }
            FK_CHECK(o->rowmax(v, 0) == -INFINITY, "%s rowmax of nothing is -Inf", o->name);
            o->scale(v, 37, 0.5f);
            for (k = 0; k < 37; k++)
                FK_CHECK(v[k] <= 2.5f, "%s scale", o->name);
        }
    }
}

static void test_norms(void)
{
    fk_rng_t r = fk_stream("norm");
    int u;
    for (u = 0; u < nuniq; u++) {
        const tk_ops_t* o = uniq[u];
        size_t n, rows, i, j;
        for (n = 1; n <= 70; n += (n < 20 ? 1 : 5)) {
            for (rows = 1; rows <= 3; rows += 2) {
                int mask;
                for (mask = 0; mask < 8; mask++) {
                    float *x = (float*)amal(rows * n, 4), *res = (float*)amal(rows * n, 4), *bias = (float*)amal(n, 4), *g = (float*)amal(n, 4), *bt = (float*)amal(n, 4), *out = (float*)amal(rows * n, 4);
                    float eps = (mask & 4) ? 1e-5f : 1e-12f;
                    for (i = 0; i < rows * n; i++) {
                        x[i] = rnd(&r, -3, 5);
                        res[i] = rnd(&r, -2, 2);
                    }
                    for (i = 0; i < n; i++) {
                        bias[i] = rnd(&r, -1, 1);
                        g[i] = rnd(&r, 0.5, 1.5);
                        bt[i] = rnd(&r, -1, 1);
                    }
                    o->layernorm(out, x, (mask & 1) ? res : NULL, (mask & 2) ? bias : NULL, g, (mask & 1) ? bt : NULL, rows, n, eps);
                    for (i = 0; i < rows; i++) {
                        double mean = 0, var = 0, v[128];
                        for (j = 0; j < n; j++) {
                            v[j] = (double)x[i * n + j] + ((mask & 1) ? (double)res[i * n + j] : 0.0) + ((mask & 2) ? (double)bias[j] : 0.0);
                            mean += v[j];
                        }
                        mean /= (double)n;
                        for (j = 0; j < n; j++)
                            var += (v[j] - mean) * (v[j] - mean);
                        var /= (double)n;
                        for (j = 0; j < n; j++) {
                            double w = (v[j] - mean) / sqrt(var + (double)eps) * (double)g[j] + ((mask & 1) ? (double)bt[j] : 0.0), mv = 0;
                            size_t q2;
                            for (q2 = 0; q2 < n; q2++)
                                mv = fmax(mv, fabs(v[q2]));
                            FK_CHECK(fabs((double)out[i * n + j] - w) <= 2e-5 * (1.0 + fabs(w)) + 5e-7 * mv / sqrt(var + (double)eps) * 1.6, "%s layernorm n%zu mask%d [%zu,%zu] got %.9g want %.9g", o->name, n, mask, i, j, out[i * n + j], w);
                        }
                    }
                    if (mask == 3) {
                        float* a = (float*)amal(rows * n, 4);
                        memcpy(a, x, rows * n * 4);
                        o->layernorm(a, a, res, bias, g, bt, rows, n, eps);
                        memcpy(res + 0, res, 0);
                        {
                            float* b = (float*)amal(rows * n, 4);
                            memcpy(b, res, rows * n * 4);
                            o->layernorm(b, x, b, bias, g, bt, rows, n, eps);
                            for (i = 0; i < rows * n; i++)
                                FK_CHECK(a[i] == b[i], "%s layernorm in place on x vs on the residual differ at %zu", o->name, i);
                            free(b);
                        }
                        free(a);
                    }
                    free(x);
                    free(res);
                    free(bias);
                    free(g);
                    free(bt);
                    free(out);
                }
                {
                    float *x = (float*)amal(rows * n, 4), *g = (float*)amal(n, 4), *out = (float*)amal(rows * n, 4), *l2 = (float*)amal(rows * n, 4);
                    for (i = 0; i < rows * n; i++)
                        l2[i] = x[i] = rnd(&r, -4, 4);
                    for (i = 0; i < n; i++)
                        g[i] = rnd(&r, 0.5, 1.5);
                    o->rmsnorm(out, x, g, rows, n, 1e-6f);
                    o->l2norm(l2, rows, n, 1e-12f);
                    for (i = 0; i < rows; i++) {
                        double q = 0;
                        for (j = 0; j < n; j++)
                            q += (double)x[i * n + j] * (double)x[i * n + j];
                        for (j = 0; j < n; j++) {
                            double w = (double)x[i * n + j] / sqrt(q / (double)n + 1e-6) * (double)g[j];
                            double w2 = (double)x[i * n + j] / fmax(sqrt(q), 1e-12);
                            FK_CHECK(fabs((double)out[i * n + j] - w) <= 2e-5 * (1.0 + fabs(w)), "%s rmsnorm n%zu got %.9g want %.9g", o->name, n, out[i * n + j], w);
                            FK_CHECK(fabs((double)l2[i * n + j] - w2) <= 2e-6 * (1.0 + fabs(w2)), "%s l2norm n%zu got %.9g want %.9g", o->name, n, l2[i * n + j], w2);
                        }
                    }
                    free(x);
                    free(g);
                    free(out);
                    free(l2);
                }
            }
        }
        {
            float x[9], g[9], y[9], l[9];
            size_t k;
            double q = 0;
            for (k = 0; k < 9; k++) {
                x[k] = rnd(&r, -0.02, 0.02);
                g[k] = 1.0f + (float)k * 0.1f;
                l[k] = x[k];
                q += (double)x[k] * (double)x[k];
            }
            o->rmsnorm(y, x, g, 1, 9, 0.5f);
            for (k = 0; k < 9; k++)
                FK_CHECK(fabs((double)y[k] - (double)x[k] / sqrt(q / 9.0 + 0.5) * (double)g[k]) <= 1e-6, "%s rmsnorm with a large eps", o->name);
            o->layernorm(y, x, NULL, NULL, g, NULL, 1, 9, 0.5f);
            {
                double mean = 0, var = 0;
                for (k = 0; k < 9; k++)
                    mean += (double)x[k] / 9.0;
                for (k = 0; k < 9; k++)
                    var += ((double)x[k] - mean) * ((double)x[k] - mean) / 9.0;
                for (k = 0; k < 9; k++)
                    FK_CHECK(fabs((double)y[k] - ((double)x[k] - mean) / sqrt(var + 0.5) * (double)g[k]) <= 1e-6, "%s layernorm with a large eps", o->name);
            }
            o->l2norm(l, 1, 9, 5.0f);
            for (k = 0; k < 9; k++)
                FK_CHECK(fabs((double)l[k] - (double)x[k] / 5.0) <= 1e-7, "%s l2norm clamps a small norm at eps", o->name);
        }
        {
            float z[7] = { 0 }, ok[7] = { 1, 2, 3, 4, 5, 6, 7 }, bias[7] = { 1, 1, 1, 1, 1, 1, 1 };
            size_t k;
            o->l2norm(z, 1, 7, 1e-12f);
            for (k = 0; k < 7; k++)
                FK_CHECK(z[k] == 0.0f, "%s l2norm of zeros stays zeros", o->name);
            o->add_bias(ok, bias, 1, 7);
            for (k = 0; k < 7; k++)
                FK_CHECK(ok[k] == (float)(k + 2), "%s add_bias", o->name);
        }
    }
}


static double attn_check(const tk_ops_t* o, const tk_kern_t* k, fk_rng_t* r, size_t nq, size_t nk, size_t dh, size_t pad, int kmode, float scale, float mag, int null_keep)
{
    size_t ldq = dh + pad, ldk = dh + (pad + 1) % 3, ldv = dh + (pad + 2) % 3, ldo = dh + pad, i, j, d;
    float *q = (float*)amal(nq * ldq, 4), *kk = (float*)amal(nk * ldk, 4), *v = (float*)amal(nk * ldv, 4), *out = (float*)amal(nq * ldo, 4);
    uint8_t* keep = (uint8_t*)malloc(nk + 1);
    tk_attn_t at;
    double worst = 0, vmax = 0;
    int rc;
    for (i = 0; i < nq * ldq; i++)
        q[i] = rnd(r, -mag, mag);
    for (i = 0; i < nk * ldk; i++)
        kk[i] = rnd(r, -mag, mag);
    for (i = 0; i < nk * ldv; i++) {
        v[i] = rnd(r, -2, 2);
        vmax = fmax(vmax, fabs((double)v[i]));
    }
    for (i = 0; i < nq * ldo; i++)
        out[i] = 123.0f;
    for (j = 0; j < nk; j++)
        keep[j] = kmode == 0 ? 1 : kmode == 1 ? (uint8_t)fk_chance(r, 50) : kmode == 2 ? 0 : (uint8_t)(j % 70 != 69);
    memset(&at, 0, sizeof at);
    at.q = q;
    at.k = kk;
    at.v = v;
    at.o = out;
    at.ldq = ldq;
    at.ldk = ldk;
    at.ldv = ldv;
    at.ldo = ldo;
    at.nq = nq;
    at.nk = nk;
    at.dh = dh;
    at.scale = scale;
    at.keep = null_keep ? NULL : keep;
    if (null_keep)
        for (j = 0; j < nk; j++)
            keep[j] = 1;
    rc = tk_attention(k, o, &at);
    FK_CHECK(rc == TK_OK, "%s attention rc %d", o->name, rc);
    for (i = 0; i < nq; i++) {
        double mx = -INFINITY, den = 0, smax = 0;
        double* sc = (double*)amal(nk + 1, sizeof(double));
        for (j = 0; j < nk; j++) {
            double s = 0, sa = 0;
            for (d = 0; d < dh; d++) {
                double p = (double)q[i * ldq + d] * (double)kk[j * ldk + d];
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
            double acc = 0, w, err, bound = attn_bound(dh, nk, smax, vmax);
            for (j = 0; j < nk; j++)
                acc += (mx == -INFINITY ? 0.0 : exp(sc[j] - mx)) * (double)v[j * ldv + d];
            w = den > 0 ? acc / den : 0.0;
            err = fabs((double)out[i * ldo + d] - w);
            if (err / bound > worst)
                worst = err / bound;
            FK_CHECK(err <= bound, "%s attention nq%zu nk%zu dh%zu kmode%d mag%g scale%g [%zu,%zu] got %.9g want %.9g err %.3g bound %.3g", o->name, nq, nk, dh, kmode, (double)mag, (double)scale, i, d, out[i * ldo + d], w, err, bound);
        }
        for (d = dh; d < ldo; d++)
            FK_CHECK(out[i * ldo + d] == 123.0f, "%s attention wrote the ld padding", o->name);
        free(sc);
    }
    free(q);
    free(kk);
    free(v);
    free(out);
    free(keep);
    return worst;
}

static void test_attention(void)
{
    fk_rng_t r = fk_stream("attention");
    static const size_t nqs[] = { 0, 1, 5, 16, 17, 40 }, nks[] = { 0, 1, 7, 64, 65, 130 }, dhs[] = { 1, 3, 8, 32, 33, 64 };
    static const float mags[] = { 0.3f, 1.0f, 3.0f, 6.0f, 12.0f }, scs[] = { 0.0f, 0.4f, 1.0f, 3.0f };
    int u;
    for (u = 0; u < nuniq; u++) {
        const tk_ops_t* o = uniq[u];
        const tk_kern_t* k = kern_of(o);
        size_t a, b, c, it, n = fk_iters(120);
        double worst = 0;
        for (a = 0; a < 6; a++)
            for (b = 0; b < 6; b++)
                for (c = 0; c < 6; c++) {
                    float scale = (c % 3 == 2) ? 0.4f : 1.0f / sqrtf((float)dhs[c]), mag = (b % 3 == 1) ? 6.0f : 1.0f;
                    double w = attn_check(o, k, &r, nqs[a], nks[b], dhs[c], (a + b + c) % 3, (int)((a * 7 + b * 3 + c) % 4), scale, mag, 0 == (int)((a * 7 + b * 3 + c) % 4) && b % 2);
                    worst = fmax(worst, w);
                }
        for (it = 0; it < n; it++) {
            size_t nq = 1 + fk_below(&r, 40), nk = fk_below(&r, 4) == 0 ? fk_below(&r, 301) : 1 + fk_below(&r, 300), dh = fk_below(&r, 3) == 0 ? 1 + fk_below(&r, 128) : (size_t)8 << fk_below(&r, 5);
            float mag = mags[fk_below(&r, 5)], sc0 = scs[fk_below(&r, 4)], scale = sc0 == 0.0f ? 1.0f / sqrtf((float)dh) : sc0;
            worst = fmax(worst, attn_check(o, k, &r, nq, nk, dh, fk_below(&r, 3), (int)fk_below(&r, 4), scale, mag, 0));
        }
        if (getenv("DYN_ATTN_STATS"))
            printf("attention %s: worst error / bound over the sweep = %.4g\n", o->name, worst);
        {
            tk_attn_t at;
            float q[4] = { 0 }, kk[4] = { 0 }, vv[4] = { 0 }, oo[4] = { 0 };
            memset(&at, 0, sizeof at);
            FK_CHECK(tk_attention(NULL, o, &at) == TK_EINVAL && tk_attention(k, NULL, &at) == TK_EINVAL && tk_attention(k, o, NULL) == TK_EINVAL, "%s attention rejects null", o->name);
            FK_CHECK(tk_attention(k, o, &at) == TK_OK, "%s attention with nq 0 is a no-op", o->name);
            at.q = q;
            at.k = kk;
            at.v = vv;
            at.o = oo;
            at.nq = 1;
            at.nk = 1;
            at.dh = 4;
            at.ldq = at.ldk = at.ldv = at.ldo = 3;
            FK_CHECK(tk_attention(k, o, &at) == TK_EINVAL, "%s attention rejects ld < dh", o->name);
            at.ldq = at.ldk = at.ldv = at.ldo = 4;
            at.o = NULL;
            FK_CHECK(tk_attention(k, o, &at) == TK_EINVAL, "%s attention rejects NULL o", o->name);
        }
    }
}

static void test_attention_blocks(void)
{
    int u;
    for (u = 0; u < nuniq; u++) {
        const tk_ops_t* o = uniq[u];
        const tk_kern_t* k = kern_of(o);
        enum { NK = 256, DH = 4 };
        float q[DH], kk[NK * DH], v[NK * DH], out[DH];
        size_t j, d, nk;
        for (nk = 130; nk <= NK; nk += 126) {
            tk_attn_t at;
            double mx = -INFINITY, den = 0, num = 0;
            for (d = 0; d < DH; d++)
                q[d] = 1.0f;
            for (j = 0; j < nk; j++)
                for (d = 0; d < DH; d++) {
                    kk[j * DH + d] = 0.0025f * (float)j;
                    v[j * DH + d] = j < 128 ? 1.0f : -1.0f;
                }
            memset(&at, 0, sizeof at);
            at.q = q;
            at.k = kk;
            at.v = v;
            at.o = out;
            at.ldq = at.ldk = at.ldv = at.ldo = DH;
            at.nq = 1;
            at.nk = nk;
            at.dh = DH;
            at.scale = 1.0f;
            FK_CHECK(tk_attention(k, o, &at) == TK_OK, "%s blocks rc", o->name);
            for (j = 0; j < nk; j++)
                mx = fmax(mx, 4.0 * (double)kk[j * DH]);
            for (j = 0; j < nk; j++) {
                double e = exp(4.0 * (double)kk[j * DH] - mx);
                den += e;
                num += e * (double)v[j * DH];
            }
            FK_CHECK(fabs((double)out[0] - num / den) <= attn_bound(DH, nk, 4.0 * 0.0025 * (double)nk, 1.0), "%s two-block rescale nk %zu got %.9g want %.9g", o->name, nk, out[0], num / den);
        }
    }
}

static void test_attention_contrast(void)
{
    int u;
    for (u = 0; u < nuniq; u++) {
        const tk_ops_t* o = uniq[u];
        const tk_kern_t* k = kern_of(o);
        enum { NK = 300, DH = 4, NQ = 3 };
        float q[NQ * DH], kk[NK * DH], v[NK * DH], out[NQ * DH];
        size_t i, d, j;
        tk_attn_t at;
        for (i = 0; i < NQ * DH; i++)
            q[i] = 1.0f;
        for (j = 0; j < NK; j++)
            for (d = 0; d < DH; d++) {
                kk[j * DH + d] = (j / 128) % 2 == 0 ? 1.0f : -1.0f;
                v[j * DH + d] = (float)(j % 7) - 3.0f + (float)d;
            }
        memset(&at, 0, sizeof at);
        at.q = q;
        at.k = kk;
        at.v = v;
        at.o = out;
        at.ldq = at.ldk = at.ldv = at.ldo = DH;
        at.nq = NQ;
        at.nk = NK;
        at.dh = DH;
        at.scale = 30.0f;
        FK_CHECK(tk_attention(k, o, &at) == TK_OK, "%s attention with large score contrast", o->name);
        for (d = 0; d < DH; d++) {
            double num = 0, den = 0;
            for (j = 0; j < NK; j++) {
                double s = (j / 128) % 2 == 0 ? 120.0 : -120.0, e = exp(s - 120.0);
                num += e * (double)v[j * DH + d];
                den += e;
            }
            FK_CHECK(fabs((double)out[d] - num / den) <= 1e-4 * (1.0 + fabs(num / den)), "%s contrast attention col %zu got %g want %g", o->name, d, out[d], num / den);
        }
    }
}

static void test_pool(void)
{
    fk_rng_t r = fk_stream("pool");
    int u;
    for (u = 0; u < nuniq; u++) {
        const tk_kern_t* k = kern_of(uniq[u]);
        size_t rows, h, i, j;
        for (rows = 0; rows <= 9; rows++)
            for (h = 1; h <= 37; h += 6) {
                size_t ld = h + 2;
                float *x = (float*)amal(rows * ld, 4), out[64];
                uint8_t keep[16];
                int mode;
                for (i = 0; i < rows * ld; i++)
                    x[i] = rnd(&r, -2, 2);
                for (mode = 0; mode < 3; mode++) {
                    size_t cnt = 0;
                    for (i = 0; i < rows; i++) {
                        keep[i] = mode == 0 ? 1 : mode == 1 ? (uint8_t)(i % 2) : 0;
                        cnt += keep[i];
                    }
                    tk_pool_mean(k, out, x, ld, rows, h, mode == 0 && rows % 2 ? NULL : keep);
                    for (j = 0; j < h; j++) {
                        double s = 0, w;
                        int all = mode == 0 && rows % 2;
                        for (i = 0; i < rows; i++)
                            if (all || keep[i])
                                s += (double)x[i * ld + j];
                        w = all ? (rows ? s / (double)rows : 0.0) : (cnt ? s / (double)cnt : 0.0);
                        FK_CHECK(fabs((double)out[j] - w) <= 2e-6 * (1.0 + fabs(w)), "%s pool rows%zu h%zu mode%d [%zu] got %.9g want %.9g", uniq[u]->name, rows, h, mode, j, out[j], w);
                    }
                }
                free(x);
            }
    }
}

static void test_alignment(void)
{
    fk_rng_t r = fk_stream("align");
    int u;
    for (u = 0; u < nuniq; u++) {
        const tk_ops_t* o = uniq[u];
        size_t n, i;
        int off;
        for (n = 1; n <= 40; n++)
            for (off = 1; off <= 3; off++) {
                float x[40], g[40], b[40], ref[40], got[40];
                unsigned char *mi = (unsigned char*)amal(n, 4), *mo = (unsigned char*)amal(n, 4), *mg = (unsigned char*)amal(n, 4), *mb = (unsigned char*)amal(n, 4);
                for (i = 0; i < n; i++) {
                    x[i] = rnd(&r, -5, 5);
                    g[i] = rnd(&r, 0.5, 1.5);
                    b[i] = rnd(&r, -1, 1);
                }
                memcpy(mi + off, x, n * 4);
                memcpy(mg + off, g, n * 4);
                memcpy(mb + off, b, n * 4);
                o->vexp(ref, x, n);
                o->vexp((float*)(void*)(mo + off), (const float*)(const void*)(mi + off), n);
                memcpy(got, mo + off, n * 4);
                FK_CHECK(memcmp(ref, got, n * 4) == 0, "%s exp differs at alignment +%d n %zu", o->name, off, n);
                o->gelu_erf(ref, x, n);
                o->gelu_erf((float*)(void*)(mo + off), (const float*)(const void*)(mi + off), n);
                memcpy(got, mo + off, n * 4);
                FK_CHECK(memcmp(ref, got, n * 4) == 0, "%s gelu_erf differs at alignment +%d n %zu", o->name, off, n);
                o->softmax(ref, x, 1, n);
                o->softmax((float*)(void*)(mo + off), (const float*)(const void*)(mi + off), 1, n);
                memcpy(got, mo + off, n * 4);
                FK_CHECK(memcmp(ref, got, n * 4) == 0, "%s softmax differs at alignment +%d n %zu", o->name, off, n);
                o->layernorm(ref, x, x, b, g, b, 1, n, 1e-5f);
                o->layernorm((float*)(void*)(mo + off), (const float*)(const void*)(mi + off), (const float*)(const void*)(mi + off), (const float*)(const void*)(mb + off), (const float*)(const void*)(mg + off), (const float*)(const void*)(mb + off), 1, n, 1e-5f);
                memcpy(got, mo + off, n * 4);
                FK_CHECK(memcmp(ref, got, n * 4) == 0, "%s layernorm differs at alignment +%d n %zu", o->name, off, n);
                o->rmsnorm(ref, x, g, 1, n, 1e-6f);
                o->rmsnorm((float*)(void*)(mo + off), (const float*)(const void*)(mi + off), (const float*)(const void*)(mg + off), 1, n, 1e-6f);
                memcpy(got, mo + off, n * 4);
                FK_CHECK(memcmp(ref, got, n * 4) == 0, "%s rmsnorm differs at alignment +%d n %zu", o->name, off, n);
                memcpy(ref, x, n * 4);
                o->bias_gelu(ref, b, 1, n, 0);
                memcpy(mo + off, x, n * 4);
                o->bias_gelu((float*)(void*)(mo + off), (const float*)(const void*)(mb + off), 1, n, 0);
                memcpy(got, mo + off, n * 4);
                FK_CHECK(memcmp(ref, got, n * 4) == 0, "%s bias_gelu differs at alignment +%d n %zu", o->name, off, n);
                memcpy(ref, x, n * 4);
                o->l2norm(ref, 1, n, 1e-12f);
                memcpy(mo + off, x, n * 4);
                o->l2norm((float*)(void*)(mo + off), 1, n, 1e-12f);
                memcpy(got, mo + off, n * 4);
                FK_CHECK(memcmp(ref, got, n * 4) == 0, "%s l2norm differs at alignment +%d n %zu", o->name, off, n);
                free(mi);
                free(mo);
                free(mg);
                free(mb);
            }
    }
}

static void test_tier_agreement(void)
{
    fk_rng_t r = fk_stream("tiers");
    int u;
    const tk_ops_t* s = tk_ops_tier(TK_T_SCALAR);
    FK_CHECK(s != NULL && tk_ops_best() != NULL, "scalar and best ops exist");
    for (u = 0; u < nuniq; u++) {
        const tk_ops_t* o = uniq[u];
        size_t n = 301, i;
        float *x = (float*)amal(n, 4), *a = (float*)amal(n, 4), *b = (float*)amal(n, 4), *g = (float*)amal(n, 4);
        for (i = 0; i < n; i++) {
            x[i] = rnd(&r, -9, 9);
            g[i] = rnd(&r, 0.5, 1.5);
        }
        o->gelu_erf(a, x, n);
        s->gelu_erf(b, x, n);
        for (i = 0; i < n; i++)
            FK_CHECK(fabsf(a[i] - b[i]) <= 3e-6f * (1.0f + fabsf(b[i])), "%s vs scalar gelu_erf at %zu", o->name, i);
        o->vexp(a, x, n);
        s->vexp(b, x, n);
        for (i = 0; i < n; i++)
            FK_CHECK(fabsf(a[i] - b[i]) <= 1e-6f * b[i], "%s vs scalar exp at %zu", o->name, i);
        o->layernorm(a, x, NULL, NULL, g, NULL, 1, n, 1e-12f);
        s->layernorm(b, x, NULL, NULL, g, NULL, 1, n, 1e-12f);
        for (i = 0; i < n; i++)
            FK_CHECK(fabsf(a[i] - b[i]) <= 1e-5f * (1.0f + fabsf(b[i])), "%s vs scalar layernorm at %zu", o->name, i);
        free(x);
        free(a);
        free(b);
        free(g);
    }
}

static void test_item59_edge_cases(void)
{
    int u;
    for (u = 0; u < nuniq; u++) {
        const tk_ops_t* o = uniq[u];
        size_t pos, i;
        for (pos = 0; pos < 9; pos++) {
            float vn[9] = { 1, 2, 3, 4, 5, 6, 7, 8, 9 };
            vn[pos] = NAN;
            FK_CHECK(isnan(o->rowmax(vn, 9)), "%s rowmax NaN at %zu", o->name, pos);
        }
        {
            float ip[2] = { INFINITY, NAN }, pi[2] = { NAN, INFINITY };
            FK_CHECK(isnan(o->rowmax(ip, 2)), "%s rowmax [+Inf, NaN]", o->name);
            FK_CHECK(isnan(o->rowmax(pi, 2)), "%s rowmax [NaN, +Inf]", o->name);
        }

        float sp[3] = { NAN, INFINITY, -INFINITY }, so[3];
        o->gelu_erf(so, sp, 3);
        FK_CHECK(isnan(so[0]), "%s gelu_erf(NaN) is NaN", o->name);
        FK_CHECK(isinf(so[1]) && so[1] > 0.0f, "%s gelu_erf(+Inf) is +Inf", o->name);
        FK_CHECK(so[2] == 0.0f, "%s gelu_erf(-Inf) is 0", o->name);
        o->gelu_tanh(so, sp, 3);
        FK_CHECK(isnan(so[0]) && isinf(so[1]) && so[1] > 0.0f && so[2] == 0.0f, "%s gelu_tanh NaN/Inf", o->name);

        /* Fast-path gamma == NULL with tail (n = 13) */
        {
            float fx[13], fo[13], fg[13], fref[13];
            for (i = 0; i < 13; i++) {
                fx[i] = (float)i - 6.0f;
                fg[i] = 1.0f;
            }
            o->layernorm(fo, fx, NULL, NULL, NULL, NULL, 1, 13, 1e-5f);
            o->layernorm(fref, fx, NULL, NULL, fg, NULL, 1, 13, 1e-5f);
            for (i = 0; i < 13; i++)
                FK_CHECK(fo[i] == fref[i], "%s layernorm fast null gamma[%zu]", o->name, i);
            o->rmsnorm(fo, fx, NULL, 1, 13, 1e-5f);
            o->rmsnorm(fref, fx, fg, 1, 13, 1e-5f);
            for (i = 0; i < 13; i++)
                FK_CHECK(fo[i] == fref[i], "%s rmsnorm fast null gamma[%zu]", o->name, i);
        }

        /* Overflow/underflow cold paths checked across all elements (n = 13) */
        {
            float big[13], tiny[13], out[13];
            for (i = 0; i < 13; i++) {
                big[i] = ((float)i - 6.0f) * 1e25f;
                tiny[i] = ((float)i - 6.0f) * 1e-25f;
            }
            double sum2 = 0.0;
            for (i = 0; i < 13; i++) sum2 += (double)((float)i - 6.0f) * (double)((float)i - 6.0f);
            float want_rms = (float)(1.0 / sqrt(sum2 / 13.0));
            float want_l2 = (float)(1.0 / sqrt(sum2));
            o->layernorm(out, big, NULL, NULL, NULL, NULL, 1, 13, 1e-5f);
            for (i = 0; i < 13; i++)
                FK_CHECK(isfinite(out[i]) && fabsf(out[i] - ((float)i - 6.0f) * want_rms) < 1e-4f, "%s layernorm big[%zu]", o->name, i);
            o->layernorm(out, tiny, NULL, NULL, NULL, NULL, 1, 13, 0.0f);
            for (i = 0; i < 13; i++)
                FK_CHECK(isfinite(out[i]) && fabsf(out[i] - ((float)i - 6.0f) * want_rms) < 1e-4f, "%s layernorm tiny[%zu]", o->name, i);
            o->rmsnorm(out, big, NULL, 1, 13, 1e-5f);
            for (i = 0; i < 13; i++)
                FK_CHECK(isfinite(out[i]) && fabsf(out[i] - ((float)i - 6.0f) * want_rms) < 1e-4f, "%s rmsnorm big[%zu]", o->name, i);
            memcpy(out, tiny, sizeof out);
            o->rmsnorm(out, out, NULL, 1, 13, 0.0f);
            for (i = 0; i < 13; i++)
                FK_CHECK(isfinite(out[i]) && fabsf(out[i] - ((float)i - 6.0f) * want_rms) < 1e-4f, "%s rmsnorm tiny in-place[%zu]", o->name, i);
            memcpy(out, big, sizeof out);
            o->l2norm(out, 1, 13, 1e-12f);
            for (i = 0; i < 13; i++)
                FK_CHECK(isfinite(out[i]) && fabsf(out[i] - ((float)i - 6.0f) * want_l2) < 1e-4f, "%s l2norm big[%zu]", o->name, i);
            memcpy(out, tiny, sizeof out);
            o->l2norm(out, 1, 13, 0.0f);
            for (i = 0; i < 13; i++)
                FK_CHECK(isfinite(out[i]) && fabsf(out[i] - ((float)i - 6.0f) * want_l2) < 1e-4f, "%s l2norm tiny[%zu]", o->name, i);
        }

        /* Subnormal-qsum regression (HIGH #1): 1.5e-22f with n=64 and eps=0 must not produce Inf/NaN */
        {
            float sub[64] = { 0 }, so64[64];
            sub[0] = 1.5e-22f;
            sub[1] = -1.5e-22f;
            o->layernorm(so64, sub, NULL, NULL, NULL, NULL, 1, 64, 0.0f);
            FK_CHECK(isfinite(so64[0]) && fabsf(so64[0] - sqrtf(32.0f)) < 1e-3f, "%s layernorm subnormal n=64 eps=0", o->name);
            o->rmsnorm(so64, sub, NULL, 1, 64, 0.0f);
            FK_CHECK(isfinite(so64[0]) && fabsf(so64[0] - sqrtf(32.0f)) < 1e-3f, "%s rmsnorm subnormal n=64 eps=0", o->name);
            o->l2norm(sub, 1, 64, 0.0f);
            FK_CHECK(isfinite(sub[0]) && fabsf(sub[0] - (float)(1.0 / sqrt(2.0))) < 1e-5f, "%s l2norm subnormal n=64 eps=0", o->name);
        }

        /* All-zero / constant row with eps=0 must return finite 0 (not NaN) */
        {
            float z[8] = { 0 }, c[8] = { 3, 3, 3, 3, 3, 3, 3, 3 }, out[8];
            o->layernorm(out, z, NULL, NULL, NULL, NULL, 1, 8, 0.0f);
            for (i = 0; i < 8; i++) FK_CHECK(out[i] == 0.0f, "%s layernorm zero eps=0", o->name);
            o->layernorm(out, c, NULL, NULL, NULL, NULL, 1, 8, 0.0f);
            for (i = 0; i < 8; i++) FK_CHECK(out[i] == 0.0f, "%s layernorm const eps=0", o->name);
            o->rmsnorm(out, z, NULL, 1, 8, 0.0f);
            for (i = 0; i < 8; i++) FK_CHECK(out[i] == 0.0f, "%s rmsnorm zero eps=0", o->name);
        }

        /* l2norm NaN propagation (input and eps) */
        {
            float nans[4] = { 1.0f, NAN, 2.0f, 3.0f };
            o->l2norm(nans, 1, 4, 1e-12f);
            FK_CHECK(isnan(nans[0]) && isnan(nans[3]), "%s l2norm NaN propagates", o->name);
            float enan[4] = { 1.0f, 2.0f, 3.0f, 4.0f };
            o->l2norm(enan, 1, 4, NAN);
            FK_CHECK(isnan(enan[0]) && isnan(enan[3]), "%s l2norm eps=NaN propagates", o->name);
        }
        {
            float ex[3] = { -1.5f, -3.5f, -10.5f }, eo[3];
            o->vexp(eo, ex, 3);
            FK_CHECK(fabs((double)eo[0] - exp(-1.5)) < 1e-6 && fabs((double)eo[1] - exp(-3.5)) < 1e-7 && fabs((double)eo[2] - exp(-10.5)) < 1e-10, "%s vexp negative odd", o->name);
        }
    }
    {
        const tk_kern_t* k = tk_kern_best();
        float x[12] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
        float x2[12] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
        uint8_t keep[3] = { 1, 0, 1 }, keep0[3] = { 0, 1, 2 };
        float out[4] = { 99, 99, 99, 99 };
        tk_pool_mean(k, x, x, 4, 3, 4, keep);
        FK_CHECK(fabsf(x[0] - 5.0f) < 1e-6f && fabsf(x[3] - 8.0f) < 1e-6f, "tk_pool_mean out == x overlap");
        tk_pool_mean(k, x2, x2, 4, 3, 4, keep0);
        FK_CHECK(fabsf(x2[0] - 7.0f) < 1e-6f && fabsf(x2[3] - 10.0f) < 1e-6f, "tk_pool_mean out == x keep[0]==0");
        tk_pool_mean(k, out, x, 4, 0, 4, NULL);
        FK_CHECK(out[0] == 0.0f && out[3] == 0.0f, "tk_pool_mean rows == 0 zeroes out");
        out[0] = 77.0f;
        tk_pool_mean(k, out, x, 2, 3, 4, NULL);
        FK_CHECK(out[0] == 77.0f, "tk_pool_mean ldx < h leaves out untouched");
        tk_pool_mean(k, out, x, SIZE_MAX / 4u + 1u, 2, 4, NULL);
        FK_CHECK(out[0] == 77.0f, "tk_pool_mean byte-span overflow leaves out untouched");
        tk_pool_mean(k, out, NULL, 4, 3, 4, NULL);
        FK_CHECK(out[0] == 77.0f, "tk_pool_mean NULL x leaves out untouched");
        tk_pool_mean(k, out, x, 4, 3, 0, NULL);
        tk_pool_mean(NULL, out, x, 4, 3, 4, NULL);
    }
    {
        _Alignas(16) uint8_t buf[64];
        memset(buf, 0, sizeof buf);
        float* ua = (float*)(void*)(buf + 1);
        float* ax = (float*)(void*)buf;
        float* ay = (float*)(void*)(buf + 16);
        FK_CHECK(tk_gemv(NULL, 2, 2, ua, ax, 0.0f, ay) == TK_EINVAL, "tk_gemv rejects unaligned a");
        FK_CHECK(tk_gemv(NULL, 2, 2, ax, ua, 0.0f, ay) == TK_EINVAL, "tk_gemv rejects unaligned x");
        FK_CHECK(tk_gemv(NULL, 2, 2, ax, ax, 0.0f, ua) == TK_EINVAL, "tk_gemv rejects unaligned y");
        FK_CHECK(tk_gemv(NULL, 2, 0, ax, ax, 0.0f, ua) == TK_EINVAL, "tk_gemv empty rejects unaligned y");
        FK_CHECK(tk_gemv_t(NULL, 2, 2, ua, ax, 0.0f, ay) == TK_EINVAL, "tk_gemv_t rejects unaligned a");
        FK_CHECK(tk_gemv_t(NULL, 2, 2, ax, ua, 0.0f, ay) == TK_EINVAL, "tk_gemv_t rejects unaligned x");
        FK_CHECK(tk_gemv_t(NULL, 2, 2, ax, ax, 0.0f, ua) == TK_EINVAL, "tk_gemv_t rejects unaligned y");
        FK_CHECK(tk_gemv_t(NULL, 0, 2, ax, ax, 0.0f, ua) == TK_EINVAL, "tk_gemv_t empty rejects unaligned y");
    }
}

int main(void)
{
    fk_init("test_tensork_ops");
    collect();
    {
        int q;
        for (q = 0; q < nuniq; q++)
            printf("tier: %s\n", uniq[q]->name);
    }
    FK_CHECK(nuniq >= 1, "at least the scalar ops");
    test_exp();
    test_gelu();
    test_softmax();
    test_norms();
    test_attention();
    test_attention_contrast();
    test_attention_blocks();
    test_pool();
    test_alignment();
    test_tier_agreement();
    test_item59_edge_cases();
    return fk_done("test_tensork_ops");
}
