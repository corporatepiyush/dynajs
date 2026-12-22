#include "../dyn-lak.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static int ode_push_step(lak_ode_res_t* res, double t_val, const double* y_val)
{
    size_t n = res->n;
    if (res->n_steps >= res->cap_steps) {
        size_t ncap = res->cap_steps ? res->cap_steps * 2u : 64u;
        if (ncap > SIZE_MAX / (n ? n : 1u)) return LAK_ENOMEM;
        size_t y_len = ncap * n;
        double* nt = (double*)realloc(res->t, ncap * sizeof(double));
        if (!nt) return LAK_ENOMEM;
        res->t = nt;
        double* ny = (double*)realloc(res->y, y_len * sizeof(double));
        if (!ny) return LAK_ENOMEM;
        res->y = ny;
        res->cap_steps = ncap;
    }
    res->t[res->n_steps] = t_val;
    memcpy(res->y + res->n_steps * n, y_val, n * sizeof(double));
    res->n_steps++;
    return LAK_OK;
}

static int ode_push_seg(lak_ode_res_t* res, double t0, double t1, uint32_t order, const double* y0, const double* q_flat)
{
    size_t n = res->n;
    size_t clen = (1u + (size_t)order) * n;
    if (res->n_segs >= res->cap_segs) {
        size_t ncap = res->cap_segs ? res->cap_segs * 2u : 32u;
        lak_ode_seg_meta_t* nm = (lak_ode_seg_meta_t*)realloc(res->seg_meta, ncap * sizeof *nm);
        if (!nm) return LAK_ENOMEM;
        res->seg_meta = nm;
        res->cap_segs = ncap;
    }
    if (res->coeff_len + clen > res->coeff_cap) {
        size_t ncap = res->coeff_cap ? res->coeff_cap * 2u : clen * 32u;
        while (ncap < res->coeff_len + clen) {
            if (ncap > SIZE_MAX / 2u) return LAK_ENOMEM;
            ncap *= 2u;
        }
        double* nc = (double*)realloc(res->seg_coeffs, ncap * sizeof(double));
        if (!nc) return LAK_ENOMEM;
        res->seg_coeffs = nc;
        res->coeff_cap = ncap;
    }
    res->seg_meta[res->n_segs].t0 = t0;
    res->seg_meta[res->n_segs].t1 = t1;
    res->seg_meta[res->n_segs].order = order;
    res->seg_meta[res->n_segs].pad_ = 0;
    double* dst = res->seg_coeffs + res->coeff_len;
    memcpy(dst, y0, n * sizeof(double));
    memcpy(dst + n, q_flat, (size_t)order * n * sizeof(double));
    res->coeff_len += clen;
    res->n_segs++;
    return LAK_OK;
}

static int ode_push_event(lak_ode_res_t* res, size_t k, double t_ev, const double* y_ev)
{
    size_t n = res->n;
    if (k >= res->n_events) return LAK_EINVAL;
    if (res->ev_counts[k] >= res->ev_caps[k]) {
        size_t ncap = res->ev_caps[k] ? res->ev_caps[k] * 2u : 8u;
        if (ncap > SIZE_MAX / (n ? n : 1u)) return LAK_ENOMEM;
        size_t y_len = ncap * n;
        double* nt = (double*)realloc(res->ev_t[k], ncap * sizeof(double));
        if (!nt) return LAK_ENOMEM;
        res->ev_t[k] = nt;
        double* ny = (double*)realloc(res->ev_y[k], y_len * sizeof(double));
        if (!ny) return LAK_ENOMEM;
        res->ev_y[k] = ny;
        res->ev_caps[k] = ncap;
    }
    res->ev_t[k][res->ev_counts[k]] = t_ev;
    memcpy(res->ev_y[k] + res->ev_counts[k] * n, y_ev, n * sizeof(double));
    res->ev_counts[k]++;
    return LAK_OK;
}

static void ode_eval_poly(size_t n, uint32_t order, double t0, double t1, const double* coeffs, double t, double* y_out)
{
    double h = t1 - t0;
    double th = (h != 0.0) ? ((t - t0) / h) : 0.0;
    size_t i;
    uint32_t p;
    memcpy(y_out, coeffs, n * sizeof(double));
    if (order == 0) return;
    for (i = 0; i < n; i++) {
        double acc = 0.0;
        for (p = order; p >= 1; p--) {
            acc = acc * th + coeffs[(size_t)p * n + i];
        }
        y_out[i] += h * th * acc;
    }
}

int lak_ode_eval_dense(const lak_ode_res_t* sol, double t, double* y_out)
{
    size_t n;
    if (!sol || !y_out || sol->n == 0 || sol->n_segs == 0) return LAK_EINVAL;
    n = sol->n;
    double dir = (sol->seg_meta[sol->n_segs - 1u].t1 >= sol->seg_meta[0].t0) ? 1.0 : -1.0;

    // Binary search matching segment along integration direction.
    size_t lo = 0, hi = sol->n_segs - 1u;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        double t1 = sol->seg_meta[mid].t1;
        if (dir > 0.0) {
            if (t <= t1) hi = mid;
            else lo = mid + 1u;
        } else {
            if (t >= t1) hi = mid;
            else lo = mid + 1u;
        }
    }
    // Offset into seg_coeffs (uniform order across segments for any given solve)
    size_t ord = sol->seg_meta[0].order;
    size_t stride = (1u + ord) * n;
    const lak_ode_seg_meta_t* sm = &sol->seg_meta[lo];
    ode_eval_poly(n, sm->order, sm->t0, sm->t1, sol->seg_coeffs + lo * stride, t, y_out);
    return LAK_OK;
}

void lak_ode_res_free(lak_ode_res_t* res)
{
    size_t k;
    if (!res) return;
    free(res->t);
    free(res->y);
    free(res->seg_meta);
    free(res->seg_coeffs);
    if (res->ev_t) {
        for (k = 0; k < res->n_events; k++) free(res->ev_t[k]);
        free(res->ev_t);
    }
    if (res->ev_y) {
        for (k = 0; k < res->n_events; k++) free(res->ev_y[k]);
        free(res->ev_y);
    }
    free(res->ev_counts);
    free(res->ev_caps);
    memset(res, 0, sizeof *res);
}

static double ode_rms_norm(size_t n, const double* num, const double* den)
{
    size_t i;
    double s = 0.0;
    for (i = 0; i < n; i++) {
        double r = num[i] / den[i];
        s += r * r;
    }
    return sqrt(s / (double)n);
}

static void ode_fill_scale(size_t n, const double* y0, const double* y1, double rtol, const double* atol, size_t n_atol, double* sc)
{
    size_t i;
    for (i = 0; i < n; i++) {
        double a = (n_atol == n) ? atol[i] : atol[0];
        double ym = y1 ? fmax(fabs(y0[i]), fabs(y1[i])) : fabs(y0[i]);
        sc[i] = a + rtol * ym;
    }
}

static int ode_select_first_step(size_t n, double t0, double dir, double t_bound, double max_step,
    const double* y0, const double* f0, lak_ode_fn fn, void* udata,
    double rtol, const double* atol, size_t n_atol, size_t order,
    double* y1_tmp, double* f1_tmp, double* sc_tmp, double* h_out, size_t* nfev)
{
    size_t i;
    ode_fill_scale(n, y0, NULL, rtol, atol, n_atol, sc_tmp);
    double d0 = ode_rms_norm(n, y0, sc_tmp);
    double d1 = ode_rms_norm(n, f0, sc_tmp);
    double h0 = (d0 < 1e-5 || d1 < 1e-5) ? 1e-6 : 0.01 * (d0 / d1);
    double rem = fabs(t_bound - t0);
    if (h0 > rem) h0 = rem;
    if (h0 > max_step) h0 = max_step;

    for (i = 0; i < n; i++) y1_tmp[i] = y0[i] + dir * h0 * f0[i];
    if (fn(t0 + dir * h0, n, y1_tmp, f1_tmp, udata) != 0) return LAK_ECALLBACK;
    (*nfev)++;
    for (i = 0; i < n; i++) f1_tmp[i] -= f0[i];
    double d2 = ode_rms_norm(n, f1_tmp, sc_tmp) / (h0 > 0.0 ? h0 : 1e-12);

    double max_d12 = fmax(d1, d2);
    double h1 = (max_d12 <= 1e-15) ? fmax(1e-6, h0 * 1e-3) : pow(0.01 / max_d12, 1.0 / (double)(order + 1u));
    double h = fmin(100.0 * h0, h1);
    h = fmin(h, rem);
    h = fmin(h, max_step);
    *h_out = fmax(h, 1e-15);
    return LAK_OK;
}

typedef struct {
    size_t ev_idx;
    size_t n;
    uint32_t order;
    double t0;
    double t1;
    const double* coeffs;
    lak_ode_ev_fn ev_fn;
    void* udata;
    double* y_scratch;
} ode_ev_brent_ctx_t;

static int ode_ev_scalar_cb(double t, double* out, void* udata)
{
    ode_ev_brent_ctx_t* ec = (ode_ev_brent_ctx_t*)udata;
    ode_eval_poly(ec->n, ec->order, ec->t0, ec->t1, ec->coeffs, t, ec->y_scratch);
    return ec->ev_fn(ec->ev_idx, t, ec->n, ec->y_scratch, out, ec->udata);
}

static int ode_process_events(lak_ode_res_t* res, size_t n_events, lak_ode_ev_fn ev_fn,
    const int* ev_terminal, const int* ev_dir, void* udata,
    double t_old, double t_new, uint32_t poly_order, const double* poly_coeffs,
    double* g_old, double* g_new, double* y_tmp, int* term_hit_out, double* term_t_out)
{
    size_t k;
    double dir = (t_new >= t_old) ? 1.0 : -1.0;
    double best_term_abs = HUGE_VAL;
    int term_hit = 0;
    double term_t = t_new;

    if (n_events == 0) {
        *term_hit_out = 0;
        return LAK_OK;
    }

    // Collect roots across all events on [t_old, t_new], find earliest terminal if any.
    double* ev_roots = (double*)malloc(n_events * sizeof(double));
    uint8_t* ev_hit = (uint8_t*)calloc(n_events, 1);
    if (!ev_roots || !ev_hit) {
        free(ev_roots); free(ev_hit);
        return LAK_ENOMEM;
    }

    for (k = 0; k < n_events; k++) {
        double gk = 0.0;
        ode_eval_poly(res->n, poly_order, t_old, t_new, poly_coeffs, t_new, y_tmp);
        if (ev_fn(k, t_new, res->n, y_tmp, &gk, udata) != 0) {
            free(ev_roots); free(ev_hit);
            return LAK_ECALLBACK;
        }
        g_new[k] = gk;

        double up = (g_old[k] <= 0.0 && gk >= 0.0);
        double down = (g_old[k] >= 0.0 && gk <= 0.0);
        // Zero at t_old alone was already handled on step 0 or prior step unless moving through zero.
        int cross = 0;
        int d_req = ev_dir ? ev_dir[k] : 0;
        if (g_old[k] != 0.0 || gk != 0.0) {
            if (d_req > 0) cross = (up && g_old[k] < 0.0);
            else if (d_req < 0) cross = (down && g_old[k] > 0.0);
            else cross = (g_old[k] < 0.0 && gk >= 0.0) || (g_old[k] > 0.0 && gk <= 0.0);
        }
        if (cross) {
            double rt = t_new;
            if (gk != 0.0) {
                ode_ev_brent_ctx_t ec;
                lak_root_res_t rr;
                ec.ev_idx = k; ec.n = res->n; ec.order = poly_order;
                ec.t0 = t_old; ec.t1 = t_new; ec.coeffs = poly_coeffs;
                ec.ev_fn = ev_fn; ec.udata = udata; ec.y_scratch = y_tmp;
                double tol = 4.0 * DBL_EPSILON * fmax(1.0, fabs(t_new - t_old));
                int rc = lak_opt_brentq(ode_ev_scalar_cb, &ec, t_old, t_new, tol, 4.0 * DBL_EPSILON, 80, &rr);
                if (rc != LAK_OK && rc != LAK_EINVAL) {
                    free(ev_roots); free(ev_hit);
                    return rc;
                }
                if (rc == LAK_OK) rt = rr.root;
            }
            ev_hit[k] = 1;
            ev_roots[k] = rt;
            if (ev_terminal && ev_terminal[k]) {
                double dist = dir * (rt - t_old);
                if (dist < best_term_abs) {
                    best_term_abs = dist;
                    term_t = rt;
                    term_hit = 1;
                }
            }
        }
    }

    for (k = 0; k < n_events; k++) {
        g_old[k] = g_new[k];
        if (!ev_hit[k]) continue;
        if (term_hit && dir * (ev_roots[k] - term_t) > 1e-13 * fabs(t_new - t_old))
            continue;
        ode_eval_poly(res->n, poly_order, t_old, t_new, poly_coeffs, ev_roots[k], y_tmp);
        if (ode_push_event(res, k, ev_roots[k], y_tmp) != LAK_OK) {
            free(ev_roots); free(ev_hit);
            return LAK_ENOMEM;
        }
    }

    free(ev_roots);
    free(ev_hit);
    *term_hit_out = term_hit;
    *term_t_out = term_t;
    return LAK_OK;
}

static int ode_rk45(size_t n, double t0, double tf, const double* y0,
    lak_ode_fn fn, size_t n_events, lak_ode_ev_fn ev_fn, const int* ev_terminal, const int* ev_dir,
    void* udata, const double* t_eval, size_t n_eval,
    double rtol, const double* atol, size_t n_atol,
    double first_step, double max_step, size_t max_steps, int keep_dense,
    lak_ode_res_t* out)
{
    static const double c[6] = { 0.0, 0.2, 0.3, 0.8, 8.0 / 9.0, 1.0 };
    static const double a[6][6] = {
        { 0 },
        { 0.2 },
        { 3.0 / 40.0, 9.0 / 40.0 },
        { 44.0 / 45.0, -56.0 / 15.0, 32.0 / 9.0 },
        { 19372.0 / 6561.0, -25360.0 / 2187.0, 64448.0 / 6561.0, -212.0 / 729.0 },
        { 9017.0 / 3168.0, -355.0 / 33.0, 46732.0 / 5247.0, 49.0 / 176.0, -5103.0 / 18656.0 }
    };
    static const double b[6] = { 35.0 / 384.0, 0.0, 500.0 / 1113.0, 125.0 / 192.0, -2187.0 / 6784.0, 11.0 / 84.0 };
    static const double e[7] = { -71.0 / 57600.0, 0.0, 71.0 / 16695.0, -71.0 / 1920.0, 17253.0 / 339200.0, -22.0 / 525.0, 1.0 / 40.0 };
    static const double P[7][4] = {
        { 1.0, -8048581381.0 / 2820520608.0, 8663915743.0 / 2820520608.0, -12715105075.0 / 11282082432.0 },
        { 0.0, 0.0, 0.0, 0.0 },
        { 0.0, 131558114200.0 / 32700410799.0, -68118460800.0 / 10900136933.0, 87487479700.0 / 32700410799.0 },
        { 0.0, -1754552775.0 / 470086768.0, 14199869525.0 / 1410260304.0, -10690763975.0 / 1880347072.0 },
        { 0.0, 127303824393.0 / 49829197408.0, -318862633887.0 / 49829197408.0, 701980252875.0 / 199316789632.0 },
        { 0.0, -282668133.0 / 205662961.0, 2019193451.0 / 616988883.0, -1453857185.0 / 822651844.0 },
        { 0.0, 40617522.0 / 29380423.0, -110615467.0 / 29380423.0, 69997945.0 / 29380423.0 }
    };

    double *ws = NULL, *y, *y_new, *K, *f, *sc, *err_v, *poly, *g_old = NULL, *g_new = NULL;
    size_t i, s, j, ev_i = 0, step_cnt = 0;
    int rc = LAK_OK;
    double dir = (tf >= t0) ? 1.0 : -1.0;

    if (n > (SIZE_MAX - 1u) / 17u) return LAK_ENOMEM;
    size_t ws_len = 17u * n;
    ws = (double*)calloc(ws_len, sizeof(double));
    if (!ws) return LAK_ENOMEM;
    if (n_events > 0) {
        g_old = (double*)calloc(n_events, sizeof(double));
        g_new = (double*)calloc(n_events, sizeof(double));
        if (!g_old || !g_new) { rc = LAK_ENOMEM; goto done; }
    }

    y = ws;
    y_new = y + n;
    K = y_new + n;
    f = K + 7u * n;
    sc = f + n;
    err_v = sc + n;
    poly = err_v + n;

    memcpy(y, y0, n * sizeof(double));
    if (fn(t0, n, y, K, udata) != 0) { rc = LAK_ECALLBACK; goto done; }
    out->nfev++;

    for (i = 0; i < n_events; i++) {
        if (ev_fn(i, t0, n, y, &g_old[i], udata) != 0) { rc = LAK_ECALLBACK; goto done; }
    }

    if (!t_eval) {
        if (ode_push_step(out, t0, y) != LAK_OK) { rc = LAK_ENOMEM; goto done; }
    } else if (ev_i < n_eval && t_eval[ev_i] == t0) {
        if (ode_push_step(out, t0, y) != LAK_OK) { rc = LAK_ENOMEM; goto done; }
        ev_i++;
    }

    double t = t0;
    double h_abs = 0.0;
    if (t == tf) {
        out->success = 1; out->status = 0;
        out->message = "The solver successfully reached the end of the integration interval.";
        goto done;
    }

    if (first_step > 0.0) {
        h_abs = fmin(first_step, fmin(fabs(tf - t0), max_step));
    } else {
        rc = ode_select_first_step(n, t0, dir, tf, max_step, y, K, fn, udata, rtol, atol, n_atol, 4u,
            y_new, K + n, sc, &h_abs, &out->nfev);
        if (rc != LAK_OK) goto done;
    }

    int need_poly = (keep_dense || t_eval != NULL || n_events > 0);
    while (dir * (t - tf) < 0.0) {
        if (step_cnt >= max_steps) {
            out->success = 0; out->status = -1;
            out->message = "Maximum number of steps exceeded.";
            break;
        }
        double min_step = 10.0 * fabs(nextafter(t, t + dir) - t);
        if (h_abs > max_step) h_abs = max_step;
        if (h_abs < min_step) h_abs = min_step;

        int accepted = 0;
        double h = 0.0, t_new = 0.0, err_norm = 0.0;

        while (!accepted) {
            if (h_abs < min_step) {
                out->success = 0; out->status = -1;
                out->message = "Required step size is less than spacing between numbers.";
                goto done_loop;
            }
            h = dir * h_abs;
            t_new = t + h;
            if (dir * (t_new - tf) >= 0.0) {
                t_new = tf;
                h = tf - t;
                h_abs = fabs(h);
            }

            for (s = 1; s < 6; s++) {
                memcpy(y_new, y, n * sizeof(double));
                for (j = 0; j < s; j++) {
                    double hs = h * a[s][j];
                    const double* kj = K + j * n;
                    if (hs == 0.0) continue;
                    for (i = 0; i < n; i++) y_new[i] += hs * kj[i];
                }
                if (fn(t + c[s] * h, n, y_new, K + s * n, udata) != 0) { rc = LAK_ECALLBACK; goto done; }
                out->nfev++;
            }

            memcpy(y_new, y, n * sizeof(double));
            for (j = 0; j < 6; j++) {
                double hb = h * b[j];
                const double* kj = K + j * n;
                if (hb == 0.0) continue;
                for (i = 0; i < n; i++) y_new[i] += hb * kj[i];
            }
            if (fn(t_new, n, y_new, K + 6u * n, udata) != 0) { rc = LAK_ECALLBACK; goto done; }
            out->nfev++;

            memset(err_v, 0, n * sizeof(double));
            for (j = 0; j < 7; j++) {
                double he = h * e[j];
                const double* kj = K + j * n;
                for (i = 0; i < n; i++) err_v[i] += he * kj[i];
            }
            ode_fill_scale(n, y, y_new, rtol, atol, n_atol, sc);
            err_norm = ode_rms_norm(n, err_v, sc);
            if (!isfinite(err_norm)) {
                h_abs *= 0.25;
                continue;
            }
            if (err_norm < 1.0) {
                accepted = 1;
                double fac = (err_norm == 0.0) ? 10.0 : fmin(10.0, 0.9 * pow(err_norm, -0.2));
                h_abs *= fac;
            } else {
                h_abs *= fmax(0.2, 0.9 * pow(err_norm, -0.2));
            }
        }

        step_cnt++;
        if (need_poly) {
            memcpy(poly, y, n * sizeof(double));
            for (j = 0; j < 4; j++) {
                double* qj = poly + (j + 1u) * n;
                memset(qj, 0, n * sizeof(double));
                for (s = 0; s < 7; s++) {
                    double psj = P[s][j];
                    const double* ks = K + s * n;
                    if (psj == 0.0) continue;
                    for (i = 0; i < n; i++) qj[i] += ks[i] * psj;
                }
            }
        }

        int term_hit = 0;
        double term_t = t_new;
        if (n_events > 0) {
            rc = ode_process_events(out, n_events, ev_fn, ev_terminal, ev_dir, udata,
                t, t_new, 4u, poly, g_old, g_new, f, &term_hit, &term_t);
            if (rc != LAK_OK) goto done;
        }

        double eff_t_end = term_hit ? term_t : t_new;
        if (keep_dense) {
            if (ode_push_seg(out, t, eff_t_end, 4u, y, poly + n) != LAK_OK) { rc = LAK_ENOMEM; goto done; }
            if (term_hit && eff_t_end != t_new) {
                // Keep original poly interval length so evaluation at any t in [t, term_t] uses true h
                out->seg_meta[out->n_segs - 1u].t1 = t_new;
            }
        }

        if (t_eval) {
            while (ev_i < n_eval && dir * (t_eval[ev_i] - eff_t_end) <= 1e-13 * fabs(h)) {
                ode_eval_poly(n, 4u, t, t_new, poly, t_eval[ev_i], f);
                if (ode_push_step(out, t_eval[ev_i], f) != LAK_OK) { rc = LAK_ENOMEM; goto done; }
                ev_i++;
            }
        } else {
            if (term_hit && eff_t_end != t_new) {
                ode_eval_poly(n, 4u, t, t_new, poly, eff_t_end, f);
                if (ode_push_step(out, eff_t_end, f) != LAK_OK) { rc = LAK_ENOMEM; goto done; }
            } else {
                if (ode_push_step(out, t_new, y_new) != LAK_OK) { rc = LAK_ENOMEM; goto done; }
            }
        }

        if (term_hit) {
            out->success = 1; out->status = 1;
            out->message = "A termination event occurred.";
            goto done;
        }

        t = t_new;
        memcpy(y, y_new, n * sizeof(double));
        memcpy(K, K + 6u * n, n * sizeof(double));
    }

done_loop:
    if (dir * (t - tf) >= 0.0 && out->status == 0) {
        out->success = 1; out->status = 0;
        out->message = "The solver successfully reached the end of the integration interval.";
    }
done:
    free(g_old);
    free(g_new);
    free(ws);
    return rc;
}

static void radau_init_tableau(double c[3], double A[3][3], double* gamma_out, double eZ_out[3], double* e0_out)
{
    double sq6 = sqrt(6.0);
    c[0] = (4.0 - sq6) / 10.0;
    c[1] = (4.0 + sq6) / 10.0;
    c[2] = 1.0;

    // Solve sum_{j=0..2} A[i][j] * c[j]^q = c[i]^(q+1) / (q+1) for q = 0, 1, 2
    double V[9], rhs[9];
    size_t i, j;
    for (i = 0; i < 3; i++) {
        for (j = 0; j < 3; j++) V[j * 3u + i] = (j == 0) ? 1.0 : (j == 1 ? c[i] : c[i] * c[i]);
        for (j = 0; j < 3; j++) {
            double powc = (j == 0) ? c[i] : (j == 1 ? c[i] * c[i] : c[i] * c[i] * c[i]);
            rhs[j * 3u + i] = powc / (double)(j + 1u);
        }
    }
    double A_col[9];
    lak_solve_lu_f64(3u, 3u, V, rhs, A_col);
    for (i = 0; i < 3; i++)
        for (j = 0; j < 3; j++) A[i][j] = A_col[j * 3u + i];

    // Real eigenvalue of A^{-1}: MU_REAL = 3.6378342527444957322... -> gamma = 1 / MU_REAL
    double gamma = 1.0 / 3.6378342527444957322084208;
    *gamma_out = gamma;
    *e0_out = gamma;

    // Solve 3rd-order embedded weights b* with b0* = gamma:
    // sum_{j=0..2} b*[j] * c[j]^q = 1/(q+1) - (q==0 ? gamma : 0) for q=0,1,2
    double V2[9], rhs2[3], bstar[3];
    for (j = 0; j < 3; j++) {
        V2[0 * 3u + j] = 1.0;
        V2[1 * 3u + j] = c[j];
        V2[2 * 3u + j] = c[j] * c[j];
    }
    rhs2[0] = 1.0 - gamma;
    rhs2[1] = 0.5;
    rhs2[2] = 1.0 / 3.0;
    lak_solve_lu_f64(3u, 1u, V2, rhs2, bstar);

    // eZ^T = (b* - b)^T * A^{-1} where b = A[2][*]
    double db[3], AT[9];
    for (i = 0; i < 3; i++) {
        db[i] = bstar[i] - A[2][i];
        for (j = 0; j < 3; j++)
            AT[j * 3u + i] = A[i][j];
    }
    lak_solve_lu_f64(3u, 1u, AT, db, eZ_out);
}

// Compute Lagrange collocation polynomial y(t0 + th*h) = y0 + h*th*(Q0 + th*(Q1 + th*Q2)) where y(t0+c_s*h)=y0+Z_s
static void radau_collocation_coeffs(size_t n, double h, const double c[3], const double* Z, double* Q_out)
{
    double V[9], rhs[9], W[9];
    size_t i, j, s;
    for (i = 0; i < 3; i++) {
        V[i * 3u + 0] = c[i];
        V[i * 3u + 1] = c[i] * c[i];
        V[i * 3u + 2] = c[i] * c[i] * c[i];
    }
    for (i = 0; i < 9; i++) rhs[i] = 0.0;
    for (i = 0; i < 3; i++) rhs[i * 3u + i] = 1.0;
    lak_solve_lu_f64(3u, 3u, V, rhs, W);

    double inv_h = (h != 0.0) ? (1.0 / h) : 0.0;
    memset(Q_out, 0, 3u * n * sizeof(double));
    for (j = 0; j < 3; j++) {
        for (s = 0; s < 3; s++) {
            double w = W[j * 3u + s] * inv_h;
            const double* zs = Z + s * n;
            for (i = 0; i < n; i++) Q_out[j * n + i] += w * zs[i];
        }
    }
}

static int radau_compute_jac(size_t n, double t, const double* y, const double* f0, const double* sc,
    lak_ode_fn fn, lak_ode_jac_fn jfn, void* udata, double* y_tmp, double* f_tmp, double* J_out,
    size_t* nfev, size_t* njev)
{
    size_t i, j;
    if (jfn) {
        int rc = jfn(t, n, y, J_out, udata);
        (*njev)++;
        if (rc != 0) return LAK_ECALLBACK;
        for (i = 0; i < n * n; i++)
            if (!isfinite(J_out[i])) return LAK_EINVAL;
        return LAK_OK;
    }
    memcpy(y_tmp, y, n * sizeof(double));
    const double eps_sqrt = 1.4901161193847656e-8;
    for (j = 0; j < n; j++) {
        double yj = y[j];
        double h = eps_sqrt * fmax(fabs(yj), sc[j]);
        if (h == 0.0) h = eps_sqrt;
        y_tmp[j] = yj + h;
        if (fn(t, n, y_tmp, f_tmp, udata) != 0) return LAK_ECALLBACK;
        (*nfev)++;
        for (i = 0; i < n; i++) J_out[i * n + j] = (f_tmp[i] - f0[i]) / h;
        y_tmp[j] = yj;
    }
    (*njev)++;
    return LAK_OK;
}

static int ode_radau(size_t n, double t0, double tf, const double* y0,
    lak_ode_fn fn, lak_ode_jac_fn jfn,
    size_t n_events, lak_ode_ev_fn ev_fn, const int* ev_terminal, const int* ev_dir,
    void* udata, const double* t_eval, size_t n_eval,
    double rtol, const double* atol, size_t n_atol,
    double first_step, double max_step, size_t max_steps, int keep_dense,
    lak_ode_res_t* out)
{
    double c[3], A[3][3], gamma = 0.0, eZ[3], e0 = 0.0;
    radau_init_tableau(c, A, &gamma, eZ, &e0);

    size_t n3 = 3u * n;
    if (n > SIZE_MAX / n || n3 > SIZE_MAX / n3) return LAK_ENOMEM;
    size_t nn = n * n, n3n3 = n3 * n3;
    if (nn > SIZE_MAX / 2 || n3n3 > SIZE_MAX - 2u * nn - 24u * n) return LAK_ENOMEM;

    double *ws = NULL, *y, *y_new, *f0, *Z, *F, *dZ, *rhs, *sc, *err_r, *err_v, *poly, *J, *M1, *M3, *y_tmp, *f_tmp;
    double *g_old = NULL, *g_new = NULL;
    size_t i, j, r_s, c_s, ev_i = 0, step_cnt = 0;
    int rc = LAK_OK;
    double dir = (tf >= t0) ? 1.0 : -1.0;

    ws = (double*)calloc(n3n3 + 2u * nn + 24u * n, sizeof(double));
    if (!ws) return LAK_ENOMEM;
    if (n_events > 0) {
        g_old = (double*)calloc(n_events, sizeof(double));
        g_new = (double*)calloc(n_events, sizeof(double));
        if (!g_old || !g_new) { rc = LAK_ENOMEM; goto done; }
    }

    M3 = ws;
    J = M3 + n3n3;
    M1 = J + nn;
    y = M1 + nn;
    y_new = y + n;
    f0 = y_new + n;
    Z = f0 + n;
    F = Z + n3;
    dZ = F + n3;
    rhs = dZ + n3;
    sc = rhs + n3;
    err_r = sc + n;
    err_v = err_r + n;
    poly = err_v + n;
    y_tmp = poly + 4u * n;
    f_tmp = y_tmp + n;

    memcpy(y, y0, n * sizeof(double));
    if (fn(t0, n, y, f0, udata) != 0) { rc = LAK_ECALLBACK; goto done; }
    out->nfev++;

    for (i = 0; i < n_events; i++) {
        if (ev_fn(i, t0, n, y, &g_old[i], udata) != 0) { rc = LAK_ECALLBACK; goto done; }
    }

    if (!t_eval) {
        if (ode_push_step(out, t0, y) != LAK_OK) { rc = LAK_ENOMEM; goto done; }
    } else if (ev_i < n_eval && t_eval[ev_i] == t0) {
        if (ode_push_step(out, t0, y) != LAK_OK) { rc = LAK_ENOMEM; goto done; }
        ev_i++;
    }

    double t = t0;
    if (t == tf) {
        out->success = 1; out->status = 0;
        out->message = "The solver successfully reached the end of the integration interval.";
        goto done;
    }

    double h_abs = 0.0;
    if (first_step > 0.0) {
        h_abs = fmin(first_step, fmin(fabs(tf - t0), max_step));
    } else {
        rc = ode_select_first_step(n, t0, dir, tf, max_step, y, f0, fn, udata, rtol, atol, n_atol, 5u,
            y_tmp, f_tmp, sc, &h_abs, &out->nfev);
        if (rc != LAK_OK) goto done;
    }

    double newton_tol = fmax(10.0 * DBL_EPSILON / rtol, fmin(0.03, pow(rtol, 0.5)));
    int jac_current = 0;
    double lu_h = 0.0;
    int lu_valid = 0;
    int need_poly = (keep_dense || t_eval != NULL || n_events > 0);

    while (dir * (t - tf) < 0.0) {
        if (step_cnt >= max_steps) {
            out->success = 0; out->status = -1;
            out->message = "Maximum number of steps exceeded.";
            break;
        }
        double min_step = 10.0 * fabs(nextafter(t, t + dir) - t);
        if (h_abs > max_step) h_abs = max_step;
        if (h_abs < min_step) h_abs = min_step;

        if (!jac_current) {
            ode_fill_scale(n, y, NULL, rtol, atol, n_atol, sc);
            rc = radau_compute_jac(n, t, y, f0, sc, fn, jfn, udata, y_tmp, f_tmp, J, &out->nfev, &out->njev);
            if (rc != LAK_OK) goto done;
            jac_current = 1;
            lu_valid = 0;
        }

        int accepted = 0, need_new_jac = 0;
        double h = 0.0, t_new = 0.0, err_norm = 0.0;

        while (!accepted) {
            if (h_abs < min_step) {
                out->success = 0; out->status = -1;
                out->message = "Required step size is less than spacing between numbers.";
                goto done_loop;
            }
            h = dir * h_abs;
            t_new = t + h;
            if (dir * (t_new - tf) >= 0.0) {
                t_new = tf;
                h = tf - t;
                h_abs = fabs(h);
            }

            if (!lu_valid || fabs(h - lu_h) / fabs(lu_h) > 0.2) {
                memset(M3, 0, n3n3 * sizeof(double));
                for (r_s = 0; r_s < 3; r_s++) {
                    for (c_s = 0; c_s < 3; c_s++) {
                        double fac = -h * A[r_s][c_s];
                        for (i = 0; i < n; i++) {
                            size_t rr = r_s * n + i;
                            for (j = 0; j < n; j++) {
                                size_t cc = c_s * n + j;
                                M3[rr * n3 + cc] = ((r_s == c_s && i == j) ? 1.0 : 0.0) + fac * J[i * n + j];
                            }
                        }
                    }
                }
                for (i = 0; i < n; i++) {
                    for (j = 0; j < n; j++)
                        M1[i * n + j] = (i == j ? 1.0 : 0.0) - gamma * h * J[i * n + j];
                }
                lu_h = h;
                lu_valid = 1;
                out->nlu++;
            }

            // Initialize Z from zero (first step or after reject) or extrapolation along stages
            memset(Z, 0, n3 * sizeof(double));
            ode_fill_scale(n, y, NULL, rtol, atol, n_atol, sc);

            int converged = 0;
            double old_norm = 1.0, rate = 0.0;
            size_t kit;
            for (kit = 0; kit < 6; kit++) {
                for (r_s = 0; r_s < 3; r_s++) {
                    for (i = 0; i < n; i++) y_tmp[i] = y[i] + Z[r_s * n + i];
                    if (fn(t + c[r_s] * h, n, y_tmp, F + r_s * n, udata) != 0) { rc = LAK_ECALLBACK; goto done; }
                    out->nfev++;
                }
                for (r_s = 0; r_s < 3; r_s++) {
                    for (i = 0; i < n; i++) {
                        double s_f = 0.0;
                        for (c_s = 0; c_s < 3; c_s++) s_f += h * A[r_s][c_s] * F[c_s * n + i];
                        rhs[r_s * n + i] = s_f - Z[r_s * n + i];
                    }
                }
                if (lak_solve_lu_f64(n3, 1u, M3, rhs, dZ) != LAK_OK) {
                    converged = 0;
                    break;
                }
                double d_norm = 0.0;
                for (r_s = 0; r_s < 3; r_s++) {
                    double rn = ode_rms_norm(n, dZ + r_s * n, sc);
                    if (rn > d_norm) d_norm = rn;
                }
                for (i = 0; i < n3; i++) Z[i] += dZ[i];
                if (!isfinite(d_norm)) { converged = 0; break; }
                if (kit > 0) {
                    rate = fmax(0.2 * rate, d_norm / fmax(old_norm, 1e-16));
                    if (rate >= 0.8) { converged = 0; break; }
                    double theta_est = rate / (1.0 - rate);
                    if (theta_est * d_norm <= newton_tol) { converged = 1; break; }
                } else if (d_norm <= newton_tol * 0.1) {
                    converged = 1; break;
                }
                old_norm = d_norm;
            }

            if (!converged) {
                if (!need_new_jac && !jac_current) {
                    rc = radau_compute_jac(n, t, y, f0, sc, fn, jfn, udata, y_tmp, f_tmp, J, &out->nfev, &out->njev);
                    if (rc != LAK_OK) goto done;
                    jac_current = 1;
                    lu_valid = 0;
                    need_new_jac = 1;
                    continue;
                }
                h_abs *= 0.5;
                continue;
            }

            // Accepted candidate y_new = y + Z_2 (since c_3 == 1 in Radau IIA!)
            for (i = 0; i < n; i++) y_new[i] = y[i] + Z[2u * n + i];
            ode_fill_scale(n, y, y_new, rtol, atol, n_atol, sc);

            for (i = 0; i < n; i++)
                err_r[i] = e0 * h * f0[i] + eZ[0] * Z[i] + eZ[1] * Z[n + i] + eZ[2] * Z[2u * n + i];
            if (lak_solve_lu_f64(n, 1u, M1, err_r, err_v) != LAK_OK) {
                h_abs *= 0.5;
                continue;
            }
            err_norm = ode_rms_norm(n, err_v, sc);
            if (!isfinite(err_norm)) {
                h_abs *= 0.25;
                continue;
            }
            if (err_norm < 1.0) {
                accepted = 1;
                double q_ord = 0.25;
                double fac = (err_norm == 0.0) ? 5.0 : fmin(5.0, 0.9 * pow(err_norm, -q_ord));
                if (fac < 1.0 && fac >= 0.8) fac = 1.0;
                h_abs *= fac;
            } else {
                h_abs *= fmax(0.2, 0.9 * pow(err_norm, -0.25));
            }
        }

        step_cnt++;
        if (need_poly) {
            memcpy(poly, y, n * sizeof(double));
            radau_collocation_coeffs(n, h, c, Z, poly + n);
        }

        int term_hit = 0;
        double term_t = t_new;
        if (n_events > 0) {
            rc = ode_process_events(out, n_events, ev_fn, ev_terminal, ev_dir, udata,
                t, t_new, 3u, poly, g_old, g_new, f_tmp, &term_hit, &term_t);
            if (rc != LAK_OK) goto done;
        }

        double eff_t_end = term_hit ? term_t : t_new;
        if (keep_dense) {
            if (ode_push_seg(out, t, eff_t_end, 3u, y, poly + n) != LAK_OK) { rc = LAK_ENOMEM; goto done; }
            if (term_hit && eff_t_end != t_new)
                out->seg_meta[out->n_segs - 1u].t1 = t_new;
        }

        if (t_eval) {
            while (ev_i < n_eval && dir * (t_eval[ev_i] - eff_t_end) <= 1e-13 * fabs(h)) {
                ode_eval_poly(n, 3u, t, t_new, poly, t_eval[ev_i], f_tmp);
                if (ode_push_step(out, t_eval[ev_i], f_tmp) != LAK_OK) { rc = LAK_ENOMEM; goto done; }
                ev_i++;
            }
        } else {
            if (term_hit && eff_t_end != t_new) {
                ode_eval_poly(n, 3u, t, t_new, poly, eff_t_end, f_tmp);
                if (ode_push_step(out, eff_t_end, f_tmp) != LAK_OK) { rc = LAK_ENOMEM; goto done; }
            } else {
                if (ode_push_step(out, t_new, y_new) != LAK_OK) { rc = LAK_ENOMEM; goto done; }
            }
        }

        if (term_hit) {
            out->success = 1; out->status = 1;
            out->message = "A termination event occurred.";
            goto done;
        }

        t = t_new;
        memcpy(y, y_new, n * sizeof(double));
        if (fn(t, n, y, f0, udata) != 0) { rc = LAK_ECALLBACK; goto done; }
        out->nfev++;
        jac_current = 0;
    }

done_loop:
    if (dir * (t - tf) >= 0.0 && out->status == 0) {
        out->success = 1; out->status = 0;
        out->message = "The solver successfully reached the end of the integration interval.";
    }
done:
    free(g_old);
    free(g_new);
    free(ws);
    return rc;
}

int lak_ode_solve_ivp(size_t n, double t0, double tf, const double* y0, int method,
    lak_ode_fn fn, lak_ode_jac_fn jac,
    size_t n_events, lak_ode_ev_fn ev_fn, const int* ev_terminal, const int* ev_dir,
    void* udata,
    const double* t_eval, size_t n_eval,
    double rtol, const double* atol, size_t n_atol,
    double first_step, double max_step, size_t max_steps, int keep_dense,
    lak_ode_res_t* out)
{
    double default_atol = 1e-6;
    if (n == 0 || !y0 || !fn || !out) return LAK_EINVAL;
    if (!isfinite(t0) || !isfinite(tf) || !isfinite(rtol) || rtol <= 0.0) return LAK_EINVAL;
    if (!atol || n_atol == 0) { atol = &default_atol; n_atol = 1u; }
    if (n_atol != 1u && n_atol != n) return LAK_EINVAL;
    if (max_step <= 0.0) max_step = HUGE_VAL;
    if (max_steps == 0) max_steps = 100000u;

    memset(out, 0, sizeof *out);
    out->n = n;
    out->n_events = n_events;
    if (n_events > 0) {
        if (!ev_fn) return LAK_EINVAL;
        out->ev_counts = (size_t*)calloc(n_events, sizeof(size_t));
        out->ev_caps = (size_t*)calloc(n_events, sizeof(size_t));
        out->ev_t = (double**)calloc(n_events, sizeof(double*));
        out->ev_y = (double**)calloc(n_events, sizeof(double*));
        if (!out->ev_counts || !out->ev_caps || !out->ev_t || !out->ev_y) {
            lak_ode_res_free(out);
            return LAK_ENOMEM;
        }
    }

    int rc;
    if (method == LAK_ODE_RADAU) {
        rc = ode_radau(n, t0, tf, y0, fn, jac, n_events, ev_fn, ev_terminal, ev_dir,
            udata, t_eval, n_eval, rtol, atol, n_atol, first_step, max_step, max_steps, keep_dense, out);
    } else {
        rc = ode_rk45(n, t0, tf, y0, fn, n_events, ev_fn, ev_terminal, ev_dir,
            udata, t_eval, n_eval, rtol, atol, n_atol, first_step, max_step, max_steps, keep_dense, out);
    }
    if (rc != LAK_OK)
        lak_ode_res_free(out);
    return rc;
}
