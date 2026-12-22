#include "graphk-int.h"

static inline int gk_k_stop(const dyn_gk_ctl_t* ctl, uint32_t* steps)
{
    return ctl && ctl->stop && !((*steps)++ & 4095u) && ctl->stop(ctl->ud);
}

static void gk_apply_damp(double* restrict nxt, const double* restrict init, uint32_t n, double damping)
{
    uint32_t v;
    double keep = 1.0 - damping;
    for (v = 0; v < n; v++)
        nxt[v] = damping * nxt[v] + keep * init[v];
}

static void gk_scale_src(double* restrict scaled, const double* restrict inv_src, const double* restrict cur, uint32_t n)
{
    uint32_t v;
    for (v = 0; v < n; v++)
        scaled[v] = inv_src[v] * cur[v];
}

static int gk_prop_sum_unweighted_none(const uint32_t* restrict off, const uint32_t* restrict tgt,
    const double* restrict cur, double* restrict nxt, uint32_t n, const dyn_gk_ctl_t* ctl, uint32_t* poll)
{
    uint32_t v;
    for (v = 0; v < n; v++) {
        uint32_t lo = off[v], hi = off[v + 1], e;
        double acc = 0.0;
        if (gk_k_stop(ctl, poll))
            return DYN_GK_E_CANCELLED;
        for (e = lo; e < hi; e++)
            acc += cur[tgt[e]];
        nxt[v] = acc;
    }
    return DYN_GK_OK;
}

static int gk_prop_sum_unweighted_row(const uint32_t* restrict off, const uint32_t* restrict tgt,
    const double* restrict cur, const double* restrict inv_dst, double* restrict nxt, uint32_t n,
    const dyn_gk_ctl_t* ctl, uint32_t* poll)
{
    uint32_t v;
    for (v = 0; v < n; v++) {
        uint32_t lo = off[v], hi = off[v + 1], e;
        double acc = 0.0;
        if (gk_k_stop(ctl, poll))
            return DYN_GK_E_CANCELLED;
        for (e = lo; e < hi; e++)
            acc += cur[tgt[e]];
        nxt[v] = acc * inv_dst[v];
    }
    return DYN_GK_OK;
}

static int gk_prop_sum_weighted_none(const uint32_t* restrict off, const uint32_t* restrict tgt,
    const double* restrict w, const double* restrict cur, double* restrict nxt, uint32_t n,
    const dyn_gk_ctl_t* ctl, uint32_t* poll)
{
    uint32_t v;
    for (v = 0; v < n; v++) {
        uint32_t lo = off[v], hi = off[v + 1], e;
        double acc = 0.0;
        if (gk_k_stop(ctl, poll))
            return DYN_GK_E_CANCELLED;
        for (e = lo; e < hi; e++)
            acc += w[e] * cur[tgt[e]];
        nxt[v] = acc;
    }
    return DYN_GK_OK;
}

static int gk_prop_sum_weighted_row(const uint32_t* restrict off, const uint32_t* restrict tgt,
    const double* restrict w, const double* restrict cur, const double* restrict inv_dst,
    double* restrict nxt, uint32_t n, const dyn_gk_ctl_t* ctl, uint32_t* poll)
{
    uint32_t v;
    for (v = 0; v < n; v++) {
        uint32_t lo = off[v], hi = off[v + 1], e;
        double acc = 0.0;
        if (gk_k_stop(ctl, poll))
            return DYN_GK_E_CANCELLED;
        for (e = lo; e < hi; e++)
            acc += w[e] * cur[tgt[e]];
        nxt[v] = acc * inv_dst[v];
    }
    return DYN_GK_OK;
}

static inline double gk_fmin_nan(double a, double b)
{
    return (a != a || b < a) ? (a != a ? a : b) : (b != b ? b : a);
}

static inline double gk_fmax_nan(double a, double b)
{
    return (a != a || b > a) ? (a != a ? a : b) : (b != b ? b : a);
}

static int gk_prop_min_unweighted(const uint32_t* restrict off, const uint32_t* restrict tgt,
    const double* restrict src, const double* restrict cur, const double* restrict inv_dst,
    int has_dst_scale, double* restrict nxt, uint32_t n, const dyn_gk_ctl_t* ctl, uint32_t* poll)
{
    uint32_t v;
    if (!has_dst_scale) {
        for (v = 0; v < n; v++) {
            uint32_t lo = off[v], hi = off[v + 1], e;
            double best;
            if (gk_k_stop(ctl, poll))
                return DYN_GK_E_CANCELLED;
            if (lo == hi) {
                nxt[v] = cur[v];
                continue;
            }
            best = src[tgt[lo]];
            for (e = lo + 1; e < hi; e++)
                best = gk_fmin_nan(best, src[tgt[e]]);
            nxt[v] = best;
        }
    } else {
        for (v = 0; v < n; v++) {
            uint32_t lo = off[v], hi = off[v + 1], e;
            double best, iv;
            if (gk_k_stop(ctl, poll))
                return DYN_GK_E_CANCELLED;
            if (lo == hi) {
                nxt[v] = cur[v];
                continue;
            }
            iv = inv_dst[v];
            best = iv * src[tgt[lo]];
            for (e = lo + 1; e < hi; e++)
                best = gk_fmin_nan(best, iv * src[tgt[e]]);
            nxt[v] = best;
        }
    }
    return DYN_GK_OK;
}

static int gk_prop_max_unweighted(const uint32_t* restrict off, const uint32_t* restrict tgt,
    const double* restrict src, const double* restrict cur, const double* restrict inv_dst,
    int has_dst_scale, double* restrict nxt, uint32_t n, const dyn_gk_ctl_t* ctl, uint32_t* poll)
{
    uint32_t v;
    if (!has_dst_scale) {
        for (v = 0; v < n; v++) {
            uint32_t lo = off[v], hi = off[v + 1], e;
            double best;
            if (gk_k_stop(ctl, poll))
                return DYN_GK_E_CANCELLED;
            if (lo == hi) {
                nxt[v] = cur[v];
                continue;
            }
            best = src[tgt[lo]];
            for (e = lo + 1; e < hi; e++)
                best = gk_fmax_nan(best, src[tgt[e]]);
            nxt[v] = best;
        }
    } else {
        for (v = 0; v < n; v++) {
            uint32_t lo = off[v], hi = off[v + 1], e;
            double best, iv;
            if (gk_k_stop(ctl, poll))
                return DYN_GK_E_CANCELLED;
            if (lo == hi) {
                nxt[v] = cur[v];
                continue;
            }
            iv = inv_dst[v];
            best = iv * src[tgt[lo]];
            for (e = lo + 1; e < hi; e++)
                best = gk_fmax_nan(best, iv * src[tgt[e]]);
            nxt[v] = best;
        }
    }
    return DYN_GK_OK;
}

static int gk_prop_min_weighted(const uint32_t* restrict off, const uint32_t* restrict tgt,
    const double* restrict w, const double* restrict src, const double* restrict cur,
    const double* restrict inv_dst, int has_dst_scale, double* restrict nxt, uint32_t n,
    const dyn_gk_ctl_t* ctl, uint32_t* poll)
{
    uint32_t v;
    if (!has_dst_scale) {
        for (v = 0; v < n; v++) {
            uint32_t lo = off[v], hi = off[v + 1], e;
            double best;
            if (gk_k_stop(ctl, poll))
                return DYN_GK_E_CANCELLED;
            if (lo == hi) {
                nxt[v] = cur[v];
                continue;
            }
            best = w[lo] * src[tgt[lo]];
            for (e = lo + 1; e < hi; e++)
                best = gk_fmin_nan(best, w[e] * src[tgt[e]]);
            nxt[v] = best;
        }
    } else {
        for (v = 0; v < n; v++) {
            uint32_t lo = off[v], hi = off[v + 1], e;
            double best, iv;
            if (gk_k_stop(ctl, poll))
                return DYN_GK_E_CANCELLED;
            if (lo == hi) {
                nxt[v] = cur[v];
                continue;
            }
            iv = inv_dst[v];
            best = (w[lo] * iv) * src[tgt[lo]];
            for (e = lo + 1; e < hi; e++)
                best = gk_fmin_nan(best, (w[e] * iv) * src[tgt[e]]);
            nxt[v] = best;
        }
    }
    return DYN_GK_OK;
}

static int gk_prop_max_weighted(const uint32_t* restrict off, const uint32_t* restrict tgt,
    const double* restrict w, const double* restrict src, const double* restrict cur,
    const double* restrict inv_dst, int has_dst_scale, double* restrict nxt, uint32_t n,
    const dyn_gk_ctl_t* ctl, uint32_t* poll)
{
    uint32_t v;
    if (!has_dst_scale) {
        for (v = 0; v < n; v++) {
            uint32_t lo = off[v], hi = off[v + 1], e;
            double best;
            if (gk_k_stop(ctl, poll))
                return DYN_GK_E_CANCELLED;
            if (lo == hi) {
                nxt[v] = cur[v];
                continue;
            }
            best = w[lo] * src[tgt[lo]];
            for (e = lo + 1; e < hi; e++)
                best = gk_fmax_nan(best, w[e] * src[tgt[e]]);
            nxt[v] = best;
        }
    } else {
        for (v = 0; v < n; v++) {
            uint32_t lo = off[v], hi = off[v + 1], e;
            double best, iv;
            if (gk_k_stop(ctl, poll))
                return DYN_GK_E_CANCELLED;
            if (lo == hi) {
                nxt[v] = cur[v];
                continue;
            }
            iv = inv_dst[v];
            best = (w[lo] * iv) * src[tgt[lo]];
            for (e = lo + 1; e < hi; e++)
                best = gk_fmax_nan(best, (w[e] * iv) * src[tgt[e]]);
            nxt[v] = best;
        }
    }
    return DYN_GK_OK;
}

int dyn_gk_propagate(const dyn_gk_csr_t* g, int weighted, const double* init, int op, uint32_t steps,
    double damping, int norm, double* out, const dyn_gk_ctl_t* ctl)
{
    uint32_t n = g->n, s, v, e, poll = 0;
    double *slab = NULL, *buf_a = NULL, *inv_dst = NULL, *inv_src = NULL, *scaled = NULL;
    const double* cur;
    double* nxt;
    int eff_norm = norm, rc = DYN_GK_OK;
    size_t n_aux = 0;
    if (n == 0)
        return DYN_GK_OK;
    if (steps == 0) {
        memcpy(out, init, (size_t)n * sizeof(double));
        return DYN_GK_OK;
    }
    if (op == DYN_GK_PROP_MEAN && eff_norm == DYN_GK_NORM_NONE)
        eff_norm = DYN_GK_NORM_ROW;
    if (steps > 1)
        n_aux += n;
    if (eff_norm == DYN_GK_NORM_ROW)
        n_aux += n;
    else if (eff_norm == DYN_GK_NORM_SYM)
        n_aux += (size_t)n * 3u;
    if (n_aux > 0) {
        double* p;
        slab = (double*)malloc(n_aux * sizeof(double));
        if (!slab)
            return DYN_GK_E_OOM;
        p = slab;
        if (steps > 1) {
            buf_a = p;
            p += n;
        }
        if (eff_norm == DYN_GK_NORM_ROW) {
            inv_dst = p;
            for (v = 0; v < n; v++) {
                double d = 0.0;
                if (gk_k_stop(ctl, &poll)) {
                    rc = DYN_GK_E_CANCELLED;
                    goto fail;
                }
                if (weighted && g->w) {
                    for (e = g->off[v]; e < g->off[v + 1]; e++)
                        d += g->w[e];
                } else {
                    d = (double)(g->off[v + 1] - g->off[v]);
                }
                inv_dst[v] = d != 0.0 ? 1.0 / d : 0.0;
            }
        } else if (eff_norm == DYN_GK_NORM_SYM) {
            inv_dst = p;
            inv_src = p + n;
            scaled = p + (size_t)n * 2u;
            memset(inv_src, 0, (size_t)n * sizeof(double));
            for (v = 0; v < n; v++) {
                double d = 0.0;
                if (gk_k_stop(ctl, &poll)) {
                    rc = DYN_GK_E_CANCELLED;
                    goto fail;
                }
                if (weighted && g->w) {
                    for (e = g->off[v]; e < g->off[v + 1]; e++) {
                        double ew = g->w[e];
                        d += ew;
                        inv_src[g->tgt[e]] += ew;
                    }
                } else {
                    d = (double)(g->off[v + 1] - g->off[v]);
                    for (e = g->off[v]; e < g->off[v + 1]; e++)
                        inv_src[g->tgt[e]] += 1.0;
                }
                inv_dst[v] = d > 0.0 ? 1.0 / sqrt(d) : 0.0;
            }
            for (v = 0; v < n; v++) {
                if (gk_k_stop(ctl, &poll)) {
                    rc = DYN_GK_E_CANCELLED;
                    goto fail;
                }
                inv_src[v] = inv_src[v] > 0.0 ? 1.0 / sqrt(inv_src[v]) : 0.0;
            }
        }
    }
    cur = init;
    for (s = 0; s < steps; s++) {
        const double* src = cur;
        int has_dst = (inv_dst != NULL);
        nxt = (((steps - s) & 1u) || !buf_a) ? out : buf_a;
        if (scaled && inv_src) {
            gk_scale_src(scaled, inv_src, cur, n);
            src = scaled;
        }
        if (op == DYN_GK_PROP_SUM || op == DYN_GK_PROP_MEAN) {
            if (weighted && g->w) {
                if (!has_dst)
                    rc = gk_prop_sum_weighted_none(g->off, g->tgt, g->w, src, nxt, n, ctl, &poll);
                else
                    rc = gk_prop_sum_weighted_row(g->off, g->tgt, g->w, src, inv_dst, nxt, n, ctl, &poll);
            } else {
                if (!has_dst)
                    rc = gk_prop_sum_unweighted_none(g->off, g->tgt, src, nxt, n, ctl, &poll);
                else
                    rc = gk_prop_sum_unweighted_row(g->off, g->tgt, src, inv_dst, nxt, n, ctl, &poll);
            }
        } else if (op == DYN_GK_PROP_MIN) {
            if (weighted && g->w)
                rc = gk_prop_min_weighted(g->off, g->tgt, g->w, src, cur, inv_dst, has_dst, nxt, n, ctl, &poll);
            else
                rc = gk_prop_min_unweighted(g->off, g->tgt, src, cur, inv_dst, has_dst, nxt, n, ctl, &poll);
        } else {
            if (weighted && g->w)
                rc = gk_prop_max_weighted(g->off, g->tgt, g->w, src, cur, inv_dst, has_dst, nxt, n, ctl, &poll);
            else
                rc = gk_prop_max_unweighted(g->off, g->tgt, src, cur, inv_dst, has_dst, nxt, n, ctl, &poll);
        }
        if (rc < 0)
            goto fail;
        if (damping < 1.0)
            gk_apply_damp(nxt, init, n, damping);
        cur = nxt;
    }
fail:
    free(slab);
    return rc;
}

static int gk_fp_round_or(const uint32_t* restrict off, const uint32_t* restrict tgt,
    uint32_t* restrict vals, const uint32_t* restrict wl_cur, uint32_t cur_len,
    uint32_t* restrict wl_nxt, uint64_t* restrict in_next, uint32_t* nxt_len_out,
    const dyn_gk_ctl_t* ctl, uint32_t* poll)
{
    uint32_t i, nxt_len = 0;
    for (i = 0; i < cur_len; i++) {
        uint32_t u = wl_cur[i], vu = vals[u], e, hi = off[u + 1];
        if (gk_k_stop(ctl, poll))
            return DYN_GK_E_CANCELLED;
        for (e = off[u]; e < hi; e++) {
            uint32_t v = tgt[e], ov = vals[v];
            if ((vu & ~ov) != 0) {
                vals[v] = ov | vu;
                if (!((in_next[v >> 6] >> (v & 63)) & 1u)) {
                    in_next[v >> 6] |= (uint64_t)1 << (v & 63);
                    wl_nxt[nxt_len++] = v;
                }
            }
        }
    }
    *nxt_len_out = nxt_len;
    return DYN_GK_OK;
}

static int gk_fp_round_and(const uint32_t* restrict off, const uint32_t* restrict tgt,
    uint32_t* restrict vals, const uint32_t* restrict wl_cur, uint32_t cur_len,
    uint32_t* restrict wl_nxt, uint64_t* restrict in_next, uint32_t* nxt_len_out,
    const dyn_gk_ctl_t* ctl, uint32_t* poll)
{
    uint32_t i, nxt_len = 0;
    for (i = 0; i < cur_len; i++) {
        uint32_t u = wl_cur[i], vu = vals[u], e, hi = off[u + 1];
        if (gk_k_stop(ctl, poll))
            return DYN_GK_E_CANCELLED;
        for (e = off[u]; e < hi; e++) {
            uint32_t v = tgt[e], ov = vals[v], nv = ov & vu;
            if (nv != ov) {
                vals[v] = nv;
                if (!((in_next[v >> 6] >> (v & 63)) & 1u)) {
                    in_next[v >> 6] |= (uint64_t)1 << (v & 63);
                    wl_nxt[nxt_len++] = v;
                }
            }
        }
    }
    *nxt_len_out = nxt_len;
    return DYN_GK_OK;
}

static int gk_fp_round_min(const uint32_t* restrict off, const uint32_t* restrict tgt,
    uint32_t* restrict vals, const uint32_t* restrict wl_cur, uint32_t cur_len,
    uint32_t* restrict wl_nxt, uint64_t* restrict in_next, uint32_t* nxt_len_out,
    const dyn_gk_ctl_t* ctl, uint32_t* poll)
{
    uint32_t i, nxt_len = 0;
    for (i = 0; i < cur_len; i++) {
        uint32_t u = wl_cur[i], vu = vals[u], e, hi = off[u + 1];
        if (gk_k_stop(ctl, poll))
            return DYN_GK_E_CANCELLED;
        for (e = off[u]; e < hi; e++) {
            uint32_t v = tgt[e];
            if (vu < vals[v]) {
                vals[v] = vu;
                if (!((in_next[v >> 6] >> (v & 63)) & 1u)) {
                    in_next[v >> 6] |= (uint64_t)1 << (v & 63);
                    wl_nxt[nxt_len++] = v;
                }
            }
        }
    }
    *nxt_len_out = nxt_len;
    return DYN_GK_OK;
}

static int gk_fp_round_max(const uint32_t* restrict off, const uint32_t* restrict tgt,
    uint32_t* restrict vals, const uint32_t* restrict wl_cur, uint32_t cur_len,
    uint32_t* restrict wl_nxt, uint64_t* restrict in_next, uint32_t* nxt_len_out,
    const dyn_gk_ctl_t* ctl, uint32_t* poll)
{
    uint32_t i, nxt_len = 0;
    for (i = 0; i < cur_len; i++) {
        uint32_t u = wl_cur[i], vu = vals[u], e, hi = off[u + 1];
        if (gk_k_stop(ctl, poll))
            return DYN_GK_E_CANCELLED;
        for (e = off[u]; e < hi; e++) {
            uint32_t v = tgt[e];
            if (vu > vals[v]) {
                vals[v] = vu;
                if (!((in_next[v >> 6] >> (v & 63)) & 1u)) {
                    in_next[v >> 6] |= (uint64_t)1 << (v & 63);
                    wl_nxt[nxt_len++] = v;
                }
            }
        }
    }
    *nxt_len_out = nxt_len;
    return DYN_GK_OK;
}

int dyn_gk_fixpoint(const dyn_gk_csr_t* g, uint32_t* vals, int op, uint32_t max_rounds,
    uint32_t* rounds_out, int* converged_out, const dyn_gk_ctl_t* ctl)
{
    uint32_t n = g->n, i, cur_len, rounds = 0, poll = 0;
    size_t bwords;
    uint64_t* slab = NULL;
    uint32_t *wl_cur, *wl_nxt;
    uint64_t* in_next;
    int rc = DYN_GK_OK;
    *rounds_out = 0;
    *converged_out = 0;
    if (n == 0) {
        *converged_out = 1;
        return DYN_GK_OK;
    }
    if (max_rounds == 0)
        return DYN_GK_OK;
    bwords = ((size_t)n + 63u) >> 6;
    slab = (uint64_t*)malloc(bwords * sizeof(uint64_t) + (size_t)n * 2 * sizeof(uint32_t));
    if (!slab)
        return DYN_GK_E_OOM;
    in_next = slab;
    memset(in_next, 0, bwords * sizeof(uint64_t));
    wl_cur = (uint32_t*)(in_next + bwords);
    wl_nxt = wl_cur + n;
    for (i = 0; i < n; i++)
        wl_cur[i] = i;
    cur_len = n;
    while (rounds < max_rounds) {
        uint32_t nxt_len = 0;
        if (op == DYN_GK_FP_OR)
            rc = gk_fp_round_or(g->off, g->tgt, vals, wl_cur, cur_len, wl_nxt, in_next, &nxt_len, ctl, &poll);
        else if (op == DYN_GK_FP_AND)
            rc = gk_fp_round_and(g->off, g->tgt, vals, wl_cur, cur_len, wl_nxt, in_next, &nxt_len, ctl, &poll);
        else if (op == DYN_GK_FP_MIN)
            rc = gk_fp_round_min(g->off, g->tgt, vals, wl_cur, cur_len, wl_nxt, in_next, &nxt_len, ctl, &poll);
        else
            rc = gk_fp_round_max(g->off, g->tgt, vals, wl_cur, cur_len, wl_nxt, in_next, &nxt_len, ctl, &poll);
        if (rc < 0)
            goto fail;
        rounds++;
        if (nxt_len == 0) {
            *rounds_out = rounds;
            *converged_out = 1;
            goto fail;
        }
        for (i = 0; i < nxt_len; i++)
            in_next[wl_nxt[i] >> 6] = 0;
        {
            uint32_t* tmp = wl_cur;
            wl_cur = wl_nxt;
            wl_nxt = tmp;
        }
        cur_len = nxt_len;
    }
    *rounds_out = rounds;
    *converged_out = 0;
fail:
    free(slab);
    return rc;
}
