#include "ml-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_ML)

enum { DYN_PCA_FWD,
    DYN_PCA_FIT_FWD,
    DYN_PCA_INV };

JSValue dyn_pca_ctor(JSContext* ctx, JSValueConst new_target, int argc,
    JSValueConst* argv)
{
    dyn_pca_t* m;
    int64_t nc = 0;
    int whiten = 0;

    if (argc > 0 && !JS_IsUndefined(argv[0])) {
        if (JS_ToInt64(ctx, &nc, argv[0]))
            return JS_EXCEPTION;
        if (nc < 0)
            return JS_ThrowRangeError(ctx, "ml.PCA: nComponents must not be negative");
    }
    if (argc > 1) {
        whiten = JS_ToBool(ctx, argv[1]);
        if (whiten < 0)
            return JS_EXCEPTION;
    }
    m = (dyn_pca_t*)calloc(1, sizeof(*m));
    if (!m)
        return JS_ThrowOutOfMemory(ctx);
    m->n_components = (size_t)nc;
    m->whiten = whiten;
    return dyn_res_wrap(ctx, new_target, dyn_pca_class_id, m, dyn_pca_dispose);
}

typedef struct {
    const double* X;
    // nw * cols
    double* sum_slab;
    size_t rows;
    size_t cols;
} pca_mean_par_t;

static void pca_mean_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    const pca_mean_par_t* s = (const pca_mean_par_t*)arg;
    size_t i0 = (s->rows * (size_t)worker) / (size_t)nworkers;
    size_t i1 = (s->rows * (size_t)(worker + 1u)) / (size_t)nworkers;
    size_t cols = s->cols;
    double* sum = s->sum_slab + (size_t)worker * cols;
    size_t i, j;

    (void)bar;
    memset(sum, 0, cols * sizeof(double));
    for (i = i0; i < i1; i++) {
        const double* xi = s->X + i * cols;
        for (j = 0; j < cols; j++)
            sum[j] += xi[j];
    }
}

static int dyn_pca_learn(JSContext* ctx, dyn_pca_t* m, const double* X,
    size_t rows, size_t cols)
{
    double *mean = NULL, *cov = NULL, *V = NULL, *evals = NULL;
    double *comp = NULL, *var = NULL;
    size_t* order = NULL;
    size_t want, i, j, a, b;
    double denom, total = 0.0;

    if (rows < 2) {
        JS_ThrowRangeError(ctx, "ml.fit: PCA needs at least two rows");
        return -1;
    }
    want = m->n_components ? m->n_components : cols;
    if (want > cols) {
        JS_ThrowRangeError(ctx,
            "ml.fit: nComponents (%u) exceeds the number of features (%u)",
            (unsigned)want, (unsigned)cols);
        return -1;
    }
    if (cols > (SIZE_MAX / sizeof(double)) / cols) {
        JS_ThrowRangeError(ctx, "ml.fit: too many features for PCA");
        return -1;
    }
    if ((uint64_t)cols * cols * cols * DYN_JACOBI_SWEEPS > (uint64_t)1 << 36) {
        JS_ThrowRangeError(ctx,
            "ml.fit: PCA on %zu columns exceeds the Jacobi work budget",
            cols);
        return -1;
    }
    mean = (double*)calloc(cols, sizeof(double));
    cov = (double*)calloc(cols * cols, sizeof(double));
    V = (double*)malloc(cols * cols * sizeof(double));
    evals = (double*)malloc(cols * sizeof(double));
    comp = (double*)malloc(want * cols * sizeof(double));
    var = (double*)malloc(want * sizeof(double));
    order = (size_t*)calloc(cols, sizeof(size_t));
    if (!mean || !cov || !V || !evals || !comp || !var || !order) {
        free(mean);
        free(cov);
        free(V);
        free(evals);
        free(comp);
        free(var);
        free(order);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }

    /* Parallel column mean computation */
    {
        unsigned nw = (rows * cols >= 32768u && rows >= 256u)
            ? mlk_par_plan(rows, 256u, 64u)
            : 1u;
        double* slab = (nw > 1u) ? (double*)malloc((size_t)nw * cols * sizeof(double)) : NULL;
        if (nw > 1u && slab) {
            pca_mean_par_t ms;
            unsigned w;
            ms.X = X;
            ms.sum_slab = slab;
            ms.rows = rows;
            ms.cols = cols;
            nw = mlk_par_run(nw, pca_mean_worker, &ms);
            memcpy(mean, slab, cols * sizeof(double));
            for (w = 1u; w < nw; w++)
                dyn_ml_axpy(mean, 1.0, slab + (size_t)w * cols, cols);
            free(slab);
        } else {
            free(slab);
            for (i = 0; i < rows; i++) {
                const double* xi = X + i * cols;
                for (j = 0; j < cols; j++)
                    mean[j] += xi[j];
            }
        }
        {
            double inv_r = 1.0 / (double)rows;
            for (j = 0; j < cols; j++)
                mean[j] *= inv_r;
        }
    }

    /* Cache-blocked SIMD parallel centered covariance via mlk_syrk_upper */
    if (mlk_syrk_upper(X, cols, NULL, mean, NULL, rows, cols,
            cov, cols, NULL, NULL, NULL, NULL)
        != 0) {
        free(mean);
        free(cov);
        free(V);
        free(evals);
        free(comp);
        free(var);
        free(order);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    denom = (double)(rows - 1u);
    {
        double inv_d = 1.0 / denom;
        for (a = 0; a < cols; a++) {
            for (b = a; b < cols; b++) {
                double v = cov[a * cols + b] * inv_d;
                cov[a * cols + b] = v;
                cov[b * cols + a] = v;
            }
        }
    }
    for (a = 0; a < cols; a++) {
        if (!isfinite(cov[a * cols + a])) {
            free(mean);
            free(cov);
            free(V);
            free(evals);
            free(comp);
            free(var);
            free(order);
            JS_ThrowRangeError(ctx, "ml.fit: covariance overflowed; scale X before PCA");
            return -1;
        }
    }

    /* Fast O(p^3) Householder + implicit QL eigensolver (with Jacobi fallback) */
    if (mlk_sym_eig(cov, evals, V, cols) != 0) {
        dyn_jacobi(cov, V, cols);
        for (a = 0; a < cols; a++)
            evals[a] = cov[a * cols + a];
    }

    for (a = 0; a < cols; a++)
        order[a] = a;
    for (a = 0; a < cols; a++) {
        size_t best = a;
        for (b = a + 1u; b < cols; b++)
            if (evals[order[b]] > evals[order[best]])
                best = b;
        if (best != a) {
            size_t t = order[a];
            order[a] = order[best];
            order[best] = t;
        }
    }
    for (a = 0; a < cols; a++) {
        double ev = evals[order[a]];
        total += (ev > 0.0) ? ev : 0.0;
    }
    for (a = 0; a < want; a++) {
        size_t src = order[a];
        double ev = evals[src];
        double maxabs = 0.0, scale = 1.0;
        size_t maxj = 0;
        var[a] = (ev > 0.0) ? ev : 0.0;
        for (j = 0; j < cols; j++) {
            double v = fabs(V[src * cols + j]);
            if (v > maxabs) {
                maxabs = v;
                maxj = j;
            }
        }
        if (V[src * cols + maxj] < 0.0)
            scale = -1.0;
        if (m->whiten) {
            double sd = sqrt(var[a]);
            scale /= (sd > 0.0) ? sd : 1.0;
        }
        for (j = 0; j < cols; j++)
            comp[a * cols + j] = V[src * cols + j] * scale;
    }
    free(cov);
    free(V);
    free(evals);
    free(order);
    free(m->mean);
    free(m->comp);
    free(m->var);
    m->mean = mean;
    m->comp = comp;
    m->var = var;
    m->n_features = cols;
    m->n_components = want;
    m->total_var = total;
    m->fitted = 1;
    return 0;
}

JSValue dyn_pca_fit(JSContext* ctx, JSValueConst this_val, int argc,
    JSValueConst* argv)
{
    if (dyn_ml_reject_weights(ctx, argc, argv, 1, "PCA"))
        return JS_EXCEPTION;
    dyn_pca_t* m;
    dyn_matrix_t mx = { 0 };
    JSValueConst rows_arg = argc > 1 ? argv[1] : JS_UNDEFINED;
    JSValueConst cols_arg = argc > 2 ? argv[2] : JS_UNDEFINED;

    if (dyn_ml_ingest_X(ctx, argv[0], rows_arg, cols_arg, &mx))
        return JS_EXCEPTION;
    m = (dyn_pca_t*)dyn_res_native(ctx, this_val, dyn_pca_class_id);
    if (dyn_ml_check_finite(ctx, &mx, NULL)) {
        dyn_matrix_free(&mx);
        return JS_EXCEPTION;
    }
    if (!m) {
        dyn_matrix_free(&mx);
        return JS_EXCEPTION;
    }
    dyn_fiber_offload();
    if (dyn_pca_learn(ctx, m, mx.data, mx.rows, mx.cols)) {
        dyn_matrix_free(&mx);
        return JS_EXCEPTION;
    }
    dyn_matrix_free(&mx);
    return JS_DupValue(ctx, this_val);
}

typedef struct {
    double* dst;
    const double* src;
    const double* vec;
    size_t rows;
    size_t cols;
    // 1: dst = src - vec; 0: dst[i] = vec
    int sub_mode;
} pca_row_op_t;

static void pca_row_op_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    const pca_row_op_t* p = (const pca_row_op_t*)arg;
    size_t i0 = (p->rows * (size_t)worker) / (size_t)nworkers;
    size_t i1 = (p->rows * (size_t)(worker + 1u)) / (size_t)nworkers;
    size_t cols = p->cols;
    const double* vec = p->vec;
    size_t i, j;

    (void)bar;
    if (p->sub_mode) {
        for (i = i0; i < i1; i++) {
            const double* si = p->src + i * cols;
            double* di = p->dst + i * cols;
            for (j = 0; j < cols; j++)
                di[j] = si[j] - vec[j];
        }
    } else {
        for (i = i0; i < i1; i++)
            memcpy(p->dst + i * cols, vec, cols * sizeof(double));
    }
}

static JSValue dyn_pca_apply(JSContext* ctx, JSValueConst this_val, int argc,
    JSValueConst* argv, int mode, int into)
{
    if (dyn_ml_reject_weights(ctx, argc, argv, 1, "PCA"))
        return JS_EXCEPTION;
    dyn_pca_t* m;
    dyn_matrix_t mx = { 0 };
    double* out = NULL;
    size_t rows, in_cols, out_cols;
    int flat;
    JSValueConst xa, rows_arg, cols_arg;

    dyn_ml_into_args(into, argc, argv, &xa, &rows_arg, &cols_arg);
    if (dyn_ml_ingest_X(ctx, xa, rows_arg, cols_arg, &mx))
        return JS_EXCEPTION;
    m = (dyn_pca_t*)dyn_res_native(ctx, this_val, dyn_pca_class_id);
    if (!m) {
        dyn_matrix_free(&mx);
        return JS_EXCEPTION;
    }
    if (mode == DYN_PCA_FIT_FWD) {
        if (dyn_ml_check_finite(ctx, &mx, NULL)) {
            dyn_matrix_free(&mx);
            return JS_EXCEPTION;
        }
        dyn_fiber_offload();
        if (dyn_pca_learn(ctx, m, mx.data, mx.rows, mx.cols)) {
            dyn_matrix_free(&mx);
            return JS_EXCEPTION;
        }
    } else if (!m->fitted) {
        dyn_matrix_free(&mx);
        return dyn_ml_throw_unfitted(ctx, this_val, "transform");
    }
    in_cols = (mode == DYN_PCA_INV) ? m->n_components : m->n_features;
    out_cols = (mode == DYN_PCA_INV) ? m->n_features : m->n_components;
    if (mx.cols != in_cols) {
        dyn_matrix_free(&mx);
        return JS_ThrowTypeError(ctx, "ml.transform: X has %u columns, expected %u",
            (unsigned)mx.cols, (unsigned)in_cols);
    }
    rows = mx.rows;
    flat = mx.flat;
    if (out_cols == 0 || rows > (SIZE_MAX / sizeof(double)) / out_cols) {
        dyn_matrix_free(&mx);
        return JS_ThrowRangeError(ctx, "ml.transform: data too large for PCA transform");
    }
    if (into) {
        if (mode != DYN_PCA_FWD) {
            dyn_matrix_free(&mx);
            return JS_ThrowTypeError(ctx,
                "ml.transformInto: forward transform only; inverseTransform "
                "keeps its shape-in shape-out result");
        }
        if (dyn_ml_bind_out(ctx, argv[0], rows * out_cols, &out)) {
            dyn_matrix_free(&mx);
            return JS_EXCEPTION;
        }
    } else {
        out = (double*)malloc((rows * out_cols != 0 ? rows * out_cols : 1u) * sizeof(double));
        if (!out) {
            dyn_matrix_free(&mx);
            return JS_ThrowOutOfMemory(ctx);
        }
    }
    dyn_fiber_offload();
    if (mode == DYN_PCA_INV) {
        /* out = X_proj * comp + mean (fused GEMM with beta=1) */
        pca_row_op_t op;
        unsigned nw = (rows * out_cols >= 32768u && rows >= 256u)
            ? mlk_par_plan(rows, 256u, 0u)
            : 1u;
        op.dst = out;
        op.src = NULL;
        op.vec = m->mean;
        op.rows = rows;
        op.cols = out_cols;
        op.sub_mode = 0;
        mlk_par_run(nw, pca_row_op_worker, &op);
        mlk_gemm_nn(mx.data, in_cols, m->comp, m->n_features,
            out, out_cols, rows, out_cols, in_cols, 1.0, 1.0);
    } else if (mx.owned) {
        /* Center mx.data in-place, then multiply by comp^T via blocked SIMD GEMM */
        pca_row_op_t op;
        unsigned nw = (rows * in_cols >= 32768u && rows >= 256u)
            ? mlk_par_plan(rows, 256u, 0u)
            : 1u;
        op.dst = mx.data;
        op.src = mx.data;
        op.vec = m->mean;
        op.rows = rows;
        op.cols = in_cols;
        op.sub_mode = 1;
        mlk_par_run(nw, pca_row_op_worker, &op);
        mlk_gemm_nt(mx.data, in_cols, m->comp, m->n_features,
            out, out_cols, rows, out_cols, in_cols, 1.0, 0.0);
    } else {
        /* Borrowed input buffer: tile centered blocks of 256 rows -> GEMM */
        size_t blk = 256u;
        if (blk > rows)
            blk = rows;
        {
            size_t tmp_n = blk * in_cols;
            double* tmp = (double*)malloc((tmp_n != 0 ? tmp_n : 1u) * sizeof(double));
            size_t r0;
            if (!tmp) {
                if (!into)
                    free(out);
                dyn_matrix_free(&mx);
                return JS_ThrowOutOfMemory(ctx);
            }
            for (r0 = 0; r0 < rows; r0 += blk) {
                size_t nb = (rows - r0 < blk) ? (rows - r0) : blk;
                pca_row_op_t op;
                unsigned nw = (nb * in_cols >= 16384u && nb >= 64u)
                    ? mlk_par_plan(nb, 64u, 0u)
                    : 1u;
                op.dst = tmp;
                op.src = mx.data + r0 * in_cols;
                op.vec = m->mean;
                op.rows = nb;
                op.cols = in_cols;
                op.sub_mode = 1;
                mlk_par_run(nw, pca_row_op_worker, &op);
                mlk_gemm_nt(tmp, in_cols, m->comp, m->n_features,
                    out + r0 * out_cols, out_cols, nb, out_cols, in_cols, 1.0, 0.0);
            }
            free(tmp);
        }
    }
    dyn_matrix_free(&mx);
    if (into)
        return JS_NewInt64(ctx, (int64_t)rows);
    return dyn_ml_matrix_to_js_take(ctx, out, rows, out_cols, flat);
}

JSValue dyn_pca_transform(JSContext* ctx, JSValueConst t, int argc,
    JSValueConst* argv)
{
    return dyn_pca_apply(ctx, t, argc, argv, DYN_PCA_FWD, 0);
}

JSValue dyn_pca_transform_into(JSContext* ctx, JSValueConst t, int argc,
    JSValueConst* argv)
{
    return dyn_pca_apply(ctx, t, argc, argv, DYN_PCA_FWD, 1);
}

JSValue dyn_pca_fit_transform(JSContext* ctx, JSValueConst t, int argc,
    JSValueConst* argv)
{
    return dyn_pca_apply(ctx, t, argc, argv, DYN_PCA_FIT_FWD, 0);
}

JSValue dyn_pca_inverse(JSContext* ctx, JSValueConst t, int argc,
    JSValueConst* argv)
{
    return dyn_pca_apply(ctx, t, argc, argv, DYN_PCA_INV, 0);
}

JSValue dyn_pca_components(JSContext* ctx, JSValueConst this_val)
{
    dyn_pca_t* m = (dyn_pca_t*)dyn_res_native(ctx, this_val, dyn_pca_class_id);
    if (!m)
        return JS_EXCEPTION;
    if (!m->fitted)
        return JS_NewArray(ctx);
    return dyn_ml_matrix_to_js(ctx, m->comp, m->n_components, m->n_features, 0);
}

JSValue dyn_pca_mean_get(JSContext* ctx, JSValueConst this_val)
{
    dyn_pca_t* m = (dyn_pca_t*)dyn_res_native(ctx, this_val, dyn_pca_class_id);
    if (!m)
        return JS_EXCEPTION;
    if (!m->fitted)
        return JS_NewArray(ctx);
    return dyn_ml_doubles_to_js(ctx, m->mean, m->n_features);
}

JSValue dyn_pca_explained(JSContext* ctx, JSValueConst this_val)
{
    dyn_pca_t* m = (dyn_pca_t*)dyn_res_native(ctx, this_val, dyn_pca_class_id);
    if (!m)
        return JS_EXCEPTION;
    if (!m->fitted)
        return JS_NewArray(ctx);
    return dyn_ml_doubles_to_js(ctx, m->var, m->n_components);
}

JSValue dyn_pca_explained_ratio(JSContext* ctx, JSValueConst this_val)
{
    dyn_pca_t* m = (dyn_pca_t*)dyn_res_native(ctx, this_val, dyn_pca_class_id);
    double* tmp;
    size_t a;
    JSValue out;

    if (!m)
        return JS_EXCEPTION;
    if (!m->fitted)
        return JS_NewArray(ctx);
    tmp = (double*)malloc(m->n_components * sizeof(double));
    if (!tmp)
        return JS_ThrowOutOfMemory(ctx);
    for (a = 0; a < m->n_components; a++)
        tmp[a] = (m->total_var > 0.0) ? m->var[a] / m->total_var : 0.0;
    out = dyn_ml_doubles_to_js(ctx, tmp, m->n_components);
    free(tmp);
    return out;
}

#endif
