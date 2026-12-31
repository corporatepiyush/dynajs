#include "ml-internal.h"
#include "core/dyn-sat.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_ML)

#define JS_GetFastArray(...) (dyn_fiber_onjs(), JS_GetFastArray(__VA_ARGS__))

void dyn_matrix_free(dyn_matrix_t* mx)
{
    if (mx->owned)
        free(mx->data);
    mx->data = NULL;
}

static int dyn_ml_read_row(JSContext* ctx, JSValueConst arr, double* out,
    size_t n)
{
    JSValue* fv = NULL;
    uint32_t fc = 0;
    int fast;
    size_t j;

    dyn_fiber_onjs();
    fast = (JS_GetFastArray)(ctx, arr, &fv, &fc);
    if (fast && (size_t)fc >= n) {
        for (j = 0; j < n; j++) {
            JSValueConst val = fv[j];
            int tag = JS_VALUE_GET_TAG(val);
            if (tag == JS_TAG_INT) {
                out[j] = (double)JS_VALUE_GET_INT(val);
            } else if (JS_TAG_IS_FLOAT64(tag)) {
                out[j] = JS_VALUE_GET_FLOAT64(val);
            } else {
                double x;
                JSValue v = (JS_GetPropertyUint32)(ctx, arr, (uint32_t)j);
                if (JS_IsException(v))
                    return -1;
                if ((JS_ToFloat64)(ctx, &x, v)) {
                    (JS_FreeValue)(ctx, v);
                    return -1;
                }
                (JS_FreeValue)(ctx, v);
                out[j] = x;
                if (!(JS_GetFastArray)(ctx, arr, &fv, &fc) || (size_t)fc < n) {
                    j++;
                    goto slow;
                }
            }
        }
        return 0;
    }
    j = 0;
slow:
    for (; j < n; j++) {
        double x;
        JSValue v;
        if ((JS_GetFastArray)(ctx, arr, &fv, &fc) && j < fc) {
            int tag = JS_VALUE_GET_TAG(fv[j]);
            if (tag == JS_TAG_INT) {
                out[j] = (double)JS_VALUE_GET_INT(fv[j]);
                continue;
            }
            if (JS_TAG_IS_FLOAT64(tag)) {
                out[j] = JS_VALUE_GET_FLOAT64(fv[j]);
                continue;
            }
        }
        v = (JS_GetPropertyUint32)(ctx, arr, (uint32_t)j);
        if (JS_IsException(v))
            return -1;
        if ((JS_ToFloat64)(ctx, &x, v)) {
            (JS_FreeValue)(ctx, v);
            return -1;
        }
        (JS_FreeValue)(ctx, v);
        out[j] = x;
    }
    return 0;
}

static int dyn_ml_row_len(JSContext* ctx, JSValueConst row, size_t* out)
{
    JSValue* fv;
    uint32_t fc;
    dyn_fiber_onjs();
    if ((JS_GetFastArray)(ctx, row, &fv, &fc)) {
        *out = fc;
        return 0;
    }
    if ((JS_IsArray)(ctx, row))
        return dyn_ml_len(ctx, row, out);
    {
        double* rp;
        return dyn_ml_get_f64(ctx, row, &rp, out);
    }
}

static int dyn_ml_read_row_generic(JSContext* ctx, JSValueConst row, double* dst,
    size_t cols)
{
    JSValue* fv;
    uint32_t fc;
    dyn_fiber_onjs();
    if ((JS_GetFastArray)(ctx, row, &fv, &fc)) {
        if ((size_t)fc != cols) {
            (JS_ThrowTypeError)(ctx,
                "dyna:ml every row of X must have the same length");
            return -1;
        }
        return dyn_ml_read_row(ctx, row, dst, cols);
    }
    if ((JS_IsArray)(ctx, row)) {
        size_t rlen;
        if (dyn_ml_len(ctx, row, &rlen))
            return -1;
        if (rlen != cols) {
            (JS_ThrowTypeError)(ctx,
                "dyna:ml every row of X must have the same length");
            return -1;
        }
        return dyn_ml_read_row(ctx, row, dst, cols);
    }
    {
        double* rp;
        size_t rn;
        if (dyn_ml_get_f64(ctx, row, &rp, &rn))
            return -1;
        if (rn != cols) {
            (JS_ThrowTypeError)(ctx, "dyna:ml every row of X must have the same length");
            return -1;
        }
        memcpy(dst, rp, cols * sizeof(double));
        return 0;
    }
}

int dyn_ml_ingest_matrix_array(JSContext* ctx, JSValueConst x,
    dyn_matrix_t* mx)
{
    size_t rows, cols, count, i;
    double* data;
    JSValue* ofv = NULL;
    uint32_t ofc = 0;
    JSValue row0;
    int err, fast_outer;

    if (dyn_ml_len(ctx, x, &rows))
        return -1;
    if (rows == 0) {
        JS_ThrowTypeError(ctx, "dyna:ml X must have at least one row");
        return -1;
    }
    row0 = JS_GetPropertyUint32(ctx, x, 0);
    if (JS_IsException(row0))
        return -1;
    err = dyn_ml_row_len(ctx, row0, &cols);
    JS_FreeValue(ctx, row0);
    if (err)
        return -1;
    if (cols == 0) {
        JS_ThrowTypeError(ctx, "dyna:ml X rows must have at least one feature");
        return -1;
    }
    if (rows > SIZE_MAX / cols || (count = rows * cols) > SIZE_MAX / sizeof(double)) {
        JS_ThrowRangeError(ctx, "dyna:ml X is too large");
        return -1;
    }
    data = (double*)malloc(count * sizeof(double));
    if (!data) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    dyn_fiber_onjs();
    fast_outer = (JS_GetFastArray)(ctx, x, &ofv, &ofc) && (size_t)ofc == rows;
    for (i = 0; i < rows; i++) {
        double* dst = data + i * cols;
        if (fast_outer) {
            JSValueConst row = ofv[i];
            JSValue* rfv = NULL;
            uint32_t rfc = 0;
            if ((JS_GetFastArray)(ctx, row, &rfv, &rfc) && (size_t)rfc == cols) {
                size_t j;
                int all_num = 1;
                for (j = 0; j < cols; j++) {
                    JSValueConst val = rfv[j];
                    int tag = JS_VALUE_GET_TAG(val);
                    if (tag == JS_TAG_INT) {
                        dst[j] = (double)JS_VALUE_GET_INT(val);
                    } else if (JS_TAG_IS_FLOAT64(tag)) {
                        dst[j] = JS_VALUE_GET_FLOAT64(val);
                    } else {
                        all_num = 0;
                        break;
                    }
                }
                if (all_num)
                    continue;
            }
            /* Fallback: hold strong reference before calling generic reader */
            {
                JSValue row_dup = (JS_DupValue)(ctx, row);
                err = dyn_ml_read_row_generic(ctx, row_dup, dst, cols);
                (JS_FreeValue)(ctx, row_dup);
                if (err) {
                    free(data);
                    return -1;
                }
                fast_outer = (JS_GetFastArray)(ctx, x, &ofv, &ofc) && (size_t)ofc == rows;
                continue;
            }
        }
        {
            JSValue row = (JS_GetPropertyUint32)(ctx, x, (uint32_t)i);
            if (JS_IsException(row)) {
                free(data);
                return -1;
            }
            err = dyn_ml_read_row_generic(ctx, row, dst, cols);
            (JS_FreeValue)(ctx, row);
            if (err) {
                free(data);
                return -1;
            }
        }
    }
    mx->data = data;
    mx->rows = rows;
    mx->cols = cols;
    mx->owned = 1;
    return 0;
}

static int dyn_ml_ingest_matrix_flat(JSContext* ctx, JSValueConst x,
    size_t rows, size_t cols, dyn_matrix_t* mx)
{
    double* data;
    size_t total;

    if (rows == 0 || cols == 0) {
        JS_ThrowTypeError(ctx,
            "dyna:ml a flat Float64Array X requires positive (rows, cols)");
        return -1;
    }
    if (rows > SIZE_MAX / cols) {
        JS_ThrowRangeError(ctx, "dyna:ml X is too large");
        return -1;
    }
    if (dyn_ml_get_f64(ctx, x, &data, &total))
        return -1;
    if (total != rows * cols) {
        JS_ThrowTypeError(ctx,
            "dyna:ml flat Float64Array length must equal rows*cols");
        return -1;
    }
    mx->rows = rows;
    mx->cols = cols;
    mx->flat = 1;
    if (dyn_ml_job()) {
        double* copy = (double*)malloc(total * sizeof(double));
        if (!copy) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        memcpy(copy, data, total * sizeof(double));
        mx->data = copy;
        mx->owned = 1;
        return 0;
    }
    mx->data = data;
    mx->owned = 0;
    return 0;
}

int dyn_ml_ingest_vector(JSContext* ctx, JSValueConst y, size_t expect,
    double** pout)
{
    size_t n;
    double* out;

    if (JS_IsArray(ctx, y)) {
        if (dyn_ml_len(ctx, y, &n))
            return -1;
        if (n > SIZE_MAX / sizeof(double)) {
            JS_ThrowRangeError(ctx, "dyna:ml vector length out of range");
            return -1;
        }
        if (n != expect) {
            JS_ThrowTypeError(ctx,
                "dyna:ml y length must equal the number of rows in X");
            return -1;
        }
        out = (double*)malloc((n ? n : 1) * sizeof(double));
        if (!out) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        if (dyn_ml_read_row(ctx, y, out, n)) {
            free(out);
            return -1;
        }
    } else {
        double* src;
        if (dyn_ml_get_f64(ctx, y, &src, &n))
            return -1;
        if (n != expect) {
            JS_ThrowTypeError(ctx,
                "dyna:ml y length must equal the number of rows in X");
            return -1;
        }
        out = (double*)malloc((n ? n : 1) * sizeof(double));
        if (!out) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        memcpy(out, src, n * sizeof(double));
    }
    *pout = out;
    return 0;
}

int dyn_ml_ingest_any_vector(JSContext* ctx, JSValueConst v,
    double** pout, size_t* pn)
{
    size_t n;
    double* out;

    if (JS_IsArray(ctx, v)) {
        if (dyn_ml_len(ctx, v, &n))
            return -1;
        if (n > SIZE_MAX / sizeof(double)) {
            JS_ThrowRangeError(ctx, "dyna:ml vector length out of range");
            return -1;
        }
        out = (double*)malloc((n ? n : 1) * sizeof(double));
        if (!out) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        if (dyn_ml_read_row(ctx, v, out, n)) {
            free(out);
            return -1;
        }
    } else {
        double* src;
        if (dyn_ml_get_f64(ctx, v, &src, &n))
            return -1;
        out = (double*)malloc((n ? n : 1) * sizeof(double));
        if (!out) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        memcpy(out, src, n * sizeof(double));
    }
    *pout = out;
    *pn = n;
    return 0;
}

typedef struct {
    const double* d;
    size_t n;
    int missing_ok;
    size_t bad_part[64];
} finite_par_t;

static void finite_scan_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    finite_par_t* p = (finite_par_t*)arg;
    const double* d = p->d;
    size_t i0 = (p->n * (size_t)worker) / (size_t)nworkers;
    size_t i1 = (p->n * (size_t)(worker + 1u)) / (size_t)nworkers;
    size_t i, bad = 0;
    (void)bar;

    if (p->missing_ok) {
        for (i = i0; i < i1; i++) {
            uint64_t u;
            memcpy(&u, &d[i], 8);
            bad += ((u & UINT64_C(0x7fffffffffffffff)) == UINT64_C(0x7ff0000000000000));
        }
    } else {
        for (i = i0; i < i1; i++) {
            uint64_t u;
            memcpy(&u, &d[i], 8);
            bad += ((u & UINT64_C(0x7ff0000000000000)) == UINT64_C(0x7ff0000000000000));
        }
    }
    p->bad_part[worker] = bad;
}

static size_t dyn_ml_bad_scan(const double* d, size_t n, int missing_ok)
{
    finite_par_t fp;
    unsigned nw = (n >= 262144u) ? mlk_par_plan(n, 65536u, 16u) : 1u, tw;
    size_t bad = 0;
    if (nw > 16u)
        nw = 16u;
    fp.d = d;
    fp.n = n;
    fp.missing_ok = missing_ok;
    nw = mlk_par_run(nw, finite_scan_worker, &fp);
    for (tw = 0u; tw < nw; tw++)
        bad += fp.bad_part[tw];
    return bad;
}

static size_t dyn_ml_bad_cells(const dyn_matrix_t* mx, const double* y,
    int missing_ok)
{
    size_t bad = dyn_ml_bad_scan(mx->data, mx->rows * mx->cols, missing_ok);
    if (y)
        bad += dyn_ml_bad_scan(y, mx->rows, 0);
    return bad;
}

static int dyn_ml_check_finite_ex(JSContext* ctx, const dyn_matrix_t* mx,
    const double* y, int missing_ok)
{
    size_t rows = mx->rows, cols = mx->cols, i, j;
    const double* d = mx->data;

    if (!dyn_ml_bad_cells(mx, y, missing_ok))
        return 0;

    for (i = 0; i < rows; i++) {
        for (j = 0; j < cols; j++) {
            if (missing_ok && isnan(d[i * cols + j]))
                continue;
            if (!isfinite(d[i * cols + j])) {
                JS_ThrowRangeError(ctx,
                    "dyna:ml X[%u][%u] is %s; fit rejects missing data. Use "
                    "imputeMean(X) or dropMissing(X, y) first.",
                    (unsigned)i, (unsigned)j,
                    isnan(d[i * cols + j]) ? "NaN" : "infinite");
                return -1;
            }
        }
        if (y && !isfinite(y[i])) {
            JS_ThrowRangeError(ctx,
                "dyna:ml y[%u] is %s; a target cannot be imputed, so drop the row. "
                "Use dropMissing(X, y).",
                (unsigned)i, isnan(y[i]) ? "NaN" : "infinite");
            return -1;
        }
    }
    return 0;
}

int dyn_ml_check_finite(JSContext* ctx, const dyn_matrix_t* mx,
    const double* y)
{
    return dyn_ml_check_finite_ex(ctx, mx, y, 0);
}

int dyn_ml_check_finite_fast(JSContext* ctx, const dyn_matrix_t* mx)
{
    if (!dyn_ml_bad_scan(mx->data, mx->rows * mx->cols, 0))
        return 0;
    JS_ThrowRangeError(ctx,
        "ml.predict: predict input contains NaN or infinite values");
    return -1;
}

int dyn_ml_ingest_weights(JSContext* ctx, int argc, JSValueConst* argv,
    int from, size_t rows, double** pw)
{
    JSValueConst opts = dyn_ml_opts(ctx, argc, argv, from);
    JSValue wv;
    double* w = NULL;
    size_t i;
    double sum = 0.0;

    *pw = NULL;
    if (JS_IsUndefined(opts))
        return 0;
    if (dyn_opts_strict(ctx, opts, ml_weights_keys, 1))
        return -1;
    wv = JS_GetPropertyStr(ctx, opts, "sampleWeight");
    if (JS_IsException(wv))
        return -1;
    if (JS_IsUndefined(wv) || JS_IsNull(wv)) {
        JS_FreeValue(ctx, wv);
        return 0;
    }
    if (dyn_ml_ingest_vector(ctx, wv, rows, &w)) {
        JS_FreeValue(ctx, wv);
        JS_ThrowTypeError(ctx, "ml.fit: sampleWeight must have one entry per row of X");
        return -1;
    }
    JS_FreeValue(ctx, wv);

    for (i = 0; i < rows; i++) {
        if (!isfinite(w[i]) || w[i] < 0.0) {
            const char* why = isnan(w[i]) ? "NaN"
                                          : (w[i] < 0.0 ? "negative" : "infinite");
            free(w);
            JS_ThrowRangeError(ctx,
                "ml.fit: sampleWeight[%u] is %s; weights must be finite and non-negative",
                (unsigned)i, why);
            return -1;
        }
        sum += w[i];
    }
    if (rows && (!isfinite(sum) || sum <= 0.0)) {
        free(w);
        JS_ThrowRangeError(ctx,
            "ml.fit: sampleWeight sums to %s; weights must be finite and have a "
            "positive sum",
            isfinite(sum) ? "zero" : "infinity");
        return -1;
    }
    *pw = w;
    return 0;
}

static int dyn_ml_refuse_csr(JSContext* ctx, JSValueConst v)
{
    if (JS_GetClassID(v) != dyn_csr_class_id)
        return 0;
    JS_ThrowTypeError(ctx,
        "dyna:ml this method has no sparse path, so it cannot take a CSR. "
        "Every predict/predictProba does, and LinearRegression and "
        "LogisticRegression fit sparsely too; for anything else pass "
        "X.toDense() -- explicitly, because expanding a sparse matrix is the "
        "memory the sparse form exists to avoid.");
    return -1;
}

int dyn_ml_ingest_Xy_ex(JSContext* ctx, JSValueConst xv, JSValueConst yv,
    JSValueConst rows_arg, JSValueConst cols_arg,
    int argc, JSValueConst* argv, int opt_from,
    dyn_matrix_t* mx, double** py, double** pw,
    int missing_ok)
{
    if (dyn_ml_refuse_csr(ctx, xv))
        return -1;
    if (JS_IsArray(ctx, xv)) {
        if (dyn_ml_ingest_matrix_array(ctx, xv, mx))
            return -1;
        if (dyn_ml_ingest_vector(ctx, yv, mx->rows, py)) {
            dyn_matrix_free(mx);
            return -1;
        }
        if (pw && dyn_ml_ingest_weights(ctx, argc, argv, opt_from, mx->rows, pw)) {
            dyn_matrix_free(mx);
            free(*py);
            *py = NULL;
            return -1;
        }
        if (dyn_ml_check_finite_ex(ctx, mx, *py, missing_ok)) {
            dyn_matrix_free(mx);
            free(*py);
            *py = NULL;
            if (pw) {
                free(*pw);
                *pw = NULL;
            }
            return -1;
        }
        return 0;
    } else {
        int64_t rows64, cols64;
        if (JS_ToInt64(ctx, &rows64, rows_arg) || JS_ToInt64(ctx, &cols64, cols_arg))
            return -1;
        if (rows64 <= 0 || cols64 <= 0) {
            JS_ThrowTypeError(ctx,
                "dyna:ml flat Float64Array X requires positive (rows, cols) args");
            return -1;
        }
        if (dyn_ml_ingest_vector(ctx, yv, (size_t)rows64, py))
            return -1;
        if (pw && dyn_ml_ingest_weights(ctx, argc, argv, opt_from, (size_t)rows64, pw)) {
            free(*py);
            *py = NULL;
            return -1;
        }
        if (dyn_ml_ingest_matrix_flat(ctx, xv, (size_t)rows64,
                (size_t)cols64, mx)) {
            if (pw) {
                free(*pw);
                *pw = NULL;
            }
            free(*py);
            *py = NULL;
            return -1;
        }
        if (dyn_ml_check_finite_ex(ctx, mx, *py, missing_ok)) {
            dyn_matrix_free(mx);
            free(*py);
            *py = NULL;
            if (pw) {
                free(*pw);
                *pw = NULL;
            }
            return -1;
        }
        return 0;
    }
}

int dyn_ml_ingest_Xy(JSContext* ctx, JSValueConst xv, JSValueConst yv,
    JSValueConst rows_arg, JSValueConst cols_arg,
    int argc, JSValueConst* argv, int opt_from,
    dyn_matrix_t* mx, double** py, double** pw)
{
    return dyn_ml_ingest_Xy_ex(ctx, xv, yv, rows_arg, cols_arg,
        argc, argv, opt_from, mx, py, pw, 0);
}

int dyn_ml_ingest_Xy_no_w(JSContext* ctx, JSValueConst xv,
    JSValueConst yv, JSValueConst rows_arg,
    JSValueConst cols_arg, dyn_matrix_t* mx,
    double** py)
{
    return dyn_ml_ingest_Xy_ex(ctx, xv, yv, rows_arg, cols_arg,
        0, NULL, 0, mx, py, NULL, 0);
}

int dyn_ml_ingest_X(JSContext* ctx, JSValueConst xv,
    JSValueConst rows_arg, JSValueConst cols_arg,
    dyn_matrix_t* mx)
{
    if (dyn_ml_refuse_csr(ctx, xv))
        return -1;
    if (JS_IsArray(ctx, xv))
        return dyn_ml_ingest_matrix_array(ctx, xv, mx);
    {
        int64_t rows64, cols64;
        if (JS_ToInt64(ctx, &rows64, rows_arg) || JS_ToInt64(ctx, &cols64, cols_arg))
            return -1;
        if (rows64 <= 0 || cols64 <= 0) {
            JS_ThrowTypeError(ctx,
                "dyna:ml flat Float64Array X requires positive (rows, cols) args");
            return -1;
        }
        return dyn_ml_ingest_matrix_flat(ctx, xv, (size_t)rows64,
            (size_t)cols64, mx);
    }
}

int dyn_ml_ingest_X_w(JSContext* ctx, JSValueConst xv,
    JSValueConst rows_arg, JSValueConst cols_arg,
    int argc, JSValueConst* argv, int opt_from,
    dyn_matrix_t* mx, double** pw)
{
    if (dyn_ml_refuse_csr(ctx, xv))
        return -1;
    if (JS_IsArray(ctx, xv)) {
        if (dyn_ml_ingest_matrix_array(ctx, xv, mx))
            return -1;
        if (dyn_ml_ingest_weights(ctx, argc, argv, opt_from, mx->rows, pw)) {
            dyn_matrix_free(mx);
            return -1;
        }
        return 0;
    }
    {
        int64_t rows64, cols64;
        if (JS_ToInt64(ctx, &rows64, rows_arg) || JS_ToInt64(ctx, &cols64, cols_arg))
            return -1;
        if (rows64 <= 0 || cols64 <= 0) {
            JS_ThrowTypeError(ctx,
                "dyna:ml flat Float64Array X requires positive (rows, cols) args");
            return -1;
        }
        if (dyn_ml_ingest_weights(ctx, argc, argv, opt_from,
                (size_t)rows64, pw))
            return -1;
        if (dyn_ml_ingest_matrix_flat(ctx, xv, (size_t)rows64,
                (size_t)cols64, mx)) {
            if (pw) {
                free(*pw);
                *pw = NULL;
            }
            return -1;
        }
        return 0;
    }
}

JSValue dyn_ml_matrix_to_js(JSContext* ctx, const double* v, size_t rows,
    size_t cols, int flat)
{
    JSValue row_stk[256], out_stk[256];
    JSValue *rbuf = row_stk, *obuf = out_stk;
    JSValue out;
    size_t i, j;

    if (flat)
        return dyn_ml_f64array(ctx, v, rows * cols);
    dyn_fiber_onjs();
    if (rows == 0)
        return (JS_NewArray)(ctx);
    if (rows <= (size_t)INT_MAX && cols <= (size_t)INT_MAX) {
        if (cols > 256u) {
            rbuf = (JSValue*)malloc(cols * sizeof(JSValue));
            if (!rbuf)
                return (JS_ThrowOutOfMemory)(ctx);
        }
        if (rows > 256u) {
            obuf = (JSValue*)malloc(rows * sizeof(JSValue));
            if (!obuf) {
                if (rbuf != row_stk)
                    free(rbuf);
                return (JS_ThrowOutOfMemory)(ctx);
            }
        }
        for (i = 0; i < rows; i++) {
            const double* src = v + i * cols;
            JSValue row;
            for (j = 0; j < cols; j++)
                rbuf[j] = (JS_NewFloat64)(ctx, src[j]);
            row = (JS_NewArrayFrom)(ctx, (int)cols, rbuf);
            if (JS_IsException(row)) {
                size_t k;
                for (k = 0; k < i; k++)
                    (JS_FreeValue)(ctx, obuf[k]);
                if (rbuf != row_stk)
                    free(rbuf);
                if (obuf != out_stk)
                    free(obuf);
                return JS_EXCEPTION;
            }
            obuf[i] = row;
        }
        out = (JS_NewArrayFrom)(ctx, (int)rows, obuf);
        if (rbuf != row_stk)
            free(rbuf);
        if (obuf != out_stk)
            free(obuf);
        return out;
    }
    out = (JS_NewArray)(ctx);
    if (JS_IsException(out))
        return out;
    for (i = 0; i < rows; i++) {
        JSValue row = (JS_NewArray)(ctx);
        if (JS_IsException(row)) {
            (JS_FreeValue)(ctx, out);
            return JS_EXCEPTION;
        }
        for (j = 0; j < cols; j++) {
            if ((JS_DefinePropertyValueUint32)(ctx, row, (uint32_t)j,
                    (JS_NewFloat64)(ctx, v[i * cols + j]), JS_PROP_C_W_E)
                < 0) {
                (JS_FreeValue)(ctx, row);
                (JS_FreeValue)(ctx, out);
                return JS_EXCEPTION;
            }
        }
        if ((JS_DefinePropertyValueUint32)(ctx, out, (uint32_t)i, row, JS_PROP_C_W_E) < 0) {
            (JS_FreeValue)(ctx, out);
            return JS_EXCEPTION;
        }
    }
    return out;
}

int dyn_ml_ingest_idx_vector(JSContext* ctx, JSValueConst v, double** pout, size_t* pn)
{
    const uint8_t* p;
    size_t n, i;
    double* out;
    int sg, k = dyn_ml_int_view(ctx, v, &p, &n, &sg);
    if (k < 0)
        return -1;
    if (!k)
        return dyn_ml_ingest_any_vector(ctx, v, pout, pn);
    if (n > SIZE_MAX / sizeof(double)) {
        JS_ThrowRangeError(ctx, "dyna:ml vector length out of range");
        return -1;
    }
    out = (double*)malloc((n ? n : 1) * sizeof(double));
    if (!out) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    for (i = 0; i < n; i++)
        out[i] = dyn_ml_int_view_at(p, i, sg);
    *pout = out;
    *pn = n;
    return 0;
}

int dyn_ml_check_csr_finite(JSContext* ctx, const dyn_csr_t* S,
    const double* y)
{
    dyn_csr_ent_t* ent;
    size_t cap = dyn_csr_max_row(S), i;
    int rc = 0;

    ent = (dyn_csr_ent_t*)malloc((cap ? cap : 1) * sizeof(*ent));
    if (!ent) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    for (i = 0; i < S->rows; i++) {
        int bad_nan = 0;
        if (dyn_csr_row_reading(S, i, ent, &bad_nan) < 0) {
            JS_ThrowRangeError(ctx,
                "ml.fit: X contains a %s value; fit rejects missing data. Use "
                "imputeMean(X) or dropMissing(X, y) first.",
                bad_nan ? "NaN" : "infinite");
            rc = -1;
            break;
        }
        if (!isfinite(y[i])) {
            JS_ThrowRangeError(ctx,
                "ml.fit: y[%u] is %s; a target cannot be imputed, so drop the row. "
                "Use dropMissing(X, y).",
                (unsigned)i, isnan(y[i]) ? "NaN" : "infinite");
            rc = -1;
            break;
        }
    }
    free(ent);
    return rc;
}

int dyn_ml_row_src_init(JSContext* ctx, dyn_ml_row_src* rs,
    const dyn_matrix_t* mx, const dyn_csr_t* S)
{
    rs->dense = mx->data;
    rs->S = S;
    rs->scratch = NULL;
    rs->rows = S ? S->rows : mx->rows;
    rs->cols = S ? S->cols : mx->cols;
    if (S) {
        if (!dyn_ml_dense_fits(1, S->cols)) {
            JS_ThrowRangeError(ctx,
                "ml.predict: a dense row of this CSR does not fit in memory");
            return -1;
        }
        rs->scratch = (double*)calloc(S->cols ? S->cols : 1, sizeof(double));
        if (!rs->scratch) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
    }
    return 0;
}

const double* dyn_ml_row_at(const dyn_ml_row_src* rs, size_t i)
{
    if (!rs->S)
        return rs->dense + i * rs->cols;
    {
        double* x = rs->scratch;
        size_t p;
        memset(x, 0, rs->cols * sizeof(double));
        for (p = rs->S->ptr[i]; p < rs->S->ptr[i + 1]; p++)
            x[rs->S->col[p]] += rs->S->val[p];
        return x;
    }
}

void dyn_ml_row_src_free(dyn_ml_row_src* rs)
{
    free(rs->scratch);
    rs->scratch = NULL;
}

int dyn_ml_check_csr_values_finite(JSContext* ctx, const dyn_csr_t* S)
{
    dyn_csr_ent_t* ent;
    size_t cap = dyn_csr_max_row(S), i;

    ent = (dyn_csr_ent_t*)malloc((cap ? cap : 1) * sizeof(*ent));
    if (!ent) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    for (i = 0; i < S->rows; i++) {
        int bad_nan;
        if (dyn_csr_row_reading(S, i, ent, &bad_nan) < 0) {
            free(ent);
            JS_ThrowRangeError(ctx,
                "ml.predict: predict input contains NaN or infinite values");
            return -1;
        }
    }
    free(ent);
    return 0;
}

int dyn_ml_is_matrix(JSContext* ctx, JSValueConst v)
{
    JSValue first;
    int yes;
    if (!JS_IsArray(ctx, v))
        return 0;
    first = JS_GetPropertyUint32(ctx, v, 0);
    if (JS_IsException(first)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return 0;
    }
    yes = JS_IsArray(ctx, first);
    JS_FreeValue(ctx, first);
    return yes;
}

JSValue dyn_ml_rows_subset(JSContext* ctx, const dyn_matrix_t* mx,
    const uint32_t* idx, size_t n)
{
    JSValue row_stk[256], out_stk[256];
    JSValue *rbuf = row_stk, *obuf = out_stk;
    JSValue arr;
    size_t cols = mx->cols, i, j;

    dyn_fiber_onjs();
    if (n == 0)
        return (JS_NewArray)(ctx);
    if (n <= (size_t)INT_MAX && cols <= (size_t)INT_MAX) {
        if (cols > 256u) {
            rbuf = (JSValue*)malloc(cols * sizeof(JSValue));
            if (!rbuf)
                return (JS_ThrowOutOfMemory)(ctx);
        }
        if (n > 256u) {
            obuf = (JSValue*)malloc(n * sizeof(JSValue));
            if (!obuf) {
                if (rbuf != row_stk)
                    free(rbuf);
                return (JS_ThrowOutOfMemory)(ctx);
            }
        }
        for (i = 0; i < n; i++) {
            const double* src = mx->data + (size_t)idx[i] * cols;
            JSValue row;
            for (j = 0; j < cols; j++)
                rbuf[j] = (JS_NewFloat64)(ctx, src[j]);
            row = (JS_NewArrayFrom)(ctx, (int)cols, rbuf);
            if (JS_IsException(row)) {
                size_t k;
                for (k = 0; k < i; k++)
                    (JS_FreeValue)(ctx, obuf[k]);
                if (rbuf != row_stk)
                    free(rbuf);
                if (obuf != out_stk)
                    free(obuf);
                return JS_EXCEPTION;
            }
            obuf[i] = row;
        }
        arr = (JS_NewArrayFrom)(ctx, (int)n, obuf);
        if (rbuf != row_stk)
            free(rbuf);
        if (obuf != out_stk)
            free(obuf);
        return arr;
    }
    arr = (JS_NewArray)(ctx);
    if (JS_IsException(arr))
        return arr;
    for (i = 0; i < n; i++) {
        JSValue row = (JS_NewArray)(ctx);
        const double* src = mx->data + (size_t)idx[i] * cols;
        if (JS_IsException(row)) {
            (JS_FreeValue)(ctx, arr);
            return JS_EXCEPTION;
        }
        for (j = 0; j < cols; j++)
            if ((JS_DefinePropertyValueUint32)(ctx, row, (uint32_t)j,
                    (JS_NewFloat64)(ctx, src[j]), JS_PROP_C_W_E)
                < 0) {
                (JS_FreeValue)(ctx, row);
                (JS_FreeValue)(ctx, arr);
                return JS_EXCEPTION;
            }
        if ((JS_DefinePropertyValueUint32)(ctx, arr, (uint32_t)i, row,
                JS_PROP_C_W_E)
            < 0) {
            (JS_FreeValue)(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

int dyn_ml_read_idx(JSContext* ctx, JSValueConst arr, uint32_t** out,
    size_t* n, size_t rows)
{
    size_t len, i;
    uint32_t* v;
    JSValue* fv = NULL;
    uint32_t fc = 0;
    int fast;

    if (dyn_ml_len(ctx, arr, n))
        return -1;
    len = *n;
    v = (uint32_t*)malloc((len ? len : 1) * sizeof(uint32_t));
    if (!v) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    dyn_fiber_onjs();
    fast = (JS_GetFastArray)(ctx, arr, &fv, &fc) && (size_t)fc >= len;
    for (i = 0; i < len; i++) {
        int64_t iv;
        if (fast) {
            JSValueConst ev = fv[i];
            int tag = JS_VALUE_GET_TAG(ev);
            if (tag == JS_TAG_INT) {
                iv = (int64_t)JS_VALUE_GET_INT(ev);
                if (iv < 0 || (uint64_t)iv >= (uint64_t)rows) {
                    free(v);
                    (JS_ThrowRangeError)(ctx, "dyna:ml fold index %lld is outside 0..%zu", (long long)iv, rows);
                    return -1;
                }
                v[i] = (uint32_t)iv;
                continue;
            }
        }
        {
            JSValue e = (JS_GetPropertyUint32)(ctx, arr, (uint32_t)i);
            if (JS_IsException(e) || (JS_ToInt64)(ctx, &iv, e)) {
                (JS_FreeValue)(ctx, e);
                free(v);
                return -1;
            }
            (JS_FreeValue)(ctx, e);
            if (iv < 0 || (uint64_t)iv >= (uint64_t)rows) {
                free(v);
                (JS_ThrowRangeError)(ctx, "dyna:ml fold index %lld is outside 0..%zu", (long long)iv, rows);
                return -1;
            }
            v[i] = (uint32_t)iv;
            fast = (JS_GetFastArray)(ctx, arr, &fv, &fc) && (size_t)fc >= len;
        }
    }
    *out = v;
    return 0;
}

JSValue dyn_ml_drop_missing(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_matrix_t mx = { 0 };
    double *y = NULL, *outy = NULL;
    uint32_t* keep = NULL;
    size_t rows, cols, i, j, kept = 0;
    JSValue res = JS_EXCEPTION, xs, ys, ks;
    int have_y = argc > 1 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1]);
    (void)this_val;

    if (dyn_ml_ingest_X(ctx, argv[0], argc > 2 ? argv[2] : JS_UNDEFINED,
            argc > 3 ? argv[3] : JS_UNDEFINED, &mx))
        return JS_EXCEPTION;
    rows = mx.rows;
    cols = mx.cols;
    if (have_y && dyn_ml_ingest_vector(ctx, argv[1], rows, &y)) {
        dyn_matrix_free(&mx);
        return JS_EXCEPTION;
    }
    keep = (uint32_t*)malloc((rows ? rows : 1) * sizeof(uint32_t));
    if (!keep) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }
    if (have_y) {
        outy = (double*)malloc((rows ? rows : 1) * sizeof(double));
        if (!outy) {
            JS_ThrowOutOfMemory(ctx);
            goto done;
        }
    }
    {
        double* packed = mx.owned ? mx.data
                                  : (double*)malloc(dyn_sat_mul3(rows ? rows : 1, cols, sizeof(double)));
        if (!packed) {
            JS_ThrowOutOfMemory(ctx);
            goto done;
        }
        dyn_fiber_offload();
        for (i = 0; i < rows; i++) {
            const double* row = mx.data + i * cols;
            int ok = 1;
            for (j = 0; j < cols; j++) {
                uint64_t u;
                memcpy(&u, &row[j], 8);
                if ((u & UINT64_C(0x7ff0000000000000)) == UINT64_C(0x7ff0000000000000)) {
                    ok = 0;
                    break;
                }
            }
            if (ok && y && !isfinite(y[i]))
                ok = 0;
            if (!ok)
                continue;
            if (packed != mx.data || kept != i)
                memmove(packed + kept * cols, row, cols * sizeof(double));
            if (y)
                outy[kept] = y[i];
            keep[kept] = (uint32_t)i;
            kept++;
        }
        res = JS_NewObject(ctx);
        if (JS_IsException(res)) {
            if (packed != mx.data)
                free(packed);
            goto done;
        }
        xs = dyn_ml_matrix_to_js(ctx, packed, kept, cols, 0);
        if (packed != mx.data)
            free(packed);
        if (JS_IsException(xs)) {
            JS_FreeValue(ctx, res);
            res = JS_EXCEPTION;
            goto done;
        }
        if (JS_DefinePropertyValueStr(ctx, res, "X", xs, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, res);
            res = JS_EXCEPTION;
            goto done;
        }
        if (have_y) {
            if (kept == rows) {
                ys = dyn_ml_f64array_take(ctx, outy, kept);
                outy = NULL;
            } else {
                ys = dyn_ml_f64array(ctx, outy, kept);
            }
        } else {
            ys = JS_UNDEFINED;
        }
        if (JS_IsException(ys) || JS_DefinePropertyValueStr(ctx, res, "y", ys, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, res);
            res = JS_EXCEPTION;
            goto done;
        }
        {
            JSValue kstk[256];
            JSValue* kbuf = kstk;
            dyn_fiber_onjs();
            if (kept == 0) {
                ks = (JS_NewArray)(ctx);
            } else if (kept <= (size_t)INT_MAX) {
                if (kept > 256u) {
                    kbuf = (JSValue*)malloc(kept * sizeof(JSValue));
                    if (!kbuf) {
                        (JS_FreeValue)(ctx, res);
                        res = (JS_ThrowOutOfMemory)(ctx);
                        goto done;
                    }
                }
                for (i = 0; i < kept; i++)
                    kbuf[i] = (JS_NewUint32)(ctx, keep[i]);
                ks = (JS_NewArrayFrom)(ctx, (int)kept, kbuf);
                if (kbuf != kstk)
                    free(kbuf);
            } else {
                ks = (JS_NewArray)(ctx);
                if (!JS_IsException(ks)) {
                    for (i = 0; i < kept; i++)
                        if ((JS_DefinePropertyValueUint32)(ctx, ks, (uint32_t)i,
                                (JS_NewUint32)(ctx, keep[i]), JS_PROP_C_W_E)
                            < 0) {
                            (JS_FreeValue)(ctx, ks);
                            ks = JS_EXCEPTION;
                            break;
                        }
                }
            }
            if (JS_IsException(ks)
                || (JS_DefinePropertyValueStr)(ctx, res, "kept", ks, JS_PROP_C_W_E) < 0) {
                (JS_FreeValue)(ctx, res);
                res = JS_EXCEPTION;
                goto done;
            }
        }
    }
done:
    dyn_matrix_free(&mx);
    free(y);
    free(outy);
    free(keep);
    return res;
}

#endif
