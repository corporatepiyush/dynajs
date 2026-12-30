#include "ml-internal.h"
#include "core/dyn-sat.h"

#include <stdatomic.h>

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_ML)

static const char* const ml_tree_keys[] = { "nEstimators", "maxDepth",
    "minSamplesSplit",
    "minSamplesLeaf", "maxFeatures",
    "maxBins", "seed", "learningRate",
    "subsample" };

static const char* const ml_tree_xgb_extra_keys[] = { "lambda", "alpha",
    "gamma",
    "minChildWeight",
    "colsampleByTree",
    "validationFraction",
    "earlyStoppingRounds" };

JSValue dyn_forest_new(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv,
    JSClassID class_id, int classifier, int boosting,
    size_t default_trees, size_t default_depth,
    int newton)
{
    dyn_forest_t* m;
    size_t n_trees = default_trees, seed_holder;
    dyn_tree_opts_t opt;
    double lr = newton ? 0.3 : 0.1, subsample = 1.0, colsample = 1.0;
    size_t early_stop = 0;
    double val_frac = 0.1;
    uint64_t seed = 12345;

    memset(&opt, 0, sizeof(opt));
    opt.max_depth = default_depth;
    opt.min_samples_split = 2;
    opt.min_samples_leaf = 1;
    opt.max_features = 0;
    opt.classifier = classifier;
    opt.newton = newton;
    if (newton) {
        opt.max_bins = DYN_HIST_MAX_BINS;
        opt.lambda = 1.0;
        opt.alpha = 0.0;
        opt.gamma = 0.0;
        opt.min_child_weight = 1.0;
    }

    if (argc > 0 && JS_IsObject(argv[0])) {
        JSValueConst o = argv[0];
        const char* ks[16];
        int nk = 0, kt;
        for (kt = 0; kt < 9; kt++)
            ks[nk++] = ml_tree_keys[kt];
        if (newton) {
            for (kt = 0; kt < 7; kt++)
                ks[nk++] = ml_tree_xgb_extra_keys[kt];
        } else {
            ks[nk++] = "validationFraction";
            ks[nk++] = "earlyStoppingRounds";
        }
        if (dyn_opts_strict(ctx, o, ks, nk))
            return JS_EXCEPTION;
        seed_holder = (size_t)seed;
        if (newton && (dyn_opt_double(ctx, o, "lambda", &opt.lambda, 0.0, 1e12) || dyn_opt_double(ctx, o, "alpha", &opt.alpha, 0.0, 1e12) || dyn_opt_double(ctx, o, "gamma", &opt.gamma, 0.0, 1e12) || dyn_opt_double(ctx, o, "minChildWeight", &opt.min_child_weight, 0.0, 1e12) || dyn_opt_double(ctx, o, "colsampleByTree", &colsample, 1e-6, 1.0) || dyn_opt_double(ctx, o, "validationFraction", &val_frac, 0.0, 0.5) || dyn_opt_size(ctx, o, "earlyStoppingRounds", &early_stop, 0)))
            return JS_EXCEPTION;
        if (!newton) {
            JSValue v = JS_GetPropertyStr(ctx, o, "earlyStoppingRounds");
            if (JS_IsException(v))
                return JS_EXCEPTION;
            if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
                JS_FreeValue(ctx, v);
                return JS_ThrowTypeError(ctx,
                    "dyna:ml earlyStoppingRounds is only supported by the XGB models");
            }
            JS_FreeValue(ctx, v);
            v = JS_GetPropertyStr(ctx, o, "validationFraction");
            if (JS_IsException(v))
                return JS_EXCEPTION;
            if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
                JS_FreeValue(ctx, v);
                return JS_ThrowTypeError(ctx,
                    "dyna:ml validationFraction is only supported by the XGB models");
            }
            JS_FreeValue(ctx, v);
        }
        if (dyn_opt_size(ctx, o, "nEstimators", &n_trees, 1) || dyn_opt_size(ctx, o, "maxDepth", &opt.max_depth, 0) || dyn_opt_size(ctx, o, "minSamplesSplit", &opt.min_samples_split, 2) || dyn_opt_size(ctx, o, "minSamplesLeaf", &opt.min_samples_leaf, 1) || dyn_opt_size(ctx, o, "maxFeatures", &opt.max_features, 0) || dyn_opt_size(ctx, o, "maxBins", &opt.max_bins, 0) || dyn_opt_size(ctx, o, "seed", &seed_holder, 0) || dyn_opt_double(ctx, o, "learningRate", &lr, 1e-12, 1e12) || dyn_opt_double(ctx, o, "subsample", &subsample, 1e-6, 1.0))
            return JS_EXCEPTION;
        seed = (uint64_t)seed_holder;
        if (opt.max_bins && (opt.max_bins < 2 || opt.max_bins > DYN_HIST_MAX_BINS))
            return JS_ThrowRangeError(ctx, "dyna:ml maxBins must be 0 (exact splits) "
                                           "or between 2 and %u",
                (unsigned)DYN_HIST_MAX_BINS);
        if (newton && opt.max_bins == 0)
            return JS_ThrowRangeError(ctx, "dyna:ml maxBins 0 (exact splits) is not "
                                           "supported with the Newton objective");
    } else if (argc > 0 && !JS_IsUndefined(argv[0])) {
        return JS_ThrowTypeError(ctx, "dyna:ml expected an options object");
    }
    if (!boosting)
        n_trees = (default_trees == 1) ? 1 : n_trees;
    if (n_trees > DYN_ML_MAX_TREES)
        return JS_ThrowRangeError(ctx, "dyna:ml nEstimators must be at most %u",
            (unsigned)DYN_ML_MAX_TREES);
    if (opt.max_depth > DYN_TREE_MAX_DEPTH)
        return JS_ThrowRangeError(ctx,
            "dyna:ml maxDepth must be at most %u; a deeper tree is grown by "
            "recursion and would exhaust the C stack",
            (unsigned)DYN_TREE_MAX_DEPTH);

    m = (dyn_forest_t*)calloc(1, sizeof(*m));
    if (!m)
        return JS_ThrowOutOfMemory(ctx);
    m->classifier = classifier;
    m->boosting = boosting;
    m->n_trees = m->n_rounds = (default_trees == 1 && !boosting) ? 1 : n_trees;
    m->opt = opt;
    m->lr = lr;
    m->subsample = subsample;
    m->colsample = colsample;
    m->early_stop = early_stop;
    m->val_frac = val_frac;
    m->seed = seed;
    return dyn_res_wrap(ctx, new_target, class_id, m, dyn_forest_dispose);
}

static size_t forest_find_class(const double* classes, size_t n_classes, double yv)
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

/* Parallel feature-major transpose + per-feature pre-sort for exact tree models */
typedef struct {
    const double* X;
    double* Xt;
    uint32_t* col_sorted;
    size_t rows, cols;
} exact_prep_par_t;

static void exact_prep_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    const exact_prep_par_t* p = (const exact_prep_par_t*)arg;
    size_t rows = p->rows, cols = p->cols;
    dyn_tree_kv_t* kv = p->col_sorted ? (dyn_tree_kv_t*)malloc(rows * sizeof(*kv)) : NULL;
    dyn_tree_kv_t* tmp = (p->col_sorted && rows >= 256u)
        ? (dyn_tree_kv_t*)malloc(rows * sizeof(*tmp))
        : NULL;
    size_t f, i;

    (void)bar;
    for (f = (size_t)worker; f < cols; f += (size_t)nworkers) {
        double* xcol = p->Xt + f * rows;
        for (i = 0; i < rows; i++)
            xcol[i] = p->X[i * cols + f];
        if (p->col_sorted && kv) {
            uint32_t* dst = p->col_sorted + f * rows;
            for (i = 0; i < rows; i++) {
                kv[i].key = xcol[i];
                kv[i].row = (uint32_t)i;
                kv[i].pad = 0u;
            }
            if (rows >= 256u && tmp && dyn_ml_kv_radix_buf(kv, rows, tmp) == 0) {
                /* sorted */
            } else {
                size_t lim = 0, t;
                for (t = rows; t > 1u; t >>= 1)
                    lim++;
                dyn_ml_kv_sort_r(kv, rows, 0u, 2u * lim + 1u);
            }
            for (i = 0; i < rows; i++)
                dst[i] = kv[i].row;
        }
    }
    free(kv);
    free(tmp);
}

/* Parallel boosting prediction update */
typedef struct {
    const dyn_tree_t* tr;
    const double* X;
    double* pred;
    size_t rows, cols, n_out, k;
    double lr;
    int missing;
} boost_pred_upd_t;

static void boost_pred_upd_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    const boost_pred_upd_t* p = (const boost_pred_upd_t*)arg;
    size_t i0 = (p->rows * (size_t)worker) / (size_t)nworkers;
    size_t i1 = (p->rows * (size_t)(worker + 1u)) / (size_t)nworkers;
    const dyn_tree_t* tr = p->tr;
    const double* X = p->X;
    double* pred = p->pred;
    size_t cols = p->cols, n_out = p->n_out, k = p->k, i;
    double lr = p->lr;

    (void)bar;
    if (p->missing) {
        if (n_out == 1u) {
            for (i = i0; i < i1; i++)
                pred[i] += lr * dyn_tree_predict_row_missing(tr, X + i * cols);
        } else {
            for (i = i0; i < i1; i++)
                pred[i * n_out + k] += lr * dyn_tree_predict_row_missing(tr, X + i * cols);
        }
    } else {
        if (n_out == 1u) {
            for (i = i0; i < i1; i++)
                pred[i] += lr * dyn_tree_predict_row(tr, X + i * cols);
        } else {
            for (i = i0; i < i1; i++)
                pred[i * n_out + k] += lr * dyn_tree_predict_row(tr, X + i * cols);
        }
    }
}

/* Parallel RandomForest training context (worker-safe: zero QuickJS calls!) */
typedef struct {
    dyn_tree_t* trees;
    const double* X;
    const double* Xt;
    const uint32_t* col_sorted;
    const double* y;
    const double* w;
    const double* classes;
    const uint8_t* cls_of;
    const dyn_hist_t* hist;
    const uint64_t* tree_seeds;
    dyn_tree_opts_t opt;
    size_t rows, cols, n_classes, n_trees, hstride;
    _Atomic int cancel_flag;
    // 0 ok, 1 nomem, 2 intr
    int err_part[64];
} rf_par_t;

static int rf_par_poll_worker0(void* ud)
{
    rf_par_t* p = (rf_par_t*)ud;
    if (atomic_load_explicit(&p->cancel_flag, memory_order_relaxed))
        return 1;
    if (dyn_fiber_cancel_state() > 0) {
        atomic_store_explicit(&p->cancel_flag, 1, memory_order_relaxed);
        return 1;
    }
    return 0;
}

static int rf_par_poll_helper(void* ud)
{
    const rf_par_t* p = (const rf_par_t*)ud;
    return atomic_load_explicit(&p->cancel_flag, memory_order_relaxed) != 0;
}

static void rf_train_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    rf_par_t* p = (rf_par_t*)arg;
    size_t rows = p->rows, cols = p->cols, n_classes = p->n_classes;
    uint32_t* idx = (uint32_t*)malloc(rows * sizeof(uint32_t));
    uint32_t* scratch = (uint32_t*)malloc(rows * sizeof(uint32_t));
    uint32_t* best_order = (uint32_t*)malloc(rows * sizeof(uint32_t));
    uint32_t* feat = (uint32_t*)malloc(cols * sizeof(uint32_t));
    double* cnt_l = (double*)malloc(n_classes * sizeof(double));
    double* cnt_r = (double*)malloc(n_classes * sizeof(double));
    double* cnt_tot = (double*)malloc(n_classes * sizeof(double));
    dyn_tree_kv_t* kv = p->hist ? NULL : (dyn_tree_kv_t*)malloc(rows * sizeof(*kv));
    dyn_tree_kv_t* kv_tmp = (p->hist || rows < 256u) ? NULL : (dyn_tree_kv_t*)malloc(rows * sizeof(*kv_tmp));
    uint32_t* row_mult = (p->hist || !p->col_sorted) ? NULL : (uint32_t*)calloc(rows, sizeof(uint32_t));
    double* hbuf = p->hist ? (double*)calloc(dyn_sat_mul(p->hist->max_bins + 1u, p->hstride), sizeof(double)) : NULL;
    uint32_t* hnext = p->hist ? (uint32_t*)malloc((p->hist->max_bins + 2u) * sizeof(uint32_t)) : NULL;
    dyn_tree_work_t wk;
    uint64_t M = dyn_fastmod_M((uint64_t)rows);
    size_t ti, i;

    (void)bar;
    p->err_part[worker] = 0;
    if (!idx || !scratch || !best_order || !feat || !cnt_l || !cnt_r || !cnt_tot
        || (!p->hist && !kv) || (p->hist && (!hbuf || !hnext))) {
        p->err_part[worker] = 1;
        goto cleanup;
    }

    memset(&wk, 0, sizeof(wk));
    wk.scratch = scratch;
    wk.feat = feat;
    wk.cnt_l = cnt_l;
    wk.cnt_r = cnt_r;
    wk.cnt_tot = cnt_tot;
    wk.kv = kv;
    wk.kv_tmp = kv_tmp;
    wk.best_order = best_order;
    wk.row_mult = row_mult;
    wk.hist = p->hist;
    wk.hbuf = hbuf;
    wk.hnext = hnext;
    wk.hstride = p->hstride;
    wk.w = p->w;
    wk.cls_of = p->cls_of;
    wk.Xt = p->Xt;
    wk.col_sorted = p->col_sorted;
    wk.no_par = 1;
    wk.unique_rows = 0;

    for (ti = (size_t)worker; ti < p->n_trees; ti += (size_t)nworkers) {
        uint64_t trng = p->tree_seeds[ti];
        int intr = 0;
        if (atomic_load_explicit(&p->cancel_flag, memory_order_relaxed)) {
            p->err_part[worker] = 2;
            break;
        }
        for (i = 0; i < rows; i++) {
            uint64_t draw = dyn_splitmix64(&trng);
            idx[i] = (uint32_t)(rows == 1u ? 0u : dyn_fastmod(draw, M, (uint64_t)rows));
        }
        if (dyn_tree_fit(&p->trees[ti], p->X, p->y, rows, cols,
                p->classes, n_classes, &p->opt, &trng, idx, rows, &wk,
                worker == 0u ? rf_par_poll_worker0 : rf_par_poll_helper,
                p, &intr)
            != 0) {
            p->err_part[worker] = intr ? 2 : 1;
            atomic_store_explicit(&p->cancel_flag, 1, memory_order_relaxed);
            break;
        }
    }

cleanup:
    free(idx);
    free(scratch);
    free(best_order);
    free(feat);
    free(cnt_l);
    free(cnt_r);
    free(cnt_tot);
    free(kv);
    free(kv_tmp);
    free(row_mult);
    free(hbuf);
    free(hnext);
}

static int dyn_forest_learn(JSContext* ctx, dyn_forest_t* m, const double* X,
    const double* y, size_t rows, size_t cols,
    const double* w)
{
    dyn_tree_t* trees = NULL;
    uint32_t *idx = NULL, *scratch = NULL, *feat = NULL, *train = NULL;
    uint8_t* isval = NULL;
    dyn_tree_kv_t *kv = NULL, *kv_tmp = NULL;
    uint32_t *best_order = NULL, *col_sorted = NULL, *row_mult = NULL;
    double *Xt = NULL, *h_stack = NULL;
    uint32_t* ps_buf = NULL;
    uint8_t* ps_side = NULL;
    size_t h_stack_cap = 0;
    double *cnt_l = NULL, *cnt_r = NULL, *cnt_tot = NULL, *classes = NULL;
    double *resid = NULL, *pred = NULL, *hess = NULL, *raw_base = NULL;
    double *lnum = NULL, *lden = NULL, *hbuf = NULL, *binvals = NULL;
    size_t lnum_cap = 0;
    uint32_t* hnext = NULL;
    uint8_t* cls_of = NULL;
    size_t n_classes = 1, i, use_n, n_out = 1, n_alloc, rounds, n_keep;
    uint64_t rng = m->seed;
    dyn_tree_opts_t opt = m->opt;
    dyn_hist_t hist = { 0 };
    dyn_tree_work_t work = { 0 };
    int have_hist = 0, rc = -1;

    if (m->classifier) {
        n_classes = dyn_ml_classes(ctx, y, rows, &classes);
        if (n_classes == 0)
            return -1;
        if (n_classes > 256) {
            free(classes);
            JS_ThrowRangeError(ctx,
                "ml.fit: tree models support at most 256 classes, found %u",
                (unsigned)n_classes);
            return -1;
        }
    }
    rounds = m->n_rounds;
    if (m->boosting && m->classifier) {
        if (n_classes < 2) {
            free(classes);
            JS_ThrowTypeError(ctx, "ml.fit: %s needs at least two classes in y, "
                                   "found %u",
                opt.newton ? "XGBClassifier"
                           : "GradientBoostingClassifier",
                (unsigned)n_classes);
            return -1;
        }
        n_out = (n_classes == 2) ? 1 : n_classes;
    }
    if (m->boosting && n_out && rounds > SIZE_MAX / n_out) {
        JS_ThrowRangeError(ctx, "ml.fit: allocation size overflow");
        goto done;
    }
    n_alloc = m->boosting ? rounds * n_out : rounds;
    if (n_alloc > SIZE_MAX / sizeof(dyn_tree_t) || rows > SIZE_MAX / sizeof(dyn_tree_kv_t) || rows > SIZE_MAX / sizeof(uint32_t) || cols > SIZE_MAX / sizeof(uint32_t) || n_classes > SIZE_MAX / sizeof(double)) {
        JS_ThrowRangeError(ctx, "ml.fit: allocation size overflow");
        goto done;
    }
    n_keep = n_alloc;
    trees = (dyn_tree_t*)calloc(n_alloc ? n_alloc : 1, sizeof(*trees));
    if (opt.classifier && classes) {
        cls_of = (uint8_t*)malloc(rows ? rows : 1u);
        if (cls_of) {
            for (i = 0; i < rows; i++)
                cls_of[i] = (uint8_t)forest_find_class(classes, n_classes, y[i]);
        }
    }
    if (m->boosting || opt.newton) {
        if (rows > (SIZE_MAX / sizeof(double)) / n_out) {
            JS_ThrowRangeError(ctx, "ml.fit: data too large for boosting");
            goto done;
        }
        resid = (double*)malloc(rows * sizeof(double));
        pred = (double*)malloc(rows * n_out * sizeof(double));
        raw_base = (double*)calloc(n_out, sizeof(double));
        if (m->classifier || opt.newton)
            hess = (double*)malloc(rows * sizeof(double));
    }
    if (opt.newton) {
        isval = (uint8_t*)calloc(rows, sizeof(uint8_t));
        train = (uint32_t*)malloc(rows * sizeof(uint32_t));
    }
    if (!trees || (opt.classifier && classes && !cls_of)
        || (opt.newton && (!isval || !train))
        || ((m->boosting || opt.newton) && (!resid || !pred || !raw_base))
        || ((m->boosting || opt.newton) && (m->classifier || opt.newton) && !hess)) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }

    if (opt.max_features == 0 && m->n_rounds > 1 && !m->boosting) {
        double r = m->classifier ? sqrt((double)cols) : (double)cols / 3.0;
        size_t v = (size_t)(r + 0.5);
        opt.max_features = v ? v : 1;
    }

    /* Build shared histogram once (and immediately free temporary kv/binvals!) */
    if (opt.max_bins) {
        size_t payload = (opt.classifier && n_classes > 2) ? n_classes : 2;
        size_t stride = 1u + payload + ((w && !opt.newton) ? 1u : 0u);
        kv = (dyn_tree_kv_t*)malloc(rows * sizeof(*kv));
        binvals = (double*)malloc(rows * sizeof(double));
        if (!kv || !binvals) {
            JS_ThrowOutOfMemory(ctx);
            goto done;
        }
        if (dyn_hist_build(&hist, X, rows, cols, opt.max_bins, kv, binvals,
                opt.newton ? NULL : w)) {
            JS_ThrowOutOfMemory(ctx);
            goto done;
        }
        free(kv);
        kv = NULL;
        free(binvals);
        binvals = NULL;
        have_hist = 1;
        work.hist = &hist;
        work.hstride = stride;
    } else if (rows >= 64u) {
        /* Exact mode: build shared transposed Xt and pre-sorted col_sorted once in parallel */
        size_t xt_bytes = dyn_sat_mul3(cols, rows, sizeof(double));
        size_t cs_bytes = dyn_sat_mul3(cols, rows, sizeof(uint32_t));
        if (xt_bytes + cs_bytes <= ((size_t)64u << 20)) {
            Xt = (double*)malloc(xt_bytes);
            col_sorted = (uint32_t*)malloc(cs_bytes);
            if (Xt) {
                exact_prep_par_t ep;
                unsigned nw = (cols >= 4u && rows * cols >= 16384u)
                    ? mlk_par_plan(cols, 2u, 16u)
                    : 1u;
                ep.X = X;
                ep.Xt = Xt;
                ep.col_sorted = col_sorted;
                ep.rows = rows;
                ep.cols = cols;
                mlk_par_run(nw, exact_prep_worker, &ep);
            } else {
                free(col_sorted);
                col_sorted = NULL;
            }
        }
    }

    /* Fast path: Parallel RandomForest training (deterministic per-tree seeds) */
    if (!m->boosting && !opt.newton && rounds > 1u) {
        uint64_t* tree_seeds = (uint64_t*)malloc(rounds * sizeof(uint64_t));
        unsigned nw = mlk_par_plan(rounds, 1u, 16u);
        if (!tree_seeds) {
            JS_ThrowOutOfMemory(ctx);
            goto done;
        }
        for (i = 0; i < rounds; i++)
            tree_seeds[i] = dyn_splitmix64(&rng);
        /* Cap worker count so per-worker scratch stays compact on huge row counts */
        {
            size_t per_w = rows * (have_hist ? 12u : 48u);
            while (nw > 1u && (size_t)nw * per_w > ((size_t)32u << 20))
                nw /= 2u;
        }
        if (nw > 16u)
            nw = 16u;
        {
            rf_par_t rp;
            unsigned tw, nw_used;
            int any_nomem = 0, any_intr = 0;
            memset(&rp, 0, sizeof(rp));
            rp.trees = trees;
            rp.X = X;
            rp.Xt = Xt;
            rp.col_sorted = col_sorted;
            rp.y = y;
            rp.w = w;
            rp.classes = classes;
            rp.cls_of = cls_of;
            rp.hist = have_hist ? &hist : NULL;
            rp.tree_seeds = tree_seeds;
            rp.opt = opt;
            rp.rows = rows;
            rp.cols = cols;
            rp.n_classes = n_classes;
            rp.n_trees = rounds;
            rp.hstride = work.hstride;
            atomic_init(&rp.cancel_flag, 0);

            nw_used = mlk_par_run(nw, rf_train_worker, &rp);
            free(tree_seeds);
            for (tw = 0u; tw < nw_used; tw++) {
                if (rp.err_part[tw] == 1)
                    any_nomem = 1;
                else if (rp.err_part[tw] == 2)
                    any_intr = 1;
            }
            if (any_intr) {
                if (!JS_CheckInterrupt(ctx))
                    JS_ThrowInternalError(ctx, "interrupted");
                goto done;
            }
            if (any_nomem) {
                JS_ThrowOutOfMemory(ctx);
                goto done;
            }
        }
        goto commit_model;
    }

    /* Sequential-tree path (DecisionTree, GBDT, XGB) — parallelized inside each tree & step */
    idx = (uint32_t*)malloc(rows * sizeof(uint32_t));
    scratch = (uint32_t*)malloc(rows * sizeof(uint32_t));
    best_order = (uint32_t*)malloc(rows * sizeof(uint32_t));
    feat = (uint32_t*)malloc(cols * sizeof(uint32_t));
    cnt_l = (double*)malloc(n_classes * sizeof(double));
    cnt_r = (double*)malloc(n_classes * sizeof(double));
    cnt_tot = (double*)malloc(n_classes * sizeof(double));
    if (!have_hist) {
        kv = (dyn_tree_kv_t*)malloc(rows * sizeof(*kv));
        if (rows >= 256u)
            kv_tmp = (dyn_tree_kv_t*)malloc(rows * sizeof(*kv_tmp));
        if (col_sorted)
            row_mult = (uint32_t*)calloc(rows, sizeof(uint32_t));
    } else {
        hbuf = (double*)calloc(dyn_sat_mul(hist.max_bins + 1u, work.hstride), sizeof(double));
        hnext = (uint32_t*)malloc((hist.max_bins + 2u) * sizeof(uint32_t));
    }
    if (!idx || !scratch || !best_order || !feat || !cnt_l || !cnt_r || !cnt_tot
        || (!have_hist && !kv) || (have_hist && (!hbuf || !hnext))) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }

    work.w = opt.newton ? NULL : w;
    work.cls_of = cls_of;
    work.scratch = scratch;
    work.feat = feat;
    work.cnt_l = cnt_l;
    work.cnt_r = cnt_r;
    work.cnt_tot = cnt_tot;
    work.kv = kv;
    work.kv_tmp = kv_tmp;
    work.best_order = best_order;
    work.row_mult = row_mult;
    work.hbuf = hbuf;
    work.hnext = hnext;
    work.Xt = Xt;
    work.col_sorted = col_sorted;
    work.no_par = 0;
    work.unique_rows = 1;

    if (m->boosting) {
        if (have_hist && rows >= 32u) {
            size_t dlim = opt.max_depth ? opt.max_depth : 24u;
            size_t levels = (dlim + 1u < 24u) ? (dlim + 1u) : 24u;
            size_t fstride = (hist.max_bins + 1u) * work.hstride;
            size_t tot_elems = dyn_sat_mul3(levels, cols, fstride);
            size_t tot_bytes = dyn_sat_mul(tot_elems, sizeof(double));
            if (levels >= 2u && tot_bytes <= ((size_t)16u << 20)) {
                h_stack = (double*)malloc(tot_bytes);
                if (h_stack)
                    h_stack_cap = tot_elems;
            }
        } else if (!have_hist && col_sorted && Xt && rows >= 64u) {
            size_t ps_bytes = dyn_sat_mul3(cols, rows, sizeof(uint32_t));
            if (ps_bytes <= ((size_t)32u << 20)) {
                ps_buf = (uint32_t*)malloc(ps_bytes);
                ps_side = (uint8_t*)malloc(rows);
                if (!ps_buf || !ps_side) {
                    free(ps_buf);
                    free(ps_side);
                    ps_buf = NULL;
                    ps_side = NULL;
                }
            }
        }
    }
    work.h_stack = h_stack;
    work.h_stack_cap = h_stack_cap;
    work.ps_buf = ps_buf;
    work.ps_side = ps_side;

    if (opt.newton) {
        dyn_tree_opts_t topt = opt;
        size_t r, k, ntrain, nval = 0, kept = rounds, since = 0, best_round = 0;
        double best_loss = 0.0;
        int have_best = 0;

        topt.classifier = 0;
        dyn_boost_init_base(m->classifier, n_out, y, rows, classes, w,
            raw_base, pred);

        if (m->early_stop && m->val_frac > 0.0 && rows >= 4) {
            nval = (size_t)((double)rows * m->val_frac + 0.5);
            if (nval < 1)
                nval = 1;
            if (nval > rows / 2)
                nval = rows / 2;
            for (i = 0; i < rows; i++)
                idx[i] = (uint32_t)i;
            for (i = 0; i < nval; i++) {
                size_t j = i + (size_t)(dyn_splitmix64(&rng) % (uint64_t)(rows - i));
                uint32_t tmp = idx[i];
                idx[i] = idx[j];
                idx[j] = tmp;
            }
            for (i = 0; i < nval; i++)
                isval[idx[i]] = 1;
        }
        ntrain = 0;
        for (i = 0; i < rows; i++)
            if (!isval[i])
                train[ntrain++] = (uint32_t)i;

        use_n = (size_t)((double)ntrain * m->subsample + 0.5);
        if (use_n < 1)
            use_n = 1;
        if (use_n > ntrain)
            use_n = ntrain;

        for (r = 0; r < rounds; r++) {
            memcpy(idx, train, ntrain * sizeof(uint32_t));
            if (use_n < ntrain) {
                for (i = 0; i < use_n; i++) {
                    size_t j = i + (size_t)(dyn_splitmix64(&rng) % (uint64_t)(ntrain - i));
                    uint32_t tmp = idx[i];
                    idx[i] = idx[j];
                    idx[j] = tmp;
                }
            }
            for (k = 0; k < n_out; k++) {
                dyn_tree_t* tr = &trees[r * n_out + k];
                size_t ncand = (size_t)((double)cols * m->colsample + 0.5);
                if (ncand < 1)
                    ncand = 1;
                if (ncand > cols)
                    ncand = cols;
                for (i = 0; i < cols; i++)
                    feat[i] = (uint32_t)i;
                if (ncand < cols) {
                    for (i = 0; i < ncand; i++) {
                        size_t j = i + (size_t)(dyn_splitmix64(&rng) % (uint64_t)(cols - i));
                        uint32_t tmp = feat[i];
                        feat[i] = feat[j];
                        feat[j] = tmp;
                    }
                }
                work.n_cand = ncand;
                dyn_xgb_grad_hess(m->classifier, n_out, k, pred, y, classes, w,
                    rows, resid, hess);
                work.grad = resid;
                work.hess = hess;
                if (dyn_tree_fit_one(ctx, tr, X, resid, rows, cols, NULL, 1,
                        &topt, &rng, idx, use_n, &work))
                    goto done;
                {
                    boost_pred_upd_t up;
                    unsigned nw = (rows >= 4096u) ? mlk_par_plan(rows, 2048u, 0u) : 1u;
                    up.tr = tr;
                    up.X = X;
                    up.pred = pred;
                    up.rows = rows;
                    up.cols = cols;
                    up.n_out = n_out;
                    up.k = k;
                    up.lr = m->lr;
                    up.missing = 1;
                    mlk_par_run(nw, boost_pred_upd_worker, &up);
                }
            }
            if (nval) {
                double loss = dyn_xgb_val_loss(m->classifier, n_out, pred, y,
                    classes, isval, rows);
                if (!have_best || loss < best_loss - 1e-12) {
                    best_loss = loss;
                    best_round = r + 1;
                    have_best = 1;
                    since = 0;
                } else if (++since >= m->early_stop) {
                    break;
                }
            }
        }
        if (have_best)
            kept = best_round;
        n_keep = kept * n_out;
        m->best_rounds = kept;
    } else if (m->boosting) {
        dyn_tree_opts_t topt = opt;
        size_t r, k;
        topt.classifier = 0;
        dyn_boost_init_base(m->classifier, n_out, y, rows, classes, w,
            raw_base, pred);
        use_n = (size_t)((double)rows * m->subsample + 0.5);
        if (use_n < 1)
            use_n = 1;
        if (use_n > rows)
            use_n = rows;
        for (r = 0; r < rounds; r++) {
            for (i = 0; i < rows; i++)
                idx[i] = (uint32_t)i;
            if (use_n < rows) {
                for (i = 0; i < use_n; i++) {
                    size_t j = i + (size_t)(dyn_splitmix64(&rng) % (uint64_t)(rows - i));
                    uint32_t t = idx[i];
                    idx[i] = idx[j];
                    idx[j] = t;
                }
            }
            for (k = 0; k < n_out; k++) {
                dyn_tree_t* tr = &trees[r * n_out + k];
                double scale = 1.0;
                if (!m->classifier) {
                    for (i = 0; i < rows; i++)
                        resid[i] = y[i] - pred[i];
                } else if (n_out == 1) {
                    double cls1 = classes[1];
                    for (i = 0; i < rows; i++) {
                        double p = 1.0 / (1.0 + exp(-pred[i]));
                        resid[i] = ((y[i] == cls1) ? 1.0 : 0.0) - p;
                        hess[i] = p * (1.0 - p);
                    }
                } else {
                    double clsk = classes[k];
                    for (i = 0; i < rows; i++) {
                        const double* f = pred + i * n_out;
                        double mx = f[0], s = 0.0, ek = 0.0, p;
                        size_t j;
                        for (j = 1u; j < n_out; j++)
                            if (f[j] > mx)
                                mx = f[j];
                        for (j = 0; j < n_out; j++) {
                            double e = exp(f[j] - mx);
                            if (j == k)
                                ek = e;
                            s += e;
                        }
                        p = ek / s;
                        resid[i] = ((y[i] == clsk) ? 1.0 : 0.0) - p;
                        hess[i] = fabs(resid[i]) * (1.0 - fabs(resid[i]));
                    }
                    scale = (double)(n_out - 1) / (double)n_out;
                }
                if (dyn_tree_fit_one(ctx, tr, X, resid, rows, cols, NULL, 1,
                        &topt, &rng, idx, use_n, &work))
                    goto done;
                if (m->classifier) {
                    if (tr->n_nodes > lnum_cap) {
                        double *nn, *dd;
                        size_t want = lnum_cap ? lnum_cap : 16;
                        while (want < tr->n_nodes && want <= SIZE_MAX / 16)
                            want *= 2;
                        if (want < tr->n_nodes)
                            want = tr->n_nodes;
                        nn = (double*)realloc(lnum, want * sizeof(double));
                        if (!nn) {
                            JS_ThrowOutOfMemory(ctx);
                            goto done;
                        }
                        lnum = nn;
                        dd = (double*)realloc(lden, want * sizeof(double));
                        if (!dd) {
                            JS_ThrowOutOfMemory(ctx);
                            goto done;
                        }
                        lden = dd;
                        lnum_cap = want;
                    }
                    dyn_boost_leaf_newton(tr, X, cols, resid, hess, w, idx,
                        use_n, scale, lnum, lden);
                }
                {
                    boost_pred_upd_t up;
                    unsigned nw = (rows >= 4096u) ? mlk_par_plan(rows, 2048u, 0u) : 1u;
                    up.tr = tr;
                    up.X = X;
                    up.pred = pred;
                    up.rows = rows;
                    up.cols = cols;
                    up.n_out = n_out;
                    up.k = k;
                    up.lr = m->lr;
                    up.missing = 0;
                    mlk_par_run(nw, boost_pred_upd_worker, &up);
                }
            }
        }
    } else {
        /* Single DecisionTree (rounds == 1) */
        for (i = 0; i < rows; i++)
            idx[i] = (uint32_t)i;
        if (dyn_tree_fit_one(ctx, &trees[0], X, y, rows, cols, classes,
                n_classes, &opt, &rng, idx, rows, &work))
            goto done;
    }

commit_model:
    if (m->trees) {
        for (i = 0; i < m->n_trees; i++)
            dyn_tree_free(&m->trees[i]);
        free(m->trees);
    }
    free(m->classes);
    free(m->raw_base);
    for (i = n_keep; i < n_alloc; i++)
        dyn_tree_free(&trees[i]);
    m->trees = trees;
    m->classes = classes;
    m->n_classes = n_classes;
    m->n_features = cols;
    m->n_trees = n_keep;
    m->n_out = m->boosting ? n_out : 0;
    m->raw_base = raw_base;
    m->fitted = 1;
    m->opt.max_features = opt.max_features;
    if (!opt.newton)
        m->best_rounds = rounds;
    trees = NULL;
    classes = NULL;
    raw_base = NULL;
    rc = 0;
done:
    if (trees) {
        for (i = 0; i < n_alloc; i++)
            dyn_tree_free(&trees[i]);
        free(trees);
    }
    free(classes);
    free(idx);
    free(scratch);
    free(kv);
    free(kv_tmp);
    free(best_order);
    free(feat);
    free(cnt_l);
    free(cnt_r);
    free(cnt_tot);
    free(resid);
    free(pred);
    free(hess);
    free(raw_base);
    free(lnum);
    free(lden);
    free(hbuf);
    free(binvals);
    free(hnext);
    free(isval);
    free(train);
    free(cls_of);
    free(Xt);
    free(col_sorted);
    free(row_mult);
    free(h_stack);
    free(ps_buf);
    free(ps_side);
    if (have_hist)
        dyn_hist_free(&hist);
    return rc;
}

JSValue dyn_forest_fit(JSContext* ctx, JSValueConst this_val, int argc,
    JSValueConst* argv, JSClassID class_id,
    int newton)
{
    dyn_forest_t* m;
    dyn_matrix_t mx = { 0 };
    double *y = NULL, *w = NULL;
    JSValueConst rows_arg, cols_arg;

    if (argc < 2)
        return JS_ThrowTypeError(ctx, "ml.fit: fit(X, y) requires two arguments");
    rows_arg = argc > 2 ? argv[2] : JS_UNDEFINED;
    cols_arg = argc > 3 ? argv[3] : JS_UNDEFINED;
    if (dyn_ml_ingest_Xy_ex(ctx, argv[0], argv[1], rows_arg, cols_arg,
            argc, argv, 2, &mx, &y, &w, newton))
        return JS_EXCEPTION;
    if (mx.cols > (size_t)INT32_MAX) {
        dyn_matrix_free(&mx);
        free(y);
        free(w);
        return JS_ThrowRangeError(ctx, "ml.fit: too many columns for a tree model");
    }
    m = (dyn_forest_t*)dyn_res_native(ctx, this_val, class_id);
    if (!m) {
        dyn_matrix_free(&mx);
        free(y);
        free(w);
        return JS_EXCEPTION;
    }
    dyn_fiber_offload();
    if (dyn_forest_learn(ctx, m, mx.data, y, mx.rows, mx.cols, w)) {
        dyn_matrix_free(&mx);
        free(y);
        free(w);
        return JS_EXCEPTION;
    }
    free(w);
    dyn_matrix_free(&mx);
    free(y);
    return JS_DupValue(ctx, this_val);
}

static inline double dyn_forest_raw_score(const dyn_forest_t* m, const double* x,
    size_t k)
{
    double acc = m->raw_base[k];
    size_t r, rounds = m->n_out ? m->n_trees / m->n_out : 0;
    double lr = m->lr;
    size_t n_out = m->n_out;
    if (m->opt.newton) {
        for (r = 0; r < rounds; r++)
            acc += lr * dyn_tree_predict_row_missing(&m->trees[r * n_out + k], x);
        return acc;
    }
    for (r = 0; r < rounds; r++)
        acc += lr * dyn_tree_predict_row(&m->trees[r * n_out + k], x);
    return acc;
}

typedef struct {
    const dyn_forest_t* m;
    const double* X;
    double* out;
    size_t rows;
    // 0 = predict, 1 = predictProba, 2 = apply
    int mode;
} forest_pred_par_t;

static void forest_pred_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    const forest_pred_par_t* p = (const forest_pred_par_t*)arg;
    const dyn_forest_t* m = p->m;
    const double* X = p->X;
    double* out = p->out;
    size_t cols = m->n_features, n_trees = m->n_trees, nc = m->n_classes;
    size_t i0 = (p->rows * (size_t)worker) / (size_t)nworkers;
    size_t i1 = (p->rows * (size_t)(worker + 1u)) / (size_t)nworkers;
    double votes[256];
    size_t i, ti, c;

    (void)bar;
    if (p->mode == 2) {
        for (i = i0; i < i1; i++) {
            const double* xi = X + i * cols;
            double* oi = out + i * n_trees;
            if (m->opt.newton) {
                for (ti = 0; ti < n_trees; ti++)
                    oi[ti] = (double)dyn_tree_leaf_index_missing(&m->trees[ti], xi);
            } else {
                for (ti = 0; ti < n_trees; ti++)
                    oi[ti] = (double)dyn_tree_leaf_index(&m->trees[ti], xi, cols);
            }
        }
        return;
    }

    if (p->mode == 1) {
        double inv_nt = n_trees ? (1.0 / (double)n_trees) : 1.0;
        for (i = i0; i < i1; i++) {
            const double* xi = X + i * cols;
            double* oi = out + i * nc;
            if (m->boosting) {
                if (m->n_out == 1u) {
                    double pr = 1.0 / (1.0 + exp(-dyn_forest_raw_score(m, xi, 0)));
                    oi[0] = 1.0 - pr;
                    oi[1] = pr;
                } else {
                    double mxf = 0.0, s = 0.0, inv_s;
                    for (c = 0; c < nc; c++) {
                        oi[c] = dyn_forest_raw_score(m, xi, c);
                        if (c == 0u || oi[c] > mxf)
                            mxf = oi[c];
                    }
                    for (c = 0; c < nc; c++) {
                        oi[c] = exp(oi[c] - mxf);
                        s += oi[c];
                    }
                    inv_s = 1.0 / s;
                    for (c = 0; c < nc; c++)
                        oi[c] *= inv_s;
                }
            } else {
                memset(oi, 0, nc * sizeof(double));
                for (ti = 0; ti < n_trees; ti++) {
                    const dyn_tree_t* t = &m->trees[ti];
                    uint32_t leaf;
                    if (t->n_classes != nc || !t->proba)
                        continue;
                    leaf = dyn_tree_leaf_index(t, xi, cols);
                    for (c = 0; c < nc; c++)
                        oi[c] += t->proba[(size_t)leaf * nc + c];
                }
                for (c = 0; c < nc; c++)
                    oi[c] *= inv_nt;
            }
        }
        return;
    }

    /* mode == 0: predict */
    if (m->boosting && m->classifier) {
        for (i = i0; i < i1; i++) {
            const double* xi = X + i * cols;
            size_t k, best = 0;
            double bestf = 0.0;
            for (k = 0; k < m->n_out; k++) {
                double f = dyn_forest_raw_score(m, xi, k);
                if (k == 0u || f > bestf) {
                    bestf = f;
                    best = k;
                }
            }
            out[i] = (m->n_out == 1u) ? m->classes[bestf > 0.0 ? 1u : 0u]
                                      : m->classes[best];
        }
    } else if (m->boosting) {
        double base0 = m->raw_base[0], lr = m->lr;
        if (m->opt.newton) {
            for (i = i0; i < i1; i++) {
                const double* xi = X + i * cols;
                double acc = base0;
                for (ti = 0; ti < n_trees; ti++)
                    acc += lr * dyn_tree_predict_row_missing(&m->trees[ti], xi);
                out[i] = acc;
            }
        } else {
            for (i = i0; i < i1; i++) {
                const double* xi = X + i * cols;
                double acc = base0;
                for (ti = 0; ti < n_trees; ti++)
                    acc += lr * dyn_tree_predict_row(&m->trees[ti], xi);
                out[i] = acc;
            }
        }
    } else if (!m->classifier) {
        double inv_nt = n_trees ? (1.0 / (double)n_trees) : 1.0;
        for (i = i0; i < i1; i++) {
            const double* xi = X + i * cols;
            double acc = 0.0;
            for (ti = 0; ti < n_trees; ti++)
                acc += dyn_tree_predict_row(&m->trees[ti], xi);
            out[i] = acc * inv_nt;
        }
    } else if (n_trees == 1u && m->trees[0].n_classes != nc) {
        const dyn_tree_t* t0 = &m->trees[0];
        for (i = i0; i < i1; i++)
            out[i] = dyn_tree_predict_row(t0, X + i * cols);
    } else {
        for (i = i0; i < i1; i++) {
            const double* xi = X + i * cols;
            size_t best = 0;
            memset(votes, 0, nc * sizeof(double));
            for (ti = 0; ti < n_trees; ti++) {
                const dyn_tree_t* t = &m->trees[ti];
                uint32_t leaf;
                if (t->n_classes != nc || !t->proba) {
                    double lab = dyn_tree_predict_row(t, xi);
                    votes[forest_find_class(m->classes, nc, lab)] += 1.0;
                    continue;
                }
                leaf = dyn_tree_leaf_index(t, xi, cols);
                for (c = 0; c < nc; c++)
                    votes[c] += t->proba[(size_t)leaf * nc + c];
            }
            for (c = 1u; c < nc; c++)
                if (votes[c] > votes[best])
                    best = c;
            out[i] = m->classes[best];
        }
    }
}

static JSValue dyn_forest_predict_impl(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv,
    JSClassID class_id, int into)
{
    dyn_forest_t* m;
    dyn_matrix_t mx = { 0 };
    dyn_csr_t* S = NULL;
    dyn_ml_row_src rs = { 0 };
    double* out = NULL;
    size_t rows, i, ti, c;
    int as_f64 = 0;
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
    m = (dyn_forest_t*)dyn_res_native(ctx, this_val, class_id);
    if (!m) {
        dyn_matrix_free(&mx);
        return JS_EXCEPTION;
    }
    if (!m->fitted) {
        dyn_matrix_free(&mx);
        return dyn_ml_throw_unfitted(ctx, this_val, "predict");
    }
    if ((S ? S->cols : mx.cols) != m->n_features) {
        dyn_matrix_free(&mx);
        return JS_ThrowTypeError(ctx, "ml.predict: X has %llu features, model expects %llu",
            (unsigned long long)(S ? S->cols : mx.cols),
            (unsigned long long)m->n_features);
    }
    rows = S ? S->rows : mx.rows;
    if (rows > SIZE_MAX / sizeof(double)) {
        dyn_matrix_free(&mx);
        return JS_ThrowRangeError(ctx, "ml.predict: allocation size overflow");
    }
    if (into) {
        if (dyn_ml_bind_out(ctx, argv[0], rows, &out)) {
            dyn_matrix_free(&mx);
            return JS_EXCEPTION;
        }
    } else {
        out = (double*)malloc((rows ? rows : 1u) * sizeof(double));
        if (!out) {
            dyn_matrix_free(&mx);
            return JS_ThrowOutOfMemory(ctx);
        }
    }
    dyn_fiber_offload();
    if (!S) {
        forest_pred_par_t p;
        size_t work = rows * (m->n_trees ? m->n_trees : 1u);
        unsigned nw = (work >= 16384u && rows >= 128u) ? mlk_par_plan(rows, 128u, 0u) : 1u;
        p.m = m;
        p.X = mx.data;
        p.out = out;
        p.rows = rows;
        p.mode = 0;
        mlk_par_run(nw, forest_pred_worker, &p);
    } else {
        double votes[256];
        if (dyn_ml_row_src_init(ctx, &rs, &mx, S)) {
            if (!into)
                free(out);
            dyn_matrix_free(&mx);
            return JS_EXCEPTION;
        }
        for (i = 0; i < rows; i++) {
            const double* xi = dyn_ml_row_at(&rs, i);
            if (m->boosting && m->classifier) {
                size_t k, best = 0;
                double bestf = 0.0;
                for (k = 0; k < m->n_out; k++) {
                    double f = dyn_forest_raw_score(m, xi, k);
                    if (k == 0 || f > bestf) {
                        bestf = f;
                        best = k;
                    }
                }
                out[i] = (m->n_out == 1) ? m->classes[bestf > 0.0 ? 1 : 0]
                                         : m->classes[best];
            } else if (m->boosting) {
                double acc = m->raw_base[0];
                for (ti = 0; ti < m->n_trees; ti++)
                    acc += m->lr * (m->opt.newton ? dyn_tree_predict_row_missing(&m->trees[ti], xi) : dyn_tree_predict_row(&m->trees[ti], xi));
                out[i] = acc;
            } else if (!m->classifier) {
                double acc = 0.0;
                for (ti = 0; ti < m->n_trees; ti++)
                    acc += dyn_tree_predict_row(&m->trees[ti], xi);
                out[i] = acc / (double)m->n_trees;
            } else {
                size_t best = 0;
                memset(votes, 0, m->n_classes * sizeof(double));
                for (ti = 0; ti < m->n_trees; ti++) {
                    const dyn_tree_t* t = &m->trees[ti];
                    uint32_t leaf;
                    if (t->n_classes != m->n_classes || !t->proba) {
                        double lab = dyn_tree_predict_row(t, xi);
                        votes[forest_find_class(m->classes, m->n_classes, lab)] += 1.0;
                        continue;
                    }
                    leaf = dyn_tree_leaf_index(t, xi, rs.cols);
                    for (c = 0; c < m->n_classes; c++)
                        votes[c] += t->proba[(size_t)leaf * m->n_classes + c];
                }
                for (c = 1; c < m->n_classes; c++)
                    if (votes[c] > votes[best])
                        best = c;
                out[i] = m->classes[best];
            }
        }
        dyn_ml_row_src_free(&rs);
    }
    dyn_matrix_free(&mx);
    if (into)
        return JS_NewInt64(ctx, (int64_t)rows);
    return dyn_ml_predict_result_take(ctx, out, rows, as_f64);
}

JSValue dyn_forest_predict(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv,
    JSClassID class_id)
{
    return dyn_forest_predict_impl(ctx, this_val, argc, argv, class_id, 0);
}

JSValue dyn_forest_predict_into(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv,
    JSClassID class_id)
{
    return dyn_forest_predict_impl(ctx, this_val, argc, argv, class_id, 1);
}

JSValue dyn_forest_predict_proba(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv,
    JSClassID class_id)
{
    dyn_forest_t* m;
    dyn_matrix_t mx = { 0 };
    dyn_csr_t* S = NULL;
    dyn_ml_row_src rs = { 0 };
    double* out = NULL;
    size_t rows, i, ti, c, k;
    JSValue result;
    JSValueConst rows_arg = argc > 1 ? argv[1] : JS_UNDEFINED;
    JSValueConst cols_arg = argc > 2 ? argv[2] : JS_UNDEFINED;

    if (JS_GetClassID(argv[0]) == dyn_csr_class_id) {
        S = dyn_ml_as_csr(ctx, argv[0]);
        if (!S)
            return JS_EXCEPTION;
    } else if (dyn_ml_ingest_X(ctx, argv[0], rows_arg, cols_arg, &mx)) {
        return JS_EXCEPTION;
    }
    m = (dyn_forest_t*)dyn_res_native(ctx, this_val, class_id);
    if (!m) {
        dyn_matrix_free(&mx);
        return JS_EXCEPTION;
    }
    if (!m->fitted) {
        dyn_matrix_free(&mx);
        return dyn_ml_throw_unfitted(ctx, this_val, "predictProba");
    }
    if (!m->classifier) {
        dyn_matrix_free(&mx);
        return JS_ThrowTypeError(ctx,
            "ml.predictProba: predictProba is for classifiers; this model predicts a number");
    }
    if ((S ? S->cols : mx.cols) != m->n_features) {
        dyn_matrix_free(&mx);
        return JS_ThrowTypeError(ctx, "ml.predictProba: X has %llu features, model expects %llu",
            (unsigned long long)(S ? S->cols : mx.cols),
            (unsigned long long)m->n_features);
    }
    rows = S ? S->rows : mx.rows;
    k = m->n_classes;
    out = (double*)calloc(dyn_sat_mul(rows, k ? k : 1), sizeof(double));
    if (!out) {
        dyn_matrix_free(&mx);
        return JS_ThrowOutOfMemory(ctx);
    }
    dyn_fiber_offload();
    if (!S) {
        forest_pred_par_t p;
        size_t work = rows * (m->n_trees ? m->n_trees : 1u);
        unsigned nw = (work >= 16384u && rows >= 128u) ? mlk_par_plan(rows, 128u, 0u) : 1u;
        p.m = m;
        p.X = mx.data;
        p.out = out;
        p.rows = rows;
        p.mode = 1;
        mlk_par_run(nw, forest_pred_worker, &p);
    } else {
        if (dyn_ml_row_src_init(ctx, &rs, &mx, S)) {
            free(out);
            dyn_matrix_free(&mx);
            return JS_EXCEPTION;
        }
        for (i = 0; i < rows; i++) {
            const double* xi = dyn_ml_row_at(&rs, i);
            if (m->boosting) {
                if (m->n_out == 1) {
                    double p = 1.0 / (1.0 + exp(-dyn_forest_raw_score(m, xi, 0)));
                    out[i * k + 0] = 1.0 - p;
                    out[i * k + 1] = p;
                } else {
                    double mxf = 0.0, s = 0.0;
                    for (c = 0; c < k; c++) {
                        out[i * k + c] = dyn_forest_raw_score(m, xi, c);
                        if (c == 0 || out[i * k + c] > mxf)
                            mxf = out[i * k + c];
                    }
                    for (c = 0; c < k; c++) {
                        out[i * k + c] = exp(out[i * k + c] - mxf);
                        s += out[i * k + c];
                    }
                    for (c = 0; c < k; c++)
                        out[i * k + c] /= s;
                }
                continue;
            }
            for (ti = 0; ti < m->n_trees; ti++) {
                const dyn_tree_t* t = &m->trees[ti];
                uint32_t leaf;
                if (t->n_classes != k || !t->proba)
                    continue;
                leaf = dyn_tree_leaf_index(t, xi, rs.cols);
                for (c = 0; c < k; c++)
                    out[i * k + c] += t->proba[(size_t)leaf * k + c];
            }
            for (c = 0; c < k; c++)
                out[i * k + c] /= (double)m->n_trees;
        }
        dyn_ml_row_src_free(&rs);
    }
    dyn_matrix_free(&mx);
    result = dyn_ml_matrix_to_js(ctx, out, rows, k, 0);
    free(out);
    return result;
}

JSValue dyn_forest_apply(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv,
    JSClassID class_id)
{
    dyn_forest_t* m;
    dyn_matrix_t mx = { 0 };
    double* out;
    size_t rows;
    JSValue result;
    JSValueConst rows_arg = argc > 1 ? argv[1] : JS_UNDEFINED;
    JSValueConst cols_arg = argc > 2 ? argv[2] : JS_UNDEFINED;

    if (dyn_ml_ingest_X(ctx, argv[0], rows_arg, cols_arg, &mx))
        return JS_EXCEPTION;
    m = (dyn_forest_t*)dyn_res_native(ctx, this_val, class_id);
    if (!m) {
        dyn_matrix_free(&mx);
        return JS_EXCEPTION;
    }
    if (!m->fitted) {
        dyn_matrix_free(&mx);
        return dyn_ml_throw_unfitted(ctx, this_val, "apply");
    }
    if (mx.cols != m->n_features) {
        dyn_matrix_free(&mx);
        return JS_ThrowTypeError(ctx, "ml.apply: X has %llu features, model expects %llu",
            (unsigned long long)mx.cols,
            (unsigned long long)m->n_features);
    }
    rows = mx.rows;
    out = (double*)malloc(dyn_sat_mul3(rows, m->n_trees ? m->n_trees : 1, sizeof(double)));
    if (!out) {
        dyn_matrix_free(&mx);
        return JS_ThrowOutOfMemory(ctx);
    }
    dyn_fiber_offload();
    {
        forest_pred_par_t p;
        size_t work = rows * (m->n_trees ? m->n_trees : 1u);
        unsigned nw = (work >= 16384u && rows >= 128u) ? mlk_par_plan(rows, 128u, 0u) : 1u;
        p.m = m;
        p.X = mx.data;
        p.out = out;
        p.rows = rows;
        p.mode = 2;
        mlk_par_run(nw, forest_pred_worker, &p);
    }
    dyn_matrix_free(&mx);
    result = dyn_ml_matrix_to_js(ctx, out, rows, m->n_trees, 0);
    free(out);
    return result;
}

JSValue dyn_forest_importances(JSContext* ctx, JSValueConst this_val,
    JSClassID class_id)
{
    dyn_forest_t* m = (dyn_forest_t*)dyn_res_native(ctx, this_val, class_id);
    double *imp, total = 0.0;
    size_t ti, i, f;
    JSValue result;

    if (!m)
        return JS_EXCEPTION;
    if (!m->fitted)
        return dyn_ml_throw_unfitted(ctx, this_val, "featureImportances");
    imp = (double*)calloc(m->n_features ? m->n_features : 1, sizeof(double));
    if (!imp)
        return JS_ThrowOutOfMemory(ctx);
    for (ti = 0; ti < m->n_trees; ti++) {
        const dyn_tree_t* t = &m->trees[ti];
        double root = t->n_nodes ? t->nsamp[0] : 0.0;
        if (root <= 0.0)
            continue;
        for (i = 0; i < t->n_nodes; i++) {
            f = (size_t)t->node[i].feature;
            if (t->node[i].feature < 0 || f >= m->n_features)
                continue;
            imp[f] += t->improve[i] / root;
        }
    }
    for (f = 0; f < m->n_features; f++)
        total += imp[f];
    if (total > 0.0)
        for (f = 0; f < m->n_features; f++)
            imp[f] /= total;
    result = dyn_ml_doubles_to_js(ctx, imp, m->n_features);
    free(imp);
    return result;
}

JSValue dyn_forest_depth(JSContext* ctx, JSValueConst this_val,
    JSClassID class_id)
{
    dyn_forest_t* m = (dyn_forest_t*)dyn_res_native(ctx, this_val, class_id);
    size_t ti, i, maxd = 0;
    if (!m)
        return JS_EXCEPTION;
    if (!m->fitted)
        return JS_NewInt32(ctx, 0);
    for (ti = 0; ti < m->n_trees; ti++) {
        const dyn_tree_t* t = &m->trees[ti];
        uint32_t* d = (uint32_t*)calloc(t->n_nodes ? t->n_nodes : 1,
            sizeof(uint32_t));
        if (!d)
            return JS_ThrowOutOfMemory(ctx);
        for (i = 0; i < t->n_nodes; i++) {
            if (t->node[i].feature < 0) {
                if (d[i] > maxd)
                    maxd = d[i];
                continue;
            }
            d[t->node[i].left] = d[i] + 1;
            d[t->node[i].right] = d[i] + 1;
        }
        free(d);
    }
    return JS_NewInt32(ctx, (int)maxd);
}

#endif
