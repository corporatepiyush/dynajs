#include "ml-internal.h"
#include "core/dyn-sat.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_ML)

#define DYN_LOGREG_LR 0.1
#define DYN_LOGREG_ITERS 3000

static inline double dyn_sigmoid(double z)
{
    if (z >= 0.0) {
        double e = exp(-z);
        return 1.0 / (1.0 + e);
    } else {
        double e = exp(z);
        return e / (1.0 + e);
    }
}

static const char* const ml_logreg_keys[] = { "learningRate", "tol", "l1",
    "l2", "maxIter", "C", "penalty",
    "classWeight" };

JSValue dyn_logreg_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    dyn_logreg_t* m;

    double lr = DYN_LOGREG_LR, tol = 1e-4, l1 = 0.0, l2 = 0.0, C = 1.0;
    size_t max_iter = DYN_LOGREG_ITERS;
    int balanced = 0, have_C = 0;
    const char* penalty = NULL;

    if (argc > 0 && JS_IsObject(argv[0])) {
        JSValueConst o = argv[0];
        JSValue v;
        if (dyn_opts_strict(ctx, o, ml_logreg_keys, 8))
            return JS_EXCEPTION;
        if (dyn_opt_double(ctx, o, "learningRate", &lr, 1e-12, 1e12) || dyn_opt_double(ctx, o, "tol", &tol, 0.0, 1e12) || dyn_opt_double(ctx, o, "l1", &l1, 0.0, 1e12) || dyn_opt_double(ctx, o, "l2", &l2, 0.0, 1e12) || dyn_opt_size(ctx, o, "maxIter", &max_iter, 1))
            return JS_EXCEPTION;
        v = JS_GetPropertyStr(ctx, o, "C");
        if (JS_IsException(v))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(v)) {
            if (JS_ToFloat64(ctx, &C, v)) {
                JS_FreeValue(ctx, v);
                return JS_EXCEPTION;
            }
            if (!(C >= 1e-12 && C <= 1e12)) {
                JS_FreeValue(ctx, v);
                JS_ThrowRangeError(ctx, "dyna:ml %s must be in [%g, %g]", "C",
                    1e-12, 1e12);
                return JS_EXCEPTION;
            }
            have_C = 1;
        }
        JS_FreeValue(ctx, v);
        v = JS_GetPropertyStr(ctx, o, "penalty");
        if (JS_IsException(v))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(v)) {
            penalty = dyn_nat_cstring_nonul(ctx, v, "penalty");
            if (!penalty) {
                JS_FreeValue(ctx, v);
                return JS_EXCEPTION;
            }
        }
        JS_FreeValue(ctx, v);
        v = JS_GetPropertyStr(ctx, o, "classWeight");
        if (JS_IsException(v)) {
            if (penalty)
                JS_FreeCString(ctx, penalty);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
            const char* cwname = dyn_nat_cstring_nonul(ctx, v, "classWeight");
            JS_FreeValue(ctx, v);
            if (!cwname) {
                if (penalty)
                    JS_FreeCString(ctx, penalty);
                return JS_EXCEPTION;
            }
            if (!strcmp(cwname, "balanced"))
                balanced = 1;
            else {
                JS_ThrowTypeError(ctx,
                    "ml.LogisticRegression: classWeight must be \"balanced\" or absent");
                JS_FreeCString(ctx, cwname);
                if (penalty)
                    JS_FreeCString(ctx, penalty);
                return JS_EXCEPTION;
            }
            JS_FreeCString(ctx, cwname);
        } else {
            JS_FreeValue(ctx, v);
        }
    } else if (argc > 0 && !JS_IsUndefined(argv[0])) {
        return JS_ThrowTypeError(ctx, "ml.LogisticRegression: expected an options object");
    }
    if (max_iter > DYN_ML_MAX_ITERS) {
        if (penalty)
            JS_FreeCString(ctx, penalty);
        return JS_ThrowRangeError(ctx, "ml.LogisticRegression: maxIter must be at most %u",
            (unsigned)DYN_ML_MAX_ITERS);
    }
    if (penalty) {
        if (!strcmp(penalty, "l2"))
            l2 = have_C ? 1.0 / C : 1.0;
        else if (!strcmp(penalty, "l1"))
            l1 = have_C ? 1.0 / C : 1.0;
        else if (!strcmp(penalty, "elasticnet")) {
            l1 = l2 = (have_C ? 1.0 / C : 1.0) * 0.5;
        } else if (strcmp(penalty, "none") != 0) {
            JS_ThrowTypeError(ctx, "ml.LogisticRegression: penalty must be \"l1\", \"l2\", "
                                   "\"elasticnet\" or \"none\"");
            JS_FreeCString(ctx, penalty);
            return JS_EXCEPTION;
        }
        JS_FreeCString(ctx, penalty);
    }

    m = (dyn_logreg_t*)calloc(1, sizeof(*m));
    if (!m)
        return JS_ThrowOutOfMemory(ctx);
    m->lr = lr;
    m->max_iter = max_iter;
    m->tol = tol;
    m->l1 = l1;
    m->l2 = l2;
    m->C = C;
    m->have_C = have_C;
    m->balanced = balanced;
    return dyn_res_wrap(ctx, new_target, dyn_logreg_class_id, m, dyn_logreg_dispose);
}

static size_t logreg_find_class(const double* classes, size_t n_classes, double yv)
{
    size_t lo = 0, hi = n_classes;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        if (classes[mid] < yv)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo < n_classes ? lo : 0u;
}

typedef struct {
    const double* X;
    const dyn_csr_t* S;
    const uint8_t* rowlab;
    const double* roww;
    double* w;
    double* b;
    // nworkers * n_out * cols
    double* gw_slab;
    // nworkers * n_out
    double* gb_slab;
    size_t rows;
    size_t cols;
    size_t n_out;
    size_t max_iter;
    double wsum;
    double lr;
    double tol;
    double l1p;
    double l2p;
    size_t n_iter;
    int converged;
    int cancelled;
    int stop;
} logreg_gd_par_t;

static void logreg_gd_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    logreg_gd_par_t* s = (logreg_gd_par_t*)arg;
    const double* X = s->X;
    const dyn_csr_t* S = s->S;
    const uint8_t* rowlab = s->rowlab;
    const double* roww = s->roww;
    size_t rows = s->rows;
    size_t cols = s->cols;
    size_t n_out = s->n_out;
    size_t gsize = n_out * cols;
    size_t i0 = (rows * (size_t)worker) / (size_t)nworkers;
    size_t i1 = (rows * (size_t)(worker + 1u)) / (size_t)nworkers;
    double* gw_t = s->gw_slab + (size_t)worker * gsize;
    double* gb_t = s->gb_slab + (size_t)worker * n_out;
    double p_buf[256];
    double z4_buf[4 * 256];
    size_t it;

    if (worker == 0u && dyn_fiber_cancel_state() > 0) {
        s->cancelled = 1;
        s->stop = 1;
    }
    mlk_par_barrier(bar);
    if (s->stop)
        return;

    for (it = 0; it < s->max_iter; it++) {
        const double* w = s->w;
        const double* b = s->b;
        size_t i, k;

        memset(gw_t, 0, gsize * sizeof(double));
        memset(gb_t, 0, n_out * sizeof(double));

        if (S) {
            for (i = i0; i < i1; i++) {
                const double* sv = S->val + S->ptr[i];
                const uint32_t* sc = S->col + S->ptr[i];
                size_t nz = S->ptr[i + 1u] - S->ptr[i];
                size_t label = rowlab[i];
                double weight = roww ? roww[i] : 1.0;
                if (n_out == 1u) {
                    double z = b[0] + dyn_csr_dot(sv, sc, nz, w);
                    double err = (dyn_sigmoid(z) - (label == 1u ? 1.0 : 0.0)) * weight;
                    dyn_csr_axpy(gw_t, err, sv, sc, nz);
                    gb_t[0] += err;
                } else {
                    double mx = 0.0, sum = 0.0;
                    for (k = 0; k < n_out; k++) {
                        p_buf[k] = b[k] + dyn_csr_dot(sv, sc, nz, w + k * cols);
                        if (k == 0u || p_buf[k] > mx)
                            mx = p_buf[k];
                    }
                    for (k = 0; k < n_out; k++) {
                        p_buf[k] = exp(p_buf[k] - mx);
                        sum += p_buf[k];
                    }
                    {
                        double inv_sum = 1.0 / sum;
                        for (k = 0; k < n_out; k++) {
                            double err = (p_buf[k] * inv_sum - (k == label ? 1.0 : 0.0)) * weight;
                            dyn_csr_axpy(gw_t + k * cols, err, sv, sc, nz);
                            gb_t[k] += err;
                        }
                    }
                }
            }
        } else if (n_out == 1u) {
            double b0 = b[0];
            double gb0 = 0.0;
            i = i0;
            for (; i + 4u <= i1; i += 4u) {
                const double* x0 = X + i * cols;
                const double* x1 = x0 + cols;
                const double* x2 = x1 + cols;
                const double* x3 = x2 + cols;
                double d4[4];
                double e0, e1, e2, e3;
                mlk_dot4(x0, x1, x2, x3, w, cols, d4);
                e0 = dyn_sigmoid(b0 + d4[0]) - (rowlab[i] == 1u ? 1.0 : 0.0);
                e1 = dyn_sigmoid(b0 + d4[1]) - (rowlab[i + 1u] == 1u ? 1.0 : 0.0);
                e2 = dyn_sigmoid(b0 + d4[2]) - (rowlab[i + 2u] == 1u ? 1.0 : 0.0);
                e3 = dyn_sigmoid(b0 + d4[3]) - (rowlab[i + 3u] == 1u ? 1.0 : 0.0);
                if (roww) {
                    e0 *= roww[i];
                    e1 *= roww[i + 1u];
                    e2 *= roww[i + 2u];
                    e3 *= roww[i + 3u];
                }
                mlk_axpy4(gw_t, e0, x0, e1, x1, e2, x2, e3, x3, cols);
                gb0 += (e0 + e1) + (e2 + e3);
            }
            for (; i < i1; i++) {
                const double* xi = X + i * cols;
                double weight = roww ? roww[i] : 1.0;
                double z = b0 + dyn_ml_dot(w, xi, cols);
                double err = (dyn_sigmoid(z) - (rowlab[i] == 1u ? 1.0 : 0.0)) * weight;
                dyn_ml_axpy(gw_t, err, xi, cols);
                gb0 += err;
            }
            gb_t[0] = gb0;
        } else {
            i = i0;
            for (; i + 4u <= i1; i += 4u) {
                const double* x0 = X + i * cols;
                const double* x1 = x0 + cols;
                const double* x2 = x1 + cols;
                const double* x3 = x2 + cols;
                size_t r;
                for (k = 0; k < n_out; k++) {
                    double d4[4];
                    double bk = b[k];
                    mlk_dot4(x0, x1, x2, x3, w + k * cols, cols, d4);
                    z4_buf[k] = bk + d4[0];
                    z4_buf[n_out + k] = bk + d4[1];
                    z4_buf[2u * n_out + k] = bk + d4[2];
                    z4_buf[3u * n_out + k] = bk + d4[3];
                }
                for (r = 0; r < 4u; r++) {
                    double* zr = z4_buf + r * n_out;
                    double mx = zr[0], sum = 0.0, inv_sum;
                    size_t lab = rowlab[i + r];
                    double wt = roww ? roww[i + r] : 1.0;
                    for (k = 1u; k < n_out; k++)
                        if (zr[k] > mx)
                            mx = zr[k];
                    for (k = 0; k < n_out; k++) {
                        zr[k] = exp(zr[k] - mx);
                        sum += zr[k];
                    }
                    inv_sum = 1.0 / sum;
                    for (k = 0; k < n_out; k++) {
                        double err = (zr[k] * inv_sum - (k == lab ? 1.0 : 0.0)) * wt;
                        zr[k] = err;
                        gb_t[k] += err;
                    }
                }
                for (k = 0; k < n_out; k++) {
                    mlk_axpy4(gw_t + k * cols,
                        z4_buf[k], x0,
                        z4_buf[n_out + k], x1,
                        z4_buf[2u * n_out + k], x2,
                        z4_buf[3u * n_out + k], x3,
                        cols);
                }
            }
            for (; i < i1; i++) {
                const double* xi = X + i * cols;
                size_t label = rowlab[i];
                double weight = roww ? roww[i] : 1.0;
                double mx = 0.0, sum = 0.0, inv_sum;
                for (k = 0; k < n_out; k++) {
                    p_buf[k] = b[k] + dyn_ml_dot(w + k * cols, xi, cols);
                    if (k == 0u || p_buf[k] > mx)
                        mx = p_buf[k];
                }
                for (k = 0; k < n_out; k++) {
                    p_buf[k] = exp(p_buf[k] - mx);
                    sum += p_buf[k];
                }
                inv_sum = 1.0 / sum;
                for (k = 0; k < n_out; k++) {
                    double err = (p_buf[k] * inv_sum - (k == label ? 1.0 : 0.0)) * weight;
                    dyn_ml_axpy(gw_t + k * cols, err, xi, cols);
                    gb_t[k] += err;
                }
            }
        }

        mlk_par_barrier(bar);

        if (worker == 0u) {
            double* gw0 = s->gw_slab;
            double* gb0 = s->gb_slab;
            double inv_wsum = 1.0 / s->wsum;
            double lr = s->lr;
            double inv_lr = 1.0 / lr;
            double l1t = lr * s->l1p;
            double l2inv = (s->l2p != 0.0) ? (1.0 / (1.0 + lr * s->l2p)) : 1.0;
            double maxgrad = 0.0;
            unsigned tw;
            size_t j;

            for (tw = 1u; tw < nworkers; tw++) {
                const double* gwt = s->gw_slab + (size_t)tw * gsize;
                const double* gbt = s->gb_slab + (size_t)tw * n_out;
                dyn_ml_axpy(gw0, 1.0, gwt, gsize);
                for (k = 0; k < n_out; k++)
                    gb0[k] += gbt[k];
            }

            for (k = 0; k < n_out; k++) {
                double* wk = s->w + k * cols;
                const double* gwk = gw0 + k * cols;
                for (j = 0; j < cols; j++) {
                    double before = wk[j];
                    double v = before - lr * (gwk[j] * inv_wsum);
                    double eff;
                    if (s->l1p != 0.0)
                        v = v > l1t ? v - l1t : (v < -l1t ? v + l1t : 0.0);
                    if (s->l2p != 0.0)
                        v *= l2inv;
                    wk[j] = v;
                    eff = fabs((before - v) * inv_lr);
                    if (eff > maxgrad)
                        maxgrad = eff;
                }
                {
                    double g = gb0[k] * inv_wsum;
                    s->b[k] -= lr * g;
                    if (fabs(g) > maxgrad)
                        maxgrad = fabs(g);
                }
            }
            s->n_iter = it + 1u;
            if (maxgrad < s->tol) {
                s->converged = 1;
                s->stop = 1;
            } else if (dyn_fiber_cancel_state() > 0) {
                s->cancelled = 1;
                s->stop = 1;
            }
        }
        mlk_par_barrier(bar);
        if (s->stop)
            return;
    }
}

static int dyn_logreg_train_w(JSContext* ctx, dyn_logreg_t* m, const double* X,
    const double* y, size_t rows, size_t cols,
    const double* sw, const dyn_csr_t* S)
{
    double *w = NULL, *b = NULL, *classes = NULL;
    double *cw = NULL, *gw_slab = NULL, *gb_slab = NULL;
    uint8_t* rowlab = NULL;
    double* roww = NULL;
    size_t* ccnt = NULL;
    size_t n_classes, n_out, i, k;
    int rc = -1;
    double wsum = 0.0;
    double l1p, l2p;
    unsigned nw;

    n_classes = dyn_ml_classes(ctx, y, rows, &classes);
    if (n_classes == 0)
        return -1;
    if (n_classes < 2) {
        free(classes);
        JS_ThrowTypeError(ctx, "ml.fit: LogisticRegression needs at least two classes "
                               "in y, found %u",
            (unsigned)n_classes);
        return -1;
    }
    n_out = (n_classes == 2) ? 1 : n_classes;
    if (n_classes > 256) {
        free(classes);
        JS_ThrowRangeError(ctx,
            "ml.fit: LogisticRegression supports at most 256 classes, found %u",
            (unsigned)n_classes);
        return -1;
    }

    if (m->have_C && rows) {
        l1p = m->l1 / (double)rows;
        l2p = m->l2 / (double)rows;
    } else {
        l1p = m->l1;
        l2p = m->l2;
    }

    {
        size_t work = S ? S->nnz * n_out : rows * cols * n_out;
        nw = (work >= 262144u && rows >= 512u) ? mlk_par_plan(rows, 256u, 64u) : 1u;
        /* Cap per-worker gradient memory to avoid excessive RAM on wide sparse models */
        while (nw > 1u && dyn_sat_mul3((size_t)nw, dyn_sat_mul(n_out, cols), sizeof(double)) > (size_t)32u * 1024u * 1024u)
            nw /= 2u;
    }

    {
        size_t w_elems = dyn_sat_mul(n_out, cols);
        if (w_elems > SIZE_MAX / sizeof(double)) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        w = (double*)calloc(w_elems ? w_elems : 1u, sizeof(double));
    }
    b = (double*)calloc(n_out, sizeof(double));
    gw_slab = (double*)malloc(dyn_sat_mul3((size_t)nw, dyn_sat_mul(n_out, cols), sizeof(double)));
    gb_slab = (double*)malloc(dyn_sat_mul3((size_t)nw, n_out, sizeof(double)));
    rowlab = (uint8_t*)malloc(rows ? rows : 1u);
    if (sw || m->balanced)
        roww = (double*)malloc((rows ? rows : 1u) * sizeof(double));
    if (m->balanced) {
        cw = (double*)malloc(n_classes * sizeof(double));
        ccnt = (size_t*)calloc(n_classes, sizeof(size_t));
    }
    if (!w || !b || !gw_slab || !gb_slab || !rowlab
        || ((sw || m->balanced) && !roww)
        || (m->balanced && (!cw || !ccnt))) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }

    if (sw) {
        for (i = 0; i < rows; i++)
            wsum += sw[i];
    } else {
        wsum = (double)rows;
    }

    for (i = 0; i < rows; i++) {
        size_t lab = logreg_find_class(classes, n_classes, y[i]);
        rowlab[i] = (uint8_t)lab;
        if (ccnt)
            ccnt[lab]++;
    }
    if (m->balanced) {
        for (k = 0; k < n_classes; k++)
            cw[k] = ccnt[k] ? (double)rows / ((double)n_classes * (double)ccnt[k]) : 1.0;
        for (i = 0; i < rows; i++)
            roww[i] = sw ? cw[rowlab[i]] * sw[i] : cw[rowlab[i]];
    } else if (sw) {
        memcpy(roww, sw, rows * sizeof(double));
    }

    {
        logreg_gd_par_t s;
        s.X = X;
        s.S = S;
        s.rowlab = rowlab;
        s.roww = roww;
        s.w = w;
        s.b = b;
        s.gw_slab = gw_slab;
        s.gb_slab = gb_slab;
        s.rows = rows;
        s.cols = cols;
        s.n_out = n_out;
        s.max_iter = m->max_iter;
        s.wsum = wsum;
        s.lr = m->lr;
        s.tol = m->tol;
        s.l1p = l1p;
        s.l2p = l2p;
        s.n_iter = 0;
        s.converged = 0;
        s.cancelled = 0;
        s.stop = 0;

        mlk_par_run(nw, logreg_gd_worker, &s);
        if (s.cancelled) {
            if (JS_CheckInterrupt(ctx))
                goto done;
        }
        m->n_iter = s.n_iter;
        m->converged = s.converged;
    }

    free(m->coef);
    free(m->intercept);
    free(m->classes);
    m->coef = w;
    m->intercept = b;
    m->classes = classes;
    m->n_classes = n_classes;
    m->n_out = n_out;
    m->n_features = cols;
    m->fitted = 1;
    w = NULL;
    b = NULL;
    classes = NULL;
    rc = 0;
done:
    free(w);
    free(b);
    free(gw_slab);
    free(gb_slab);
    free(cw);
    free(ccnt);
    free(classes);
    free(rowlab);
    free(roww);
    return rc;
}

JSValue dyn_logreg_fit(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_logreg_t* m;
    dyn_matrix_t mx = { 0 };
    double *y = NULL, *sw = NULL;
    JSValueConst rows_arg, cols_arg;

    if (argc < 2)
        return JS_ThrowTypeError(ctx, "ml.fit: fit(X, y) requires two arguments");
    if (JS_GetClassID(argv[0]) == dyn_csr_class_id) {
        dyn_csr_t* S;
        size_t nrows;
        if (dyn_ml_ingest_any_vector(ctx, argv[1], &y, &nrows))
            return JS_EXCEPTION;
        if (dyn_ml_ingest_weights(ctx, argc, argv, 2, nrows, &sw)) {
            free(y);
            return JS_EXCEPTION;
        }
        S = dyn_ml_as_csr(ctx, argv[0]);
        if (!S) {
            free(y);
            free(sw);
            return JS_EXCEPTION;
        }
        if (S->rows != nrows) {
            free(y);
            free(sw);
            return JS_ThrowTypeError(ctx,
                "ml.fit: y has %u entries but X has %u rows",
                (unsigned)nrows, (unsigned)S->rows);
        }
        if (dyn_ml_check_csr_finite(ctx, S, y)) {
            free(y);
            free(sw);
            return JS_EXCEPTION;
        }
        m = (dyn_logreg_t*)dyn_res_native(ctx, this_val, dyn_logreg_class_id);
        if (!m) {
            free(y);
            free(sw);
            return JS_EXCEPTION;
        }
        dyn_fiber_offload();
        if (dyn_logreg_train_w(ctx, m, NULL, y, S->rows, S->cols, sw, S)) {
            free(y);
            free(sw);
            return JS_EXCEPTION;
        }
        free(y);
        free(sw);
        return JS_DupValue(ctx, this_val);
    }
    rows_arg = argc > 2 ? argv[2] : JS_UNDEFINED;
    cols_arg = argc > 3 ? argv[3] : JS_UNDEFINED;
    if (dyn_ml_ingest_Xy(ctx, argv[0], argv[1], rows_arg, cols_arg,
            argc, argv, 2, &mx, &y, &sw))
        return JS_EXCEPTION;
    m = (dyn_logreg_t*)dyn_res_native(ctx, this_val, dyn_logreg_class_id);
    if (!m) {
        dyn_matrix_free(&mx);
        free(y);
        free(sw);
        return JS_EXCEPTION;
    }
    dyn_fiber_offload();
    if (dyn_logreg_train_w(ctx, m, mx.data, y, mx.rows, mx.cols, sw, NULL)) {
        dyn_matrix_free(&mx);
        free(y);
        free(sw);
        return JS_EXCEPTION;
    }
    dyn_matrix_free(&mx);
    free(y);
    free(sw);
    return JS_DupValue(ctx, this_val);
}

typedef struct {
    const dyn_logreg_t* m;
    const double* X;
    const dyn_csr_t* S;
    double* yout;
    size_t rows;
    int proba;
} logreg_pred_par_t;

static void logreg_pred_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    const logreg_pred_par_t* p = (const logreg_pred_par_t*)arg;
    const dyn_logreg_t* m = p->m;
    const double* X = p->X;
    const dyn_csr_t* S = p->S;
    double* yout = p->yout;
    size_t cols = m->n_features;
    size_t n_out = m->n_out;
    size_t K = m->n_classes;
    size_t i0 = (p->rows * (size_t)worker) / (size_t)nworkers;
    size_t i1 = (p->rows * (size_t)(worker + 1u)) / (size_t)nworkers;
    double z_buf[256];
    double z4_buf[4 * 256];
    size_t i, k;

    (void)bar;
    if (n_out == 0u || (!S && !X))
        return;
    if (!S && n_out == 1u) {
        const double* w = m->coef;
        double b0 = m->intercept[0];
        i = i0;
        for (; i + 4u <= i1; i += 4u) {
            double d4[4];
            size_t r;
            mlk_dot4(X + i * cols, X + (i + 1u) * cols,
                X + (i + 2u) * cols, X + (i + 3u) * cols,
                w, cols, d4);
            if (p->proba) {
                for (r = 0; r < 4u; r++) {
                    double p1 = dyn_sigmoid(b0 + d4[r]);
                    yout[(i + r) * K + 0u] = 1.0 - p1;
                    yout[(i + r) * K + 1u] = p1;
                }
            } else {
                for (r = 0; r < 4u; r++)
                    yout[i + r] = m->classes[(b0 + d4[r]) > 0.0 ? 1u : 0u];
            }
        }
        for (; i < i1; i++) {
            double z = b0 + dyn_ml_dot(w, X + i * cols, cols);
            if (p->proba) {
                double p1 = dyn_sigmoid(z);
                yout[i * K + 0u] = 1.0 - p1;
                yout[i * K + 1u] = p1;
            } else {
                yout[i] = m->classes[z > 0.0 ? 1u : 0u];
            }
        }
        return;
    }

    if (!S && n_out > 1u) {
        i = i0;
        for (; i + 4u <= i1; i += 4u) {
            const double* x0 = X + i * cols;
            const double* x1 = x0 + cols;
            const double* x2 = x1 + cols;
            const double* x3 = x2 + cols;
            size_t r;
            for (k = 0; k < n_out; k++) {
                double d4[4];
                double bk = m->intercept[k];
                mlk_dot4(x0, x1, x2, x3, m->coef + k * cols, cols, d4);
                z4_buf[k] = bk + d4[0];
                z4_buf[n_out + k] = bk + d4[1];
                z4_buf[2u * n_out + k] = bk + d4[2];
                z4_buf[3u * n_out + k] = bk + d4[3];
            }
            for (r = 0; r < 4u; r++) {
                double* zr = z4_buf + r * n_out;
                size_t best = 0;
                for (k = 1u; k < n_out; k++)
                    if (zr[k] > zr[best])
                        best = k;
                if (!p->proba) {
                    yout[i + r] = m->classes[best];
                } else {
                    double mxz = zr[best], sum = 0.0, inv_sum;
                    for (k = 0; k < n_out; k++) {
                        zr[k] = exp(zr[k] - mxz);
                        sum += zr[k];
                    }
                    inv_sum = 1.0 / sum;
                    for (k = 0; k < n_out; k++)
                        yout[(i + r) * K + k] = zr[k] * inv_sum;
                }
            }
        }
        for (; i < i1; i++) {
            const double* xi = X + i * cols;
            size_t best = 0;
            for (k = 0; k < n_out; k++) {
                z_buf[k] = m->intercept[k] + dyn_ml_dot(m->coef + k * cols, xi, cols);
                if (k > 0u && z_buf[k] > z_buf[best])
                    best = k;
            }
            if (!p->proba) {
                yout[i] = m->classes[best];
            } else {
                double mxz = z_buf[best], sum = 0.0, inv_sum;
                for (k = 0; k < n_out; k++) {
                    z_buf[k] = exp(z_buf[k] - mxz);
                    sum += z_buf[k];
                }
                inv_sum = 1.0 / sum;
                for (k = 0; k < n_out; k++)
                    yout[i * K + k] = z_buf[k] * inv_sum;
            }
        }
        return;
    }

    /* Sparse CSR path: direct dyn_csr_dot without row densification */
    for (i = i0; i < i1; i++) {
        const double* sv = S->val + S->ptr[i];
        const uint32_t* sc = S->col + S->ptr[i];
        size_t nz = S->ptr[i + 1u] - S->ptr[i];
        if (n_out == 1u) {
            double z = m->intercept[0] + dyn_csr_dot(sv, sc, nz, m->coef);
            if (p->proba) {
                double p1 = dyn_sigmoid(z);
                yout[i * K + 0u] = 1.0 - p1;
                yout[i * K + 1u] = p1;
            } else {
                yout[i] = m->classes[z > 0.0 ? 1u : 0u];
            }
        } else {
            size_t best = 0;
            for (k = 0; k < n_out; k++) {
                z_buf[k] = m->intercept[k] + dyn_csr_dot(sv, sc, nz, m->coef + k * cols);
                if (k > 0u && z_buf[k] > z_buf[best])
                    best = k;
            }
            if (!p->proba) {
                yout[i] = m->classes[best];
            } else {
                double mxz = z_buf[best], sum = 0.0, inv_sum;
                for (k = 0; k < n_out; k++) {
                    z_buf[k] = exp(z_buf[k] - mxz);
                    sum += z_buf[k];
                }
                inv_sum = 1.0 / sum;
                for (k = 0; k < n_out; k++)
                    yout[i * K + k] = z_buf[k] * inv_sum;
            }
        }
    }
}

static JSValue dyn_logreg_predict_impl(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int proba,
    int into)
{
    dyn_logreg_t* m;
    dyn_matrix_t mx = { 0 };
    dyn_csr_t* S = NULL;
    double* yout = NULL;
    size_t rows, K;
    int as_f64 = 0;
    JSValue result;
    JSValueConst xa, rows_arg, cols_arg;

    dyn_ml_into_args(into, argc, argv, &xa, &rows_arg, &cols_arg);
    if (!into && dyn_ml_parse_as_opt(ctx, argc, argv, 1, &as_f64))
        return JS_EXCEPTION;
    if (JS_GetClassID(xa) == dyn_csr_class_id) {
        S = dyn_ml_as_csr(ctx, xa);
        if (!S)
            return JS_EXCEPTION;
    } else if (dyn_ml_ingest_X(ctx, xa, rows_arg, cols_arg, &mx)) {
        return JS_EXCEPTION;
    }
    if (S ? dyn_ml_check_csr_values_finite(ctx, S)
          : dyn_ml_check_finite_fast(ctx, &mx)) {
        dyn_matrix_free(&mx);
        return JS_EXCEPTION;
    }
    m = (dyn_logreg_t*)dyn_res_native(ctx, this_val, dyn_logreg_class_id);
    if (!m) {
        dyn_matrix_free(&mx);
        return JS_EXCEPTION;
    }
    if (!m->fitted) {
        dyn_matrix_free(&mx);
        return dyn_ml_throw_unfitted(ctx, this_val, proba ? "predictProba" : "predict");
    }
    if ((S ? S->cols : mx.cols) != m->n_features) {
        dyn_matrix_free(&mx);
        return JS_ThrowTypeError(ctx,
            "ml.predict: X has %llu features, model expects %llu",
            (unsigned long long)(S ? S->cols : mx.cols),
            (unsigned long long)m->n_features);
    }
    rows = S ? S->rows : mx.rows;
    K = m->n_classes;
    if (into) {
        if (dyn_ml_bind_out(ctx, argv[0], rows, &yout)) {
            dyn_matrix_free(&mx);
            return JS_EXCEPTION;
        }
    } else {
        size_t n_elems = proba ? dyn_sat_mul(rows, K) : rows;
        yout = (double*)malloc(dyn_sat_mul(n_elems ? n_elems : 1u, sizeof(double)));
        if (!yout) {
            dyn_matrix_free(&mx);
            return JS_ThrowOutOfMemory(ctx);
        }
    }
    dyn_fiber_offload();
    {
        logreg_pred_par_t p;
        size_t work = S ? S->nnz * m->n_out : rows * m->n_features * m->n_out;
        unsigned nw = (work >= 32768u && rows >= 256u)
            ? mlk_par_plan(rows, 256u, 0u)
            : 1u;
        p.m = m;
        p.X = mx.data;
        p.S = S;
        p.yout = yout;
        p.rows = rows;
        p.proba = proba;
        mlk_par_run(nw, logreg_pred_worker, &p);
    }
    dyn_matrix_free(&mx);
    if (into)
        return JS_NewInt64(ctx, (int64_t)rows);
    if (proba) {
        result = dyn_ml_matrix_to_js(ctx, yout, rows, K, 0);
        free(yout);
        return result;
    }
    return dyn_ml_predict_result_take(ctx, yout, rows, as_f64);
}

JSValue dyn_logreg_predict(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return dyn_logreg_predict_impl(ctx, this_val, argc, argv, 0, 0);
}

JSValue dyn_logreg_predict_proba(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return dyn_logreg_predict_impl(ctx, this_val, argc, argv, 1, 0);
}

JSValue dyn_logreg_predict_into(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return dyn_logreg_predict_impl(ctx, this_val, argc, argv, 0, 1);
}

JSValue dyn_logreg_get_classes(JSContext* ctx, JSValueConst t)
{
    dyn_logreg_t* m = (dyn_logreg_t*)dyn_res_native(ctx, t, dyn_logreg_class_id);
    if (!m)
        return JS_EXCEPTION;
    if (!m->fitted)
        return dyn_ml_throw_unfitted(ctx, t, "classes");
    return dyn_ml_doubles_to_js(ctx, m->classes, m->n_classes);
}

JSValue dyn_logreg_get_niter(JSContext* ctx, JSValueConst t)
{
    dyn_logreg_t* m = (dyn_logreg_t*)dyn_res_native(ctx, t, dyn_logreg_class_id);
    if (!m)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, (int64_t)m->n_iter);
}

JSValue dyn_logreg_get_converged(JSContext* ctx, JSValueConst t)
{
    dyn_logreg_t* m = (dyn_logreg_t*)dyn_res_native(ctx, t, dyn_logreg_class_id);
    if (!m)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, m->converged);
}

JSValue dyn_logreg_get_coef(JSContext* ctx, JSValueConst t)
{
    dyn_logreg_t* m = (dyn_logreg_t*)dyn_res_native(ctx, t, dyn_logreg_class_id);
    if (!m)
        return JS_EXCEPTION;
    if (!m->fitted)
        return dyn_ml_throw_unfitted(ctx, t, "coef");
    return dyn_ml_matrix_to_js(ctx, m->coef, m->n_out, m->n_features, 0);
}

JSValue dyn_logreg_get_intercept(JSContext* ctx, JSValueConst t)
{
    dyn_logreg_t* m = (dyn_logreg_t*)dyn_res_native(ctx, t, dyn_logreg_class_id);
    if (!m)
        return JS_EXCEPTION;
    if (!m->fitted)
        return dyn_ml_throw_unfitted(ctx, t, "intercept");
    return m->n_out == 1 ? JS_NewFloat64(ctx, m->intercept[0])
                         : dyn_ml_doubles_to_js(ctx, m->intercept, m->n_out);
}

#endif
