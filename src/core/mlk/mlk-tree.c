#include "mlk.h"
#include "../dyn-sat.h"

#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

#define DYN_TNODE_MISSING_LEFT 1
#define DYN_TREE_RADIX_MIN 256
#define DYN_HIST_SUB_MAX_DEPTH 24u

typedef struct {
    const double* X;
    const double* Xt;
    const uint32_t* col_sorted;
    const double* y;
    size_t cols;
    const double* classes;
    size_t n_classes;
    double* cnt_left;
    double* cnt_right;
    double* cnt_tot;
    const uint8_t* cls_of;
    const double* w;
    uint32_t* feat;
    size_t n_cand;
    uint32_t* scratch;
    dyn_tree_kv_t* kv;
    dyn_tree_kv_t* kv_tmp;
    uint32_t* best_order;
    uint32_t* row_mult;
    const dyn_hist_t* hist;
    double* hbuf;
    uint32_t* hnext;
    size_t hstride;
    const double* grad;
    const double* hess;
    dyn_tree_opts_t opt;
    uint64_t rng;
    int (*poll)(void*);
    void* poll_ud;
    int interrupted;
    int no_par;
    int unique_rows;
    size_t rows;
    /* Optional histogram-subtraction stack (used when hist && nf == ncand) */
    double* h_stack;
    size_t h_stack_levels;
    // ncand * (max_bins + 1) * hstride
    size_t h_node_elems;
    /* Optional pre-sorted partition workspace (used when !hist && unique_rows && nf == cols) */
    // cols * root_n
    uint32_t* ps_buf;
    // rows
    uint8_t* ps_side;
    // root_n
    size_t ps_stride;
} dyn_tree_ctx_t;

void dyn_tree_free(dyn_tree_t* t)
{
    free(t->node);
    free(t->improve);
    free(t->nsamp);
    free(t->proba);
    t->node = NULL;
    t->improve = t->nsamp = t->proba = NULL;
    t->n_nodes = t->cap = t->n_classes = 0;
}

void dyn_tree_shrink(dyn_tree_t* t)
{
    size_t n = t->n_nodes;
    if (!t || n == 0 || n >= t->cap)
        return;
    {
        dyn_tnode_t* p = (dyn_tnode_t*)realloc(t->node, n * sizeof(*p));
        if (p)
            t->node = p;
    }
    {
        double* im = (double*)realloc(t->improve, n * sizeof(double));
        if (im)
            t->improve = im;
    }
    {
        double* ns = (double*)realloc(t->nsamp, n * sizeof(double));
        if (ns)
            t->nsamp = ns;
    }
    if (t->n_classes && t->proba) {
        double* pr = (double*)realloc(t->proba, dyn_sat_mul3(n, t->n_classes, sizeof(double)));
        if (pr)
            t->proba = pr;
    }
    t->cap = n;
}

static size_t dyn_tree_push(dyn_tree_t* t)
{
    if (t->n_nodes == t->cap) {
        size_t cap = t->cap ? t->cap * 2u : 32u, k = t->n_classes;
        dyn_tnode_t* p = (dyn_tnode_t*)realloc(t->node, cap * sizeof(*p));
        double *im, *ns, *pr = NULL;
        if (!p)
            return SIZE_MAX;
        t->node = p;
        im = (double*)realloc(t->improve, cap * sizeof(double));
        if (!im)
            return SIZE_MAX;
        t->improve = im;
        ns = (double*)realloc(t->nsamp, cap * sizeof(double));
        if (!ns)
            return SIZE_MAX;
        t->nsamp = ns;
        if (k) {
            pr = (double*)realloc(t->proba, dyn_sat_mul3(cap, k, sizeof(double)));
            if (!pr)
                return SIZE_MAX;
            t->proba = pr;
        }
        t->cap = cap;
    }
    memset(&t->node[t->n_nodes], 0, sizeof(t->node[0]));
    t->improve[t->n_nodes] = 0.0;
    t->nsamp[t->n_nodes] = 0.0;
    if (t->n_classes)
        memset(t->proba + t->n_nodes * t->n_classes, 0,
            t->n_classes * sizeof(double));
    return t->n_nodes++;
}

static void dyn_tree_set_proba(dyn_tree_t* t, size_t self, const double* cnt,
    size_t n)
{
    size_t i, k = t->n_classes;
    double tot = 0.0;
    if (!k || n == 0)
        return;
    for (i = 0; i < k; i++)
        tot += cnt[i];
    if (tot <= 0.0)
        return;
    {
        double inv = 1.0 / tot;
        for (i = 0; i < k; i++)
            t->proba[self * k + i] = cnt[i] * inv;
    }
}

static void dyn_tree_qsort_kv(dyn_tree_kv_t* a, size_t n)
{
    size_t limit = 0, t;
    for (t = n; t > 1u; t >>= 1)
        limit++;
    dyn_ml_kv_sort_r(a, n, 0, 2u * limit + 1u);
}

static void dyn_tree_sort_kv_buf(dyn_tree_kv_t* a, size_t n, dyn_tree_kv_t* tmp)
{
    if (n >= DYN_TREE_RADIX_MIN) {
        if (tmp && dyn_ml_kv_radix_buf(a, n, tmp) == 0)
            return;
        if (!tmp && dyn_ml_kv_radix(a, n) == 0)
            return;
    }
    dyn_tree_qsort_kv(a, n);
}

void dyn_hist_free(dyn_hist_t* h)
{
    free(h->code);
    free(h->vmin);
    free(h->vmax);
    free(h->nbin);
    memset(h, 0, sizeof(*h));
}

static inline double dyn_hist_mid(double lo, double hi)
{
    double t = lo + (hi - lo) * 0.5;
    return (t >= hi) ? lo : t;
}

typedef struct {
    dyn_hist_t* h;
    const double* X;
    const double* w;
    size_t rows, cols, max_bins;
    dyn_tree_kv_t* kv0;
    double* vals0;
    int exact_part[64];
    int err_part[64];
} hist_build_par_t;

static void hist_build_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    hist_build_par_t* p = (hist_build_par_t*)arg;
    dyn_hist_t* h = p->h;
    const double* X = p->X;
    const double* w = p->w;
    size_t rows = p->rows, cols = p->cols, max_bins = p->max_bins;
    dyn_tree_kv_t* kv = (worker == 0u && p->kv0) ? p->kv0 : (dyn_tree_kv_t*)malloc(rows * sizeof(*kv));
    dyn_tree_kv_t* kv_tmp = (dyn_tree_kv_t*)malloc(rows * sizeof(*kv_tmp));
    double* vals = (worker == 0u && p->vals0) ? p->vals0 : (double*)malloc(rows * sizeof(double));
    int exact = 1;
    size_t f;

    (void)bar;
    p->err_part[worker] = 0;
    if (!kv || !vals) {
        if (kv != p->kv0)
            free(kv);
        free(kv_tmp);
        if (vals != p->vals0)
            free(vals);
        p->err_part[worker] = 1;
        return;
    }

    for (f = (size_t)worker; f < cols; f += (size_t)nworkers) {
        double* lo_v = h->vmin + f * max_bins;
        double* hi_v = h->vmax + f * max_bins;
        uint8_t* cf = h->code + f * rows;
        size_t m = 0, i, b, ndist, nb;
        int has_zero_w = 0;

        for (i = 0; i < rows; i++) {
            double v = X[i * cols + f];
            if (w && w[i] == 0.0) {
                has_zero_w = 1;
                continue;
            }
            if (!isnan(v)) {
                kv[m].key = v;
                kv[m].row = (uint32_t)i;
                kv[m].pad = 0u;
                m++;
            }
        }
        dyn_tree_sort_kv_buf(kv, m, kv_tmp);
        ndist = 0;
        for (i = 0; i < m; i++)
            if (ndist == 0 || kv[i].key != vals[ndist - 1u])
                vals[ndist++] = kv[i].key;

        if (ndist == 0) {
            nb = 1u;
            lo_v[0] = hi_v[0] = 0.0;
        } else if (ndist <= max_bins) {
            nb = ndist;
            for (b = 0; b < ndist; b++)
                lo_v[b] = hi_v[b] = vals[b];
        } else {
            size_t start = 0;
            exact = 0;
            nb = max_bins;
            for (b = 0; b < nb; b++) {
                size_t end = (b + 1u == nb)
                    ? ndist
                    : (size_t)(((double)(b + 1u) * (double)ndist) / (double)nb);
                if (end <= start)
                    end = start + 1u;
                if (end > ndist)
                    end = ndist;
                lo_v[b] = vals[start];
                hi_v[b] = vals[end - 1u];
                start = end;
            }
        }
        h->nbin[f] = (uint32_t)nb;

        /* O(rows) linear bin assignment from already-sorted kv[] (no binary search!) */
        memset(cf, (int)(uint8_t)nb, rows);
        b = 0;
        for (i = 0; i < m; i++) {
            double v = kv[i].key;
            while (b + 1u < nb && v > hi_v[b])
                b++;
            cf[kv[i].row] = (uint8_t)b;
        }
        /* Handle rare zero-weight non-NaN rows with exact binary search parity */
        if (has_zero_w) {
            for (i = 0; i < rows; i++) {
                if (w[i] != 0.0)
                    continue;
                {
                    double v = X[i * cols + f];
                    size_t lo = 0, hi = nb - 1u;
                    if (isnan(v))
                        continue;
                    while (lo < hi) {
                        size_t mid = (lo + hi) / 2u;
                        if (v <= hi_v[mid])
                            hi = mid;
                        else
                            lo = mid + 1u;
                    }
                    cf[i] = (uint8_t)lo;
                }
            }
        }
    }

    p->exact_part[worker] = exact;
    if (kv != p->kv0)
        free(kv);
    free(kv_tmp);
    if (vals != p->vals0)
        free(vals);
}

int dyn_hist_build(dyn_hist_t* h, const double* X, size_t rows,
    size_t cols, size_t max_bins, dyn_tree_kv_t* kv,
    double* vals, const double* w)
{
    hist_build_par_t p;
    unsigned nw, tw;

    memset(h, 0, sizeof(*h));
    if (max_bins < 2u)
        max_bins = 2u;
    if (max_bins > DYN_HIST_MAX_BINS)
        max_bins = DYN_HIST_MAX_BINS;
    if (rows == 0 || cols == 0 || cols > SIZE_MAX / rows)
        return -1;
    if (cols > (SIZE_MAX / sizeof(double)) / max_bins || cols > SIZE_MAX / sizeof(uint32_t))
        return -1;
    h->rows = rows;
    h->cols = cols;
    h->max_bins = max_bins;
    h->exact = 1;
    h->code = (uint8_t*)malloc(rows * cols);
    h->vmin = (double*)malloc(cols * max_bins * sizeof(double));
    h->vmax = (double*)malloc(cols * max_bins * sizeof(double));
    h->nbin = (uint32_t*)malloc(cols * sizeof(uint32_t));
    if (!h->code || !h->vmin || !h->vmax || !h->nbin) {
        dyn_hist_free(h);
        return -1;
    }

    nw = (cols >= 4u && rows * cols >= 16384u) ? mlk_par_plan(cols, 2u, 16u) : 1u;
    if (nw > 16u)
        nw = 16u;
    p.h = h;
    p.X = X;
    p.w = w;
    p.rows = rows;
    p.cols = cols;
    p.max_bins = max_bins;
    p.kv0 = kv;
    p.vals0 = vals;
    nw = mlk_par_run(nw, hist_build_worker, &p);

    for (tw = 0u; tw < nw; tw++) {
        if (p.err_part[tw]) {
            dyn_hist_free(h);
            return -1;
        }
        h->exact &= p.exact_part[tw];
    }
    return 0;
}

static inline double dyn_newton_leaf(double G, double H, double lambda, double alpha)
{
    double g = G, d = H + lambda;
    if (alpha > 0.0) {
        if (g > alpha)
            g -= alpha;
        else if (g < -alpha)
            g += alpha;
        else
            return 0.0;
    }
    return (d > 0.0) ? -g / d : 0.0;
}

static inline double dyn_newton_score(double G, double H, double lambda, double alpha)
{
    double g = fabs(G) - alpha, d = H + lambda;
    if (g < 0.0)
        g = 0.0;
    return (d > 0.0) ? g * g / d : 0.0;
}

static inline size_t dyn_tree_class_of(const dyn_tree_ctx_t* c, uint32_t r)
{
    return c->cls_of ? c->cls_of[r] : 0u;
}

static double dyn_tree_leaf_value(dyn_tree_ctx_t* c, const uint32_t* idx,
    size_t n)
{
    size_t i;
    if (c->opt.newton) {
        double G = 0.0, H = 0.0;
        const double *g = c->grad, *h = c->hess;
        for (i = 0; i < n; i++) {
            uint32_t r = idx[i];
            G += g[r];
            H += h[r];
        }
        return dyn_newton_leaf(G, H, c->opt.lambda, c->opt.alpha);
    }
    if (!c->opt.classifier) {
        double s = 0.0;
        if (c->w) {
            double sw = 0.0;
            for (i = 0; i < n; i++) {
                uint32_t r = idx[i];
                double wi = c->w[r];
                s += wi * c->y[r];
                sw += wi;
            }
            return sw > 0.0 ? s / sw : 0.0;
        }
        for (i = 0; i < n; i++)
            s += c->y[idx[i]];
        return s / (double)n;
    }
    memset(c->cnt_left, 0, c->n_classes * sizeof(double));
    if (c->w) {
        for (i = 0; i < n; i++) {
            uint32_t r = idx[i];
            c->cnt_left[dyn_tree_class_of(c, r)] += c->w[r];
        }
    } else {
        for (i = 0; i < n; i++)
            c->cnt_left[dyn_tree_class_of(c, idx[i])] += 1.0;
    }
    {
        size_t best = 0;
        for (i = 1u; i < c->n_classes; i++)
            if (c->cnt_left[i] > c->cnt_left[best])
                best = i;
        return c->classes[best];
    }
}

// Histogram Split Evaluation (hnext empty-bin skip + O(1) Gini + Hist-Sub)

typedef struct {
    int32_t f;
    double thr;
    double gain;
    uint32_t bin;
    int mleft;
} split_best_t;

static void hist_build_feat(const dyn_tree_ctx_t* c, int32_t f,
    const uint32_t* idx, size_t n, double* hb)
{
    const dyn_hist_t* H = c->hist;
    const uint8_t* cf = H->code + (size_t)f * H->rows;
    size_t stride = c->hstride;
    size_t nb = H->nbin[f];
    size_t cslot = c->w ? stride - 1u : 0u;
    size_t i;

    memset(hb, 0, (nb + 1u) * stride * sizeof(double));
    if (c->opt.newton) {
        const double *g = c->grad, *hh = c->hess;
        for (i = 0; i < n; i++) {
            uint32_t r = idx[i];
            double* s = hb + (size_t)cf[r] * stride;
            s[0] += 1.0;
            s[1] += g[r];
            s[2] += hh[r];
        }
    } else if (c->w && c->opt.classifier) {
        const double* tw = c->w;
        const uint8_t* cl = c->cls_of;
        for (i = 0; i < n; i++) {
            uint32_t r = idx[i];
            double wi = tw[r];
            double* s = hb + (size_t)cf[r] * stride;
            size_t ci = cl ? (size_t)cl[r] : dyn_tree_class_of(c, r);
            s[0] += wi;
            s[1u + ci] += wi;
            s[cslot] += 1.0;
        }
    } else if (c->w) {
        const double *ty = c->y, *tw = c->w;
        for (i = 0; i < n; i++) {
            uint32_t r = idx[i];
            double wi = tw[r];
            double* s = hb + (size_t)cf[r] * stride;
            s[0] += wi;
            s[1] += wi * ty[r];
            s[cslot] += 1.0;
        }
    } else if (c->opt.classifier) {
        const uint8_t* cl = c->cls_of;
        for (i = 0; i < n; i++) {
            uint32_t r = idx[i];
            double* s = hb + (size_t)cf[r] * stride;
            size_t ci = cl ? (size_t)cl[r] : dyn_tree_class_of(c, r);
            s[0] += 1.0;
            s[1u + ci] += 1.0;
        }
    } else {
        const double* ty = c->y;
        for (i = 0; i < n; i++) {
            uint32_t r = idx[i];
            double* s = hb + (size_t)cf[r] * stride;
            s[0] += 1.0;
            s[1] += ty[r];
        }
    }
}

static void hist_eval_feat(const dyn_tree_ctx_t* c, int32_t f,
    const double* hb, double* cnt_tot, double* cnt_l,
    double* cnt_r, split_best_t* best)
{
    const dyn_hist_t* H = c->hist;
    size_t stride = c->hstride, ncls = c->n_classes;
    size_t nb = H->nbin[f], miss = nb;
    const double* lo_v = H->vmin + (size_t)f * H->max_bins;
    const double* hi_v = H->vmax + (size_t)f * H->max_bins;
    size_t msl = c->opt.min_samples_leaf;
    double lambda = c->opt.lambda, alpha = c->opt.alpha, gam = c->opt.gamma;
    double mcw = c->opt.min_child_weight;
    int cls = c->opt.classifier, newton = c->opt.newton;
    size_t cslot = c->w ? stride - 1u : 0u;
    double tot_c = 0.0, tot_n = 0.0, tot_1 = 0.0, tot_2 = 0.0, base_term = 0.0;
    uint16_t active[DYN_HIST_MAX_BINS + 1u];
    size_t na = 0, b, j, ai;
    const double* ms = hb + miss * stride;
    int has_miss = (ms[cslot] > 0.0);
    int dir;

    /* Single forward pass: collect non-empty bin indices and sum node totals */
    if (cls && !newton) {
        double tot_ssq = 0.0;
        memset(cnt_tot, 0, ncls * sizeof(double));
        for (b = 0; b < nb; b++) {
            const double* s = hb + b * stride;
            if (s[cslot] > 0.0) {
                active[na++] = (uint16_t)b;
                tot_c += s[0];
                tot_n += s[cslot];
                for (j = 0; j < ncls; j++)
                    cnt_tot[j] += s[1u + j];
            }
        }
        if (has_miss) {
            tot_c += ms[0];
            tot_n += ms[cslot];
            for (j = 0; j < ncls; j++)
                cnt_tot[j] += ms[1u + j];
        }
        if (tot_c <= 0.0 || (na <= 1u && !has_miss))
            return;
        for (j = 0; j < ncls; j++)
            tot_ssq += cnt_tot[j] * cnt_tot[j];
        base_term = tot_ssq / tot_c;
    } else if (newton) {
        for (b = 0; b < nb; b++) {
            const double* s = hb + b * stride;
            if (s[0] > 0.0) {
                active[na++] = (uint16_t)b;
                tot_c += s[0];
                tot_1 += s[1];
                tot_2 += s[2];
            }
        }
        if (has_miss) {
            tot_c += ms[0];
            tot_1 += ms[1];
            tot_2 += ms[2];
        }
        tot_n = tot_c;
        if (tot_c <= 0.0 || (na <= 1u && !has_miss))
            return;
        base_term = (alpha == 0.0)
            ? ((tot_2 + lambda > 0.0) ? (tot_1 * tot_1 / (tot_2 + lambda)) : 0.0)
            : dyn_newton_score(tot_1, tot_2, lambda, alpha);
    } else {
        for (b = 0; b < nb; b++) {
            const double* s = hb + b * stride;
            if (s[cslot] > 0.0) {
                active[na++] = (uint16_t)b;
                tot_c += s[0];
                tot_n += s[cslot];
                tot_1 += s[1];
            }
        }
        if (has_miss) {
            tot_c += ms[0];
            tot_n += ms[cslot];
            tot_1 += ms[1];
        }
        if (tot_c <= 0.0 || (na <= 1u && !has_miss))
            return;
        base_term = tot_1 * tot_1 / tot_c;
    }

    for (dir = 0; dir < 2; dir++) {
        double cl = 0.0, s1 = 0.0, s2 = 0.0, nl_cnt = 0.0;
        double ssq_l = 0.0, ssq_r = 0.0;

        if (dir == 1 && !has_miss)
            break;

        if (cls && !newton) {
            memset(cnt_l, 0, ncls * sizeof(double));
            memcpy(cnt_r, cnt_tot, ncls * sizeof(double));
            for (j = 0; j < ncls; j++)
                ssq_r += cnt_r[j] * cnt_r[j];
            if (dir == 1) {
                cl = ms[0];
                nl_cnt = ms[cslot];
                for (j = 0; j < ncls; j++) {
                    double v = ms[1u + j];
                    if (v != 0.0) {
                        ssq_l += v * (2.0 * cnt_l[j] + v);
                        ssq_r += v * (-2.0 * cnt_r[j] + v);
                        cnt_l[j] += v;
                        cnt_r[j] -= v;
                    }
                }
            }
        } else if (dir == 1) {
            cl = ms[0];
            nl_cnt = ms[cslot];
            s1 = ms[1];
            if (newton)
                s2 = ms[2];
        }

        /* Evaluate missing-only left split (b = 0) when dir == 1 */
        if (dir == 1 && nl_cnt >= (double)msl && tot_n - nl_cnt >= (double)msl) {
            double cr = tot_c - cl;
            if (cl > 0.0 && cr > 0.0) {
                double gain = -1.0;
                int ok = 1;
                if (newton) {
                    double gr = tot_1 - s1, hr = tot_2 - s2;
                    if (s2 < mcw || hr < mcw)
                        ok = 0;
                    else if (alpha == 0.0) {
                        double sl = (s2 + lambda > 0.0) ? (s1 * s1 / (s2 + lambda)) : 0.0;
                        double sr = (hr + lambda > 0.0) ? (gr * gr / (hr + lambda)) : 0.0;
                        gain = 0.5 * (sl + sr - base_term) - gam;
                    } else {
                        gain = 0.5 * (dyn_newton_score(s1, s2, lambda, alpha) + dyn_newton_score(gr, hr, lambda, alpha) - base_term) - gam;
                    }
                } else if (cls) {
                    gain = (ssq_l / cl + ssq_r / cr - base_term) - gam;
                } else {
                    double r1 = tot_1 - s1;
                    gain = (s1 * s1 / cl + r1 * r1 / cr - base_term) - gam;
                }
                if (ok && gain > best->gain) {
                    best->gain = gain;
                    best->f = f;
                    best->thr = -DYN_INFINITY;
                    best->bin = 0u;
                    best->mleft = 1;
                }
            }
        }

        /* Fast specialized loop for Newton (XGB) when alpha == 0 */
        if (newton && alpha == 0.0) {
            double best_pair = (best->gain + gam) * 2.0 + base_term;
            for (ai = 0; ai < na; ai++) {
                size_t bi = (size_t)active[ai];
                const double* s = hb + bi * stride;
                cl += s[0];
                s1 += s[1];
                s2 += s[2];
                if (cl >= (double)msl && tot_c - cl >= (double)msl) {
                    double hr = tot_2 - s2;
                    if (s2 >= mcw && hr >= mcw) {
                        double gr = tot_1 - s1;
                        double dl = s2 + lambda, dr = hr + lambda;
                        double pair = (dl > 0.0 ? s1 * s1 / dl : 0.0)
                            + (dr > 0.0 ? gr * gr / dr : 0.0);
                        if (pair > best_pair) {
                            size_t br = (ai + 1u < na) ? (size_t)active[ai + 1u] : nb;
                            best_pair = pair;
                            best->gain = 0.5 * (pair - base_term) - gam;
                            best->f = f;
                            best->thr = (br < nb) ? dyn_hist_mid(hi_v[bi], lo_v[br]) : hi_v[bi];
                            best->bin = (uint32_t)(bi + 1u);
                            best->mleft = dir;
                        }
                    }
                }
            }
            continue;
        }

        /* Iterate directly over compact active[] list (O(non-empty bins)) */
        for (ai = 0; ai < na; ai++) {
            size_t bi = (size_t)active[ai];
            size_t br = (ai + 1u < na) ? (size_t)active[ai + 1u] : nb;
            const double* s = hb + bi * stride;
            double cr;
            cl += s[0];
            nl_cnt += s[cslot];
            if (cls && !newton) {
                if (ncls == 2u) {
                    double v0 = s[1], v1 = s[2];
                    if (v0 != 0.0) {
                        ssq_l += v0 * (2.0 * cnt_l[0] + v0);
                        ssq_r += v0 * (-2.0 * cnt_r[0] + v0);
                        cnt_l[0] += v0;
                        cnt_r[0] -= v0;
                    }
                    if (v1 != 0.0) {
                        ssq_l += v1 * (2.0 * cnt_l[1] + v1);
                        ssq_r += v1 * (-2.0 * cnt_r[1] + v1);
                        cnt_l[1] += v1;
                        cnt_r[1] -= v1;
                    }
                } else {
                    for (j = 0; j < ncls; j++) {
                        double v = s[1u + j];
                        if (v != 0.0) {
                            ssq_l += v * (2.0 * cnt_l[j] + v);
                            ssq_r += v * (-2.0 * cnt_r[j] + v);
                            cnt_l[j] += v;
                            cnt_r[j] -= v;
                        }
                    }
                }
            } else {
                s1 += s[1];
                if (newton)
                    s2 += s[2];
            }
            cr = tot_c - cl;
            if (nl_cnt >= (double)msl && tot_n - nl_cnt >= (double)msl
                && cl > 0.0 && cr > 0.0) {
                double gain = -1.0;
                int ok = 1;
                if (newton) {
                    double gr = tot_1 - s1, hr = tot_2 - s2;
                    if (s2 < mcw || hr < mcw)
                        ok = 0;
                    else
                        gain = 0.5 * (dyn_newton_score(s1, s2, lambda, alpha) + dyn_newton_score(gr, hr, lambda, alpha) - base_term) - gam;
                } else if (cls) {
                    gain = (ssq_l / cl + ssq_r / cr - base_term) - gam;
                } else {
                    double r1 = tot_1 - s1;
                    gain = (s1 * s1 / cl + r1 * r1 / cr - base_term) - gam;
                }
                if (ok && gain > best->gain) {
                    best->gain = gain;
                    best->f = f;
                    best->thr = (br < nb) ? dyn_hist_mid(hi_v[bi], lo_v[br]) : hi_v[bi];
                    best->bin = (uint32_t)(bi + 1u);
                    best->mleft = dir;
                }
            }
        }
    }
}

typedef struct {
    const dyn_tree_ctx_t* c;
    const uint32_t* idx;
    size_t n;
    size_t nf;
    // non-NULL: build into h_node[k*fstride..] or eval from it
    double* h_node;
    // non-NULL with h_sub: h_parent -= h_small
    double* h_parent;
    // 0: build+eval private; 1: build into h_node; 2: eval from h_node; 3: build+sub
    int build_mode;
    split_best_t best_part[64];
} hist_par_t;

static void hist_feat_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    hist_par_t* p = (hist_par_t*)arg;
    const dyn_tree_ctx_t* c = p->c;
    const dyn_hist_t* H = c->hist;
    size_t nf = p->nf;
    size_t k0 = (nf * (size_t)worker) / (size_t)nworkers;
    size_t k1 = (nf * (size_t)(worker + 1u)) / (size_t)nworkers;
    size_t fstride = (H->max_bins + 1u) * c->hstride;
    double cnt_stk[3u * 256u];
    double* cnt_tot = cnt_stk;
    double* cnt_l = cnt_stk + 256u;
    double* cnt_r = cnt_stk + 512u;
    double* hb_priv = NULL;
    split_best_t best;
    size_t k;

    (void)bar;
    best.f = -1;
    best.thr = 0.0;
    best.gain = 0.0;
    best.bin = 0u;
    best.mleft = 0;

    if (p->build_mode == 0) {
        hb_priv = (worker == 0u) ? c->hbuf : (double*)malloc(fstride * sizeof(double));
        if (!hb_priv) {
            p->best_part[worker] = best;
            return;
        }
    }

    for (k = k0; k < k1; k++) {
        int32_t f = (int32_t)c->feat[k];
        if (p->build_mode == 1) {
            hist_build_feat(c, f, p->idx, p->n, p->h_node + k * fstride);
        } else if (p->build_mode == 3) {
            double* hs = p->h_node + k * fstride;
            double* hp = p->h_parent + k * fstride;
            size_t nb = H->nbin[f];
            size_t stride = c->hstride;
            size_t cslot = c->w ? stride - 1u : 0u;
            size_t b, q;
            hist_build_feat(c, f, p->idx, p->n, hs);
            if (stride == 3u && cslot == 0u) {
                for (b = 0; b <= nb; b++) {
                    const double* sb = hs + b * 3u;
                    if (sb[0] == 0.0)
                        continue;
                    {
                        double* pb = hp + b * 3u;
                        pb[0] -= sb[0];
                        if (pb[0] <= 0.0) {
                            pb[0] = 0.0;
                            pb[1] = 0.0;
                            pb[2] = 0.0;
                        } else {
                            pb[1] -= sb[1];
                            pb[2] -= sb[2];
                        }
                    }
                }
            } else {
                for (b = 0; b <= nb; b++) {
                    const double* sb = hs + b * stride;
                    if (sb[cslot] == 0.0)
                        continue;
                    {
                        double* pb = hp + b * stride;
                        pb[cslot] -= sb[cslot];
                        if (pb[cslot] <= 0.0) {
                            memset(pb, 0, stride * sizeof(double));
                        } else {
                            for (q = 0; q < stride; q++)
                                if (q != cslot)
                                    pb[q] -= sb[q];
                        }
                    }
                }
            }
        } else if (p->build_mode == 2) {
            hist_eval_feat(c, f, p->h_node + k * fstride,
                cnt_tot, cnt_l, cnt_r, &best);
        } else if (hb_priv) {
            hist_build_feat(c, f, p->idx, p->n, hb_priv);
            hist_eval_feat(c, f, hb_priv, cnt_tot, cnt_l, cnt_r, &best);
        }
    }

    if (p->build_mode == 0 && worker != 0u)
        free(hb_priv);
    p->best_part[worker] = best;
}

static void hist_run_feat_task(const dyn_tree_ctx_t* c, const uint32_t* idx,
    size_t n, size_t nf, double* h_node, double* h_parent, int build_mode,
    split_best_t* out_best)
{
    hist_par_t p;
    unsigned nw = 1u, tw;

    if (!c->no_par && nf >= 4u) {
        size_t cost = (build_mode == 2) ? (nf * c->hist->max_bins) : (n * nf);
        size_t thresh = (build_mode == 2) ? 65536u : 131072u;
        if (cost >= thresh)
            nw = mlk_par_plan(nf, 2u, 16u);
        if (nw > 16u)
            nw = 16u;
    }
    p.c = c;
    p.idx = idx;
    p.n = n;
    p.nf = nf;
    p.h_node = h_node;
    p.h_parent = h_parent;
    p.build_mode = build_mode;
    nw = mlk_par_run(nw, hist_feat_worker, &p);

    if (out_best) {
        out_best->f = -1;
        out_best->thr = 0.0;
        out_best->gain = 0.0;
        out_best->bin = 0u;
        out_best->mleft = 0;
        /* Deterministic merge in worker order 0..nw-1 (matches serial feature order!) */
        for (tw = 0u; tw < nw; tw++) {
            if (p.best_part[tw].f >= 0 && p.best_part[tw].gain > out_best->gain)
                *out_best = p.best_part[tw];
        }
    }
}

// Exact Split Evaluation (Pre-sorted O(n), O(rows) mult-scan, & Radix/Xt)

typedef struct {
    double sum_all;
    double wt_all;
    double base_term;
    double tot_ssq;
    double cnt_tot[256];
} exact_node_stat_t;

static void exact_compute_stat(const dyn_tree_ctx_t* c, const uint32_t* idx,
    size_t n, exact_node_stat_t* st)
{
    size_t i;
    st->sum_all = 0.0;
    st->wt_all = 0.0;
    st->base_term = 0.0;
    st->tot_ssq = 0.0;
    if (c->opt.classifier) {
        size_t ncls = c->n_classes;
        memset(st->cnt_tot, 0, ncls * sizeof(double));
        if (c->w) {
            for (i = 0; i < n; i++) {
                uint32_t r = idx[i];
                double wi = c->w[r];
                st->cnt_tot[dyn_tree_class_of(c, r)] += wi;
                st->wt_all += wi;
            }
        } else {
            for (i = 0; i < n; i++)
                st->cnt_tot[dyn_tree_class_of(c, idx[i])] += 1.0;
            st->wt_all = (double)n;
        }
        for (i = 0; i < ncls; i++)
            st->tot_ssq += st->cnt_tot[i] * st->cnt_tot[i];
        st->base_term = (st->wt_all > 0.0) ? (st->tot_ssq / st->wt_all) : 0.0;
    } else {
        if (c->w) {
            for (i = 0; i < n; i++) {
                uint32_t r = idx[i];
                double wi = c->w[r];
                st->sum_all += wi * c->y[r];
                st->wt_all += wi;
            }
        } else {
            for (i = 0; i < n; i++)
                st->sum_all += c->y[idx[i]];
            st->wt_all = (double)n;
        }
        st->base_term = (st->wt_all > 0.0) ? (st->sum_all * st->sum_all / st->wt_all) : 0.0;
    }
}

/* Scan a sorted sequence of unique rows (from ps_buf or kv) with O(1) Gini / algebraic SSE */
static void exact_scan_sorted_rows(const dyn_tree_ctx_t* c, int32_t f,
    const uint32_t* srows, const dyn_tree_kv_t* skv, size_t n,
    const exact_node_stat_t* st, split_best_t* best)
{
    const double* ty = c->y;
    const double* tw = c->w;
    const double* xcol = c->Xt ? (c->Xt + (size_t)f * c->rows) : NULL;
    size_t cols = c->cols, msl = c->opt.min_samples_leaf, ncls = c->n_classes;
    double base_term = st->base_term;
    double best_proxy = best->gain + base_term;
    double xprev;
    size_t i;

    if (n < 2u * msl || (!skv && !srows))
        return;

    if (skv)
        xprev = skv[0].key;
    else
        xprev = xcol ? xcol[srows[0]] : c->X[(size_t)srows[0] * cols + (size_t)f];

    if (!c->opt.classifier && !tw) {
        double sum_all = st->sum_all, sum_l = 0.0;
        for (i = 1u; i < n; i++) {
            uint32_t prev = skv ? skv[i - 1u].row : srows[i - 1u];
            double xcur = skv ? skv[i].key
                              : (xcol ? xcol[srows[i]] : c->X[(size_t)srows[i] * cols + (size_t)f]);
            sum_l += ty[prev];
            if (xcur != xprev && i >= msl && n - i >= msl) {
                double sum_r = sum_all - sum_l;
                double proxy = sum_l * sum_l / (double)i + sum_r * sum_r / (double)(n - i);
                if (proxy > best_proxy) {
                    double thr = xprev + (xcur - xprev) * 0.5;
                    if (thr >= xcur)
                        thr = xprev;
                    best_proxy = proxy;
                    best->gain = proxy - base_term;
                    best->f = f;
                    best->thr = thr;
                }
            }
            xprev = xcur;
        }
    } else if (c->opt.classifier && !tw) {
        double cl_l[256], cl_r[256];
        double ssq_l = 0.0, ssq_r = st->tot_ssq;
        const uint8_t* cls_of = c->cls_of;
        memset(cl_l, 0, ncls * sizeof(double));
        memcpy(cl_r, st->cnt_tot, ncls * sizeof(double));
        for (i = 1u; i < n; i++) {
            uint32_t prev = skv ? skv[i - 1u].row : srows[i - 1u];
            double xcur = skv ? skv[i].key
                              : (xcol ? xcol[srows[i]] : c->X[(size_t)srows[i] * cols + (size_t)f]);
            size_t cl = cls_of ? (size_t)cls_of[prev] : dyn_tree_class_of(c, prev);
            ssq_l += 2.0 * cl_l[cl] + 1.0;
            ssq_r += -2.0 * cl_r[cl] + 1.0;
            cl_l[cl] += 1.0;
            cl_r[cl] -= 1.0;
            if (xcur != xprev && i >= msl && n - i >= msl) {
                double proxy = ssq_l / (double)i + ssq_r / (double)(n - i);
                if (proxy > best_proxy) {
                    double thr = xprev + (xcur - xprev) * 0.5;
                    if (thr >= xcur)
                        thr = xprev;
                    best_proxy = proxy;
                    best->gain = proxy - base_term;
                    best->f = f;
                    best->thr = thr;
                }
            }
            xprev = xcur;
        }
    } else if (!c->opt.classifier) {
        double sum_all = st->sum_all, wt_all = st->wt_all;
        double sum_l = 0.0, wt_l = 0.0;
        for (i = 1u; i < n; i++) {
            uint32_t prev = skv ? skv[i - 1u].row : srows[i - 1u];
            double xcur = skv ? skv[i].key
                              : (xcol ? xcol[srows[i]] : c->X[(size_t)srows[i] * cols + (size_t)f]);
            double wi = tw[prev];
            sum_l += wi * ty[prev];
            wt_l += wi;
            if (xcur != xprev && i >= msl && n - i >= msl) {
                double wt_r = wt_all - wt_l;
                if (wt_l > 0.0 && wt_r > 0.0) {
                    double sum_r = sum_all - sum_l;
                    double proxy = sum_l * sum_l / wt_l + sum_r * sum_r / wt_r;
                    if (proxy > best_proxy) {
                        double thr = xprev + (xcur - xprev) * 0.5;
                        if (thr >= xcur)
                            thr = xprev;
                        best_proxy = proxy;
                        best->gain = proxy - base_term;
                        best->f = f;
                        best->thr = thr;
                    }
                }
            }
            xprev = xcur;
        }
    } else {
        double cl_l[256], cl_r[256];
        double ssq_l = 0.0, ssq_r = st->tot_ssq, wt_all = st->wt_all, wt_l = 0.0;
        const uint8_t* cls_of = c->cls_of;
        memset(cl_l, 0, ncls * sizeof(double));
        memcpy(cl_r, st->cnt_tot, ncls * sizeof(double));
        for (i = 1u; i < n; i++) {
            uint32_t prev = skv ? skv[i - 1u].row : srows[i - 1u];
            double xcur = skv ? skv[i].key
                              : (xcol ? xcol[srows[i]] : c->X[(size_t)srows[i] * cols + (size_t)f]);
            size_t cl = cls_of ? (size_t)cls_of[prev] : dyn_tree_class_of(c, prev);
            double wi = tw[prev];
            ssq_l += wi * (2.0 * cl_l[cl] + wi);
            ssq_r += wi * (-2.0 * cl_r[cl] + wi);
            cl_l[cl] += wi;
            cl_r[cl] -= wi;
            wt_l += wi;
            if (xcur != xprev && i >= msl && n - i >= msl) {
                double wt_r = wt_all - wt_l;
                if (wt_l > 0.0 && wt_r > 0.0) {
                    double proxy = ssq_l / wt_l + ssq_r / wt_r;
                    if (proxy > best_proxy) {
                        double thr = xprev + (xcur - xprev) * 0.5;
                        if (thr >= xcur)
                            thr = xprev;
                        best_proxy = proxy;
                        best->gain = proxy - base_term;
                        best->f = f;
                        best->thr = thr;
                    }
                }
            }
            xprev = xcur;
        }
    }
}

/* Scan full pre-sorted column filtered by row_mult[r] > 0 (O(rows), zero sorting, handles bootstrap duplicates) */
static void exact_scan_mult(const dyn_tree_ctx_t* c, int32_t f, size_t n,
    const exact_node_stat_t* st, split_best_t* best)
{
    const uint32_t* srows = c->col_sorted + (size_t)f * c->rows;
    const uint32_t* mult = c->row_mult;
    const double* xcol = c->Xt + (size_t)f * c->rows;
    const double* ty = c->y;
    const double* tw = c->w;
    size_t rows = c->rows, msl = c->opt.min_samples_leaf, ncls = c->n_classes;
    double base_term = st->base_term;
    double best_proxy = best->gain + base_term;
    size_t seen = 0, i = 0;
    double xprev = 0.0;
    int have_prev = 0;

    if (!c->opt.classifier) {
        double sum_all = st->sum_all, wt_all = st->wt_all;
        double sum_l = 0.0, wt_l = 0.0;
        for (i = 0; i < rows; i++) {
            uint32_t r = srows[i];
            uint32_t m = mult[r];
            double xcur;
            if (!m)
                continue;
            xcur = xcol[r];
            if (have_prev && xcur != xprev && seen >= msl && n - seen >= msl) {
                double wt_r = wt_all - wt_l;
                if (wt_l > 0.0 && wt_r > 0.0) {
                    double sum_r = sum_all - sum_l;
                    double proxy = sum_l * sum_l / wt_l + sum_r * sum_r / wt_r;
                    if (proxy > best_proxy) {
                        double thr = xprev + (xcur - xprev) * 0.5;
                        if (thr >= xcur)
                            thr = xprev;
                        best_proxy = proxy;
                        best->gain = proxy - base_term;
                        best->f = f;
                        best->thr = thr;
                    }
                }
            }
            {
                double wm = tw ? (tw[r] * (double)m) : (double)m;
                sum_l += wm * ty[r];
                wt_l += wm;
                seen += (size_t)m;
                xprev = xcur;
                have_prev = 1;
                if (seen == n)
                    break;
            }
        }
    } else {
        double cl_l[256], cl_r[256];
        double ssq_l = 0.0, ssq_r = st->tot_ssq, wt_all = st->wt_all, wt_l = 0.0;
        const uint8_t* cls_of = c->cls_of;
        memset(cl_l, 0, ncls * sizeof(double));
        memcpy(cl_r, st->cnt_tot, ncls * sizeof(double));
        for (i = 0; i < rows; i++) {
            uint32_t r = srows[i];
            uint32_t m = mult[r];
            double xcur;
            if (!m)
                continue;
            xcur = xcol[r];
            if (have_prev && xcur != xprev && seen >= msl && n - seen >= msl) {
                double wt_r = wt_all - wt_l;
                if (wt_l > 0.0 && wt_r > 0.0) {
                    double proxy = ssq_l / wt_l + ssq_r / wt_r;
                    if (proxy > best_proxy) {
                        double thr = xprev + (xcur - xprev) * 0.5;
                        if (thr >= xcur)
                            thr = xprev;
                        best_proxy = proxy;
                        best->gain = proxy - base_term;
                        best->f = f;
                        best->thr = thr;
                    }
                }
            }
            {
                size_t cl = cls_of ? (size_t)cls_of[r] : dyn_tree_class_of(c, r);
                double wm = tw ? (tw[r] * (double)m) : (double)m;
                ssq_l += wm * (2.0 * cl_l[cl] + wm);
                ssq_r += wm * (-2.0 * cl_r[cl] + wm);
                cl_l[cl] += wm;
                cl_r[cl] -= wm;
                wt_l += wm;
                seen += (size_t)m;
                xprev = xcur;
                have_prev = 1;
                if (seen == n)
                    break;
            }
        }
    }
}

typedef struct {
    const dyn_tree_ctx_t* c;
    const uint32_t* idx;
    size_t n;
    size_t nf;
    size_t ps_lo;
    // 0 = sort kv, 1 = ps_buf, 2 = row_mult
    int mode;
    const exact_node_stat_t* st;
    split_best_t best_part[64];
} exact_par_t;

static void exact_feat_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    exact_par_t* p = (exact_par_t*)arg;
    const dyn_tree_ctx_t* c = p->c;
    size_t nf = p->nf, n = p->n;
    size_t k0 = (nf * (size_t)worker) / (size_t)nworkers;
    size_t k1 = (nf * (size_t)(worker + 1u)) / (size_t)nworkers;
    dyn_tree_kv_t* kv = NULL;
    dyn_tree_kv_t* kv_tmp = NULL;
    split_best_t best;
    size_t k;

    (void)bar;
    best.f = -1;
    best.thr = 0.0;
    best.gain = 0.0;
    best.bin = 0u;
    best.mleft = 0;

    if (p->mode == 0) {
        if (worker == 0u) {
            kv = c->kv;
            kv_tmp = c->kv_tmp;
        } else {
            kv = (dyn_tree_kv_t*)malloc(n * sizeof(*kv));
            kv_tmp = (n >= DYN_TREE_RADIX_MIN) ? (dyn_tree_kv_t*)malloc(n * sizeof(*kv_tmp)) : NULL;
            if (!kv) {
                free(kv_tmp);
                p->best_part[worker] = best;
                return;
            }
        }
    }

    for (k = k0; k < k1; k++) {
        int32_t f = (int32_t)c->feat[k];
        if (p->mode == 1) {
            const uint32_t* srows = c->ps_buf + (size_t)f * c->ps_stride + p->ps_lo;
            exact_scan_sorted_rows(c, f, srows, NULL, n, p->st, &best);
        } else if (p->mode == 2) {
            exact_scan_mult(c, f, n, p->st, &best);
        } else if (kv) {
            size_t i;
            if (c->Xt) {
                const double* xcol = c->Xt + (size_t)f * c->rows;
                for (i = 0; i < n; i++) {
                    uint32_t r = p->idx[i];
                    kv[i].row = r;
                    kv[i].key = xcol[r];
                }
            } else {
                const double* X = c->X;
                size_t cols = c->cols;
                for (i = 0; i < n; i++) {
                    uint32_t r = p->idx[i];
                    kv[i].row = r;
                    kv[i].key = X[(size_t)r * cols + (size_t)f];
                }
            }
            dyn_tree_sort_kv_buf(kv, n, kv_tmp);
            exact_scan_sorted_rows(c, f, NULL, kv, n, p->st, &best);
        }
    }

    if (p->mode == 0 && worker != 0u) {
        free(kv);
        free(kv_tmp);
    }
    p->best_part[worker] = best;
}

typedef struct {
    dyn_tree_ctx_t* c;
    size_t lo;
    size_t n;
    size_t nl;
} ps_part_par_t;

static void ps_part_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    ps_part_par_t* p = (ps_part_par_t*)arg;
    dyn_tree_ctx_t* c = p->c;
    size_t cols = c->cols, lo = p->lo, n = p->n, nl = p->nl;
    size_t f0 = (cols * (size_t)worker) / (size_t)nworkers;
    size_t f1 = (cols * (size_t)(worker + 1u)) / (size_t)nworkers;
    uint32_t* tmp_r = (uint32_t*)malloc((n - nl ? n - nl : 1u) * sizeof(uint32_t));
    const uint8_t* side = c->ps_side;
    size_t f, i;

    (void)bar;
    if (!tmp_r)
        return;
    for (f = f0; f < f1; f++) {
        uint32_t* arr = c->ps_buf + f * c->ps_stride + lo;
        size_t il = 0, ir = 0;
        for (i = 0; i < n; i++) {
            uint32_t r = arr[i];
            if (side[r] == 0u)
                arr[il++] = r;
            else
                tmp_r[ir++] = r;
        }
        memcpy(arr + il, tmp_r, ir * sizeof(uint32_t));
    }
    free(tmp_r);
}

static size_t dyn_tree_depth_limit(size_t requested)
{
    return (requested && requested < DYN_TREE_MAX_DEPTH)
        ? requested
        : DYN_TREE_MAX_DEPTH;
}

static size_t dyn_tree_build(dyn_tree_ctx_t* c, dyn_tree_t* t, uint32_t* idx,
    size_t n, size_t depth, double* h_node, size_t ps_lo)
{
    size_t self, i, nf, nl, left, right, ncand;
    split_best_t best;
    int pure = 1;

    /* Exact contract (test_mlk_core.c): poll MUST be called once per node */
    if (c->interrupted || (c->poll && c->poll(c->poll_ud))) {
        c->interrupted = 1;
        return SIZE_MAX;
    }
    self = dyn_tree_push(t);
    if (self == SIZE_MAX)
        return SIZE_MAX;
    t->node[self].left = t->node[self].right = DYN_TREE_LEAF;
    t->node[self].feature = -1;
    if (c->w) {
        double sw = 0.0;
        for (i = 0; i < n; i++)
            sw += c->w[idx[i]];
        t->nsamp[self] = sw;
    } else {
        t->nsamp[self] = (double)n;
    }

    for (i = 1u; i < n; i++) {
        if (c->y[idx[i]] != c->y[idx[0]]) {
            pure = 0;
            break;
        }
    }
    if (pure || n < c->opt.min_samples_split || n < 2u * c->opt.min_samples_leaf
        || depth >= dyn_tree_depth_limit(c->opt.max_depth)) {
        t->node[self].value = dyn_tree_leaf_value(c, idx, n);
        dyn_tree_set_proba(t, self, c->cnt_left, n);
        return self;
    }

    ncand = c->n_cand ? c->n_cand : c->cols;
    nf = c->opt.max_features ? c->opt.max_features : ncand;
    if (nf > ncand)
        nf = ncand;
    if (nf < ncand) {
        for (i = 0; i < nf; i++) {
            size_t j = i + (size_t)(dyn_splitmix64(&c->rng) % (uint64_t)(ncand - i));
            uint32_t tmp = c->feat[i];
            c->feat[i] = c->feat[j];
            c->feat[j] = tmp;
        }
    }

    best.f = -1;
    best.thr = 0.0;
    best.gain = 0.0;
    best.bin = 0u;
    best.mleft = 0;

    if (c->hist) {
        if (h_node) {
            hist_run_feat_task(c, idx, n, nf, h_node, NULL, 2, &best);
        } else {
            hist_run_feat_task(c, idx, n, nf, NULL, NULL, 0, &best);
        }
    } else {
        exact_node_stat_t st;
        exact_par_t ep;
        unsigned nw = 1u, tw;
        int mode = 0;

        exact_compute_stat(c, idx, n, &st);
        if (c->ps_buf) {
            mode = 1;
        } else if (c->col_sorted && c->Xt && c->row_mult && n * 4u >= c->rows && n >= 128u) {
            mode = 2;
            for (i = 0; i < n; i++)
                c->row_mult[idx[i]]++;
        }

        if (!c->no_par && nf >= 4u) {
            size_t work_est = (mode == 2) ? (c->rows * nf)
                                          : (mode == 1 ? (n * nf) : (n * nf * 4u));
            if (work_est >= 131072u)
                nw = mlk_par_plan(nf, 2u, 16u);
            if (nw > 16u)
                nw = 16u;
        }
        ep.c = c;
        ep.idx = idx;
        ep.n = n;
        ep.nf = nf;
        ep.ps_lo = ps_lo;
        ep.mode = mode;
        ep.st = &st;
        nw = mlk_par_run(nw, exact_feat_worker, &ep);
        for (tw = 0u; tw < nw; tw++) {
            if (ep.best_part[tw].f >= 0 && ep.best_part[tw].gain > best.gain)
                best = ep.best_part[tw];
        }
        if (mode == 2) {
            for (i = 0; i < n; i++)
                c->row_mult[idx[i]] = 0u;
        }
    }

    if (best.f < 0) {
        t->node[self].value = dyn_tree_leaf_value(c, idx, n);
        dyn_tree_set_proba(t, self, c->cnt_left, n);
        return self;
    }

    /* Single linear branchless partition of idx into [0..nl) and [nl..n) */
    if (c->hist) {
        const dyn_hist_t* H = c->hist;
        const uint8_t* cf = H->code + (size_t)best.f * H->rows;
        uint8_t miss = (uint8_t)H->nbin[best.f];
        uint32_t* lft = c->scratch;
        uint32_t* rgt = c->best_order;
        size_t nr = 0;
        nl = 0;
        for (i = 0; i < n; i++) {
            uint32_t r = idx[i];
            uint8_t code = cf[r];
            size_t gl = (size_t)((code == miss) ? best.mleft : (code < best.bin));
            lft[nl] = r;
            rgt[nr] = r;
            nl += gl;
            nr += gl ^ 1u;
        }
        memcpy(idx, lft, nl * sizeof(uint32_t));
        memcpy(idx + nl, rgt, nr * sizeof(uint32_t));
        t->node[self].flags = best.mleft ? DYN_TNODE_MISSING_LEFT : 0;
    } else {
        uint32_t* lft = c->scratch;
        uint32_t* rgt = c->best_order;
        size_t nr = 0;
        nl = 0;
        if (c->Xt) {
            const double* xcol = c->Xt + (size_t)best.f * c->rows;
            double thr = best.thr;
            for (i = 0; i < n; i++) {
                uint32_t r = idx[i];
                size_t gl = (size_t)(xcol[r] <= thr);
                lft[nl] = r;
                rgt[nr] = r;
                nl += gl;
                nr += gl ^ 1u;
            }
        } else {
            const double* X = c->X;
            size_t cols = c->cols;
            double thr = best.thr;
            for (i = 0; i < n; i++) {
                uint32_t r = idx[i];
                size_t gl = (size_t)(X[(size_t)r * cols + (size_t)best.f] <= thr);
                lft[nl] = r;
                rgt[nr] = r;
                nl += gl;
                nr += gl ^ 1u;
            }
        }
        memcpy(idx, lft, nl * sizeof(uint32_t));
        memcpy(idx + nl, rgt, nr * sizeof(uint32_t));
    }

    if (nl == 0 || nl == n) {
        t->node[self].value = dyn_tree_leaf_value(c, idx, n);
        dyn_tree_set_proba(t, self, c->cnt_left, n);
        return self;
    }

    t->improve[self] = best.gain;

    /* Partition pre-sorted column arrays if active */
    if (c->ps_buf) {
        size_t dlim = dyn_tree_depth_limit(c->opt.max_depth);
        if (depth + 1u < dlim) {
            ps_part_par_t pp;
            unsigned nw = (!c->no_par && n * c->cols >= 131072u && c->cols >= 4u)
                ? mlk_par_plan(c->cols, 2u, 16u)
                : 1u;
            for (i = 0; i < nl; i++)
                c->ps_side[idx[i]] = 0u;
            for (i = nl; i < n; i++)
                c->ps_side[idx[i]] = 1u;
            pp.c = c;
            pp.lo = ps_lo;
            pp.n = n;
            pp.nl = nl;
            mlk_par_run(nw, ps_part_worker, &pp);
        }
        left = dyn_tree_build(c, t, idx, nl, depth + 1u, NULL, ps_lo);
        if (left == SIZE_MAX)
            return SIZE_MAX;
        right = dyn_tree_build(c, t, idx + nl, n - nl, depth + 1u, NULL, ps_lo + nl);
        if (right == SIZE_MAX)
            return SIZE_MAX;
    } else if (c->hist && h_node && depth + 1u < c->h_stack_levels
        && depth + 1u < dyn_tree_depth_limit(c->opt.max_depth)) {
        /* Histogram subtraction trick: build smaller child, subtract from parent! */
        size_t nr = n - nl;
        double* h_small = c->h_stack + (depth + 1u) * c->h_node_elems;
        if (nl <= nr) {
            hist_run_feat_task(c, idx, nl, nf, h_small, h_node, 3, NULL);
            left = dyn_tree_build(c, t, idx, nl, depth + 1u, h_small, 0u);
            if (left == SIZE_MAX)
                return SIZE_MAX;
            right = dyn_tree_build(c, t, idx + nl, nr, depth + 1u, h_node, 0u);
            if (right == SIZE_MAX)
                return SIZE_MAX;
        } else {
            hist_run_feat_task(c, idx + nl, nr, nf, h_small, h_node, 3, NULL);
            right = dyn_tree_build(c, t, idx + nl, nr, depth + 1u, h_small, 0u);
            if (right == SIZE_MAX)
                return SIZE_MAX;
            left = dyn_tree_build(c, t, idx, nl, depth + 1u, h_node, 0u);
            if (left == SIZE_MAX)
                return SIZE_MAX;
        }
    } else {
        left = dyn_tree_build(c, t, idx, nl, depth + 1u, NULL, 0u);
        if (left == SIZE_MAX)
            return SIZE_MAX;
        right = dyn_tree_build(c, t, idx + nl, n - nl, depth + 1u, NULL, 0u);
        if (right == SIZE_MAX)
            return SIZE_MAX;
    }

    t->node[self].feature = best.f;
    t->node[self].threshold = best.thr;
    t->node[self].left = (uint32_t)left;
    t->node[self].right = (uint32_t)right;
    return self;
}

double dyn_tree_predict_row(const dyn_tree_t* t, const double* x)
{
    uint32_t at = 0;
    while (t->node[at].feature >= 0) {
        at = (x[t->node[at].feature] <= t->node[at].threshold)
            ? t->node[at].left
            : t->node[at].right;
    }
    return t->node[at].value;
}

double dyn_tree_predict_row_missing(const dyn_tree_t* t, const double* x)
{
    uint32_t at = 0;
    while (t->node[at].feature >= 0) {
        double v = x[t->node[at].feature];
        int left = isnan(v) ? (t->node[at].flags & DYN_TNODE_MISSING_LEFT)
                            : (v <= t->node[at].threshold);
        at = left ? t->node[at].left : t->node[at].right;
    }
    return t->node[at].value;
}

uint32_t dyn_tree_leaf_index(const dyn_tree_t* t, const double* x,
    size_t cols)
{
    uint32_t i = 0;
    (void)cols;
    if (t->n_nodes == 0)
        return 0;
    while (t->node[i].feature >= 0)
        i = x[t->node[i].feature] <= t->node[i].threshold ? t->node[i].left
                                                          : t->node[i].right;
    return i;
}

uint32_t dyn_tree_leaf_index_missing(const dyn_tree_t* t, const double* x)
{
    uint32_t i = 0;
    if (t->n_nodes == 0)
        return 0;
    while (t->node[i].feature >= 0) {
        double v = x[t->node[i].feature];
        int left = isnan(v) ? (t->node[i].flags & DYN_TNODE_MISSING_LEFT)
                            : (v <= t->node[i].threshold);
        i = left ? t->node[i].left : t->node[i].right;
    }
    return i;
}

int dyn_tree_fit(dyn_tree_t* t, const double* X, const double* y, size_t rows, size_t cols,
    const double* classes, size_t n_classes, const dyn_tree_opts_t* opt, uint64_t* rng,
    uint32_t* idx, size_t n, const dyn_tree_work_t* w, int (*poll)(void*), void* poll_ud,
    int* interrupted)
{
    dyn_tree_ctx_t c;
    size_t i, ncand, nf;
    double* root_h = NULL;
    int own_h_stack = 0, own_ps = 0;

    memset(&c, 0, sizeof(c));
    if (opt->classifier && n_classes > 256u)
        return -1;
    c.poll = poll;
    c.poll_ud = poll_ud;
    c.interrupted = 0;
    c.X = X;
    c.Xt = w->Xt;
    c.col_sorted = w->col_sorted;
    c.y = y;
    c.cols = cols;
    c.classes = classes;
    c.n_classes = n_classes;
    c.cnt_left = w->cnt_l;
    c.cnt_right = w->cnt_r;
    c.cnt_tot = w->cnt_tot;
    c.feat = w->feat;
    c.n_cand = w->n_cand;
    c.scratch = w->scratch;
    c.kv = w->kv;
    c.kv_tmp = w->kv_tmp;
    c.best_order = w->best_order;
    c.row_mult = w->row_mult;
    c.hist = w->hist;
    c.hbuf = w->hbuf;
    c.hnext = w->hnext;
    c.hstride = w->hstride;
    c.grad = w->grad;
    c.hess = w->hess;
    c.w = w->w;
    c.cls_of = w->cls_of;
    c.opt = *opt;
    c.rng = *rng;
    c.rows = rows;
    c.no_par = w->no_par;
    c.unique_rows = w->unique_rows;

    if (!w->n_cand)
        for (i = 0; i < cols; i++)
            c.feat[i] = (uint32_t)i;

    ncand = c.n_cand ? c.n_cand : cols;
    nf = (opt->max_features && opt->max_features < ncand) ? opt->max_features : ncand;

    /* Set up histogram subtraction stack when all candidate features are evaluated */
    if (c.hist && nf == ncand && n >= 32u) {
        size_t dlim = dyn_tree_depth_limit(opt->max_depth);
        size_t levels = (dlim + 1u < DYN_HIST_SUB_MAX_DEPTH) ? (dlim + 1u) : DYN_HIST_SUB_MAX_DEPTH;
        size_t fstride = (c.hist->max_bins + 1u) * c.hstride;
        size_t node_elems = dyn_sat_mul(ncand, fstride);
        size_t tot_elems = dyn_sat_mul(levels, node_elems);
        size_t tot_bytes = dyn_sat_mul(tot_elems, sizeof(double));
        if (levels >= 2u && tot_bytes <= ((size_t)16u << 20)) {
            if (w->h_stack && w->h_stack_cap >= tot_elems) {
                c.h_stack = w->h_stack;
            } else {
                c.h_stack = (double*)malloc(tot_bytes);
                own_h_stack = (c.h_stack != NULL);
            }
            if (c.h_stack) {
                c.h_stack_levels = levels;
                c.h_node_elems = node_elems;
                root_h = c.h_stack;
                hist_run_feat_task(&c, idx, n, ncand, root_h, NULL, 1, NULL);
            }
        }
    }

    /* Set up O(n) pre-sorted exact partition buffers for unique-row full-feature trees */
    if (!c.hist && c.unique_rows && nf == cols && c.col_sorted && c.Xt && n >= 64u) {
        size_t ps_bytes = dyn_sat_mul3(cols, n, sizeof(uint32_t));
        if (ps_bytes <= ((size_t)32u << 20)) {
            if (w->ps_buf && w->ps_side) {
                c.ps_buf = w->ps_buf;
                c.ps_side = w->ps_side;
                memset(c.ps_side, 0, rows);
            } else {
                c.ps_buf = (uint32_t*)malloc(ps_bytes);
                c.ps_side = (uint8_t*)calloc(rows, 1u);
                own_ps = 1;
            }
            if (c.ps_buf && c.ps_side) {
                c.ps_stride = n;
                if (n == rows) {
                    memcpy(c.ps_buf, c.col_sorted, ps_bytes);
                } else {
                    size_t f;
                    for (i = 0; i < n; i++)
                        c.ps_side[idx[i]] = 1u;
                    for (f = 0; f < cols; f++) {
                        const uint32_t* src = c.col_sorted + f * rows;
                        uint32_t* dst = c.ps_buf + f * n;
                        size_t pos = 0;
                        for (i = 0; i < rows; i++) {
                            uint32_t r = src[i];
                            if (c.ps_side[r])
                                dst[pos++] = r;
                        }
                    }
                }
            } else {
                if (own_ps) {
                    free(c.ps_buf);
                    free(c.ps_side);
                }
                c.ps_buf = NULL;
                c.ps_side = NULL;
                own_ps = 0;
            }
        }
    }

    t->n_classes = opt->classifier ? n_classes : 0;
    if (dyn_tree_build(&c, t, idx, n, 0, root_h, 0u) == SIZE_MAX) {
        *interrupted = c.interrupted;
        if (own_h_stack)
            free(c.h_stack);
        if (own_ps) {
            free(c.ps_buf);
            free(c.ps_side);
        }
        return -1;
    }
    if (own_h_stack)
        free(c.h_stack);
    if (own_ps) {
        free(c.ps_buf);
        free(c.ps_side);
    }
    dyn_tree_shrink(t);
    *rng = c.rng;
    return 0;
}
