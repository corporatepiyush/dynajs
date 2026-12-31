#include "mlk.h"

void dyn_boost_leaf_newton(dyn_tree_t* t, const double* X, size_t cols,
    const double* grad, const double* hess,
    const double* w, const uint32_t* rows_in,
    size_t n, double scale, double* num,
    double* den)
{
    size_t i;
    if (t->n_nodes == 0)
        return;
    memset(num, 0, t->n_nodes * sizeof(double));
    memset(den, 0, t->n_nodes * sizeof(double));
    if (w) {
        for (i = 0; i < n; i++) {
            uint32_t row = rows_in[i];
            uint32_t leaf = dyn_tree_leaf_index(t, X + (size_t)row * cols, cols);
            double wi = w[row];
            num[leaf] += wi * grad[row];
            den[leaf] += wi * hess[row];
        }
    } else {
        for (i = 0; i < n; i++) {
            uint32_t row = rows_in[i];
            uint32_t leaf = dyn_tree_leaf_index(t, X + (size_t)row * cols, cols);
            num[leaf] += grad[row];
            den[leaf] += hess[row];
        }
    }
    for (i = 0; i < t->n_nodes; i++) {
        if (t->node[i].feature >= 0)
            continue;
        t->node[i].value = (den[i] > 1e-12) ? scale * num[i] / den[i] : 0.0;
    }
}

void dyn_boost_init_base(int classifier, size_t n_out, const double* y,
    size_t rows, const double* classes,
    const double* w, double* raw_base, double* pred)
{
    size_t i, k;
    double wtot = 0.0;
    if (w) {
        for (i = 0; i < rows; i++)
            wtot += w[i];
    } else {
        wtot = (double)rows;
    }
    if (wtot <= 0.0)
        wtot = 1.0;

    if (!classifier) {
        double s0 = 0.0, s1 = 0.0, s2 = 0.0, s3 = 0.0;
        if (w) {
            s0 = dyn_ml_dot(w, y, rows);
        } else {
            for (i = 0; i + 4u <= rows; i += 4u) {
                s0 += y[i];
                s1 += y[i + 1u];
                s2 += y[i + 2u];
                s3 += y[i + 3u];
            }
            for (; i < rows; i++)
                s0 += y[i];
        }
        raw_base[0] = ((s0 + s1) + (s2 + s3)) / wtot;
        for (i = 0; i < rows; i++)
            pred[i] = raw_base[0];
    } else if (n_out == 1) {
        double pos0 = 0.0, pos1 = 0.0, pos2 = 0.0, pos3 = 0.0, p;
        double cls1 = classes[1];
        if (w) {
            for (i = 0; i + 4u <= rows; i += 4u) {
                pos0 += (y[i] == cls1) ? w[i] : 0.0;
                pos1 += (y[i + 1u] == cls1) ? w[i + 1u] : 0.0;
                pos2 += (y[i + 2u] == cls1) ? w[i + 2u] : 0.0;
                pos3 += (y[i + 3u] == cls1) ? w[i + 3u] : 0.0;
            }
            for (; i < rows; i++)
                pos0 += (y[i] == cls1) ? w[i] : 0.0;
        } else {
            for (i = 0; i + 4u <= rows; i += 4u) {
                pos0 += (y[i] == cls1) ? 1.0 : 0.0;
                pos1 += (y[i + 1u] == cls1) ? 1.0 : 0.0;
                pos2 += (y[i + 2u] == cls1) ? 1.0 : 0.0;
                pos3 += (y[i + 3u] == cls1) ? 1.0 : 0.0;
            }
            for (; i < rows; i++)
                pos0 += (y[i] == cls1) ? 1.0 : 0.0;
        }
        p = ((pos0 + pos1) + (pos2 + pos3)) / wtot;
        if (p < 1e-9)
            p = 1e-9;
        if (p > 1.0 - 1e-9)
            p = 1.0 - 1e-9;
        raw_base[0] = log(p / (1.0 - p));
        for (i = 0; i < rows; i++)
            pred[i] = raw_base[0];
    } else {
        for (k = 0; k < n_out; k++) {
            double c0 = 0.0, c1 = 0.0, c2 = 0.0, c3 = 0.0, p;
            double clsk = classes[k];
            if (w) {
                for (i = 0; i + 4u <= rows; i += 4u) {
                    c0 += (y[i] == clsk) ? w[i] : 0.0;
                    c1 += (y[i + 1u] == clsk) ? w[i + 1u] : 0.0;
                    c2 += (y[i + 2u] == clsk) ? w[i + 2u] : 0.0;
                    c3 += (y[i + 3u] == clsk) ? w[i + 3u] : 0.0;
                }
                for (; i < rows; i++)
                    c0 += (y[i] == clsk) ? w[i] : 0.0;
            } else {
                for (i = 0; i + 4u <= rows; i += 4u) {
                    c0 += (y[i] == clsk) ? 1.0 : 0.0;
                    c1 += (y[i + 1u] == clsk) ? 1.0 : 0.0;
                    c2 += (y[i + 2u] == clsk) ? 1.0 : 0.0;
                    c3 += (y[i + 3u] == clsk) ? 1.0 : 0.0;
                }
                for (; i < rows; i++)
                    c0 += (y[i] == clsk) ? 1.0 : 0.0;
            }
            p = ((c0 + c1) + (c2 + c3)) / wtot;
            if (p < 1e-9)
                p = 1e-9;
            raw_base[k] = log(p);
        }
        for (i = 0; i < rows; i++)
            for (k = 0; k < n_out; k++)
                pred[i * n_out + k] = raw_base[k];
    }
}

typedef struct {
    int classifier;
    size_t n_out, k, rows;
    const double* pred;
    const double* y;
    const double* classes;
    const double* w;
    double* g;
    double* h;
} xgb_gh_par_t;

static void xgb_gh_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    const xgb_gh_par_t* p = (const xgb_gh_par_t*)arg;
    size_t i0 = (p->rows * (size_t)worker) / (size_t)nworkers;
    size_t i1 = (p->rows * (size_t)(worker + 1u)) / (size_t)nworkers;
    const double *pred = p->pred, *y = p->y, *classes = p->classes, *w = p->w;
    double *g = p->g, *h = p->h;
    size_t i, j, n_out = p->n_out, k = p->k;

    (void)bar;
    if (!p->classifier) {
        if (w) {
            for (i = i0; i < i1; i++) {
                double wi = w[i];
                g[i] = (pred[i] - y[i]) * wi;
                h[i] = wi;
            }
        } else {
            for (i = i0; i < i1; i++) {
                g[i] = pred[i] - y[i];
                h[i] = 1.0;
            }
        }
    } else if (n_out == 1u) {
        double cls1 = classes[1];
        for (i = i0; i < i1; i++) {
            double pr = 1.0 / (1.0 + exp(-pred[i]));
            double t = (y[i] == cls1) ? 1.0 : 0.0;
            double hv = pr * (1.0 - pr);
            if (hv < 1e-16)
                hv = 1e-16;
            if (w) {
                double wi = w[i];
                g[i] = (pr - t) * wi;
                h[i] = hv * wi;
            } else {
                g[i] = pr - t;
                h[i] = hv;
            }
        }
    } else {
        double clsk = classes[k];
        for (i = i0; i < i1; i++) {
            const double* f = pred + i * n_out;
            double mx = f[0], s = 0.0, ek = 0.0, pr, hv;
            for (j = 1u; j < n_out; j++)
                if (f[j] > mx)
                    mx = f[j];
            for (j = 0; j < n_out; j++) {
                double e = exp(f[j] - mx);
                if (j == k)
                    ek = e;
                s += e;
            }
            pr = ek / s;
            hv = 2.0 * pr * (1.0 - pr);
            if (hv < 1e-16)
                hv = 1e-16;
            if (w) {
                double wi = w[i];
                g[i] = (pr - ((y[i] == clsk) ? 1.0 : 0.0)) * wi;
                h[i] = hv * wi;
            } else {
                g[i] = pr - ((y[i] == clsk) ? 1.0 : 0.0);
                h[i] = hv;
            }
        }
    }
}

void dyn_xgb_grad_hess(int classifier, size_t n_out, size_t k,
    const double* pred, const double* y,
    const double* classes, const double* w,
    size_t rows, double* g, double* h)
{
    xgb_gh_par_t p;
    unsigned nw = (rows * (classifier ? (n_out > 1u ? n_out * 4u : 4u) : 1u) >= 32768u && rows >= 1024u)
        ? mlk_par_plan(rows, 1024u, 0u)
        : 1u;
    p.classifier = classifier;
    p.n_out = n_out;
    p.k = k;
    p.rows = rows;
    p.pred = pred;
    p.y = y;
    p.classes = classes;
    p.w = w;
    p.g = g;
    p.h = h;
    mlk_par_run(nw, xgb_gh_worker, &p);
}

double dyn_xgb_val_loss(int classifier, size_t n_out, const double* pred,
    const double* y, const double* classes,
    const uint8_t* isval, size_t rows)
{
    size_t i, k, nv = 0;
    double acc = 0.0;

    for (i = 0; i < rows; i++) {
        if (!isval[i])
            continue;
        nv++;
        if (!classifier) {
            double d = pred[i] - y[i];
            acc += d * d;
        } else if (n_out == 1) {
            double p = 1.0 / (1.0 + exp(-pred[i]));
            double t = (y[i] == classes[1]) ? 1.0 : 0.0;
            if (p < 1e-15)
                p = 1e-15;
            if (p > 1.0 - 1e-15)
                p = 1.0 - 1e-15;
            acc += t ? -log(p) : -log(1.0 - p);
        } else {
            const double* f = pred + i * n_out;
            double mx = f[0], s = 0.0, own = 0.0;
            for (k = 1; k < n_out; k++)
                if (f[k] > mx)
                    mx = f[k];
            for (k = 0; k < n_out; k++)
                s += exp(f[k] - mx);
            for (k = 0; k < n_out; k++)
                if (y[i] == classes[k])
                    own = f[k] - mx;
            acc += -(own - log(s));
        }
    }
    return nv ? acc / (double)nv : 0.0;
}
