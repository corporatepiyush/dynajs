#include "../dyn-tsk.h"
#include "../dyn-lak.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static void tsk_fft_r2(double* re, double* im, size_t n, int inverse)
{
    size_t i, j = 0, len;
    const double pi = 3.14159265358979323846;
    for (i = 1; i < n; i++) {
        size_t bit = n >> 1u;
        for (; j & bit; bit >>= 1u) j ^= bit;
        j ^= bit;
        if (i < j) {
            double tr = re[i]; re[i] = re[j]; re[j] = tr;
            double ti = im[i]; im[i] = im[j]; im[j] = ti;
        }
    }
    for (len = 2; len <= n; len <<= 1u) {
        double ang = (inverse ? 2.0 : -2.0) * pi / (double)len;
        double wlen_r = cos(ang), wlen_i = sin(ang);
        for (i = 0; i < n; i += len) {
            double wr = 1.0, wi = 0.0;
            size_t half = len >> 1u;
            for (j = 0; j < half; j++) {
                double ur = re[i + j], ui = im[i + j];
                double vr = re[i + j + half] * wr - im[i + j + half] * wi;
                double vi = re[i + j + half] * wi + im[i + j + half] * wr;
                re[i + j] = ur + vr;
                im[i + j] = ui + vi;
                re[i + j + half] = ur - vr;
                im[i + j + half] = ui - vi;
                double nwr = wr * wlen_r - wi * wlen_i;
                wi = wr * wlen_i + wi * wlen_r;
                wr = nwr;
            }
        }
    }
    if (inverse) {
        double inv = 1.0 / (double)n;
        for (i = 0; i < n; i++) { re[i] *= inv; im[i] *= inv; }
    }
}

static double norm_ppf(double p)
{
    // Acklam rational inverse normal CDF approximation
    static const double a[6] = {
        -3.969683028665376e+01, 2.209460984245205e+02, -2.759285104469687e+02,
        1.383577518672690e+02, -3.066479806614716e+01, 2.506628277459239e+00
    };
    static const double b[5] = {
        -5.447609879822406e+01, 1.615858368580409e+02, -1.556989798598866e+02,
        6.680131188771972e+01, -1.328068155288572e+01
    };
    static const double c[6] = {
        -7.784894002430293e-03, -3.223964580411365e-01, -2.400758277161838e+00,
        -2.549732539343734e+00, 4.374664141464968e+00, 2.938163982698783e+00
    };
    static const double d[4] = {
        7.784695709041462e-03, 3.224671290700398e-01, 2.445134137142996e+00, 3.754408661907416e+00
    };
    const double plow = 0.02425, phigh = 1.0 - plow;
    double q, r;
    if (p <= 0.0) return -HUGE_VAL;
    if (p >= 1.0) return HUGE_VAL;
    if (p < plow) {
        q = sqrt(-2.0 * log(p));
        return (((((c[0] * q + c[1]) * q + c[2]) * q + c[3]) * q + c[4]) * q + c[5])
            / ((((d[0] * q + d[1]) * q + d[2]) * q + d[3]) * q + 1.0);
    }
    if (p <= phigh) {
        q = p - 0.5;
        r = q * q;
        return (((((a[0] * r + a[1]) * r + a[2]) * r + a[3]) * r + a[4]) * r + a[5]) * q
            / (((((b[0] * r + b[1]) * r + b[2]) * r + b[3]) * r + b[4]) * r + 1.0);
    }
    q = sqrt(-2.0 * log(1.0 - p));
    return -(((((c[0] * q + c[1]) * q + c[2]) * q + c[3]) * q + c[4]) * q + c[5])
        / ((((d[0] * q + d[1]) * q + d[2]) * q + d[3]) * q + 1.0);
}

static double norm_cdf(double z)
{
    return 0.5 * erfc(-z * 0.70710678118654752440);
}

int tsk_acf(size_t n, const double* x, size_t nlags, int adjusted, double alpha,
    double* acf_out, double* ci_lo_out, double* ci_hi_out)
{
    size_t i, k;
    if (n == 0 || !x || !acf_out) return -1;
    if (nlags >= n) nlags = n - 1u;

    double mean = 0.0;
    for (i = 0; i < n; i++) {
        if (!isfinite(x[i])) return -1;
        mean += x[i];
    }
    mean /= (double)n;

    double* z = (double*)malloc(n * sizeof(double));
    if (!z) return -1;
    double c0 = 0.0;
    for (i = 0; i < n; i++) {
        z[i] = x[i] - mean;
        c0 += z[i] * z[i];
    }

    acf_out[0] = 1.0;
    if (c0 == 0.0) {
        for (k = 1; k <= nlags; k++) acf_out[k] = 0.0;
    } else if (n > 256 && nlags > 32) {
        size_t nfft = 1;
        while (nfft < 2u * n) nfft <<= 1u;
        double* re = (double*)calloc(nfft, sizeof(double));
        double* im = (double*)calloc(nfft, sizeof(double));
        if (!re || !im) { free(re); free(im); free(z); return -1; }
        memcpy(re, z, n * sizeof(double));
        tsk_fft_r2(re, im, nfft, 0);
        for (i = 0; i < nfft; i++) {
            re[i] = re[i] * re[i] + im[i] * im[i];
            im[i] = 0.0;
        }
        tsk_fft_r2(re, im, nfft, 1);
        double inv_c0 = 1.0 / c0;
        if (adjusted) {
            double dn = (double)n;
            for (k = 1; k <= nlags; k++)
                acf_out[k] = (re[k] * inv_c0) * (dn / (double)(n - k));
        } else {
            for (k = 1; k <= nlags; k++)
                acf_out[k] = re[k] * inv_c0;
        }
        free(re);
        free(im);
    } else {
        double inv_c0 = 1.0 / c0;
        if (adjusted) {
            double dn = (double)n;
            for (k = 1; k <= nlags; k++) {
                double ck = 0.0;
                for (i = 0; i < n - k; i++) ck += z[i] * z[i + k];
                acf_out[k] = (ck * inv_c0) * (dn / (double)(n - k));
            }
        } else {
            for (k = 1; k <= nlags; k++) {
                double ck = 0.0;
                for (i = 0; i < n - k; i++) ck += z[i] * z[i + k];
                acf_out[k] = ck * inv_c0;
            }
        }
    }
    free(z);

    if (alpha > 0.0 && alpha < 1.0 && ci_lo_out && ci_hi_out) {
        double zcrit = norm_ppf(1.0 - 0.5 * alpha);
        ci_lo_out[0] = 1.0;
        ci_hi_out[0] = 1.0;
        double var_acc = 1.0;
        for (k = 1; k <= nlags; k++) {
            double se = sqrt(var_acc / (double)n);
            double hw = zcrit * se;
            ci_lo_out[k] = acf_out[k] - hw;
            ci_hi_out[k] = acf_out[k] + hw;
            var_acc += 2.0 * acf_out[k] * acf_out[k];
        }
    }
    return 0;
}

int tsk_pacf(size_t n, const double* x, size_t nlags, double* pacf_out)
{
    size_t k, j;
    if (n < 2 || !x || !pacf_out) return -1;
    if (nlags >= n) nlags = n - 1u;

    double* r = (double*)malloc((nlags + 1u) * sizeof(double));
    double* phi = (double*)calloc(nlags + 1u, sizeof(double));
    double* phi_prev = (double*)calloc(nlags + 1u, sizeof(double));
    if (!r || !phi || !phi_prev) { free(r); free(phi); free(phi_prev); return -1; }

    if (tsk_acf(n, x, nlags, 1, 0.0, r, NULL, NULL) < 0) {
        free(r); free(phi); free(phi_prev);
        return -1;
    }

    pacf_out[0] = 1.0;
    double v = 1.0;
    for (k = 1; k <= nlags; k++) {
        double num = r[k];
        for (j = 1; j < k; j++) num -= phi_prev[j] * r[k - j];
        double a_kk = (fabs(v) > 1e-15) ? (num / v) : 0.0;
        if (a_kk > 0.999999999) a_kk = 0.999999999;
        if (a_kk < -0.999999999) a_kk = -0.999999999;
        phi[k] = a_kk;
        for (j = 1; j < k; j++)
            phi[j] = phi_prev[j] - a_kk * phi_prev[k - j];
        v *= (1.0 - a_kk * a_kk);
        pacf_out[k] = a_kk;
        memcpy(phi_prev, phi, (k + 1u) * sizeof(double));
    }

    free(r); free(phi); free(phi_prev);
    return 0;
}

static size_t next_odd_ge(size_t v)
{
    return (v & 1u) ? v : (v + 1u);
}

static void stl_loess_pt(size_t n, const double* y, const double* rw, double x_target,
    size_t left, size_t right, double max_dist, int deg, double* y_fit, int* ok_out)
{
    size_t j;
    double h1 = x_target - (double)left;
    (void)n;
    double h9 = (double)right - x_target;
    double h = (h1 > h9) ? h1 : h9;
    if (max_dist > h) h = max_dist;
    if (h <= 0.0) { *ok_out = 0; return; }
    double r = h;
    double a = 0.0, b = 0.0, c = 0.0;
    double sw = 0.0;

    for (j = left; j <= right; j++) {
        if (isnan(y[j])) continue;
        double u = fabs((double)j - x_target) / r;
        if (u >= 1.0) continue;
        double t = 1.0 - u * u * u;
        double w = t * t * t * (rw ? rw[j] : 1.0);
        if (w <= 0.0) continue;
        double dx = (double)j - x_target;
        sw += w;
        a += w;
        b += w * dx;
        c += w * dx * dx;
    }
    if (sw <= 1e-18) { *ok_out = 0; return; }

    double y0 = 0.0, y1 = 0.0;
    for (j = left; j <= right; j++) {
        if (isnan(y[j])) continue;
        double u = fabs((double)j - x_target) / r;
        if (u >= 1.0) continue;
        double t = 1.0 - u * u * u;
        double w = t * t * t * (rw ? rw[j] : 1.0);
        if (w <= 0.0) continue;
        double dx = (double)j - x_target;
        y0 += w * y[j];
        y1 += w * dx * y[j];
    }

    if (deg == 1) {
        double det = a * c - b * b;
        if (fabs(det) > 1e-14 * a * a) {
            *y_fit = (c * y0 - b * y1) / det;
            *ok_out = 1;
            return;
        }
    }
    *y_fit = y0 / a;
    *ok_out = 1;
}

static void stl_ess(size_t n, const double* y, const double* rw, size_t len_s, int deg, size_t jump, double* ys)
{
    size_t i, newnj;
    if (n < 2) {
        if (n == 1) ys[0] = y[0];
        return;
    }
    if (jump == 0) jump = 1;
    newnj = (len_s < n) ? len_s : n;
    size_t half = len_s / 2u;
    size_t nleft, nright;

    for (i = 0; i < n; i += jump) {
        double max_dist = 0.0;
        if (len_s >= n) {
            nleft = 0;
            nright = n - 1u;
            max_dist = (double)(len_s - 1u) * 0.5;
        } else {
            if (i < half) {
                nleft = 0;
                nright = newnj - 1u;
            } else if (i + half >= n) {
                nright = n - 1u;
                nleft = n - newnj;
            } else {
                nleft = i - half;
                nright = i + half;
            }
        }
        int ok = 0;
        double yf = 0.0;
        stl_loess_pt(n, y, rw, (double)i, nleft, nright, max_dist, deg, &yf, &ok);
        ys[i] = ok ? yf : y[i];
    }
    if (jump > 1) {
        for (i = 0; i + jump < n; i += jump) {
            size_t k;
            double delta = (ys[i + jump] - ys[i]) / (double)jump;
            for (k = 1; k < jump; k++) ys[i + k] = ys[i] + delta * (double)k;
        }
        size_t last = ((n - 1u) / jump) * jump;
        if (last < n - 1u) {
            int ok = 0;
            double yf = 0.0;
            nleft = (n > newnj) ? (n - newnj) : 0u;
            stl_loess_pt(n, y, rw, (double)(n - 1u), nleft, n - 1u,
                (len_s >= n) ? ((double)(len_s - 1u) * 0.5) : 0.0, deg, &yf, &ok);
            ys[n - 1u] = ok ? yf : y[n - 1u];
            double delta = (ys[n - 1u] - ys[last]) / (double)(n - 1u - last);
            for (i = 1; last + i < n - 1u; i++) ys[last + i] = ys[last] + delta * (double)i;
        }
    }
}

static void stl_ma(size_t n, const double* x, size_t len, double* out)
{
    size_t i;
    double sum = 0.0;
    for (i = 0; i < len && i < n; i++) sum += x[i];
    if (n < len) return;
    out[0] = sum / (double)len;
    for (i = len; i < n; i++) {
        sum += x[i] - x[i - len];
        out[i - len + 1u] = sum / (double)len;
    }
}

static void stl_fts(size_t n, size_t np, size_t nl, int nl_deg, size_t nl_jump, const double* x,
    double* work1, double* work2, double* out)
{
    size_t len1 = n - np + 1u;
    size_t len2 = len1 - np + 1u;
    size_t len3 = len2 - 3u + 1u;
    stl_ma(n, x, np, work1);
    stl_ma(len1, work1, np, work2);
    stl_ma(len2, work2, 3u, work1);
    stl_ess(len3, work1, NULL, nl, nl_deg, nl_jump, out);
}

static void stl_ss_smooth(size_t n, size_t np, size_t ns, int ns_deg, size_t ns_jump,
    const double* y, const double* rw, double* sc, double* sub, double* sub_rw, double* sub_out)
{
    size_t q, i;
    for (q = 0; q < np; q++) {
        size_t len_q = (n - 1u - q) / np + 1u;
        for (i = 0; i < len_q; i++) {
            sub[i] = y[q + i * np];
            sub_rw[i] = rw[q + i * np];
        }
        stl_ess(len_q, sub, sub_rw, ns, ns_deg, ns_jump, sub_out + 1u);

        // Extrapolate 1 point on the left (-1) and 1 on the right (len_q) matching Cleveland 1990 c_ss
        size_t nl = (ns < len_q) ? ns : len_q;
        int ok = 0;
        double v_left = sub_out[1], v_right = sub_out[len_q];
        stl_loess_pt(len_q, sub, sub_rw, -1.0, 0, nl - 1u, (double)ns * 0.5, ns_deg, &v_left, &ok);
        sub_out[0] = ok ? v_left : sub_out[1];
        ok = 0;
        stl_loess_pt(len_q, sub, sub_rw, (double)len_q, len_q - nl, len_q - 1u, (double)ns * 0.5, ns_deg, &v_right, &ok);
        sub_out[len_q + 1u] = ok ? v_right : sub_out[len_q];

        for (i = 0; i < len_q + 2u; i++) {
            sc[q + i * np] = sub_out[i];
        }
    }
}

static int cmp_dbl(const void* a, const void* b)
{
    double va = *(const double*)a, vb = *(const double*)b;
    return (va > vb) - (va < vb);
}

int tsk_stl(size_t n, const double* x, size_t period,
    size_t ns, size_t nt, size_t nl,
    int ns_deg, int nt_deg, int nl_deg,
    size_t ns_jump, size_t nt_jump, size_t nl_jump,
    size_t inner_iter, size_t outer_iter,
    tsk_stl_res_t* out)
{
    size_t i, outer, inner;
    if (n < 2u * period || period < 2 || !x || !out) return -1;
    memset(out, 0, sizeof *out);

    if (ns == 0) ns = 7;
    if (ns < 3) ns = 3;
    ns = next_odd_ge(ns);
    if (nl == 0) nl = next_odd_ge(period);
    else nl = next_odd_ge(nl);
    if (nt == 0) {
        double denom = 1.0 - 1.5 / (double)ns;
        size_t nt_est = (size_t)ceil((1.5 * (double)period) / (denom > 0.1 ? denom : 0.1));
        nt = next_odd_ge(nt_est);
    } else {
        nt = next_odd_ge(nt);
    }
    if (ns_jump == 0) ns_jump = (size_t)ceil((double)ns / 10.0);
    if (nt_jump == 0) nt_jump = (size_t)ceil((double)nt / 10.0);
    if (nl_jump == 0) nl_jump = (size_t)ceil((double)nl / 10.0);
    if (inner_iter == 0) inner_iter = (outer_iter > 0) ? 1u : 2u;

    if (period > SIZE_MAX / 4u || n > SIZE_MAX - 2u * period) return -1;
    size_t ext_len = n + 2u * period;
    if (ext_len > SIZE_MAX / sizeof(double)) return -1;
    size_t max_sub = (n / period) + 4u;
    if (max_sub > SIZE_MAX / sizeof(double)) return -1;
    double* seasonal = (double*)calloc(n, sizeof(double));
    double* trend = (double*)calloc(n, sizeof(double));
    double* resid = (double*)calloc(n, sizeof(double));
    double* weights = (double*)calloc(n, sizeof(double));
    double* detrend = (double*)calloc(n, sizeof(double));
    double* rw_eff = (double*)calloc(n, sizeof(double));
    double* sc = (double*)calloc(ext_len, sizeof(double));
    double* fts_out = (double*)calloc(n, sizeof(double));
    double* work1 = (double*)calloc(ext_len, sizeof(double));
    double* work2 = (double*)calloc(ext_len, sizeof(double));
    double* sub = (double*)calloc(max_sub, sizeof(double));
    double* sub_rw = (double*)calloc(max_sub, sizeof(double));
    double* sub_out = (double*)calloc(max_sub, sizeof(double));
    double* abs_r = (double*)calloc(n, sizeof(double));

    if (!seasonal || !trend || !resid || !weights || !detrend || !rw_eff
        || !sc || !fts_out || !work1 || !work2 || !sub || !sub_rw || !sub_out || !abs_r) {
        free(seasonal); free(trend); free(resid); free(weights); free(detrend); free(rw_eff);
        free(sc); free(fts_out); free(work1); free(work2); free(sub); free(sub_rw); free(sub_out); free(abs_r);
        return -1;
    }

    for (i = 0; i < n; i++) {
        weights[i] = isnan(x[i]) ? 0.0 : 1.0;
        rw_eff[i] = weights[i];
    }

    for (outer = 0; outer <= outer_iter; outer++) {
        for (inner = 0; inner < inner_iter; inner++) {
            for (i = 0; i < n; i++)
                detrend[i] = isnan(x[i]) ? (double)NAN : (x[i] - trend[i]);
            stl_ss_smooth(n, period, ns, ns_deg, ns_jump, detrend, rw_eff, sc, sub, sub_rw, sub_out);
            stl_fts(ext_len, period, nl, nl_deg, nl_jump, sc, work1, work2, fts_out);
            for (i = 0; i < n; i++) {
                double sv = sc[period + i] - fts_out[i];
                seasonal[i] = sv;
                work1[i] = isnan(x[i]) ? (double)NAN : (x[i] - sv);
            }
            stl_ess(n, work1, rw_eff, nt, nt_deg, nt_jump, trend);
        }
        if (outer < outer_iter) {
            size_t valid_r = 0;
            for (i = 0; i < n; i++) {
                if (!isnan(x[i])) {
                    double r = fabs(x[i] - seasonal[i] - trend[i]);
                    abs_r[valid_r++] = r;
                }
            }
            if (valid_r == 0) break;
            qsort(abs_r, valid_r, sizeof(double), cmp_dbl);
            double med = (valid_r & 1u) ? abs_r[valid_r / 2u]
                : (0.5 * (abs_r[valid_r / 2u - 1u] + abs_r[valid_r / 2u]));
            double h = 6.0 * med;
            if (h <= 1e-12) {
                for (i = 0; i < n; i++) {
                    if (isnan(x[i])) { weights[i] = 0.0; rw_eff[i] = 0.0; continue; }
                    double r = fabs(x[i] - seasonal[i] - trend[i]);
                    double wv = (r <= 1e-12) ? 1.0 : 0.0;
                    weights[i] = wv;
                    rw_eff[i] = wv;
                }
            } else {
                double inv_h = 1.0 / h;
                for (i = 0; i < n; i++) {
                    if (isnan(x[i])) { weights[i] = 0.0; rw_eff[i] = 0.0; continue; }
                    double u = fabs(x[i] - seasonal[i] - trend[i]) * inv_h;
                    double wv = 0.0;
                    if (u < 1.0) { double t = 1.0 - u * u; wv = t * t; }
                    weights[i] = wv;
                    rw_eff[i] = wv;
                }
            }
        }
    }

    for (i = 0; i < n; i++)
        resid[i] = isnan(x[i]) ? (double)NAN : (x[i] - seasonal[i] - trend[i]);

    free(detrend); free(rw_eff); free(sc); free(fts_out); free(work1); free(work2);
    free(sub); free(sub_rw); free(sub_out); free(abs_r);

    out->seasonal = seasonal;
    out->trend = trend;
    out->resid = resid;
    out->weights = weights;
    out->n = n;
    return 0;
}

void tsk_stl_free(tsk_stl_res_t* res)
{
    if (!res) return;
    free(res->seasonal);
    free(res->trend);
    free(res->resid);
    free(res->weights);
    memset(res, 0, sizeof *res);
}

static void mackinnon_crit(int reg, size_t nobs, double* c1, double* c5, double* c10)
{
    // MacKinnon (1994/2010) response surface coefficients [beta_inf, beta_1, beta_2] for N=1
    static const double tab[4][3][3] = {
        { { -2.56574, -2.2358, -3.627 }, { -1.94100, -0.2686, -3.365 }, { -1.61682,  0.2656, -2.714 } },
        { { -3.43035, -6.5393, -16.786 }, { -2.86154, -2.8903, -4.234 }, { -2.56677, -1.5384, -2.809 } },
        { { -3.95877, -9.0531, -28.428 }, { -3.41049, -4.3904, -9.036 }, { -3.12705, -2.5856, -3.925 } },
        { { -4.37113, -11.5882, -35.819 }, { -3.83281, -5.9057, -12.490 }, { -3.55326, -3.6596, -5.293 } }
    };
    double inv_t = 1.0 / (double)nobs;
    double inv_t2 = inv_t * inv_t;
    int r = (reg >= 0 && reg <= 3) ? reg : 1;
    *c1  = tab[r][0][0] + tab[r][0][1] * inv_t + tab[r][0][2] * inv_t2;
    *c5  = tab[r][1][0] + tab[r][1][1] * inv_t + tab[r][1][2] * inv_t2;
    *c10 = tab[r][2][0] + tab[r][2][1] * inv_t + tab[r][2][2] * inv_t2;
}

static double mackinnon_pval(double stat, int reg, size_t nobs)
{
    // MacKinnon (2010) small-and-large sample probit response surface (matches statsmodels mackinnonp)
    static const double tau_star[4] = { -1.04, -1.61, -2.89, -3.21 };
    static const double tau_max[4] = { 2.74, 0.70, 0.70, 0.70 };
    static const double tau_min[4] = { -19.04, -18.83, -16.18, -17.17 };
    static const double small_c[4][4] = {
        { 0.6344, 1.2378, 0.032496, 0.0 },
        { 2.1659, 1.4412, 0.038269, 0.0 },
        { 3.2512, 1.6047, 0.049588, 0.0 },
        { 4.0003, 1.6580, 0.048288, 0.0 }
    };
    static const double large_c[4][3] = {
        { 0.4797, 0.93557, -0.06999 },
        { 1.7339, 0.93202, -0.12745 },
        { 2.5261, 0.61654, -0.37956 },
        { 3.0778, 0.49291, -0.38689 }
    };
    (void)nobs;
    int r = (reg >= 0 && reg <= 3) ? reg : 1;
    if (stat <= tau_min[r]) return 0.0;
    if (stat >= tau_max[r]) return 1.0;
    double z;
    if (stat <= tau_star[r]) {
        z = small_c[r][0] + small_c[r][1] * stat + small_c[r][2] * stat * stat;
    } else {
        z = large_c[r][0] + large_c[r][1] * stat + large_c[r][2] * stat * stat;
    }
    return norm_cdf(z);
}

static int adf_fit_ols(size_t T, size_t n_lags, int reg, size_t sample_start,
    const double* y, const double* dy,
    double* X_buf, double* Q_buf, double* R_buf, double* rhs_buf, double* beta_buf, double* R_inv_col,
    double* tstat_out, double* aic_out, double* bic_out, double* last_tstat_out)
{
    size_t i, j;
    size_t k_det = (reg == TSK_ADF_N) ? 0u : (reg == TSK_ADF_C ? 1u : (reg == TSK_ADF_CT ? 2u : 3u));
    size_t k = 1u + n_lags + k_det;
    if (T <= k + 1u) return -1;

    for (i = 0; i < T; i++) {
        size_t t = sample_start + i;
        size_t col = 0;
        rhs_buf[i] = dy[t - 1u];
        X_buf[i * k + col] = y[t - 1u];
        col++;
        for (j = 1; j <= n_lags; j++) {
            X_buf[i * k + col] = dy[t - 1u - j];
            col++;
        }
        if (k_det >= 1u) {
            X_buf[i * k + col] = 1.0;
            col++;
        }
        if (k_det >= 2u) {
            double tr = (double)(i + 1u);
            X_buf[i * k + col] = tr;
            col++;
        }
        if (k_det >= 3u) {
            double tr = (double)(i + 1u);
            X_buf[i * k + col] = tr * tr;
        }
    }

    if (lak_qr_f64(T, k, X_buf, 0, Q_buf, R_buf) != LAK_OK) return -1;

    // beta = R^{-1} * (Q^T * y)
    for (j = 0; j < k; j++) {
        double s = 0.0;
        for (i = 0; i < T; i++) s += Q_buf[i * k + j] * rhs_buf[i];
        R_inv_col[j] = s;
    }
    if (lak_solve_tri_f64(k, 1u, R_buf, 0, 0, 0, R_inv_col, beta_buf) != LAK_OK) return -1;

    double ssr = 0.0;
    for (i = 0; i < T; i++) {
        double yhat = 0.0;
        for (j = 0; j < k; j++) yhat += X_buf[i * k + j] * beta_buf[j];
        double r = rhs_buf[i] - yhat;
        ssr += r * r;
    }
    double sigma2 = ssr / (double)(T - k);

    // Column 0 of R^{-1}: solve R c = e_0 (for se(beta[0])) -> covariance (X^T X)^{-1} = R^{-1} R^{-T}
    // Note (R^{-1} R^{-T})[0,0] = || row 0 of R^{-1} ||^2; equivalently solve R^T u = e_0 then R v = u!
    double* u_tmp = R_inv_col;
    double* e0 = Q_buf;
    memset(e0, 0, k * sizeof(double));
    e0[0] = 1.0;
    if (lak_solve_tri_f64(k, 1u, R_buf, 0, 0, 1, e0, u_tmp) != LAK_OK) return -1;
    double xt_inv_00 = 0.0;
    for (j = 0; j < k; j++) xt_inv_00 += u_tmp[j] * u_tmp[j];
    double se0 = sqrt(fmax(sigma2 * xt_inv_00, 1e-30));
    *tstat_out = beta_buf[0] / se0;

    if (n_lags > 0 && last_tstat_out) {
        memset(e0, 0, k * sizeof(double));
        e0[n_lags] = 1.0;
        if (lak_solve_tri_f64(k, 1u, R_buf, 0, 0, 1, e0, u_tmp) == LAK_OK) {
            double xt_inv_ll = 0.0;
            for (j = 0; j < k; j++) xt_inv_ll += u_tmp[j] * u_tmp[j];
            double sell = sqrt(fmax(sigma2 * xt_inv_ll, 1e-30));
            *last_tstat_out = fabs(beta_buf[n_lags] / sell);
        } else {
            *last_tstat_out = 0.0;
        }
    }

    double ll_part = (double)T * log(fmax(ssr / (double)T, 1e-300));
    *aic_out = ll_part + 2.0 * (double)k;
    *bic_out = ll_part + log((double)T) * (double)k;
    return 0;
}

int tsk_adfuller(size_t n, const double* x, size_t maxlag, int reg, int autolag, tsk_adf_res_t* out)
{
    size_t i;
    if (n < 6 || !x || !out) return -1;
    memset(out, 0, sizeof *out);
    for (i = 0; i < n; i++)
        if (!isfinite(x[i])) return -1;

    if (maxlag == SIZE_MAX) {
        maxlag = (size_t)floor(12.0 * pow((double)n / 100.0, 0.25));
    }
    if (maxlag + 5u >= n) maxlag = (n > 5u) ? (n - 5u) : 0u;

    size_t n_diff = n - 1u;
    size_t T_comm = n_diff - maxlag;
    size_t k_max = 1u + maxlag + 3u;
    if (T_comm <= k_max + 1u) return -1;
    if (n_diff > SIZE_MAX / k_max || k_max > SIZE_MAX / k_max) return -1;
    size_t tk_len = n_diff * k_max;
    size_t kk_len = k_max * k_max;

    double* dy = (double*)malloc(n_diff * sizeof(double));
    double* X_buf = (double*)malloc(tk_len * sizeof(double));
    double* Q_buf = (double*)malloc(tk_len * sizeof(double));
    double* R_buf = (double*)malloc(kk_len * sizeof(double));
    double* rhs_buf = (double*)malloc(n_diff * sizeof(double));
    double* beta_buf = (double*)malloc(k_max * sizeof(double));
    double* tmp_buf = (double*)malloc(k_max * sizeof(double));
    if (!dy || !X_buf || !Q_buf || !R_buf || !rhs_buf || !beta_buf || !tmp_buf) {
        free(dy); free(X_buf); free(Q_buf); free(R_buf); free(rhs_buf); free(beta_buf); free(tmp_buf);
        return -1;
    }
    for (i = 0; i < n_diff; i++) dy[i] = x[i + 1u] - x[i];

    size_t used_lag = maxlag;
    double best_ic = HUGE_VAL, best_stat = 0.0;

    if (autolag == TSK_AUTOLAG_NONE) {
        double aic = 0.0, bic = 0.0;
        if (adf_fit_ols(T_comm, used_lag, reg, maxlag + 1u, x, dy,
                X_buf, Q_buf, R_buf, rhs_buf, beta_buf, tmp_buf, &best_stat, &aic, &bic, NULL) < 0) {
            free(dy); free(X_buf); free(Q_buf); free(R_buf); free(rhs_buf); free(beta_buf); free(tmp_buf);
            return -1;
        }
        best_ic = aic;
    } else if (autolag == TSK_AUTOLAG_TSTAT) {
        used_lag = 0;
        for (i = maxlag + 1u; i-- > 1u;) {
            double st = 0.0, aic = 0.0, bic = 0.0, lt = 0.0;
            if (adf_fit_ols(T_comm, i, reg, maxlag + 1u, x, dy,
                    X_buf, Q_buf, R_buf, rhs_buf, beta_buf, tmp_buf, &st, &aic, &bic, &lt) == 0 && lt >= 1.6448536) {
                used_lag = i;
                best_ic = lt;
                break;
            }
        }
        size_t T_fin = n_diff - used_lag;
        double aic = 0.0, bic = 0.0;
        if (adf_fit_ols(T_fin, used_lag, reg, used_lag + 1u, x, dy,
                X_buf, Q_buf, R_buf, rhs_buf, beta_buf, tmp_buf, &best_stat, &aic, &bic, NULL) < 0) {
            free(dy); free(X_buf); free(Q_buf); free(R_buf); free(rhs_buf); free(beta_buf); free(tmp_buf);
            return -1;
        }
        out->nobs = T_fin;
    } else {
        for (i = 0; i <= maxlag; i++) {
            double st = 0.0, aic = 0.0, bic = 0.0;
            if (adf_fit_ols(T_comm, i, reg, maxlag + 1u, x, dy,
                    X_buf, Q_buf, R_buf, rhs_buf, beta_buf, tmp_buf, &st, &aic, &bic, NULL) == 0) {
                double ic = (autolag == TSK_AUTOLAG_BIC) ? bic : aic;
                if (ic < best_ic) {
                    best_ic = ic;
                    used_lag = i;
                }
            }
        }
        // Re-estimate on full sample length N - 1 - used_lag (exact statsmodels convention)
        size_t T_fin = n_diff - used_lag;
        double aic = 0.0, bic = 0.0;
        if (adf_fit_ols(T_fin, used_lag, reg, used_lag + 1u, x, dy,
                X_buf, Q_buf, R_buf, rhs_buf, beta_buf, tmp_buf, &best_stat, &aic, &bic, NULL) < 0) {
            free(dy); free(X_buf); free(Q_buf); free(R_buf); free(rhs_buf); free(beta_buf); free(tmp_buf);
            return -1;
        }
        best_ic = (autolag == TSK_AUTOLAG_BIC) ? bic : aic;
        out->nobs = T_fin;
    }

    if (out->nobs == 0) out->nobs = T_comm;
    out->statistic = best_stat;
    out->usedlag = used_lag;
    out->icbest = best_ic;
    mackinnon_crit(reg, out->nobs, &out->crit_1, &out->crit_5, &out->crit_10);
    out->pvalue = mackinnon_pval(best_stat, reg, out->nobs);

    free(dy); free(X_buf); free(Q_buf); free(R_buf); free(rhs_buf); free(beta_buf); free(tmp_buf);
    return 0;
}

int tsk_kf_predict(size_t dx, const double* F, const double* Q, const double* B, size_t du, const double* u,
    double* x, double* P, double* ws)
{
    size_t i, j, k;
    double *x_new = ws, *FP = ws + dx, *P_new = FP + dx * dx;
    if (dx == 0 || !F || !Q || !x || !P || !ws) return -1;

    for (i = 0; i < dx; i++) {
        double s = 0.0;
        for (j = 0; j < dx; j++) s += F[i * dx + j] * x[j];
        if (B && u && du > 0)
            for (k = 0; k < du; k++) s += B[i * du + k] * u[k];
        x_new[i] = s;
    }
    memcpy(x, x_new, dx * sizeof(double));

    for (i = 0; i < dx; i++) {
        for (j = 0; j < dx; j++) {
            double s = 0.0;
            for (k = 0; k < dx; k++) s += F[i * dx + k] * P[k * dx + j];
            FP[i * dx + j] = s;
        }
    }
    for (i = 0; i < dx; i++) {
        for (j = i; j < dx; j++) {
            double s = Q[i * dx + j];
            for (k = 0; k < dx; k++) s += FP[i * dx + k] * F[j * dx + k];
            P_new[i * dx + j] = s;
            P_new[j * dx + i] = s;
        }
    }
    memcpy(P, P_new, dx * dx * sizeof(double));
    return 0;
}

int tsk_kf_update(size_t dx, size_t dz, const double* H, const double* R, const double* z,
    double* x, double* P, double* ll_inc_out, double* ws)
{
    size_t i, j, k, m = 0;
    if (ll_inc_out) *ll_inc_out = 0.0;
    if (dx == 0 || dz == 0 || !H || !R || !x || !P || !ws) return -1;
    if (!z) return 0;

    // Collect non-NaN measurement indices so partial missing observations work seamlessly.
    size_t* keep = (size_t*)malloc(dz * sizeof(size_t));
    if (!keep) return -1;
    for (i = 0; i < dz; i++)
        if (!isnan(z[i])) keep[m++] = i;
    if (m == 0) { free(keep); return 0; }

    double* H_sub = ws;
    double* R_sub = H_sub + m * dx;
    double* y_inn = R_sub + m * m;
    double* PHt = y_inn + m;
    double* S = PHt + dx * m;
    double* S_inv = S + m * m;
    double* K = S_inv + m * m;
    double* I_KH = K + dx * m;
    double* I_KH_P = I_KH + dx * dx;
    double* P_new = I_KH_P + dx * dx;
    double* KR = P_new + dx * dx;
    double* S_inv_y = KR + dx * m;

    for (i = 0; i < m; i++) {
        size_t zi = keep[i];
        double hx = 0.0;
        for (j = 0; j < dx; j++) {
            H_sub[i * dx + j] = H[zi * dx + j];
            hx += H[zi * dx + j] * x[j];
        }
        y_inn[i] = z[zi] - hx;
        for (j = 0; j < m; j++)
            R_sub[i * m + j] = R[zi * dz + keep[j]];
    }
    free(keep);

    for (i = 0; i < dx; i++) {
        for (j = 0; j < m; j++) {
            double s = 0.0;
            for (k = 0; k < dx; k++) s += P[i * dx + k] * H_sub[j * dx + k];
            PHt[i * m + j] = s;
        }
    }
    for (i = 0; i < m; i++) {
        for (j = i; j < m; j++) {
            double s = R_sub[i * m + j];
            for (k = 0; k < dx; k++) s += H_sub[i * dx + k] * PHt[k * m + j];
            S[i * m + j] = s;
            S[j * m + i] = s;
        }
    }
    int sign_s = 0;
    double logabsdet = 0.0;
    if (lak_det_f64(m, S, &sign_s, &logabsdet, NULL) != LAK_OK || sign_s <= 0) return -1;
    if (lak_inv_f64(m, S, S_inv) != LAK_OK) return -1;

    for (i = 0; i < m; i++) {
        double s = 0.0;
        for (j = 0; j < m; j++) s += S_inv[i * m + j] * y_inn[j];
        S_inv_y[i] = s;
    }
    if (ll_inc_out) {
        double quad = 0.0;
        for (i = 0; i < m; i++) quad += y_inn[i] * S_inv_y[i];
        const double log2pi = 1.83787706640934548356;
        *ll_inc_out = -0.5 * ((double)m * log2pi + logabsdet + quad);
    }

    for (i = 0; i < dx; i++) {
        for (j = 0; j < m; j++) {
            double s = 0.0;
            for (k = 0; k < m; k++) s += PHt[i * m + k] * S_inv[k * m + j];
            K[i * m + j] = s;
        }
    }
    for (i = 0; i < dx; i++) {
        for (j = 0; j < m; j++) x[i] += K[i * m + j] * y_inn[j];
    }

    // Joseph form covariance update: P = (I - KH) P (I - KH)^T + K R K^T
    for (i = 0; i < dx; i++) {
        for (j = 0; j < dx; j++) {
            double s = (i == j) ? 1.0 : 0.0;
            for (k = 0; k < m; k++) s -= K[i * m + k] * H_sub[k * dx + j];
            I_KH[i * dx + j] = s;
        }
    }
    for (i = 0; i < dx; i++) {
        for (j = 0; j < dx; j++) {
            double s = 0.0;
            for (k = 0; k < dx; k++) s += I_KH[i * dx + k] * P[k * dx + j];
            I_KH_P[i * dx + j] = s;
        }
    }
    for (i = 0; i < dx; i++) {
        for (j = 0; j < m; j++) {
            double s = 0.0;
            for (k = 0; k < m; k++) s += K[i * m + k] * R_sub[k * m + j];
            KR[i * m + j] = s;
        }
    }
    for (i = 0; i < dx; i++) {
        for (j = i; j < dx; j++) {
            double s = 0.0;
            for (k = 0; k < dx; k++) s += I_KH_P[i * dx + k] * I_KH[j * dx + k];
            for (k = 0; k < m; k++) s += KR[i * m + k] * K[j * m + k];
            P_new[i * dx + j] = s;
            P_new[j * dx + i] = s;
        }
    }
    memcpy(P, P_new, dx * dx * sizeof(double));
    return 0;
}

int tsk_kf_rts_smooth(size_t T, size_t dx, const double* F,
    const double* x_filt, const double* P_filt, const double* x_pred, const double* P_pred,
    double* x_smooth_out, double* P_smooth_out)
{
    size_t i, j, k;
    if (T == 0 || dx == 0 || !F || !x_filt || !P_filt || !x_pred || !P_pred || !x_smooth_out || !P_smooth_out)
        return -1;

    memcpy(x_smooth_out, x_filt, T * dx * sizeof(double));
    memcpy(P_smooth_out, P_filt, T * dx * dx * sizeof(double));
    if (T == 1) return 0;

    if (dx > SIZE_MAX / dx) return -1;
    size_t dxdx = dx * dx;
    if (dxdx > (SIZE_MAX - dx) / 4u) return -1;
    size_t ws_len = 4u * dxdx + dx;
    double* ws = (double*)malloc(ws_len * sizeof(double));
    if (!ws) return -1;
    double* P_inv = ws;
    double* C = P_inv + dxdx;
    double* dP = C + dxdx;
    double* CdP = dP + dxdx;
    double* dx_v = CdP + dxdx;

    for (size_t t = T - 1u; t-- > 0;) {
        const double* P_fk = P_filt + t * dxdx;
        const double* P_pk = P_pred + (t + 1u) * dxdx;
        const double* x_pk = x_pred + (t + 1u) * dx;
        const double* x_sk1 = x_smooth_out + (t + 1u) * dx;
        const double* P_sk1 = P_smooth_out + (t + 1u) * dxdx;
        double* x_sk = x_smooth_out + t * dx;
        double* P_sk = P_smooth_out + t * dxdx;

        if (lak_inv_f64(dx, P_pk, P_inv) != LAK_OK) {
            free(ws);
            return -1;
        }
        // C = P_{k|k} F^T P_{k+1|k}^{-1} -> stored in CdP briefly then C
        for (i = 0; i < dx; i++) {
            for (j = 0; j < dx; j++) {
                double s = 0.0;
                for (k = 0; k < dx; k++) s += P_fk[i * dx + k] * F[j * dx + k];
                CdP[i * dx + j] = s;
            }
        }
        for (i = 0; i < dx; i++) {
            for (j = 0; j < dx; j++) {
                double s = 0.0;
                for (k = 0; k < dx; k++) s += CdP[i * dx + k] * P_inv[k * dx + j];
                C[i * dx + j] = s;
            }
        }

        for (i = 0; i < dx; i++) dx_v[i] = x_sk1[i] - x_pk[i];
        for (i = 0; i < dx; i++) {
            double s = x_sk[i];
            for (j = 0; j < dx; j++) s += C[i * dx + j] * dx_v[j];
            x_sk[i] = s;
        }

        for (i = 0; i < dxdx; i++) dP[i] = P_sk1[i] - P_pk[i];
        for (i = 0; i < dx; i++) {
            for (j = 0; j < dx; j++) {
                double s = 0.0;
                for (k = 0; k < dx; k++) s += C[i * dx + k] * dP[k * dx + j];
                CdP[i * dx + j] = s;
            }
        }
        for (i = 0; i < dx; i++) {
            for (j = i; j < dx; j++) {
                double s = P_sk[i * dx + j];
                for (k = 0; k < dx; k++) s += CdP[i * dx + k] * C[j * dx + k];
                P_sk[i * dx + j] = s;
                P_sk[j * dx + i] = s;
            }
        }
    }

    free(ws);
    return 0;
}
