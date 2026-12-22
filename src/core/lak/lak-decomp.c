#include "../dyn-lak.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static int lak_has_nonfinite(const double* a, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (!isfinite(a[i]))
            return 1;
    return 0;
}

int lak_lu_f64(size_t m, size_t n, const double* a, double* L_out, double* U_out, int32_t* piv_out, int* sign_out)
{
    size_t k_lim = m < n ? m : n;
    double* w = NULL;
    int32_t* perm = NULL;
    int sign = 1;
    size_t i, j, k;
    if ((m && n && (!a || m > SIZE_MAX / n)) || (m > (size_t)INT32_MAX))
        return LAK_EINVAL;
    if (m && n) {
        size_t mn = m * n;
        if (mn > SIZE_MAX / sizeof(double))
            return LAK_ENOMEM;
        w = (double*)malloc(mn * sizeof(double));
        if (!w)
            return LAK_ENOMEM;
        memcpy(w, a, mn * sizeof(double));
    } else {
        k_lim = 0;
    }
    if (m) {
        perm = (int32_t*)malloc(m * sizeof(int32_t));
        if (!perm) {
            free(w);
            return LAK_ENOMEM;
        }
        for (i = 0; i < m; i++)
            perm[i] = (int32_t)i;
    }

    for (k = 0; k < k_lim; k++) {
        size_t piv = k;
        double maxv = fabs(w[k * n + k]);
        double diag;
        for (i = k + 1u; i < m; i++) {
            double v = fabs(w[i * n + k]);
            if (v > maxv || (isnan(v) && !isnan(maxv))) {
                maxv = v;
                piv = i;
            }
        }
        if (piv != k) {
            double* rk = w + k * n;
            double* rp = w + piv * n;
            int32_t tp = perm[k];
            perm[k] = perm[piv];
            perm[piv] = tp;
            sign = -sign;
            for (j = 0; j < n; j++) {
                double t = rk[j];
                rk[j] = rp[j];
                rp[j] = t;
            }
        }
        diag = w[k * n + k];
        if (diag == 0.0) {
            sign = 0;
            continue;
        }
        for (i = k + 1u; i < m; i++) {
            double* ri = w + i * n;
            double* rk = w + k * n;
            double factor = ri[k] / diag;
            ri[k] = factor;
            for (j = k + 1u; j < n; j++)
                ri[j] -= factor * rk[j];
        }
    }

    if (L_out) {
        memset(L_out, 0, m * k_lim * sizeof(double));
        for (i = 0; i < m; i++) {
            size_t lim = i < k_lim ? i : k_lim;
            for (j = 0; j < lim; j++)
                L_out[i * k_lim + j] = w[i * n + j];
            if (i < k_lim)
                L_out[i * k_lim + i] = 1.0;
        }
    }
    if (U_out) {
        memset(U_out, 0, k_lim * n * sizeof(double));
        for (i = 0; i < k_lim; i++)
            for (j = i; j < n; j++)
                U_out[i * n + j] = w[i * n + j];
    }
    if (piv_out)
        memcpy(piv_out, perm, m * sizeof(int32_t));
    if (sign_out)
        *sign_out = sign;
    free(perm);
    free(w);
    return LAK_OK;
}

int lak_det_f64(size_t n, const double* a, int* sign_out, double* logabsdet_out, double* det_out)
{
    double* w = NULL;
    int sign = 1;
    double logabs = 0.0;
    size_t i, j, k;
    if (n == 0) {
        if (sign_out) *sign_out = 1;
        if (logabsdet_out) *logabsdet_out = 0.0;
        if (det_out) *det_out = 1.0;
        return LAK_OK;
    }
    if (!a || n > SIZE_MAX / n)
        return LAK_EINVAL;
    size_t nn = n * n;
    if (nn > SIZE_MAX / sizeof(double))
        return LAK_ENOMEM;
    w = (double*)malloc(nn * sizeof(double));
    if (!w)
        return LAK_ENOMEM;
    memcpy(w, a, nn * sizeof(double));

    for (k = 0; k < n; k++) {
        size_t piv = k;
        double maxv = fabs(w[k * n + k]);
        double diag;
        for (i = k + 1u; i < n; i++) {
            double v = fabs(w[i * n + k]);
            if (v > maxv || (isnan(v) && !isnan(maxv))) {
                maxv = v;
                piv = i;
            }
        }
        if (piv != k) {
            double* rk = w + k * n;
            double* rp = w + piv * n;
            sign = -sign;
            for (j = k; j < n; j++) {
                double t = rk[j];
                rk[j] = rp[j];
                rp[j] = t;
            }
        }
        diag = w[k * n + k];
        if (isnan(diag)) {
            if (sign_out) *sign_out = 0;
            if (logabsdet_out) *logabsdet_out = (double)NAN;
            if (det_out) *det_out = (double)NAN;
            free(w);
            return LAK_OK;
        }
        if (diag == 0.0) {
            sign = 0;
            logabs = -HUGE_VAL;
            break;
        }
        if (diag < 0.0) {
            sign = -sign;
            diag = -diag;
        }
        logabs += log(diag);
        for (i = k + 1u; i < n; i++) {
            double* ri = w + i * n;
            double* rk = w + k * n;
            double factor = ri[k] / w[k * n + k];
            for (j = k + 1u; j < n; j++)
                ri[j] -= factor * rk[j];
        }
    }
    if (sign_out) *sign_out = sign;
    if (logabsdet_out) *logabsdet_out = logabs;
    if (det_out) *det_out = sign == 0 ? 0.0 : (double)sign * exp(logabs);
    free(w);
    return LAK_OK;
}

int lak_solve_lu_f64(size_t n, size_t nrhs, const double* a, const double* b, double* x_out)
{
    double *lu = NULL, *x = NULL;
    size_t i, j, k;
    if (n == 0 || nrhs == 0)
        return LAK_OK;
    if (!a || !b || !x_out || n > SIZE_MAX / n || n > SIZE_MAX / nrhs)
        return LAK_EINVAL;
    size_t nn = n * n, nb = n * nrhs;
    if (nn > SIZE_MAX / sizeof(double) || nb > SIZE_MAX / sizeof(double))
        return LAK_ENOMEM;
    lu = (double*)malloc(nn * sizeof(double));
    x = (double*)malloc(nb * sizeof(double));
    if (!lu || !x) {
        free(lu);
        free(x);
        return LAK_ENOMEM;
    }
    memcpy(lu, a, nn * sizeof(double));
    memcpy(x, b, nb * sizeof(double));

    for (k = 0; k < n; k++) {
        size_t piv = k;
        double maxv = fabs(lu[k * n + k]);
        double diag;
        for (i = k + 1u; i < n; i++) {
            double v = fabs(lu[i * n + k]);
            if (v > maxv) {
                maxv = v;
                piv = i;
            }
        }
        if (!(maxv > 0.0) || !isfinite(maxv)) {
            free(lu);
            free(x);
            return isfinite(maxv) ? LAK_ESINGULAR : LAK_EINVAL;
        }
        if (piv != k) {
            double* rk = lu + k * n;
            double* rp = lu + piv * n;
            double* xk = x + k * nrhs;
            double* xp = x + piv * nrhs;
            for (j = k; j < n; j++) {
                double t = rk[j];
                rk[j] = rp[j];
                rp[j] = t;
            }
            for (j = 0; j < nrhs; j++) {
                double t = xk[j];
                xk[j] = xp[j];
                xp[j] = t;
            }
        }
        diag = lu[k * n + k];
        for (i = k + 1u; i < n; i++) {
            double* ri = lu + i * n;
            double* rk = lu + k * n;
            double factor = ri[k] / diag;
            double* xi = x + i * nrhs;
            double* xk = x + k * nrhs;
            for (j = k + 1u; j < n; j++)
                ri[j] -= factor * rk[j];
            for (j = 0; j < nrhs; j++)
                xi[j] -= factor * xk[j];
        }
    }
    for (i = n; i-- > 0;) {
        double invd = 1.0 / lu[i * n + i];
        double* xi = x + i * nrhs;
        for (k = i + 1u; k < n; k++) {
            double lik = lu[i * n + k];
            double* xk = x + k * nrhs;
            for (j = 0; j < nrhs; j++)
                xi[j] -= lik * xk[j];
        }
        for (j = 0; j < nrhs; j++)
            xi[j] *= invd;
    }
    memcpy(x_out, x, nb * sizeof(double));
    free(lu);
    free(x);
    return LAK_OK;
}

int lak_inv_f64(size_t n, const double* a, double* out)
{
    double* id;
    size_t i;
    int rc;
    if (n == 0)
        return LAK_OK;
    if (!a || !out || n > SIZE_MAX / n || n * n > SIZE_MAX / sizeof(double))
        return LAK_EINVAL;
    id = (double*)calloc(n * n, sizeof(double));
    if (!id)
        return LAK_ENOMEM;
    for (i = 0; i < n; i++)
        id[i * n + i] = 1.0;
    rc = lak_solve_lu_f64(n, n, a, id, out);
    free(id);
    return rc;
}

int lak_solve_tri_f64(size_t n, size_t nrhs, const double* a, int lower, int unit_diag, int trans,
    const double* b, double* x_out)
{
    size_t i, j, k;
    int effective_lower = trans ? !lower : lower;
    if (n == 0 || nrhs == 0)
        return LAK_OK;
    if (!a || !b || !x_out || n > SIZE_MAX / n || n > SIZE_MAX / nrhs)
        return LAK_EINVAL;
    if (x_out != b)
        memcpy(x_out, b, n * nrhs * sizeof(double));
    if (!unit_diag) {
        for (i = 0; i < n; i++) {
            double d = a[i * n + i];
            if (d == 0.0 || !isfinite(d))
                return isfinite(d) ? LAK_ESINGULAR : LAK_EINVAL;
        }
    }
    if (effective_lower) {
        for (i = 0; i < n; i++) {
            double* xi = x_out + i * nrhs;
            for (k = 0; k < i; k++) {
                double aik = trans ? a[k * n + i] : a[i * n + k];
                double* xk = x_out + k * nrhs;
                for (j = 0; j < nrhs; j++)
                    xi[j] -= aik * xk[j];
            }
            if (!unit_diag) {
                double invd = 1.0 / a[i * n + i];
                for (j = 0; j < nrhs; j++)
                    xi[j] *= invd;
            }
        }
    } else {
        for (i = n; i-- > 0;) {
            double* xi = x_out + i * nrhs;
            for (k = i + 1u; k < n; k++) {
                double aik = trans ? a[k * n + i] : a[i * n + k];
                double* xk = x_out + k * nrhs;
                for (j = 0; j < nrhs; j++)
                    xi[j] -= aik * xk[j];
            }
            if (!unit_diag) {
                double invd = 1.0 / a[i * n + i];
                for (j = 0; j < nrhs; j++)
                    xi[j] *= invd;
            }
        }
    }
    return LAK_OK;
}

int lak_cholesky_f64(size_t n, const double* a, int upper, double* out)
{
    double* l = NULL;
    size_t i, j, k;
    double scale = 0.0, sym_tol;
    if (n == 0)
        return LAK_OK;
    if (!a || !out || n > SIZE_MAX / n || n * n > SIZE_MAX / sizeof(double))
        return LAK_EINVAL;
    if (lak_has_nonfinite(a, n * n))
        return LAK_EINVAL;
    for (i = 0; i < n * n; i++) {
        double av = fabs(a[i]);
        if (av > scale) scale = av;
    }
    sym_tol = 1e-12 * (scale > 1.0 ? scale : 1.0);
    for (i = 0; i < n; i++)
        for (j = i + 1u; j < n; j++)
            if (fabs(a[i * n + j] - a[j * n + i]) > sym_tol)
                return LAK_ENOTSPD;

    l = (double*)calloc(n * n, sizeof(double));
    if (!l)
        return LAK_ENOMEM;
    for (i = 0; i < n; i++) {
        double* li = l + i * n;
        for (j = 0; j < i; j++) {
            double* lj = l + j * n;
            double s = a[i * n + j];
            for (k = 0; k < j; k++)
                s -= li[k] * lj[k];
            li[j] = s / lj[j];
        }
        {
            double s = a[i * n + i];
            for (k = 0; k < i; k++)
                s -= li[k] * li[k];
            if (!(s > 0.0) || !isfinite(s)) {
                free(l);
                return LAK_ENOTSPD;
            }
            li[i] = sqrt(s);
        }
    }
    if (upper) {
        memset(out, 0, n * n * sizeof(double));
        for (i = 0; i < n; i++)
            for (j = i; j < n; j++)
                out[i * n + j] = l[j * n + i];
    } else {
        memcpy(out, l, n * n * sizeof(double));
    }
    free(l);
    return LAK_OK;
}

int lak_qr_f64(size_t m, size_t n, const double* a, int complete, double* Q_out, double* R_out)
{
    size_t k_lim = m < n ? m : n;
    size_t q_cols = complete ? m : k_lim;
    double *r = NULL, *v = NULL, *taus = NULL, *wrow = NULL;
    size_t i, j, k;
    if (m == 0 || n == 0)
        return LAK_OK;
    if (!a || m > SIZE_MAX / n || (Q_out && m > SIZE_MAX / q_cols))
        return LAK_EINVAL;
    size_t mn = m * n;
    if (mn == 0u || lak_has_nonfinite(a, mn))
        return LAK_EINVAL;
    if (mn > SIZE_MAX / sizeof(double) || (Q_out && m * q_cols > SIZE_MAX / sizeof(double)))
        return LAK_ENOMEM;
    r = (double*)malloc(mn * sizeof(double));
    v = (double*)malloc((m > q_cols ? m : q_cols) * sizeof(double));
    wrow = (double*)malloc(n * sizeof(double));
    taus = Q_out ? (double*)calloc(k_lim, sizeof(double)) : NULL;
    if (!r || !v || !wrow || (Q_out && !taus)) {
        free(r); free(v); free(wrow); free(taus);
        return LAK_ENOMEM;
    }
    memcpy(r, a, m * n * sizeof(double));

    for (k = 0; k < k_lim; k++) {
        double norm2 = 0.0, alpha, v0, w0, inv_w0, ww, tau;
        for (i = k; i < m; i++) {
            double x = r[i * n + k];
            norm2 += x * x;
        }
        if (norm2 == 0.0)
            continue;
        alpha = sqrt(norm2);
        v0 = r[k * n + k];
        if (v0 >= 0.0)
            alpha = -alpha;
        w0 = v0 - alpha;
        if (w0 == 0.0)
            continue;
        inv_w0 = 1.0 / w0;
        v[0] = 1.0;
        ww = 1.0;
        for (i = k + 1u; i < m; i++) {
            double wi = r[i * n + k] * inv_w0;
            v[i - k] = wi;
            ww += wi * wi;
        }
        tau = 2.0 / ww;
        r[k * n + k] = alpha;
        if (taus) {
            taus[k] = tau;
            for (i = k + 1u; i < m; i++)
                r[i * n + k] = v[i - k];
        } else {
            for (i = k + 1u; i < m; i++)
                r[i * n + k] = 0.0;
        }

        if (k + 1u < n) {
            double* rk = r + k * n;
            for (j = k + 1u; j < n; j++)
                wrow[j] = rk[j];
            for (i = k + 1u; i < m; i++) {
                double vi = v[i - k];
                const double* ri = r + i * n;
                for (j = k + 1u; j < n; j++)
                    wrow[j] += vi * ri[j];
            }
            for (j = k + 1u; j < n; j++) {
                wrow[j] *= tau;
                rk[j] -= wrow[j];
            }
            for (i = k + 1u; i < m; i++) {
                double vi = v[i - k];
                double* ri = r + i * n;
                for (j = k + 1u; j < n; j++)
                    ri[j] -= vi * wrow[j];
            }
        }
    }

    if (Q_out) {
        memset(Q_out, 0, m * q_cols * sizeof(double));
        for (i = 0; i < q_cols; i++)
            Q_out[i * q_cols + i] = 1.0;
        for (k = k_lim; k-- > 0;) {
            double tau = taus[k];
            double* qk;
            if (tau == 0.0)
                continue;
            qk = Q_out + k * q_cols;
            for (j = k; j < q_cols; j++)
                v[j] = qk[j];
            for (i = k + 1u; i < m; i++) {
                double wi = r[i * n + k];
                const double* qi = Q_out + i * q_cols;
                for (j = k; j < q_cols; j++)
                    v[j] += wi * qi[j];
            }
            for (j = k; j < q_cols; j++) {
                v[j] *= tau;
                qk[j] -= v[j];
            }
            for (i = k + 1u; i < m; i++) {
                double wi = r[i * n + k];
                double* qi = Q_out + i * q_cols;
                for (j = k; j < q_cols; j++)
                    qi[j] -= wi * v[j];
            }
        }
    }
    if (R_out) {
        size_t r_rows = complete ? m : k_lim;
        for (i = 0; i < r_rows; i++) {
            size_t z = i < n ? i : n;
            if (z > 0u)
                memset(R_out + i * n, 0, z * sizeof(double));
            if (z < n)
                memcpy(R_out + i * n + z, r + i * n + z, (n - z) * sizeof(double));
        }
    }
    free(taus);
    free(wrow);
    free(v);
    free(r);
    return LAK_OK;
}
