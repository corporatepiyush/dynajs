#include "dyna-nat.h"
#include "dyna-class.h"
#include "cutils.h"
#include "core/dyn-tsk.h"
#include "core/dyn-lak.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_TS)

static JSClassID dyna_ewm_cid = 0;
static JSClassID dyna_kf_cid = 0;

static int ts_alloc_f64(JSContext* ctx, size_t r, size_t c, int zero, double** out)
{
    size_t n;
    *out = NULL;
    if (r == 0 || c == 0) {
        if (ctx) JS_ThrowRangeError(ctx, "dyna:ts: zero allocation size");
        return -1;
    }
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

static JSValue make_f64_ta(JSContext* ctx, size_t n, const double* src)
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

static int read_series_1d(JSContext* ctx, JSValueConst val, const char* fn, size_t* n_out, double** vec_out)
{
    JSValue ab = JS_UNDEFINED;
    double doff = 0.0, dlen = 0.0;
    int vt = -1, vr;

    vr = JS_GetViewInfo(ctx, val, &ab, &doff, &dlen, &vt);
    if (vr < 0) return -1;
    if (vr > 0) {
        size_t sz = 0, boff = 0, blen = 0, bpe = 0;
        JS_FreeValue(ctx, ab);
        ab = JS_GetTypedArrayBuffer(ctx, val, &boff, &blen, &bpe);
        if (JS_IsException(ab)) return -1;
        uint8_t* raw = JS_GetArrayBuffer(ctx, &sz, ab);
        JS_FreeValue(ctx, ab);
        if (!raw || boff + blen > sz || blen == 0) {
            JS_ThrowRangeError(ctx, "%s: typed array must be non-empty and attached", fn);
            return -1;
        }
        if (vt == JS_TYPED_ARRAY_FLOAT64) {
            size_t n = blen / sizeof(double);
            double* out = NULL;
            if (ts_alloc_f64(ctx, n, 1, 0, &out) < 0) return -1;
            memcpy(out, raw + boff, n * sizeof(double));
            *n_out = n; *vec_out = out;
            return 0;
        }
        if (vt == JS_TYPED_ARRAY_FLOAT32) {
            size_t n = blen / sizeof(float);
            double* out = NULL;
            if (ts_alloc_f64(ctx, n, 1, 0, &out) < 0) return -1;
            for (size_t i = 0; i < n; i++) {
                float fv = 0.0f;
                memcpy(&fv, raw + boff + i * sizeof(fv), sizeof(fv));
                out[i] = (double)fv;
            }
            *n_out = n; *vec_out = out;
            return 0;
        }
        if (vt == JS_TYPED_ARRAY_INT32) {
            size_t n = blen / sizeof(int32_t);
            double* out = NULL;
            if (ts_alloc_f64(ctx, n, 1, 0, &out) < 0) return -1;
            for (size_t i = 0; i < n; i++) {
                int32_t iv = 0;
                memcpy(&iv, raw + boff + i * sizeof(iv), sizeof(iv));
                out[i] = (double)iv;
            }
            *n_out = n; *vec_out = out;
            return 0;
        }
        JS_ThrowTypeError(ctx, "%s: unsupported typed array element type", fn);
        return -1;
    }

    if (JS_IsObject(val) && !JS_IsArray(ctx, val)) {
        JSValue vv = JS_GetPropertyStr(ctx, val, "values");
        if (JS_IsException(vv)) return -1;
        if (!JS_IsUndefined(vv)) {
            int rc = read_series_1d(ctx, vv, fn, n_out, vec_out);
            JS_FreeValue(ctx, vv);
            return rc;
        }
        JS_FreeValue(ctx, vv);
    }

    if (!JS_IsArray(ctx, val)) {
        JS_ThrowTypeError(ctx, "%s: expected numeric array, Float64Array, or { values, index? }", fn);
        return -1;
    }
    JSValue lv = JS_GetPropertyStr(ctx, val, "length");
    uint32_t len = 0;
    if (JS_IsException(lv) || JS_ToUint32(ctx, &len, lv) < 0) {
        JS_FreeValue(ctx, lv);
        return -1;
    }
    JS_FreeValue(ctx, lv);
    if (len == 0) {
        JS_ThrowRangeError(ctx, "%s: series must be non-empty", fn);
        return -1;
    }
    double* out = NULL;
    if (ts_alloc_f64(ctx, len, 1, 0, &out) < 0) return -1;
    for (uint32_t i = 0; i < len; i++) {
        JSValue ev = JS_GetPropertyUint32(ctx, val, i);
        double dv = (double)NAN;
        if (JS_IsException(ev)) { free(out); return -1; }
        if (!JS_IsNull(ev) && !JS_IsUndefined(ev)) {
            if (JS_ToFloat64(ctx, &dv, ev) < 0) { JS_FreeValue(ctx, ev); free(out); return -1; }
        }
        JS_FreeValue(ctx, ev);
        out[i] = dv;
    }
    *n_out = len; *vec_out = out;
    return 0;
}

static int read_series_2d(JSContext* ctx, JSValueConst val, const char* fn, size_t* r_out, size_t* c_out, double** mat_out)
{
    if (!JS_IsArray(ctx, val)) {
        size_t n = 0;
        double* v = NULL;
        if (read_series_1d(ctx, val, fn, &n, &v) < 0) return -1;
        *r_out = n; *c_out = 1; *mat_out = v;
        return 0;
    }
    JSValue first = JS_GetPropertyUint32(ctx, val, 0);
    if (JS_IsException(first)) return -1;
    int is_2d = JS_IsArray(ctx, first);
    if (!is_2d) {
        JSValue ab = JS_UNDEFINED;
        double doff = 0.0, dlen = 0.0;
        int vt = -1, vr = JS_GetViewInfo(ctx, first, &ab, &doff, &dlen, &vt);
        if (vr < 0) { JS_FreeValue(ctx, first); return -1; }
        if (vr > 0) { is_2d = 1; JS_FreeValue(ctx, ab); }
    }
    JS_FreeValue(ctx, first);
    if (!is_2d) {
        size_t n = 0;
        double* v = NULL;
        if (read_series_1d(ctx, val, fn, &n, &v) < 0) return -1;
        *r_out = n; *c_out = 1; *mat_out = v;
        return 0;
    }
    JSValue lv = JS_GetPropertyStr(ctx, val, "length");
    uint32_t rows = 0;
    if (JS_IsException(lv) || JS_ToUint32(ctx, &rows, lv) < 0) { JS_FreeValue(ctx, lv); return -1; }
    JS_FreeValue(ctx, lv);
    if (rows == 0) { JS_ThrowRangeError(ctx, "%s: input must be non-empty", fn); return -1; }
    size_t cols = 0;
    double* mat = NULL;
    for (uint32_t i = 0; i < rows; i++) {
        JSValue rowv = JS_GetPropertyUint32(ctx, val, i);
        size_t nc = 0;
        double* rv = NULL;
        if (JS_IsException(rowv) || read_series_1d(ctx, rowv, fn, &nc, &rv) < 0) {
            JS_FreeValue(ctx, rowv); free(mat);
            return -1;
        }
        JS_FreeValue(ctx, rowv);
        if (i == 0) {
            cols = nc;
            if (ts_alloc_f64(ctx, rows, cols, 0, &mat) < 0) { free(rv); return -1; }
        } else if (nc != cols) {
            free(rv); free(mat);
            JS_ThrowRangeError(ctx, "%s: ragged 2D input", fn);
            return -1;
        }
        memcpy(mat + (size_t)i * cols, rv, cols * sizeof(double));
        free(rv);
    }
    *r_out = rows; *c_out = cols; *mat_out = mat;
    return 0;
}

static JSValue wrap_mat_ta(JSContext* ctx, size_t rows, size_t cols, const double* mat)
{
    JSValue outer = JS_NewArray(ctx);
    if (JS_IsException(outer)) return JS_EXCEPTION;
    for (size_t i = 0; i < rows; i++) {
        JSValue rta = make_f64_ta(ctx, cols, mat + i * cols);
        if (JS_IsException(rta)) {
            JS_FreeValue(ctx, outer);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, outer, (uint32_t)i, rta, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, outer);
            return JS_EXCEPTION;
        }
    }
    return outer;
}

static JSValue wrap_2d_ta(JSContext* ctx, size_t rows, size_t cols, const double* mat)
{
    if (cols == 1) return make_f64_ta(ctx, rows, mat);
    return wrap_mat_ta(ctx, rows, cols, mat);
}

static JSValue ts_rolling_op(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int kind)
{
    static const char* const keys[] = { "minPeriods", "ddof" };
    const char* name = kind == 0 ? "rollingMean" : kind == 1 ? "rollingStd" : "rollingVar";
    size_t rows = 0, cols = 0;
    double *x = NULL, *out = NULL;
    uint32_t win = 0, minp = 0;
    int32_t ddof = 1;
    (void)this_val;

    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:ts %s(series, window, opts?): series and window required", name);
    if (read_series_2d(ctx, argv[0], name, &rows, &cols, &x) < 0)
        return JS_EXCEPTION;
    if (JS_ToUint32(ctx, &win, argv[1]) < 0 || win == 0) {
        free(x);
        if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "dyna:ts %s: window must be positive integer", name);
        return JS_EXCEPTION;
    }
    if (argc >= 3 && !JS_IsUndefined(argv[2])) {
        if (!JS_IsObject(argv[2]) || dyn_opts_strict(ctx, argv[2], keys, countof(keys))) {
            free(x);
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "dyna:ts %s: options must be an object", name);
            return JS_EXCEPTION;
        }
        JSValue mv = JS_GetPropertyStr(ctx, argv[2], "minPeriods");
        JSValue dv = JS_GetPropertyStr(ctx, argv[2], "ddof");
        if (JS_IsException(mv) || JS_IsException(dv)) { JS_FreeValue(ctx, mv); JS_FreeValue(ctx, dv); free(x); return JS_EXCEPTION; }
        if (!JS_IsUndefined(mv) && (JS_ToUint32(ctx, &minp, mv) < 0 || minp == 0 || minp > win)) {
            JS_FreeValue(ctx, mv); JS_FreeValue(ctx, dv); free(x);
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "dyna:ts %s: minPeriods must be in 1..window", name);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(dv) && (JS_ToInt32(ctx, &ddof, dv) < 0 || ddof < 0 || ddof > 1)) {
            JS_FreeValue(ctx, mv); JS_FreeValue(ctx, dv); free(x);
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "dyna:ts %s: ddof must be 0 or 1", name);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, mv); JS_FreeValue(ctx, dv);
    }
    if (ts_alloc_f64(ctx, rows, cols, 0, &out) < 0) { free(x); return JS_EXCEPTION; }
    int rc = tsk_rolling_stats(rows, cols, x, win, minp, ddof,
        kind == 0 ? out : NULL, kind == 2 ? out : NULL, kind == 1 ? out : NULL);
    free(x);
    if (rc < 0) { free(out); return JS_ThrowOutOfMemory(ctx); }
    JSValue res = wrap_2d_ta(ctx, rows, cols, out);
    free(out);
    return res;
}

static JSValue ts_rolling_quantile(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "minPeriods" };
    size_t n = 0;
    double *x = NULL, *out = NULL, q = 0.5;
    uint32_t win = 0, minp = 0;
    (void)this_val;

    if (argc < 3)
        return JS_ThrowTypeError(ctx, "dyna:ts rollingQuantile(series, window, q, opts?): series, window and q required");
    if (read_series_1d(ctx, argv[0], "rollingQuantile", &n, &x) < 0)
        return JS_EXCEPTION;
    if (JS_ToUint32(ctx, &win, argv[1]) < 0 || win == 0
        || JS_ToFloat64(ctx, &q, argv[2]) < 0 || isnan(q) || q < 0.0 || q > 1.0) {
        free(x);
        if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "dyna:ts rollingQuantile: invalid window or quantile q in [0, 1]");
        return JS_EXCEPTION;
    }
    if (argc >= 4 && !JS_IsUndefined(argv[3])) {
        if (!JS_IsObject(argv[3]) || dyn_opts_strict(ctx, argv[3], keys, countof(keys))) {
            free(x);
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "dyna:ts rollingQuantile: options must be an object");
            return JS_EXCEPTION;
        }
        JSValue mv = JS_GetPropertyStr(ctx, argv[3], "minPeriods");
        if (JS_IsException(mv)) { free(x); return JS_EXCEPTION; }
        if (!JS_IsUndefined(mv) && (JS_ToUint32(ctx, &minp, mv) < 0 || minp == 0 || minp > win)) {
            JS_FreeValue(ctx, mv); free(x);
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "dyna:ts rollingQuantile: minPeriods must be in 1..window");
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, mv);
    }
    if (ts_alloc_f64(ctx, n, 1, 0, &out) < 0) { free(x); return JS_EXCEPTION; }
    int rc = DYN_OFFLOAD_CPU(tsk_rolling_quantile(n, x, win, minp, q, out));
    free(x);
    if (rc < 0) { free(out); return JS_ThrowOutOfMemory(ctx); }
    JSValue res = make_f64_ta(ctx, n, out);
    free(out);
    return res;
}

typedef struct {
    double* data;
    size_t n;
    double alpha;
    int adjust;
    int ignore_na;
    size_t min_periods;
} tsk_ewm_state_t;

static void ewm_finalizer(JSRuntime* rt, JSValue val)
{
    tsk_ewm_state_t* st = (tsk_ewm_state_t*)JS_GetOpaque(val, dyna_ewm_cid);
    (void)rt;
    if (st) {
        free(st->data);
        free(st);
    }
}

static JSClassDef ewm_class = {
    "DynaTsEwm",
    .finalizer = ewm_finalizer,
};

static JSValue ewm_method(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int kind)
{
    tsk_ewm_state_t* st = (tsk_ewm_state_t*)JS_GetOpaque2(ctx, this_val, dyna_ewm_cid);
    if (!st) return JS_EXCEPTION;
    int32_t ddof = 1;
    if (kind != 0 && argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (JS_IsObject(argv[0])) {
            static const char* const keys[] = { "ddof" };
            if (dyn_opts_strict(ctx, argv[0], keys, countof(keys))) return JS_EXCEPTION;
            JSValue dv = JS_GetPropertyStr(ctx, argv[0], "ddof");
            if (JS_IsException(dv)) return JS_EXCEPTION;
            if (!JS_IsUndefined(dv) && (JS_ToInt32(ctx, &ddof, dv) < 0 || ddof < 0 || ddof > 1)) {
                JS_FreeValue(ctx, dv);
                if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "dyna:ts ewm: ddof must be 0 or 1");
                return JS_EXCEPTION;
            }
            JS_FreeValue(ctx, dv);
        } else {
            if (JS_ToInt32(ctx, &ddof, argv[0]) < 0 || ddof < 0 || ddof > 1) {
                if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "dyna:ts ewm: ddof must be 0 or 1");
                return JS_EXCEPTION;
            }
        }
    }
    double* out = NULL;
    if (ts_alloc_f64(ctx, st->n, 1, 0, &out) < 0) return JS_EXCEPTION;
    if (tsk_ewm(st->n, st->data, st->alpha, st->adjust, st->ignore_na, st->min_periods, ddof,
            kind == 0, kind == 2, kind == 1,
            kind == 0 ? out : NULL, kind == 2 ? out : NULL, kind == 1 ? out : NULL) < 0) {
        free(out);
        return JS_ThrowRangeError(ctx, "dyna:ts ewm: invalid parameters");
    }
    JSValue res = make_f64_ta(ctx, st->n, out);
    free(out);
    return res;
}

static const JSCFunctionListEntry ewm_proto_funcs[] = {
    JS_CFUNC_MAGIC_DEF("mean", 0, ewm_method, 0),
    JS_CFUNC_MAGIC_DEF("std", 0, ewm_method, 1),
    JS_CFUNC_MAGIC_DEF("var", 0, ewm_method, 2),
};

static JSValue ts_ewm_ctor(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "span", "alpha", "halflife", "com", "adjust", "ignoreNA", "minPeriods" };
    size_t n = 0;
    double* data = NULL;
    double alpha = -1.0;
    int adjust = 1, ignore_na = 0, spec_count = 0;
    uint32_t minp = 0;
    (void)this_val;

    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:ts ewm(series, opts): series and decay options required");
    if (read_series_1d(ctx, argv[0], "ewm", &n, &data) < 0)
        return JS_EXCEPTION;
    if (!JS_IsObject(argv[1]) || dyn_opts_strict(ctx, argv[1], keys, countof(keys))) {
        free(data);
        if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "dyna:ts ewm: options must be an object");
        return JS_EXCEPTION;
    }

    JSValue spv = JS_GetPropertyStr(ctx, argv[1], "span");
    JSValue alv = JS_GetPropertyStr(ctx, argv[1], "alpha");
    JSValue hlv = JS_GetPropertyStr(ctx, argv[1], "halflife");
    JSValue cmv = JS_GetPropertyStr(ctx, argv[1], "com");
    JSValue adjv = JS_GetPropertyStr(ctx, argv[1], "adjust");
    JSValue ignv = JS_GetPropertyStr(ctx, argv[1], "ignoreNA");
    JSValue mnv = JS_GetPropertyStr(ctx, argv[1], "minPeriods");
    if (JS_IsException(spv) || JS_IsException(alv) || JS_IsException(hlv) || JS_IsException(cmv)
        || JS_IsException(adjv) || JS_IsException(ignv) || JS_IsException(mnv)) {
        JS_FreeValue(ctx, spv); JS_FreeValue(ctx, alv); JS_FreeValue(ctx, hlv); JS_FreeValue(ctx, cmv);
        JS_FreeValue(ctx, adjv); JS_FreeValue(ctx, ignv); JS_FreeValue(ctx, mnv);
        free(data);
        return JS_EXCEPTION;
    }

    int err = 0;
    double tmp = 0.0;
    if (!JS_IsUndefined(spv)) {
        spec_count++;
        if (JS_ToFloat64(ctx, &tmp, spv) < 0 || !isfinite(tmp) || tmp < 1.0) err = 1;
        else alpha = 2.0 / (tmp + 1.0);
    }
    if (!err && !JS_IsUndefined(alv)) {
        spec_count++;
        if (JS_ToFloat64(ctx, &tmp, alv) < 0 || !isfinite(tmp) || tmp <= 0.0 || tmp > 1.0) err = 1;
        else alpha = tmp;
    }
    if (!err && !JS_IsUndefined(hlv)) {
        spec_count++;
        if (JS_ToFloat64(ctx, &tmp, hlv) < 0 || !isfinite(tmp) || tmp <= 0.0) err = 1;
        else alpha = 1.0 - exp(-log(2.0) / tmp);
    }
    if (!err && !JS_IsUndefined(cmv)) {
        spec_count++;
        if (JS_ToFloat64(ctx, &tmp, cmv) < 0 || !isfinite(tmp) || tmp < 0.0) err = 1;
        else alpha = 1.0 / (1.0 + tmp);
    }
    if (!err && spec_count != 1) err = 1;
    if (!err && !JS_IsUndefined(adjv)) adjust = JS_ToBool(ctx, adjv);
    if (!err && !JS_IsUndefined(ignv)) ignore_na = JS_ToBool(ctx, ignv);
    if (!err && !JS_IsUndefined(mnv) && JS_ToUint32(ctx, &minp, mnv) < 0) err = 1;

    JS_FreeValue(ctx, spv); JS_FreeValue(ctx, alv); JS_FreeValue(ctx, hlv); JS_FreeValue(ctx, cmv);
    JS_FreeValue(ctx, adjv); JS_FreeValue(ctx, ignv); JS_FreeValue(ctx, mnv);

    if (err) {
        free(data);
        if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "dyna:ts ewm: pass exactly one of span >= 1, alpha in (0, 1], halflife > 0, or com >= 0");
        return JS_EXCEPTION;
    }

    if (dyn_class_ensure(ctx, &dyna_ewm_cid, &ewm_class) < 0) { free(data); return JS_EXCEPTION; }
    JSValue proto = JS_GetClassProto(ctx, dyna_ewm_cid);
    if (!JS_IsObject(proto)) {
        JS_FreeValue(ctx, proto);
        proto = JS_NewObject(ctx);
        JS_SetPropertyFunctionList(ctx, proto, ewm_proto_funcs, countof(ewm_proto_funcs));
        JS_SetClassProto(ctx, dyna_ewm_cid, proto);
    } else {
        JS_FreeValue(ctx, proto);
    }

    tsk_ewm_state_t* st = (tsk_ewm_state_t*)calloc(1, sizeof *st);
    JSValue obj = st ? JS_NewObjectClass(ctx, (int)dyna_ewm_cid) : JS_EXCEPTION;
    if (!st || JS_IsException(obj)) { free(st); free(data); JS_FreeValue(ctx, obj); return JS_EXCEPTION; }
    st->data = data; st->n = n; st->alpha = alpha; st->adjust = adjust; st->ignore_na = ignore_na; st->min_periods = minp;
    JS_SetOpaque(obj, st);
    return obj;
}

static JSValue ts_acf(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "nlags", "adjusted", "alpha" };
    size_t n = 0;
    double *x = NULL, alpha = 0.0;
    uint32_t nlags = 0;
    int adjusted = 0, has_alpha = 0, set_nlags = 0;
    (void)this_val;

    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:ts acf(series, opts?): series is required");
    if (read_series_1d(ctx, argv[0], "acf", &n, &x) < 0)
        return JS_EXCEPTION;

    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (!JS_IsObject(argv[1]) || dyn_opts_strict(ctx, argv[1], keys, countof(keys))) {
            free(x);
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "dyna:ts acf: options must be an object");
            return JS_EXCEPTION;
        }
        JSValue lv = JS_GetPropertyStr(ctx, argv[1], "nlags");
        JSValue av = JS_GetPropertyStr(ctx, argv[1], "adjusted");
        JSValue alv = JS_GetPropertyStr(ctx, argv[1], "alpha");
        if (JS_IsException(lv) || JS_IsException(av) || JS_IsException(alv)) {
            JS_FreeValue(ctx, lv); JS_FreeValue(ctx, av); JS_FreeValue(ctx, alv); free(x); return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(lv)) {
            if (JS_ToUint32(ctx, &nlags, lv) < 0) { JS_FreeValue(ctx, lv); JS_FreeValue(ctx, av); JS_FreeValue(ctx, alv); free(x); return JS_EXCEPTION; }
            set_nlags = 1;
        }
        if (!JS_IsUndefined(av)) adjusted = JS_ToBool(ctx, av);
        if (!JS_IsUndefined(alv) && !JS_IsNull(alv)) {
            if (JS_ToFloat64(ctx, &alpha, alv) < 0 || !isfinite(alpha) || alpha <= 0.0 || alpha >= 1.0) {
                JS_FreeValue(ctx, lv); JS_FreeValue(ctx, av); JS_FreeValue(ctx, alv); free(x);
                if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "dyna:ts acf: alpha must be in (0, 1)");
                return JS_EXCEPTION;
            }
            has_alpha = 1;
        }
        JS_FreeValue(ctx, lv); JS_FreeValue(ctx, av); JS_FreeValue(ctx, alv);
    }

    if (!set_nlags) {
        size_t def_l = (size_t)floor(10.0 * log10((double)n));
        if (def_l > 40) def_l = 40;
        if (def_l >= n) def_l = n > 0 ? n - 1u : 0;
        nlags = (uint32_t)def_l;
    }
    if ((size_t)nlags >= n) nlags = (uint32_t)(n - 1u);
    size_t out_n = (size_t)nlags + 1u;
    double *acf_out = NULL, *lo = NULL, *hi = NULL;
    if (ts_alloc_f64(ctx, out_n, 1, 0, &acf_out) < 0
        || (has_alpha && (ts_alloc_f64(ctx, out_n, 1, 0, &lo) < 0 || ts_alloc_f64(ctx, out_n, 1, 0, &hi) < 0))) {
        free(x); free(acf_out); free(lo); free(hi);
        return JS_EXCEPTION;
    }
    if (DYN_OFFLOAD_CPU(tsk_acf(n, x, nlags, adjusted, has_alpha ? alpha : 0.0, acf_out, lo, hi)) < 0) {
        free(x); free(acf_out); free(lo); free(hi);
        return JS_ThrowRangeError(ctx, "dyna:ts acf: non-finite value in series");
    }
    free(x);

    if (!has_alpha) {
        JSValue r = make_f64_ta(ctx, out_n, acf_out);
        free(acf_out);
        return r;
    }
    JSValue obj = JS_NewObject(ctx);
    JSValue av = make_f64_ta(ctx, out_n, acf_out);
    JSValue lv2 = make_f64_ta(ctx, out_n, lo);
    JSValue hv2 = make_f64_ta(ctx, out_n, hi);
    free(acf_out); free(lo); free(hi);
    if (JS_IsException(obj) || JS_IsException(av) || JS_IsException(lv2) || JS_IsException(hv2)) {
        JS_FreeValue(ctx, av); JS_FreeValue(ctx, lv2); JS_FreeValue(ctx, hv2); JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "values", av, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, lv2); JS_FreeValue(ctx, hv2); JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "lower", lv2, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, hv2); JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "upper", hv2, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

static JSValue ts_pacf(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "nlags" };
    size_t n = 0;
    double* x = NULL;
    uint32_t nlags = 0;
    int set_nlags = 0;
    (void)this_val;

    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:ts pacf(series, opts?): series is required");
    if (read_series_1d(ctx, argv[0], "pacf", &n, &x) < 0)
        return JS_EXCEPTION;
    if (n < 2) { free(x); return JS_ThrowRangeError(ctx, "dyna:ts pacf: need at least 2 samples"); }

    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (!JS_IsObject(argv[1]) || dyn_opts_strict(ctx, argv[1], keys, countof(keys))) {
            free(x);
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "dyna:ts pacf: options must be an object");
            return JS_EXCEPTION;
        }
        JSValue lv = JS_GetPropertyStr(ctx, argv[1], "nlags");
        if (JS_IsException(lv)) { free(x); return JS_EXCEPTION; }
        if (!JS_IsUndefined(lv)) {
            if (JS_ToUint32(ctx, &nlags, lv) < 0) { JS_FreeValue(ctx, lv); free(x); return JS_EXCEPTION; }
            set_nlags = 1;
        }
        JS_FreeValue(ctx, lv);
    }

    if (!set_nlags) {
        size_t def_l = (size_t)floor(10.0 * log10((double)n));
        if (def_l > n / 2u - 1u && n >= 4) def_l = n / 2u - 1u;
        if (def_l >= n) def_l = n - 1u;
        nlags = (uint32_t)def_l;
    }
    if ((size_t)nlags >= n) nlags = (uint32_t)(n - 1u);
    size_t out_n = (size_t)nlags + 1u;
    double* out = NULL;
    if (ts_alloc_f64(ctx, out_n, 1, 0, &out) < 0) { free(x); return JS_EXCEPTION; }
    if (DYN_OFFLOAD_CPU(tsk_pacf(n, x, nlags, out)) < 0) {
        free(x); free(out);
        return JS_ThrowRangeError(ctx, "dyna:ts pacf: non-finite value in series");
    }
    free(x);
    JSValue res = make_f64_ta(ctx, out_n, out);
    free(out);
    return res;
}

static JSValue ts_stl_decompose(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = {
        "seasonal", "trend", "lowPass", "seasonalDeg", "trendDeg", "lowPassDeg",
        "seasonalJump", "trendJump", "lowPassJump", "robust", "innerIter", "outerIter"
    };
    size_t n = 0;
    double* x = NULL;
    uint32_t period = 0, ns = 7, nt = 0, nl = 0, ns_jump = 0, nt_jump = 0, nl_jump = 0, inner_i = 0, outer_i = 0;
    int ns_deg = 1, nt_deg = 1, nl_deg = 1, robust = 0;
    (void)this_val;

    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:ts stlDecompose(series, period, opts?): series and period required");
    if (read_series_1d(ctx, argv[0], "stlDecompose", &n, &x) < 0)
        return JS_EXCEPTION;
    if (JS_ToUint32(ctx, &period, argv[1]) < 0 || period < 2 || n < 2u * (size_t)period) {
        free(x);
        if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "dyna:ts stlDecompose: period must be >= 2 with series.length >= 2 * period");
        return JS_EXCEPTION;
    }

    if (argc >= 3 && !JS_IsUndefined(argv[2])) {
        JSValue o = argv[2];
        if (!JS_IsObject(o) || dyn_opts_strict(ctx, o, keys, countof(keys))) {
            free(x);
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "dyna:ts stlDecompose: options must be an object");
            return JS_EXCEPTION;
        }
        JSValue v_ns = JS_GetPropertyStr(ctx, o, "seasonal");
        JSValue v_nt = JS_GetPropertyStr(ctx, o, "trend");
        JSValue v_nl = JS_GetPropertyStr(ctx, o, "lowPass");
        JSValue v_nd = JS_GetPropertyStr(ctx, o, "seasonalDeg");
        JSValue v_td = JS_GetPropertyStr(ctx, o, "trendDeg");
        JSValue v_ld = JS_GetPropertyStr(ctx, o, "lowPassDeg");
        JSValue v_sj = JS_GetPropertyStr(ctx, o, "seasonalJump");
        JSValue v_tj = JS_GetPropertyStr(ctx, o, "trendJump");
        JSValue v_lj = JS_GetPropertyStr(ctx, o, "lowPassJump");
        JSValue v_rb = JS_GetPropertyStr(ctx, o, "robust");
        JSValue v_in = JS_GetPropertyStr(ctx, o, "innerIter");
        JSValue v_ot = JS_GetPropertyStr(ctx, o, "outerIter");
        if (JS_IsException(v_ns) || JS_IsException(v_nt) || JS_IsException(v_nl)
            || JS_IsException(v_nd) || JS_IsException(v_td) || JS_IsException(v_ld)
            || JS_IsException(v_sj) || JS_IsException(v_tj) || JS_IsException(v_lj)
            || JS_IsException(v_rb) || JS_IsException(v_in) || JS_IsException(v_ot)) {
            JS_FreeValue(ctx, v_ns); JS_FreeValue(ctx, v_nt); JS_FreeValue(ctx, v_nl);
            JS_FreeValue(ctx, v_nd); JS_FreeValue(ctx, v_td); JS_FreeValue(ctx, v_ld);
            JS_FreeValue(ctx, v_sj); JS_FreeValue(ctx, v_tj); JS_FreeValue(ctx, v_lj);
            JS_FreeValue(ctx, v_rb); JS_FreeValue(ctx, v_in); JS_FreeValue(ctx, v_ot);
            free(x);
            return JS_EXCEPTION;
        }
        int err = 0;
        if (!JS_IsUndefined(v_ns) && (JS_ToUint32(ctx, &ns, v_ns) < 0 || ns < 3)) err = 1;
        if (!err && !JS_IsUndefined(v_nt) && (JS_ToUint32(ctx, &nt, v_nt) < 0 || nt < 3)) err = 1;
        if (!err && !JS_IsUndefined(v_nl) && (JS_ToUint32(ctx, &nl, v_nl) < 0 || nl < 3)) err = 1;
        if (!err && !JS_IsUndefined(v_nd) && (JS_ToInt32(ctx, &ns_deg, v_nd) < 0 || ns_deg < 0 || ns_deg > 1)) err = 1;
        if (!err && !JS_IsUndefined(v_td) && (JS_ToInt32(ctx, &nt_deg, v_td) < 0 || nt_deg < 0 || nt_deg > 1)) err = 1;
        if (!err && !JS_IsUndefined(v_ld) && (JS_ToInt32(ctx, &nl_deg, v_ld) < 0 || nl_deg < 0 || nl_deg > 1)) err = 1;
        if (!err && !JS_IsUndefined(v_sj) && JS_ToUint32(ctx, &ns_jump, v_sj) < 0) err = 1;
        if (!err && !JS_IsUndefined(v_tj) && JS_ToUint32(ctx, &nt_jump, v_tj) < 0) err = 1;
        if (!err && !JS_IsUndefined(v_lj) && JS_ToUint32(ctx, &nl_jump, v_lj) < 0) err = 1;
        if (!err && !JS_IsUndefined(v_rb)) robust = JS_ToBool(ctx, v_rb);
        if (!err && !JS_IsUndefined(v_in) && JS_ToUint32(ctx, &inner_i, v_in) < 0) err = 1;
        if (!err && !JS_IsUndefined(v_ot) && JS_ToUint32(ctx, &outer_i, v_ot) < 0) err = 1;
        JS_FreeValue(ctx, v_ns); JS_FreeValue(ctx, v_nt); JS_FreeValue(ctx, v_nl);
        JS_FreeValue(ctx, v_nd); JS_FreeValue(ctx, v_td); JS_FreeValue(ctx, v_ld);
        JS_FreeValue(ctx, v_sj); JS_FreeValue(ctx, v_tj); JS_FreeValue(ctx, v_lj);
        JS_FreeValue(ctx, v_rb); JS_FreeValue(ctx, v_in); JS_FreeValue(ctx, v_ot);
        if (err) {
            free(x);
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "dyna:ts stlDecompose: invalid STL parameter");
            return JS_EXCEPTION;
        }
    }
    if (robust && outer_i == 0) outer_i = 15;

    tsk_stl_res_t sr;
    int rc = DYN_OFFLOAD_CPU(tsk_stl(n, x, period, ns, nt, nl, ns_deg, nt_deg, nl_deg, ns_jump, nt_jump, nl_jump, inner_i, outer_i, &sr));
    free(x);
    if (rc < 0) return JS_ThrowOutOfMemory(ctx);

    JSValue obj = JS_NewObject(ctx);
    JSValue js_tr = make_f64_ta(ctx, n, sr.trend);
    JSValue js_se = make_f64_ta(ctx, n, sr.seasonal);
    JSValue js_re = make_f64_ta(ctx, n, sr.resid);
    JSValue js_wt = make_f64_ta(ctx, n, sr.weights);
    tsk_stl_free(&sr);
    if (JS_IsException(obj) || JS_IsException(js_tr) || JS_IsException(js_se) || JS_IsException(js_re) || JS_IsException(js_wt)) {
        JS_FreeValue(ctx, js_tr); JS_FreeValue(ctx, js_se); JS_FreeValue(ctx, js_re); JS_FreeValue(ctx, js_wt); JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "trend", js_tr, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, js_se); JS_FreeValue(ctx, js_re); JS_FreeValue(ctx, js_wt); JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "seasonal", js_se, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, js_re); JS_FreeValue(ctx, js_wt); JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "resid", js_re, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, js_wt); JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "weights", js_wt, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

static JSValue ts_adfuller(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "maxlag", "regression", "autolag" };
    size_t n = 0, maxlag = SIZE_MAX;
    double* x = NULL;
    int reg = TSK_ADF_C, autolag = TSK_AUTOLAG_AIC;
    (void)this_val;

    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:ts adfuller(series, opts?): series is required");
    if (read_series_1d(ctx, argv[0], "adfuller", &n, &x) < 0)
        return JS_EXCEPTION;
    if (n < 6) { free(x); return JS_ThrowRangeError(ctx, "dyna:ts adfuller: series length must be >= 6"); }

    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        JSValue o = argv[1];
        if (!JS_IsObject(o) || dyn_opts_strict(ctx, o, keys, countof(keys))) {
            free(x);
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "dyna:ts adfuller: options must be an object");
            return JS_EXCEPTION;
        }
        JSValue mlv = JS_GetPropertyStr(ctx, o, "maxlag");
        JSValue rgv = JS_GetPropertyStr(ctx, o, "regression");
        JSValue alv = JS_GetPropertyStr(ctx, o, "autolag");
        if (JS_IsException(mlv) || JS_IsException(rgv) || JS_IsException(alv)) {
            JS_FreeValue(ctx, mlv); JS_FreeValue(ctx, rgv); JS_FreeValue(ctx, alv); free(x);
            return JS_EXCEPTION;
        }
        int err = 0;
        if (!JS_IsUndefined(mlv) && !JS_IsNull(mlv)) {
            uint32_t ml = 0;
            if (JS_ToUint32(ctx, &ml, mlv) < 0) err = 1;
            else maxlag = ml;
        }
        if (!err && !JS_IsUndefined(rgv)) {
            const char* s = JS_ToCString(ctx, rgv);
            if (!s) err = 1;
            else {
                if (strcmp(s, "c") == 0) reg = TSK_ADF_C;
                else if (strcmp(s, "ct") == 0) reg = TSK_ADF_CT;
                else if (strcmp(s, "ctt") == 0) reg = TSK_ADF_CTT;
                else if (strcmp(s, "n") == 0) reg = TSK_ADF_N;
                else err = 1;
                JS_FreeCString(ctx, s);
            }
        }
        if (!err && !JS_IsUndefined(alv)) {
            if (JS_IsNull(alv)) {
                autolag = TSK_AUTOLAG_NONE;
            } else {
                const char* s = JS_ToCString(ctx, alv);
                if (!s) err = 1;
                else {
                    if (strcmp(s, "AIC") == 0 || strcmp(s, "aic") == 0) autolag = TSK_AUTOLAG_AIC;
                    else if (strcmp(s, "BIC") == 0 || strcmp(s, "bic") == 0) autolag = TSK_AUTOLAG_BIC;
                    else if (strcmp(s, "t-stat") == 0) autolag = TSK_AUTOLAG_TSTAT;
                    else err = 1;
                    JS_FreeCString(ctx, s);
                }
            }
        }
        JS_FreeValue(ctx, mlv); JS_FreeValue(ctx, rgv); JS_FreeValue(ctx, alv);
        if (err) {
            free(x);
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "dyna:ts adfuller: invalid option");
            return JS_EXCEPTION;
        }
    }

    tsk_adf_res_t r;
    int rc = DYN_OFFLOAD_CPU(tsk_adfuller(n, x, maxlag, reg, autolag, &r));
    free(x);
    if (rc < 0) return JS_ThrowRangeError(ctx, "dyna:ts adfuller: series too short or non-finite");

    JSValue obj = JS_NewObject(ctx);
    JSValue cv = JS_NewObject(ctx);
    if (JS_IsException(obj) || JS_IsException(cv)) { JS_FreeValue(ctx, obj); JS_FreeValue(ctx, cv); return JS_EXCEPTION; }
    if (JS_DefinePropertyValueStr(ctx, cv, "1%", JS_NewFloat64(ctx, r.crit_1), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, cv, "5%", JS_NewFloat64(ctx, r.crit_5), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, cv, "10%", JS_NewFloat64(ctx, r.crit_10), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "statistic", JS_NewFloat64(ctx, r.statistic), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "pvalue", JS_NewFloat64(ctx, r.pvalue), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "usedlag", JS_NewInt64(ctx, (int64_t)r.usedlag), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "nobs", JS_NewInt64(ctx, (int64_t)r.nobs), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, cv); JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "criticalValues", cv, JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "icbest", JS_NewFloat64(ctx, r.icbest), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

static JSValue ts_dtw(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "band", "dist", "returnPath" };
    size_t na = 0, nb = 0, da = 0, db = 0;
    double *a = NULL, *b = NULL;
    uint32_t band = 0;
    int metric = TSK_DTW_EUCLIDEAN, want_path = 0;
    (void)this_val;

    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:ts dtw(a, b, opts?): two series required");
    if (read_series_2d(ctx, argv[0], "dtw", &na, &da, &a) < 0
        || read_series_2d(ctx, argv[1], "dtw", &nb, &db, &b) < 0) {
        free(a); free(b);
        return JS_EXCEPTION;
    }
    if (da != db) {
        free(a); free(b);
        return JS_ThrowRangeError(ctx, "dyna:ts dtw: feature dimensions must match (%zu != %zu)", da, db);
    }

    if (argc >= 3 && !JS_IsUndefined(argv[2])) {
        JSValue o = argv[2];
        if (!JS_IsObject(o) || dyn_opts_strict(ctx, o, keys, countof(keys))) {
            free(a); free(b);
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "dyna:ts dtw: options must be an object");
            return JS_EXCEPTION;
        }
        JSValue bv = JS_GetPropertyStr(ctx, o, "band");
        JSValue dv = JS_GetPropertyStr(ctx, o, "dist");
        JSValue pv = JS_GetPropertyStr(ctx, o, "returnPath");
        if (JS_IsException(bv) || JS_IsException(dv) || JS_IsException(pv)) {
            JS_FreeValue(ctx, bv); JS_FreeValue(ctx, dv); JS_FreeValue(ctx, pv); free(a); free(b);
            return JS_EXCEPTION;
        }
        int err = 0;
        if (!JS_IsUndefined(bv) && !JS_IsNull(bv) && JS_ToUint32(ctx, &band, bv) < 0) err = 1;
        if (!err && !JS_IsUndefined(dv)) {
            const char* s = JS_ToCString(ctx, dv);
            if (!s) err = 1;
            else {
                if (strcmp(s, "euclidean") == 0) metric = TSK_DTW_EUCLIDEAN;
                else if (strcmp(s, "sqeuclidean") == 0) metric = TSK_DTW_SQEUCLIDEAN;
                else if (strcmp(s, "abs") == 0) metric = TSK_DTW_ABS;
                else if (strcmp(s, "cosine") == 0) metric = TSK_DTW_COSINE;
                else err = 1;
                JS_FreeCString(ctx, s);
            }
        }
        if (!err && !JS_IsUndefined(pv)) want_path = JS_ToBool(ctx, pv);
        JS_FreeValue(ctx, bv); JS_FreeValue(ctx, dv); JS_FreeValue(ctx, pv);
        if (err) {
            free(a); free(b);
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "dyna:ts dtw: invalid options");
            return JS_EXCEPTION;
        }
    }

    double dist = 0.0;
    size_t plen = 0;
    uint32_t *pia = NULL, *pib = NULL;
    int rc = DYN_OFFLOAD_CPU(tsk_dtw(na, nb, da, a, b, metric, band, want_path, &dist, &plen, &pia, &pib));
    free(a); free(b);
    if (rc < 0) return JS_ThrowOutOfMemory(ctx);

    JSValue obj = JS_NewObject(ctx);
    if (JS_IsException(obj)) { free(pia); free(pib); return JS_EXCEPTION; }
    if (JS_DefinePropertyValueStr(ctx, obj, "distance", JS_NewFloat64(ctx, dist), JS_PROP_C_W_E) < 0) {
        free(pia); free(pib); JS_FreeValue(ctx, obj); return JS_EXCEPTION;
    }
    if (want_path) {
        JSValue path_arr = JS_NewArray(ctx);
        if (JS_IsException(path_arr)) { free(pia); free(pib); JS_FreeValue(ctx, obj); return JS_EXCEPTION; }
        for (size_t i = 0; i < plen; i++) {
            JSValue pair = JS_NewArray(ctx);
            if (JS_IsException(pair)
                || JS_DefinePropertyValueUint32(ctx, pair, 0, JS_NewUint32(ctx, pia[i]), JS_PROP_C_W_E) < 0
                || JS_DefinePropertyValueUint32(ctx, pair, 1, JS_NewUint32(ctx, pib[i]), JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, pair); JS_FreeValue(ctx, path_arr); free(pia); free(pib); JS_FreeValue(ctx, obj);
                return JS_EXCEPTION;
            }
            if (JS_DefinePropertyValueUint32(ctx, path_arr, (uint32_t)i, pair, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, path_arr); free(pia); free(pib); JS_FreeValue(ctx, obj);
                return JS_EXCEPTION;
            }
        }
        free(pia); free(pib);
        if (JS_DefinePropertyValueStr(ctx, obj, "path", path_arr, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, obj); return JS_EXCEPTION;
        }
    }
    return obj;
}

typedef struct {
    size_t dx;
    size_t dz;
    double* F;
    double* H;
    double* Q;
    double* R;
    double* x;
    double* P;
    double* ws;
    double log_ll;
} kf_obj_t;

static void kf_finalizer(JSRuntime* rt, JSValue val)
{
    kf_obj_t* kf = (kf_obj_t*)JS_GetOpaque(val, dyna_kf_cid);
    (void)rt;
    if (kf) {
        free(kf->F); free(kf->H); free(kf->Q); free(kf->R);
        free(kf->x); free(kf->P); free(kf->ws);
        free(kf);
    }
}

static JSClassDef kf_class = {
    "KalmanFilter",
    .finalizer = kf_finalizer,
};

static int kf_read_mat(JSContext* ctx, JSValueConst v, size_t r, size_t c, const char* name, double* dst)
{
    size_t rr = 0, cc = 0;
    double* tmp = NULL;
    if (read_series_2d(ctx, v, name, &rr, &cc, &tmp) < 0) return -1;
    if (rr != r || cc != c) {
        free(tmp);
        JS_ThrowRangeError(ctx, "KalmanFilter: %s must have shape [%zu, %zu], got [%zu, %zu]", name, r, c, rr, cc);
        return -1;
    }
    memcpy(dst, tmp, r * c * sizeof(double));
    free(tmp);
    return 0;
}

static JSValue kf_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "dimX", "dimZ", "F", "H", "Q", "R", "x0", "P0" };
    (void)new_target;
    if (argc < 1 || !JS_IsObject(argv[0]) || dyn_opts_strict(ctx, argv[0], keys, countof(keys))) {
        if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "new KalmanFilter(opts): options object required");
        return JS_EXCEPTION;
    }
    JSValue o = argv[0];
    JSValue dxv = JS_GetPropertyStr(ctx, o, "dimX");
    JSValue dzv = JS_GetPropertyStr(ctx, o, "dimZ");
    JSValue fv = JS_GetPropertyStr(ctx, o, "F");
    JSValue hv = JS_GetPropertyStr(ctx, o, "H");
    JSValue qv = JS_GetPropertyStr(ctx, o, "Q");
    JSValue rv = JS_GetPropertyStr(ctx, o, "R");
    JSValue xv = JS_GetPropertyStr(ctx, o, "x0");
    JSValue pv = JS_GetPropertyStr(ctx, o, "P0");
    if (JS_IsException(dxv) || JS_IsException(dzv) || JS_IsException(fv) || JS_IsException(hv)
        || JS_IsException(qv) || JS_IsException(rv) || JS_IsException(xv) || JS_IsException(pv)) {
        JS_FreeValue(ctx, dxv); JS_FreeValue(ctx, dzv); JS_FreeValue(ctx, fv); JS_FreeValue(ctx, hv);
        JS_FreeValue(ctx, qv); JS_FreeValue(ctx, rv); JS_FreeValue(ctx, xv); JS_FreeValue(ctx, pv);
        return JS_EXCEPTION;
    }

    uint32_t dx_u = 0, dz_u = 0;
    if (JS_ToUint32(ctx, &dx_u, dxv) < 0 || dx_u == 0 || JS_ToUint32(ctx, &dz_u, dzv) < 0 || dz_u == 0) {
        JS_FreeValue(ctx, dxv); JS_FreeValue(ctx, dzv); JS_FreeValue(ctx, fv); JS_FreeValue(ctx, hv);
        JS_FreeValue(ctx, qv); JS_FreeValue(ctx, rv); JS_FreeValue(ctx, xv); JS_FreeValue(ctx, pv);
        if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "KalmanFilter: dimX and dimZ must be positive integers");
        return JS_EXCEPTION;
    }
    size_t dx = dx_u, dz = dz_u;

    kf_obj_t* kf = (kf_obj_t*)calloc(1, sizeof *kf);
    if (!kf) {
        JS_FreeValue(ctx, dxv); JS_FreeValue(ctx, dzv); JS_FreeValue(ctx, fv); JS_FreeValue(ctx, hv);
        JS_FreeValue(ctx, qv); JS_FreeValue(ctx, rv); JS_FreeValue(ctx, xv); JS_FreeValue(ctx, pv);
        return JS_ThrowOutOfMemory(ctx);
    }
    kf->dx = dx; kf->dz = dz;
    size_t ws_n = 4u * dx * dx + 3u * dz * dz + 4u * dx * dz + 4u * (dx + dz);
    if (ts_alloc_f64(ctx, dx, dx, 1, &kf->F) < 0 || ts_alloc_f64(ctx, dz, dx, 1, &kf->H) < 0
        || ts_alloc_f64(ctx, dx, dx, 1, &kf->Q) < 0 || ts_alloc_f64(ctx, dz, dz, 1, &kf->R) < 0
        || ts_alloc_f64(ctx, dx, 1, 1, &kf->x) < 0 || ts_alloc_f64(ctx, dx, dx, 1, &kf->P) < 0
        || ts_alloc_f64(ctx, ws_n, 1, 1, &kf->ws) < 0) {
        goto fail_alloc;
    }
    for (size_t i = 0; i < dx; i++) {
        kf->F[i * dx + i] = 1.0;
        kf->Q[i * dx + i] = 1.0;
        kf->P[i * dx + i] = 1.0;
    }
    for (size_t i = 0; i < dz; i++) kf->R[i * dz + i] = 1.0;
    for (size_t i = 0; i < (dx < dz ? dx : dz); i++) kf->H[i * dx + i] = 1.0;

    if (!JS_IsUndefined(fv) && kf_read_mat(ctx, fv, dx, dx, "F", kf->F) < 0) goto fail_alloc;
    if (!JS_IsUndefined(hv) && kf_read_mat(ctx, hv, dz, dx, "H", kf->H) < 0) goto fail_alloc;
    if (!JS_IsUndefined(qv) && kf_read_mat(ctx, qv, dx, dx, "Q", kf->Q) < 0) goto fail_alloc;
    if (!JS_IsUndefined(rv) && kf_read_mat(ctx, rv, dz, dz, "R", kf->R) < 0) goto fail_alloc;
    if (!JS_IsUndefined(pv) && kf_read_mat(ctx, pv, dx, dx, "P0", kf->P) < 0) goto fail_alloc;
    if (!JS_IsUndefined(xv)) {
        size_t nx = 0;
        double* xv_b = NULL;
        if (read_series_1d(ctx, xv, "KalmanFilter.x0", &nx, &xv_b) < 0) goto fail_alloc;
        if (nx != dx) { free(xv_b); JS_ThrowRangeError(ctx, "KalmanFilter: x0 length must match dimX"); goto fail_alloc; }
        memcpy(kf->x, xv_b, dx * sizeof(double));
        free(xv_b);
    }

    JS_FreeValue(ctx, dxv); JS_FreeValue(ctx, dzv); JS_FreeValue(ctx, fv); JS_FreeValue(ctx, hv);
    JS_FreeValue(ctx, qv); JS_FreeValue(ctx, rv); JS_FreeValue(ctx, xv); JS_FreeValue(ctx, pv);

    JSValue proto = JS_GetPropertyStr(ctx, new_target, "prototype");
    if (JS_IsException(proto)) {
        free(kf->F); free(kf->H); free(kf->Q); free(kf->R); free(kf->x); free(kf->P); free(kf->ws); free(kf);
        return JS_EXCEPTION;
    }
    JSValue obj = JS_NewObjectProtoClass(ctx, proto, dyna_kf_cid);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj)) {
        free(kf->F); free(kf->H); free(kf->Q); free(kf->R); free(kf->x); free(kf->P); free(kf->ws); free(kf);
        return JS_EXCEPTION;
    }
    JS_SetOpaque(obj, kf);
    return obj;

fail_alloc:
    JS_FreeValue(ctx, dxv); JS_FreeValue(ctx, dzv); JS_FreeValue(ctx, fv); JS_FreeValue(ctx, hv);
    JS_FreeValue(ctx, qv); JS_FreeValue(ctx, rv); JS_FreeValue(ctx, xv); JS_FreeValue(ctx, pv);
    free(kf->F); free(kf->H); free(kf->Q); free(kf->R); free(kf->x); free(kf->P); free(kf->ws); free(kf);
    return JS_EXCEPTION;
}

static JSValue kf_predict(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "F", "Q", "fx", "FJac", "B", "u" };
    kf_obj_t* kf = (kf_obj_t*)JS_GetOpaque2(ctx, this_val, dyna_kf_cid);
    if (!kf) return JS_EXCEPTION;

    double *F_use = kf->F, *Q_use = kf->Q, *F_tmp = NULL, *Q_tmp = NULL, *B_tmp = NULL, *u_tmp = NULL;
    size_t du = 0;
    JSValue fx_fn = JS_UNDEFINED, fjac_fn = JS_UNDEFINED;

    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (!JS_IsObject(argv[0]) || dyn_opts_strict(ctx, argv[0], keys, countof(keys))) {
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "KalmanFilter.predict: options must be an object");
            return JS_EXCEPTION;
        }
        JSValue o = argv[0];
        JSValue fv = JS_GetPropertyStr(ctx, o, "F");
        JSValue qv = JS_GetPropertyStr(ctx, o, "Q");
        JSValue fxv = JS_GetPropertyStr(ctx, o, "fx");
        JSValue fjv = JS_GetPropertyStr(ctx, o, "FJac");
        JSValue bv = JS_GetPropertyStr(ctx, o, "B");
        JSValue uv = JS_GetPropertyStr(ctx, o, "u");
        if (JS_IsException(fv) || JS_IsException(qv) || JS_IsException(fxv)
            || JS_IsException(fjv) || JS_IsException(bv) || JS_IsException(uv)) {
            JS_FreeValue(ctx, fv); JS_FreeValue(ctx, qv); JS_FreeValue(ctx, fxv);
            JS_FreeValue(ctx, fjv); JS_FreeValue(ctx, bv); JS_FreeValue(ctx, uv);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(fv)) {
            if (ts_alloc_f64(ctx, kf->dx, kf->dx, 0, &F_tmp) < 0 || kf_read_mat(ctx, fv, kf->dx, kf->dx, "F", F_tmp) < 0) goto err_p;
            F_use = F_tmp;
        }
        if (!JS_IsUndefined(qv)) {
            if (ts_alloc_f64(ctx, kf->dx, kf->dx, 0, &Q_tmp) < 0 || kf_read_mat(ctx, qv, kf->dx, kf->dx, "Q", Q_tmp) < 0) goto err_p;
            Q_use = Q_tmp;
        }
        if (!JS_IsUndefined(fxv)) fx_fn = JS_DupValue(ctx, fxv);
        if (!JS_IsUndefined(fjv)) fjac_fn = JS_DupValue(ctx, fjv);
        if (!JS_IsUndefined(uv)) {
            if (read_series_1d(ctx, uv, "KalmanFilter.predict u", &du, &u_tmp) < 0) goto err_p;
            if (!JS_IsUndefined(bv)) {
                if (ts_alloc_f64(ctx, kf->dx, du, 0, &B_tmp) < 0 || kf_read_mat(ctx, bv, kf->dx, du, "B", B_tmp) < 0) goto err_p;
            }
        }
        JS_FreeValue(ctx, fv); JS_FreeValue(ctx, qv); JS_FreeValue(ctx, fxv);
        JS_FreeValue(ctx, fjv); JS_FreeValue(ctx, bv); JS_FreeValue(ctx, uv);
        goto run_p;
    err_p:
        JS_FreeValue(ctx, fv); JS_FreeValue(ctx, qv); JS_FreeValue(ctx, fxv);
        JS_FreeValue(ctx, fjv); JS_FreeValue(ctx, bv); JS_FreeValue(ctx, uv);
        JS_FreeValue(ctx, fx_fn); JS_FreeValue(ctx, fjac_fn);
        free(F_tmp); free(Q_tmp); free(B_tmp); free(u_tmp);
        return JS_EXCEPTION;
    }

run_p:
    if (!JS_IsUndefined(fx_fn) && !JS_IsFunction(ctx, fx_fn)) {
        JS_FreeValue(ctx, fx_fn); JS_FreeValue(ctx, fjac_fn); free(F_tmp); free(Q_tmp); free(B_tmp); free(u_tmp);
        return JS_ThrowTypeError(ctx, "KalmanFilter.predict: fx must be a function");
    }
    if (!JS_IsUndefined(fjac_fn) && !JS_IsFunction(ctx, fjac_fn)) {
        JS_FreeValue(ctx, fx_fn); JS_FreeValue(ctx, fjac_fn); free(F_tmp); free(Q_tmp); free(B_tmp); free(u_tmp);
        return JS_ThrowTypeError(ctx, "KalmanFilter.predict: FJac must be a function");
    }

    if (!JS_IsUndefined(fjac_fn)) {
        JSValue xta = make_f64_ta(ctx, kf->dx, kf->x);
        JSValue jv = JS_IsException(xta) ? JS_EXCEPTION : JS_Call(ctx, fjac_fn, JS_UNDEFINED, 1, &xta);
        JS_FreeValue(ctx, xta);
        if (JS_IsException(jv)) {
            JS_FreeValue(ctx, fx_fn); JS_FreeValue(ctx, fjac_fn); free(F_tmp); free(Q_tmp); free(B_tmp); free(u_tmp);
            return JS_EXCEPTION;
        }
        if (!F_tmp && ts_alloc_f64(ctx, kf->dx, kf->dx, 0, &F_tmp) < 0) {
            JS_FreeValue(ctx, jv); JS_FreeValue(ctx, fx_fn); JS_FreeValue(ctx, fjac_fn); free(Q_tmp); free(B_tmp); free(u_tmp);
            return JS_EXCEPTION;
        }
        int krc = kf_read_mat(ctx, jv, kf->dx, kf->dx, "FJac", F_tmp);
        JS_FreeValue(ctx, jv);
        if (krc < 0) { JS_FreeValue(ctx, fx_fn); JS_FreeValue(ctx, fjac_fn); free(F_tmp); free(Q_tmp); free(B_tmp); free(u_tmp); return JS_EXCEPTION; }
        F_use = F_tmp;
    }

    if (!JS_IsUndefined(fx_fn)) {
        JSValue xta = make_f64_ta(ctx, kf->dx, kf->x);
        JSValue nxv = JS_IsException(xta) ? JS_EXCEPTION : JS_Call(ctx, fx_fn, JS_UNDEFINED, 1, &xta);
        JS_FreeValue(ctx, xta);
        if (JS_IsException(nxv)) {
            JS_FreeValue(ctx, fx_fn); JS_FreeValue(ctx, fjac_fn); free(F_tmp); free(Q_tmp); free(B_tmp); free(u_tmp);
            return JS_EXCEPTION;
        }
        size_t n_nx = 0;
        double* nx_b = NULL;
        if (read_series_1d(ctx, nxv, "fx", &n_nx, &nx_b) < 0 || n_nx != kf->dx) {
            JS_FreeValue(ctx, nxv); free(nx_b); JS_FreeValue(ctx, fx_fn); JS_FreeValue(ctx, fjac_fn);
            free(F_tmp); free(Q_tmp); free(B_tmp); free(u_tmp);
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "KalmanFilter.predict: fx length must match dimX");
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, nxv);
        double* x_saved = (double*)malloc(kf->dx * sizeof(double));
        if (!x_saved) {
            free(nx_b); JS_FreeValue(ctx, fx_fn); JS_FreeValue(ctx, fjac_fn); free(F_tmp); free(Q_tmp); free(B_tmp); free(u_tmp);
            return JS_ThrowOutOfMemory(ctx);
        }
        memcpy(x_saved, kf->x, kf->dx * sizeof(double));
        tsk_kf_predict(kf->dx, F_use, Q_use, NULL, 0, NULL, x_saved, kf->P, kf->ws);
        memcpy(kf->x, nx_b, kf->dx * sizeof(double));
        free(x_saved);
        free(nx_b);
    } else {
        tsk_kf_predict(kf->dx, F_use, Q_use, B_tmp, du, u_tmp, kf->x, kf->P, kf->ws);
    }

    JS_FreeValue(ctx, fx_fn); JS_FreeValue(ctx, fjac_fn);
    free(F_tmp); free(Q_tmp); free(B_tmp); free(u_tmp);
    return JS_DupValue(ctx, this_val);
}

static JSValue kf_update(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "H", "R", "hx", "HJac" };
    kf_obj_t* kf = (kf_obj_t*)JS_GetOpaque2(ctx, this_val, dyna_kf_cid);
    if (!kf) return JS_EXCEPTION;

    if (argc < 1 || JS_IsNull(argv[0]) || JS_IsUndefined(argv[0]))
        return JS_DupValue(ctx, this_val);

    size_t n_z = 0;
    double* z = NULL;
    if (read_series_1d(ctx, argv[0], "KalmanFilter.update", &n_z, &z) < 0)
        return JS_EXCEPTION;
    if (n_z != kf->dz) {
        free(z);
        return JS_ThrowRangeError(ctx, "KalmanFilter.update: z length %zu must match dimZ %zu", n_z, kf->dz);
    }

    double *H_use = kf->H, *R_use = kf->R, *H_tmp = NULL, *R_tmp = NULL;
    JSValue hx_fn = JS_UNDEFINED, hjac_fn = JS_UNDEFINED;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (!JS_IsObject(argv[1]) || dyn_opts_strict(ctx, argv[1], keys, countof(keys))) {
            free(z);
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "KalmanFilter.update: options must be an object");
            return JS_EXCEPTION;
        }
        JSValue o = argv[1];
        JSValue hv = JS_GetPropertyStr(ctx, o, "H");
        JSValue rv = JS_GetPropertyStr(ctx, o, "R");
        JSValue hxv = JS_GetPropertyStr(ctx, o, "hx");
        JSValue hjv = JS_GetPropertyStr(ctx, o, "HJac");
        if (JS_IsException(hv) || JS_IsException(rv) || JS_IsException(hxv) || JS_IsException(hjv)) {
            JS_FreeValue(ctx, hv); JS_FreeValue(ctx, rv); JS_FreeValue(ctx, hxv); JS_FreeValue(ctx, hjv); free(z);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(hv)) {
            if (ts_alloc_f64(ctx, kf->dz, kf->dx, 0, &H_tmp) < 0 || kf_read_mat(ctx, hv, kf->dz, kf->dx, "H", H_tmp) < 0) {
                JS_FreeValue(ctx, hv); JS_FreeValue(ctx, rv); JS_FreeValue(ctx, hxv); JS_FreeValue(ctx, hjv); free(z); free(H_tmp);
                return JS_EXCEPTION;
            }
            H_use = H_tmp;
        }
        if (!JS_IsUndefined(rv)) {
            if (ts_alloc_f64(ctx, kf->dz, kf->dz, 0, &R_tmp) < 0 || kf_read_mat(ctx, rv, kf->dz, kf->dz, "R", R_tmp) < 0) {
                JS_FreeValue(ctx, hv); JS_FreeValue(ctx, rv); JS_FreeValue(ctx, hxv); JS_FreeValue(ctx, hjv); free(z); free(H_tmp); free(R_tmp);
                return JS_EXCEPTION;
            }
            R_use = R_tmp;
        }
        if (!JS_IsUndefined(hxv)) hx_fn = JS_DupValue(ctx, hxv);
        if (!JS_IsUndefined(hjv)) hjac_fn = JS_DupValue(ctx, hjv);
        JS_FreeValue(ctx, hv); JS_FreeValue(ctx, rv); JS_FreeValue(ctx, hxv); JS_FreeValue(ctx, hjv);
    }

    if (!JS_IsUndefined(hjac_fn)) {
        if (!JS_IsFunction(ctx, hjac_fn)) {
            JS_FreeValue(ctx, hx_fn); JS_FreeValue(ctx, hjac_fn); free(z); free(H_tmp); free(R_tmp);
            return JS_ThrowTypeError(ctx, "KalmanFilter.update: HJac must be a function");
        }
        JSValue xta = make_f64_ta(ctx, kf->dx, kf->x);
        JSValue jv = JS_IsException(xta) ? JS_EXCEPTION : JS_Call(ctx, hjac_fn, JS_UNDEFINED, 1, &xta);
        JS_FreeValue(ctx, xta);
        if (JS_IsException(jv)) {
            JS_FreeValue(ctx, hx_fn); JS_FreeValue(ctx, hjac_fn); free(z); free(H_tmp); free(R_tmp);
            return JS_EXCEPTION;
        }
        if (!H_tmp && ts_alloc_f64(ctx, kf->dz, kf->dx, 0, &H_tmp) < 0) {
            JS_FreeValue(ctx, jv); JS_FreeValue(ctx, hx_fn); JS_FreeValue(ctx, hjac_fn); free(z); free(R_tmp);
            return JS_EXCEPTION;
        }
        int krc = kf_read_mat(ctx, jv, kf->dz, kf->dx, "HJac", H_tmp);
        JS_FreeValue(ctx, jv);
        if (krc < 0) { JS_FreeValue(ctx, hx_fn); JS_FreeValue(ctx, hjac_fn); free(z); free(H_tmp); free(R_tmp); return JS_EXCEPTION; }
        H_use = H_tmp;
    }

    if (!JS_IsUndefined(hx_fn)) {
        if (!JS_IsFunction(ctx, hx_fn)) {
            JS_FreeValue(ctx, hx_fn); JS_FreeValue(ctx, hjac_fn); free(z); free(H_tmp); free(R_tmp);
            return JS_ThrowTypeError(ctx, "KalmanFilter.update: hx must be a function");
        }
        JSValue xta = make_f64_ta(ctx, kf->dx, kf->x);
        JSValue hzv = JS_IsException(xta) ? JS_EXCEPTION : JS_Call(ctx, hx_fn, JS_UNDEFINED, 1, &xta);
        JS_FreeValue(ctx, xta);
        if (JS_IsException(hzv)) {
            JS_FreeValue(ctx, hx_fn); JS_FreeValue(ctx, hjac_fn); free(z); free(H_tmp); free(R_tmp);
            return JS_EXCEPTION;
        }
        size_t n_hz = 0;
        double* hz_b = NULL;
        if (read_series_1d(ctx, hzv, "hx", &n_hz, &hz_b) < 0 || n_hz != kf->dz) {
            JS_FreeValue(ctx, hzv); free(hz_b); JS_FreeValue(ctx, hx_fn); JS_FreeValue(ctx, hjac_fn); free(z); free(H_tmp); free(R_tmp);
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "KalmanFilter.update: hx length must match dimZ");
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, hzv);
        for (size_t i = 0; i < kf->dz; i++) {
            if (!isnan(z[i])) {
                double hx_lin = 0.0;
                for (size_t j = 0; j < kf->dx; j++) hx_lin += H_use[i * kf->dx + j] * kf->x[j];
                z[i] = (z[i] - hz_b[i]) + hx_lin;
            }
        }
        free(hz_b);
    }

    double ll_inc = 0.0;
    int rc = tsk_kf_update(kf->dx, kf->dz, H_use, R_use, z, kf->x, kf->P, &ll_inc, kf->ws);
    JS_FreeValue(ctx, hx_fn); JS_FreeValue(ctx, hjac_fn);
    free(z); free(H_tmp); free(R_tmp);
    if (rc < 0) return JS_ThrowRangeError(ctx, "KalmanFilter.update: innovation covariance S is singular");
    kf->log_ll += ll_inc;
    return JS_DupValue(ctx, this_val);
}

static JSValue kf_batch_run(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int do_smooth)
{
    kf_obj_t* kf = (kf_obj_t*)JS_GetOpaque2(ctx, this_val, dyna_kf_cid);
    if (!kf) return JS_EXCEPTION;
    if (argc < 1 || !JS_IsArray(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "KalmanFilter.%s(observations): array of observations required", do_smooth ? "smooth" : "filter");

    JSValue lv = JS_GetPropertyStr(ctx, argv[0], "length");
    uint32_t T_u = 0;
    if (JS_IsException(lv) || JS_ToUint32(ctx, &T_u, lv) < 0) { JS_FreeValue(ctx, lv); return JS_EXCEPTION; }
    JS_FreeValue(ctx, lv);
    if (T_u == 0) return JS_ThrowRangeError(ctx, "KalmanFilter: observations must be non-empty");
    size_t T = T_u, dx = kf->dx;
    if (dx > SIZE_MAX / dx) return JS_ThrowOutOfMemory(ctx);
    size_t dxdx = dx * dx;

    double *xf = NULL, *Pf = NULL, *xp = NULL, *Pp = NULL;
    if (ts_alloc_f64(ctx, T, dx, 0, &xf) < 0 || ts_alloc_f64(ctx, T, dxdx, 0, &Pf) < 0
        || (do_smooth && (ts_alloc_f64(ctx, T, dx, 0, &xp) < 0 || ts_alloc_f64(ctx, T, dxdx, 0, &Pp) < 0))) {
        free(xf); free(Pf); free(xp); free(Pp);
        return JS_EXCEPTION;
    }

    double* z_buf = NULL;
    if (ts_alloc_f64(ctx, kf->dz, 1, 0, &z_buf) < 0) {
        free(xf); free(Pf); free(xp); free(Pp);
        return JS_EXCEPTION;
    }
    kf->log_ll = 0.0;

    for (size_t t = 0; t < T; t++) {
        tsk_kf_predict(dx, kf->F, kf->Q, NULL, 0, NULL, kf->x, kf->P, kf->ws);
        if (do_smooth) {
            memcpy(xp + t * dx, kf->x, dx * sizeof(double));
            memcpy(Pp + t * dxdx, kf->P, dxdx * sizeof(double));
        }
        JSValue obs = JS_GetPropertyUint32(ctx, argv[0], (uint32_t)t);
        if (JS_IsException(obs)) { free(xf); free(Pf); free(xp); free(Pp); free(z_buf); return JS_EXCEPTION; }
        if (!JS_IsNull(obs) && !JS_IsUndefined(obs)) {
            size_t n_z = 0;
            double* zv = NULL;
            if (read_series_1d(ctx, obs, "KalmanFilter", &n_z, &zv) < 0 || n_z != kf->dz) {
                JS_FreeValue(ctx, obs); free(zv); free(xf); free(Pf); free(xp); free(Pp); free(z_buf);
                if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "KalmanFilter: observation dimension mismatch");
                return JS_EXCEPTION;
            }
            double ll_inc = 0.0;
            int rc = tsk_kf_update(dx, kf->dz, kf->H, kf->R, zv, kf->x, kf->P, &ll_inc, kf->ws);
            free(zv);
            if (rc < 0) {
                JS_FreeValue(ctx, obs); free(xf); free(Pf); free(xp); free(Pp); free(z_buf);
                return JS_ThrowRangeError(ctx, "KalmanFilter: singular innovation matrix");
            }
            kf->log_ll += ll_inc;
        }
        JS_FreeValue(ctx, obs);
        memcpy(xf + t * dx, kf->x, dx * sizeof(double));
        memcpy(Pf + t * dxdx, kf->P, dxdx * sizeof(double));
    }
    free(z_buf);

    if (do_smooth) {
        double *xs = NULL, *Ps = NULL;
        if (ts_alloc_f64(ctx, T, dx, 0, &xs) < 0 || ts_alloc_f64(ctx, T, dxdx, 0, &Ps) < 0) {
            free(xf); free(Pf); free(xp); free(Pp); free(xs); free(Ps);
            return JS_EXCEPTION;
        }
        int rc = tsk_kf_rts_smooth(T, dx, kf->F, xf, Pf, xp, Pp, xs, Ps);
        free(xf); free(Pf); free(xp); free(Pp);
        if (rc < 0) { free(xs); free(Ps); return JS_ThrowRangeError(ctx, "KalmanFilter.smooth: singular predicted covariance"); }
        xf = xs; Pf = Ps;
    }

    JSValue obj = JS_NewObject(ctx);
    JSValue x_arr = wrap_mat_ta(ctx, T, dx, xf);
    JSValue P_arr = JS_NewArray(ctx);
    if (!JS_IsException(P_arr)) {
        for (size_t t = 0; t < T; t++) {
            JSValue pm = wrap_mat_ta(ctx, dx, dx, Pf + t * dxdx);
            if (JS_IsException(pm)) {
                JS_FreeValue(ctx, P_arr); P_arr = JS_EXCEPTION; break;
            }
            if (JS_DefinePropertyValueUint32(ctx, P_arr, (uint32_t)t, pm, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, P_arr); P_arr = JS_EXCEPTION; break;
            }
        }
    }
    free(xf); free(Pf);
    if (JS_IsException(obj) || JS_IsException(x_arr) || JS_IsException(P_arr)) {
        JS_FreeValue(ctx, x_arr); JS_FreeValue(ctx, P_arr); JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "x", x_arr, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, P_arr); JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "P", P_arr, JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "logLikelihood", JS_NewFloat64(ctx, kf->log_ll), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

static JSValue kf_get_x(JSContext* ctx, JSValueConst this_val)
{
    kf_obj_t* kf = (kf_obj_t*)JS_GetOpaque2(ctx, this_val, dyna_kf_cid);
    if (!kf) return JS_EXCEPTION;
    return make_f64_ta(ctx, kf->dx, kf->x);
}

static JSValue kf_get_P(JSContext* ctx, JSValueConst this_val)
{
    kf_obj_t* kf = (kf_obj_t*)JS_GetOpaque2(ctx, this_val, dyna_kf_cid);
    if (!kf) return JS_EXCEPTION;
    return wrap_mat_ta(ctx, kf->dx, kf->dx, kf->P);
}

static JSValue kf_get_ll(JSContext* ctx, JSValueConst this_val)
{
    kf_obj_t* kf = (kf_obj_t*)JS_GetOpaque2(ctx, this_val, dyna_kf_cid);
    if (!kf) return JS_EXCEPTION;
    return JS_NewFloat64(ctx, kf->log_ll);
}

static const JSCFunctionListEntry kf_proto_funcs[] = {
    JS_CFUNC_DEF("predict", 0, kf_predict),
    JS_CFUNC_DEF("update", 1, kf_update),
    JS_CFUNC_MAGIC_DEF("filter", 1, kf_batch_run, 0),
    JS_CFUNC_MAGIC_DEF("smooth", 1, kf_batch_run, 1),
    JS_CGETSET_DEF("x", kf_get_x, NULL),
    JS_CGETSET_DEF("P", kf_get_P, NULL),
    JS_CGETSET_DEF("logLikelihood", kf_get_ll, NULL),
};

static JSValue ts_rolling_quantile_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return dyn_fiber_call(ctx, ts_rolling_quantile, this_val, argc, argv);
}

static JSValue ts_acf_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return dyn_fiber_call(ctx, ts_acf, this_val, argc, argv);
}

static JSValue ts_pacf_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return dyn_fiber_call(ctx, ts_pacf, this_val, argc, argv);
}

static JSValue ts_stl_decompose_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return dyn_fiber_call(ctx, ts_stl_decompose, this_val, argc, argv);
}

static JSValue ts_adfuller_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return dyn_fiber_call(ctx, ts_adfuller, this_val, argc, argv);
}

static JSValue ts_dtw_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return dyn_fiber_call(ctx, ts_dtw, this_val, argc, argv);
}

static const JSCFunctionListEntry ts_funcs[] = {
    JS_CFUNC_MAGIC_DEF("rollingMean", 2, ts_rolling_op, 0),
    JS_CFUNC_MAGIC_DEF("rollingStd", 2, ts_rolling_op, 1),
    JS_CFUNC_MAGIC_DEF("rollingVar", 2, ts_rolling_op, 2),
    JS_CFUNC_DEF("rollingQuantile", 3, ts_rolling_quantile_async),
    JS_CFUNC_DEF("ewm", 2, ts_ewm_ctor),
    JS_CFUNC_DEF("acf", 1, ts_acf_async),
    JS_CFUNC_DEF("pacf", 1, ts_pacf_async),
    JS_CFUNC_DEF("stlDecompose", 2, ts_stl_decompose_async),
    JS_CFUNC_DEF("adfuller", 1, ts_adfuller_async),
    JS_CFUNC_DEF("dtw", 2, ts_dtw_async),
};

static int ts_init_module(JSContext* ctx, JSModuleDef* m)
{
    if (JS_SetModuleExportList(ctx, m, ts_funcs, countof(ts_funcs)) < 0)
        return -1;
    if (dyn_class_ensure(ctx, &dyna_kf_cid, &kf_class) < 0)
        return -1;
    JSValue proto = JS_NewObject(ctx);
    if (JS_IsException(proto)) return -1;
    if (JS_SetPropertyFunctionList(ctx, proto, kf_proto_funcs, countof(kf_proto_funcs)) < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    JSValue ctor = JS_NewCFunction2(ctx, kf_ctor, "KalmanFilter", 1, JS_CFUNC_constructor, 0);
    if (JS_IsException(ctor)) { JS_FreeValue(ctx, proto); return -1; }
    JS_SetConstructor(ctx, ctor, proto);
    JS_SetClassProto(ctx, dyna_kf_cid, proto);
    if (JS_SetModuleExport(ctx, m, "KalmanFilter", ctor) < 0)
        return -1;
    return 0;
}

int js_nat_init_ts(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:ts", ts_init_module);
    if (!m) return -1;
    if (JS_AddModuleExportList(ctx, m, ts_funcs, countof(ts_funcs)) < 0) return -1;
    if (JS_AddModuleExport(ctx, m, "KalmanFilter") < 0) return -1;
    return 0;
}

#endif
