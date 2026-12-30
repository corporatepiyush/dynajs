#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "mlk.h"
#include "../dyn-prng.h"
#include "../dyn-sat.h"

#define DYN_KMEANS_MAX_ITER 300

// Compact leaf-contiguous KD-Tree (shared by DBScan and KNN, d <= 16)

static inline double kdt_min_sqdist(const double* q, const double* bmin,
    const double* bmax, size_t d)
{
    double s = 0.0;
    size_t j;
    for (j = 0; j < d; j++) {
        double v = q[j];
        if (v < bmin[j]) {
            double diff = bmin[j] - v;
            s += diff * diff;
        } else if (v > bmax[j]) {
            double diff = v - bmax[j];
            s += diff * diff;
        }
    }
    return s;
}

static inline double kdt_max_sqdist(const double* q, const double* bmin,
    const double* bmax, size_t d)
{
    double s = 0.0;
    size_t j;
    for (j = 0; j < d; j++) {
        double v = q[j];
        double d1 = fabs(v - bmin[j]);
        double d2 = fabs(v - bmax[j]);
        double m = (d1 > d2) ? d1 : d2;
        s += m * m;
    }
    return s;
}

static void kdt_nth(uint32_t* idx, const double* X, size_t cols, size_t dim,
    size_t lo, size_t hi, size_t nth)
{
    while (hi - lo > 1u) {
        size_t mid = lo + (hi - lo) / 2u;
        double a = X[(size_t)idx[lo] * cols + dim];
        double b = X[(size_t)idx[mid] * cols + dim];
        double c = X[(size_t)idx[hi - 1u] * cols + dim];
        size_t piv_i;
        double piv;
        size_t lt, eq, gt;

        if (a < b) {
            if (b < c)
                piv_i = mid;
            else if (a < c)
                piv_i = hi - 1u;
            else
                piv_i = lo;
        } else {
            if (a < c)
                piv_i = lo;
            else if (b < c)
                piv_i = hi - 1u;
            else
                piv_i = mid;
        }
        piv = X[(size_t)idx[piv_i] * cols + dim];

        /* 3-way Dutch National Flag partition handles heavy duplicates in O(n) */
        lt = lo;
        eq = lo;
        gt = hi;
        while (eq < gt) {
            double v = X[(size_t)idx[eq] * cols + dim];
            if (v < piv) {
                uint32_t tmp = idx[lt];
                idx[lt] = idx[eq];
                idx[eq] = tmp;
                lt++;
                eq++;
            } else if (v > piv) {
                gt--;
                {
                    uint32_t tmp = idx[eq];
                    idx[eq] = idx[gt];
                    idx[gt] = tmp;
                }
            } else {
                eq++;
            }
        }
        if (nth < lt)
            hi = lt;
        else if (nth >= gt)
            lo = gt;
        else
            return;
    }
}

static int kdt_build_rec(mlk_kdtree_t* t, const double* X, size_t lo, size_t hi)
{
    size_t cols = t->cols;
    size_t nid = t->n_nodes++;
    double* bmin = t->bbox + nid * 2u * cols;
    double* bmax = bmin + cols;
    size_t i, j, best_dim = 0;
    double best_span = -1.0, diag2 = 0.0;

    {
        const double* x0 = X + (size_t)t->orig[lo] * cols;
        memcpy(bmin, x0, cols * sizeof(double));
        memcpy(bmax, x0, cols * sizeof(double));
    }
    for (i = lo + 1u; i < hi; i++) {
        const double* xi = X + (size_t)t->orig[i] * cols;
        for (j = 0; j < cols; j++) {
            if (xi[j] < bmin[j])
                bmin[j] = xi[j];
            if (xi[j] > bmax[j])
                bmax[j] = xi[j];
        }
    }
    for (j = 0; j < cols; j++) {
        double sp = bmax[j] - bmin[j];
        diag2 += sp * sp;
        if (sp > best_span) {
            best_span = sp;
            best_dim = j;
        }
    }
    t->nodes[nid].lo = (uint32_t)lo;
    t->nodes[nid].hi = (uint32_t)hi;
    t->nodes[nid].dim = (uint32_t)best_dim;
    t->nodes[nid].diag2 = diag2;

    if (hi - lo <= MLK_KDT_LEAF || !(best_span > 0.0)) {
        t->nodes[nid].left = 0u;
        t->nodes[nid].right = 0u;
        t->nodes[nid].split = 0.0;
        return (int)nid;
    }

    {
        size_t mid = lo + (hi - lo) / 2u;
        int lc, rc;
        kdt_nth(t->orig, X, cols, best_dim, lo, hi, mid);
        t->nodes[nid].split = X[(size_t)t->orig[mid] * cols + best_dim];
        lc = kdt_build_rec(t, X, lo, mid);
        rc = kdt_build_rec(t, X, mid, hi);
        t->nodes[nid].left = (uint32_t)lc;
        t->nodes[nid].right = (uint32_t)rc;
    }
    return (int)nid;
}

int mlk_kdtree_build(mlk_kdtree_t* t, const double* X, size_t rows, size_t cols)
{
    size_t i, max_nodes;

    memset(t, 0, sizeof(*t));
    if (rows == 0 || cols == 0 || cols > MLK_KDT_MAX_DIM || rows > (size_t)UINT32_MAX)
        return -1;
    max_nodes = (rows / (MLK_KDT_LEAF / 2u) + 4u) * 2u;
    if (max_nodes < 16u)
        max_nodes = 16u;
    t->nodes = (mlk_kdt_node_t*)malloc(max_nodes * sizeof(*t->nodes));
    t->bbox = (double*)malloc(dyn_sat_mul3(max_nodes, 2u * cols, sizeof(double)));
    t->X_ord = (double*)malloc(dyn_sat_mul3(rows, cols, sizeof(double)));
    t->orig = (uint32_t*)malloc(rows * sizeof(uint32_t));
    if (!t->nodes || !t->bbox || !t->X_ord || !t->orig) {
        mlk_kdtree_free(t);
        return -1;
    }
    t->cap_nodes = max_nodes;
    t->rows = rows;
    t->cols = cols;
    for (i = 0; i < rows; i++)
        t->orig[i] = (uint32_t)i;
    kdt_build_rec(t, X, 0, rows);
    for (i = 0; i < rows; i++)
        memcpy(t->X_ord + i * cols, X + (size_t)t->orig[i] * cols, cols * sizeof(double));
    return 0;
}

void mlk_kdtree_free(mlk_kdtree_t* t)
{
    if (!t)
        return;
    free(t->nodes);
    free(t->bbox);
    free(t->X_ord);
    free(t->orig);
    memset(t, 0, sizeof(*t));
}

/* Max-heap helpers for KNN when k > 16 (tie-break: larger orig index is "worse") */
static inline int knn_worse(double da, uint32_t ia, double db, uint32_t ib)
{
    return (da > db) || (da == db && ia > ib);
}

static inline void knn_heap_push(double* nd, uint32_t* ni, size_t k,
    double d, uint32_t idx)
{
    size_t pos = 0;
    if (!knn_worse(nd[0], ni[0], d, idx))
        return;
    nd[0] = d;
    ni[0] = idx;
    for (;;) {
        size_t l = pos * 2u + 1u;
        size_t r = l + 1u;
        size_t big = pos;
        if (l < k && knn_worse(nd[l], ni[l], nd[big], ni[big]))
            big = l;
        if (r < k && knn_worse(nd[r], ni[r], nd[big], ni[big]))
            big = r;
        if (big == pos)
            break;
        {
            double td = nd[pos];
            uint32_t ti = ni[pos];
            nd[pos] = nd[big];
            ni[pos] = ni[big];
            nd[big] = td;
            ni[big] = ti;
            pos = big;
        }
    }
}

static inline void knn_ins_push(double* nd, uint32_t* ni, size_t k,
    double d, uint32_t idx)
{
    size_t p;
    if (!knn_worse(nd[k - 1u], ni[k - 1u], d, idx))
        return;
    for (p = k - 1u; p > 0u && knn_worse(nd[p - 1u], ni[p - 1u], d, idx); p--) {
        nd[p] = nd[p - 1u];
        ni[p] = ni[p - 1u];
    }
    nd[p] = d;
    ni[p] = idx;
}

static void knn_sort_results(double* nd, uint32_t* ni, size_t k)
{
    /* Heap-sort extract from max-heap produces exact ascending (dist, orig_idx) */
    size_t n;
    for (n = k; n > 1u; n--) {
        double td = nd[0];
        uint32_t ti = ni[0];
        size_t pos = 0;
        nd[0] = nd[n - 1u];
        ni[0] = ni[n - 1u];
        nd[n - 1u] = td;
        ni[n - 1u] = ti;
        for (;;) {
            size_t l = pos * 2u + 1u;
            size_t r = l + 1u;
            size_t big = pos;
            if (l < n - 1u && knn_worse(nd[l], ni[l], nd[big], ni[big]))
                big = l;
            if (r < n - 1u && knn_worse(nd[r], ni[r], nd[big], ni[big]))
                big = r;
            if (big == pos)
                break;
            td = nd[pos];
            ti = ni[pos];
            nd[pos] = nd[big];
            ni[pos] = ni[big];
            nd[big] = td;
            ni[big] = ti;
            pos = big;
        }
    }
}

void mlk_kdtree_knn(const mlk_kdtree_t* t, const double* q, size_t k,
    double* nd, uint32_t* ni)
{
    uint32_t stk_n[64];
    double stk_d[64];
    size_t sp = 0;
    size_t cols = t->cols;
    int use_heap = (k > 16u);
    size_t j;

    for (j = 0; j < k; j++) {
        nd[j] = HUGE_VAL;
        ni[j] = UINT32_MAX;
    }

    stk_n[sp] = 0u;
    stk_d[sp] = 0.0;
    sp++;

    while (sp > 0u) {
        uint32_t nid = stk_n[--sp];
        double lb = stk_d[sp];
        double worst = use_heap ? nd[0] : nd[k - 1u];
        const mlk_kdt_node_t* node;

        if (lb > worst * (1.0 + 1e-12) && worst < HUGE_VAL)
            continue;

        node = &t->nodes[nid];
        if (node->left == 0u) {
            /* Leaf: scan contiguous X_ord[lo..hi) using 4-way SIMD sqdist4 */
            size_t i = node->lo;
            size_t hi = node->hi;
            for (; i + 4u <= hi; i += 4u) {
                double d4[4];
                const double* x0 = t->X_ord + i * cols;
                mlk_sqdist4(q, x0, x0 + cols, x0 + 2u * cols, x0 + 3u * cols, cols, d4);
                if (use_heap) {
                    knn_heap_push(nd, ni, k, d4[0], t->orig[i]);
                    knn_heap_push(nd, ni, k, d4[1], t->orig[i + 1u]);
                    knn_heap_push(nd, ni, k, d4[2], t->orig[i + 2u]);
                    knn_heap_push(nd, ni, k, d4[3], t->orig[i + 3u]);
                } else {
                    knn_ins_push(nd, ni, k, d4[0], t->orig[i]);
                    knn_ins_push(nd, ni, k, d4[1], t->orig[i + 1u]);
                    knn_ins_push(nd, ni, k, d4[2], t->orig[i + 2u]);
                    knn_ins_push(nd, ni, k, d4[3], t->orig[i + 3u]);
                }
            }
            for (; i < hi; i++) {
                double d = dyn_ml_sqdist(q, t->X_ord + i * cols, cols);
                if (use_heap)
                    knn_heap_push(nd, ni, k, d, t->orig[i]);
                else
                    knn_ins_push(nd, ni, k, d, t->orig[i]);
            }
        } else {
            uint32_t lc = node->left;
            uint32_t rc = node->right;
            const double* lbb = t->bbox + (size_t)lc * 2u * cols;
            const double* rbb = t->bbox + (size_t)rc * 2u * cols;
            double dl = kdt_min_sqdist(q, lbb, lbb + cols, cols);
            double dr = kdt_min_sqdist(q, rbb, rbb + cols, cols);
            double lim = (worst < HUGE_VAL) ? worst * (1.0 + 1e-12) : HUGE_VAL;

            /* Push farther child first so nearer child is popped next */
            if (dl <= dr) {
                if (dr <= lim && sp < 64u) {
                    stk_n[sp] = rc;
                    stk_d[sp] = dr;
                    sp++;
                }
                if (dl <= lim && sp < 64u) {
                    stk_n[sp] = lc;
                    stk_d[sp] = dl;
                    sp++;
                }
            } else {
                if (dl <= lim && sp < 64u) {
                    stk_n[sp] = lc;
                    stk_d[sp] = dl;
                    sp++;
                }
                if (dr <= lim && sp < 64u) {
                    stk_n[sp] = rc;
                    stk_d[sp] = dr;
                    sp++;
                }
            }
        }
    }

    if (use_heap)
        knn_sort_results(nd, ni, k);
}

// K-Means: SIMD + Parallel k-means++ and Hamerly Triangle-Inequality Lloyd

typedef struct {
    const double* X;
    const double* cent;
    const double* w;
    int* labels;
    double* inertia_part;
    size_t rows, cols, k;
} km_assign_par_t;

static void km_assign_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    const km_assign_par_t* p = (const km_assign_par_t*)arg;
    size_t i0 = (p->rows * (size_t)worker) / (size_t)nworkers;
    size_t i1 = (p->rows * (size_t)(worker + 1u)) / (size_t)nworkers;
    size_t cols = p->cols, k = p->k, i, c;
    const double* X = p->X;
    const double* cent = p->cent;
    const double* w = p->w;
    int* labels = p->labels;
    double total = 0.0;

    (void)bar;
    for (i = i0; i < i1; i++) {
        const double* xi = X + i * cols;
        double best = HUGE_VAL;
        int bl = 0;
        c = 0;
        for (; c + 4u <= k; c += 4u) {
            double d4[4];
            size_t r;
            mlk_sqdist4(xi, cent + c * cols, cent + (c + 1u) * cols,
                cent + (c + 2u) * cols, cent + (c + 3u) * cols, cols, d4);
            for (r = 0; r < 4u; r++) {
                if (d4[r] < best) {
                    best = d4[r];
                    bl = (int)(c + r);
                }
            }
        }
        for (; c < k; c++) {
            double d = dyn_ml_sqdist(xi, cent + c * cols, cols);
            if (d < best) {
                best = d;
                bl = (int)c;
            }
        }
        if (labels)
            labels[i] = bl;
        total += w ? w[i] * best : best;
    }
    p->inertia_part[worker] = total;
}

double dyn_km_assign(const double* X, size_t rows, size_t cols,
    const double* cent, size_t k, int* labels,
    const double* w)
{
    double inertia_part[64];
    unsigned nw = (rows * k * cols >= 65536u && rows >= 256u)
        ? mlk_par_plan(rows, 256u, 64u)
        : 1u;
    km_assign_par_t p;
    double total = 0.0;
    unsigned tw;

    if (nw > 64u)
        nw = 64u;
    p.X = X;
    p.cent = cent;
    p.w = w;
    p.labels = labels;
    p.inertia_part = inertia_part;
    p.rows = rows;
    p.cols = cols;
    p.k = k;
    nw = mlk_par_run(nw, km_assign_worker, &p);
    for (tw = 0u; tw < nw; tw++)
        total += inertia_part[tw];
    return total;
}

typedef struct {
    const double* X;
    const double* cent_c;
    double* nearest;
    double* sum_part;
    size_t rows, cols;
    int first;
} km_pp_par_t;

static void km_pp_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    const km_pp_par_t* p = (const km_pp_par_t*)arg;
    size_t i0 = (p->rows * (size_t)worker) / (size_t)nworkers;
    size_t i1 = (p->rows * (size_t)(worker + 1u)) / (size_t)nworkers;
    const double* X = p->X;
    const double* cc = p->cent_c;
    double* nearest = p->nearest;
    size_t cols = p->cols, i;
    double sum = 0.0;

    (void)bar;
    if (p->first) {
        i = i0;
        for (; i + 4u <= i1; i += 4u) {
            double d4[4];
            mlk_sqdist4(cc, X + i * cols, X + (i + 1u) * cols,
                X + (i + 2u) * cols, X + (i + 3u) * cols, cols, d4);
            nearest[i] = d4[0];
            nearest[i + 1u] = d4[1];
            nearest[i + 2u] = d4[2];
            nearest[i + 3u] = d4[3];
            sum += (d4[0] + d4[1]) + (d4[2] + d4[3]);
        }
        for (; i < i1; i++) {
            double d = dyn_ml_sqdist(X + i * cols, cc, cols);
            nearest[i] = d;
            sum += d;
        }
    } else {
        i = i0;
        for (; i + 4u <= i1; i += 4u) {
            double d4[4];
            size_t r;
            mlk_sqdist4(cc, X + i * cols, X + (i + 1u) * cols,
                X + (i + 2u) * cols, X + (i + 3u) * cols, cols, d4);
            for (r = 0; r < 4u; r++) {
                if (d4[r] < nearest[i + r])
                    nearest[i + r] = d4[r];
                sum += nearest[i + r];
            }
        }
        for (; i < i1; i++) {
            double d = dyn_ml_sqdist(X + i * cols, cc, cols);
            if (d < nearest[i])
                nearest[i] = d;
            sum += nearest[i];
        }
    }
    p->sum_part[worker] = sum;
}

void dyn_km_plusplus(const double* X, size_t rows, size_t cols,
    size_t k, double* cent, double* nearest,
    uint64_t* rng)
{
    size_t c, i;
    double sum_part[64];
    unsigned nw = (rows * cols >= 65536u && rows >= 512u)
        ? mlk_par_plan(rows, 512u, 64u)
        : 1u;
    size_t first = (size_t)(dyn_splitmix64(rng) % rows);
    double sum = 0.0;

    if (nw > 64u)
        nw = 64u;
    memcpy(cent, X + first * cols, cols * sizeof(double));
    {
        km_pp_par_t p;
        unsigned tw;
        p.X = X;
        p.cent_c = cent;
        p.nearest = nearest;
        p.sum_part = sum_part;
        p.rows = rows;
        p.cols = cols;
        p.first = 1;
        nw = mlk_par_run(nw, km_pp_worker, &p);
        for (tw = 0u; tw < nw; tw++)
            sum += sum_part[tw];
    }
    for (c = 1u; c < k; c++) {
        double target;
        size_t chosen = 0;
        if (sum <= 0.0) {
            chosen = (size_t)(dyn_splitmix64(rng) % rows);
        } else {
            target = ((double)(dyn_splitmix64(rng) >> 11) * (1.0 / 9007199254740992.0)) * sum;
            for (i = 0; i < rows; i++) {
                target -= nearest[i];
                if (target <= 0.0) {
                    chosen = i;
                    break;
                }
                chosen = i;
            }
        }
        memcpy(cent + c * cols, X + chosen * cols, cols * sizeof(double));
        if (c + 1u < k) {
            km_pp_par_t p;
            unsigned tw;
            sum = 0.0;
            p.X = X;
            p.cent_c = cent + c * cols;
            p.nearest = nearest;
            p.sum_part = sum_part;
            p.rows = rows;
            p.cols = cols;
            p.first = 0;
            nw = mlk_par_run(nw, km_pp_worker, &p);
            for (tw = 0u; tw < nw; tw++)
                sum += sum_part[tw];
        }
    }
}

typedef struct {
    const double* X;
    const double* w;
    double* cent;
    double* old_cent;
    // nw * k * cols
    double* sums_slab;
    // nw * k
    double* cnt_slab;
    // rows
    double* upper;
    // rows
    double* lower;
    // k
    double* s_half;
    // k
    double* drift;
    // rows
    int* labels;
    size_t rows, cols, k;
    uint64_t* rng;
    int (*poll)(void*);
    void* ud;
    double r_max;
    double r_max2;
    size_t r_argmax;
    size_t changed_part[64];
    double inertia_part[64];
    double final_inertia;
    int stop;
    int interrupted;
} km_hamerly_t;

static void km_find_two_nearest(const double* xi, const double* cent,
    size_t k, size_t cols, int* out_best, double* out_d1, double* out_d2)
{
    double d1 = HUGE_VAL, d2 = HUGE_VAL;
    int bl = 0;
    size_t c = 0;

    for (; c + 4u <= k; c += 4u) {
        double d4[4];
        size_t r;
        mlk_sqdist4(xi, cent + c * cols, cent + (c + 1u) * cols,
            cent + (c + 2u) * cols, cent + (c + 3u) * cols, cols, d4);
        for (r = 0; r < 4u; r++) {
            double d = d4[r];
            if (d < d1) {
                d2 = d1;
                d1 = d;
                bl = (int)(c + r);
            } else if (d < d2) {
                d2 = d;
            }
        }
    }
    for (; c < k; c++) {
        double d = dyn_ml_sqdist(xi, cent + c * cols, cols);
        if (d < d1) {
            d2 = d1;
            d1 = d;
            bl = (int)c;
        } else if (d < d2) {
            d2 = d;
        }
    }
    *out_best = bl;
    *out_d1 = d1;
    *out_d2 = d2;
}

static void km_hamerly_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    km_hamerly_t* s = (km_hamerly_t*)arg;
    const double* X = s->X;
    const double* w = s->w;
    size_t rows = s->rows, cols = s->cols, k = s->k;
    size_t i0 = (rows * (size_t)worker) / (size_t)nworkers;
    size_t i1 = (rows * (size_t)(worker + 1u)) / (size_t)nworkers;
    double* sums_w = s->sums_slab + (size_t)worker * k * cols;
    double* cnt_w = s->cnt_slab + (size_t)worker * k;
    size_t it, i, c;

    /* Initial interrupt check */
    if (worker == 0u && s->poll(s->ud)) {
        s->interrupted = 1;
        s->stop = 1;
    }
    mlk_par_barrier(bar);
    if (s->stop)
        return;

    /* Iteration 0: full assignment + initial upper/lower bounds + exact sums/counts */
    memset(sums_w, 0, k * cols * sizeof(double));
    memset(cnt_w, 0, k * sizeof(double));
    for (i = i0; i < i1; i++) {
        const double* xi = X + i * cols;
        int bl;
        double d1, d2;
        double wi = w ? w[i] : 1.0;
        km_find_two_nearest(xi, s->cent, k, cols, &bl, &d1, &d2);
        s->labels[i] = bl;
        s->upper[i] = sqrt(d1);
        s->lower[i] = (k > 1u) ? sqrt(d2) : HUGE_VAL;
        cnt_w[bl] += wi;
        dyn_ml_axpy(sums_w + (size_t)bl * cols, wi, xi, cols);
    }
    mlk_par_barrier(bar);

    for (it = 0; it < DYN_KMEANS_MAX_ITER; it++) {
        if (worker == 0u) {
            double* sum0 = s->sums_slab;
            double* cnt0 = s->cnt_slab;
            double r1 = -1.0, r2 = -1.0;
            size_t rarg = 0;
            unsigned tw;

            // Reduce worker sums & counts into temporary total on worker 0?
            // Wait: keep worker 0's own sums_w intact so incremental updates stay exact!
            // Reduce into old_cent (size k*cols) and drift (size k) temporarily!
            memcpy(s->old_cent, sum0, k * cols * sizeof(double));
            memcpy(s->drift, cnt0, k * sizeof(double));
            for (tw = 1u; tw < nworkers; tw++) {
                dyn_ml_axpy(s->old_cent, 1.0, s->sums_slab + (size_t)tw * k * cols, k * cols);
                for (c = 0; c < k; c++)
                    s->drift[c] += s->cnt_slab[(size_t)tw * k + c];
            }
            /* Compute new centroids & centroid drifts */
            for (c = 0; c < k; c++) {
                double* cc = s->cent + c * cols;
                double* tot_c = s->old_cent + c * cols;
                double cnt_c = s->drift[c];
                double d_move = 0.0;
                if (cnt_c <= 0.0 && rows > 0u) {
                    size_t r = (size_t)(dyn_splitmix64(s->rng) % rows);
                    const double* xr = X + r * cols;
                    d_move = sqrt(dyn_ml_sqdist(cc, xr, cols));
                    memcpy(cc, xr, cols * sizeof(double));
                } else {
                    double inv_c = 1.0 / cnt_c;
                    size_t j;
                    for (j = 0; j < cols; j++) {
                        double nv = tot_c[j] * inv_c;
                        double diff = nv - cc[j];
                        d_move += diff * diff;
                        cc[j] = nv;
                    }
                    d_move = sqrt(d_move);
                }
                s->drift[c] = d_move;
                if (d_move > r1) {
                    r2 = r1;
                    r1 = d_move;
                    rarg = c;
                } else if (d_move > r2) {
                    r2 = d_move;
                }
            }
            s->r_max = r1;
            s->r_max2 = (r2 >= 0.0) ? r2 : 0.0;
            s->r_argmax = rarg;

            /* Compute half inter-centroid separation s_half[c] */
            for (c = 0; c < k; c++)
                s->s_half[c] = HUGE_VAL;
            for (c = 0; c < k; c++) {
                size_t c2;
                for (c2 = c + 1u; c2 < k; c2++) {
                    double d = 0.5 * sqrt(dyn_ml_sqdist(s->cent + c * cols, s->cent + c2 * cols, cols));
                    if (d < s->s_half[c])
                        s->s_half[c] = d;
                    if (d < s->s_half[c2])
                        s->s_half[c2] = d;
                }
            }

            if (k == 1u || it + 1u >= DYN_KMEANS_MAX_ITER) {
                s->stop = 1;
            } else if (s->poll(s->ud)) {
                s->interrupted = 1;
                s->stop = 1;
            }
        }
        mlk_par_barrier(bar);
        if (s->stop)
            break;

        /* Hamerly triangle-inequality filtered assignment + incremental sum update */
        {
            const double* cent = s->cent;
            const double* drift = s->drift;
            const double* shalf = s->s_half;
            double rmax = s->r_max;
            double rmax2 = s->r_max2;
            size_t rarg = s->r_argmax;
            size_t local_chg = 0;
            int refresh = ((it & 31u) == 31u);

            for (i = i0; i < i1; i++) {
                int a = s->labels[i];
                double u = s->upper[i] + drift[a];
                double lo = s->lower[i] - ((size_t)a == rarg ? rmax2 : rmax);
                double mb = (shalf[a] > lo) ? shalf[a] : lo;
                s->upper[i] = u;
                s->lower[i] = lo;

                if (u * (1.0 + 1e-12) < mb)
                    continue;

                /* Tighten upper bound against current centroid */
                {
                    const double* xi = X + i * cols;
                    u = sqrt(dyn_ml_sqdist(xi, cent + (size_t)a * cols, cols));
                    s->upper[i] = u;
                    if (u * (1.0 + 1e-12) < mb)
                        continue;

                    /* Full scan for nearest and second-nearest centroid */
                    {
                        int a_new;
                        double d1, d2;
                        km_find_two_nearest(xi, cent, k, cols, &a_new, &d1, &d2);
                        s->upper[i] = sqrt(d1);
                        s->lower[i] = sqrt(d2);
                        if (a_new != a) {
                            double wi = w ? w[i] : 1.0;
                            s->labels[i] = a_new;
                            local_chg++;
                            if (!refresh) {
                                cnt_w[a] -= wi;
                                cnt_w[a_new] += wi;
                                dyn_ml_axpy(sums_w + (size_t)a * cols, -wi, xi, cols);
                                dyn_ml_axpy(sums_w + (size_t)a_new * cols, wi, xi, cols);
                            }
                        }
                    }
                }
            }
            if (refresh && local_chg > 0u) {
                memset(sums_w, 0, k * cols * sizeof(double));
                memset(cnt_w, 0, k * sizeof(double));
                for (i = i0; i < i1; i++) {
                    int lb = s->labels[i];
                    double wi = w ? w[i] : 1.0;
                    cnt_w[lb] += wi;
                    dyn_ml_axpy(sums_w + (size_t)lb * cols, wi, X + i * cols, cols);
                }
            }
            s->changed_part[worker] = local_chg;
        }
        mlk_par_barrier(bar);

        if (worker == 0u) {
            size_t tot_chg = 0;
            unsigned tw;
            for (tw = 0u; tw < nworkers; tw++)
                tot_chg += s->changed_part[tw];
            if (tot_chg == 0u)
                s->stop = 1;
        }
        mlk_par_barrier(bar);
        if (s->stop)
            break;
    }

    if (s->interrupted)
        return;

    /* Exact final inertia pass (1 sqdist per row — exact against final centroids!) */
    {
        double in_w = 0.0;
        const double* cent = s->cent;
        for (i = i0; i < i1; i++) {
            double d = dyn_ml_sqdist(X + i * cols, cent + (size_t)s->labels[i] * cols, cols);
            in_w += w ? w[i] * d : d;
        }
        s->inertia_part[worker] = in_w;
    }
    mlk_par_barrier(bar);
    if (worker == 0u) {
        double tot = 0.0;
        unsigned tw;
        for (tw = 0u; tw < nworkers; tw++)
            tot += s->inertia_part[tw];
        s->final_inertia = tot;
    }
}

int mlk_kmeans_train(dyn_kmeans_t* m, const double* X,
    size_t rows, size_t cols, const double* w, int (*poll)(void*), void* ud)
{
    size_t k = m->k;
    double *cent = NULL, *old_cent = NULL, *sums_slab = NULL, *cnt_slab = NULL;
    double *nearest = NULL, *upper = NULL, *lower = NULL, *s_half = NULL, *drift = NULL;
    int* labels = NULL;
    uint64_t rng = m->seed;
    unsigned nw;

    if (rows < k)
        return MLK_CL_E_FEW_ROWS;
    if (k > 64u && k > rows / 2u)
        return MLK_CL_E_K_CLOSE;

    nw = (rows * k * cols >= 65536u && rows >= 512u)
        ? mlk_par_plan(rows, 512u, 64u)
        : 1u;
    if (nw > 64u)
        nw = 64u;
    while (nw > 1u && dyn_sat_mul3((size_t)nw, dyn_sat_mul(k, cols), sizeof(double)) > ((size_t)16u << 20))
        nw /= 2u;

    cent = (double*)malloc(dyn_sat_mul3(k, cols, sizeof(double)));
    old_cent = (double*)malloc(dyn_sat_mul3(k, cols, sizeof(double)));
    sums_slab = (double*)malloc(dyn_sat_mul3((size_t)nw, dyn_sat_mul(k, cols), sizeof(double)));
    cnt_slab = (double*)malloc(dyn_sat_mul3((size_t)nw, k, sizeof(double)));
    nearest = (double*)malloc(rows * sizeof(double));
    upper = (double*)malloc(rows * sizeof(double));
    lower = (double*)malloc(rows * sizeof(double));
    s_half = (double*)malloc(k * sizeof(double));
    drift = (double*)malloc(k * sizeof(double));
    labels = (int*)malloc(rows * sizeof(int));
    if (!cent || !old_cent || !sums_slab || !cnt_slab || !nearest
        || !upper || !lower || !s_half || !drift || !labels) {
        free(cent);
        free(old_cent);
        free(sums_slab);
        free(cnt_slab);
        free(nearest);
        free(upper);
        free(lower);
        free(s_half);
        free(drift);
        free(labels);
        return MLK_CL_E_NOMEM;
    }

    dyn_km_plusplus(X, rows, cols, k, cent, nearest, &rng);
    free(nearest);
    nearest = NULL;

    {
        km_hamerly_t s;
        memset(&s, 0, sizeof(s));
        s.X = X;
        s.w = w;
        s.cent = cent;
        s.old_cent = old_cent;
        s.sums_slab = sums_slab;
        s.cnt_slab = cnt_slab;
        s.upper = upper;
        s.lower = lower;
        s.s_half = s_half;
        s.drift = drift;
        s.labels = labels;
        s.rows = rows;
        s.cols = cols;
        s.k = k;
        s.rng = &rng;
        s.poll = poll;
        s.ud = ud;

        mlk_par_run(nw, km_hamerly_worker, &s);

        free(old_cent);
        free(sums_slab);
        free(cnt_slab);
        free(upper);
        free(lower);
        free(s_half);
        free(drift);
        free(labels);

        if (s.interrupted) {
            free(cent);
            return MLK_CL_E_INTR;
        }
        m->inertia = s.final_inertia;
    }

    free(m->centroids);
    m->centroids = cent;
    m->n_features = cols;
    m->fitted = 1;
    return 0;
}

// DBSCAN: Exact Parallel KD-Tree (d <= 16) + 2-Pivot Triangle-Pruned High-D

static uint32_t uf_find(uint32_t* parent, uint32_t x)
{
    uint32_t root = x;
    while (parent[root] != root)
        root = parent[root];
    while (parent[x] != root) {
        uint32_t next = parent[x];
        parent[x] = root;
        x = next;
    }
    return root;
}

static inline void uf_union(uint32_t* parent, uint32_t a, uint32_t b)
{
    uint32_t ra = uf_find(parent, a);
    uint32_t rb = uf_find(parent, b);
    if (ra != rb) {
        if (ra < rb)
            parent[rb] = ra;
        else
            parent[ra] = rb;
    }
}

typedef struct {
    const mlk_kdtree_t* t;
    uint8_t* is_core;
    const uint8_t* node_has_core;
    const uint32_t* leaf_rep;
    const int* ord_label;
    int* labels;
    double eps2;
    size_t min_pts;
    // 0 = core detect, 1 = border assign
    int mode;
} dbscan_kdt_par_t;

static void dbscan_kdt_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    const dbscan_kdt_par_t* p = (const dbscan_kdt_par_t*)arg;
    const mlk_kdtree_t* t = p->t;
    size_t rows = t->rows, cols = t->cols;
    size_t i0 = (rows * (size_t)worker) / (size_t)nworkers;
    size_t i1 = (rows * (size_t)(worker + 1u)) / (size_t)nworkers;
    double eps2 = p->eps2;
    double eps2_hi = eps2 * (1.0 + 1e-12);
    double eps2_lo = eps2 * (1.0 - 1e-12);
    size_t min_pts = p->min_pts;
    uint32_t stk[64];
    size_t i;

    (void)bar;
    if (p->mode == 0) {
        for (i = i0; i < i1; i++) {
            const double* xp;
            size_t cnt = 0, sp = 0;
            if (p->is_core[i])
                continue;
            xp = t->X_ord + i * cols;
            stk[sp++] = 0u;
            while (sp > 0u && cnt < min_pts) {
                uint32_t nid = stk[--sp];
                const mlk_kdt_node_t* node = &t->nodes[nid];
                const double* bmin = t->bbox + (size_t)nid * 2u * cols;
                const double* bmax = bmin + cols;
                if (kdt_min_sqdist(xp, bmin, bmax, cols) > eps2_hi)
                    continue;
                if (kdt_max_sqdist(xp, bmin, bmax, cols) < eps2_lo) {
                    cnt += (size_t)(node->hi - node->lo);
                    continue;
                }
                if (node->left == 0u) {
                    size_t j = node->lo, hi = node->hi;
                    for (; j + 4u <= hi; j += 4u) {
                        double d4[4];
                        const double* x0 = t->X_ord + j * cols;
                        mlk_sqdist4(xp, x0, x0 + cols, x0 + 2u * cols, x0 + 3u * cols, cols, d4);
                        cnt += (size_t)((d4[0] <= eps2) + (d4[1] <= eps2)
                            + (d4[2] <= eps2) + (d4[3] <= eps2));
                        if (cnt >= min_pts)
                            break;
                    }
                    for (; j < hi && cnt < min_pts; j++)
                        if (dyn_ml_sqdist(xp, t->X_ord + j * cols, cols) <= eps2)
                            cnt++;
                } else {
                    if (sp + 2u <= 64u) {
                        stk[sp++] = node->right;
                        stk[sp++] = node->left;
                    }
                }
            }
            if (cnt >= min_pts)
                p->is_core[i] = 1u;
        }
    } else {
        for (i = i0; i < i1; i++) {
            const double* xp;
            int best_cl = INT_MAX;
            size_t sp = 0;
            if (p->is_core[i])
                continue;
            xp = t->X_ord + i * cols;
            stk[sp++] = 0u;
            while (sp > 0u && best_cl > 0) {
                uint32_t nid = stk[--sp];
                const mlk_kdt_node_t* node;
                const double *bmin, *bmax;
                if (!p->node_has_core[nid])
                    continue;
                node = &t->nodes[nid];
                bmin = t->bbox + (size_t)nid * 2u * cols;
                bmax = bmin + cols;
                if (kdt_min_sqdist(xp, bmin, bmax, cols) > eps2_hi)
                    continue;
                if (node->left == 0u) {
                    uint32_t rep = p->leaf_rep[nid];
                    size_t j;
                    if (rep != UINT32_MAX && p->ord_label[rep] >= best_cl)
                        continue;
                    for (j = node->lo; j < node->hi; j++) {
                        int cl;
                        if (!p->is_core[j])
                            continue;
                        cl = p->ord_label[j];
                        if (cl >= best_cl)
                            continue;
                        if (dyn_ml_sqdist(xp, t->X_ord + j * cols, cols) <= eps2) {
                            best_cl = cl;
                            if (rep != UINT32_MAX || best_cl == 0)
                                break;
                        }
                    }
                } else {
                    if (sp + 2u <= 64u) {
                        stk[sp++] = node->right;
                        stk[sp++] = node->left;
                    }
                }
            }
            p->labels[t->orig[i]] = (best_cl == INT_MAX) ? -1 : best_cl;
        }
    }
}

static int dbscan_run_kdtree(dyn_dbscan_t* m, const double* X,
    size_t rows, size_t cols, int* labels)
{
    mlk_kdtree_t t;
    uint8_t *is_core = NULL, *node_has_core = NULL;
    uint32_t *parent = NULL, *leaf_rep = NULL;
    int *root_map = NULL, *ord_label = NULL;
    double eps2 = m->eps2;
    double eps2_hi = eps2 * (1.0 + 1e-12);
    double eps2_lo = eps2 * (1.0 - 1e-12);
    size_t i, nid;
    int cluster = 0;
    unsigned nw;

    if (mlk_kdtree_build(&t, X, rows, cols) != 0)
        return MLK_CL_E_NOMEM;

    is_core = (uint8_t*)calloc(rows, 1u);
    node_has_core = (uint8_t*)calloc(t.n_nodes, 1u);
    parent = (uint32_t*)malloc(rows * sizeof(uint32_t));
    leaf_rep = (uint32_t*)malloc(t.n_nodes * sizeof(uint32_t));
    root_map = (int*)malloc(rows * sizeof(int));
    ord_label = (int*)malloc(rows * sizeof(int));
    if (!is_core || !node_has_core || !parent || !leaf_rep || !root_map || !ord_label) {
        free(is_core);
        free(node_has_core);
        free(parent);
        free(leaf_rep);
        free(root_map);
        free(ord_label);
        mlk_kdtree_free(&t);
        return MLK_CL_E_NOMEM;
    }

    for (i = 0; i < rows; i++) {
        parent[i] = (uint32_t)i;
        root_map[i] = -1;
        ord_label[i] = -1;
        labels[i] = -1;
    }
    for (nid = 0; nid < t.n_nodes; nid++)
        leaf_rep[nid] = UINT32_MAX;

    /* Shortcut 1: Any leaf with diameter < eps and count >= min_pts -> all core! */
    for (nid = 0; nid < t.n_nodes; nid++) {
        const mlk_kdt_node_t* node = &t.nodes[nid];
        if (node->left == 0u && node->diag2 < eps2_lo
            && (size_t)(node->hi - node->lo) >= m->min_pts) {
            for (i = node->lo; i < node->hi; i++)
                is_core[i] = 1u;
        }
    }

    /* Step 1: Parallel core point detection with early exit at min_pts */
    nw = (rows >= 512u) ? mlk_par_plan(rows, 256u, 64u) : 1u;
    {
        dbscan_kdt_par_t p;
        p.t = &t;
        p.is_core = is_core;
        p.node_has_core = NULL;
        p.leaf_rep = NULL;
        p.ord_label = NULL;
        p.labels = labels;
        p.eps2 = eps2;
        p.min_pts = m->min_pts;
        p.mode = 0;
        mlk_par_run(nw, dbscan_kdt_worker, &p);
    }

    /* Propagate node_has_core bottom-up and pre-union tight leaves (diag2 < eps2) */
    for (nid = t.n_nodes; nid-- > 0u;) {
        const mlk_kdt_node_t* node = &t.nodes[nid];
        if (node->left == 0u) {
            uint32_t first_core = UINT32_MAX;
            int tight = (node->diag2 < eps2_lo);
            for (i = node->lo; i < node->hi; i++) {
                if (is_core[i]) {
                    if (first_core == UINT32_MAX)
                        first_core = (uint32_t)i;
                    else if (tight)
                        uf_union(parent, first_core, (uint32_t)i);
                }
            }
            if (first_core != UINT32_MAX) {
                node_has_core[nid] = 1u;
                if (tight)
                    leaf_rep[nid] = first_core;
            }
        } else {
            node_has_core[nid] = (uint8_t)(node_has_core[node->left] | node_has_core[node->right]);
        }
    }

    /* Step 2: Core connected components with tight-leaf skipping */
    {
        uint32_t stk[64];
        for (i = 0; i < rows; i++) {
            const double* xp;
            size_t sp = 0;
            if (!is_core[i])
                continue;
            xp = t.X_ord + i * cols;
            stk[sp++] = 0u;
            while (sp > 0u) {
                uint32_t cur = stk[--sp];
                const mlk_kdt_node_t* node;
                const double *bmin, *bmax;
                if (!node_has_core[cur])
                    continue;
                node = &t.nodes[cur];
                /* Only need to inspect nodes that contain indices > i (symmetry!) */
                if ((size_t)node->hi <= i + 1u)
                    continue;
                bmin = t.bbox + (size_t)cur * 2u * cols;
                bmax = bmin + cols;
                if (kdt_min_sqdist(xp, bmin, bmax, cols) > eps2_hi)
                    continue;
                if (node->left == 0u) {
                    uint32_t rep = leaf_rep[cur];
                    uint32_t ri = uf_find(parent, (uint32_t)i);
                    size_t j = ((size_t)node->lo > i + 1u) ? (size_t)node->lo : (i + 1u);
                    if (rep != UINT32_MAX) {
                        if (uf_find(parent, rep) == ri)
                            continue;
                        if (kdt_max_sqdist(xp, bmin, bmax, cols) < eps2_lo) {
                            uf_union(parent, ri, rep);
                            continue;
                        }
                        for (; j < node->hi; j++) {
                            if (!is_core[j])
                                continue;
                            if (dyn_ml_sqdist(xp, t.X_ord + j * cols, cols) <= eps2) {
                                uf_union(parent, ri, (uint32_t)j);
                                break;
                            }
                        }
                    } else {
                        for (; j < node->hi; j++) {
                            if (!is_core[j])
                                continue;
                            if (uf_find(parent, (uint32_t)j) == ri)
                                continue;
                            if (dyn_ml_sqdist(xp, t.X_ord + j * cols, cols) <= eps2) {
                                uf_union(parent, ri, (uint32_t)j);
                                ri = uf_find(parent, ri);
                            }
                        }
                    }
                } else {
                    if (sp + 2u <= 64u) {
                        stk[sp++] = node->right;
                        stk[sp++] = node->left;
                    }
                }
            }
        }
    }

    /* Step 3: Assign cluster IDs deterministically in original row order */
    {
        uint32_t* inv = (uint32_t*)malloc(rows * sizeof(uint32_t));
        if (!inv) {
            free(is_core);
            free(node_has_core);
            free(parent);
            free(leaf_rep);
            free(root_map);
            free(ord_label);
            mlk_kdtree_free(&t);
            return MLK_CL_E_NOMEM;
        }
        for (i = 0; i < rows; i++)
            inv[t.orig[i]] = (uint32_t)i;
        for (i = 0; i < rows; i++) {
            uint32_t oi = inv[i];
            if (!is_core[oi])
                continue;
            {
                uint32_t rt = uf_find(parent, oi);
                if (root_map[rt] == -1)
                    root_map[rt] = cluster++;
                labels[i] = root_map[rt];
                ord_label[oi] = root_map[rt];
            }
        }
        free(inv);
    }

    /* Step 4: Parallel border point assignment (min cluster ID among core neighbors) */
    if (cluster > 0) {
        dbscan_kdt_par_t p;
        p.t = &t;
        p.is_core = is_core;
        p.node_has_core = node_has_core;
        p.leaf_rep = leaf_rep;
        p.ord_label = ord_label;
        p.labels = labels;
        p.eps2 = eps2;
        p.min_pts = m->min_pts;
        p.mode = 1;
        mlk_par_run(nw, dbscan_kdt_worker, &p);
    }

    free(is_core);
    free(node_has_core);
    free(parent);
    free(leaf_rep);
    free(root_map);
    free(ord_label);
    mlk_kdtree_free(&t);
    return cluster;
}

typedef struct {
    const double* X_ord;
    const double* d0;
    const double* d1;
    const uint32_t* orig;
    uint8_t* is_core;
    // nw * rows
    uint32_t* uf_slab;
    const int* ord_label;
    int* labels;
    size_t rows, cols, min_pts;
    double eps;
    double eps2;
    // 0 = core, 1 = core UF edges, 2 = border
    int mode;
} dbscan_highd_par_t;

static void dbscan_highd_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    const dbscan_highd_par_t* p = (const dbscan_highd_par_t*)arg;
    size_t rows = p->rows, cols = p->cols;
    const double* X = p->X_ord;
    const double* d0 = p->d0;
    const double* d1 = p->d1;
    double eps_pad = p->eps * (1.0 + 1e-12);
    double eps2 = p->eps2;
    size_t min_pts = p->min_pts;
    size_t i;

    (void)bar;
    if (p->mode == 0) {
        size_t i0 = (rows * (size_t)worker) / (size_t)nworkers;
        size_t i1 = (rows * (size_t)(worker + 1u)) / (size_t)nworkers;
        size_t lo = i0, hi = i0;
        for (i = i0; i < i1; i++) {
            const double* xi = X + i * cols;
            double v0 = d0[i], v1 = d1[i];
            // itself
            size_t cnt = 1u;
            size_t j;
            const double* ptrs[4];
            size_t np = 0;

            while (lo > 0u && v0 - d0[lo - 1u] <= eps_pad)
                lo--;
            while (lo < i && v0 - d0[lo] > eps_pad)
                lo++;
            if (hi < i)
                hi = i;
            while (hi < rows && d0[hi] - v0 <= eps_pad)
                hi++;

            for (j = lo; j < hi && cnt < min_pts; j++) {
                if (j == i || fabs(d1[j] - v1) > eps_pad)
                    continue;
                ptrs[np++] = X + j * cols;
                if (np == 4u) {
                    double d4[4];
                    mlk_sqdist4(xi, ptrs[0], ptrs[1], ptrs[2], ptrs[3], cols, d4);
                    cnt += (size_t)((d4[0] <= eps2) + (d4[1] <= eps2)
                        + (d4[2] <= eps2) + (d4[3] <= eps2));
                    np = 0;
                }
            }
            for (j = 0; j < np && cnt < min_pts; j++)
                if (dyn_ml_sqdist(xi, ptrs[j], cols) <= eps2)
                    cnt++;
            if (cnt >= min_pts)
                p->is_core[i] = 1u;
        }
    } else if (p->mode == 1) {
        uint32_t* uf = p->uf_slab + (size_t)worker * rows;
        size_t k;
        for (k = 0; k < rows; k++)
            uf[k] = (uint32_t)k;
        /* Stripe i across workers for balanced triangular workload */
        for (i = (size_t)worker; i < rows; i += (size_t)nworkers) {
            const double* xi;
            double v0, v1;
            uint32_t ri;
            size_t j;
            const double* ptrs[4];
            uint32_t pidx[4];
            size_t np = 0;

            if (!p->is_core[i])
                continue;
            xi = X + i * cols;
            v0 = d0[i];
            v1 = d1[i];
            ri = uf_find(uf, (uint32_t)i);

            for (j = i + 1u; j < rows && d0[j] - v0 <= eps_pad; j++) {
                if (!p->is_core[j] || fabs(d1[j] - v1) > eps_pad)
                    continue;
                if (uf_find(uf, (uint32_t)j) == ri)
                    continue;
                ptrs[np] = X + j * cols;
                pidx[np] = (uint32_t)j;
                np++;
                if (np == 4u) {
                    double d4[4];
                    size_t r;
                    mlk_sqdist4(xi, ptrs[0], ptrs[1], ptrs[2], ptrs[3], cols, d4);
                    for (r = 0; r < 4u; r++) {
                        if (d4[r] <= eps2) {
                            uf_union(uf, ri, pidx[r]);
                            ri = uf_find(uf, ri);
                        }
                    }
                    np = 0;
                }
            }
            for (j = 0; j < np; j++) {
                if (uf_find(uf, pidx[j]) != ri && dyn_ml_sqdist(xi, ptrs[j], cols) <= eps2) {
                    uf_union(uf, ri, pidx[j]);
                    ri = uf_find(uf, ri);
                }
            }
        }
    } else {
        size_t i0 = (rows * (size_t)worker) / (size_t)nworkers;
        size_t i1 = (rows * (size_t)(worker + 1u)) / (size_t)nworkers;
        size_t lo = i0, hi = i0;
        for (i = i0; i < i1; i++) {
            const double* xi;
            double v0, v1;
            int best_cl = INT_MAX;
            size_t j;
            if (p->is_core[i])
                continue;
            xi = X + i * cols;
            v0 = d0[i];
            v1 = d1[i];
            while (lo > 0u && v0 - d0[lo - 1u] <= eps_pad)
                lo--;
            while (lo < i && v0 - d0[lo] > eps_pad)
                lo++;
            if (hi < i)
                hi = i;
            while (hi < rows && d0[hi] - v0 <= eps_pad)
                hi++;
            for (j = lo; j < hi && best_cl > 0; j++) {
                int cl;
                if (!p->is_core[j] || fabs(d1[j] - v1) > eps_pad)
                    continue;
                cl = p->ord_label[j];
                if (cl >= best_cl)
                    continue;
                if (dyn_ml_sqdist(xi, X + j * cols, cols) <= eps2)
                    best_cl = cl;
            }
            p->labels[p->orig[i]] = (best_cl == INT_MAX) ? -1 : best_cl;
        }
    }
}

static int dbscan_run_highd(dyn_dbscan_t* m, const double* X,
    size_t rows, size_t cols, int* labels)
{
    dyn_tree_kv_t* kv = NULL;
    double *X_ord = NULL, *d0 = NULL, *d1 = NULL;
    uint32_t *orig = NULL, *inv = NULL, *uf_slab = NULL;
    uint8_t* is_core = NULL;
    int *root_map = NULL, *ord_label = NULL;
    size_t i, p1_idx = 0;
    double max_d0 = -1.0;
    int cluster = 0;
    unsigned nw;

    nw = (rows >= 256u) ? mlk_par_plan(rows, 128u, 16u) : 1u;
    if (nw > 16u)
        nw = 16u;

    kv = (dyn_tree_kv_t*)malloc(rows * sizeof(*kv));
    X_ord = (double*)malloc(dyn_sat_mul3(rows, cols, sizeof(double)));
    d0 = (double*)malloc(rows * sizeof(double));
    d1 = (double*)malloc(rows * sizeof(double));
    orig = (uint32_t*)malloc(rows * sizeof(uint32_t));
    inv = (uint32_t*)malloc(rows * sizeof(uint32_t));
    uf_slab = (uint32_t*)malloc(dyn_sat_mul3((size_t)nw, rows, sizeof(uint32_t)));
    is_core = (uint8_t*)calloc(rows, 1u);
    root_map = (int*)malloc(rows * sizeof(int));
    ord_label = (int*)malloc(rows * sizeof(int));
    if (!kv || !X_ord || !d0 || !d1 || !orig || !inv || !uf_slab
        || !is_core || !root_map || !ord_label) {
        free(kv);
        free(X_ord);
        free(d0);
        free(d1);
        free(orig);
        free(inv);
        free(uf_slab);
        free(is_core);
        free(root_map);
        free(ord_label);
        return MLK_CL_E_NOMEM;
    }

    /* Two-pivot triangle inequality ordering: p0 = X[0], p1 = farthest from p0 */
    for (i = 0; i < rows; i++) {
        double dist = sqrt(dyn_ml_sqdist(X, X + i * cols, cols));
        kv[i].key = dist;
        kv[i].row = (uint32_t)i;
        kv[i].pad = 0u;
        if (dist > max_d0) {
            max_d0 = dist;
            p1_idx = i;
        }
    }
    if (dyn_ml_kv_radix(kv, rows) != 0)
        dyn_ml_kv_sort_r(kv, rows, 0u, 64u);

    {
        const double* piv1 = X + p1_idx * cols;
        for (i = 0; i < rows; i++) {
            uint32_t r = kv[i].row;
            orig[i] = r;
            inv[r] = (uint32_t)i;
            d0[i] = kv[i].key;
            memcpy(X_ord + i * cols, X + (size_t)r * cols, cols * sizeof(double));
            d1[i] = sqrt(dyn_ml_sqdist(piv1, X_ord + i * cols, cols));
            root_map[i] = -1;
            ord_label[i] = -1;
            labels[i] = -1;
        }
    }
    free(kv);
    kv = NULL;

    {
        dbscan_highd_par_t p;
        unsigned tw, nw_used;
        p.X_ord = X_ord;
        p.d0 = d0;
        p.d1 = d1;
        p.orig = orig;
        p.is_core = is_core;
        p.uf_slab = uf_slab;
        p.ord_label = ord_label;
        p.labels = labels;
        p.rows = rows;
        p.cols = cols;
        p.min_pts = m->min_pts;
        p.eps = m->eps;
        p.eps2 = m->eps2;

        p.mode = 0;
        mlk_par_run(nw, dbscan_highd_worker, &p);

        p.mode = 1;
        nw_used = mlk_par_run(nw, dbscan_highd_worker, &p);

        /* Merge worker-local Union-Find forests into uf_slab[0..rows-1] */
        for (tw = 1u; tw < nw_used; tw++) {
            uint32_t* ufw = uf_slab + (size_t)tw * rows;
            for (i = 0; i < rows; i++) {
                uint32_t r = uf_find(ufw, (uint32_t)i);
                if (r != (uint32_t)i)
                    uf_union(uf_slab, (uint32_t)i, r);
            }
        }

        for (i = 0; i < rows; i++) {
            uint32_t oi = inv[i];
            if (!is_core[oi])
                continue;
            {
                uint32_t rt = uf_find(uf_slab, oi);
                if (root_map[rt] == -1)
                    root_map[rt] = cluster++;
                labels[i] = root_map[rt];
                ord_label[oi] = root_map[rt];
            }
        }

        if (cluster > 0) {
            p.mode = 2;
            mlk_par_run(nw, dbscan_highd_worker, &p);
        }
    }

    free(X_ord);
    free(d0);
    free(d1);
    free(orig);
    free(inv);
    free(uf_slab);
    free(is_core);
    free(root_map);
    free(ord_label);
    return cluster;
}

int mlk_dbscan_run(dyn_dbscan_t* m, const double* X,
    size_t rows, size_t cols, int* labels)
{
    if (rows == 0)
        return 0;
    if (rows > (size_t)UINT32_MAX)
        return MLK_CL_E_NOMEM;
    if (cols <= MLK_KDT_MAX_DIM && rows >= 64u)
        return dbscan_run_kdtree(m, X, rows, cols, labels);
    return dbscan_run_highd(m, X, rows, cols, labels);
}

// Diagonal Gaussian Mixture Model: Fused Single-Pass Shifted Streaming EM
// (Eliminates O(rows * k) resp matrix, uses SIMD mlk_wsqdist & persistent par)

double dyn_gmm_logpdf(const dyn_gmm_t* m, const double* x, size_t c)
{
    const double* mu = m->mean + c * m->cols;
    const double* iv = m->inv_var + c * m->cols;
    return m->lognorm[c] - 0.5 * mlk_wsqdist(x, mu, iv, m->cols);
}

static void dyn_gmm_refresh(dyn_gmm_t* m)
{
    size_t c, j;
    for (c = 0; c < m->k; c++) {
        double ld = 0.0;
        for (j = 0; j < m->cols; j++) {
            double v = m->var[c * m->cols + j];
            if (!(v > 0.0))
                v = 1e-12;
            m->inv_var[c * m->cols + j] = 1.0 / v;
            ld += log(6.283185307179586476925286766559 * v);
        }
        m->lognorm[c] = log(m->weight[c]) - 0.5 * ld;
    }
}

typedef struct {
    const dyn_gmm_t* m;
    const double* X;
    double* resp;
    double* ll_part;
    size_t rows;
} gmm_estep_par_t;

static void gmm_estep_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    const gmm_estep_par_t* p = (const gmm_estep_par_t*)arg;
    const dyn_gmm_t* m = p->m;
    const double* X = p->X;
    double* resp = p->resp;
    size_t cols = m->cols, k = m->k;
    size_t i0 = (p->rows * (size_t)worker) / (size_t)nworkers;
    size_t i1 = (p->rows * (size_t)(worker + 1u)) / (size_t)nworkers;
    double total = 0.0;
    size_t i, c;

    (void)bar;
    for (i = i0; i < i1; i++) {
        const double* xi = X + i * cols;
        double* ri = resp + i * k;
        double best = -HUGE_VAL, sum = 0.0, inv_sum;
        for (c = 0; c < k; c++) {
            double lp = dyn_gmm_logpdf(m, xi, c);
            ri[c] = lp;
            if (lp > best)
                best = lp;
        }
        for (c = 0; c < k; c++) {
            ri[c] = exp(ri[c] - best);
            sum += ri[c];
        }
        inv_sum = 1.0 / sum;
        for (c = 0; c < k; c++)
            ri[c] *= inv_sum;
        total += best + log(sum);
    }
    p->ll_part[worker] = total;
}

double dyn_gmm_estep(const dyn_gmm_t* m, const double* X, size_t rows,
    double* resp)
{
    double ll_part[64];
    unsigned nw = (rows * m->k * m->cols >= 65536u && rows >= 256u)
        ? mlk_par_plan(rows, 256u, 64u)
        : 1u;
    gmm_estep_par_t p;
    double total = 0.0;
    unsigned tw;

    if (nw > 64u)
        nw = 64u;
    p.m = m;
    p.X = X;
    p.resp = resp;
    p.ll_part = ll_part;
    p.rows = rows;
    nw = mlk_par_run(nw, gmm_estep_worker, &p);
    for (tw = 0u; tw < nw; tw++)
        total += ll_part[tw];
    return total;
}

typedef struct {
    dyn_gmm_t* m;
    const double* X;
    // nw * k * cols
    double* sum1_slab;
    // nw * k * cols
    double* sum2_slab;
    // nw * k
    double* nk_slab;
    // nw * k
    double* rrow_slab;
    double ll_part[64];
    size_t rows, cols, k;
    int (*poll)(void*);
    void* ud;
    double prev;
    double final_ll;
    int stop;
    int interrupted;
} gmm_em_par_t;

static void gmm_em_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    gmm_em_par_t* s = (gmm_em_par_t*)arg;
    dyn_gmm_t* m = s->m;
    const double* X = s->X;
    size_t rows = s->rows, cols = s->cols, k = s->k;
    size_t kc = k * cols;
    size_t i0 = (rows * (size_t)worker) / (size_t)nworkers;
    size_t i1 = (rows * (size_t)(worker + 1u)) / (size_t)nworkers;
    double* sum1_w = s->sum1_slab + (size_t)worker * kc;
    double* sum2_w = s->sum2_slab + (size_t)worker * kc;
    double* nk_w = s->nk_slab + (size_t)worker * k;
    double* rrow = s->rrow_slab + (size_t)worker * k;
    size_t it, i, c, j;

    if (worker == 0u && s->poll(s->ud)) {
        s->interrupted = 1;
        s->stop = 1;
    }
    mlk_par_barrier(bar);
    if (s->stop)
        return;

    for (it = 0; it < m->max_iter; it++) {
        const double* mean = m->mean;
        const double* iv = m->inv_var;
        const double* lnorm = m->lognorm;
        double ll_w = 0.0;

        memset(sum1_w, 0, kc * sizeof(double));
        memset(sum2_w, 0, kc * sizeof(double));
        memset(nk_w, 0, k * sizeof(double));

        /* Single-pass fused E+M centered on previous-iteration component mean */
        for (i = i0; i < i1; i++) {
            const double* xi = X + i * cols;
            double best = -HUGE_VAL, sum = 0.0, inv_sum;
            for (c = 0; c < k; c++) {
                double lp = lnorm[c] - 0.5 * mlk_wsqdist(xi, mean + c * cols, iv + c * cols, cols);
                rrow[c] = lp;
                if (lp > best)
                    best = lp;
            }
            for (c = 0; c < k; c++) {
                rrow[c] = exp(rrow[c] - best);
                sum += rrow[c];
            }
            ll_w += best + log(sum);
            inv_sum = 1.0 / sum;
            for (c = 0; c < k; c++) {
                double r = rrow[c] * inv_sum;
                nk_w[c] += r;
                if (r > 1e-300) {
                    const double* mc = mean + c * cols;
                    double* s1 = sum1_w + c * cols;
                    double* s2 = sum2_w + c * cols;
                    for (j = 0; j < cols; j++) {
                        double d = xi[j] - mc[j];
                        double rd = r * d;
                        s1[j] += rd;
                        s2[j] += rd * d;
                    }
                }
            }
        }
        s->ll_part[worker] = ll_w;
        mlk_par_barrier(bar);

        if (worker == 0u) {
            double* s1_0 = s->sum1_slab;
            double* s2_0 = s->sum2_slab;
            double* nk_0 = s->nk_slab;
            double ll = s->ll_part[0];
            unsigned tw;

            for (tw = 1u; tw < nworkers; tw++) {
                ll += s->ll_part[tw];
                dyn_ml_axpy(s1_0, 1.0, s->sum1_slab + (size_t)tw * kc, kc);
                dyn_ml_axpy(s2_0, 1.0, s->sum2_slab + (size_t)tw * kc, kc);
                for (c = 0; c < k; c++)
                    nk_0[c] += s->nk_slab[(size_t)tw * k + c];
            }

            for (c = 0; c < k; c++) {
                if (nk_0[c] <= 1e-300) {
                    m->weight[c] = 1e-300;
                    continue;
                }
                {
                    double inv_nk = 1.0 / nk_0[c];
                    double* mc = m->mean + c * cols;
                    double* vc = m->var + c * cols;
                    const double* s1 = s1_0 + c * cols;
                    const double* s2 = s2_0 + c * cols;
                    for (j = 0; j < cols; j++) {
                        double delta = s1[j] * inv_nk;
                        double v = s2[j] * inv_nk - delta * delta;
                        mc[j] += delta;
                        if (v < 0.0)
                            v = 0.0;
                        vc[j] = v + m->reg;
                    }
                    m->weight[c] = nk_0[c] / (double)rows;
                }
            }
            dyn_gmm_refresh(m);
            m->n_iter = it + 1u;
            if (it > 0u && fabs(ll - s->prev) < m->tol * fabs(ll != 0.0 ? ll : 1.0)) {
                s->stop = 1;
            } else if (it + 1u < m->max_iter && s->poll(s->ud)) {
                s->interrupted = 1;
                s->stop = 1;
            }
            s->prev = ll;
        }
        mlk_par_barrier(bar);
        if (s->stop)
            break;
    }

    if (s->interrupted)
        return;

    /* Final exact log-likelihood pass (zero resp buffer needed) */
    {
        const double* mean = m->mean;
        const double* iv = m->inv_var;
        const double* lnorm = m->lognorm;
        double ll_w = 0.0;
        for (i = i0; i < i1; i++) {
            const double* xi = X + i * cols;
            double best = -HUGE_VAL, sum = 0.0;
            for (c = 0; c < k; c++) {
                double lp = lnorm[c] - 0.5 * mlk_wsqdist(xi, mean + c * cols, iv + c * cols, cols);
                rrow[c] = lp;
                if (lp > best)
                    best = lp;
            }
            for (c = 0; c < k; c++)
                sum += exp(rrow[c] - best);
            ll_w += best + log(sum);
        }
        s->ll_part[worker] = ll_w;
    }
    mlk_par_barrier(bar);
    if (worker == 0u) {
        double tot = 0.0;
        unsigned tw;
        for (tw = 0u; tw < nworkers; tw++)
            tot += s->ll_part[tw];
        s->final_ll = tot;
    }
}

int mlk_gmm_learn(dyn_gmm_t* m, const double* X,
    size_t rows, size_t cols, int (*poll)(void*), void* ud)
{
    double *weight = NULL, *mean = NULL, *var = NULL;
    double *inv_var = NULL, *lognorm = NULL, *nearest = NULL;
    double *sum1_slab = NULL, *sum2_slab = NULL, *nk_slab = NULL, *rrow_slab = NULL;
    int* labels = NULL;
    size_t k = m->k, i, c, j;
    uint64_t rng = m->seed;
    unsigned nw;
    int rc = MLK_CL_E_NOMEM;

    if (rows < k)
        return MLK_CL_E_FEW_ROWS;
    if (rows > (SIZE_MAX / sizeof(double)) / k)
        return MLK_CL_E_TOO_BIG;

    nw = (rows * k * cols >= 524288u && rows >= 512u)
        ? mlk_par_plan(rows, 512u, 64u)
        : 1u;
    if (nw > 64u)
        nw = 64u;
    while (nw > 1u && dyn_sat_mul3((size_t)nw, dyn_sat_mul(k, cols), 2u * sizeof(double)) > ((size_t)16u << 20))
        nw /= 2u;

    weight = (double*)malloc(k * sizeof(double));
    mean = (double*)malloc(dyn_sat_mul3(k, cols, sizeof(double)));
    var = (double*)malloc(dyn_sat_mul3(k, cols, sizeof(double)));
    inv_var = (double*)malloc(dyn_sat_mul3(k, cols, sizeof(double)));
    lognorm = (double*)malloc(k * sizeof(double));
    nearest = (double*)malloc(rows * sizeof(double));
    labels = (int*)malloc(rows * sizeof(int));
    sum1_slab = (double*)malloc(dyn_sat_mul3((size_t)nw, dyn_sat_mul(k, cols), sizeof(double)));
    sum2_slab = (double*)malloc(dyn_sat_mul3((size_t)nw, dyn_sat_mul(k, cols), sizeof(double)));
    nk_slab = (double*)malloc(dyn_sat_mul3((size_t)nw, k, sizeof(double)));
    rrow_slab = (double*)malloc(dyn_sat_mul3((size_t)nw, k, sizeof(double)));
    if (!weight || !mean || !var || !inv_var || !lognorm || !nearest || !labels
        || !sum1_slab || !sum2_slab || !nk_slab || !rrow_slab)
        goto done;

    dyn_km_plusplus(X, rows, cols, k, mean, nearest, &rng);
    free(nearest);
    nearest = NULL;
    dyn_km_assign(X, rows, cols, mean, k, labels, NULL);

    m->cols = cols;
    m->weight = weight;
    m->mean = mean;
    m->var = var;
    m->inv_var = inv_var;
    m->lognorm = lognorm;
    memset(weight, 0, k * sizeof(double));
    memset(var, 0, k * cols * sizeof(double));
    for (i = 0; i < rows; i++) {
        size_t lb = (size_t)labels[i];
        const double* xi = X + i * cols;
        const double* ml = mean + lb * cols;
        double* vl = var + lb * cols;
        weight[lb] += 1.0;
        for (j = 0; j < cols; j++) {
            double d = xi[j] - ml[j];
            vl[j] += d * d;
        }
    }
    free(labels);
    labels = NULL;
    for (c = 0; c < k; c++) {
        double cnt = weight[c];
        for (j = 0; j < cols; j++)
            var[c * cols + j] = (cnt > 0.0 ? var[c * cols + j] / cnt : 1.0) + m->reg;
        weight[c] = (cnt > 0.0 ? cnt : 1.0) / (double)rows;
    }
    dyn_gmm_refresh(m);

    {
        gmm_em_par_t s;
        memset(&s, 0, sizeof(s));
        s.m = m;
        s.X = X;
        s.sum1_slab = sum1_slab;
        s.sum2_slab = sum2_slab;
        s.nk_slab = nk_slab;
        s.rrow_slab = rrow_slab;
        s.rows = rows;
        s.cols = cols;
        s.k = k;
        s.poll = poll;
        s.ud = ud;
        s.prev = -HUGE_VAL;

        mlk_par_run(nw, gmm_em_worker, &s);
        if (s.interrupted) {
            rc = MLK_CL_E_INTR;
            goto done;
        }
        m->loglik = s.final_ll;
    }

    m->fitted = 1;
    weight = NULL;
    mean = NULL;
    var = NULL;
    inv_var = NULL;
    lognorm = NULL;
    rc = MLK_CL_OK;
done:
    if (rc != 0) {
        free(weight);
        free(mean);
        free(var);
        free(inv_var);
        free(lognorm);
        m->weight = NULL;
        m->mean = NULL;
        m->var = NULL;
        m->inv_var = NULL;
        m->lognorm = NULL;
    }
    free(nearest);
    free(labels);
    free(sum1_slab);
    free(sum2_slab);
    free(nk_slab);
    free(rrow_slab);
    return rc;
}
