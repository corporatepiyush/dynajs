#include "mathx-internal.h"
#include "mathx-nd.h"
#include "../../dyna-class.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MATHX)

typedef struct {
    JSContext* ctx;
    JSValue fn;
    JSValue gfn;
    JSValue* ev_fns;
    size_t n_ev;
    JSValue ta_x;
    size_t n;
    size_t m;
} opt_js_cb_t;

static int opt_alloc_f64_js(JSContext* ctx, size_t r, size_t c, int zero, double** out)
{
    size_t n;
    *out = NULL;
    if (r == 0 || c == 0) return 0;
    if (r > SIZE_MAX / c || r * c > SIZE_MAX / sizeof(double)) {
        if (ctx) JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    n = r * c;
    *out = zero ? (double*)calloc(n, sizeof(double)) : (double*)malloc(n * sizeof(double));
    if (!*out) {
        if (ctx) JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    return 0;
}

static JSValue make_f64_typed_array(JSContext* ctx, size_t n, const double* src)
{
    JSValue arg = JS_NewInt64(ctx, (int64_t)n);
    JSValue ta = JS_NewTypedArray(ctx, 1, &arg, JS_TYPED_ARRAY_FLOAT64);
    if (JS_IsException(ta)) return JS_EXCEPTION;
    if (n > 0 && src) {
        size_t boff = 0, blen = 0, bpe = 0, sz = 0;
        JSValue ab = JS_GetTypedArrayBuffer(ctx, ta, &boff, &blen, &bpe);
        if (JS_IsException(ab)) { JS_FreeValue(ctx, ta); return JS_EXCEPTION; }
        uint8_t* raw = JS_GetArrayBuffer(ctx, &sz, ab);
        JS_FreeValue(ctx, ab);
        if (!raw || boff + blen > sz || blen < n * sizeof(double)) {
            JS_FreeValue(ctx, ta);
            return JS_ThrowOutOfMemory(ctx);
        }
        memcpy(raw + boff, src, n * sizeof(double));
    }
    return ta;
}

static JSValue make_nd2_f64(JSContext* ctx, size_t rows, size_t cols, const double* src)
{
    void* p = NULL;
    int64_t sh[2] = { (int64_t)rows, (int64_t)cols };
    JSValue nd = dyna_nd_new(ctx, DYN_ND_F64, 2, sh, &p);
    if (JS_IsException(nd)) return JS_EXCEPTION;
    if (p && rows && cols && src)
        memcpy(p, src, rows * cols * sizeof(double));
    return nd;
}

static int write_reused_ta(JSContext* ctx, JSValueConst ta, size_t n, const double* src)
{
    size_t boff = 0, blen = 0, bpe = 0, sz = 0;
    JSValue ab = JS_GetTypedArrayBuffer(ctx, ta, &boff, &blen, &bpe);
    if (JS_IsException(ab)) return -1;
    uint8_t* raw = JS_GetArrayBuffer(ctx, &sz, ab);
    JS_FreeValue(ctx, ab);
    if (!raw || boff + blen > sz || blen < n * sizeof(double)) {
        JS_ThrowTypeError(ctx, "mathx: callback buffer detached or resized");
        return -1;
    }
    if (n > 0) memcpy(raw + boff, src, n * sizeof(double));
    return 0;
}

static int read_vec_f64(JSContext* ctx, JSValueConst val, const char* fn, size_t* n_out, double** vec_out)
{
    JSValue keep = JS_UNDEFINED;
    dyn_nd_t v;
    keep = dyna_nd_from_value(ctx, val, -1, &v);
    if (JS_IsException(keep)) return -1;
    if (v.ndim != 1 || v.size == 0) {
        JS_FreeValue(ctx, keep);
        JS_ThrowRangeError(ctx, "%s: expected non-empty 1-D numeric array", fn);
        return -1;
    }
    size_t n = (size_t)v.shape[0];
    double* out = NULL;
    if (opt_alloc_f64_js(ctx, n, 1, 0, &out) < 0) {
        JS_FreeValue(ctx, keep);
        return -1;
    }
    dyn_nd_to_f64(&v, out);
    JS_FreeValue(ctx, keep);
    *n_out = n;
    *vec_out = out;
    return 0;
}

static int read_vec_into(JSContext* ctx, JSValueConst val, const char* fn, size_t expected_n, double* dst)
{
    if (JS_IsArray(ctx, val)) {
        JSValue lv = JS_GetPropertyStr(ctx, val, "length");
        uint32_t len = 0;
        if (JS_IsException(lv) || JS_ToUint32(ctx, &len, lv) < 0) {
            JS_FreeValue(ctx, lv);
            return -1;
        }
        JS_FreeValue(ctx, lv);
        if ((size_t)len != expected_n) {
            JS_ThrowRangeError(ctx, "%s: callback returned length %u, expected %zu", fn, len, expected_n);
            return -1;
        }
        for (uint32_t i = 0; i < len; i++) {
            JSValue ev = JS_GetPropertyUint32(ctx, val, i);
            double dv = 0.0;
            if (JS_IsException(ev) || JS_ToFloat64(ctx, &dv, ev) < 0) {
                JS_FreeValue(ctx, ev);
                return -1;
            }
            JS_FreeValue(ctx, ev);
            dst[i] = dv;
        }
        return 0;
    }
    size_t boff = 0, blen = 0, bpe = 0, sz = 0;
    JSValue ab = JS_GetTypedArrayBuffer(ctx, val, &boff, &blen, &bpe);
    if (!JS_IsException(ab)) {
        uint8_t* raw = JS_GetArrayBuffer(ctx, &sz, ab);
        JS_FreeValue(ctx, ab);
        if (raw && bpe == 8 && boff + blen <= sz && blen == expected_n * 8u) {
            memcpy(dst, raw + boff, expected_n * 8u);
            return 0;
        }
    } else {
        JS_FreeValue(ctx, JS_GetException(ctx));
    }
    JSValue keep = JS_UNDEFINED;
    dyn_nd_t v;
    keep = dyna_nd_from_value(ctx, val, -1, &v);
    if (JS_IsException(keep)) return -1;
    if (v.ndim != 1 || (size_t)v.shape[0] != expected_n) {
        JS_FreeValue(ctx, keep);
        JS_ThrowRangeError(ctx, "%s: callback vector shape mismatch", fn);
        return -1;
    }
    dyn_nd_to_f64(&v, dst);
    JS_FreeValue(ctx, keep);
    return 0;
}

static int read_mat_into(JSContext* ctx, JSValueConst val, const char* fn, size_t exp_r, size_t exp_c, double* dst)
{
    JSValue keep = JS_UNDEFINED;
    dyn_nd_t v;
    keep = dyna_nd_from_value(ctx, val, -1, &v);
    if (JS_IsException(keep)) return -1;
    if (v.ndim != 2 || (size_t)v.shape[0] != exp_r || (size_t)v.shape[1] != exp_c) {
        JS_FreeValue(ctx, keep);
        JS_ThrowRangeError(ctx, "%s: callback Jacobian must have shape [%zu, %zu]", fn, exp_r, exp_c);
        return -1;
    }
    dyn_nd_to_f64(&v, dst);
    JS_FreeValue(ctx, keep);
    return 0;
}

static int read_bound_pair(JSContext* ctx, JSValueConst pair, const char* fn, double* lo, double* hi, double def_lo, double def_hi)
{
    if (!JS_IsArray(ctx, pair)) {
        JS_ThrowTypeError(ctx, "%s: bound entry must be [lo, hi]", fn);
        return -1;
    }
    JSValue v0 = JS_GetPropertyUint32(ctx, pair, 0);
    JSValue v1 = JS_GetPropertyUint32(ctx, pair, 1);
    if (JS_IsException(v0) || JS_IsException(v1)) {
        JS_FreeValue(ctx, v0); JS_FreeValue(ctx, v1);
        return -1;
    }
    *lo = def_lo;
    *hi = def_hi;
    if (!JS_IsNull(v0) && !JS_IsUndefined(v0)) {
        if (JS_ToFloat64(ctx, lo, v0) < 0 || isnan(*lo)) {
            JS_FreeValue(ctx, v0); JS_FreeValue(ctx, v1);
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "%s: invalid lower bound", fn);
            return -1;
        }
    }
    if (!JS_IsNull(v1) && !JS_IsUndefined(v1)) {
        if (JS_ToFloat64(ctx, hi, v1) < 0 || isnan(*hi)) {
            JS_FreeValue(ctx, v0); JS_FreeValue(ctx, v1);
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "%s: invalid upper bound", fn);
            return -1;
        }
    }
    JS_FreeValue(ctx, v0); JS_FreeValue(ctx, v1);
    if (*lo > *hi) {
        JS_ThrowRangeError(ctx, "%s: lower bound exceeds upper bound", fn);
        return -1;
    }
    return 0;
}

static int read_bounds_list(JSContext* ctx, JSValueConst bv, size_t n, const char* fn,
    int allow_single_pair, double def_lo, double def_hi, double** lb_out, double** ub_out)
{
    double *lb = NULL, *ub = NULL;
    size_t i;
    if (JS_IsUndefined(bv) || JS_IsNull(bv)) {
        *lb_out = NULL; *ub_out = NULL;
        return 0;
    }
    if (!JS_IsArray(ctx, bv)) {
        JS_ThrowTypeError(ctx, "%s: bounds must be an array", fn);
        return -1;
    }
    JSValue lv = JS_GetPropertyStr(ctx, bv, "length");
    uint32_t len = 0;
    if (JS_IsException(lv) || JS_ToUint32(ctx, &len, lv) < 0) {
        JS_FreeValue(ctx, lv);
        return -1;
    }
    JS_FreeValue(ctx, lv);
    if (opt_alloc_f64_js(ctx, n, 1, 0, &lb) < 0 || opt_alloc_f64_js(ctx, n, 1, 0, &ub) < 0) {
        free(lb); free(ub);
        return -1;
    }
    if (allow_single_pair && len == 2) {
        JSValue e0 = JS_GetPropertyUint32(ctx, bv, 0);
        if (JS_IsException(e0)) { free(lb); free(ub); return -1; }
        int is_scalar = !JS_IsArray(ctx, e0);
        JS_FreeValue(ctx, e0);
        if (is_scalar) {
            double lo = def_lo, hi = def_hi;
            if (read_bound_pair(ctx, bv, fn, &lo, &hi, def_lo, def_hi) < 0) {
                free(lb); free(ub);
                return -1;
            }
            for (i = 0; i < n; i++) { lb[i] = lo; ub[i] = hi; }
            *lb_out = lb; *ub_out = ub;
            return 0;
        }
    }
    if ((size_t)len != n) {
        free(lb); free(ub);
        JS_ThrowRangeError(ctx, "%s: bounds length %u must match dimension %zu", fn, len, n);
        return -1;
    }
    for (i = 0; i < n; i++) {
        JSValue pair = JS_GetPropertyUint32(ctx, bv, (uint32_t)i);
        if (JS_IsException(pair) || read_bound_pair(ctx, pair, fn, &lb[i], &ub[i], def_lo, def_hi) < 0) {
            JS_FreeValue(ctx, pair);
            free(lb); free(ub);
            return -1;
        }
        JS_FreeValue(ctx, pair);
    }
    *lb_out = lb; *ub_out = ub;
    return 0;
}

static int js_scalar_trampoline(double x, double* out, void* udata)
{
    opt_js_cb_t* cb = (opt_js_cb_t*)udata;
    JSValue arg = JS_NewFloat64(cb->ctx, x);
    JSValue res = JS_Call(cb->ctx, cb->fn, JS_UNDEFINED, 1, &arg);
    JS_FreeValue(cb->ctx, arg);
    if (JS_IsException(res)) return -1;
    if (JS_ToFloat64(cb->ctx, out, res) < 0) {
        JS_FreeValue(cb->ctx, res);
        return -1;
    }
    JS_FreeValue(cb->ctx, res);
    return 0;
}

static int js_obj_trampoline(size_t n, const double* x, double* f_out, void* udata)
{
    opt_js_cb_t* cb = (opt_js_cb_t*)udata;
    if (write_reused_ta(cb->ctx, cb->ta_x, n, x) < 0) return -1;
    JSValue res = JS_Call(cb->ctx, cb->fn, JS_UNDEFINED, 1, &cb->ta_x);
    if (JS_IsException(res)) return -1;
    if (JS_ToFloat64(cb->ctx, f_out, res) < 0) {
        JS_FreeValue(cb->ctx, res);
        return -1;
    }
    JS_FreeValue(cb->ctx, res);
    return 0;
}

static int js_grad_trampoline(size_t n, const double* x, double* g_out, void* udata)
{
    opt_js_cb_t* cb = (opt_js_cb_t*)udata;
    if (write_reused_ta(cb->ctx, cb->ta_x, n, x) < 0) return -1;
    JSValue res = JS_Call(cb->ctx, cb->gfn, JS_UNDEFINED, 1, &cb->ta_x);
    if (JS_IsException(res)) return -1;
    int rc = read_vec_into(cb->ctx, res, "mathx.numopt.minimize", n, g_out);
    JS_FreeValue(cb->ctx, res);
    return rc;
}

static int js_res_trampoline(size_t n, const double* x, size_t m, double* r_out, void* udata)
{
    opt_js_cb_t* cb = (opt_js_cb_t*)udata;
    if (write_reused_ta(cb->ctx, cb->ta_x, n, x) < 0) return -1;
    JSValue res = JS_Call(cb->ctx, cb->fn, JS_UNDEFINED, 1, &cb->ta_x);
    if (JS_IsException(res)) return -1;
    int rc = read_vec_into(cb->ctx, res, "mathx.numopt.leastSquares", m, r_out);
    JS_FreeValue(cb->ctx, res);
    return rc;
}

static int js_ls_jac_trampoline(size_t n, const double* x, size_t m, double* j_out, void* udata)
{
    opt_js_cb_t* cb = (opt_js_cb_t*)udata;
    if (write_reused_ta(cb->ctx, cb->ta_x, n, x) < 0) return -1;
    JSValue res = JS_Call(cb->ctx, cb->gfn, JS_UNDEFINED, 1, &cb->ta_x);
    if (JS_IsException(res)) return -1;
    int rc = read_mat_into(cb->ctx, res, "mathx.numopt.leastSquares", m, n, j_out);
    JS_FreeValue(cb->ctx, res);
    return rc;
}

static int js_ode_trampoline(double t, size_t n, const double* y, double* dydt_out, void* udata)
{
    opt_js_cb_t* cb = (opt_js_cb_t*)udata;
    if (write_reused_ta(cb->ctx, cb->ta_x, n, y) < 0) return -1;
    JSValue args[2];
    args[0] = JS_NewFloat64(cb->ctx, t);
    args[1] = cb->ta_x;
    JSValue res = JS_Call(cb->ctx, cb->fn, JS_UNDEFINED, 2, args);
    JS_FreeValue(cb->ctx, args[0]);
    if (JS_IsException(res)) return -1;
    int rc = read_vec_into(cb->ctx, res, "mathx.integrate.solveIVP", n, dydt_out);
    JS_FreeValue(cb->ctx, res);
    return rc;
}

static int js_ode_jac_trampoline(double t, size_t n, const double* y, double* j_out, void* udata)
{
    opt_js_cb_t* cb = (opt_js_cb_t*)udata;
    if (write_reused_ta(cb->ctx, cb->ta_x, n, y) < 0) return -1;
    JSValue args[2];
    args[0] = JS_NewFloat64(cb->ctx, t);
    args[1] = cb->ta_x;
    JSValue res = JS_Call(cb->ctx, cb->gfn, JS_UNDEFINED, 2, args);
    JS_FreeValue(cb->ctx, args[0]);
    if (JS_IsException(res)) return -1;
    int rc = read_mat_into(cb->ctx, res, "mathx.integrate.solveIVP", n, n, j_out);
    JS_FreeValue(cb->ctx, res);
    return rc;
}

static int js_ode_ev_trampoline(size_t ev_idx, double t, size_t n, const double* y, double* val_out, void* udata)
{
    opt_js_cb_t* cb = (opt_js_cb_t*)udata;
    if (ev_idx >= cb->n_ev) return -1;
    if (write_reused_ta(cb->ctx, cb->ta_x, n, y) < 0) return -1;
    JSValue args[2];
    args[0] = JS_NewFloat64(cb->ctx, t);
    args[1] = cb->ta_x;
    JSValue res = JS_Call(cb->ctx, cb->ev_fns[ev_idx], JS_UNDEFINED, 2, args);
    JS_FreeValue(cb->ctx, args[0]);
    if (JS_IsException(res)) return -1;
    if (JS_ToFloat64(cb->ctx, val_out, res) < 0) {
        JS_FreeValue(cb->ctx, res);
        return -1;
    }
    JS_FreeValue(cb->ctx, res);
    return 0;
}

static JSValue numopt_root_scalar(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const opt_keys[] = { "method", "xtol", "rtol", "maxIter" };
    double a = 0.0, b = 0.0, xtol = 2e-12, rtol = 4.0 * DBL_EPSILON;
    uint32_t max_iter = 100;
    (void)this_val;

    if (argc < 3 || !JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "mathx.numopt.rootScalar(fn, a, b, opts?): function and bracket [a, b] required");
    if (JS_ToFloat64(ctx, &a, argv[1]) < 0 || JS_ToFloat64(ctx, &b, argv[2]) < 0)
        return JS_EXCEPTION;
    if (!isfinite(a) || !isfinite(b))
        return JS_ThrowRangeError(ctx, "mathx.numopt.rootScalar: bracket endpoints must be finite");

    if (argc >= 4 && !JS_IsUndefined(argv[3])) {
        JSValue mv, xv, rv, iv;
        if (!JS_IsObject(argv[3]) || dyn_opts_strict(ctx, argv[3], opt_keys, countof(opt_keys))) {
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "mathx.numopt.rootScalar: options must be an object");
            return JS_EXCEPTION;
        }
        mv = JS_GetPropertyStr(ctx, argv[3], "method");
        xv = JS_GetPropertyStr(ctx, argv[3], "xtol");
        rv = JS_GetPropertyStr(ctx, argv[3], "rtol");
        iv = JS_GetPropertyStr(ctx, argv[3], "maxIter");
        if (JS_IsException(mv) || JS_IsException(xv) || JS_IsException(rv) || JS_IsException(iv)) {
            JS_FreeValue(ctx, mv); JS_FreeValue(ctx, xv); JS_FreeValue(ctx, rv); JS_FreeValue(ctx, iv);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(mv)) {
            const char* s = JS_ToCString(ctx, mv);
            if (!s) { JS_FreeValue(ctx, mv); JS_FreeValue(ctx, xv); JS_FreeValue(ctx, rv); JS_FreeValue(ctx, iv); return JS_EXCEPTION; }
            int ok = (strcmp(s, "brentq") == 0);
            JS_FreeCString(ctx, s);
            if (!ok) {
                JS_FreeValue(ctx, mv); JS_FreeValue(ctx, xv); JS_FreeValue(ctx, rv); JS_FreeValue(ctx, iv);
                return JS_ThrowTypeError(ctx, "mathx.numopt.rootScalar: method must be 'brentq'");
            }
        }
        if (!JS_IsUndefined(xv) && (JS_ToFloat64(ctx, &xtol, xv) < 0 || !isfinite(xtol) || xtol <= 0.0)) {
            JS_FreeValue(ctx, mv); JS_FreeValue(ctx, xv); JS_FreeValue(ctx, rv); JS_FreeValue(ctx, iv);
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "mathx.numopt.rootScalar: xtol must be positive");
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(rv) && (JS_ToFloat64(ctx, &rtol, rv) < 0 || !isfinite(rtol) || rtol < 0.0)) {
            JS_FreeValue(ctx, mv); JS_FreeValue(ctx, xv); JS_FreeValue(ctx, rv); JS_FreeValue(ctx, iv);
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "mathx.numopt.rootScalar: rtol must be non-negative");
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(iv) && (JS_ToUint32(ctx, &max_iter, iv) < 0 || max_iter == 0)) {
            JS_FreeValue(ctx, mv); JS_FreeValue(ctx, xv); JS_FreeValue(ctx, rv); JS_FreeValue(ctx, iv);
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "mathx.numopt.rootScalar: maxIter must be positive");
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, mv); JS_FreeValue(ctx, xv); JS_FreeValue(ctx, rv); JS_FreeValue(ctx, iv);
    }

    opt_js_cb_t cb;
    memset(&cb, 0, sizeof cb);
    cb.ctx = ctx;
    cb.fn = argv[0];

    lak_root_res_t r;
    int rc = lak_opt_brentq(js_scalar_trampoline, &cb, a, b, xtol, rtol, (size_t)max_iter, &r);
    if (rc == LAK_ECALLBACK) return JS_EXCEPTION;
    if (rc != LAK_OK)
        return JS_ThrowRangeError(ctx, "mathx.numopt.rootScalar: %s", r.message ? r.message : "invalid bracket");

    JSValue obj = JS_NewObject(ctx);
    if (JS_IsException(obj)) return JS_EXCEPTION;
    if (JS_DefinePropertyValueStr(ctx, obj, "root", JS_NewFloat64(ctx, r.root), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "x", JS_NewFloat64(ctx, r.root), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "fun", JS_NewFloat64(ctx, r.fun), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "converged", JS_NewBool(ctx, r.converged), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "success", JS_NewBool(ctx, r.converged), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "status", JS_NewInt32(ctx, r.status), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "iterations", JS_NewInt64(ctx, (int64_t)r.iterations), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "nit", JS_NewInt64(ctx, (int64_t)r.iterations), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "functionCalls", JS_NewInt64(ctx, (int64_t)r.function_calls), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "nfev", JS_NewInt64(ctx, (int64_t)r.function_calls), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "flag", JS_NewString(ctx, r.converged ? "converged" : "maxiter"), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "message", JS_NewString(ctx, r.message ? r.message : ""), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

static JSValue numopt_minimize(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const opt_keys[] = {
        "method", "bounds", "jac", "grad", "tol", "ftol", "gtol", "xtol", "maxIter", "maxFun", "m"
    };
    int method = LAK_MIN_LBFGSB;
    double tol = -1.0, ftol = 2.2204460492503131e-9, gtol = 1e-5, xtol = 1e-4;
    uint32_t max_iter = 0, max_fun = 0, m_corr = 10;
    size_t n = 0;
    double *x0 = NULL, *lb = NULL, *ub = NULL, *x_out = NULL, *g_out = NULL;
    JSValue gfn = JS_UNDEFINED;
    (void)this_val;

    if (argc < 2 || !JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "mathx.numopt.minimize(fn, x0, opts?): objective function and x0 required");
    if (read_vec_f64(ctx, argv[1], "mathx.numopt.minimize", &n, &x0) < 0)
        return JS_EXCEPTION;

    if (argc >= 3 && !JS_IsUndefined(argv[2])) {
        JSValue o = argv[2];
        if (!JS_IsObject(o) || dyn_opts_strict(ctx, o, opt_keys, countof(opt_keys))) {
            free(x0);
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "mathx.numopt.minimize: options must be an object");
            return JS_EXCEPTION;
        }
        JSValue mv = JS_GetPropertyStr(ctx, o, "method");
        JSValue bv = JS_GetPropertyStr(ctx, o, "bounds");
        JSValue jv = JS_GetPropertyStr(ctx, o, "jac");
        JSValue gv = JS_GetPropertyStr(ctx, o, "grad");
        JSValue tv = JS_GetPropertyStr(ctx, o, "tol");
        JSValue fv = JS_GetPropertyStr(ctx, o, "ftol");
        JSValue gtv = JS_GetPropertyStr(ctx, o, "gtol");
        JSValue xtv = JS_GetPropertyStr(ctx, o, "xtol");
        JSValue iv = JS_GetPropertyStr(ctx, o, "maxIter");
        JSValue mfv = JS_GetPropertyStr(ctx, o, "maxFun");
        JSValue mcv = JS_GetPropertyStr(ctx, o, "m");
        if (JS_IsException(mv) || JS_IsException(bv) || JS_IsException(jv) || JS_IsException(gv)
            || JS_IsException(tv) || JS_IsException(fv) || JS_IsException(gtv) || JS_IsException(xtv)
            || JS_IsException(iv) || JS_IsException(mfv) || JS_IsException(mcv)) {
            JS_FreeValue(ctx, mv); JS_FreeValue(ctx, bv); JS_FreeValue(ctx, jv); JS_FreeValue(ctx, gv);
            JS_FreeValue(ctx, tv); JS_FreeValue(ctx, fv); JS_FreeValue(ctx, gtv); JS_FreeValue(ctx, xtv);
            JS_FreeValue(ctx, iv); JS_FreeValue(ctx, mfv); JS_FreeValue(ctx, mcv);
            free(x0);
            return JS_EXCEPTION;
        }
        int err = 0;
        if (!JS_IsUndefined(mv)) {
            const char* s = JS_ToCString(ctx, mv);
            if (!s) err = -1;
            else {
                if (strcmp(s, "l-bfgs-b") == 0) method = LAK_MIN_LBFGSB;
                else if (strcmp(s, "nelder-mead") == 0) method = LAK_MIN_NELDER_MEAD;
                else if (strcmp(s, "powell") == 0) method = LAK_MIN_POWELL;
                else { JS_ThrowTypeError(ctx, "mathx.numopt.minimize: method must be 'l-bfgs-b', 'nelder-mead', or 'powell'"); err = -1; }
                JS_FreeCString(ctx, s);
            }
        }
        if (!err && read_bounds_list(ctx, bv, n, "mathx.numopt.minimize", 0, -HUGE_VAL, HUGE_VAL, &lb, &ub) < 0)
            err = -1;
        if (!err && !JS_IsUndefined(jv) && !JS_IsNull(jv)) {
            if (!JS_IsFunction(ctx, jv)) { JS_ThrowTypeError(ctx, "mathx.numopt.minimize: jac must be a function"); err = -1; }
            else gfn = JS_DupValue(ctx, jv);
        }
        if (!err && !JS_IsUndefined(gv) && !JS_IsNull(gv)) {
            if (!JS_IsUndefined(gfn)) { JS_ThrowTypeError(ctx, "mathx.numopt.minimize: pass either jac or grad, not both"); err = -1; }
            else if (!JS_IsFunction(ctx, gv)) { JS_ThrowTypeError(ctx, "mathx.numopt.minimize: grad must be a function"); err = -1; }
            else gfn = JS_DupValue(ctx, gv);
        }
        if (!err && !JS_IsUndefined(tv) && (JS_ToFloat64(ctx, &tol, tv) < 0 || !isfinite(tol) || tol <= 0.0)) {
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "mathx.numopt.minimize: tol must be positive");
            err = -1;
        }
        if (!err && !JS_IsUndefined(fv) && (JS_ToFloat64(ctx, &ftol, fv) < 0 || !isfinite(ftol) || ftol < 0.0)) {
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "mathx.numopt.minimize: ftol must be non-negative");
            err = -1;
        }
        if (!err && !JS_IsUndefined(gtv) && (JS_ToFloat64(ctx, &gtol, gtv) < 0 || !isfinite(gtol) || gtol < 0.0)) {
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "mathx.numopt.minimize: gtol must be non-negative");
            err = -1;
        }
        if (!err && !JS_IsUndefined(xtv) && (JS_ToFloat64(ctx, &xtol, xtv) < 0 || !isfinite(xtol) || xtol <= 0.0)) {
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "mathx.numopt.minimize: xtol must be positive");
            err = -1;
        }
        if (!err && !JS_IsUndefined(iv) && (JS_ToUint32(ctx, &max_iter, iv) < 0 || max_iter == 0)) {
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "mathx.numopt.minimize: maxIter must be positive");
            err = -1;
        }
        if (!err && !JS_IsUndefined(mfv) && (JS_ToUint32(ctx, &max_fun, mfv) < 0 || max_fun == 0)) {
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "mathx.numopt.minimize: maxFun must be positive");
            err = -1;
        }
        if (!err && !JS_IsUndefined(mcv) && (JS_ToUint32(ctx, &m_corr, mcv) < 0 || m_corr == 0)) {
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "mathx.numopt.minimize: m must be positive");
            err = -1;
        }
        JS_FreeValue(ctx, mv); JS_FreeValue(ctx, bv); JS_FreeValue(ctx, jv); JS_FreeValue(ctx, gv);
        JS_FreeValue(ctx, tv); JS_FreeValue(ctx, fv); JS_FreeValue(ctx, gtv); JS_FreeValue(ctx, xtv);
        JS_FreeValue(ctx, iv); JS_FreeValue(ctx, mfv); JS_FreeValue(ctx, mcv);
        if (err < 0) {
            JS_FreeValue(ctx, gfn); free(x0); free(lb); free(ub);
            return JS_EXCEPTION;
        }
    }

    if (tol > 0.0) {
        ftol = tol; gtol = tol; xtol = tol;
    }
    if (max_iter == 0) max_iter = (method == LAK_MIN_LBFGSB) ? 15000u : (uint32_t)(n * 200u);
    if (max_fun == 0) max_fun = (method == LAK_MIN_LBFGSB) ? 15000u : (uint32_t)(n * 400u);

    if (opt_alloc_f64_js(ctx, n, 1, 0, &x_out) < 0
        || (method == LAK_MIN_LBFGSB && opt_alloc_f64_js(ctx, n, 1, 0, &g_out) < 0)) {
        JS_FreeValue(ctx, gfn); free(x0); free(lb); free(ub); free(x_out);
        return JS_EXCEPTION;
    }

    JSValue ta_x = make_f64_typed_array(ctx, n, x0);
    if (JS_IsException(ta_x)) {
        JS_FreeValue(ctx, gfn); free(x0); free(lb); free(ub); free(x_out); free(g_out);
        return JS_EXCEPTION;
    }

    opt_js_cb_t cb;
    memset(&cb, 0, sizeof cb);
    cb.ctx = ctx; cb.fn = argv[0]; cb.gfn = gfn; cb.ta_x = ta_x; cb.n = n;

    lak_min_res_t r;
    int rc;
    if (method == LAK_MIN_NELDER_MEAD) {
        rc = lak_opt_nelder_mead(n, x0, lb, ub, js_obj_trampoline, &cb, xtol, tol > 0.0 ? tol : 1e-4,
            (size_t)max_iter, (size_t)max_fun, x_out, &r);
    } else if (method == LAK_MIN_POWELL) {
        rc = lak_opt_powell(n, x0, lb, ub, js_obj_trampoline, &cb, xtol, tol > 0.0 ? tol : 1e-4,
            (size_t)max_iter, (size_t)max_fun, x_out, &r);
    } else {
        rc = lak_opt_lbfgsb(n, x0, lb, ub, js_obj_trampoline, JS_IsUndefined(gfn) ? NULL : js_grad_trampoline,
            &cb, ftol, gtol, (size_t)m_corr, (size_t)max_iter, (size_t)max_fun, x_out, g_out, &r);
    }

    JS_FreeValue(ctx, ta_x);
    JS_FreeValue(ctx, gfn);
    free(x0); free(lb); free(ub);

    if (rc == LAK_ECALLBACK) { free(x_out); free(g_out); return JS_EXCEPTION; }
    if (rc != LAK_OK) {
        free(x_out); free(g_out);
        return JS_ThrowRangeError(ctx, "mathx.numopt.minimize: evaluation produced non-finite value");
    }

    JSValue obj = JS_NewObject(ctx);
    JSValue xjs = make_f64_typed_array(ctx, n, x_out);
    JSValue gjs = g_out ? make_f64_typed_array(ctx, n, g_out) : JS_UNDEFINED;
    free(x_out); free(g_out);
    if (JS_IsException(obj) || JS_IsException(xjs) || JS_IsException(gjs)) {
        JS_FreeValue(ctx, xjs); JS_FreeValue(ctx, gjs); JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "x", xjs, JS_PROP_C_W_E) < 0) { xjs = JS_UNDEFINED; goto fail_min; }
    xjs = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, obj, "fun", JS_NewFloat64(ctx, r.fun), JS_PROP_C_W_E) < 0) goto fail_min;
    if (!JS_IsUndefined(gjs)) {
        if (JS_DefinePropertyValueStr(ctx, obj, "jac", gjs, JS_PROP_C_W_E) < 0) { gjs = JS_UNDEFINED; goto fail_min; }
        gjs = JS_UNDEFINED;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "nit", JS_NewInt64(ctx, (int64_t)r.nit), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "nfev", JS_NewInt64(ctx, (int64_t)r.nfev), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "njev", JS_NewInt64(ctx, (int64_t)r.njev), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "success", JS_NewBool(ctx, r.success), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "status", JS_NewInt32(ctx, r.status), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "message", JS_NewString(ctx, r.message ? r.message : ""), JS_PROP_C_W_E) < 0)
        goto fail_min;
    return obj;
fail_min:
    JS_FreeValue(ctx, xjs); JS_FreeValue(ctx, gjs); JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static JSValue numopt_least_squares(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const opt_keys[] = { "method", "jac", "bounds", "ftol", "xtol", "gtol", "maxNfev", "maxIter" };
    int method = LAK_LS_TRF;
    double ftol = 1e-8, xtol = 1e-8, gtol = 1e-8;
    uint32_t max_nfev = 0;
    size_t n = 0, m = 0;
    double *x0 = NULL, *lb = NULL, *ub = NULL, *r0 = NULL;
    double *x_out = NULL, *r_out = NULL, *j_out = NULL, *g_out = NULL;
    JSValue jfn = JS_UNDEFINED;
    (void)this_val;

    if (argc < 2 || !JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "mathx.numopt.leastSquares(fun, x0, opts?): residual function and x0 required");
    if (read_vec_f64(ctx, argv[1], "mathx.numopt.leastSquares", &n, &x0) < 0)
        return JS_EXCEPTION;

    if (argc >= 3 && !JS_IsUndefined(argv[2])) {
        JSValue o = argv[2];
        if (!JS_IsObject(o) || dyn_opts_strict(ctx, o, opt_keys, countof(opt_keys))) {
            free(x0);
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "mathx.numopt.leastSquares: options must be an object");
            return JS_EXCEPTION;
        }
        JSValue mv = JS_GetPropertyStr(ctx, o, "method");
        JSValue jv = JS_GetPropertyStr(ctx, o, "jac");
        JSValue bv = JS_GetPropertyStr(ctx, o, "bounds");
        JSValue fv = JS_GetPropertyStr(ctx, o, "ftol");
        JSValue xv = JS_GetPropertyStr(ctx, o, "xtol");
        JSValue gv = JS_GetPropertyStr(ctx, o, "gtol");
        JSValue mnv = JS_GetPropertyStr(ctx, o, "maxNfev");
        JSValue miv = JS_GetPropertyStr(ctx, o, "maxIter");
        if (JS_IsException(mv) || JS_IsException(jv) || JS_IsException(bv) || JS_IsException(fv)
            || JS_IsException(xv) || JS_IsException(gv) || JS_IsException(mnv) || JS_IsException(miv)) {
            JS_FreeValue(ctx, mv); JS_FreeValue(ctx, jv); JS_FreeValue(ctx, bv); JS_FreeValue(ctx, fv);
            JS_FreeValue(ctx, xv); JS_FreeValue(ctx, gv); JS_FreeValue(ctx, mnv); JS_FreeValue(ctx, miv);
            free(x0);
            return JS_EXCEPTION;
        }
        int err = 0;
        if (!JS_IsUndefined(mv)) {
            const char* s = JS_ToCString(ctx, mv);
            if (!s) err = -1;
            else {
                if (strcmp(s, "trf") == 0) method = LAK_LS_TRF;
                else if (strcmp(s, "lm") == 0) method = LAK_LS_LM;
                else { JS_ThrowTypeError(ctx, "mathx.numopt.leastSquares: method must be 'trf' or 'lm'"); err = -1; }
                JS_FreeCString(ctx, s);
            }
        }
        if (!err && read_bounds_list(ctx, bv, n, "mathx.numopt.leastSquares", 0, -HUGE_VAL, HUGE_VAL, &lb, &ub) < 0)
            err = -1;
        if (!err && !JS_IsUndefined(jv) && !JS_IsNull(jv)) {
            if (!JS_IsFunction(ctx, jv)) { JS_ThrowTypeError(ctx, "mathx.numopt.leastSquares: jac must be a function"); err = -1; }
            else jfn = JS_DupValue(ctx, jv);
        }
        if (!err && !JS_IsUndefined(fv) && (JS_ToFloat64(ctx, &ftol, fv) < 0 || !isfinite(ftol) || ftol < 0.0)) {
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "mathx.numopt.leastSquares: ftol must be non-negative");
            err = -1;
        }
        if (!err && !JS_IsUndefined(xv) && (JS_ToFloat64(ctx, &xtol, xv) < 0 || !isfinite(xtol) || xtol < 0.0)) {
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "mathx.numopt.leastSquares: xtol must be non-negative");
            err = -1;
        }
        if (!err && !JS_IsUndefined(gv) && (JS_ToFloat64(ctx, &gtol, gv) < 0 || !isfinite(gtol) || gtol < 0.0)) {
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "mathx.numopt.leastSquares: gtol must be non-negative");
            err = -1;
        }
        if (!err && !JS_IsUndefined(mnv) && (JS_ToUint32(ctx, &max_nfev, mnv) < 0 || max_nfev == 0)) {
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "mathx.numopt.leastSquares: maxNfev must be positive");
            err = -1;
        }
        if (!err && max_nfev == 0 && !JS_IsUndefined(miv) && (JS_ToUint32(ctx, &max_nfev, miv) < 0 || max_nfev == 0)) {
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "mathx.numopt.leastSquares: maxIter must be positive");
            err = -1;
        }
        JS_FreeValue(ctx, mv); JS_FreeValue(ctx, jv); JS_FreeValue(ctx, bv); JS_FreeValue(ctx, fv);
        JS_FreeValue(ctx, xv); JS_FreeValue(ctx, gv); JS_FreeValue(ctx, mnv); JS_FreeValue(ctx, miv);
        if (err < 0) { JS_FreeValue(ctx, jfn); free(x0); free(lb); free(ub); return JS_EXCEPTION; }
    }
    if (method == LAK_LS_LM && (lb || ub)) {
        for (size_t j = 0; j < n; j++) {
            if (isfinite(lb[j]) || isfinite(ub[j])) {
                JS_FreeValue(ctx, jfn); free(x0); free(lb); free(ub);
                return JS_ThrowRangeError(ctx, "mathx.numopt.leastSquares: method 'lm' does not support bounds (use 'trf')");
            }
        }
    }

    JSValue ta_x = make_f64_typed_array(ctx, n, x0);
    if (JS_IsException(ta_x)) { JS_FreeValue(ctx, jfn); free(x0); free(lb); free(ub); return JS_EXCEPTION; }
    JSValue probe = JS_Call(ctx, argv[0], JS_UNDEFINED, 1, &ta_x);
    if (JS_IsException(probe)) {
        JS_FreeValue(ctx, ta_x); JS_FreeValue(ctx, jfn); free(x0); free(lb); free(ub);
        return JS_EXCEPTION;
    }
    if (read_vec_f64(ctx, probe, "mathx.numopt.leastSquares", &m, &r0) < 0) {
        JS_FreeValue(ctx, probe); JS_FreeValue(ctx, ta_x); JS_FreeValue(ctx, jfn); free(x0); free(lb); free(ub);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, probe);
    free(r0);
    if (method == LAK_LS_LM && m < n) {
        JS_FreeValue(ctx, ta_x); JS_FreeValue(ctx, jfn); free(x0); free(lb); free(ub);
        return JS_ThrowRangeError(ctx, "mathx.numopt.leastSquares: method 'lm' requires number of residuals m >= n");
    }

    if (max_nfev == 0) max_nfev = (uint32_t)(100u * n);
    if (opt_alloc_f64_js(ctx, n, 1, 0, &x_out) < 0
        || opt_alloc_f64_js(ctx, m, 1, 0, &r_out) < 0
        || opt_alloc_f64_js(ctx, m, n, 0, &j_out) < 0
        || opt_alloc_f64_js(ctx, n, 1, 0, &g_out) < 0) {
        JS_FreeValue(ctx, ta_x); JS_FreeValue(ctx, jfn);
        free(x0); free(lb); free(ub); free(x_out); free(r_out); free(j_out);
        return JS_EXCEPTION;
    }

    opt_js_cb_t cb;
    memset(&cb, 0, sizeof cb);
    cb.ctx = ctx; cb.fn = argv[0]; cb.gfn = jfn; cb.ta_x = ta_x; cb.n = n; cb.m = m;

    lak_ls_res_t r;
    int rc = lak_opt_least_squares(n, m, method, x0, lb, ub, js_res_trampoline,
        JS_IsUndefined(jfn) ? NULL : js_ls_jac_trampoline, &cb,
        ftol, xtol, gtol, (size_t)max_nfev, x_out, r_out, j_out, g_out, &r);

    JS_FreeValue(ctx, ta_x); JS_FreeValue(ctx, jfn);
    free(x0); free(lb); free(ub);
    if (rc == LAK_ECALLBACK) { free(x_out); free(r_out); free(j_out); free(g_out); return JS_EXCEPTION; }
    if (rc != LAK_OK) {
        free(x_out); free(r_out); free(j_out); free(g_out);
        return JS_ThrowRangeError(ctx, "mathx.numopt.leastSquares: non-finite residual or Jacobian");
    }

    JSValue obj = JS_NewObject(ctx);
    JSValue xjs = make_f64_typed_array(ctx, n, x_out);
    JSValue fjs = make_f64_typed_array(ctx, m, r_out);
    JSValue fjs2 = make_f64_typed_array(ctx, m, r_out);
    JSValue jjs = make_nd2_f64(ctx, m, n, j_out);
    JSValue gjs = make_f64_typed_array(ctx, n, g_out);
    free(x_out); free(r_out); free(j_out); free(g_out);
    if (JS_IsException(obj) || JS_IsException(xjs) || JS_IsException(fjs) || JS_IsException(fjs2)
        || JS_IsException(jjs) || JS_IsException(gjs)) {
        JS_FreeValue(ctx, xjs); JS_FreeValue(ctx, fjs); JS_FreeValue(ctx, fjs2);
        JS_FreeValue(ctx, jjs); JS_FreeValue(ctx, gjs); JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "x", xjs, JS_PROP_C_W_E) < 0) { xjs = JS_UNDEFINED; goto fail_ls; }
    xjs = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, obj, "fun", fjs, JS_PROP_C_W_E) < 0) { fjs = JS_UNDEFINED; goto fail_ls; }
    fjs = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, obj, "residuals", fjs2, JS_PROP_C_W_E) < 0) { fjs2 = JS_UNDEFINED; goto fail_ls; }
    fjs2 = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, obj, "jac", jjs, JS_PROP_C_W_E) < 0) { jjs = JS_UNDEFINED; goto fail_ls; }
    jjs = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, obj, "grad", gjs, JS_PROP_C_W_E) < 0) { gjs = JS_UNDEFINED; goto fail_ls; }
    gjs = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, obj, "cost", JS_NewFloat64(ctx, r.cost), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "optimality", JS_NewFloat64(ctx, r.optimality), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "nit", JS_NewInt64(ctx, (int64_t)r.nit), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "nfev", JS_NewInt64(ctx, (int64_t)r.nfev + 1u), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "njev", JS_NewInt64(ctx, (int64_t)r.njev), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "status", JS_NewInt32(ctx, r.status), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "success", JS_NewBool(ctx, r.success), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "message", JS_NewString(ctx, r.message ? r.message : ""), JS_PROP_C_W_E) < 0)
        goto fail_ls;
    return obj;
fail_ls:
    JS_FreeValue(ctx, xjs); JS_FreeValue(ctx, fjs); JS_FreeValue(ctx, fjs2);
    JS_FreeValue(ctx, jjs); JS_FreeValue(ctx, gjs); JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static int read_lp_matrix(JSContext* ctx, JSValueConst mv, JSValueConst bv, size_t n, const char* fn,
    const char* name, size_t* m_out, double** mat_out, double** rhs_out)
{
    if (JS_IsUndefined(mv) && JS_IsUndefined(bv)) {
        *m_out = 0; *mat_out = NULL; *rhs_out = NULL;
        return 0;
    }
    if (JS_IsUndefined(mv) || JS_IsUndefined(bv)) {
        JS_ThrowTypeError(ctx, "%s: A_%s and b_%s must both be provided", fn, name, name);
        return -1;
    }
    dyn_nd_t vm;
    JSValue km = dyna_nd_from_value(ctx, mv, -1, &vm);
    if (JS_IsException(km)) return -1;
    if (vm.ndim != 2 || (size_t)vm.shape[1] != n) {
        JS_FreeValue(ctx, km);
        JS_ThrowRangeError(ctx, "%s: A_%s must have 2 dimensions with %zu columns", fn, name, n);
        return -1;
    }
    size_t m = (size_t)vm.shape[0];
    double *mat = NULL, *rhs = NULL;
    if (opt_alloc_f64_js(ctx, m, n, 0, &mat) < 0) {
        JS_FreeValue(ctx, km);
        return -1;
    }
    if (m > 0) dyn_nd_to_f64(&vm, mat);
    JS_FreeValue(ctx, km);

    dyn_nd_t vb;
    JSValue kb = dyna_nd_from_value(ctx, bv, -1, &vb);
    if (JS_IsException(kb)) { free(mat); return -1; }
    if (vb.ndim != 1 || (size_t)vb.shape[0] != m) {
        JS_FreeValue(ctx, kb); free(mat);
        JS_ThrowRangeError(ctx, "%s: b_%s length must match A_%s row count %zu", fn, name, name, m);
        return -1;
    }
    if (opt_alloc_f64_js(ctx, m, 1, 0, &rhs) < 0) {
        JS_FreeValue(ctx, kb); free(mat);
        return -1;
    }
    if (m > 0) dyn_nd_to_f64(&vb, rhs);
    JS_FreeValue(ctx, kb);
    *m_out = m; *mat_out = mat; *rhs_out = rhs;
    return 0;
}

static JSValue numopt_linprog(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const opt_keys[] = { "A_ub", "b_ub", "A_eq", "b_eq", "bounds", "method", "maxIter", "tol" };
    size_t n = 0, m_ub = 0, m_eq = 0;
    double *c = NULL, *a_ub = NULL, *b_ub = NULL, *a_eq = NULL, *b_eq = NULL, *lb = NULL, *ub = NULL;
    double *x_out = NULL, *slack_out = NULL, *con_out = NULL;
    double tol = 1e-9;
    uint32_t max_iter = 10000;
    (void)this_val;

    if (argc < 1)
        return JS_ThrowTypeError(ctx, "mathx.numopt.linprog(c, opts?): objective vector c is required");
    if (read_vec_f64(ctx, argv[0], "mathx.numopt.linprog", &n, &c) < 0)
        return JS_EXCEPTION;

    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        JSValue o = argv[1];
        if (!JS_IsObject(o) || dyn_opts_strict(ctx, o, opt_keys, countof(opt_keys))) {
            free(c);
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "mathx.numopt.linprog: options must be an object");
            return JS_EXCEPTION;
        }
        JSValue aubv = JS_GetPropertyStr(ctx, o, "A_ub");
        JSValue bubv = JS_GetPropertyStr(ctx, o, "b_ub");
        JSValue aeqv = JS_GetPropertyStr(ctx, o, "A_eq");
        JSValue beqv = JS_GetPropertyStr(ctx, o, "b_eq");
        JSValue bv = JS_GetPropertyStr(ctx, o, "bounds");
        JSValue mv = JS_GetPropertyStr(ctx, o, "method");
        JSValue iv = JS_GetPropertyStr(ctx, o, "maxIter");
        JSValue tv = JS_GetPropertyStr(ctx, o, "tol");
        if (JS_IsException(aubv) || JS_IsException(bubv) || JS_IsException(aeqv) || JS_IsException(beqv)
            || JS_IsException(bv) || JS_IsException(mv) || JS_IsException(iv) || JS_IsException(tv)) {
            JS_FreeValue(ctx, aubv); JS_FreeValue(ctx, bubv); JS_FreeValue(ctx, aeqv); JS_FreeValue(ctx, beqv);
            JS_FreeValue(ctx, bv); JS_FreeValue(ctx, mv); JS_FreeValue(ctx, iv); JS_FreeValue(ctx, tv);
            free(c);
            return JS_EXCEPTION;
        }
        int err = 0;
        if (read_lp_matrix(ctx, aubv, bubv, n, "mathx.numopt.linprog", "ub", &m_ub, &a_ub, &b_ub) < 0) err = -1;
        if (!err && read_lp_matrix(ctx, aeqv, beqv, n, "mathx.numopt.linprog", "eq", &m_eq, &a_eq, &b_eq) < 0) err = -1;
        if (!err && read_bounds_list(ctx, bv, n, "mathx.numopt.linprog", 1, 0.0, HUGE_VAL, &lb, &ub) < 0) err = -1;
        if (!err && !JS_IsUndefined(mv)) {
            const char* s = JS_ToCString(ctx, mv);
            if (!s) err = -1;
            else {
                if (strcmp(s, "highs") != 0 && strcmp(s, "revised-simplex") != 0) {
                    JS_ThrowTypeError(ctx, "mathx.numopt.linprog: method must be 'highs' or 'revised-simplex'");
                    err = -1;
                }
                JS_FreeCString(ctx, s);
            }
        }
        if (!err && !JS_IsUndefined(iv) && (JS_ToUint32(ctx, &max_iter, iv) < 0 || max_iter == 0)) {
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "mathx.numopt.linprog: maxIter must be positive");
            err = -1;
        }
        if (!err && !JS_IsUndefined(tv) && (JS_ToFloat64(ctx, &tol, tv) < 0 || !isfinite(tol) || tol <= 0.0)) {
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "mathx.numopt.linprog: tol must be positive");
            err = -1;
        }
        JS_FreeValue(ctx, aubv); JS_FreeValue(ctx, bubv); JS_FreeValue(ctx, aeqv); JS_FreeValue(ctx, beqv);
        JS_FreeValue(ctx, bv); JS_FreeValue(ctx, mv); JS_FreeValue(ctx, iv); JS_FreeValue(ctx, tv);
        if (err < 0) {
            free(c); free(a_ub); free(b_ub); free(a_eq); free(b_eq); free(lb); free(ub);
            return JS_EXCEPTION;
        }
    }

    if (opt_alloc_f64_js(ctx, n, 1, 1, &x_out) < 0
        || opt_alloc_f64_js(ctx, m_ub, 1, 0, &slack_out) < 0
        || opt_alloc_f64_js(ctx, m_eq, 1, 0, &con_out) < 0) {
        free(c); free(a_ub); free(b_ub); free(a_eq); free(b_eq); free(lb); free(ub);
        free(x_out); free(slack_out);
        return JS_EXCEPTION;
    }

    lak_lp_res_t r;
    int rc = lak_opt_linprog(n, m_ub, m_eq, c, a_ub, b_ub, a_eq, b_eq, lb, ub, tol, (size_t)max_iter,
        x_out, slack_out, con_out, &r);
    free(c); free(a_ub); free(b_ub); free(a_eq); free(b_eq); free(lb); free(ub);
    if (rc == LAK_ENOMEM) { free(x_out); free(slack_out); free(con_out); return JS_ThrowOutOfMemory(ctx); }
    if (rc != LAK_OK) { free(x_out); free(slack_out); free(con_out); return JS_ThrowRangeError(ctx, "mathx.numopt.linprog: invalid non-finite inputs"); }

    JSValue obj = JS_NewObject(ctx);
    JSValue xjs = make_f64_typed_array(ctx, r.success ? n : 0, x_out);
    JSValue sjs = make_f64_typed_array(ctx, r.success ? m_ub : 0, slack_out);
    JSValue cjs = make_f64_typed_array(ctx, r.success ? m_eq : 0, con_out);
    free(x_out); free(slack_out); free(con_out);
    if (JS_IsException(obj) || JS_IsException(xjs) || JS_IsException(sjs) || JS_IsException(cjs)) {
        JS_FreeValue(ctx, xjs); JS_FreeValue(ctx, sjs); JS_FreeValue(ctx, cjs); JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "x", xjs, JS_PROP_C_W_E) < 0) { xjs = JS_UNDEFINED; goto fail_lp; }
    xjs = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, obj, "slack", sjs, JS_PROP_C_W_E) < 0) { sjs = JS_UNDEFINED; goto fail_lp; }
    sjs = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, obj, "con", cjs, JS_PROP_C_W_E) < 0) { cjs = JS_UNDEFINED; goto fail_lp; }
    cjs = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, obj, "fun", JS_NewFloat64(ctx, r.fun), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "nit", JS_NewInt64(ctx, (int64_t)r.nit), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "nfev", JS_NewInt64(ctx, (int64_t)r.nfev), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "status", JS_NewInt32(ctx, r.status), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "success", JS_NewBool(ctx, r.success), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "message", JS_NewString(ctx, r.message ? r.message : ""), JS_PROP_C_W_E) < 0)
        goto fail_lp;
    return obj;
fail_lp:
    JS_FreeValue(ctx, xjs); JS_FreeValue(ctx, sjs); JS_FreeValue(ctx, cjs); JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

typedef struct {
    lak_ode_res_t sol;
} ode_sol_box_t;

static JSClassID dyna_ode_sol_cid = 0;

static void ode_sol_finalizer(JSRuntime* rt, JSValue val)
{
    ode_sol_box_t* box = (ode_sol_box_t*)JS_GetOpaque(val, dyna_ode_sol_cid);
    (void)rt;
    if (box) {
        lak_ode_res_free(&box->sol);
        free(box);
    }
}

static JSClassDef ode_sol_class = {
    "DynaOdeSolution",
    .finalizer = ode_sol_finalizer,
};

static JSValue ode_sol_call(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* func_data)
{
    ode_sol_box_t* box = (ode_sol_box_t*)JS_GetOpaque(func_data[0], dyna_ode_sol_cid);
    (void)this_val; (void)magic;
    if (!box)
        return JS_ThrowTypeError(ctx, "OdeSolution: invalid state");
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "sol(t): t is required");

    size_t n = box->sol.n;
    if (JS_IsNumber(argv[0])) {
        double t = 0.0;
        double* y = NULL;
        if (JS_ToFloat64(ctx, &t, argv[0]) < 0 || !isfinite(t)) {
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "sol(t): t must be finite");
            return JS_EXCEPTION;
        }
        if (opt_alloc_f64_js(ctx, n, 1, 0, &y) < 0) return JS_EXCEPTION;
        int rc;
        if (box->sol.n_segs == 0 && box->sol.n_steps > 0 && box->sol.y) {
            memcpy(y, box->sol.y, n * sizeof(double));
            rc = LAK_OK;
        } else {
            rc = lak_ode_eval_dense(&box->sol, t, y);
        }
        if (rc != LAK_OK) { free(y); return JS_ThrowRangeError(ctx, "sol(t): failed to evaluate"); }
        JSValue r = make_f64_typed_array(ctx, n, y);
        free(y);
        return r;
    }

    size_t m = 0;
    double* ts = NULL;
    if (read_vec_f64(ctx, argv[0], "OdeSolution", &m, &ts) < 0)
        return JS_EXCEPTION;
    void* p = NULL;
    int64_t sh[2] = { (int64_t)n, (int64_t)m };
    JSValue nd = dyna_nd_new(ctx, DYN_ND_F64, 2, sh, &p);
    if (JS_IsException(nd)) { free(ts); return JS_EXCEPTION; }
    double* yt = NULL;
    if (opt_alloc_f64_js(ctx, n, 1, 0, &yt) < 0 || !ts || !yt) { JS_FreeValue(ctx, nd); free(ts); free(yt); return JS_EXCEPTION; }
    double* dst = (double*)p;
    for (size_t k = 0; k < m; k++) {
        if (box->sol.n_segs == 0 && box->sol.n_steps > 0 && box->sol.y)
            memcpy(yt, box->sol.y, n * sizeof(double));
        else
            lak_ode_eval_dense(&box->sol, ts[k], yt);
        if (dst) {
            for (size_t i = 0; i < n; i++)
                dst[i * m + k] = yt[i];
        }
    }
    free(yt);
    free(ts);
    return nd;
}

static JSValue integrate_solve_ivp(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const opt_keys[] = {
        "method", "tEval", "events", "jac", "rtol", "atol", "maxStep", "firstStep", "denseOutput", "maxSteps"
    };
    int method = LAK_ODE_RK45, dense_out = 0;
    double t0 = 0.0, tf = 0.0, rtol = 1e-3, max_step = 0.0, first_step = 0.0;
    uint32_t max_steps = 100000;
    size_t n = 0, n_eval = 0, n_atol = 1, n_ev = 0;
    double *y0 = NULL, *t_eval = NULL, *atol = NULL;
    double atol_scalar = 1e-6;
    JSValue jfn = JS_UNDEFINED;
    JSValue* ev_fns = NULL;
    int *ev_term = NULL, *ev_dir = NULL;
    (void)this_val;

    if (argc < 3 || !JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "mathx.integrate.solveIVP(fun, tSpan, y0, opts?): function, tSpan, and y0 required");

    if (!JS_IsArray(ctx, argv[1]))
        return JS_ThrowTypeError(ctx, "mathx.integrate.solveIVP: tSpan must be [t0, tEnd]");
    JSValue ts0 = JS_GetPropertyUint32(ctx, argv[1], 0);
    JSValue ts1 = JS_GetPropertyUint32(ctx, argv[1], 1);
    if (JS_IsException(ts0) || JS_IsException(ts1) || JS_ToFloat64(ctx, &t0, ts0) < 0 || JS_ToFloat64(ctx, &tf, ts1) < 0) {
        JS_FreeValue(ctx, ts0); JS_FreeValue(ctx, ts1);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, ts0); JS_FreeValue(ctx, ts1);
    if (!isfinite(t0) || !isfinite(tf))
        return JS_ThrowRangeError(ctx, "mathx.integrate.solveIVP: tSpan endpoints must be finite");

    if (read_vec_f64(ctx, argv[2], "mathx.integrate.solveIVP", &n, &y0) < 0)
        return JS_EXCEPTION;

    if (argc >= 4 && !JS_IsUndefined(argv[3])) {
        JSValue o = argv[3];
        if (!JS_IsObject(o) || dyn_opts_strict(ctx, o, opt_keys, countof(opt_keys))) {
            free(y0);
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "mathx.integrate.solveIVP: options must be an object");
            return JS_EXCEPTION;
        }
        JSValue mv = JS_GetPropertyStr(ctx, o, "method");
        JSValue tev = JS_GetPropertyStr(ctx, o, "tEval");
        JSValue evv = JS_GetPropertyStr(ctx, o, "events");
        JSValue jv = JS_GetPropertyStr(ctx, o, "jac");
        JSValue rv = JS_GetPropertyStr(ctx, o, "rtol");
        JSValue av = JS_GetPropertyStr(ctx, o, "atol");
        JSValue msv = JS_GetPropertyStr(ctx, o, "maxStep");
        JSValue fsv = JS_GetPropertyStr(ctx, o, "firstStep");
        JSValue dov = JS_GetPropertyStr(ctx, o, "denseOutput");
        JSValue mxsv = JS_GetPropertyStr(ctx, o, "maxSteps");
        if (JS_IsException(mv) || JS_IsException(tev) || JS_IsException(evv) || JS_IsException(jv)
            || JS_IsException(rv) || JS_IsException(av) || JS_IsException(msv) || JS_IsException(fsv)
            || JS_IsException(dov) || JS_IsException(mxsv)) {
            JS_FreeValue(ctx, mv); JS_FreeValue(ctx, tev); JS_FreeValue(ctx, evv); JS_FreeValue(ctx, jv);
            JS_FreeValue(ctx, rv); JS_FreeValue(ctx, av); JS_FreeValue(ctx, msv); JS_FreeValue(ctx, fsv);
            JS_FreeValue(ctx, dov); JS_FreeValue(ctx, mxsv);
            free(y0);
            return JS_EXCEPTION;
        }
        int err = 0;
        if (!JS_IsUndefined(mv)) {
            const char* s = JS_ToCString(ctx, mv);
            if (!s) err = -1;
            else {
                if (strcmp(s, "rk45") == 0 || strcmp(s, "RK45") == 0) method = LAK_ODE_RK45;
                else if (strcmp(s, "radau") == 0 || strcmp(s, "Radau") == 0) method = LAK_ODE_RADAU;
                else { JS_ThrowTypeError(ctx, "mathx.integrate.solveIVP: method must be 'rk45' or 'radau'"); err = -1; }
                JS_FreeCString(ctx, s);
            }
        }
        if (!err && !JS_IsUndefined(tev) && !JS_IsNull(tev)) {
            if (read_vec_f64(ctx, tev, "mathx.integrate.solveIVP", &n_eval, &t_eval) < 0) err = -1;
            else {
                double dir = (tf >= t0) ? 1.0 : -1.0;
                for (size_t k = 0; k < n_eval; k++) {
                    if (!isfinite(t_eval[k]) || dir * (t_eval[k] - t0) < -1e-13 || dir * (t_eval[k] - tf) > 1e-13
                        || (k > 0 && dir * (t_eval[k] - t_eval[k - 1u]) < 0.0)) {
                        JS_ThrowRangeError(ctx, "mathx.integrate.solveIVP: tEval must be sorted within tSpan");
                        err = -1;
                        break;
                    }
                }
            }
        }
        if (!err && !JS_IsUndefined(jv) && !JS_IsNull(jv)) {
            if (!JS_IsFunction(ctx, jv)) { JS_ThrowTypeError(ctx, "mathx.integrate.solveIVP: jac must be a function"); err = -1; }
            else jfn = JS_DupValue(ctx, jv);
        }
        if (!err && !JS_IsUndefined(rv) && (JS_ToFloat64(ctx, &rtol, rv) < 0 || !isfinite(rtol) || rtol <= 0.0)) {
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "mathx.integrate.solveIVP: rtol must be positive");
            err = -1;
        }
        if (!err && !JS_IsUndefined(av)) {
            if (JS_IsNumber(av)) {
                if (JS_ToFloat64(ctx, &atol_scalar, av) < 0 || !isfinite(atol_scalar) || atol_scalar <= 0.0) {
                    if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "mathx.integrate.solveIVP: atol must be positive");
                    err = -1;
                }
            } else {
                if (read_vec_f64(ctx, av, "mathx.integrate.solveIVP", &n_atol, &atol) < 0) err = -1;
                else if (n_atol != 1u && n_atol != n) {
                    JS_ThrowRangeError(ctx, "mathx.integrate.solveIVP: atol vector length must match y0");
                    err = -1;
                } else {
                    for (size_t i = 0; i < n_atol; i++) {
                        if (!isfinite(atol[i]) || atol[i] <= 0.0) {
                            JS_ThrowRangeError(ctx, "mathx.integrate.solveIVP: atol entries must be positive");
                            err = -1;
                            break;
                        }
                    }
                }
            }
        }
        if (!err && !JS_IsUndefined(msv) && (JS_ToFloat64(ctx, &max_step, msv) < 0 || isnan(max_step) || max_step <= 0.0)) {
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "mathx.integrate.solveIVP: maxStep must be positive");
            err = -1;
        }
        if (!err && !JS_IsUndefined(fsv) && (JS_ToFloat64(ctx, &first_step, fsv) < 0 || !isfinite(first_step) || first_step <= 0.0)) {
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "mathx.integrate.solveIVP: firstStep must be positive");
            err = -1;
        }
        if (!err && !JS_IsUndefined(dov)) dense_out = JS_ToBool(ctx, dov);
        if (!err && !JS_IsUndefined(mxsv) && (JS_ToUint32(ctx, &max_steps, mxsv) < 0 || max_steps == 0)) {
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "mathx.integrate.solveIVP: maxSteps must be positive");
            err = -1;
        }
        if (!err && !JS_IsUndefined(evv) && !JS_IsNull(evv)) {
            uint32_t elen = 1;
            int single_fn = JS_IsFunction(ctx, evv);
            if (!single_fn) {
                if (!JS_IsArray(ctx, evv)) { JS_ThrowTypeError(ctx, "mathx.integrate.solveIVP: events must be function or array"); err = -1; }
                else {
                    JSValue elv = JS_GetPropertyStr(ctx, evv, "length");
                    if (JS_IsException(elv) || JS_ToUint32(ctx, &elen, elv) < 0) { JS_FreeValue(ctx, elv); err = -1; }
                    else JS_FreeValue(ctx, elv);
                }
            }
            if (!err && elen > 0) {
                n_ev = elen;
                ev_fns = (JSValue*)malloc(n_ev * sizeof(JSValue));
                ev_term = (int*)calloc(n_ev, sizeof(int));
                ev_dir = (int*)calloc(n_ev, sizeof(int));
                if (!ev_fns || !ev_term || !ev_dir) {
                    JS_ThrowOutOfMemory(ctx);
                    n_ev = 0;
                    err = -1;
                } else {
                    for (size_t k = 0; k < n_ev; k++) {
                        JSValue ef = single_fn ? JS_DupValue(ctx, evv) : JS_GetPropertyUint32(ctx, evv, (uint32_t)k);
                        ev_fns[k] = ef;
                        if (JS_IsException(ef) || !JS_IsFunction(ctx, ef)) {
                            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "mathx.integrate.solveIVP: event entry must be a function");
                            for (size_t q = 0; q <= k; q++) JS_FreeValue(ctx, ev_fns[q]);
                            n_ev = 0;
                            err = -1;
                            break;
                        }
                        JSValue tv2 = JS_GetPropertyStr(ctx, ef, "terminal");
                        JSValue dv2 = JS_GetPropertyStr(ctx, ef, "direction");
                        if (!JS_IsException(tv2) && !JS_IsUndefined(tv2)) ev_term[k] = JS_ToBool(ctx, tv2);
                        if (!JS_IsException(dv2) && !JS_IsUndefined(dv2)) {
                            double dnum = 0.0;
                            if (JS_ToFloat64(ctx, &dnum, dv2) == 0 && !isnan(dnum))
                                ev_dir[k] = (dnum > 0.0) ? 1 : ((dnum < 0.0) ? -1 : 0);
                        }
                        JS_FreeValue(ctx, tv2); JS_FreeValue(ctx, dv2);
                    }
                }
            }
        }
        JS_FreeValue(ctx, mv); JS_FreeValue(ctx, tev); JS_FreeValue(ctx, evv); JS_FreeValue(ctx, jv);
        JS_FreeValue(ctx, rv); JS_FreeValue(ctx, av); JS_FreeValue(ctx, msv); JS_FreeValue(ctx, fsv);
        JS_FreeValue(ctx, dov); JS_FreeValue(ctx, mxsv);
        if (err < 0) {
            for (size_t k = 0; k < n_ev; k++) JS_FreeValue(ctx, ev_fns[k]);
            free(ev_fns); free(ev_term); free(ev_dir);
            JS_FreeValue(ctx, jfn); free(y0); free(t_eval); free(atol);
            return JS_EXCEPTION;
        }
    }

    JSValue ta_y = make_f64_typed_array(ctx, n, y0);
    if (JS_IsException(ta_y)) {
        for (size_t k = 0; k < n_ev; k++) JS_FreeValue(ctx, ev_fns[k]);
        free(ev_fns); free(ev_term); free(ev_dir);
        JS_FreeValue(ctx, jfn); free(y0); free(t_eval); free(atol);
        return JS_EXCEPTION;
    }

    opt_js_cb_t cb;
    memset(&cb, 0, sizeof cb);
    cb.ctx = ctx; cb.fn = argv[0]; cb.gfn = jfn; cb.ev_fns = ev_fns; cb.n_ev = n_ev; cb.ta_x = ta_y; cb.n = n;

    lak_ode_res_t res;
    int rc = lak_ode_solve_ivp(n, t0, tf, y0, method, js_ode_trampoline,
        JS_IsUndefined(jfn) ? NULL : js_ode_jac_trampoline,
        n_ev, n_ev ? js_ode_ev_trampoline : NULL, ev_term, ev_dir, &cb,
        t_eval, n_eval, rtol, atol ? atol : &atol_scalar, atol ? n_atol : 1u,
        first_step, max_step, (size_t)max_steps, dense_out, &res);

    JS_FreeValue(ctx, ta_y);
    for (size_t k = 0; k < n_ev; k++) JS_FreeValue(ctx, ev_fns[k]);
    free(ev_fns); free(ev_term); free(ev_dir);
    JS_FreeValue(ctx, jfn); free(y0); free(t_eval); free(atol);

    if (rc == LAK_ECALLBACK) { lak_ode_res_free(&res); return JS_EXCEPTION; }
    if (rc == LAK_ENOMEM) { lak_ode_res_free(&res); return JS_ThrowOutOfMemory(ctx); }
    if (rc != LAK_OK) { lak_ode_res_free(&res); return JS_ThrowRangeError(ctx, "mathx.integrate.solveIVP: invalid inputs"); }

    JSValue obj = JS_NewObject(ctx);
    JSValue t_js = make_f64_typed_array(ctx, res.n_steps, res.t);
    void* yp = NULL;
    int64_t ysh[2] = { (int64_t)n, (int64_t)res.n_steps };
    JSValue y_js = dyna_nd_new(ctx, DYN_ND_F64, 2, ysh, &yp);
    if (yp && res.n_steps > 0) {
        double* ydst = (double*)yp;
        const size_t tile = 32u;
        for (size_t i0 = 0; i0 < n; i0 += tile) {
            size_t i1 = i0 + tile < n ? i0 + tile : n;
            for (size_t k0 = 0; k0 < res.n_steps; k0 += tile) {
                size_t k1 = k0 + tile < res.n_steps ? k0 + tile : res.n_steps;
                for (size_t i = i0; i < i1; i++) {
                    double* dst_row = ydst + i * res.n_steps;
                    for (size_t k = k0; k < k1; k++)
                        dst_row[k] = res.y[k * n + i];
                }
            }
        }
    }

    JSValue tev_js = JS_NewArray(ctx);
    JSValue yev_js = JS_NewArray(ctx);
    if (JS_IsException(obj) || JS_IsException(t_js) || JS_IsException(y_js) || JS_IsException(tev_js) || JS_IsException(yev_js)) {
        JS_FreeValue(ctx, t_js); JS_FreeValue(ctx, y_js); JS_FreeValue(ctx, tev_js); JS_FreeValue(ctx, yev_js); JS_FreeValue(ctx, obj);
        lak_ode_res_free(&res);
        return JS_EXCEPTION;
    }
    for (size_t k = 0; k < res.n_events; k++) {
        size_t ec = res.ev_counts[k];
        JSValue et = make_f64_typed_array(ctx, ec, res.ev_t[k]);
        void* eyp = NULL;
        int64_t esh[2] = { (int64_t)ec, (int64_t)n };
        JSValue ey = dyna_nd_new(ctx, DYN_ND_F64, 2, esh, &eyp);
        if (eyp && ec > 0) memcpy(eyp, res.ev_y[k], ec * n * sizeof(double));
        if (JS_IsException(et) || JS_IsException(ey)) {
            JS_FreeValue(ctx, et); JS_FreeValue(ctx, ey);
            JS_FreeValue(ctx, t_js); JS_FreeValue(ctx, y_js); JS_FreeValue(ctx, tev_js); JS_FreeValue(ctx, yev_js); JS_FreeValue(ctx, obj);
            lak_ode_res_free(&res);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, tev_js, (uint32_t)k, et, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, ey);
            JS_FreeValue(ctx, t_js); JS_FreeValue(ctx, y_js); JS_FreeValue(ctx, tev_js); JS_FreeValue(ctx, yev_js); JS_FreeValue(ctx, obj);
            lak_ode_res_free(&res);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, yev_js, (uint32_t)k, ey, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, t_js); JS_FreeValue(ctx, y_js); JS_FreeValue(ctx, tev_js); JS_FreeValue(ctx, yev_js); JS_FreeValue(ctx, obj);
            lak_ode_res_free(&res);
            return JS_EXCEPTION;
        }
    }

    JSValue sol_fn = JS_UNDEFINED;
    if (dense_out) {
        if (dyn_class_ensure(ctx, &dyna_ode_sol_cid, &ode_sol_class) < 0) {
            JS_FreeValue(ctx, t_js); JS_FreeValue(ctx, y_js); JS_FreeValue(ctx, tev_js); JS_FreeValue(ctx, yev_js); JS_FreeValue(ctx, obj);
            lak_ode_res_free(&res);
            return JS_EXCEPTION;
        }
        ode_sol_box_t* box = (ode_sol_box_t*)calloc(1, sizeof *box);
        JSValue hobj = box ? JS_NewObjectClass(ctx, (int)dyna_ode_sol_cid) : JS_EXCEPTION;
        if (!box || JS_IsException(hobj)) {
            free(box);
            JS_FreeValue(ctx, hobj);
            JS_FreeValue(ctx, t_js); JS_FreeValue(ctx, y_js); JS_FreeValue(ctx, tev_js); JS_FreeValue(ctx, yev_js); JS_FreeValue(ctx, obj);
            lak_ode_res_free(&res);
            return JS_EXCEPTION;
        }
        box->sol.n = res.n;
        box->sol.n_segs = res.n_segs;
        box->sol.cap_segs = res.cap_segs;
        box->sol.seg_meta = res.seg_meta;
        box->sol.seg_coeffs = res.seg_coeffs;
        box->sol.coeff_len = res.coeff_len;
        box->sol.coeff_cap = res.coeff_cap;
        if (res.n_segs == 0 && res.n_steps > 0) {
            // Transfer single initial point so sol(t0) works for degenerate t0 == tEnd
            box->sol.n_steps = 1;
            if (opt_alloc_f64_js(ctx, n, 1, 0, &box->sol.y) == 0)
                memcpy(box->sol.y, res.y, n * sizeof(double));
        }
        res.seg_meta = NULL; res.seg_coeffs = NULL; res.n_segs = 0;
        JS_SetOpaque(hobj, box);
        sol_fn = JS_NewCFunctionData(ctx, ode_sol_call, 1, 0, 1, &hobj);
        JS_FreeValue(ctx, hobj);
        if (JS_IsException(sol_fn)) {
            JS_FreeValue(ctx, t_js); JS_FreeValue(ctx, y_js); JS_FreeValue(ctx, tev_js); JS_FreeValue(ctx, yev_js); JS_FreeValue(ctx, obj);
            lak_ode_res_free(&res);
            return JS_EXCEPTION;
        }
    }

    int succ = res.success, stat = res.status;
    size_t nfev = res.nfev, njev = res.njev, nlu = res.nlu;
    const char* msg = res.message ? res.message : "";
    lak_ode_res_free(&res);

    if (JS_DefinePropertyValueStr(ctx, obj, "t", t_js, JS_PROP_C_W_E) < 0) { t_js = JS_UNDEFINED; goto fail_ivp; }
    t_js = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, obj, "y", y_js, JS_PROP_C_W_E) < 0) { y_js = JS_UNDEFINED; goto fail_ivp; }
    y_js = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, obj, "tEvents", tev_js, JS_PROP_C_W_E) < 0) { tev_js = JS_UNDEFINED; goto fail_ivp; }
    tev_js = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, obj, "yEvents", yev_js, JS_PROP_C_W_E) < 0) { yev_js = JS_UNDEFINED; goto fail_ivp; }
    yev_js = JS_UNDEFINED;
    if (!JS_IsUndefined(sol_fn)) {
        if (JS_DefinePropertyValueStr(ctx, obj, "sol", sol_fn, JS_PROP_C_W_E) < 0) { sol_fn = JS_UNDEFINED; goto fail_ivp; }
        sol_fn = JS_UNDEFINED;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "nfev", JS_NewInt64(ctx, (int64_t)nfev), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "njev", JS_NewInt64(ctx, (int64_t)njev), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "nlu", JS_NewInt64(ctx, (int64_t)nlu), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "status", JS_NewInt32(ctx, stat), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "success", JS_NewBool(ctx, succ), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "message", JS_NewString(ctx, msg), JS_PROP_C_W_E) < 0)
        goto fail_ivp;
    return obj;
fail_ivp:
    JS_FreeValue(ctx, sol_fn); JS_FreeValue(ctx, t_js); JS_FreeValue(ctx, y_js);
    JS_FreeValue(ctx, tev_js); JS_FreeValue(ctx, yev_js); JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static const JSCFunctionListEntry numopt_funcs[] = {
    JS_CFUNC_DEF("rootScalar", 3, numopt_root_scalar),
    JS_CFUNC_DEF("minimize", 2, numopt_minimize),
    JS_CFUNC_DEF("leastSquares", 2, numopt_least_squares),
    JS_CFUNC_DEF("linprog", 1, numopt_linprog),
    JS_CFUNC_DEF("linearSumAssignment", 1, dyn_numopt_linear_sum_assignment),
    JS_CFUNC_DEF("ransac", 5, dyn_numopt_ransac),
};

static const JSCFunctionListEntry integrate_funcs[] = {
    JS_CFUNC_DEF("solveIVP", 3, integrate_solve_ivp),
};

int dyn_mathx_numopt_register(JSContext* ctx, JSValue numopt)
{
    return JS_SetPropertyFunctionList(ctx, numopt, numopt_funcs, countof(numopt_funcs));
}

int dyn_mathx_integrate_register(JSContext* ctx, JSValue integrate)
{
    return JS_SetPropertyFunctionList(ctx, integrate, integrate_funcs, countof(integrate_funcs));
}

#endif
