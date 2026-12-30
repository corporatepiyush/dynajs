#include "ml-internal.h"
#include "core/dyn-sat.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_ML)

#define js_free(...) (dyn_fiber_onjs(), js_free(__VA_ARGS__))
#define JS_FreeAtom(...) (dyn_fiber_onjs(), JS_FreeAtom(__VA_ARGS__))
#define JS_GetOwnPropertyNames(...) (dyn_fiber_onjs(), JS_GetOwnPropertyNames(__VA_ARGS__))
#define JS_AtomToString(...) (dyn_fiber_onjs(), JS_AtomToString(__VA_ARGS__))

static const char* const ml_search_keys[] = { "scoring", "seed", "nIter",
    "shuffle", "k", "folds",
    "nJobs", "onProgress" };

int dyn_ml_search_ingest(JSContext* ctx, JSValueConst xv, JSValueConst yv,
    dyn_matrix_t* mx, double** py)
{
    if (JS_IsArray(ctx, xv))
        return dyn_ml_ingest_Xy_no_w(ctx, xv, yv, JS_UNDEFINED, JS_UNDEFINED,
            mx, py);
    {
        size_t rows, tot, cols;
        double* src;
        JSValue rv, cv;
        int ret;
        if (JS_IsArray(ctx, yv)) {
            if (dyn_ml_len(ctx, yv, &rows))
                return -1;
        } else {
            if (dyn_ml_get_f64(ctx, yv, &src, &rows))
                return -1;
        }
        if (rows == 0) {
            JS_ThrowTypeError(ctx, "dyna:ml y must have at least one entry");
            return -1;
        }
        if (dyn_ml_get_f64(ctx, xv, &src, &tot))
            return -1;
        if (tot % rows != 0 || (cols = tot / rows) == 0) {
            JS_ThrowTypeError(ctx,
                "dyna:ml flat Float64Array X length must equal rows*cols");
            return -1;
        }
        rv = JS_NewInt64(ctx, (int64_t)rows);
        cv = JS_NewInt64(ctx, (int64_t)cols);
        ret = dyn_ml_ingest_Xy_no_w(ctx, xv, yv, rv, cv, mx, py);
        JS_FreeValue(ctx, rv);
        JS_FreeValue(ctx, cv);
        if (ret)
            return -1;
        if (!mx->owned) {
            double* copy = (double*)malloc(dyn_sat_mul3(mx->rows, mx->cols, sizeof(double)));
            if (!copy) {
                dyn_matrix_free(mx);
                free(*py);
                *py = NULL;
                JS_ThrowOutOfMemory(ctx);
                return -1;
            }
            memcpy(copy, mx->data, mx->rows * mx->cols * sizeof(double));
            mx->data = copy;
            mx->owned = 1;
        }
    }
    return 0;
}

JSValue dyn_ml_grid_search(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int random)
{
    dyn_matrix_t mx = { 0 };
    double *y = NULL, *scores = NULL;
    dyn_ml_fold_t* fold_arr = NULL;
    JSValue folds = JS_UNDEFINED, scorer = JS_UNDEFINED, out = JS_EXCEPTION;
    JSValue results = JS_UNDEFINED, best = JS_UNDEFINED, keys = JS_UNDEFINED;
    JSValue* grid_vals = NULL;
    const char** key_names = NULL;
    JSValue onprogress = JS_UNDEFINED;
    JSValueConst opts = argc > 4 ? argv[4] : JS_UNDEFINED;
    size_t nfold = 0, nkey = 0, combo_base, k, f;
    size_t* lens = NULL;
    size_t njobs = 1, wave = 1, c_chunk = 1, work = 0, total_work;
    uint64_t seed = 12345;
    int64_t n_iter = 10;
    double bestScore = (double)NAN;
    uint64_t total = 1;
    (void)this_val;

    if (argc < 4 || !JS_IsFunction(ctx, argv[0]) || !JS_IsObject(argv[3]))
        return JS_ThrowTypeError(ctx, random ? "ml.randomSearch(estimatorFactory, X, y, grid[, options])" : "ml.gridSearch(estimatorFactory, X, y, grid[, options])");
    if (dyn_opts_strict(ctx, argc > 4 ? argv[4] : JS_UNDEFINED,
            ml_search_keys,
            (int)(sizeof(ml_search_keys) / sizeof(ml_search_keys[0]))))
        return JS_EXCEPTION;
    if (dyn_ml_parse_jobs(ctx, opts, &njobs, &onprogress))
        return JS_EXCEPTION;
    if (dyn_ml_search_ingest(ctx, argv[1], argv[2], &mx, &y))
        return JS_EXCEPTION;

    if (JS_IsObject(opts)) {
        size_t sz = (size_t)seed;
        scorer = JS_GetPropertyStr(ctx, opts, "scoring");
        if (JS_IsException(scorer))
            goto done;
        if (dyn_opt_size(ctx, opts, "seed", &sz, 0))
            goto done;
        seed = (uint64_t)sz;
        {
            JSValue v = JS_GetPropertyStr(ctx, opts, "nIter");
            if (JS_IsException(v))
                goto done;
            if (!JS_IsUndefined(v) && JS_ToInt64(ctx, &n_iter, v)) {
                JS_FreeValue(ctx, v);
                goto done;
            }
            JS_FreeValue(ctx, v);
        }
    }
    if (n_iter < 1) {
        JS_ThrowRangeError(ctx, "dyna:ml nIter must be at least 1");
        goto done;
    }
    if (dyn_ml_folds(ctx, opts, mx.rows, &folds) || dyn_ml_len(ctx, folds, &nfold))
        goto done;
    if (dyn_ml_folds_extract(ctx, folds, nfold, mx.rows, &fold_arr))
        goto done;

    {
        JSPropertyEnum* tab;
        uint32_t cnt, i;
        if (JS_GetOwnPropertyNames(ctx, &tab, &cnt, argv[3],
                JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY)
            < 0)
            goto done;
        keys = JS_NewArray(ctx);
        if (JS_IsException(keys)) {
            for (i = 0; i < cnt; i++)
                JS_FreeAtom(ctx, tab[i].atom);
            js_free(ctx, tab);
            goto done;
        }
        for (i = 0; i < cnt; i++) {
            JSValue kn = JS_AtomToString(ctx, tab[i].atom);
            JS_FreeAtom(ctx, tab[i].atom);
            if (JS_IsException(kn) || JS_DefinePropertyValueUint32(ctx, keys, i, kn, JS_PROP_C_W_E) < 0) {
                for (++i; i < cnt; i++)
                    JS_FreeAtom(ctx, tab[i].atom);
                js_free(ctx, tab);
                goto done;
            }
        }
        js_free(ctx, tab);
        nkey = cnt;
    }
    if (nkey == 0) {
        JS_ThrowTypeError(ctx, "dyna:ml the grid has no parameters");
        goto done;
    }
    lens = (size_t*)malloc(nkey * sizeof(size_t));
    grid_vals = (JSValue*)malloc(nkey * sizeof(JSValue));
    key_names = (const char**)calloc(nkey, sizeof(const char*));
    if (!lens || !grid_vals || !key_names) {
        free(grid_vals);
        grid_vals = NULL;
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }
    for (k = 0; k < nkey; k++)
        grid_vals[k] = JS_UNDEFINED;
    for (k = 0; k < nkey; k++) {
        JSValue kn = JS_GetPropertyUint32(ctx, keys, (uint32_t)k);
        const char* kname = JS_IsException(kn) ? NULL : JS_ToCString(ctx, kn);
        JSValue vals = kname ? JS_GetPropertyStr(ctx, argv[3], kname) : JS_EXCEPTION;
        JS_FreeValue(ctx, kn);
        if (!kname || JS_IsException(vals)) {
            if (kname)
                JS_FreeCString(ctx, kname);
            JS_FreeValue(ctx, vals);
            goto done;
        }
        if (!JS_IsArray(ctx, vals) || dyn_ml_len(ctx, vals, &lens[k])) {
            JS_FreeCString(ctx, kname);
            JS_FreeValue(ctx, vals);
            JS_ThrowTypeError(ctx, "dyna:ml every grid value must be an array");
            goto done;
        }
        key_names[k] = kname;
        grid_vals[k] = vals;
        if (lens[k] == 0) {
            JS_ThrowTypeError(ctx, "dyna:ml a grid parameter has no values");
            goto done;
        }
        if (total > (size_t)1 << 20 || lens[k] > (size_t)1 << 20
            || (uint64_t)total * lens[k] > (uint64_t)1 << 20) {
            JS_ThrowRangeError(ctx, "dyna:ml the grid has more than 2^20 points");
            goto done;
        }
        total *= lens[k];
    }
    if (random && (size_t)n_iter < total)
        total = (size_t)n_iter;

    wave = njobs > 64u ? 64u : njobs;
    if (wave < 1u)
        wave = 1u;
    c_chunk = (wave > 1u && nfold > 0 && nfold < wave)
        ? ((wave + nfold - 1u) / nfold)
        : 1u;
    if (c_chunk > 64u)
        c_chunk = 64u;
    scores = (double*)malloc(dyn_sat_mul(c_chunk, nfold ? nfold : 1u) * sizeof(double));
    if (!scores) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }

    results = JS_NewArray(ctx);
    if (JS_IsException(results))
        goto done;
    total_work = (size_t)total * nfold;

    for (combo_base = 0; combo_base < (size_t)total; combo_base += c_chunk) {
        size_t nc = ((size_t)total - combo_base < c_chunk)
            ? ((size_t)total - combo_base)
            : c_chunk;
        JSValue params_arr[64];
        size_t c, n_built = 0, t_tot = nc * nfold, t_off;
        dyn_ml_eval_task_t* tasks = NULL;
        int chunk_ok = 0;

        for (c = 0; c < nc; c++) {
            size_t combo = combo_base + c;
            size_t rest = combo;
            JSValue params = JS_NewObject(ctx);
            if (JS_IsException(params))
                goto chunk_done;
            for (k = 0; k < nkey; k++) {
                JSValue one;
                size_t pick;
                if (random) {
                    pick = (size_t)(dyn_splitmix64(&seed) % (uint64_t)lens[k]);
                } else {
                    pick = rest % lens[k];
                    rest /= lens[k];
                }
                one = JS_GetPropertyUint32(ctx, grid_vals[k], (uint32_t)pick);
                if (JS_IsException(one)
                    || JS_DefinePropertyValueStr(ctx, params, key_names[k], one, JS_PROP_C_W_E) < 0) {
                    JS_FreeValue(ctx, params);
                    goto chunk_done;
                }
            }
            params_arr[n_built++] = params;
        }

        if (t_tot > 0) {
            dyn_ml_eval_task_t tasks_stk[128];
            tasks = (t_tot <= 128u)
                ? tasks_stk
                : (dyn_ml_eval_task_t*)malloc(t_tot * sizeof(*tasks));
            if (!tasks) {
                JS_ThrowOutOfMemory(ctx);
                goto chunk_done;
            }
            for (c = 0; c < nc; c++) {
                for (f = 0; f < nfold; f++) {
                    size_t ti = c * nfold + f;
                    tasks[ti].fold_idx = f;
                    tasks[ti].params = params_arr[c];
                    tasks[ti].score_out = &scores[ti];
                }
            }
            for (t_off = 0; t_off < t_tot; t_off += wave) {
                size_t nb = (t_tot - t_off < wave) ? (t_tot - t_off) : wave;
                if (dyn_ml_eval_batch(ctx, argv[0], 1, scorer, onprogress,
                        &mx, y, fold_arr, tasks + t_off, nb, &work, total_work)) {
                    if (tasks != tasks_stk)
                        free(tasks);
                    goto chunk_done;
                }
            }
            if (tasks != tasks_stk)
                free(tasks);
        }

        for (c = 0; c < nc; c++) {
            size_t combo = combo_base + c;
            const double* sc = scores + c * nfold;
            double mean = 0.0;
            JSValue rec, sarr;
            for (f = 0; f < nfold; f++)
                mean += sc[f];
            mean /= (double)(nfold ? nfold : 1u);
            rec = JS_NewObject(ctx);
            sarr = dyn_ml_doubles_to_js(ctx, sc, nfold);
            if (JS_IsException(rec) || JS_IsException(sarr)
                || JS_DefinePropertyValueStr(ctx, rec, "params", JS_DupValue(ctx, params_arr[c]), JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, sarr);
                JS_FreeValue(ctx, rec);
                goto chunk_done;
            }
            if (JS_DefinePropertyValueStr(ctx, rec, "scores", sarr, JS_PROP_C_W_E) < 0
                || JS_DefinePropertyValueStr(ctx, rec, "mean", JS_NewFloat64(ctx, mean), JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, rec);
                goto chunk_done;
            }
            if (JS_DefinePropertyValueUint32(ctx, results, (uint32_t)combo, rec, JS_PROP_C_W_E) < 0)
                goto chunk_done;
            if (!isnan(mean) && !(mean <= bestScore)) {
                bestScore = mean;
                JS_FreeValue(ctx, best);
                best = JS_DupValue(ctx, params_arr[c]);
            }
        }
        chunk_ok = 1;
    chunk_done:
        for (c = 0; c < n_built; c++)
            JS_FreeValue(ctx, params_arr[c]);
        if (!chunk_ok)
            goto done;
    }

    out = JS_NewObject(ctx);
    if (JS_IsException(out))
        goto done;
    if (JS_DefinePropertyValueStr(ctx, out, "best", JS_DupValue(ctx, best),
            JS_PROP_C_W_E)
            < 0
        || JS_DefinePropertyValueStr(ctx, out, "bestScore",
               JS_NewFloat64(ctx, bestScore), JS_PROP_C_W_E)
            < 0
        || JS_DefinePropertyValueStr(ctx, out, "results", JS_DupValue(ctx, results),
               JS_PROP_C_W_E)
            < 0) {
        JS_FreeValue(ctx, out);
        out = JS_EXCEPTION;
    }
done:
    if (grid_vals) {
        for (k = 0; k < nkey; k++)
            JS_FreeValue(ctx, grid_vals[k]);
        free(grid_vals);
    }
    if (key_names) {
        for (k = 0; k < nkey; k++)
            if (key_names[k])
                JS_FreeCString(ctx, key_names[k]);
        free(key_names);
    }
    dyn_ml_folds_free(fold_arr, nfold);
    dyn_matrix_free(&mx);
    free(y);
    free(scores);
    free(lens);
    JS_FreeValue(ctx, folds);
    JS_FreeValue(ctx, scorer);
    JS_FreeValue(ctx, results);
    JS_FreeValue(ctx, best);
    JS_FreeValue(ctx, keys);
    JS_FreeValue(ctx, onprogress);
    return out;
}

#endif
