#include "../dyn-lak.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static double lak_pythag(double a, double b)
{
    return hypot(a, b);
}

static int lak_has_nonfinite(const double* a, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (!isfinite(a[i]))
            return 1;
    return 0;
}

int lak_svd_f64(size_t m_in, size_t n_in, const double* a_in, int full_matrices, int want_uv,
    double* U_out, double* S_out, double* Vt_out)
{
    int swapped = (m_in < n_in);
    size_t m = swapped ? n_in : m_in;
    size_t n = swapped ? m_in : n_in;
    double *u = NULL, *v = NULL, *rv1 = NULL, *w = NULL;
    size_t nu_cols;
    size_t i, j, k, l = 0, nm = 0;
    double g = 0.0, scale = 0.0, anorm = 0.0;
    int32_t* perm = NULL;

    if (m_in == 0 || n_in == 0 || m == 0 || n == 0)
        return LAK_OK;
    if (!a_in || !S_out || m > SIZE_MAX / n || m > SIZE_MAX / m)
        return LAK_EINVAL;
    if (lak_has_nonfinite(a_in, m_in * n_in))
        return LAK_EINVAL;

    nu_cols = (want_uv && full_matrices && !swapped) || (want_uv && full_matrices && swapped) ? m : n;
    /* Note: compute compact U (m x n) during Golub-Kahan, or full (m x m) if requested for u. */
    size_t u_cols = want_uv ? (full_matrices ? m : n) : n;
    if (m * u_cols > SIZE_MAX / sizeof(double) || n * n > SIZE_MAX / sizeof(double))
        return LAK_ENOMEM;
    u = (double*)calloc(m * u_cols, sizeof(double));
    v = want_uv ? (double*)calloc(n * n, sizeof(double)) : NULL;
    rv1 = (double*)calloc(n, sizeof(double));
    w = (double*)calloc(n, sizeof(double));
    perm = (int32_t*)calloc(n, sizeof(int32_t));
    memset(S_out, 0, n * sizeof(double));
    if (!u || (want_uv && !v) || !rv1 || !w || !perm) {
        free(u); free(v); free(rv1); free(w); free(perm);
        return LAK_ENOMEM;
    }
    if (!swapped) {
        for (i = 0; i < m; i++)
            for (j = 0; j < n; j++)
                u[i * u_cols + j] = a_in[i * n_in + j];
    } else {
        for (i = 0; i < m; i++)
            for (j = 0; j < n; j++)
                u[i * u_cols + j] = a_in[j * n_in + i];
    }

    /* Householder bidiagonalization (m >= n). */
    for (i = 0; i < n; i++) {
        l = i + 1u;
        rv1[i] = scale * g;
        g = 0.0;
        scale = 0.0;
        double s = 0.0;
        if (i < m) {
            for (k = i; k < m; k++)
                scale += fabs(u[k * u_cols + i]);
            if (scale != 0.0) {
                double inv_scale = 1.0 / scale;
                for (k = i; k < m; k++) {
                    double v_ki = u[k * u_cols + i] * inv_scale;
                    u[k * u_cols + i] = v_ki;
                    s += v_ki * v_ki;
                }
                double f = u[i * u_cols + i];
                g = f >= 0.0 ? -sqrt(s) : sqrt(s);
                double h = f * g - s;
                double inv_h = 1.0 / h;
                u[i * u_cols + i] = f - g;
                for (j = l; j < n; j++) {
                    s = 0.0;
                    for (k = i; k < m; k++)
                        s += u[k * u_cols + i] * u[k * u_cols + j];
                    f = s * inv_h;
                    for (k = i; k < m; k++)
                        u[k * u_cols + j] += f * u[k * u_cols + i];
                }
                for (k = i; k < m; k++)
                    u[k * u_cols + i] *= scale;
            }
        }
        w[i] = scale * g;
        g = 0.0;
        s = 0.0;
        scale = 0.0;
        if (i < m && i + 1u < n) {
            double *ui = u + i * u_cols;
            for (k = l; k < n; k++)
                scale += fabs(ui[k]);
            if (scale != 0.0) {
                double inv_scale = 1.0 / scale;
                double s0 = 0.0, s1 = 0.0;
                for (k = l; k + 1u < n; k += 2u) {
                    double v0 = ui[k] * inv_scale;
                    double v1 = ui[k + 1u] * inv_scale;
                    ui[k] = v0;
                    ui[k + 1u] = v1;
                    s0 += v0 * v0;
                    s1 += v1 * v1;
                }
                for (; k < n; k++) {
                    double v0 = ui[k] * inv_scale;
                    ui[k] = v0;
                    s0 += v0 * v0;
                }
                s = s0 + s1;
                double f = ui[l];
                g = f >= 0.0 ? -sqrt(s) : sqrt(s);
                double h = f * g - s;
                double inv_h = 1.0 / h;
                ui[l] = f - g;
                for (k = l; k < n; k++)
                    rv1[k] = ui[k] * inv_h;
                for (j = l; j < m; j++) {
                    double *uj = u + j * u_cols;
                    double d0 = 0.0, d1 = 0.0;
                    for (k = l; k + 1u < n; k += 2u) {
                        d0 += uj[k] * ui[k];
                        d1 += uj[k + 1u] * ui[k + 1u];
                    }
                    s = d0 + d1;
                    for (; k < n; k++)
                        s += uj[k] * ui[k];
                    for (k = l; k < n; k++)
                        uj[k] += s * rv1[k];
                }
                for (k = l; k < n; k++)
                    ui[k] *= scale;
            }
        }
        {
            double cand = fabs(w[i]) + fabs(rv1[i]);
            if (cand > anorm)
                anorm = cand;
        }
    }

    if (want_uv) {
        /* Accumulate right-hand transformations into V. */
        for (i = n; i-- > 0;) {
            if (i + 1u < n) {
                if (g != 0.0) {
                    const double *ui = u + i * u_cols;
                    double inv_ug = 1.0 / (ui[l] * g);
                    for (j = l; j < n; j++)
                        v[j * n + i] = ui[j] * inv_ug;
                    for (j = l; j < n; j++) {
                        double s = 0.0;
                        for (k = l; k < n; k++)
                            s += ui[k] * v[k * n + j];
                        for (k = l; k < n; k++)
                            v[k * n + j] += s * v[k * n + i];
                    }
                }
                for (j = l; j < n; j++) {
                    v[i * n + j] = 0.0;
                    v[j * n + i] = 0.0;
                }
            }
            v[i * n + i] = 1.0;
            g = rv1[i];
            l = i;
        }
        /* Accumulate left-hand transformations into U. */
        for (i = u_cols; i-- > n;) {
            for (j = 0; j < m; j++)
                u[j * u_cols + i] = 0.0;
            u[i * u_cols + i] = 1.0;
        }
        for (i = n; i-- > 0;) {
            l = i + 1u;
            g = w[i];
            for (j = l; j < u_cols; j++)
                u[i * u_cols + j] = 0.0;
            if (g != 0.0) {
                double invg = 1.0 / g;
                for (j = l; j < u_cols; j++) {
                    double s = 0.0;
                    for (k = l; k < m; k++)
                        s += u[k * u_cols + i] * u[k * u_cols + j];
                    double f = (s / u[i * u_cols + i]) * invg;
                    for (k = i; k < m; k++)
                        u[k * u_cols + j] += f * u[k * u_cols + i];
                }
                for (j = i; j < m; j++)
                    u[j * u_cols + i] *= invg;
            } else {
                for (j = i; j < m; j++)
                    u[j * u_cols + i] = 0.0;
            }
            u[i * u_cols + i] += 1.0;
        }
    }

    /* Diagonalization of the bidiagonal form via Golub-Kahan QR. */
    for (k = n; k-- > 0;) {
        size_t its;
        for (its = 0; its < 64u; its++) {
            int flag = 1;
            double c, s, f, h, x, y, z;
            for (l = k + 1u; l-- > 0;) {
                nm = l > 0 ? l - 1u : 0u;
                if (l == 0 || fabs(rv1[l]) <= DBL_EPSILON * anorm) {
                    flag = 0;
                    break;
                }
                if (fabs(w[nm]) <= DBL_EPSILON * anorm)
                    break;
            }
            if (flag) {
                c = 0.0;
                s = 1.0;
                for (i = l; i <= k; i++) {
                    f = s * rv1[i];
                    rv1[i] = c * rv1[i];
                    if (fabs(f) <= DBL_EPSILON * anorm)
                        break;
                    g = w[i];
                    h = lak_pythag(f, g);
                    w[i] = h;
                    h = 1.0 / h;
                    c = g * h;
                    s = -f * h;
                    if (want_uv) {
                        for (j = 0; j < m; j++) {
                            y = u[j * u_cols + nm];
                            z = u[j * u_cols + i];
                            u[j * u_cols + nm] = y * c + z * s;
                            u[j * u_cols + i] = z * c - y * s;
                        }
                    }
                }
            }
            z = w[k];
            if (l == k) {
                if (z < 0.0) {
                    w[k] = -z;
                    if (want_uv) {
                        for (j = 0; j < n; j++)
                            v[j * n + k] = -v[j * n + k];
                    }
                }
                break;
            }
            if (its == 63u)
                break;
            x = w[l];
            nm = k - 1u;
            y = w[nm];
            g = rv1[nm];
            h = rv1[k];
            f = ((y - z) * (y + z) + (g - h) * (g + h)) / (2.0 * h * y);
            g = lak_pythag(f, 1.0);
            f = ((x - z) * (x + z) + h * ((y / (f + (f >= 0.0 ? g : -g))) - h)) / x;
            c = 1.0;
            s = 1.0;
            for (j = l; j <= nm; j++) {
                i = j + 1u;
                g = rv1[i];
                y = w[i];
                h = s * g;
                g = c * g;
                z = lak_pythag(f, h);
                rv1[j] = z;
                c = f / z;
                s = h / z;
                f = x * c + g * s;
                g = g * c - x * s;
                h = y * s;
                y *= c;
                if (want_uv) {
                    size_t jj;
                    for (jj = 0; jj < n; jj++) {
                        x = v[jj * n + j];
                        z = v[jj * n + i];
                        v[jj * n + j] = x * c + z * s;
                        v[jj * n + i] = z * c - x * s;
                    }
                }
                z = lak_pythag(f, h);
                w[j] = z;
                if (z != 0.0) {
                    double invz = 1.0 / z;
                    c = f * invz;
                    s = h * invz;
                }
                f = c * g + s * y;
                x = c * y - s * g;
                if (want_uv) {
                    size_t jj;
                    for (jj = 0; jj < m; jj++) {
                        y = u[jj * u_cols + j];
                        z = u[jj * u_cols + i];
                        u[jj * u_cols + j] = y * c + z * s;
                        u[jj * u_cols + i] = z * c - y * s;
                    }
                }
            }
            rv1[l] = 0.0;
            rv1[k] = f;
            w[k] = x;
        }
    }

    for (i = 0; i < n; i++)
        perm[i] = (int32_t)i;
    for (i = 0; i < n; i++) {
        size_t best = i;
        for (j = i + 1u; j < n; j++)
            if (w[perm[j]] > w[perm[best]])
                best = j;
        if (best != i) {
            int32_t tp = perm[i];
            perm[i] = perm[best];
            perm[best] = tp;
        }
        S_out[i] = w[perm[i]];
    }

    if (want_uv) {
        if (!swapped) {
            size_t out_ucols = full_matrices ? m : n;
            if (U_out) {
                for (i = 0; i < m; i++) {
                    for (j = 0; j < n; j++)
                        U_out[i * out_ucols + j] = u[i * u_cols + (size_t)perm[j]];
                    for (; j < out_ucols; j++)
                        U_out[i * out_ucols + j] = u[i * u_cols + j];
                }
            }
            if (Vt_out) {
                for (i = 0; i < n; i++)
                    for (j = 0; j < n; j++)
                        Vt_out[i * n + j] = v[j * n + (size_t)perm[i]];
            }
        } else {
            // Swapped m_in < n_in: U_orig = V, Vt_orig = U^T.
            size_t vt_rows = full_matrices ? n_in : m_in;
            if (U_out) {
                for (i = 0; i < m_in; i++)
                    for (j = 0; j < m_in; j++)
                        U_out[i * m_in + j] = v[i * n + (size_t)perm[j]];
            }
            if (Vt_out) {
                for (i = 0; i < m_in; i++)
                    for (j = 0; j < n_in; j++)
                        Vt_out[i * n_in + j] = u[j * u_cols + (size_t)perm[i]];
                for (; i < vt_rows; i++)
                    for (j = 0; j < n_in; j++)
                        Vt_out[i * n_in + j] = u[j * u_cols + i];
            }
        }
    }
    (void)nu_cols;
    free(perm);
    free(w);
    free(rv1);
    free(v);
    free(u);
    return LAK_OK;
}

int lak_eigh_f64(size_t n, const double* a, int upper, int want_vec, double* evals_out, double* evecs_out)
{
    double *z = NULL, *e = NULL;
    size_t i, j, k, l;
    int32_t* perm = NULL;

    if (n == 0)
        return LAK_OK;
    if (!a || !evals_out || n > SIZE_MAX / n || n * n > SIZE_MAX / sizeof(double))
        return LAK_EINVAL;
    if (lak_has_nonfinite(a, n * n))
        return LAK_EINVAL;
    z = (double*)malloc(n * n * sizeof(double));
    e = (double*)calloc(n, sizeof(double));
    perm = (int32_t*)malloc(n * sizeof(int32_t));
    if (!z || !e || !perm) {
        free(z); free(e); free(perm);
        return LAK_ENOMEM;
    }
    /* Symmetrize from requested triangle ('L' or 'U'). */
    for (i = 0; i < n; i++) {
        for (j = 0; j <= i; j++) {
            double val = upper ? a[j * n + i] : a[i * n + j];
            z[i * n + j] = val;
            z[j * n + i] = val;
        }
    }

    /* Householder tridiagonalization (tred2). */
    for (i = n; i-- > 1u;) {
        double h = 0.0, scale = 0.0;
        for (k = 0; k < i; k++)
            scale += fabs(z[i * n + k]);
        if (scale == 0.0) {
            e[i] = z[i * n + (i - 1u)];
        } else {
            double f = z[i * n + (i - 1u)], g;
            for (k = 0; k < i; k++) {
                z[i * n + k] /= scale;
                h += z[i * n + k] * z[i * n + k];
            }
            f = z[i * n + (i - 1u)];
            g = f >= 0.0 ? -sqrt(h) : sqrt(h);
            e[i] = scale * g;
            h -= f * g;
            z[i * n + (i - 1u)] = f - g;
            f = 0.0;
            for (j = 0; j < i; j++) {
                double g2 = 0.0;
                if (want_vec)
                    z[j * n + i] = z[i * n + j] / h;
                for (k = 0; k <= j; k++)
                    g2 += z[j * n + k] * z[i * n + k];
                for (k = j + 1u; k < i; k++)
                    g2 += z[k * n + j] * z[i * n + k];
                e[j] = g2 / h;
                f += e[j] * z[i * n + j];
            }
            double hh = f / (h + h);
            for (j = 0; j < i; j++) {
                f = z[i * n + j];
                g = e[j] - hh * f;
                e[j] = g;
                for (k = 0; k <= j; k++)
                    z[j * n + k] -= f * e[k] + g * z[i * n + k];
            }
        }
        evals_out[i] = h;
    }
    evals_out[0] = 0.0;
    e[0] = 0.0;
    for (i = 0; i < n; i++) {
        if (want_vec && evals_out[i] != 0.0) {
            for (j = 0; j < i; j++) {
                double g = 0.0;
                for (k = 0; k < i; k++)
                    g += z[i * n + k] * z[k * n + j];
                for (k = 0; k < i; k++)
                    z[k * n + j] -= g * z[k * n + i];
            }
        }
        evals_out[i] = z[i * n + i];
        if (want_vec) {
            z[i * n + i] = 1.0;
            for (j = 0; j < i; j++) {
                z[j * n + i] = 0.0;
                z[i * n + j] = 0.0;
            }
        }
    }

    /* Implicit QL (tql2) with Wilkinson shift. */
    for (i = 1; i < n; i++)
        e[i - 1u] = e[i];
    e[n - 1u] = 0.0;

    for (l = 0; l < n; l++) {
        size_t iter = 0, m;
        do {
            for (m = l; m + 1u < n; m++) {
                double dd = fabs(evals_out[m]) + fabs(evals_out[m + 1u]);
                if (fabs(e[m]) <= DBL_EPSILON * dd)
                    break;
            }
            if (m != l) {
                double g, r, p, c, s, b;
                if (++iter > 64u)
                    break;
                g = (evals_out[l + 1u] - evals_out[l]) / (2.0 * e[l]);
                r = lak_pythag(g, 1.0);
                g = evals_out[m] - evals_out[l] + e[l] / (g + (g >= 0.0 ? r : -r));
                s = 1.0;
                c = 1.0;
                p = 0.0;
                for (i = m; i-- > l;) {
                    double f = s * e[i];
                    b = c * e[i];
                    r = lak_pythag(f, g);
                    e[i + 1u] = r;
                    if (r == 0.0) {
                        evals_out[i + 1u] -= p;
                        e[m] = 0.0;
                        break;
                    }
                    s = f / r;
                    c = g / r;
                    g = evals_out[i + 1u] - p;
                    r = (evals_out[i] - g) * s + 2.0 * c * b;
                    p = s * r;
                    evals_out[i + 1u] = g + p;
                    g = c * r - b;
                    if (want_vec) {
                        for (k = 0; k < n; k++) {
                            double t = z[k * n + (i + 1u)];
                            z[k * n + (i + 1u)] = s * z[k * n + i] + c * t;
                            z[k * n + i] = c * z[k * n + i] - s * t;
                        }
                    }
                }
                if (r == 0.0 && i >= l)
                    continue;
                evals_out[l] -= p;
                e[l] = g;
                e[m] = 0.0;
            }
        } while (m != l);
    }

    for (i = 0; i < n; i++)
        perm[i] = (int32_t)i;
    for (i = 0; i < n; i++) {
        size_t best = i;
        for (j = i + 1u; j < n; j++)
            if (evals_out[perm[j]] < evals_out[perm[best]])
                best = j;
        if (best != i) {
            int32_t tp = perm[i];
            perm[i] = perm[best];
            perm[best] = tp;
        }
    }
    for (i = 0; i < n; i++)
        e[i] = evals_out[perm[i]];
    memcpy(evals_out, e, n * sizeof(double));
    if (want_vec && evecs_out) {
        for (i = 0; i < n; i++)
            for (j = 0; j < n; j++)
                evecs_out[i * n + j] = z[i * n + (size_t)perm[j]];
    }
    free(perm);
    free(e);
    free(z);
    return LAK_OK;
}

static void cdiv(double xr, double xi, double yr, double yi, double* pr, double* pi)
{
    double r, d;
    if (fabs(yr) > fabs(yi)) {
        r = yi / yr;
        d = yr + r * yi;
        *pr = (xr + r * xi) / d;
        *pi = (xi - r * xr) / d;
    } else {
        r = yr / yi;
        d = yi + r * yr;
        *pr = (r * xr + xi) / d;
        *pi = (r * xi - xr) / d;
    }
}

int lak_eig_f64(size_t n, const double* a, int want_vec, double* wr_out, double* wi_out, double* vr_out, double* vi_out)
{
    double *H = NULL, *Z = NULL, *ort = NULL, *scale = NULL;
    size_t i, j, k, m;
    double norm = 0.0;

    if (n == 0)
        return LAK_OK;
    if (!a || !wr_out || !wi_out || n > SIZE_MAX / n || n * n > SIZE_MAX / sizeof(double))
        return LAK_EINVAL;
    if (lak_has_nonfinite(a, n * n))
        return LAK_EINVAL;

    H = (double*)malloc(n * n * sizeof(double));
    Z = want_vec ? (double*)calloc(n * n, sizeof(double)) : NULL;
    ort = (double*)calloc(n, sizeof(double));
    scale = (double*)malloc(n * sizeof(double));
    if (!H || (want_vec && !Z) || !ort || !scale) {
        free(H); free(Z); free(ort); free(scale);
        return LAK_ENOMEM;
    }
    memcpy(H, a, n * n * sizeof(double));
    for (i = 0; i < n; i++) {
        scale[i] = 1.0;
        if (Z) Z[i * n + i] = 1.0;
    }

    /* Parlett-Reinsch balancing in powers of 2. */
    {
        double radix = 2.0;
        int conv = 0;
        while (!conv) {
            conv = 1;
            for (i = 0; i < n; i++) {
                double r = 0.0, c = 0.0, g, f = 1.0, s;
                for (j = 0; j < n; j++) {
                    if (j != i) {
                        c += fabs(H[j * n + i]);
                        r += fabs(H[i * n + j]);
                    }
                }
                if (c != 0.0 && r != 0.0) {
                    g = r / radix;
                    s = c + r;
                    while (c < g) { f *= radix; c *= radix * radix; }
                    g = r * radix;
                    while (c > g) { f /= radix; c /= radix * radix; }
                    if ((c + r) / f < 0.95 * s) {
                        g = 1.0 / f;
                        scale[i] *= f;
                        conv = 0;
                        for (j = 0; j < n; j++) H[i * n + j] *= g;
                        for (j = 0; j < n; j++) H[j * n + i] *= f;
                    }
                }
            }
        }
    }

    /* Reduce to upper Hessenberg via Householder reflections (orthes + orghr). */
    if (n > 2u) {
        for (m = 1u; m + 1u < n; m++) {
            double sc = 0.0;
            for (i = m; i < n; i++)
                sc += fabs(H[i * n + (m - 1u)]);
            if (sc != 0.0) {
                double h = 0.0, g;
                for (i = n; i-- > m;) {
                    ort[i] = H[i * n + (m - 1u)] / sc;
                    h += ort[i] * ort[i];
                }
                g = sqrt(h);
                if (ort[m] > 0.0) g = -g;
                h -= ort[m] * g;
                ort[m] -= g;
                for (j = m; j < n; j++) {
                    double f = 0.0;
                    for (i = n; i-- > m;) f += ort[i] * H[i * n + j];
                    f /= h;
                    for (i = m; i < n; i++) H[i * n + j] -= f * ort[i];
                }
                for (i = 0; i < n; i++) {
                    double f = 0.0;
                    for (j = n; j-- > m;) f += ort[j] * H[i * n + j];
                    f /= h;
                    for (j = m; j < n; j++) H[i * n + j] -= f * ort[j];
                }
                ort[m] = sc * ort[m];
                H[m * n + (m - 1u)] = sc * g;
            }
        }
        if (want_vec) {
            for (m = n - 1u; m-- > 1u;) {
                if (H[m * n + (m - 1u)] != 0.0) {
                    for (i = m + 1u; i < n; i++)
                        ort[i] = H[i * n + (m - 1u)];
                    for (j = m; j < n; j++) {
                        double g = 0.0;
                        for (i = m; i < n; i++) g += ort[i] * Z[i * n + j];
                        g = (g / ort[m]) / H[m * n + (m - 1u)];
                        for (i = m; i < n; i++) Z[i * n + j] += g * ort[i];
                    }
                }
            }
        }
    }

    for (i = 0; i < n; i++) {
        for (j = (i > 0 ? i - 1u : 0u); j < n; j++)
            norm += fabs(H[i * n + j]);
    }
    for (i = 2u; i < n; i++)
        for (j = 0; j < i - 1u; j++)
            H[i * n + j] = 0.0;

    /* Francis double-shift implicit QR iteration (hqr2). */
    {
        int nn = (int)n - 1;
        int low = 0, high = (int)n - 1;
        double exshift = 0.0;
        double eps = DBL_EPSILON;
        int iter = 0;
        double p = 0.0, q = 0.0, r = 0.0, s = 0.0, z = 0.0;

        while (nn >= low) {
            int l = nn;
            while (l > low) {
                s = fabs(H[(size_t)(l - 1) * n + (size_t)(l - 1)]) + fabs(H[(size_t)l * n + (size_t)l]);
                if (s == 0.0) s = norm;
                if (fabs(H[(size_t)l * n + (size_t)(l - 1)]) < eps * s)
                    break;
                l--;
            }
            if (l == nn) {
                H[(size_t)nn * n + (size_t)nn] += exshift;
                wr_out[nn] = H[(size_t)nn * n + (size_t)nn];
                wi_out[nn] = 0.0;
                nn--;
                iter = 0;
            } else if (l == nn - 1) {
                double w = H[(size_t)nn * n + (size_t)(nn - 1)] * H[(size_t)(nn - 1) * n + (size_t)nn];
                p = (H[(size_t)(nn - 1) * n + (size_t)(nn - 1)] - H[(size_t)nn * n + (size_t)nn]) / 2.0;
                q = p * p + w;
                z = sqrt(fabs(q));
                H[(size_t)nn * n + (size_t)nn] += exshift;
                H[(size_t)(nn - 1) * n + (size_t)(nn - 1)] += exshift;
                double x = H[(size_t)nn * n + (size_t)nn];
                if (q >= 0.0) {
                    z = p + (p >= 0.0 ? z : -z);
                    wr_out[nn - 1] = x + z;
                    wr_out[nn] = z != 0.0 ? x - w / z : wr_out[nn - 1];
                    wi_out[nn - 1] = 0.0;
                    wi_out[nn] = 0.0;
                    x = H[(size_t)nn * n + (size_t)(nn - 1)];
                    s = fabs(x) + fabs(z);
                    p = x / s;
                    q = z / s;
                    r = sqrt(p * p + q * q);
                    p /= r;
                    q /= r;
                    for (int jj = nn - 1; jj < (int)n; jj++) {
                        z = H[(size_t)(nn - 1) * n + (size_t)jj];
                        H[(size_t)(nn - 1) * n + (size_t)jj] = q * z + p * H[(size_t)nn * n + (size_t)jj];
                        H[(size_t)nn * n + (size_t)jj] = q * H[(size_t)nn * n + (size_t)jj] - p * z;
                    }
                    for (int ii = 0; ii <= nn; ii++) {
                        z = H[(size_t)ii * n + (size_t)(nn - 1)];
                        H[(size_t)ii * n + (size_t)(nn - 1)] = q * z + p * H[(size_t)ii * n + (size_t)nn];
                        H[(size_t)ii * n + (size_t)nn] = q * H[(size_t)ii * n + (size_t)nn] - p * z;
                    }
                    if (want_vec) {
                        for (int ii = low; ii <= high; ii++) {
                            z = Z[(size_t)ii * n + (size_t)(nn - 1)];
                            Z[(size_t)ii * n + (size_t)(nn - 1)] = q * z + p * Z[(size_t)ii * n + (size_t)nn];
                            Z[(size_t)ii * n + (size_t)nn] = q * Z[(size_t)ii * n + (size_t)nn] - p * z;
                        }
                    }
                } else {
                    wr_out[nn - 1] = x + p;
                    wr_out[nn] = x + p;
                    wi_out[nn - 1] = z;
                    wi_out[nn] = -z;
                }
                nn -= 2;
                iter = 0;
            } else {
                double x = H[(size_t)nn * n + (size_t)nn];
                double y = 0.0, w = 0.0;
                if (l < nn) {
                    y = H[(size_t)(nn - 1) * n + (size_t)(nn - 1)];
                    w = H[(size_t)nn * n + (size_t)(nn - 1)] * H[(size_t)(nn - 1) * n + (size_t)nn];
                }
                if (iter == 10 || iter == 20) {
                    exshift += x;
                    for (int ii = low; ii <= nn; ii++)
                        H[(size_t)ii * n + (size_t)ii] -= x;
                    s = fabs(H[(size_t)nn * n + (size_t)(nn - 1)]) + fabs(H[(size_t)(nn - 1) * n + (size_t)(nn - 2)]);
                    x = y = 0.75 * s;
                    w = -0.4375 * s * s;
                }
                iter++;
                if (iter > 256)
                    break;
                int mm = nn - 2;
                while (mm >= l) {
                    z = H[(size_t)mm * n + (size_t)mm];
                    r = x - z;
                    s = y - z;
                    p = (r * s - w) / H[(size_t)(mm + 1) * n + (size_t)mm] + H[(size_t)mm * n + (size_t)(mm + 1)];
                    q = H[(size_t)(mm + 1) * n + (size_t)(mm + 1)] - z - r - s;
                    r = H[(size_t)(mm + 2) * n + (size_t)(mm + 1)];
                    s = fabs(p) + fabs(q) + fabs(r);
                    p /= s; q /= s; r /= s;
                    if (mm == l) break;
                    if (fabs(H[(size_t)mm * n + (size_t)(mm - 1)]) * (fabs(q) + fabs(r)) <
                        eps * (fabs(p) * (fabs(H[(size_t)(mm - 1) * n + (size_t)(mm - 1)]) + fabs(z) + fabs(H[(size_t)(mm + 1) * n + (size_t)(mm + 1)]))))
                        break;
                    mm--;
                }
                for (int ii = mm + 2; ii <= nn; ii++) {
                    H[(size_t)ii * n + (size_t)(ii - 2)] = 0.0;
                    if (ii > mm + 2)
                        H[(size_t)ii * n + (size_t)(ii - 3)] = 0.0;
                }
                for (int kk = mm; kk <= nn - 1; kk++) {
                    int notlast = (kk != nn - 1);
                    if (kk != mm) {
                        p = H[(size_t)kk * n + (size_t)(kk - 1)];
                        q = H[(size_t)(kk + 1) * n + (size_t)(kk - 1)];
                        r = notlast ? H[(size_t)(kk + 2) * n + (size_t)(kk - 1)] : 0.0;
                        x = fabs(p) + fabs(q) + fabs(r);
                        if (x == 0.0) continue;
                        p /= x; q /= x; r /= x;
                    }
                    s = sqrt(p * p + q * q + r * r);
                    if (p < 0.0) s = -s;
                    if (s != 0.0) {
                        if (kk != mm)
                            H[(size_t)kk * n + (size_t)(kk - 1)] = -s * x;
                        else if (l != mm)
                            H[(size_t)kk * n + (size_t)(kk - 1)] = -H[(size_t)kk * n + (size_t)(kk - 1)];
                        p += s;
                        x = p / s;
                        y = q / s;
                        z = r / s;
                        q /= p;
                        r /= p;
                        for (int jj = kk; jj < (int)n; jj++) {
                            p = H[(size_t)kk * n + (size_t)jj] + q * H[(size_t)(kk + 1) * n + (size_t)jj];
                            if (notlast) {
                                p += r * H[(size_t)(kk + 2) * n + (size_t)jj];
                                H[(size_t)(kk + 2) * n + (size_t)jj] -= p * z;
                            }
                            H[(size_t)kk * n + (size_t)jj] -= p * x;
                            H[(size_t)(kk + 1) * n + (size_t)jj] -= p * y;
                        }
                        int rlim = nn < kk + 3 ? nn : kk + 3;
                        for (int ii = 0; ii <= rlim; ii++) {
                            p = x * H[(size_t)ii * n + (size_t)kk] + y * H[(size_t)ii * n + (size_t)(kk + 1)];
                            if (notlast) {
                                p += z * H[(size_t)ii * n + (size_t)(kk + 2)];
                                H[(size_t)ii * n + (size_t)(kk + 2)] -= p * r;
                            }
                            H[(size_t)ii * n + (size_t)kk] -= p;
                            H[(size_t)ii * n + (size_t)(kk + 1)] -= p * q;
                        }
                        if (want_vec) {
                            for (int ii = low; ii <= high; ii++) {
                                p = x * Z[(size_t)ii * n + (size_t)kk] + y * Z[(size_t)ii * n + (size_t)(kk + 1)];
                                if (notlast) {
                                    p += z * Z[(size_t)ii * n + (size_t)(kk + 2)];
                                    Z[(size_t)ii * n + (size_t)(kk + 2)] -= p * r;
                                }
                                Z[(size_t)ii * n + (size_t)kk] -= p;
                                Z[(size_t)ii * n + (size_t)(kk + 1)] -= p * q;
                            }
                        }
                    }
                }
            }
        }

        /* Back-substitute eigenvectors of upper quasi-triangular Schur matrix H. */
        if (want_vec && vr_out && vi_out && norm != 0.0) {
            for (int c = (int)n - 1; c >= 0; c--) {
                p = wr_out[c];
                q = wi_out[c];
                if (q == 0.0) {
                    int l2 = c;
                    H[(size_t)c * n + (size_t)c] = 1.0;
                    for (int ii = c - 1; ii >= 0; ii--) {
                        double w = H[(size_t)ii * n + (size_t)ii] - p;
                        double r2 = 0.0;
                        for (int jj = l2; jj <= c; jj++)
                            r2 += H[(size_t)ii * n + (size_t)jj] * H[(size_t)jj * n + (size_t)c];
                        if (wi_out[ii] < 0.0) {
                            z = w;
                            s = r2;
                        } else {
                            l2 = ii;
                            if (wi_out[ii] == 0.0) {
                                H[(size_t)ii * n + (size_t)c] = w != 0.0 ? -r2 / w : -r2 / (eps * norm);
                            } else {
                                double x = H[(size_t)ii * n + (size_t)(ii + 1)];
                                double y = H[(size_t)(ii + 1) * n + (size_t)ii];
                                double q2 = (wr_out[ii] - p) * (wr_out[ii] - p) + wi_out[ii] * wi_out[ii];
                                double t = (x * s - z * r2) / q2;
                                H[(size_t)ii * n + (size_t)c] = t;
                                if (fabs(x) > fabs(z))
                                    H[(size_t)(ii + 1) * n + (size_t)c] = (-r2 - w * t) / x;
                                else
                                    H[(size_t)(ii + 1) * n + (size_t)c] = (-s - y * t) / z;
                            }
                            double t = fabs(H[(size_t)ii * n + (size_t)c]);
                            if ((eps * t) * t > 1.0)
                                for (int jj = ii; jj <= c; jj++) H[(size_t)jj * n + (size_t)c] /= t;
                        }
                    }
                } else if (q < 0.0) {
                    int l2 = c - 1;
                    if (fabs(H[(size_t)c * n + (size_t)(c - 1)]) > fabs(H[(size_t)(c - 1) * n + (size_t)c])) {
                        H[(size_t)(c - 1) * n + (size_t)(c - 1)] = q / H[(size_t)c * n + (size_t)(c - 1)];
                        H[(size_t)(c - 1) * n + (size_t)c] = -(H[(size_t)c * n + (size_t)c] - p) / H[(size_t)c * n + (size_t)(c - 1)];
                    } else {
                        cdiv(0.0, -H[(size_t)(c - 1) * n + (size_t)c], H[(size_t)(c - 1) * n + (size_t)(c - 1)] - p, q,
                            &H[(size_t)(c - 1) * n + (size_t)(c - 1)], &H[(size_t)(c - 1) * n + (size_t)c]);
                    }
                    H[(size_t)c * n + (size_t)(c - 1)] = 0.0;
                    H[(size_t)c * n + (size_t)c] = 1.0;
                    for (int ii = c - 2; ii >= 0; ii--) {
                        double ra = 0.0, sa = 0.0;
                        for (int jj = l2; jj <= c; jj++) {
                            ra += H[(size_t)ii * n + (size_t)jj] * H[(size_t)jj * n + (size_t)(c - 1)];
                            sa += H[(size_t)ii * n + (size_t)jj] * H[(size_t)jj * n + (size_t)c];
                        }
                        double w = H[(size_t)ii * n + (size_t)ii] - p;
                        if (wi_out[ii] < 0.0) {
                            z = w;
                            r = ra;
                            s = sa;
                        } else {
                            l2 = ii;
                            if (wi_out[ii] == 0.0) {
                                cdiv(-ra, -sa, w, q, &H[(size_t)ii * n + (size_t)(c - 1)], &H[(size_t)ii * n + (size_t)c]);
                            } else {
                                double x = H[(size_t)ii * n + (size_t)(ii + 1)];
                                double y = H[(size_t)(ii + 1) * n + (size_t)ii];
                                double vr = (wr_out[ii] - p) * (wr_out[ii] - p) + wi_out[ii] * wi_out[ii] - q * q;
                                double vi = (wr_out[ii] - p) * 2.0 * q;
                                if (vr == 0.0 && vi == 0.0)
                                    vr = eps * norm * (fabs(w) + fabs(q) + fabs(x) + fabs(y) + fabs(z));
                                cdiv(x * r - z * ra + q * sa, x * s - z * sa - q * ra, vr, vi,
                                    &H[(size_t)ii * n + (size_t)(c - 1)], &H[(size_t)ii * n + (size_t)c]);
                                if (fabs(x) > fabs(z) + fabs(q)) {
                                    H[(size_t)(ii + 1) * n + (size_t)(c - 1)] = (-ra - w * H[(size_t)ii * n + (size_t)(c - 1)] + q * H[(size_t)ii * n + (size_t)c]) / x;
                                    H[(size_t)(ii + 1) * n + (size_t)c] = (-sa - w * H[(size_t)ii * n + (size_t)c] - q * H[(size_t)ii * n + (size_t)(c - 1)]) / x;
                                } else {
                                    cdiv(-r - y * H[(size_t)ii * n + (size_t)(c - 1)], -s - y * H[(size_t)ii * n + (size_t)c], z, q,
                                        &H[(size_t)(ii + 1) * n + (size_t)(c - 1)], &H[(size_t)(ii + 1) * n + (size_t)c]);
                                }
                            }
                            double t = fabs(H[(size_t)ii * n + (size_t)(c - 1)]) > fabs(H[(size_t)ii * n + (size_t)c])
                                ? fabs(H[(size_t)ii * n + (size_t)(c - 1)]) : fabs(H[(size_t)ii * n + (size_t)c]);
                            if ((eps * t) * t > 1.0) {
                                for (int jj = ii; jj <= c; jj++) {
                                    H[(size_t)jj * n + (size_t)(c - 1)] /= t;
                                    H[(size_t)jj * n + (size_t)c] /= t;
                                }
                            }
                        }
                    }
                }
            }

            /* Multiply Z * H and undo balancing scale, then normalize unit vectors. */
            for (j = n; j-- > 0;) {
                int m2 = j < (size_t)high ? (int)j : high;
                for (i = 0; i < n; i++) {
                    double zv = 0.0;
                    for (k = 0; k <= (size_t)m2; k++)
                        zv += Z[i * n + k] * H[k * n + j];
                    Z[i * n + j] = zv * scale[i];
                }
            }
            for (j = 0; j < n;) {
                if (wi_out[j] == 0.0) {
                    double s2 = 0.0;
                    for (i = 0; i < n; i++) s2 += Z[i * n + j] * Z[i * n + j];
                    double inv = s2 > 0.0 ? 1.0 / sqrt(s2) : 0.0;
                    for (i = 0; i < n; i++) {
                        vr_out[i * n + j] = Z[i * n + j] * inv;
                        vi_out[i * n + j] = 0.0;
                    }
                    j++;
                } else {
                    double s2 = 0.0;
                    for (i = 0; i < n; i++)
                        s2 += Z[i * n + j] * Z[i * n + j] + Z[i * n + (j + 1u)] * Z[i * n + (j + 1u)];
                    double inv = s2 > 0.0 ? 1.0 / sqrt(s2) : 0.0;
                    for (i = 0; i < n; i++) {
                        double re = Z[i * n + j] * inv;
                        double im = Z[i * n + (j + 1u)] * inv;
                        vr_out[i * n + j] = re;
                        vi_out[i * n + j] = im;
                        vr_out[i * n + (j + 1u)] = re;
                        vi_out[i * n + (j + 1u)] = -im;
                    }
                    j += 2u;
                }
            }
        }
    }

    free(scale);
    free(ort);
    free(Z);
    free(H);
    return LAK_OK;
}

int lak_lstsq_f64(size_t m, size_t n, size_t nrhs, const double* a, const double* b, double rcond,
    double* x_out, double* res_out, size_t* rank_out, double* s_out)
{
    size_t k = m < n ? m : n;
    double *u = NULL, *s = NULL, *vt = NULL, *utb = NULL;
    size_t i, j, r, rank = 0;
    int rc;

    if (k == 0 || nrhs == 0) {
        if (x_out && n && nrhs) memset(x_out, 0, n * nrhs * sizeof(double));
        if (res_out && nrhs) memset(res_out, 0, nrhs * sizeof(double));
        if (rank_out) *rank_out = 0;
        return LAK_OK;
    }
    if (!a || !b || !x_out || m > SIZE_MAX / n || m > SIZE_MAX / nrhs || n > SIZE_MAX / nrhs)
        return LAK_EINVAL;
    u = (double*)calloc(m * k, sizeof(double));
    s = s_out ? s_out : (double*)calloc(k, sizeof(double));
    vt = (double*)calloc(k * n, sizeof(double));
    utb = (double*)calloc(k * nrhs, sizeof(double));
    if (!u || !s || !vt || !utb) {
        free(u);
        if (!s_out) free(s);
        free(vt);
        free(utb);
        return LAK_ENOMEM;
    }
    if (s_out) memset(s_out, 0, k * sizeof(double));
    rc = lak_svd_f64(m, n, a, 0, 1, u, s, vt);
    if (rc != LAK_OK) {
        free(u);
        if (!s_out) free(s);
        free(vt);
        free(utb);
        return rc;
    }
    {
        double cutoff = (rcond < 0.0 ? DBL_EPSILON * (double)(m > n ? m : n) : rcond) * s[0];
        for (i = 0; i < k; i++)
            if (s[i] > cutoff)
                rank++;
        /* utb = U^T * B (k x nrhs). */
        lak_gemm_f64(k, nrhs, m, 1.0, u, 1, (int64_t)k, b, (int64_t)nrhs, 1, 0.0, utb, (int64_t)nrhs, 1, 0);
        for (i = 0; i < k; i++) {
            double invs = s[i] > cutoff ? 1.0 / s[i] : 0.0;
            for (r = 0; r < nrhs; r++)
                utb[i * nrhs + r] *= invs;
        }
        /* X = V * utb = Vt^T * utb (n x nrhs). */
        lak_gemm_f64(n, nrhs, k, 1.0, vt, 1, (int64_t)n, utb, (int64_t)nrhs, 1, 0.0, x_out, (int64_t)nrhs, 1, 0);

        if (res_out) {
            if (m > n && rank == n) {
                double* ax = (double*)malloc(m * nrhs * sizeof(double));
                if (!ax) {
                    free(u);
                    if (!s_out) free(s);
                    free(vt);
                    free(utb);
                    return LAK_ENOMEM;
                }
                lak_gemm_f64(m, nrhs, n, 1.0, a, (int64_t)n, 1, x_out, (int64_t)nrhs, 1, 0.0, ax, (int64_t)nrhs, 1, 0);
                for (r = 0; r < nrhs; r++) {
                    double ss = 0.0;
                    for (j = 0; j < m; j++) {
                        double d = b[j * nrhs + r] - ax[j * nrhs + r];
                        ss += d * d;
                    }
                    res_out[r] = ss;
                }
                free(ax);
            }
        }
    }
    if (rank_out)
        *rank_out = rank;
    free(u);
    if (!s_out) free(s);
    free(vt);
    free(utb);
    return LAK_OK;
}

int lak_pinv_f64(size_t m, size_t n, const double* a, double rcond, double* out)
{
    size_t k = m < n ? m : n;
    double *u = NULL, *s = NULL, *vt = NULL;
    size_t i, j;
    int rc;

    if (m == 0 || n == 0)
        return LAK_OK;
    if (!a || !out || m > SIZE_MAX / n)
        return LAK_EINVAL;
    u = (double*)calloc(m * k, sizeof(double));
    s = (double*)calloc(k, sizeof(double));
    vt = (double*)calloc(k * n, sizeof(double));
    if (!u || !s || !vt) {
        free(u); free(s); free(vt);
        return LAK_ENOMEM;
    }
    rc = lak_svd_f64(m, n, a, 0, 1, u, s, vt);
    if (rc == LAK_OK) {
        double cutoff = (rcond < 0.0 ? DBL_EPSILON * (double)(m > n ? m : n) : rcond) * s[0];
        for (i = 0; i < k; i++) {
            double invs = s[i] > cutoff ? 1.0 / s[i] : 0.0;
            for (j = 0; j < n; j++)
                vt[i * n + j] *= invs;
        }
        /* pinv = Vt^T @ U^T (n x m). */
        lak_gemm_f64(n, m, k, 1.0, vt, 1, (int64_t)n, u, 1, (int64_t)k, 0.0, out, (int64_t)m, 1, 0);
    }
    free(vt);
    free(s);
    free(u);
    return rc;
}

int lak_norm_f64(size_t m, size_t n, const double* a, int is_vec, int kind, double p_ord, double* out)
{
    size_t i, j, k;
    if (!out)
        return LAK_EINVAL;
    if (is_vec) {
        size_t len = m;
        double acc = 0.0, scale = 0.0;
        if (len == 0) {
            *out = (kind == LAK_NORM_NEGINF) ? HUGE_VAL : 0.0;
            return LAK_OK;
        }
        if (kind == LAK_NORM_2 || kind == LAK_NORM_FRO) {
            double ssq = 1.0;
            for (i = 0; i < len; i++) {
                double av = fabs(a[i]);
                if (isnan(av)) { *out = (double)NAN; return LAK_OK; }
                if (isinf(av)) { *out = HUGE_VAL; return LAK_OK; }
                if (av != 0.0) {
                    if (scale < av) {
                        double r = scale / av;
                        ssq = 1.0 + ssq * r * r;
                        scale = av;
                    } else {
                        double r = av / scale;
                        ssq += r * r;
                    }
                }
            }
            *out = scale * sqrt(ssq);
            return LAK_OK;
        }
        if (kind == LAK_NORM_INF) {
            double mx = 0.0;
            for (i = 0; i < len; i++) {
                double av = fabs(a[i]);
                if (isnan(av)) { *out = (double)NAN; return LAK_OK; }
                if (av > mx) mx = av;
            }
            *out = mx;
            return LAK_OK;
        }
        if (kind == LAK_NORM_NEGINF) {
            double mn = HUGE_VAL;
            for (i = 0; i < len; i++) {
                double av = fabs(a[i]);
                if (isnan(av)) { *out = (double)NAN; return LAK_OK; }
                if (av < mn) mn = av;
            }
            *out = mn;
            return LAK_OK;
        }
        if (kind == LAK_NORM_1) {
            for (i = 0; i < len; i++) acc += fabs(a[i]);
            *out = acc;
            return LAK_OK;
        }
        if (p_ord == 0.0) {
            size_t nz = 0;
            for (i = 0; i < len; i++) {
                if (isnan(a[i])) { *out = (double)NAN; return LAK_OK; }
                if (a[i] != 0.0) nz++;
            }
            *out = (double)nz;
            return LAK_OK;
        }
        for (i = 0; i < len; i++) {
            double av = fabs(a[i]);
            if (isnan(av)) { *out = (double)NAN; return LAK_OK; }
            acc += pow(av, p_ord);
        }
        *out = pow(acc, 1.0 / p_ord);
        return LAK_OK;
    }

    /* Matrix norm. */
    if (m == 0 || n == 0) {
        *out = (kind == LAK_NORM_NEG2 || kind == LAK_NORM_NEGINF || kind == LAK_NORM_NEG1) ? HUGE_VAL : 0.0;
        return LAK_OK;
    }
    if (kind == LAK_NORM_FRO) {
        return lak_norm_f64(m * n, 1u, a, 1, LAK_NORM_2, 2.0, out);
    }
    if (kind == LAK_NORM_1 || kind == LAK_NORM_NEG1) {
        double best = kind == LAK_NORM_1 ? 0.0 : HUGE_VAL;
        for (j = 0; j < n; j++) {
            double cs = 0.0;
            for (i = 0; i < m; i++) cs += fabs(a[i * n + j]);
            if (isnan(cs)) { *out = (double)NAN; return LAK_OK; }
            if (kind == LAK_NORM_1 ? (cs > best) : (cs < best)) best = cs;
        }
        *out = best;
        return LAK_OK;
    }
    if (kind == LAK_NORM_INF || kind == LAK_NORM_NEGINF) {
        double best = kind == LAK_NORM_INF ? 0.0 : HUGE_VAL;
        for (i = 0; i < m; i++) {
            double rs = 0.0;
            for (j = 0; j < n; j++) rs += fabs(a[i * n + j]);
            if (isnan(rs)) { *out = (double)NAN; return LAK_OK; }
            if (kind == LAK_NORM_INF ? (rs > best) : (rs < best)) best = rs;
        }
        *out = best;
        return LAK_OK;
    }
    if (kind == LAK_NORM_2 || kind == LAK_NORM_NEG2 || kind == LAK_NORM_NUC) {
        double* s;
        int rc;
        k = m < n ? m : n;
        s = (double*)calloc(k, sizeof(double));
        if (!s) return LAK_ENOMEM;
        rc = lak_svd_f64(m, n, a, 0, 0, NULL, s, NULL);
        if (rc == LAK_OK) {
            if (kind == LAK_NORM_2) *out = s[0];
            else if (kind == LAK_NORM_NEG2) *out = s[k - 1u];
            else {
                double sum = 0.0;
                for (i = 0; i < k; i++) sum += s[i];
                *out = sum;
            }
        }
        free(s);
        return rc;
    }
    return LAK_EINVAL;
}
