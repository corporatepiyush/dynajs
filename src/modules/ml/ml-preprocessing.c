#include "ml-internal.h"
#include "core/dyn-sat.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_ML)

JSValue dyn_scaler_new(JSContext* ctx, JSValueConst new_target,
    JSClassID class_id, int minmax)
{
    dyn_scaler_t* s = (dyn_scaler_t*)calloc(1, sizeof(*s));
    if (!s)
        return JS_ThrowOutOfMemory(ctx);
    s->minmax = minmax;
    return dyn_res_wrap(ctx, new_target, class_id, s, dyn_scaler_dispose);
}

typedef struct {
    const double* X;
    const double* w;
    const double* centre;
    // nw * cols
    double* buf_a;
    // nw * cols (minmax max)
    double* buf_b;
    // nw
    double* wtot_part;
    size_t rows;
    size_t cols;
    // 0 = minmax, 1 = mean, 2 = sumsq
    int kind;
} scaler_fit_par_t;

static void scaler_fit_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    const scaler_fit_par_t* p = (const scaler_fit_par_t*)arg;
    size_t i0 = (p->rows * (size_t)worker) / (size_t)nworkers;
    size_t i1 = (p->rows * (size_t)(worker + 1u)) / (size_t)nworkers;
    size_t cols = p->cols;
    double* a = p->buf_a + (size_t)worker * cols;
    size_t i, j;

    (void)bar;
    if (p->kind == 0) {
        double* b = p->buf_b + (size_t)worker * cols;
        if (i0 < i1) {
            memcpy(a, p->X + i0 * cols, cols * sizeof(double));
            memcpy(b, p->X + i0 * cols, cols * sizeof(double));
            for (i = i0 + 1u; i < i1; i++) {
                const double* xi = p->X + i * cols;
                for (j = 0; j < cols; j++) {
                    if (xi[j] < a[j])
                        a[j] = xi[j];
                    if (xi[j] > b[j])
                        b[j] = xi[j];
                }
            }
        }
    } else if (p->kind == 1) {
        double wt = 0.0;
        memset(a, 0, cols * sizeof(double));
        if (p->w) {
            for (i = i0; i < i1; i++) {
                double wi = p->w[i];
                wt += wi;
                dyn_ml_axpy(a, wi, p->X + i * cols, cols);
            }
        } else {
            wt = (double)(i1 - i0);
            for (i = i0; i < i1; i++) {
                const double* xi = p->X + i * cols;
                for (j = 0; j < cols; j++)
                    a[j] += xi[j];
            }
        }
        p->wtot_part[worker] = wt;
    } else {
        const double* cen = p->centre;
        memset(a, 0, cols * sizeof(double));
        if (p->w) {
            for (i = i0; i < i1; i++) {
                const double* xi = p->X + i * cols;
                double wi = p->w[i];
                for (j = 0; j < cols; j++) {
                    double d = xi[j] - cen[j];
                    a[j] += wi * d * d;
                }
            }
        } else {
            for (i = i0; i < i1; i++) {
                const double* xi = p->X + i * cols;
                for (j = 0; j < cols; j++) {
                    double d = xi[j] - cen[j];
                    a[j] += d * d;
                }
            }
        }
    }
}

static int dyn_scaler_learn(JSContext* ctx, dyn_scaler_t* s, const double* X,
    size_t rows, size_t cols, const double* w)
{
    double *centre, *scale, *spread, *sumsq = NULL;
    size_t i, j;
    unsigned nw;

    centre = (double*)calloc(cols, sizeof(double));
    scale = (double*)malloc(cols * sizeof(double));
    spread = (double*)malloc(cols * sizeof(double));
    if (!s->minmax)
        sumsq = (double*)calloc(cols, sizeof(double));
    if (!centre || !scale || !spread || (!s->minmax && !sumsq))
        goto oom;

    nw = (rows * cols >= 65536u && rows >= 512u && cols <= 65536u)
        ? mlk_par_plan(rows, 512u, 64u)
        : 1u;

    if (s->minmax) {
        double* ba = (nw > 1u) ? (double*)malloc((size_t)nw * cols * sizeof(double)) : NULL;
        double* bb = (nw > 1u && ba) ? (double*)malloc((size_t)nw * cols * sizeof(double)) : NULL;
        if (nw > 1u && ba && bb) {
            scaler_fit_par_t sp;
            unsigned tw;
            sp.X = X;
            sp.w = NULL;
            sp.centre = NULL;
            sp.buf_a = ba;
            sp.buf_b = bb;
            sp.wtot_part = NULL;
            sp.rows = rows;
            sp.cols = cols;
            sp.kind = 0;
            nw = mlk_par_run(nw, scaler_fit_worker, &sp);
            memcpy(centre, ba, cols * sizeof(double));
            memcpy(spread, bb, cols * sizeof(double));
            for (tw = 1u; tw < nw; tw++) {
                const double* lo = ba + (size_t)tw * cols;
                const double* hi = bb + (size_t)tw * cols;
                for (j = 0; j < cols; j++) {
                    if (lo[j] < centre[j])
                        centre[j] = lo[j];
                    if (hi[j] > spread[j])
                        spread[j] = hi[j];
                }
            }
            free(ba);
            free(bb);
        } else {
            free(ba);
            free(bb);
            memcpy(centre, X, cols * sizeof(double));
            memcpy(spread, X, cols * sizeof(double));
            for (i = 1u; i < rows; i++) {
                const double* xi = X + i * cols;
                for (j = 0; j < cols; j++) {
                    if (xi[j] < centre[j])
                        centre[j] = xi[j];
                    if (xi[j] > spread[j])
                        spread[j] = xi[j];
                }
            }
        }
        for (j = 0; j < cols; j++) {
            double range = spread[j] - centre[j];
            spread[j] = range;
            scale[j] = (range > 0.0) ? 1.0 / range : 1.0;
        }
    } else {
        double wtot = 0.0;
        double wtot_part[64];
        double* ba = (nw > 1u) ? (double*)malloc((size_t)nw * cols * sizeof(double)) : NULL;
        if (nw > 1u && ba) {
            scaler_fit_par_t sp;
            unsigned tw;
            sp.X = X;
            sp.w = w;
            sp.centre = NULL;
            sp.buf_a = ba;
            sp.buf_b = NULL;
            sp.wtot_part = wtot_part;
            sp.rows = rows;
            sp.cols = cols;
            sp.kind = 1;
            nw = mlk_par_run(nw, scaler_fit_worker, &sp);
            for (tw = 0u; tw < nw; tw++) {
                wtot += wtot_part[tw];
                dyn_ml_axpy(centre, 1.0, ba + (size_t)tw * cols, cols);
            }
            for (j = 0; j < cols; j++)
                centre[j] /= wtot;
            sp.centre = centre;
            sp.kind = 2;
            nw = mlk_par_run(nw, scaler_fit_worker, &sp);
            for (tw = 0u; tw < nw; tw++)
                dyn_ml_axpy(sumsq, 1.0, ba + (size_t)tw * cols, cols);
            free(ba);
        } else {
            free(ba);
            if (w) {
                for (i = 0; i < rows; i++) {
                    double wi = w[i];
                    wtot += wi;
                    dyn_ml_axpy(centre, wi, X + i * cols, cols);
                }
            } else {
                wtot = (double)rows;
                for (i = 0; i < rows; i++) {
                    const double* xi = X + i * cols;
                    for (j = 0; j < cols; j++)
                        centre[j] += xi[j];
                }
            }
            for (j = 0; j < cols; j++)
                centre[j] /= wtot;
            if (w) {
                for (i = 0; i < rows; i++) {
                    const double* xi = X + i * cols;
                    double wi = w[i];
                    for (j = 0; j < cols; j++) {
                        double d = xi[j] - centre[j];
                        sumsq[j] += wi * d * d;
                    }
                }
            } else {
                for (i = 0; i < rows; i++) {
                    const double* xi = X + i * cols;
                    for (j = 0; j < cols; j++) {
                        double d = xi[j] - centre[j];
                        sumsq[j] += d * d;
                    }
                }
            }
        }
        {
            double inv_w = 1.0 / wtot;
            for (j = 0; j < cols; j++) {
                double var = sumsq[j] * inv_w;
                double sd;
                if (!isfinite(var)) {
                    free(centre);
                    free(scale);
                    free(spread);
                    free(sumsq);
                    JS_ThrowRangeError(ctx,
                        "ml.fit: variance overflowed; scale X before StandardScaler");
                    return -1;
                }
                if (var < 0.0)
                    var = 0.0;
                sd = sqrt(var);
                spread[j] = (sd > 0.0) ? sd : 1.0;
                scale[j] = (sd > 0.0) ? 1.0 / sd : 1.0;
            }
        }
        free(sumsq);
    }
    free(s->centre);
    free(s->scale);
    free(s->spread);
    s->centre = centre;
    s->scale = scale;
    s->spread = spread;
    s->n_features = cols;
    s->fitted = 1;
    return 0;
oom:
    free(centre);
    free(scale);
    free(spread);
    free(sumsq);
    JS_ThrowOutOfMemory(ctx);
    return -1;
}

JSValue dyn_scaler_fit_impl(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv,
    JSClassID class_id)
{
    dyn_scaler_t* s;
    dyn_matrix_t mx = { 0 };
    double* w = NULL;
    JSValueConst rows_arg = argc > 1 ? argv[1] : JS_UNDEFINED;
    JSValueConst cols_arg = argc > 2 ? argv[2] : JS_UNDEFINED;
    int minmax;

    if (dyn_ml_ingest_X_w(ctx, argv[0], rows_arg, cols_arg, argc, argv, 1,
            &mx, &w))
        return JS_EXCEPTION;
    s = (dyn_scaler_t*)dyn_res_native(ctx, this_val, class_id);
    if (dyn_ml_check_finite(ctx, &mx, NULL)) {
        dyn_matrix_free(&mx);
        free(w);
        return JS_EXCEPTION;
    }
    if (!s) {
        dyn_matrix_free(&mx);
        free(w);
        return JS_EXCEPTION;
    }
    minmax = s->minmax;
    if (minmax && w) {
        dyn_matrix_free(&mx);
        free(w);
        return JS_ThrowTypeError(ctx,
            "ml.fit: MinMaxScaler has no weighted fit: min and max are order "
            "statistics and no positive weight changes them. Drop the rows you "
            "meant to exclude, or use StandardScaler, which weights its mean "
            "and variance.");
    }
    dyn_fiber_offload();
    if (dyn_scaler_learn(ctx, s, mx.data, mx.rows, mx.cols, w)) {
        dyn_matrix_free(&mx);
        free(w);
        return JS_EXCEPTION;
    }
    dyn_matrix_free(&mx);
    free(w);
    return JS_DupValue(ctx, this_val);
}

typedef struct {
    const double* src;
    double* dst;
    const double* centre;
    const double* mult;
    size_t rows;
    size_t cols;
    int inv;
} scaler_apply_par_t;

static void scaler_apply_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    const scaler_apply_par_t* p = (const scaler_apply_par_t*)arg;
    size_t i0 = (p->rows * (size_t)worker) / (size_t)nworkers;
    size_t i1 = (p->rows * (size_t)(worker + 1u)) / (size_t)nworkers;
    size_t cols = p->cols;
    const double* cen = p->centre;
    const double* mult = p->mult;
    size_t i, j;

    (void)bar;
    if (p->inv) {
        for (i = i0; i < i1; i++) {
            const double* xi = p->src + i * cols;
            double* oi = p->dst + i * cols;
            for (j = 0; j < cols; j++)
                oi[j] = xi[j] * mult[j] + cen[j];
        }
    } else {
        for (i = i0; i < i1; i++) {
            const double* xi = p->src + i * cols;
            double* oi = p->dst + i * cols;
            for (j = 0; j < cols; j++)
                oi[j] = (xi[j] - cen[j]) * mult[j];
        }
    }
}

JSValue dyn_scaler_apply(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv,
    JSClassID class_id, int mode, int into)
{
    dyn_scaler_t* s;
    dyn_matrix_t mx = { 0 };
    double* out = NULL;
    size_t rows, cols;
    int flat;
    JSValueConst xa, rows_arg, cols_arg;

    dyn_ml_into_args(into, argc, argv, &xa, &rows_arg, &cols_arg);
    if (dyn_ml_ingest_X(ctx, xa, rows_arg, cols_arg, &mx))
        return JS_EXCEPTION;
    s = (dyn_scaler_t*)dyn_res_native(ctx, this_val, class_id);
    if (!s) {
        dyn_matrix_free(&mx);
        return JS_EXCEPTION;
    }
    if (mode == DYN_SCALE_FIT_FWD) {
        if (dyn_ml_check_finite(ctx, &mx, NULL)) {
            dyn_matrix_free(&mx);
            return JS_EXCEPTION;
        }
        dyn_fiber_offload();
        if (dyn_scaler_learn(ctx, s, mx.data, mx.rows, mx.cols, NULL)) {
            dyn_matrix_free(&mx);
            return JS_EXCEPTION;
        }
    } else if (!s->fitted) {
        dyn_matrix_free(&mx);
        return dyn_ml_throw_unfitted(ctx, this_val, "transform");
    } else if (mx.cols != s->n_features) {
        dyn_matrix_free(&mx);
        return JS_ThrowTypeError(ctx, "ml.transform: X has %u features, scaler expects %u",
            (unsigned)mx.cols, (unsigned)s->n_features);
    }
    rows = mx.rows;
    cols = mx.cols;
    flat = mx.flat;
    if (into) {
        if (mode != DYN_SCALE_FWD) {
            dyn_matrix_free(&mx);
            return JS_ThrowTypeError(ctx,
                "ml.transformInto: forward transform only; inverseTransform "
                "keeps its shape-in shape-out result");
        }
        if (dyn_ml_bind_out(ctx, argv[0], rows * cols, &out)) {
            dyn_matrix_free(&mx);
            return JS_EXCEPTION;
        }
    } else if (mx.owned && rows && cols) {
        /* Transform owned snapshot in-place: eliminates duplicate O(rows*cols) allocation */
        out = mx.data;
        mx.owned = 0;
    } else {
        out = (double*)malloc(dyn_sat_mul(rows && cols ? dyn_sat_mul(rows, cols) : 1u, sizeof(double)));
        if (!out) {
            dyn_matrix_free(&mx);
            return JS_ThrowOutOfMemory(ctx);
        }
    }
    dyn_fiber_offload();
    {
        scaler_apply_par_t ap;
        unsigned nw = (rows * cols >= 65536u && rows >= 512u)
            ? mlk_par_plan(rows, 512u, 0u)
            : 1u;
        ap.src = mx.data;
        ap.dst = out;
        ap.centre = s->centre;
        ap.mult = (mode == DYN_SCALE_INV) ? s->spread : s->scale;
        ap.rows = rows;
        ap.cols = cols;
        ap.inv = (mode == DYN_SCALE_INV);
        mlk_par_run(nw, scaler_apply_worker, &ap);
    }
    dyn_matrix_free(&mx);
    if (into)
        return JS_NewInt64(ctx, (int64_t)rows);
    return dyn_ml_matrix_to_js_take(ctx, out, rows, cols, flat);
}

JSValue dyn_scaler_stat(JSContext* ctx, JSValueConst this_val,
    JSClassID class_id, int which)
{
    dyn_scaler_t* s = (dyn_scaler_t*)dyn_res_native(ctx, this_val, class_id);
    const double* v;
    if (!s)
        return JS_EXCEPTION;
    if (!s->fitted)
        return JS_NewArray(ctx);
    v = which == 0 ? s->centre : s->spread;
    return dyn_ml_doubles_to_js(ctx, v, s->n_features);
}

typedef struct {
    double* data;
    double* csum_slab;
    size_t* cn_slab;
    const double* means;
    size_t rows;
    size_t cols;
    int fill;
} impute_par_t;

static void impute_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    const impute_par_t* p = (const impute_par_t*)arg;
    size_t i0 = (p->rows * (size_t)worker) / (size_t)nworkers;
    size_t i1 = (p->rows * (size_t)(worker + 1u)) / (size_t)nworkers;
    size_t cols = p->cols;
    size_t i, j;

    (void)bar;
    if (!p->fill) {
        double* cs = p->csum_slab + (size_t)worker * cols;
        size_t* cn = p->cn_slab + (size_t)worker * cols;
        memset(cs, 0, cols * sizeof(double));
        memset(cn, 0, cols * sizeof(size_t));
        for (i = i0; i < i1; i++) {
            const double* ri = p->data + i * cols;
            for (j = 0; j < cols; j++) {
                if (isfinite(ri[j])) {
                    cs[j] += ri[j];
                    cn[j]++;
                }
            }
        }
    } else {
        const double* means = p->means;
        for (i = i0; i < i1; i++) {
            double* ri = p->data + i * cols;
            for (j = 0; j < cols; j++)
                if (!isfinite(ri[j]))
                    ri[j] = means[j];
        }
    }
}

JSValue dyn_ml_impute_mean(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_matrix_t mx = { 0 };
    size_t rows, cols, i, j;
    JSValue out;
    JSValueConst rows_arg = argc > 1 ? argv[1] : JS_UNDEFINED;
    JSValueConst cols_arg = argc > 2 ? argv[2] : JS_UNDEFINED;
    (void)this_val;

    if (dyn_ml_ingest_X(ctx, argv[0], rows_arg, cols_arg, &mx))
        return JS_EXCEPTION;
    rows = mx.rows;
    cols = mx.cols;
    if (!mx.owned) {
        double* copy = (double*)malloc(dyn_sat_mul3(rows, cols, sizeof(double)));
        if (!copy) {
            dyn_matrix_free(&mx);
            return JS_ThrowOutOfMemory(ctx);
        }
        memcpy(copy, mx.data, rows * cols * sizeof(double));
        mx.data = copy;
        mx.owned = 1;
    }
    {
        unsigned nw = (rows * cols >= 65536u && rows >= 512u && cols <= 65536u)
            ? mlk_par_plan(rows, 512u, 64u)
            : 1u;
        double* csum = (double*)calloc((size_t)nw * (cols ? cols : 1u), sizeof(double));
        size_t* cn = (size_t*)calloc((size_t)nw * (cols ? cols : 1u), sizeof(size_t));
        if (!csum || !cn) {
            free(csum);
            free(cn);
            dyn_matrix_free(&mx);
            return JS_ThrowOutOfMemory(ctx);
        }
        dyn_fiber_offload();
        if (nw > 1u) {
            impute_par_t ip;
            unsigned tw;
            ip.data = mx.data;
            ip.csum_slab = csum;
            ip.cn_slab = cn;
            ip.means = NULL;
            ip.rows = rows;
            ip.cols = cols;
            ip.fill = 0;
            nw = mlk_par_run(nw, impute_worker, &ip);
            for (tw = 1u; tw < nw; tw++) {
                for (j = 0; j < cols; j++) {
                    csum[j] += csum[(size_t)tw * cols + j];
                    cn[j] += cn[(size_t)tw * cols + j];
                }
            }
        } else {
            for (i = 0; i < rows; i++) {
                const double* ri = mx.data + i * cols;
                for (j = 0; j < cols; j++) {
                    if (isfinite(ri[j])) {
                        csum[j] += ri[j];
                        cn[j]++;
                    }
                }
            }
        }
        for (j = 0; j < cols; j++) {
            if (cn[j] == 0) {
                free(csum);
                free(cn);
                dyn_matrix_free(&mx);
                return JS_ThrowRangeError(ctx,
                    "ml.imputeMean: column %u has no finite value to take a mean from",
                    (unsigned)j);
            }
            csum[j] /= (double)cn[j];
        }
        if (nw > 1u) {
            impute_par_t ip;
            ip.data = mx.data;
            ip.csum_slab = NULL;
            ip.cn_slab = NULL;
            ip.means = csum;
            ip.rows = rows;
            ip.cols = cols;
            ip.fill = 1;
            mlk_par_run(nw, impute_worker, &ip);
        } else {
            for (i = 0; i < rows; i++) {
                double* ri = mx.data + i * cols;
                for (j = 0; j < cols; j++)
                    if (!isfinite(ri[j]))
                        ri[j] = csum[j];
            }
        }
        free(csum);
        free(cn);
    }
    out = dyn_ml_matrix_to_js(ctx, mx.data, rows, cols, 0);
    dyn_matrix_free(&mx);
    return out;
}

#endif
