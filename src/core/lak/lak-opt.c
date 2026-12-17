#include "../dyn-lak.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static double opt_clamp(double x, double lo, double hi)
{
    if (x < lo) return lo;
    if (x > hi) return hi;
    return x;
}

static void opt_project_vec(size_t n, const double* lb, const double* ub, double* x)
{
    size_t i;
    for (i = 0; i < n; i++) {
        double lo = lb ? lb[i] : -HUGE_VAL;
        double hi = ub ? ub[i] : HUGE_VAL;
        x[i] = opt_clamp(x[i], lo, hi);
    }
}

static double opt_dot(size_t n, const double* a, const double* b)
{
    size_t i;
    double s = 0.0;
    for (i = 0; i < n; i++) s += a[i] * b[i];
    return s;
}

static double opt_norm2(size_t n, const double* a)
{
    return sqrt(opt_dot(n, a, a));
}

static int opt_alloc_f64(size_t count, int zero, double** out)
{
    *out = NULL;
    if (count == 0) return LAK_EINVAL;
    if (count > SIZE_MAX / sizeof(double)) return LAK_ENOMEM;
    *out = zero ? (double*)calloc(count, sizeof(double)) : (double*)malloc(count * sizeof(double));
    return *out ? LAK_OK : LAK_ENOMEM;
}

static int opt_eval_obj(size_t n, const double* x, lak_obj_fn fn, void* udata, double* f_out, size_t* nfev)
{
    double v = 0.0;
    int rc = fn(n, x, &v, udata);
    if (nfev) (*nfev)++;
    if (rc != 0) return LAK_ECALLBACK;
    if (!isfinite(v)) return LAK_EINVAL;
    *f_out = v;
    return LAK_OK;
}

static int opt_eval_grad(size_t n, const double* x, const double* lb, const double* ub,
    lak_obj_fn fn, lak_grad_fn gfn, void* udata, double f0, double* x_tmp, double* g_out,
    size_t* nfev, size_t* njev)
{
    size_t i;
    if (gfn) {
        int rc = gfn(n, x, g_out, udata);
        if (njev) (*njev)++;
        if (rc != 0) return LAK_ECALLBACK;
        for (i = 0; i < n; i++)
            if (!isfinite(g_out[i])) return LAK_EINVAL;
        return LAK_OK;
    }
    memcpy(x_tmp, x, n * sizeof(double));
    const double eps_half = 6.0554544523933429e-6;
    const double eps_fwd = 1.4901161193847656e-8;
    for (i = 0; i < n; i++) {
        double lo = lb ? lb[i] : -HUGE_VAL;
        double hi = ub ? ub[i] : HUGE_VAL;
        double xi = x[i];
        double h = eps_half * fmax(1.0, fabs(xi));
        double xp = xi + h;
        double xm = xi - h;
        if (lo == hi) {
            g_out[i] = 0.0;
            continue;
        }
        if (xm >= lo && xp <= hi) {
            double fp = 0.0, fm = 0.0;
            x_tmp[i] = xp;
            int rc = opt_eval_obj(n, x_tmp, fn, udata, &fp, nfev);
            if (rc != LAK_OK) return rc;
            x_tmp[i] = xm;
            rc = opt_eval_obj(n, x_tmp, fn, udata, &fm, nfev);
            if (rc != LAK_OK) return rc;
            g_out[i] = (fp - fm) / (xp - xm);
        } else if (xi + eps_fwd * fmax(1.0, fabs(xi)) <= hi) {
            double hf = fmin(eps_fwd * fmax(1.0, fabs(xi)), hi - xi);
            double fp = 0.0;
            x_tmp[i] = xi + hf;
            int rc = opt_eval_obj(n, x_tmp, fn, udata, &fp, nfev);
            if (rc != LAK_OK) return rc;
            g_out[i] = (fp - f0) / hf;
        } else {
            double hb = fmin(eps_fwd * fmax(1.0, fabs(xi)), xi - lo);
            double fm = 0.0;
            if (hb <= 0.0) { g_out[i] = 0.0; x_tmp[i] = xi; continue; }
            x_tmp[i] = xi - hb;
            int rc = opt_eval_obj(n, x_tmp, fn, udata, &fm, nfev);
            if (rc != LAK_OK) return rc;
            g_out[i] = (f0 - fm) / hb;
        }
        x_tmp[i] = xi;
    }
    return LAK_OK;
}

int lak_opt_brentq(lak_scalar_fn fn, void* udata, double a, double b,
    double xtol, double rtol, size_t max_iter, lak_root_res_t* out)
{
    double xpre, xcur, fpre, fcur, xblk = 0.0, fblk = 0.0, spre = 0.0, scur = 0.0;
    size_t iter, fev = 0;

    if (!fn || !out) return LAK_EINVAL;
    if (!isfinite(a) || !isfinite(b) || !isfinite(xtol) || xtol <= 0.0 || !isfinite(rtol) || rtol < 0.0)
        return LAK_EINVAL;

    memset(out, 0, sizeof *out);
    xpre = a;
    xcur = b;
    if (fn(xpre, &fpre, udata) != 0) return LAK_ECALLBACK;
    fev++;
    if (!isfinite(fpre)) return LAK_EINVAL;
    if (fpre == 0.0) {
        out->root = xpre; out->fun = 0.0; out->iterations = 0; out->function_calls = fev;
        out->converged = 1; out->status = 0; out->message = "converged";
        return LAK_OK;
    }
    if (fn(xcur, &fcur, udata) != 0) return LAK_ECALLBACK;
    fev++;
    if (!isfinite(fcur)) return LAK_EINVAL;
    if (fcur == 0.0) {
        out->root = xcur; out->fun = 0.0; out->iterations = 0; out->function_calls = fev;
        out->converged = 1; out->status = 0; out->message = "converged";
        return LAK_OK;
    }
    if ((fpre > 0.0 && fcur > 0.0) || (fpre < 0.0 && fcur < 0.0)) {
        out->root = (double)NAN; out->fun = (double)NAN; out->function_calls = fev;
        out->converged = 0; out->status = -1; out->message = "f(a) and f(b) must have different signs";
        return LAK_EINVAL;
    }

    for (iter = 0; iter < max_iter; iter++) {
        double sbis, delta, stry;
        if (fpre != 0.0 && fcur != 0.0 && ((fpre < 0.0 && fcur > 0.0) || (fpre > 0.0 && fcur < 0.0))) {
            xblk = xpre; fblk = fpre;
            spre = xcur - xpre; scur = xcur - xpre;
        }
        if (fabs(fblk) < fabs(fcur)) {
            xpre = xcur; xcur = xblk; xblk = xpre;
            fpre = fcur; fcur = fblk; fblk = fpre;
        }
        delta = (xtol + rtol * fabs(xcur)) * 0.5;
        sbis = (xblk - xcur) * 0.5;
        if (fcur == 0.0 || fabs(sbis) < delta) {
            out->root = xcur; out->fun = fcur; out->iterations = iter + 1;
            out->function_calls = fev; out->converged = 1; out->status = 0; out->message = "converged";
            return LAK_OK;
        }
        if (fabs(spre) > delta && fabs(fcur) < fabs(fpre)) {
            if (xpre == xblk) {
                stry = -fcur * (xcur - xpre) / (fcur - fpre);
            } else {
                double dpre = (fpre - fcur) / (xpre - xcur);
                double dblk = (fblk - fcur) / (xblk - xcur);
                stry = -fcur * (fblk * dblk - fpre * dpre) / (dblk * dpre * (fblk - fpre));
            }
            if (2.0 * fabs(stry) < fmin(fabs(spre), 3.0 * fabs(sbis) - delta)) {
                spre = scur; scur = stry;
            } else {
                spre = sbis; scur = sbis;
            }
        } else {
            spre = sbis; scur = sbis;
        }
        xpre = xcur; fpre = fcur;
        if (fabs(scur) > delta) xcur += scur;
        else xcur += (sbis > 0.0 ? delta : -delta);

        if (fn(xcur, &fcur, udata) != 0) return LAK_ECALLBACK;
        fev++;
        if (!isfinite(fcur)) {
            out->root = xcur; out->fun = fcur; out->iterations = iter + 1;
            out->function_calls = fev; out->converged = 0; out->status = 4; out->message = "non-finite function value";
            return LAK_OK;
        }
    }
    out->root = xcur; out->fun = fcur; out->iterations = max_iter;
    out->function_calls = fev; out->converged = 0; out->status = 1;
    out->message = "Maximum number of iterations exceeded";
    return LAK_OK;
}

int lak_opt_nelder_mead(size_t n, const double* x0, const double* lb, const double* ub,
    lak_obj_fn fn, void* udata, double xatol, double fatol, size_t max_iter, size_t max_fun,
    double* x_out, lak_min_res_t* out)
{
    double *ws = NULL, *sim, *fsim, *xbar, *xr, *xe, *xc;
    size_t i, j, fev = 0, nit = 0;
    double rho, chi, psi, sigma;
    int rc = LAK_OK;

    if (n == 0 || !x0 || !fn || !x_out || !out) return LAK_EINVAL;
    memset(out, 0, sizeof *out);
    if (n > (SIZE_MAX - 6) / 2) return LAK_ENOMEM;
    size_t n1 = n + 1u;
    if (n1 > SIZE_MAX / n) return LAK_ENOMEM;
    size_t sim_len = n1 * n;
    if (sim_len > SIZE_MAX - n1 - 4u * n) return LAK_ENOMEM;
    if (opt_alloc_f64(sim_len + n1 + 4u * n, 0, &ws) != LAK_OK) return LAK_ENOMEM;

    sim = ws;
    fsim = ws + sim_len;
    xbar = fsim + n1;
    xr = xbar + n;
    xe = xr + n;
    xc = xe + n;

    if (n == 1) {
        rho = 1.0; chi = 2.0; psi = 0.5; sigma = 0.5;
    } else {
        double dn = (double)n;
        rho = 1.0;
        chi = 1.0 + 2.0 / dn;
        psi = 0.75 - 1.0 / (2.0 * dn);
        sigma = 1.0 - 1.0 / dn;
    }

    for (j = 0; j < n; j++) sim[j] = x0[j];
    opt_project_vec(n, lb, ub, sim);
    rc = opt_eval_obj(n, sim, fn, udata, &fsim[0], &fev);
    if (rc != LAK_OK) goto done;

    for (i = 0; i < n; i++) {
        double* v = sim + (i + 1u) * n;
        double delta;
        memcpy(v, sim, n * sizeof(double));
        delta = (sim[i] != 0.0) ? (0.05 * sim[i]) : 0.00025;
        v[i] += delta;
        if ((ub && v[i] > ub[i]) || (lb && v[i] < lb[i])) {
            v[i] = sim[i] - delta;
            if ((ub && v[i] > ub[i]) || (lb && v[i] < lb[i])) {
                double lo = lb ? lb[i] : -HUGE_VAL;
                double hi = ub ? ub[i] : HUGE_VAL;
                v[i] = opt_clamp(sim[i] + 0.5 * (hi - lo), lo, hi);
                if (v[i] == sim[i]) v[i] = lo;
            }
        }
        opt_project_vec(n, lb, ub, v);
        if (fev >= max_fun) {
            fsim[i + 1u] = fsim[0];
        } else {
            rc = opt_eval_obj(n, v, fn, udata, &fsim[i + 1u], &fev);
            if (rc != LAK_OK) goto done;
        }
    }

    while (nit < max_iter && fev < max_fun) {
        double max_xdiff = 0.0, max_fdiff = 0.0;
        int shrink = 0;

        for (i = 1; i <= n; i++) {
            double key_f = fsim[i];
            size_t k = i;
            memcpy(xr, sim + i * n, n * sizeof(double));
            while (k > 0 && fsim[k - 1u] > key_f) {
                fsim[k] = fsim[k - 1u];
                memcpy(sim + k * n, sim + (k - 1u) * n, n * sizeof(double));
                k--;
            }
            fsim[k] = key_f;
            memcpy(sim + k * n, xr, n * sizeof(double));
        }

        for (i = 1; i <= n; i++) {
            double df = fabs(fsim[0] - fsim[i]);
            if (df > max_fdiff) max_fdiff = df;
            for (j = 0; j < n; j++) {
                double dx = fabs(sim[i * n + j] - sim[j]);
                if (dx > max_xdiff) max_xdiff = dx;
            }
        }
        if (max_xdiff <= xatol && max_fdiff <= fatol) {
            out->success = 1;
            out->status = 0;
            out->message = "Optimization terminated successfully.";
            break;
        }

        nit++;
        memset(xbar, 0, n * sizeof(double));
        for (i = 0; i < n; i++) {
            const double *si = sim + i * n;
            for (j = 0; j < n; j++)
                xbar[j] += si[j];
        }
        {
            double inv_n = 1.0 / (double)n;
            for (j = 0; j < n; j++) xbar[j] *= inv_n;
        }

        {
            const double *sn = sim + n * n;
            double c_ref = 1.0 + rho;
            for (j = 0; j < n; j++)
                xr[j] = c_ref * xbar[j] - rho * sn[j];
        }
        opt_project_vec(n, lb, ub, xr);
        double fxr = 0.0;
        rc = opt_eval_obj(n, xr, fn, udata, &fxr, &fev);
        if (rc != LAK_OK) goto done;

        if (fxr < fsim[0]) {
            double fxe = 0.0;
            for (j = 0; j < n; j++)
                xe[j] = (1.0 + rho * chi) * xbar[j] - rho * chi * sim[n * n + j];
            opt_project_vec(n, lb, ub, xe);
            if (fev < max_fun) {
                rc = opt_eval_obj(n, xe, fn, udata, &fxe, &fev);
                if (rc != LAK_OK) goto done;
                if (fxe < fxr) {
                    memcpy(sim + n * n, xe, n * sizeof(double));
                    fsim[n] = fxe;
                    continue;
                }
            }
            memcpy(sim + n * n, xr, n * sizeof(double));
            fsim[n] = fxr;
        } else if (fxr < fsim[n - 1u]) {
            memcpy(sim + n * n, xr, n * sizeof(double));
            fsim[n] = fxr;
        } else {
            double fxc = 0.0;
            if (fxr < fsim[n]) {
                for (j = 0; j < n; j++)
                    xc[j] = (1.0 + psi * rho) * xbar[j] - psi * rho * sim[n * n + j];
                opt_project_vec(n, lb, ub, xc);
                if (fev < max_fun) {
                    rc = opt_eval_obj(n, xc, fn, udata, &fxc, &fev);
                    if (rc != LAK_OK) goto done;
                    if (fxc <= fxr) {
                        memcpy(sim + n * n, xc, n * sizeof(double));
                        fsim[n] = fxc;
                    } else shrink = 1;
                }
            } else {
                for (j = 0; j < n; j++)
                    xc[j] = (1.0 - psi) * xbar[j] + psi * sim[n * n + j];
                opt_project_vec(n, lb, ub, xc);
                if (fev < max_fun) {
                    rc = opt_eval_obj(n, xc, fn, udata, &fxc, &fev);
                    if (rc != LAK_OK) goto done;
                    if (fxc < fsim[n]) {
                        memcpy(sim + n * n, xc, n * sizeof(double));
                        fsim[n] = fxc;
                    } else shrink = 1;
                }
            }
            if (shrink) {
                for (i = 1; i <= n && fev < max_fun; i++) {
                    for (j = 0; j < n; j++)
                        sim[i * n + j] = sim[j] + sigma * (sim[i * n + j] - sim[j]);
                    opt_project_vec(n, lb, ub, sim + i * n);
                    rc = opt_eval_obj(n, sim + i * n, fn, udata, &fsim[i], &fev);
                    if (rc != LAK_OK) goto done;
                }
            }
        }
    }

    size_t best = 0;
    for (i = 1; i <= n; i++)
        if (fsim[i] < fsim[best]) best = i;
    memcpy(x_out, sim + best * n, n * sizeof(double));
    out->fun = fsim[best];
    out->nit = nit;
    out->nfev = fev;
    if (!out->success) {
        out->status = (fev >= max_fun) ? 1 : 2;
        out->message = (fev >= max_fun) ? "Maximum number of function evaluations exceeded." : "Maximum number of iterations exceeded.";
    }
done:
    free(ws);
    return rc;
}

static int powell_line_eval(size_t n, const double* p0, const double* dir, double alpha,
    const double* lb, const double* ub, lak_obj_fn fn, void* udata, double* x_tmp, double* f_out, size_t* nfev)
{
    size_t j;
    if (lb && ub) {
        for (j = 0; j < n; j++)
            x_tmp[j] = opt_clamp(p0[j] + alpha * dir[j], lb[j], ub[j]);
    } else if (lb) {
        for (j = 0; j < n; j++) {
            double v = p0[j] + alpha * dir[j];
            x_tmp[j] = v < lb[j] ? lb[j] : v;
        }
    } else if (ub) {
        for (j = 0; j < n; j++) {
            double v = p0[j] + alpha * dir[j];
            x_tmp[j] = v > ub[j] ? ub[j] : v;
        }
    } else {
        for (j = 0; j < n; j++)
            x_tmp[j] = p0[j] + alpha * dir[j];
    }
    return opt_eval_obj(n, x_tmp, fn, udata, f_out, nfev);
}

static int powell_brent1d(size_t n, const double* p0, const double* dir, const double* lb, const double* ub,
    lak_obj_fn fn, void* udata, double* x_tmp, double* f_cur, double* alpha_out, size_t* nfev, size_t max_fun)
{
    double alo = -HUGE_VAL, ahi = HUGE_VAL, dir_norm;
    double ax = 0.0, bx = 0.0, cx = 0.0, fa = *f_cur, fb = 0.0, fc = 0.0;
    size_t j;

    dir_norm = opt_norm2(n, dir);
    if (dir_norm <= 1e-15) { *alpha_out = 0.0; return LAK_OK; }

    if (lb || ub) {
        for (j = 0; j < n; j++) {
            double d = dir[j];
            if (fabs(d) <= 1e-15) continue;
            double l = lb ? lb[j] : -HUGE_VAL;
            double u = ub ? ub[j] : HUGE_VAL;
            if (d > 0.0) {
                if (isfinite(l)) alo = fmax(alo, (l - p0[j]) / d);
                if (isfinite(u)) ahi = fmin(ahi, (u - p0[j]) / d);
            } else {
                if (isfinite(u)) alo = fmax(alo, (u - p0[j]) / d);
                if (isfinite(l)) ahi = fmin(ahi, (l - p0[j]) / d);
            }
        }
    }
    if (alo > 0.0) alo = 0.0;
    if (ahi < 0.0) ahi = 0.0;
    if (ahi - alo <= 1e-15) { *alpha_out = 0.0; return LAK_OK; }

    double step = 0.1 / dir_norm;
    if (step > 0.25 * (ahi - alo)) step = 0.25 * (ahi - alo);
    if (step <= 0.0) step = 1e-4;

    int rc;
    bx = opt_clamp(step, alo, ahi);
    if (bx == 0.0) bx = opt_clamp(-step, alo, ahi);
    if (bx == 0.0) { *alpha_out = 0.0; return LAK_OK; }
    if (*nfev >= max_fun) { *alpha_out = 0.0; return LAK_OK; }
    rc = powell_line_eval(n, p0, dir, bx, lb, ub, fn, udata, x_tmp, &fb, nfev);
    if (rc != LAK_OK) return rc;

    if (fb > fa) {
        double t = ax; ax = bx; bx = t;
        t = fa; fa = fb; fb = t;
    }
    const double gold = 1.6180339887498949;
    cx = bx + gold * (bx - ax);
    cx = opt_clamp(cx, alo, ahi);
    if (cx == bx) {
        if (fb < fa) { *alpha_out = bx; *f_cur = fb; }
        else *alpha_out = 0.0;
        return LAK_OK;
    }
    if (*nfev >= max_fun) { *alpha_out = (fb < fa) ? bx : ax; *f_cur = (fb < fa) ? fb : fa; return LAK_OK; }
    rc = powell_line_eval(n, p0, dir, cx, lb, ub, fn, udata, x_tmp, &fc, nfev);
    if (rc != LAK_OK) return rc;

    size_t br_iter = 0;
    while (fb > fc && br_iter < 40 && *nfev < max_fun) {
        double u = cx + gold * (cx - bx);
        u = opt_clamp(u, alo, ahi);
        if (u == cx) break;
        double fu = 0.0;
        rc = powell_line_eval(n, p0, dir, u, lb, ub, fn, udata, x_tmp, &fu, nfev);
        if (rc != LAK_OK) return rc;
        ax = bx; bx = cx; cx = u;
        fa = fb; fb = fc; fc = fu;
        br_iter++;
    }

    double a = fmin(ax, cx), b = fmax(ax, cx);
    double x = bx, w = bx, v = bx, fx = fb, fw = fb, fv = fb;
    double d_step = 0.0, e_step = 0.0;
    const double cg = 0.3819660112501051;
    for (br_iter = 0; br_iter < 60 && *nfev < max_fun; br_iter++) {
        double xm = 0.5 * (a + b);
        double tol1 = 1e-8 * fabs(x) + 1e-11;
        double tol2 = 2.0 * tol1;
        if (fabs(x - xm) <= (tol2 - 0.5 * (b - a))) break;
        int do_gold = 1;
        double u;
        if (fabs(e_step) > tol1) {
            double r = (x - w) * (fx - fv);
            double q = (x - v) * (fx - fw);
            double p = (x - v) * q - (x - w) * r;
            q = 2.0 * (q - r);
            if (q > 0.0) p = -p;
            else q = -q;
            double etemp = e_step;
            e_step = d_step;
            if (fabs(p) < fabs(0.5 * q * etemp) && p > q * (a - x) && p < q * (b - x)) {
                d_step = p / q;
                u = x + d_step;
                if ((u - a) < tol2 || (b - u) < tol2) d_step = (xm - x >= 0.0) ? tol1 : -tol1;
                do_gold = 0;
            }
        }
        if (do_gold) {
            e_step = (x >= xm) ? (a - x) : (b - x);
            d_step = cg * e_step;
        }
        u = (fabs(d_step) >= tol1) ? (x + d_step) : (x + (d_step >= 0.0 ? tol1 : -tol1));
        u = opt_clamp(u, alo, ahi);
        double fu = 0.0;
        rc = powell_line_eval(n, p0, dir, u, lb, ub, fn, udata, x_tmp, &fu, nfev);
        if (rc != LAK_OK) return rc;
        if (fu <= fx) {
            if (u >= x) a = x; else b = x;
            v = w; fv = fw; w = x; fw = fx; x = u; fx = fu;
        } else {
            if (u < x) a = u; else b = u;
            if (fu <= fw || w == x) { v = w; fv = fw; w = u; fw = fu; }
            else if (fu <= fv || v == x || v == w) { v = u; fv = fu; }
        }
    }
    if (fx < *f_cur) { *alpha_out = x; *f_cur = fx; }
    else *alpha_out = 0.0;
    return LAK_OK;
}

int lak_opt_powell(size_t n, const double* x0, const double* lb, const double* ub,
    lak_obj_fn fn, void* udata, double xtol, double ftol, size_t max_iter, size_t max_fun,
    double* x_out, lak_min_res_t* out)
{
    double *ws = NULL, *dirs, *x, *x1, *x2, *xtmp, *dnew;
    double fx = 0.0;
    size_t i, j, fev = 0, nit = 0;
    int rc = LAK_OK;

    if (n == 0 || !x0 || !fn || !x_out || !out) return LAK_EINVAL;
    memset(out, 0, sizeof *out);
    if (n > (SIZE_MAX - 5) / n) return LAK_ENOMEM;
    size_t nn = n * n;
    if (nn > SIZE_MAX - 5u * n) return LAK_ENOMEM;
    if (opt_alloc_f64(nn + 5u * n, 1, &ws) != LAK_OK) return LAK_ENOMEM;

    dirs = ws;
    x = dirs + nn;
    x1 = x + n;
    x2 = x1 + n;
    xtmp = x2 + n;
    dnew = xtmp + n;

    for (i = 0; i < n; i++) dirs[i * n + i] = 1.0;
    memcpy(x, x0, n * sizeof(double));
    opt_project_vec(n, lb, ub, x);
    rc = opt_eval_obj(n, x, fn, udata, &fx, &fev);
    if (rc != LAK_OK) goto done;

    while (nit < max_iter && fev < max_fun) {
        double fx0 = fx, big_dec = 0.0;
        size_t big_idx = 0;
        memcpy(x1, x, n * sizeof(double));
        nit++;

        for (i = 0; i < n && fev < max_fun; i++) {
            double fprev = fx, alpha = 0.0;
            rc = powell_brent1d(n, x, dirs + i * n, lb, ub, fn, udata, xtmp, &fx, &alpha, &fev, max_fun);
            if (rc != LAK_OK) goto done;
            for (j = 0; j < n; j++)
                x[j] = opt_clamp(x[j] + alpha * dirs[i * n + j], lb ? lb[j] : -HUGE_VAL, ub ? ub[j] : HUGE_VAL);
            if (fprev - fx > big_dec) {
                big_dec = fprev - fx;
                big_idx = i;
            }
        }

        double max_dx = 0.0;
        for (j = 0; j < n; j++) max_dx = fmax(max_dx, fabs(x[j] - x1[j]));
        if (2.0 * fabs(fx0 - fx) <= ftol * (fabs(fx0) + fabs(fx)) + 1e-20 && max_dx <= xtol) {
            out->success = 1;
            out->status = 0;
            out->message = "Optimization terminated successfully.";
            break;
        }

        for (j = 0; j < n; j++) {
            dnew[j] = x[j] - x1[j];
            x2[j] = opt_clamp(2.0 * x[j] - x1[j], lb ? lb[j] : -HUGE_VAL, ub ? ub[j] : HUGE_VAL);
        }
        double fx2 = fx;
        if (fev < max_fun) {
            rc = opt_eval_obj(n, x2, fn, udata, &fx2, &fev);
            if (rc != LAK_OK) goto done;
            if (fx2 < fx0) {
                double t1 = fx0 - fx - big_dec;
                double t2 = fx0 - fx2;
                double lhs = 2.0 * (fx0 - 2.0 * fx + fx2) * t1 * t1;
                double rhs = big_dec * t2 * t2;
                if (lhs < rhs && opt_norm2(n, dnew) > 1e-15 && fev < max_fun) {
                    double alpha = 0.0;
                    rc = powell_brent1d(n, x, dnew, lb, ub, fn, udata, xtmp, &fx, &alpha, &fev, max_fun);
                    if (rc != LAK_OK) goto done;
                    for (j = 0; j < n; j++)
                        x[j] = opt_clamp(x[j] + alpha * dnew[j], lb ? lb[j] : -HUGE_VAL, ub ? ub[j] : HUGE_VAL);
                    memcpy(dirs + big_idx * n, dirs + (n - 1u) * n, n * sizeof(double));
                    memcpy(dirs + (n - 1u) * n, dnew, n * sizeof(double));
                }
            }
        }
    }

    memcpy(x_out, x, n * sizeof(double));
    out->fun = fx;
    out->nit = nit;
    out->nfev = fev;
    if (!out->success) {
        out->status = (fev >= max_fun) ? 1 : 2;
        out->message = (fev >= max_fun) ? "Maximum number of function evaluations exceeded." : "Maximum number of iterations exceeded.";
    }
done:
    free(ws);
    return rc;
}

static double lbfgsb_proj_grad_norm(size_t n, const double* x, const double* g, const double* lb, const double* ub)
{
    size_t i;
    double mx = 0.0;
    for (i = 0; i < n; i++) {
        double lo = lb ? lb[i] : -HUGE_VAL;
        double hi = ub ? ub[i] : HUGE_VAL;
        double px = opt_clamp(x[i] - g[i], lo, hi);
        double d = fabs(px - x[i]);
        if (d > mx) mx = d;
    }
    return mx;
}

static int lbfgsb_eval_dir(size_t n, const double* x, const double* d, double alpha,
    const double* lb, const double* ub, lak_obj_fn fn, lak_grad_fn grad, void* udata,
    double* x_new, double* g_new, double* xtmp, double* f_out, double* dg_out,
    size_t* nfev, size_t* njev)
{
    size_t i;
    int rc;
    for (i = 0; i < n; i++)
        x_new[i] = opt_clamp(x[i] + alpha * d[i], lb ? lb[i] : -HUGE_VAL, ub ? ub[i] : HUGE_VAL);
    rc = opt_eval_obj(n, x_new, fn, udata, f_out, nfev);
    if (rc != LAK_OK) return rc;
    rc = opt_eval_grad(n, x_new, lb, ub, fn, grad, udata, *f_out, xtmp, g_new, nfev, njev);
    if (rc != LAK_OK) return rc;
    *dg_out = opt_dot(n, g_new, d);
    return LAK_OK;
}

static int lbfgsb_wolfe_zoom(size_t n, const double* x, double fx, double dg0, const double* d,
    double alo, double ahi, double flo, double fhi,
    const double* lb, const double* ub, lak_obj_fn fn, lak_grad_fn grad, void* udata,
    double* x_new, double* g_new, double* xtmp, double* f_out, int* acc_out,
    size_t* nfev, size_t* njev, size_t max_fun)
{
    const double c1 = 1e-4, c2 = 0.9;
    size_t k;
    *acc_out = 0;
    (void)fhi;
    for (k = 0; k < 12 && *nfev < max_fun; k++) {
        double aj = 0.5 * (alo + ahi);
        double fj = 0.0, dgj = 0.0;
        int rc;
        if (fabs(ahi - alo) <= 1e-14 * fmax(1.0, fabs(alo))) break;
        rc = lbfgsb_eval_dir(n, x, d, aj, lb, ub, fn, grad, udata, x_new, g_new, xtmp, &fj, &dgj, nfev, njev);
        if (rc != LAK_OK) return rc;
        if (fj > fx + c1 * aj * dg0 || fj >= flo) {
            ahi = aj;
        } else {
            if (fabs(dgj) <= -c2 * dg0) {
                *f_out = fj;
                *acc_out = 1;
                return LAK_OK;
            }
            if (dgj * (ahi - alo) >= 0.0) ahi = alo;
            alo = aj;
            flo = fj;
        }
    }
    if (flo < fx) {
        size_t i;
        for (i = 0; i < n; i++)
            x_new[i] = opt_clamp(x[i] + alo * d[i], lb ? lb[i] : -HUGE_VAL, ub ? ub[i] : HUGE_VAL);
        *f_out = flo;
        int rc = opt_eval_grad(n, x_new, lb, ub, fn, grad, udata, flo, xtmp, g_new, nfev, njev);
        if (rc != LAK_OK) return rc;
        *acc_out = 1;
    }
    return LAK_OK;
}

static int lbfgsb_strong_wolfe(size_t n, const double* x, double fx, double dg0, const double* d,
    double alpha0, double alpha_max, const double* lb, const double* ub,
    lak_obj_fn fn, lak_grad_fn grad, void* udata,
    double* x_new, double* g_new, double* xtmp, double* f_out, int* acc_out,
    size_t* nfev, size_t* njev, size_t max_fun)
{
    const double c1 = 1e-4, c2 = 0.9;
    double aprev = 0.0, fprev = fx, acur = fmin(alpha0, alpha_max);
    size_t k;
    *acc_out = 0;
    for (k = 0; k < 16 && *nfev < max_fun; k++) {
        double fcur = 0.0, dgcur = 0.0;
        int rc = lbfgsb_eval_dir(n, x, d, acur, lb, ub, fn, grad, udata, x_new, g_new, xtmp, &fcur, &dgcur, nfev, njev);
        if (rc != LAK_OK) return rc;
        if (fcur > fx + c1 * acur * dg0 || (k > 0 && fcur >= fprev)) {
            return lbfgsb_wolfe_zoom(n, x, fx, dg0, d, aprev, acur, fprev, fcur,
                lb, ub, fn, grad, udata, x_new, g_new, xtmp, f_out, acc_out, nfev, njev, max_fun);
        }
        if (fabs(dgcur) <= -c2 * dg0) {
            *f_out = fcur;
            *acc_out = 1;
            return LAK_OK;
        }
        if (dgcur >= 0.0) {
            return lbfgsb_wolfe_zoom(n, x, fx, dg0, d, acur, aprev, fcur, fprev,
                lb, ub, fn, grad, udata, x_new, g_new, xtmp, f_out, acc_out, nfev, njev, max_fun);
        }
        aprev = acur;
        fprev = fcur;
        if (acur >= alpha_max * 0.99) {
            *f_out = fcur;
            *acc_out = 1;
            return LAK_OK;
        }
        acur = fmin(2.0 * acur, alpha_max);
    }
    return LAK_OK;
}

int lak_opt_lbfgsb(size_t n, const double* x0, const double* lb, const double* ub,
    lak_obj_fn fn, lak_grad_fn grad, void* udata,
    double ftol, double gtol, size_t m_corr, size_t max_iter, size_t max_fun,
    double* x_out, double* grad_out, lak_min_res_t* out)
{
    double *ws = NULL, *x, *g, *x_new, *g_new, *d, *xtmp, *S, *Y, *rho_h, *alpha_h, *free_g, *s_cur, *y_cur;
    double fx = 0.0;
    size_t i, fev = 0, jev = 0, nit = 0, hist_cnt = 0, hist_head = 0;
    int rc = LAK_OK;

    if (n == 0 || !x0 || !fn || !x_out || !out) return LAK_EINVAL;
    memset(out, 0, sizeof *out);
    if (m_corr == 0) m_corr = 10;
    if (m_corr > 64) m_corr = 64;
    if (m_corr > (SIZE_MAX - 10) / (2 * n)) return LAK_ENOMEM;

    size_t mn = m_corr * n;
    if (2u * mn > SIZE_MAX - 9u * n - 2u * m_corr) return LAK_ENOMEM;
    size_t total = 9u * n + 2u * mn + 2u * m_corr;
    if (opt_alloc_f64(total, 1, &ws) != LAK_OK) return LAK_ENOMEM;

    x = ws;
    g = x + n;
    x_new = g + n;
    g_new = x_new + n;
    d = g_new + n;
    xtmp = d + n;
    free_g = xtmp + n;
    s_cur = free_g + n;
    y_cur = s_cur + n;
    S = y_cur + n;
    Y = S + mn;
    rho_h = Y + mn;
    alpha_h = rho_h + m_corr;

    memcpy(x, x0, n * sizeof(double));
    opt_project_vec(n, lb, ub, x);
    rc = opt_eval_obj(n, x, fn, udata, &fx, &fev);
    if (rc != LAK_OK) goto done;
    rc = opt_eval_grad(n, x, lb, ub, fn, grad, udata, fx, xtmp, g, &fev, &jev);
    if (rc != LAK_OK) goto done;

    double gamma_k = 1.0;

    while (nit < max_iter && fev < max_fun) {
        double pgn = lbfgsb_proj_grad_norm(n, x, g, lb, ub);
        if (pgn <= gtol) {
            out->success = 1;
            out->status = 0;
            out->message = "CONVERGENCE: NORM_OF_PROJECTED_GRADIENT_<=_GTOL";
            break;
        }

        nit++;

        // Active-set free mask and L-BFGS two-loop search direction in projected subspace.
        for (i = 0; i < n; i++) {
            double lo = lb ? lb[i] : -HUGE_VAL;
            double hi = ub ? ub[i] : HUGE_VAL;
            if ((x[i] <= lo + 1e-15 && g[i] >= 0.0) || (x[i] >= hi - 1e-15 && g[i] <= 0.0)) {
                free_g[i] = 0.0;
                xtmp[i] = 0.0;
            } else {
                free_g[i] = g[i];
                xtmp[i] = 1.0;
            }
            d[i] = -free_g[i];
        }

        // Apply L-BFGS two-loop recursion over non-active free coordinates.
        if (hist_cnt > 0) {
            size_t k;
            for (k = 0; k < hist_cnt; k++) {
                size_t idx = (hist_head + hist_cnt - 1u - k) % m_corr;
                const double* sk = S + idx * n;
                double dot_sd = 0.0;
                for (i = 0; i < n; i++)
                    if (xtmp[i] != 0.0) dot_sd += sk[i] * d[i];
                double a = rho_h[idx] * dot_sd;
                alpha_h[idx] = a;
                const double* yk = Y + idx * n;
                for (i = 0; i < n; i++)
                    if (xtmp[i] != 0.0) d[i] -= a * yk[i];
            }
            for (i = 0; i < n; i++) d[i] *= gamma_k;
            for (k = 0; k < hist_cnt; k++) {
                size_t idx = (hist_head + k) % m_corr;
                const double* yk = Y + idx * n;
                const double* sk = S + idx * n;
                double dot_yd = 0.0;
                for (i = 0; i < n; i++)
                    if (xtmp[i] != 0.0) dot_yd += yk[i] * d[i];
                double beta = rho_h[idx] * dot_yd;
                double diff = alpha_h[idx] - beta;
                for (i = 0; i < n; i++)
                    if (xtmp[i] != 0.0) d[i] += diff * sk[i];
            }
            for (i = 0; i < n; i++) {
                double lo = lb ? lb[i] : -HUGE_VAL;
                double hi = ub ? ub[i] : HUGE_VAL;
                if ((x[i] <= lo + 1e-15 && d[i] < 0.0) || (x[i] >= hi - 1e-15 && d[i] > 0.0))
                    d[i] = 0.0;
            }
        }

        // Ensure descent on active projected gradient; fall back to -free_g if needed.
        double gd = opt_dot(n, free_g, d);
        if (gd >= 0.0) {
            for (i = 0; i < n; i++) d[i] = -free_g[i];
            hist_cnt = 0;
            gamma_k = 1.0;
        }

        // Strong Wolfe search inside free box ray; fallback to projected Armijo when hitting bounds.
        double alpha_ub = 100.0;
        for (i = 0; i < n; i++) {
            double lo = lb ? lb[i] : -HUGE_VAL;
            double hi = ub ? ub[i] : HUGE_VAL;
            if (d[i] < 0.0 && isfinite(lo)) {
                double t = (lo - x[i]) / d[i];
                if (t < alpha_ub) alpha_ub = t;
            } else if (d[i] > 0.0 && isfinite(hi)) {
                double t = (hi - x[i]) / d[i];
                if (t < alpha_ub) alpha_ub = t;
            }
        }
        double alpha0 = (hist_cnt == 0) ? fmin(1.0, 1.0 / fmax(1.0, opt_norm2(n, d))) : 1.0;
        double fx_new = fx;
        int accepted = 0, have_grad = 0;
        if (alpha_ub >= alpha0 && alpha_ub > 1e-12) {
            rc = lbfgsb_strong_wolfe(n, x, fx, gd, d, alpha0, alpha_ub, lb, ub, fn, grad, udata,
                x_new, g_new, xtmp, &fx_new, &accepted, &fev, &jev, max_fun);
            if (rc != LAK_OK) goto done;
            if (accepted) have_grad = 1;
        }
        if (!accepted) {
            double alpha = 1.0;
            size_t ls;
            for (ls = 0; ls < 40 && fev < max_fun; ls++) {
                for (i = 0; i < n; i++)
                    x_new[i] = opt_clamp(x[i] + alpha * d[i], lb ? lb[i] : -HUGE_VAL, ub ? ub[i] : HUGE_VAL);
                double gs_step = 0.0, step_sq = 0.0;
                for (i = 0; i < n; i++) {
                    double si = x_new[i] - x[i];
                    gs_step += g[i] * si;
                    step_sq += si * si;
                }
                if (step_sq <= 1e-30) break;
                rc = opt_eval_obj(n, x_new, fn, udata, &fx_new, &fev);
                if (rc != LAK_OK) goto done;
                if (fx_new <= fx + 1e-4 * gs_step) {
                    accepted = 1;
                    break;
                }
                alpha *= 0.5;
            }
        }
        if (!accepted) {
            double alpha = 1.0;
            size_t ls;
            for (ls = 0; ls < 30 && fev < max_fun; ls++) {
                for (i = 0; i < n; i++)
                    x_new[i] = opt_clamp(x[i] - alpha * free_g[i], lb ? lb[i] : -HUGE_VAL, ub ? ub[i] : HUGE_VAL);
                double gs_step = 0.0, step_sq = 0.0;
                for (i = 0; i < n; i++) {
                    double si = x_new[i] - x[i];
                    gs_step += g[i] * si;
                    step_sq += si * si;
                }
                if (step_sq <= 1e-30) break;
                rc = opt_eval_obj(n, x_new, fn, udata, &fx_new, &fev);
                if (rc != LAK_OK) goto done;
                if (fx_new <= fx + 1e-4 * gs_step) {
                    accepted = 1;
                    break;
                }
                alpha *= 0.5;
            }
        }
        if (!accepted) {
            out->success = 1;
            out->status = 0;
            out->message = "CONVERGENCE: REL_REDUCTION_OF_F_<=_FACTR*EPSMCH";
            break;
        }

        double rel_f = fabs(fx - fx_new) / fmax(fmax(fabs(fx), fabs(fx_new)), 1.0);
        if (!have_grad) {
            rc = opt_eval_grad(n, x_new, lb, ub, fn, grad, udata, fx_new, xtmp, g_new, &fev, &jev);
            if (rc != LAK_OK) goto done;
        }

        for (i = 0; i < n; i++) {
            s_cur[i] = x_new[i] - x[i];
            y_cur[i] = g_new[i] - g[i];
        }
        double sy = opt_dot(n, s_cur, y_cur);
        double yy = opt_dot(n, y_cur, y_cur);
        double ss = opt_dot(n, s_cur, s_cur);
        if (sy > 1e-10 * sqrt(ss * yy)) {
            size_t slot = (hist_cnt < m_corr) ? ((hist_head + hist_cnt) % m_corr) : hist_head;
            memcpy(S + slot * n, s_cur, n * sizeof(double));
            memcpy(Y + slot * n, y_cur, n * sizeof(double));
            rho_h[slot] = 1.0 / sy;
            gamma_k = sy / yy;
            if (hist_cnt < m_corr) hist_cnt++;
            else hist_head = (hist_head + 1u) % m_corr;
        }

        memcpy(x, x_new, n * sizeof(double));
        memcpy(g, g_new, n * sizeof(double));
        fx = fx_new;

        if (rel_f <= ftol && nit > 1) {
            out->success = 1;
            out->status = 0;
            out->message = "CONVERGENCE: REL_REDUCTION_OF_F_<=_FACTR*EPSMCH";
            break;
        }
    }

    memcpy(x_out, x, n * sizeof(double));
    if (grad_out) memcpy(grad_out, g, n * sizeof(double));
    out->fun = fx;
    out->nit = nit;
    out->nfev = fev;
    out->njev = jev;
    if (!out->success) {
        out->status = (fev >= max_fun) ? 1 : 2;
        out->message = (fev >= max_fun) ? "STOP: TOTAL NO. of f AND g EVALUATIONS EXCEEDS LIMIT" : "STOP: TOTAL NO. of ITERATIONS REACHED LIMIT";
    }
done:
    free(ws);
    return rc;
}

static int ls_eval_jac(size_t n, size_t m, const double* x, const double* r0, const double* lb, const double* ub,
    lak_res_fn rfn, lak_jac_fn jfn, void* udata, double* x_tmp, double* r_tmp, double* J_out,
    size_t* nfev, size_t* njev)
{
    size_t i, j;
    if (jfn) {
        int rc = jfn(n, x, m, J_out, udata);
        if (njev) (*njev)++;
        if (rc != 0) return LAK_ECALLBACK;
        for (i = 0; i < m * n; i++)
            if (!isfinite(J_out[i])) return LAK_EINVAL;
        return LAK_OK;
    }
    const double eps_fwd = 1.4901161193847656e-8;
    memcpy(x_tmp, x, n * sizeof(double));
    for (j = 0; j < n; j++) {
        double lo = lb ? lb[j] : -HUGE_VAL;
        double hi = ub ? ub[j] : HUGE_VAL;
        double xj = x[j];
        double h = eps_fwd * fmax(1.0, fabs(xj));
        int sign = 1;
        if (lo == hi) {
            for (i = 0; i < m; i++) J_out[i * n + j] = 0.0;
            continue;
        }
        if (xj + h > hi) {
            if (xj - h >= lo) sign = -1;
            else if (hi - xj >= xj - lo) h = hi - xj;
            else { sign = -1; h = xj - lo; }
        }
        if (h <= 0.0) {
            for (i = 0; i < m; i++) J_out[i * n + j] = 0.0;
            continue;
        }
        x_tmp[j] = xj + (double)sign * h;
        if (rfn(n, x_tmp, m, r_tmp, udata) != 0) return LAK_ECALLBACK;
        if (nfev) (*nfev)++;
        for (i = 0; i < m; i++) {
            double v = (r_tmp[i] - r0[i]) / ((double)sign * h);
            if (!isfinite(v)) return LAK_EINVAL;
            J_out[i * n + j] = v;
        }
        x_tmp[j] = xj;
    }
    return LAK_OK;
}

int lak_opt_least_squares(size_t n, size_t m, int method,
    const double* x0, const double* lb, const double* ub,
    lak_res_fn rfn, lak_jac_fn jfn, void* udata,
    double ftol, double xtol, double gtol, size_t max_nfev,
    double* x_out, double* r_out, double* j_out, double* g_out, lak_ls_res_t* out)
{
    double *ws = NULL, *x, *r, *J, *JtJ, *A, *g, *p, *p_ref, *x_try, *r_try, *scale;
    size_t i, j, k, fev = 0, jev = 0, nit = 0;
    int rc = LAK_OK, has_bounds = 0;

    if (n == 0 || m == 0 || !x0 || !rfn || !x_out || !out) return LAK_EINVAL;
    memset(out, 0, sizeof *out);
    if (lb || ub) {
        for (j = 0; j < n; j++) {
            double l = lb ? lb[j] : -HUGE_VAL;
            double u = ub ? ub[j] : HUGE_VAL;
            if (l > u) return LAK_EINVAL;
            if (isfinite(l) || isfinite(u)) has_bounds = 1;
        }
    }
    if (method == LAK_LS_LM && has_bounds) return LAK_EINVAL;
    if (n > SIZE_MAX / n || m > SIZE_MAX / n) return LAK_ENOMEM;
    size_t nn = n * n, mn = m * n;
    if (nn > SIZE_MAX / 2 || mn > SIZE_MAX - 2u * nn - 6u * n - 2u * m) return LAK_ENOMEM;
    if (opt_alloc_f64(mn + 2u * nn + 6u * n + 2u * m, 1, &ws) != LAK_OK) return LAK_ENOMEM;

    J = ws;
    JtJ = J + mn;
    A = JtJ + nn;
    x = A + nn;
    r = x + n;
    g = r + m;
    p = g + n;
    p_ref = p + n;
    x_try = p_ref + n;
    r_try = x_try + n;
    scale = r_try + m;

    memcpy(x, x0, n * sizeof(double));
    if (has_bounds) opt_project_vec(n, lb, ub, x);
    if (rfn(n, x, m, r, udata) != 0) { rc = LAK_ECALLBACK; goto done; }
    fev++;
    double cost = 0.5 * opt_dot(m, r, r);
    if (!isfinite(cost)) { rc = LAK_EINVAL; goto done; }

    rc = ls_eval_jac(n, m, x, r, lb, ub, rfn, jfn, udata, x_try, r_try, J, &fev, &jev);
    if (rc != LAK_OK) goto done;

    double lambda = (method == LAK_LS_LM) ? 1e-3 : 0.0;
    double nu = 2.0;
    double tr_radius = fmax(1.0, opt_norm2(n, x));

    while (fev < max_nfev && nit < max_nfev) {
        double g_inf = 0.0;
        for (j = 0; j < n; j++) {
            double sum = 0.0, col2 = 0.0;
            for (i = 0; i < m; i++) {
                double Jij = J[i * n + j];
                sum += Jij * r[i];
                col2 += Jij * Jij;
            }
            g[j] = sum;
            scale[j] = (col2 > 1e-16) ? sqrt(col2) : 1.0;
        }
        if (has_bounds) {
            for (j = 0; j < n; j++) {
                double lo = lb ? lb[j] : -HUGE_VAL;
                double hi = ub ? ub[j] : HUGE_VAL;
                double d_j = (g[j] < 0.0) ? (hi - x[j]) : ((g[j] > 0.0) ? (x[j] - lo) : 1.0);
                if (!isfinite(d_j) || d_j > 1.0) d_j = 1.0;
                if (d_j < 0.0) d_j = 0.0;
                g_inf = fmax(g_inf, fabs(g[j] * d_j));
            }
        } else {
            for (j = 0; j < n; j++) g_inf = fmax(g_inf, fabs(g[j]));
        }
        out->optimality = g_inf;
        if (g_inf <= gtol) {
            out->success = 1; out->status = 1;
            out->message = "`gtol` termination condition is satisfied.";
            break;
        }

        // Build J^T J
        for (j = 0; j < n; j++) {
            for (k = j; k < n; k++) {
                double s = 0.0;
                for (i = 0; i < m; i++) s += J[i * n + j] * J[i * n + k];
                JtJ[j * n + k] = s;
                JtJ[k * n + j] = s;
            }
        }
        if (method == LAK_LS_LM && nit == 0) {
            double max_diag = 1e-6;
            for (j = 0; j < n; j++) max_diag = fmax(max_diag, JtJ[j * n + j]);
            lambda = 1e-3 * max_diag;
        }

        int step_accepted = 0;
        size_t sub_iter;
        for (sub_iter = 0; sub_iter < 25 && fev < max_nfev; sub_iter++) {
            double damp = (method == LAK_LS_LM) ? lambda : fmax(1e-12, 1.0 / fmax(tr_radius, 1e-12));
            for (j = 0; j < n * n; j++) A[j] = JtJ[j];
            for (j = 0; j < n; j++) {
                double diag_s = scale[j] * scale[j];
                A[j * n + j] += damp * diag_s + 1e-14;
                p[j] = -g[j];
            }
            if (lak_solve_lu_f64(n, 1, A, p, p_ref) != LAK_OK) {
                for (j = 0; j < n; j++) p_ref[j] = -g[j] / (damp + 1.0);
            }

            if (method == LAK_LS_TRF) {
                double pnorm = opt_norm2(n, p_ref);
                if (pnorm > tr_radius && pnorm > 0.0) {
                    double s_f = tr_radius / pnorm;
                    for (j = 0; j < n; j++) p_ref[j] *= s_f;
                }
            }
            for (j = 0; j < n; j++) {
                double lo = lb ? lb[j] : -HUGE_VAL;
                double hi = ub ? ub[j] : HUGE_VAL;
                x_try[j] = opt_clamp(x[j] + p_ref[j], lo, hi);
                p[j] = x_try[j] - x[j];
            }
            double step_norm = opt_norm2(n, p);
            if (step_norm <= xtol * (xtol + opt_norm2(n, x))) {
                out->success = 1; out->status = 3;
                out->message = "`xtol` termination condition is satisfied.";
                step_accepted = -1;
                break;
            }

            // Predicted reduction: -(g^T p + 0.5 p^T J^T J p)
            double pred_red = 0.0;
            for (j = 0; j < n; j++) {
                double jpj = 0.0;
                for (k = 0; k < n; k++) jpj += JtJ[j * n + k] * p[k];
                pred_red -= g[j] * p[j] + 0.5 * p[j] * jpj;
            }

            if (rfn(n, x_try, m, r_try, udata) != 0) { rc = LAK_ECALLBACK; goto done; }
            fev++;
            double cost_try = 0.5 * opt_dot(m, r_try, r_try);
            if (!isfinite(cost_try)) {
                if (method == LAK_LS_LM) lambda *= 10.0;
                else tr_radius *= 0.25;
                continue;
            }
            double act_red = cost - cost_try;
            double rho = (pred_red > 1e-30) ? (act_red / pred_red) : (act_red > 0.0 ? 1.0 : 0.0);

            if (rho > 0.0 && act_red >= 0.0) {
                memcpy(x, x_try, n * sizeof(double));
                memcpy(r, r_try, m * sizeof(double));
                if (method == LAK_LS_LM) {
                    double f_dec = 1.0 - pow(2.0 * rho - 1.0, 3.0);
                    lambda *= fmax(1.0 / 3.0, f_dec);
                    nu = 2.0;
                } else {
                    if (rho > 0.75 && step_norm >= 0.9 * tr_radius) tr_radius *= 2.0;
                }
                cost = cost_try;
                nit++;
                if (act_red <= ftol * fmax(1.0, cost)) {
                    out->success = 1; out->status = 2;
                    out->message = "`ftol` termination condition is satisfied.";
                    step_accepted = -1;
                } else {
                    step_accepted = 1;
                }
                break;
            } else {
                if (method == LAK_LS_LM) {
                    lambda *= nu;
                    nu *= 2.0;
                } else {
                    tr_radius = 0.25 * fmin(tr_radius, step_norm);
                    if (tr_radius <= 1e-15 * (1.0 + opt_norm2(n, x))) {
                        out->success = 1; out->status = 3;
                        out->message = "`xtol` termination condition is satisfied.";
                        step_accepted = -1;
                        break;
                    }
                }
            }
        }
        if (step_accepted < 0 || step_accepted == 0) break;
        rc = ls_eval_jac(n, m, x, r, lb, ub, rfn, jfn, udata, x_try, r_try, J, &fev, &jev);
        if (rc != LAK_OK) goto done;
    }

    memcpy(x_out, x, n * sizeof(double));
    if (r_out) memcpy(r_out, r, m * sizeof(double));
    if (j_out) memcpy(j_out, J, m * n * sizeof(double));
    if (g_out) memcpy(g_out, g, n * sizeof(double));
    out->cost = cost;
    out->nit = nit;
    out->nfev = fev;
    out->njev = jev;
    if (!out->success) {
        out->status = 0;
        out->message = "The maximum number of function evaluations is exceeded.";
    }
done:
    free(ws);
    return rc;
}

typedef struct {
    size_t n_orig;
    size_t n_cols;
    size_t n_nonart;
    size_t n_art;
    size_t m_rows;
    double* A;
    double* b;
    double* c_obj;
    double* Binv;
    double* Bmat;
    double* x_b;
    double* d;
    double* y;
    double* col_tmp;
    size_t* basis;
    uint8_t* is_art;
    uint8_t* row_frozen;
} lp_ctx_t;

static int lp_refactor(lp_ctx_t* lp)
{
    size_t m = lp->m_rows, i, j;
    if (m == 0) return LAK_OK;
    for (j = 0; j < m; j++) {
        const double* col = lp->A + lp->basis[j] * m;
        for (i = 0; i < m; i++)
            lp->Bmat[i * m + j] = col[i];
    }
    if (lak_inv_f64(m, lp->Bmat, lp->Binv) != LAK_OK)
        return LAK_ESINGULAR;
    for (i = 0; i < m; i++) {
        double s = 0.0;
        for (j = 0; j < m; j++) s += lp->Binv[i * m + j] * lp->b[j];
        lp->x_b[i] = s;
    }
    return LAK_OK;
}

static int lp_run_simplex(lp_ctx_t* lp, const double* costs, double tol, size_t max_iter,
    size_t* nit_io, int* unbounded_out)
{
    size_t m = lp->m_rows, n = lp->n_cols, i, j;
    size_t pivots_since_ref = 0, degen_streak = 0;
    *unbounded_out = 0;

    while (*nit_io < max_iter) {
        int use_bland = (degen_streak >= 2u * (m + 1u));
        // y = B^{-T} * c_B
        for (j = 0; j < m; j++) {
            double s = 0.0;
            for (i = 0; i < m; i++) s += costs[lp->basis[i]] * lp->Binv[i * m + j];
            lp->y[j] = s;
        }

        // Price entering column q with rc = c[q] - y^T A_q < -tol
        size_t q = SIZE_MAX;
        double best_rc = -tol;
        for (j = 0; j < n; j++) {
            if (lp->is_art[j]) continue;
            const double* col = lp->A + j * m;
            double ya = 0.0;
            for (i = 0; i < m; i++) ya += lp->y[i] * col[i];
            double rc_j = costs[j] - ya;
            if (rc_j < -tol) {
                if (use_bland) { q = j; break; }
                if (rc_j < best_rc) { best_rc = rc_j; q = j; }
            }
        }
        if (q == SIZE_MAX) return LAK_OK;

        // d = B^{-1} * A_q
        const double* aq = lp->A + q * m;
        for (i = 0; i < m; i++) {
            double s = 0.0;
            for (j = 0; j < m; j++) s += lp->Binv[i * m + j] * aq[j];
            lp->d[i] = s;
        }

        // Minimum ratio test (skipping frozen rows where di != 0)
        size_t leave_r = SIZE_MAX;
        double min_ratio = HUGE_VAL;
        double max_d = 0.0;
        for (i = 0; i < m; i++) {
            if (lp->row_frozen[i]) continue;
            if (lp->d[i] > 1e-10) {
                if (lp->d[i] > max_d) max_d = lp->d[i];
                double xb = lp->x_b[i] < 0.0 ? 0.0 : lp->x_b[i];
                double r = xb / lp->d[i];
                if (leave_r == SIZE_MAX || r < min_ratio - 1e-12) {
                    min_ratio = r;
                    leave_r = i;
                } else if (fabs(r - min_ratio) <= 1e-12) {
                    if (use_bland) {
                        if (lp->basis[i] < lp->basis[leave_r]) leave_r = i;
                    } else if (lp->d[i] > lp->d[leave_r]) {
                        leave_r = i;
                    }
                }
            }
        }
        if (leave_r == SIZE_MAX) {
            if (pivots_since_ref > 0 && lp_refactor(lp) == LAK_OK) {
                pivots_since_ref = 0;
                continue;
            }
            *unbounded_out = 1;
            return LAK_OK;
        }
        if (min_ratio <= 1e-12) degen_streak++;
        else degen_streak = 0;

        // Gauss-Jordan eta update of B^{-1} and x_b
        double piv = lp->d[leave_r];
        if (fabs(piv) <= 1e-11) {
            if (lp_refactor(lp) != LAK_OK) return LAK_ESINGULAR;
            pivots_since_ref = 0;
            continue;
        }
        for (j = 0; j < m; j++) lp->Binv[leave_r * m + j] /= piv;
        lp->x_b[leave_r] /= piv;
        for (i = 0; i < m; i++) {
            if (i == leave_r) continue;
            double factor = lp->d[i];
            if (factor == 0.0) continue;
            for (j = 0; j < m; j++)
                lp->Binv[i * m + j] -= factor * lp->Binv[leave_r * m + j];
            lp->x_b[i] -= factor * lp->x_b[leave_r];
        }
        lp->basis[leave_r] = q;
        (*nit_io)++;
        pivots_since_ref++;
        if (pivots_since_ref >= 32u) {
            if (lp_refactor(lp) != LAK_OK) return LAK_ESINGULAR;
            pivots_since_ref = 0;
        }
    }
    return LAK_ENOTCONV;
}

int lak_opt_linprog(size_t n, size_t m_ub, size_t m_eq,
    const double* c, const double* a_ub, const double* b_ub,
    const double* a_eq, const double* b_eq,
    const double* lb, const double* ub,
    double tol, size_t max_iter,
    double* x_out, double* slack_out, double* con_out, lak_lp_res_t* out)
{
    size_t i, j;
    if (n == 0 || !c || !x_out || !out) return LAK_EINVAL;
    if ((m_ub > 0 && (!a_ub || !b_ub)) || (m_eq > 0 && (!a_eq || !b_eq))) return LAK_EINVAL;
    memset(out, 0, sizeof *out);
    for (j = 0; j < n; j++) {
        double l = lb ? lb[j] : 0.0;
        double u = ub ? ub[j] : HUGE_VAL;
        if (isnan(l) || isnan(u) || isnan(c[j])) return LAK_EINVAL;
        if (l > u) {
            out->status = 2; out->success = 0; out->fun = (double)NAN;
            out->message = "The problem is infeasible. (Lower bound exceeds upper bound)";
            return LAK_OK;
        }
    }

    // Fast path when no matrix constraints exist (bounds only).
    if (m_ub == 0 && m_eq == 0) {
        double obj = 0.0;
        for (j = 0; j < n; j++) {
            double l = lb ? lb[j] : 0.0;
            double u = ub ? ub[j] : HUGE_VAL;
            if (c[j] > 0.0) {
                if (!isfinite(l)) {
                    out->status = 3; out->success = 0; out->fun = -HUGE_VAL;
                    out->message = "The problem is unbounded.";
                    return LAK_OK;
                }
                x_out[j] = l;
            } else if (c[j] < 0.0) {
                if (!isfinite(u)) {
                    out->status = 3; out->success = 0; out->fun = -HUGE_VAL;
                    out->message = "The problem is unbounded.";
                    return LAK_OK;
                }
                x_out[j] = u;
            } else {
                x_out[j] = opt_clamp(0.0, l, u);
            }
            obj += c[j] * x_out[j];
        }
        out->fun = obj; out->status = 0; out->success = 1;
        out->message = "Optimization terminated successfully.";
        return LAK_OK;
    }

    // Variable transformation map: each original x[j] = shift[j] + sgn_p[j]*y[col_p[j]] + sgn_m[j]*y[col_m[j]]
    uint8_t* vkind = (uint8_t*)calloc(n, 1);
    size_t* col_p = (size_t*)calloc(n, sizeof(size_t));
    size_t* col_m = (size_t*)calloc(n, sizeof(size_t));
    double* shift = (double*)calloc(n, sizeof(double));
    if (!vkind || !col_p || !col_m || !shift) {
        free(vkind); free(col_p); free(col_m); free(shift);
        return LAK_ENOMEM;
    }

    size_t n_y = 0, m_bnd_rows = 0;
    double c_offset = 0.0;
    for (j = 0; j < n; j++) {
        double l = lb ? lb[j] : 0.0;
        double u = ub ? ub[j] : HUGE_VAL;
        if (isfinite(l) && isfinite(u) && l == u) {
            vkind[j] = 0;
            shift[j] = l;
            c_offset += c[j] * l;
        } else if (isfinite(l) && !isfinite(u)) {
            vkind[j] = 1;
            shift[j] = l;
            c_offset += c[j] * l;
            col_p[j] = n_y++;
        } else if (!isfinite(l) && isfinite(u)) {
            vkind[j] = 2;
            shift[j] = u;
            c_offset += c[j] * u;
            col_p[j] = n_y++;
        } else if (isfinite(l) && isfinite(u)) {
            vkind[j] = 3;
            shift[j] = l;
            c_offset += c[j] * l;
            col_p[j] = n_y++;
            m_bnd_rows++;
        } else {
            vkind[j] = 4;
            shift[j] = 0.0;
            col_p[j] = n_y++;
            col_m[j] = n_y++;
        }
    }

    size_t m_tot = m_ub + m_eq + m_bnd_rows;
    size_t n_slacks = m_ub + m_bnd_rows;
    size_t n_nonart = n_y + n_slacks;
    size_t n_cols_max = n_nonart + m_tot;
    if (m_tot > 0 && (n_cols_max > SIZE_MAX / m_tot || m_tot > SIZE_MAX / m_tot)) {
        free(vkind); free(col_p); free(col_m); free(shift);
        return LAK_ENOMEM;
    }
    size_t a_cells = m_tot * n_cols_max;
    size_t b_cells = m_tot * m_tot;

    lp_ctx_t lp;
    memset(&lp, 0, sizeof lp);
    lp.n_orig = n; lp.m_rows = m_tot; lp.n_nonart = n_nonart;
    lp.A = (double*)calloc(a_cells, sizeof(double));
    lp.b = (double*)calloc(m_tot, sizeof(double));
    lp.c_obj = (double*)calloc(n_cols_max, sizeof(double));
    double* c_p1 = (double*)calloc(n_cols_max, sizeof(double));
    lp.Binv = (double*)calloc(b_cells, sizeof(double));
    lp.Bmat = (double*)calloc(b_cells, sizeof(double));
    lp.x_b = (double*)calloc(m_tot, sizeof(double));
    lp.d = (double*)calloc(m_tot, sizeof(double));
    lp.y = (double*)calloc(m_tot, sizeof(double));
    lp.basis = (size_t*)calloc(m_tot, sizeof(size_t));
    lp.is_art = (uint8_t*)calloc(n_cols_max, 1);
    lp.row_frozen = (uint8_t*)calloc(m_tot, 1);
    if (!lp.A || !lp.b || !lp.c_obj || !c_p1 || !lp.Binv || !lp.Bmat || !lp.x_b || !lp.d
        || !lp.y || !lp.basis || !lp.is_art || !lp.row_frozen) {
        free(lp.A); free(lp.b); free(lp.c_obj); free(c_p1); free(lp.Binv); free(lp.Bmat);
        free(lp.x_b); free(lp.d); free(lp.y); free(lp.basis); free(lp.is_art); free(lp.row_frozen);
        free(vkind); free(col_p); free(col_m); free(shift);
        return LAK_ENOMEM;
    }

    // Fill transformed costs for y variables.
    for (j = 0; j < n; j++) {
        if (vkind[j] == 1 || vkind[j] == 3) lp.c_obj[col_p[j]] = c[j];
        else if (vkind[j] == 2) lp.c_obj[col_p[j]] = -c[j];
        else if (vkind[j] == 4) { lp.c_obj[col_p[j]] = c[j]; lp.c_obj[col_m[j]] = -c[j]; }
    }

    size_t slack_col = n_y;
    size_t art_col = n_nonart;
    size_t row = 0;

    // 1. Inequality rows A_ub x <= b_ub
    for (i = 0; i < m_ub; i++) {
        double rhs = b_ub[i];
        for (j = 0; j < n; j++) rhs -= a_ub[i * n + j] * shift[j];
        double sgn_row = (rhs < 0.0) ? -1.0 : 1.0;
        lp.b[row] = rhs * sgn_row;
        for (j = 0; j < n; j++) {
            double aij = a_ub[i * n + j] * sgn_row;
            if (vkind[j] == 1 || vkind[j] == 3) lp.A[col_p[j] * m_tot + row] = aij;
            else if (vkind[j] == 2) lp.A[col_p[j] * m_tot + row] = -aij;
            else if (vkind[j] == 4) {
                lp.A[col_p[j] * m_tot + row] = aij;
                lp.A[col_m[j] * m_tot + row] = -aij;
            }
        }
        lp.A[slack_col * m_tot + row] = sgn_row;
        if (sgn_row > 0.0) {
            lp.basis[row] = slack_col;
        } else {
            lp.A[art_col * m_tot + row] = 1.0;
            lp.is_art[art_col] = 1;
            c_p1[art_col] = 1.0;
            lp.basis[row] = art_col++;
        }
        slack_col++;
        row++;
    }

    // 2. Equality rows A_eq x = b_eq
    for (i = 0; i < m_eq; i++) {
        double rhs = b_eq[i];
        for (j = 0; j < n; j++) rhs -= a_eq[i * n + j] * shift[j];
        double sgn_row = (rhs < 0.0) ? -1.0 : 1.0;
        lp.b[row] = rhs * sgn_row;
        for (j = 0; j < n; j++) {
            double aij = a_eq[i * n + j] * sgn_row;
            if (vkind[j] == 1 || vkind[j] == 3) lp.A[col_p[j] * m_tot + row] = aij;
            else if (vkind[j] == 2) lp.A[col_p[j] * m_tot + row] = -aij;
            else if (vkind[j] == 4) {
                lp.A[col_p[j] * m_tot + row] = aij;
                lp.A[col_m[j] * m_tot + row] = -aij;
            }
        }
        lp.A[art_col * m_tot + row] = 1.0;
        lp.is_art[art_col] = 1;
        c_p1[art_col] = 1.0;
        lp.basis[row] = art_col++;
        row++;
    }

    // 3. Upper bounds on kind-3 vars: y + s = u - l
    for (j = 0; j < n; j++) {
        if (vkind[j] == 3) {
            double l = lb ? lb[j] : 0.0;
            double u = ub ? ub[j] : HUGE_VAL;
            lp.A[col_p[j] * m_tot + row] = 1.0;
            lp.A[slack_col * m_tot + row] = 1.0;
            lp.b[row] = u - l;
            lp.basis[row] = slack_col;
            slack_col++;
            row++;
        }
    }

    lp.n_cols = art_col;
    lp.n_art = art_col - n_nonart;
    for (i = 0; i < m_tot; i++) {
        lp.Binv[i * m_tot + i] = 1.0;
        lp.x_b[i] = lp.b[i];
    }

    size_t nit = 0;
    int unb = 0, s_rc = LAK_OK;
    if (lp.n_art > 0) {
        s_rc = lp_run_simplex(&lp, c_p1, tol, max_iter, &nit, &unb);
        if (s_rc == LAK_OK) {
            double p1_val = 0.0;
            for (i = 0; i < m_tot; i++) p1_val += c_p1[lp.basis[i]] * lp.x_b[i];
            if (p1_val > fmax(tol * 100.0, 1e-7)) {
                out->status = 2; out->success = 0; out->nit = nit; out->fun = (double)NAN;
                out->message = "The problem is infeasible.";
                goto cleanup;
            }
            // Drive out zero-valued artificials from basis or freeze linearly dependent rows.
            for (i = 0; i < m_tot; i++) {
                if (lp.is_art[lp.basis[i]]) {
                    size_t rep = SIZE_MAX;
                    double best_abs = 1e-10;
                    for (j = 0; j < n_nonart; j++) {
                        double s = 0.0;
                        size_t k;
                        const double* aj = lp.A + j * m_tot;
                        for (k = 0; k < m_tot; k++) s += lp.Binv[i * m_tot + k] * aj[k];
                        if (fabs(s) > best_abs) { best_abs = fabs(s); rep = j; }
                    }
                    if (rep == SIZE_MAX) {
                        lp.row_frozen[i] = 1;
                    } else {
                        size_t r_k, r_j;
                        const double* aj = lp.A + rep * m_tot;
                        for (r_k = 0; r_k < m_tot; r_k++) {
                            double s = 0.0;
                            for (r_j = 0; r_j < m_tot; r_j++) s += lp.Binv[r_k * m_tot + r_j] * aj[r_j];
                            lp.d[r_k] = s;
                        }
                        double piv = lp.d[i];
                        for (r_j = 0; r_j < m_tot; r_j++) lp.Binv[i * m_tot + r_j] /= piv;
                        lp.x_b[i] /= piv;
                        for (r_k = 0; r_k < m_tot; r_k++) {
                            if (r_k == i) continue;
                            double fac = lp.d[r_k];
                            if (fac == 0.0) continue;
                            for (r_j = 0; r_j < m_tot; r_j++)
                                lp.Binv[r_k * m_tot + r_j] -= fac * lp.Binv[i * m_tot + r_j];
                            lp.x_b[r_k] -= fac * lp.x_b[i];
                        }
                        lp.basis[i] = rep;
                    }
                }
            }
            // Also eliminate Phase I artificial columns permanently before Phase II.
            lp.n_cols = n_nonart;
        }
    } else {
        lp.n_cols = n_nonart;
    }

    if (s_rc == LAK_OK) {
        if (lp_refactor(&lp) != LAK_OK) {
            // Re-init fresh if frozen/ill-conditioned basis
        }
        s_rc = lp_run_simplex(&lp, lp.c_obj, tol, max_iter, &nit, &unb);
    }

    if (s_rc == LAK_ENOTCONV) {
        out->status = 1; out->success = 0; out->nit = nit; out->fun = (double)NAN;
        out->message = "Iteration limit reached.";
        goto cleanup;
    }
    if (s_rc != LAK_OK) {
        out->status = 4; out->success = 0; out->nit = nit; out->fun = (double)NAN;
        out->message = "Numerical difficulties encountered.";
        goto cleanup;
    }
    if (unb) {
        out->status = 3; out->success = 0; out->nit = nit; out->fun = -HUGE_VAL;
        out->message = "The problem is unbounded.";
        goto cleanup;
    }

    double* yval = (double*)calloc(n_nonart, sizeof(double));
    if (!yval) { s_rc = LAK_ENOMEM; goto cleanup; }
    for (i = 0; i < m_tot; i++) {
        size_t b = lp.basis[i];
        if (b < n_nonart) yval[b] = lp.x_b[i] < 0.0 ? 0.0 : lp.x_b[i];
    }

    double obj_val = 0.0;
    for (j = 0; j < n; j++) {
        double v = shift[j];
        if (vkind[j] == 1 || vkind[j] == 3) v += yval[col_p[j]];
        else if (vkind[j] == 2) v -= yval[col_p[j]];
        else if (vkind[j] == 4) v += yval[col_p[j]] - yval[col_m[j]];
        double l = lb ? lb[j] : 0.0;
        double u = ub ? ub[j] : HUGE_VAL;
        x_out[j] = opt_clamp(v, l, u);
        obj_val += c[j] * x_out[j];
    }
    free(yval);

    double max_viol = 0.0;
    for (i = 0; i < m_ub; i++) {
        double ax = 0.0;
        for (j = 0; j < n; j++) ax += a_ub[i * n + j] * x_out[j];
        double sl = b_ub[i] - ax;
        if (slack_out) slack_out[i] = sl;
        if (sl < -max_viol) max_viol = -sl;
    }
    for (i = 0; i < m_eq; i++) {
        double ax = 0.0;
        for (j = 0; j < n; j++) ax += a_eq[i * n + j] * x_out[j];
        double cv = b_eq[i] - ax;
        if (con_out) con_out[i] = cv;
        max_viol = fmax(max_viol, fabs(cv));
    }
    (void)c_offset;
    if (max_viol > 1e-4) {
        out->status = 4; out->success = 0; out->nit = nit; out->fun = obj_val;
        out->message = "Numerical difficulties encountered.";
    } else {
        out->status = 0; out->success = 1; out->nit = nit; out->fun = obj_val;
        out->message = "Optimization terminated successfully.";
    }

cleanup:
    free(lp.A); free(lp.b); free(lp.c_obj); free(c_p1); free(lp.Binv); free(lp.Bmat);
    free(lp.x_b); free(lp.d); free(lp.y); free(lp.basis); free(lp.is_art); free(lp.row_frozen);
    free(vkind); free(col_p); free(col_m); free(shift);
    return (s_rc == LAK_ENOMEM) ? LAK_ENOMEM : LAK_OK;
}
