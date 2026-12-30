#include "ml-internal.h"
#include "core/dyn-sat.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_ML)

JSValue dyn_nb_ctor(JSContext* ctx, JSValueConst new_target, int argc,
    JSValueConst* argv)
{
    dyn_nb_t* m;
    double vs = 1e-9;

    if (argc > 0 && !JS_IsUndefined(argv[0])) {
        if (JS_ToFloat64(ctx, &vs, argv[0]))
            return JS_EXCEPTION;
        if (!(vs >= 0.0))
            return JS_ThrowRangeError(ctx, "ml.GaussianNB: varSmoothing must not be negative");
    }
    m = (dyn_nb_t*)calloc(1, sizeof(*m));
    if (!m)
        return JS_ThrowOutOfMemory(ctx);
    m->var_smoothing = vs;
    return dyn_res_wrap(ctx, new_target, dyn_nb_class_id, m, dyn_nb_dispose);
}

static size_t nb_find_class(const double* classes, size_t nc, double yv)
{
    size_t lo = 0, hi = nc;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        if (classes[mid] < yv)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return (lo < nc && classes[lo] == yv) ? lo : nc;
}

typedef struct {
    const double* X;
    const double* w;
    const uint32_t* cls;
    const double* mean_ref;
    // nw * nc * cols
    double* sum_slab;
    // nw * nc (only pass 1)
    double* cnt_slab;
    size_t rows;
    size_t cols;
    size_t nc;
    // 0 = mean+count, 1 = centered sumsq
    int pass;
} nb_fit_par_t;

static void nb_fit_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    const nb_fit_par_t* s = (const nb_fit_par_t*)arg;
    size_t i0 = (s->rows * (size_t)worker) / (size_t)nworkers;
    size_t i1 = (s->rows * (size_t)(worker + 1u)) / (size_t)nworkers;
    size_t cols = s->cols;
    size_t nc = s->nc;
    double* acc = s->sum_slab + (size_t)worker * nc * cols;
    size_t i, j;

    (void)bar;
    memset(acc, 0, nc * cols * sizeof(double));
    if (s->pass == 0) {
        double* cnt = s->cnt_slab + (size_t)worker * nc;
        memset(cnt, 0, nc * sizeof(double));
        if (s->w) {
            for (i = i0; i < i1; i++) {
                const double* xi = s->X + i * cols;
                double wi = s->w[i];
                size_t c = s->cls[i];
                double* mc = acc + c * cols;
                cnt[c] += wi;
                dyn_ml_axpy(mc, wi, xi, cols);
            }
        } else {
            for (i = i0; i < i1; i++) {
                const double* xi = s->X + i * cols;
                size_t c = s->cls[i];
                double* mc = acc + c * cols;
                cnt[c] += 1.0;
                for (j = 0; j < cols; j++)
                    mc[j] += xi[j];
            }
        }
    } else {
        const double* mean_ref = s->mean_ref;
        if (s->w) {
            for (i = i0; i < i1; i++) {
                const double* xi = s->X + i * cols;
                double wi = s->w[i];
                size_t c = s->cls[i];
                const double* mc = mean_ref + c * cols;
                double* vc = acc + c * cols;
                for (j = 0; j < cols; j++) {
                    double d = xi[j] - mc[j];
                    vc[j] += wi * d * d;
                }
            }
        } else {
            for (i = i0; i < i1; i++) {
                const double* xi = s->X + i * cols;
                size_t c = s->cls[i];
                const double* mc = mean_ref + c * cols;
                double* vc = acc + c * cols;
                for (j = 0; j < cols; j++) {
                    double d = xi[j] - mc[j];
                    vc[j] += d * d;
                }
            }
        }
    }
}

static int dyn_nb_learn(JSContext* ctx, dyn_nb_t* m, const double* X,
    const double* y, size_t rows, size_t cols,
    const double* w)
{
    double *classes = NULL, *prior = NULL, *mean = NULL, *var = NULL;
    double *inv_var = NULL, *logdet = NULL, *count = NULL;
    uint32_t* cls = NULL;
    double *sum_slab = NULL, *cnt_slab = NULL;
    size_t nc, c, i, j;
    double maxvar = 0.0, eps, wtot = 0.0;
    unsigned nw;

    nc = dyn_ml_classes(ctx, y, rows, &classes);
    if (nc == 0)
        return -1;
    prior = (double*)calloc(nc, sizeof(double));
    mean = (double*)calloc(dyn_sat_mul(nc, cols), sizeof(double));
    var = (double*)calloc(dyn_sat_mul(nc, cols), sizeof(double));
    inv_var = (double*)calloc(dyn_sat_mul(nc, cols), sizeof(double));
    logdet = (double*)calloc(nc, sizeof(double));
    count = (double*)calloc(nc, sizeof(double));
    cls = (uint32_t*)malloc((rows ? rows : 1u) * sizeof(uint32_t));
    if (!prior || !mean || !var || !inv_var || !logdet || !count || !cls) {
        free(classes);
        free(prior);
        free(mean);
        free(var);
        free(inv_var);
        free(logdet);
        free(count);
        free(cls);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }

    for (i = 0; i < rows; i++) {
        c = nb_find_class(classes, nc, y[i]);
        if (c == nc) {
            free(classes);
            free(prior);
            free(mean);
            free(var);
            free(inv_var);
            free(logdet);
            free(count);
            free(cls);
            JS_ThrowInternalError(ctx, "ml.fit: NaiveBayes: label outside class table");
            return -1;
        }
        cls[i] = (uint32_t)c;
    }

    nw = (rows * cols >= 32768u && rows >= 256u && nc * cols <= 65536u)
        ? mlk_par_plan(rows, 256u, 64u)
        : 1u;
    if (nw > 1u) {
        sum_slab = (double*)malloc((size_t)nw * nc * cols * sizeof(double));
        cnt_slab = (double*)malloc((size_t)nw * nc * sizeof(double));
        if (!sum_slab || !cnt_slab) {
            free(sum_slab);
            free(cnt_slab);
            sum_slab = NULL;
            cnt_slab = NULL;
            nw = 1u;
        }
    }

    /* Pass 1: means & counts */
    if (nw > 1u) {
        nb_fit_par_t s;
        unsigned tw;
        s.X = X;
        s.w = w;
        s.cls = cls;
        s.mean_ref = NULL;
        s.sum_slab = sum_slab;
        s.cnt_slab = cnt_slab;
        s.rows = rows;
        s.cols = cols;
        s.nc = nc;
        s.pass = 0;
        nw = mlk_par_run(nw, nb_fit_worker, &s);
        for (tw = 0u; tw < nw; tw++) {
            dyn_ml_axpy(mean, 1.0, sum_slab + (size_t)tw * nc * cols, nc * cols);
            for (c = 0; c < nc; c++)
                count[c] += cnt_slab[(size_t)tw * nc + c];
        }
    } else {
        for (i = 0; i < rows; i++) {
            const double* xi = X + i * cols;
            double wi = w ? w[i] : 1.0;
            double* mc = mean + (size_t)cls[i] * cols;
            count[cls[i]] += wi;
            if (w)
                dyn_ml_axpy(mc, wi, xi, cols);
            else
                for (j = 0; j < cols; j++)
                    mc[j] += xi[j];
        }
    }
    for (c = 0; c < nc; c++) {
        wtot += count[c];
        if (count[c] > 0.0) {
            double inv_c = 1.0 / count[c];
            double* mc = mean + c * cols;
            for (j = 0; j < cols; j++)
                mc[j] *= inv_c;
        }
    }

    /* Pass 2: numerically stable centered variance */
    if (nw > 1u) {
        nb_fit_par_t s;
        unsigned tw;
        s.X = X;
        s.w = w;
        s.cls = cls;
        s.mean_ref = mean;
        s.sum_slab = sum_slab;
        s.cnt_slab = NULL;
        s.rows = rows;
        s.cols = cols;
        s.nc = nc;
        s.pass = 1;
        nw = mlk_par_run(nw, nb_fit_worker, &s);
        for (tw = 0u; tw < nw; tw++)
            dyn_ml_axpy(var, 1.0, sum_slab + (size_t)tw * nc * cols, nc * cols);
    } else {
        for (i = 0; i < rows; i++) {
            const double* xi = X + i * cols;
            double wi = w ? w[i] : 1.0;
            const double* mc = mean + (size_t)cls[i] * cols;
            double* vc = var + (size_t)cls[i] * cols;
            for (j = 0; j < cols; j++) {
                double d = xi[j] - mc[j];
                vc[j] += wi * d * d;
            }
        }
    }
    free(sum_slab);
    free(cnt_slab);
    free(cls);

    for (c = 0; c < nc; c++) {
        if (count[c] <= 0.0) {
            for (j = 0; j < cols; j++) {
                mean[c * cols + j] = 0.0;
                var[c * cols + j] = 0.0;
            }
            prior[c] = -DYN_INFINITY;
            continue;
        }
        {
            double inv_c = 1.0 / count[c];
            for (j = 0; j < cols; j++) {
                double v = var[c * cols + j] * inv_c;
                if (!isfinite(v) || !isfinite(mean[c * cols + j])) {
                    free(classes);
                    free(prior);
                    free(mean);
                    free(var);
                    free(inv_var);
                    free(logdet);
                    free(count);
                    JS_ThrowRangeError(ctx,
                        "ml.fit: variance overflowed; scale X before GaussianNB");
                    return -1;
                }
                if (v < 0.0)
                    v = 0.0;
                var[c * cols + j] = v;
                if (v > maxvar)
                    maxvar = v;
            }
            prior[c] = log(count[c] / wtot);
        }
    }
    eps = m->var_smoothing * maxvar;
    if (!(eps > 0.0))
        eps = (m->var_smoothing > 0.0) ? m->var_smoothing : 0.0;
    for (c = 0; c < nc * cols; c++) {
        var[c] += eps;
        if (var[c] <= 0.0)
            var[c] = 1e-300;
    }
    for (c = 0; c < nc; c++) {
        double ld = 0.0;
        for (j = 0; j < cols; j++) {
            double v = var[c * cols + j];
            inv_var[c * cols + j] = 1.0 / v;
            ld += log(6.283185307179586476925286766559 * v);
        }
        logdet[c] = ld;
    }
    free(count);
    free(m->classes);
    free(m->prior);
    free(m->mean);
    free(m->var);
    free(m->inv_var);
    free(m->logdet);
    m->classes = classes;
    m->prior = prior;
    m->mean = mean;
    m->var = var;
    m->inv_var = inv_var;
    m->logdet = logdet;
    m->n_features = cols;
    m->n_classes = nc;
    m->fitted = 1;
    return 0;
}

JSValue dyn_nb_fit(JSContext* ctx, JSValueConst this_val, int argc,
    JSValueConst* argv)
{
    dyn_nb_t* m;
    dyn_matrix_t mx = { 0 };
    double *y = NULL, *w = NULL;
    JSValueConst rows_arg, cols_arg;

    if (argc < 2)
        return JS_ThrowTypeError(ctx, "ml.fit: fit(X, y) requires two arguments");
    rows_arg = argc > 2 ? argv[2] : JS_UNDEFINED;
    cols_arg = argc > 3 ? argv[3] : JS_UNDEFINED;
    if (dyn_ml_ingest_Xy(ctx, argv[0], argv[1], rows_arg, cols_arg,
            argc, argv, 2, &mx, &y, &w))
        return JS_EXCEPTION;
    m = (dyn_nb_t*)dyn_res_native(ctx, this_val, dyn_nb_class_id);
    if (!m) {
        dyn_matrix_free(&mx);
        free(y);
        free(w);
        return JS_EXCEPTION;
    }
    dyn_fiber_offload();
    if (dyn_nb_learn(ctx, m, mx.data, y, mx.rows, mx.cols, w)) {
        dyn_matrix_free(&mx);
        free(y);
        free(w);
        return JS_EXCEPTION;
    }
    dyn_matrix_free(&mx);
    free(y);
    free(w);
    return JS_DupValue(ctx, this_val);
}

static inline double dyn_nb_score(const dyn_nb_t* m, const double* x, size_t c)
{
    const double* mu = m->mean + c * m->n_features;
    const double* iv = m->inv_var + c * m->n_features;
    return m->prior[c] - 0.5 * (m->logdet[c] + mlk_wsqdist(x, mu, iv, m->n_features));
}

typedef struct {
    const dyn_nb_t* m;
    const double* X;
    double* out;
    size_t rows;
    int proba;
} nb_pred_par_t;

static void nb_pred_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    const nb_pred_par_t* p = (const nb_pred_par_t*)arg;
    const dyn_nb_t* m = p->m;
    const double* X = p->X;
    double* out = p->out;
    size_t cols = m->n_features;
    size_t nc = m->n_classes;
    size_t i0 = (p->rows * (size_t)worker) / (size_t)nworkers;
    size_t i1 = (p->rows * (size_t)(worker + 1u)) / (size_t)nworkers;
    size_t i, c;

    (void)bar;
    if (!p->proba) {
        for (i = i0; i < i1; i++) {
            const double* xi = X + i * cols;
            double best = -HUGE_VAL;
            size_t bestc = 0;
            for (c = 0; c < nc; c++) {
                double sc = dyn_nb_score(m, xi, c);
                if (sc > best) {
                    best = sc;
                    bestc = c;
                }
            }
            out[i] = m->classes[bestc];
        }
    } else {
        for (i = i0; i < i1; i++) {
            const double* xi = X + i * cols;
            double* oi = out + i * nc;
            double best = -HUGE_VAL, sum = 0.0, inv_sum;
            for (c = 0; c < nc; c++) {
                double sc = dyn_nb_score(m, xi, c);
                oi[c] = sc;
                if (sc > best)
                    best = sc;
            }
            for (c = 0; c < nc; c++) {
                oi[c] = exp(oi[c] - best);
                sum += oi[c];
            }
            inv_sum = 1.0 / sum;
            for (c = 0; c < nc; c++)
                oi[c] *= inv_sum;
        }
    }
}

static JSValue dyn_nb_predict_impl(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int proba,
    int into)
{
    dyn_nb_t* m;
    dyn_matrix_t mx = { 0 };
    dyn_csr_t* S = NULL;
    dyn_ml_row_src rs = { 0 };
    double* out = NULL;
    size_t rows, i, c, nc;
    int flat, as_f64 = 0;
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
    m = (dyn_nb_t*)dyn_res_native(ctx, this_val, dyn_nb_class_id);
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
        return JS_ThrowTypeError(ctx, "ml.predict: X has %llu features, model expects %llu",
            (unsigned long long)(S ? S->cols : mx.cols),
            (unsigned long long)m->n_features);
    }
    rows = S ? S->rows : mx.rows;
    nc = m->n_classes;
    flat = !S && mx.flat;
    if (into) {
        if (proba) {
            dyn_matrix_free(&mx);
            return JS_ThrowTypeError(ctx,
                "ml.predictInto: label prediction only; predictProba's rows x "
                "classes matrix keeps its Array form");
        }
        if (dyn_ml_bind_out(ctx, argv[0], rows, &out)) {
            dyn_matrix_free(&mx);
            return JS_EXCEPTION;
        }
    } else {
        size_t n_el = proba ? dyn_sat_mul(rows, nc) : rows;
        out = (double*)malloc(dyn_sat_mul(n_el ? n_el : 1u, sizeof(double)));
        if (!out) {
            dyn_matrix_free(&mx);
            return JS_ThrowOutOfMemory(ctx);
        }
    }
    dyn_fiber_offload();
    if (!S) {
        nb_pred_par_t p;
        size_t work = rows * nc * m->n_features;
        unsigned nw = (work >= 32768u && rows >= 256u)
            ? mlk_par_plan(rows, 256u, 0u)
            : 1u;
        p.m = m;
        p.X = mx.data;
        p.out = out;
        p.rows = rows;
        p.proba = proba;
        mlk_par_run(nw, nb_pred_worker, &p);
    } else {
        if (dyn_ml_row_src_init(ctx, &rs, &mx, S)) {
            if (!into)
                free(out);
            dyn_matrix_free(&mx);
            return JS_EXCEPTION;
        }
        for (i = 0; i < rows; i++) {
            const double* xi = dyn_ml_row_at(&rs, i);
            if (!proba) {
                double best = -HUGE_VAL;
                size_t bestc = 0;
                for (c = 0; c < nc; c++) {
                    double sc = dyn_nb_score(m, xi, c);
                    if (sc > best) {
                        best = sc;
                        bestc = c;
                    }
                }
                out[i] = m->classes[bestc];
            } else {
                double* oi = out + i * nc;
                double best = -HUGE_VAL, sum = 0.0, inv_sum;
                for (c = 0; c < nc; c++) {
                    double sc = dyn_nb_score(m, xi, c);
                    oi[c] = sc;
                    if (sc > best)
                        best = sc;
                }
                for (c = 0; c < nc; c++) {
                    oi[c] = exp(oi[c] - best);
                    sum += oi[c];
                }
                inv_sum = 1.0 / sum;
                for (c = 0; c < nc; c++)
                    oi[c] *= inv_sum;
            }
        }
        dyn_ml_row_src_free(&rs);
    }
    dyn_matrix_free(&mx);
    if (into)
        return JS_NewInt64(ctx, (int64_t)rows);
    return proba ? dyn_ml_matrix_to_js_take(ctx, out, rows, nc, flat)
                 : dyn_ml_predict_result_take(ctx, out, rows, as_f64);
}

JSValue dyn_nb_predict(JSContext* ctx, JSValueConst t, int argc,
    JSValueConst* argv)
{
    return dyn_nb_predict_impl(ctx, t, argc, argv, 0, 0);
}

JSValue dyn_nb_predict_proba(JSContext* ctx, JSValueConst t, int argc,
    JSValueConst* argv)
{
    return dyn_nb_predict_impl(ctx, t, argc, argv, 1, 0);
}

JSValue dyn_nb_predict_into(JSContext* ctx, JSValueConst t, int argc,
    JSValueConst* argv)
{
    return dyn_nb_predict_impl(ctx, t, argc, argv, 0, 1);
}

JSValue dyn_nb_classes_get(JSContext* ctx, JSValueConst this_val)
{
    dyn_nb_t* m = (dyn_nb_t*)dyn_res_native(ctx, this_val, dyn_nb_class_id);
    if (!m)
        return JS_EXCEPTION;
    if (!m->fitted)
        return JS_NewArray(ctx);
    return dyn_ml_doubles_to_js(ctx, m->classes, m->n_classes);
}

#endif
