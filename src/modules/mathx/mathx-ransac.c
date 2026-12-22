#include "mathx-internal.h"
#include "mathx-nd.h"
#include "dyna-arg.h"
#include "core/dyn-prng.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MATHX)

#define RANSAC_MAX_SAMPLE 64u
#define RANSAC_MAX_N (1 << 26)
#define RANSAC_DEFAULT_SEED 0x9e3779b97f4a7c15ULL

static int read_u64_seed(JSContext* ctx, JSValueConst v, uint64_t* out)
{
    if (JS_IsBigInt(ctx, v)) {
        int64_t s = 0;
        if (JS_ToBigInt64(ctx, &s, v) < 0)
            return -1;
        JSValue back = JS_NewBigUint64(ctx, (uint64_t)s);
        if (JS_IsException(back))
            return -1;
        int same = JS_StrictEq(ctx, back, v);
        JS_FreeValue(ctx, back);
        if (!same) {
            JS_ThrowRangeError(ctx, "mathx.numopt.ransac: bigint seed must be in [0, 2^64 - 1]");
            return -1;
        }
        *out = (uint64_t)s;
        return 0;
    }
    double d = 0.0;
    if (dyn_arg_num(ctx, v, "mathx.numopt.ransac", "seed", &d) < 0)
        return -1;
    if (d < 0.0 || d > 9007199254740991.0 || d != floor(d)) {
        JS_ThrowRangeError(ctx, "mathx.numopt.ransac: seed must be a non-negative integer or bigint");
        return -1;
    }
    *out = (uint64_t)d;
    return 0;
}

static int eval_residuals(JSContext* ctx, JSValueConst res_fn, JSValueConst model,
    size_t n, double threshold, double* r_buf, uint32_t* inl_buf,
    size_t* inl_out, double* msac_out)
{
    JSValueConst arg = model;
    JSValue rv = JS_Call(ctx, res_fn, JS_UNDEFINED, 1, &arg);
    if (JS_IsException(rv))
        return -1;
    dyn_nd_t nd;
    JSValue keep = dyna_nd_from_value(ctx, rv, -1, &nd);
    JS_FreeValue(ctx, rv);
    if (JS_IsException(keep))
        return -1;
    if (nd.ndim != 1 || (size_t)nd.shape[0] != n) {
        JS_FreeValue(ctx, keep);
        JS_ThrowRangeError(ctx, "mathx.numopt.ransac: residuals length must equal n");
        return -1;
    }
    dyn_nd_to_f64(&nd, r_buf);
    JS_FreeValue(ctx, keep);

    size_t cnt = 0u;
    double msac = 0.0;
    for (size_t i = 0; i < n; i++) {
        double e = r_buf[i];
        if (!isfinite(e)) {
            msac += 1.0;
            continue;
        }
        double ae = fabs(e);
        if (ae <= threshold) {
            double u = ae / threshold;
            inl_buf[cnt++] = (uint32_t)i;
            msac += u * u;
        } else {
            msac += 1.0;
        }
    }
    *inl_out = cnt;
    *msac_out = msac;
    return 0;
}

static void sample_indices(dyn_prng_t* rng, uint32_t n, uint32_t s, uint32_t* out, uint32_t* pool)
{
    if (pool) {
        uint32_t swapped[RANSAC_MAX_SAMPLE];
        for (uint32_t k = 0; k < s; k++) {
            uint32_t j = k + (uint32_t)dyn_prng_next_bounded(rng, (uint64_t)(n - k));
            swapped[k] = j;
            uint32_t tmp = pool[k];
            pool[k] = pool[j];
            pool[j] = tmp;
            out[k] = pool[k];
        }
        for (uint32_t k = s; k > 0u; k--) {
            uint32_t i = k - 1u;
            uint32_t j = swapped[i];
            uint32_t tmp = pool[i];
            pool[i] = pool[j];
            pool[j] = tmp;
        }
        return;
    }
    for (uint32_t k = 0; k < s; k++) {
        uint32_t cand = 0;
        for (;;) {
            cand = (uint32_t)dyn_prng_next_bounded(rng, (uint64_t)n);
            int dup = 0;
            for (uint32_t p = 0; p < k; p++) {
                if (out[p] == cand) {
                    dup = 1;
                    break;
                }
            }
            if (!dup)
                break;
        }
        out[k] = cand;
    }
}

JSValue dyn_numopt_ransac(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "threshold", "maxIter", "confidence", "seed", "minInliers", "refine" };
    (void)this_val;
    if (argc != 5)
        return JS_ThrowTypeError(ctx, "mathx.numopt.ransac: expected (n, sampleSize, fit, residuals, opts)");
    int64_t n_i = 0, s_i = 0;
    if (dyn_arg_int(ctx, argv[0], "mathx.numopt.ransac", "n", 1, RANSAC_MAX_N, &n_i) < 0
        || dyn_arg_int(ctx, argv[1], "mathx.numopt.ransac", "sampleSize", 1, (int64_t)RANSAC_MAX_SAMPLE, &s_i) < 0)
        return JS_EXCEPTION;
    if (s_i > n_i)
        return JS_ThrowRangeError(ctx, "mathx.numopt.ransac: sampleSize must be <= n");
    if (!JS_IsFunction(ctx, argv[2]) || !JS_IsFunction(ctx, argv[3]))
        return JS_ThrowTypeError(ctx, "mathx.numopt.ransac: fit and residuals must be functions");
    if (dyn_opts_bag(ctx, argc, argv, 4, keys, (int)countof(keys), "mathx.numopt.ransac") < 0)
        return JS_EXCEPTION;

    double threshold = 0.0;
    double confidence = 0.99;
    int64_t max_iter = 1000;
    int64_t min_inliers = s_i;
    uint64_t seed = RANSAC_DEFAULT_SEED;
    JSValue refine_fn = JS_UNDEFINED;

    {
        JSValue tv = JS_GetPropertyStr(ctx, argv[4], "threshold");
        if (JS_IsException(tv))
            return JS_EXCEPTION;
        if (JS_IsUndefined(tv))
            return JS_ThrowTypeError(ctx, "mathx.numopt.ransac: opts.threshold is required");
        int rc = dyn_arg_num(ctx, tv, "mathx.numopt.ransac", "threshold", &threshold);
        JS_FreeValue(ctx, tv);
        if (rc < 0)
            return JS_EXCEPTION;
        if (threshold <= 0.0)
            return JS_ThrowRangeError(ctx, "mathx.numopt.ransac: threshold must be > 0");
    }
    {
        JSValue mv = JS_GetPropertyStr(ctx, argv[4], "maxIter");
        if (JS_IsException(mv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(mv)) {
            int rc = dyn_arg_int(ctx, mv, "mathx.numopt.ransac", "maxIter", 1, 10000000, &max_iter);
            JS_FreeValue(ctx, mv);
            if (rc < 0)
                return JS_EXCEPTION;
        }
    }
    {
        JSValue cv = JS_GetPropertyStr(ctx, argv[4], "confidence");
        if (JS_IsException(cv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(cv)) {
            int rc = dyn_arg_num(ctx, cv, "mathx.numopt.ransac", "confidence", &confidence);
            JS_FreeValue(ctx, cv);
            if (rc < 0)
                return JS_EXCEPTION;
            if (confidence <= 0.0 || confidence >= 1.0)
                return JS_ThrowRangeError(ctx, "mathx.numopt.ransac: confidence must be in (0, 1)");
        }
    }
    {
        JSValue sv = JS_GetPropertyStr(ctx, argv[4], "seed");
        if (JS_IsException(sv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(sv)) {
            int rc = read_u64_seed(ctx, sv, &seed);
            JS_FreeValue(ctx, sv);
            if (rc < 0)
                return JS_EXCEPTION;
        }
    }
    {
        JSValue iv = JS_GetPropertyStr(ctx, argv[4], "minInliers");
        if (JS_IsException(iv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(iv)) {
            int rc = dyn_arg_int(ctx, iv, "mathx.numopt.ransac", "minInliers", s_i, n_i, &min_inliers);
            JS_FreeValue(ctx, iv);
            if (rc < 0)
                return JS_EXCEPTION;
        }
    }
    refine_fn = JS_GetPropertyStr(ctx, argv[4], "refine");
    if (JS_IsException(refine_fn))
        return JS_EXCEPTION;
    if (!JS_IsUndefined(refine_fn) && !JS_IsNull(refine_fn) && !JS_IsFunction(ctx, refine_fn)) {
        JS_FreeValue(ctx, refine_fn);
        return JS_ThrowTypeError(ctx, "mathx.numopt.ransac: refine must be a function");
    }

    size_t n = (size_t)n_i;
    size_t s = (size_t)s_i;
    dyn_prng_t rng;
    dyn_prng_seed(&rng, seed);

    double* r_buf = (double*)calloc(n, sizeof(double));
    uint32_t* cur_inl = (uint32_t*)calloc(n, sizeof(uint32_t));
    uint32_t* best_inl = (uint32_t*)calloc(n, sizeof(uint32_t));
    uint32_t pool_buf[256];
    uint32_t* pool = NULL;
    uint32_t sample[RANSAC_MAX_SAMPLE];
    JSValue best_model = JS_NULL;
    JSValue ret = JS_EXCEPTION;
    if (!r_buf || !cur_inl || !best_inl) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }
    if (s * 4u > n) {
        pool = pool_buf;
        for (size_t i = 0; i < n; i++)
            pool[i] = (uint32_t)i;
    }

    size_t best_cnt = 0u;
    double best_score = HUGE_VAL;
    int64_t iter_limit = max_iter;
    int64_t iters_run = 0;
    double log_one_minus_conf = log(1.0 - confidence);

    for (int64_t it = 0; it < iter_limit; it++) {
        if (JS_CheckInterrupt(ctx))
            goto done;
        iters_run = it + 1;
        sample_indices(&rng, (uint32_t)n, (uint32_t)s, sample, pool);
        JSValue s_js = dyn_mathx_new_u32_ta(ctx, s, sample, "mathx.numopt.ransac");
        if (JS_IsException(s_js))
            goto done;
        JSValueConst farg = s_js;
        JSValue model = JS_Call(ctx, argv[2], JS_UNDEFINED, 1, &farg);
        JS_FreeValue(ctx, s_js);
        if (JS_IsException(model))
            goto done;
        if (JS_IsNull(model) || JS_IsUndefined(model)) {
            JS_FreeValue(ctx, model);
            continue;
        }
        size_t cnt = 0u;
        double msac = 0.0;
        int rc = eval_residuals(ctx, argv[3], model, n, threshold, r_buf, cur_inl, &cnt, &msac);
        if (rc < 0) {
            JS_FreeValue(ctx, model);
            goto done;
        }
        if (cnt > best_cnt || (cnt == best_cnt && msac < best_score)) {
            best_cnt = cnt;
            best_score = msac;
            JS_FreeValue(ctx, best_model);
            best_model = model;
            memcpy(best_inl, cur_inl, cnt * sizeof(uint32_t));
            if (cnt == n) {
                break;
            }
            if (cnt >= (size_t)min_inliers) {
                double w = (double)cnt / (double)n;
                double p_all = pow(w, (double)s);
                if (p_all > 0.0 && p_all < 1.0) {
                    double denom = log1p(-p_all);
                    if (denom < 0.0) {
                        double need = ceil(log_one_minus_conf / denom);
                        if (isfinite(need) && need >= 1.0 && need < (double)iter_limit)
                            iter_limit = (int64_t)need;
                    }
                }
            }
        } else {
            JS_FreeValue(ctx, model);
        }
    }

    int success = (!JS_IsNull(best_model) && best_cnt >= (size_t)min_inliers);
    if (success && JS_IsFunction(ctx, refine_fn)) {
        JSValue inl_js = dyn_mathx_new_u32_ta(ctx, best_cnt, best_inl, "mathx.numopt.ransac");
        if (JS_IsException(inl_js))
            goto done;
        JSValueConst rarg = inl_js;
        JSValue refined = JS_Call(ctx, refine_fn, JS_UNDEFINED, 1, &rarg);
        JS_FreeValue(ctx, inl_js);
        if (JS_IsException(refined))
            goto done;
        if (!JS_IsNull(refined) && !JS_IsUndefined(refined)) {
            size_t rcnt = 0u;
            double rmsac = 0.0;
            if (eval_residuals(ctx, argv[3], refined, n, threshold, r_buf, cur_inl, &rcnt, &rmsac) < 0) {
                JS_FreeValue(ctx, refined);
                goto done;
            }
            if (rcnt > best_cnt || (rcnt == best_cnt && rmsac <= best_score)) {
                best_cnt = rcnt;
                best_score = rmsac;
                JS_FreeValue(ctx, best_model);
                best_model = refined;
                memcpy(best_inl, cur_inl, rcnt * sizeof(uint32_t));
            } else {
                JS_FreeValue(ctx, refined);
            }
        } else {
            JS_FreeValue(ctx, refined);
        }
    }

    {
        size_t out_cnt = success ? best_cnt : 0u;
        JSValue out_inl = dyn_mathx_new_u32_ta(ctx, out_cnt, best_inl, "mathx.numopt.ransac");
        if (JS_IsException(out_inl))
            goto done;
        JSValue obj = JS_NewObject(ctx);
        if (JS_IsException(obj)) {
            JS_FreeValue(ctx, out_inl);
            goto done;
        }
        JSValue model_prop = success ? JS_DupValue(ctx, best_model) : JS_NULL;
        if (JS_DefinePropertyValueStr(ctx, obj, "model", model_prop, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, out_inl);
            JS_FreeValue(ctx, obj);
            goto done;
        }
        if (JS_DefinePropertyValueStr(ctx, obj, "inliers", out_inl, JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(ctx, obj, "inlierCount", JS_NewInt64(ctx, (int64_t)out_cnt), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(ctx, obj, "iterations", JS_NewInt64(ctx, iters_run), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(ctx, obj, "score", JS_NewFloat64(ctx, success ? best_score : HUGE_VAL), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(ctx, obj, "success", JS_NewBool(ctx, success), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, obj);
            goto done;
        }
        ret = obj;
    }

done:
    JS_FreeValue(ctx, refine_fn);
    JS_FreeValue(ctx, best_model);
    free(best_inl);
    free(cur_inl);
    free(r_buf);
    return ret;
}

#endif
