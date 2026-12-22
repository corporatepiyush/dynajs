#include "nn-internal.h"
#include "dyna-arg.h"
#include "cutils.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_NN)

#include <assert.h>
#include <float.h>
#include <math.h>

static int check_f32_pos_arg(JSContext* ctx, JSValueConst v, const char* fn, const char* key, float def, float* out)
{
    if (JS_IsUndefined(v)) {
        *out = def;
        return 0;
    }
    double d = 0.0;
    if (dyn_arg_num(ctx, v, fn, key, &d) < 0)
        return -1;
    float f = (float)d;
    if (!(f > 0.0f) || d > (double)FLT_MAX) {
        JS_ThrowRangeError(ctx, "%s: %s must be in (0, FLT_MAX]", fn, key);
        return -1;
    }
    *out = f;
    return 0;
}

static size_t row_step(size_t cols)
{
    size_t s = 65536u / cols;
    return s ? s : 1u;
}

static int opt_f32_pos(JSContext* ctx, JSValueConst opts, const char* key, const char* fn, float def, float* out)
{
    JSValue v = JS_GetPropertyStr(ctx, opts, key);
    if (JS_IsException(v))
        return -1;
    int rc = check_f32_pos_arg(ctx, v, fn, key, def, out);
    JS_FreeValue(ctx, v);
    return rc;
}

static int opt_f32_any(JSContext* ctx, JSValueConst opts, const char* key, const char* fn, float def, float* out)
{
    JSValue v = JS_GetPropertyStr(ctx, opts, key);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v)) {
        *out = def;
        return 0;
    }
    double d = 0.0;
    int rc = dyn_arg_num(ctx, v, fn, key, &d);
    JS_FreeValue(ctx, v);
    if (rc < 0)
        return -1;
    if (fabs(d) > (double)FLT_MAX) {
        JS_ThrowRangeError(ctx, "%s: %s out of float32 range", fn, key);
        return -1;
    }
    *out = (float)d;
    return 0;
}

static int opt_dim_u32(JSContext* ctx, JSValueConst opts, const char* key, const char* fn, size_t lo, size_t hi, size_t def, size_t* out)
{
    JSValue v = JS_GetPropertyStr(ctx, opts, key);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v)) {
        *out = def;
        return 0;
    }
    int64_t val = 0;
    int rc = dyn_arg_int(ctx, v, fn, key, (int64_t)lo, (int64_t)hi, &val);
    JS_FreeValue(ctx, v);
    if (rc < 0)
        return -1;
    *out = (size_t)val;
    return 0;
}

static int check_rows_cols(JSContext* ctx, JSValueConst vr, JSValueConst vc, const char* fn, size_t* rows, size_t* cols, size_t* total)
{
    int64_t r = 0, c = 0;
    if (dyn_arg_int(ctx, vr, fn, "rows", 0, INT32_MAX, &r) < 0
        || dyn_arg_int(ctx, vc, fn, "cols", 0, INT32_MAX, &c) < 0)
        return -1;
    size_t prod = 0;
    if (DYN_CKD_MUL(&prod, (size_t)r, (size_t)c)) {
        JS_ThrowRangeError(ctx, "%s: rows * cols overflows", fn);
        return -1;
    }
    *rows = (size_t)r;
    *cols = (size_t)c;
    *total = prod;
    return 0;
}

static int check_opt_f32_val(JSContext* ctx, JSValueConst v, const char* fn, const char* key, int* has, DynTaView* out)
{
    *has = 0;
    if (JS_IsUndefined(v) || JS_IsNull(v))
        return 0;
    if (dyn_ta_view(ctx, v, DYN_TA_F32 | DYN_TA_NO_SAB, fn, key, out) < 0)
        return -1;
    *has = 1;
    return 0;
}

static int check_opt_u8_view(JSContext* ctx, JSValueConst v, const char* fn, const char* what, int* has, DynTaView* out)
{
    *has = 0;
    if (JS_IsUndefined(v) || JS_IsNull(v))
        return 0;
    if (dyn_ta_view(ctx, v, DYN_TA_U8 | DYN_TA_ALLOW_U8C | DYN_TA_NO_SAB, fn, what, out) < 0)
        return -1;
    *has = 1;
    return 0;
}

static JSValue nn_op_rmsnorm(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 5 || argc > 6)
        return JS_ThrowTypeError(ctx, "rmsnorm: expected (out, x, gamma, rows, cols[, eps])");
    size_t rows = 0, cols = 0, total = 0;
    float eps = 1e-5f;
    if (check_rows_cols(ctx, argv[3], argv[4], "rmsnorm", &rows, &cols, &total) < 0)
        return JS_EXCEPTION;
    if (argc == 6 && check_f32_pos_arg(ctx, argv[5], "rmsnorm", "eps", 1e-5f, &eps) < 0)
        return JS_EXCEPTION;
    DynTaView o, x, g;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_WRITE, "rmsnorm", "out", &o) < 0
        || dyn_ta_view(ctx, argv[1], DYN_TA_F32 | DYN_TA_NO_SAB, "rmsnorm", "x", &x) < 0
        || dyn_ta_view(ctx, argv[2], DYN_TA_F32 | DYN_TA_NO_SAB, "rmsnorm", "gamma", &g) < 0)
        return JS_EXCEPTION;
    if (o.n != total || x.n != total || g.n != cols)
        return JS_ThrowRangeError(ctx, "rmsnorm: buffer length mismatch");
    if ((dyn_ta_overlap(&o, &x) && o.base != x.base) || dyn_ta_overlap(&o, &g))
        return JS_ThrowRangeError(ctx, "rmsnorm: out may equal x but must not partially overlap x or gamma");
    if (rows == 0 || cols == 0)
        return JS_DupValue(ctx, argv[0]);
    const tk_ops_t* ops = tk_ops_best();
    assert(ops && ops->rmsnorm);
    size_t step = row_step(cols);
    for (size_t r = 0; r < rows; r += step) {
        if (r > 0 && JS_CheckInterrupt(ctx))
            return JS_EXCEPTION;
        size_t chunk = rows - r < step ? rows - r : step;
        ops->rmsnorm((float*)o.ptr + r * cols, (const float*)x.ptr + r * cols, (const float*)g.ptr, chunk, cols, eps);
    }
    return JS_DupValue(ctx, argv[0]);
}

static JSValue nn_op_layernorm(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "res", "bias", "eps" };
    (void)this_val;
    if (argc < 6 || argc > 7)
        return JS_ThrowTypeError(ctx, "layernorm: expected (out, x, gamma, beta, rows, cols[, opts])");
    size_t rows = 0, cols = 0, total = 0;
    if (check_rows_cols(ctx, argv[4], argv[5], "layernorm", &rows, &cols, &total) < 0)
        return JS_EXCEPTION;
    float eps = 1e-12f;
    int has_res = 0, has_bias = 0, has_beta = 0;
    JSValue res_v = JS_UNDEFINED, bias_v = JS_UNDEFINED;
    JSValue ret = JS_EXCEPTION;
    DynTaView res = { 0 }, bias = { 0 }, beta = { 0 }, o, x, g;
    if (argc == 7 && !JS_IsUndefined(argv[6])) {
        if (dyn_opts_bag(ctx, argc, argv, 6, keys, (int)countof(keys), "layernorm") < 0
            || opt_f32_pos(ctx, argv[6], "eps", "layernorm", 1e-12f, &eps) < 0)
            goto done;
        res_v = JS_GetPropertyStr(ctx, argv[6], "res");
        if (JS_IsException(res_v))
            goto done;
        bias_v = JS_GetPropertyStr(ctx, argv[6], "bias");
        if (JS_IsException(bias_v))
            goto done;
    }
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_WRITE, "layernorm", "out", &o) < 0
        || dyn_ta_view(ctx, argv[1], DYN_TA_F32 | DYN_TA_NO_SAB, "layernorm", "x", &x) < 0
        || dyn_ta_view(ctx, argv[2], DYN_TA_F32 | DYN_TA_NO_SAB, "layernorm", "gamma", &g) < 0
        || check_opt_f32_val(ctx, res_v, "layernorm", "res", &has_res, &res) < 0
        || check_opt_f32_val(ctx, bias_v, "layernorm", "bias", &has_bias, &bias) < 0)
        goto done;
    if (!JS_IsNull(argv[3]) && !JS_IsUndefined(argv[3])) {
        if (dyn_ta_view(ctx, argv[3], DYN_TA_F32 | DYN_TA_NO_SAB, "layernorm", "beta", &beta) < 0)
            goto done;
        has_beta = 1;
    }
    if (o.n != total || x.n != total || g.n != cols
        || (has_beta && beta.n != cols) || (has_res && res.n != total) || (has_bias && bias.n != cols)) {
        JS_ThrowRangeError(ctx, "layernorm: buffer length mismatch");
        goto done;
    }
    if ((dyn_ta_overlap(&o, &x) && o.base != x.base)
        || dyn_ta_overlap(&o, &g)
        || (has_beta && dyn_ta_overlap(&o, &beta))
        || (has_bias && dyn_ta_overlap(&o, &bias))
        || (has_res && dyn_ta_overlap(&o, &res) && o.base != res.base)) {
        JS_ThrowRangeError(ctx, "layernorm: illegal buffer overlap");
        goto done;
    }
    if (rows == 0 || cols == 0) {
        ret = JS_DupValue(ctx, argv[0]);
        goto done;
    }
    {
        const tk_ops_t* ops = tk_ops_best();
        assert(ops && ops->layernorm);
        size_t step = row_step(cols);
        for (size_t r = 0; r < rows; r += step) {
            if (r > 0 && JS_CheckInterrupt(ctx))
                goto done;
            size_t chunk = rows - r < step ? rows - r : step;
            ops->layernorm((float*)o.ptr + r * cols, (const float*)x.ptr + r * cols,
                has_res ? (const float*)res.ptr + r * cols : NULL,
                has_bias ? (const float*)bias.ptr : NULL,
                (const float*)g.ptr, has_beta ? (const float*)beta.ptr : NULL, chunk, cols, eps);
        }
    }
    ret = JS_DupValue(ctx, argv[0]);
done:
    JS_FreeValue(ctx, bias_v);
    JS_FreeValue(ctx, res_v);
    return ret;
}

static JSValue nn_op_softmax(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 4 || argc > 5)
        return JS_ThrowTypeError(ctx, "softmax: expected (out, x, rows, cols[, keep])");
    size_t rows = 0, cols = 0, total = 0;
    if (check_rows_cols(ctx, argv[2], argv[3], "softmax", &rows, &cols, &total) < 0)
        return JS_EXCEPTION;
    DynTaView o, x, keep = { 0 };
    int has_keep = 0;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_WRITE, "softmax", "out", &o) < 0
        || dyn_ta_view(ctx, argv[1], DYN_TA_F32 | DYN_TA_NO_SAB, "softmax", "x", &x) < 0)
        return JS_EXCEPTION;
    if (argc == 5 && check_opt_u8_view(ctx, argv[4], "softmax", "keep", &has_keep, &keep) < 0)
        return JS_EXCEPTION;
    if (o.n != total || x.n != total || (has_keep && keep.n != cols))
        return JS_ThrowRangeError(ctx, "softmax: buffer length mismatch");
    if ((dyn_ta_overlap(&o, &x) && o.base != x.base) || (has_keep && dyn_ta_overlap(&o, &keep)))
        return JS_ThrowRangeError(ctx, "softmax: illegal buffer overlap");
    if (rows == 0 || cols == 0)
        return JS_DupValue(ctx, argv[0]);
    const tk_ops_t* ops = tk_ops_best();
    assert(ops && ops->softmax);
    size_t step = row_step(cols);
    for (size_t r = 0; r < rows; r += step) {
        if (r > 0 && JS_CheckInterrupt(ctx))
            return JS_EXCEPTION;
        size_t chunk = rows - r < step ? rows - r : step;
        if (has_keep)
            tk_softmax_masked(ops, (float*)o.ptr + r * cols, (const float*)x.ptr + r * cols, chunk, cols, keep.base);
        else
            ops->softmax((float*)o.ptr + r * cols, (const float*)x.ptr + r * cols, chunk, cols);
    }
    return JS_DupValue(ctx, argv[0]);
}

static JSValue nn_op_l2norm(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 3 || argc > 4)
        return JS_ThrowTypeError(ctx, "l2norm: expected (x, rows, cols[, eps])");
    size_t rows = 0, cols = 0, total = 0;
    float eps = 1e-12f;
    if (check_rows_cols(ctx, argv[1], argv[2], "l2norm", &rows, &cols, &total) < 0)
        return JS_EXCEPTION;
    if (argc == 4 && check_f32_pos_arg(ctx, argv[3], "l2norm", "eps", 1e-12f, &eps) < 0)
        return JS_EXCEPTION;
    DynTaView x;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_WRITE, "l2norm", "x", &x) < 0)
        return JS_EXCEPTION;
    if (x.n != total)
        return JS_ThrowRangeError(ctx, "l2norm: x length must equal rows * cols");
    if (rows == 0 || cols == 0)
        return JS_DupValue(ctx, argv[0]);
    const tk_ops_t* ops = tk_ops_best();
    assert(ops && ops->l2norm);
    size_t step = row_step(cols);
    for (size_t r = 0; r < rows; r += step) {
        if (r > 0 && JS_CheckInterrupt(ctx))
            return JS_EXCEPTION;
        size_t chunk = rows - r < step ? rows - r : step;
        ops->l2norm((float*)x.ptr + r * cols, chunk, cols, eps);
    }
    return JS_DupValue(ctx, argv[0]);
}

static JSValue nn_op_gelu(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "tanh" };
    (void)this_val;
    if (argc < 2 || argc > 3)
        return JS_ThrowTypeError(ctx, "gelu: expected (out, x[, opts])");
    int use_tanh = 0;
    if (argc == 3 && !JS_IsUndefined(argv[2])) {
        if (dyn_opts_bag(ctx, argc, argv, 2, keys, (int)countof(keys), "gelu") < 0
            || dyn_opt_bool(ctx, argv[2], "tanh", "gelu", &use_tanh) < 0)
            return JS_EXCEPTION;
    }
    DynTaView o, x;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_WRITE, "gelu", "out", &o) < 0
        || dyn_ta_view(ctx, argv[1], DYN_TA_F32 | DYN_TA_NO_SAB, "gelu", "x", &x) < 0)
        return JS_EXCEPTION;
    if (o.n != x.n)
        return JS_ThrowRangeError(ctx, "gelu: out and x must have the same length");
    if (dyn_ta_overlap(&o, &x) && o.base != x.base)
        return JS_ThrowRangeError(ctx, "gelu: out may equal x but must not partially overlap x");
    const tk_ops_t* ops = tk_ops_best();
    assert(ops && ops->gelu_erf && ops->gelu_tanh);
    void (*fn)(float*, const float*, size_t) = use_tanh ? ops->gelu_tanh : ops->gelu_erf;
    for (size_t i = 0; i < x.n; i += 65536u) {
        if (i > 0 && JS_CheckInterrupt(ctx))
            return JS_EXCEPTION;
        size_t chunk = x.n - i < 65536u ? x.n - i : 65536u;
        fn((float*)o.ptr + i, (const float*)x.ptr + i, chunk);
    }
    return JS_DupValue(ctx, argv[0]);
}

static int check_mat_span(size_t rows, size_t ld, size_t dh, size_t avail)
{
    if (rows == 0 || dh == 0)
        return 0;
    size_t span = 0;
    if (ld < dh || DYN_CKD_MUL(&span, rows - 1u, ld) || span > SIZE_MAX - dh)
        return -1;
    return (span + dh <= avail) ? 0 : -1;
}

static JSValue nn_op_attention(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "scale", "keep", "ldq", "ldk", "ldv", "ldo" };
    (void)this_val;
    if (argc < 7 || argc > 8)
        return JS_ThrowTypeError(ctx, "attention: expected (out, q, k, v, nq, nk, dh[, opts])");
    int64_t nq_i = 0, nk_i = 0, dh_i = 0;
    if (dyn_arg_int(ctx, argv[4], "attention", "nq", 0, INT32_MAX, &nq_i) < 0
        || dyn_arg_int(ctx, argv[5], "attention", "nk", 0, INT32_MAX, &nk_i) < 0
        || dyn_arg_int(ctx, argv[6], "attention", "dh", 0, INT32_MAX, &dh_i) < 0)
        return JS_EXCEPTION;
    size_t nq = (size_t)nq_i, nk = (size_t)nk_i, dh = (size_t)dh_i;
    float scale = dh > 0 ? (1.0f / sqrtf((float)dh)) : 1.0f;
    size_t ldq = dh, ldk = dh, ldv = dh, ldo = dh;
    int has_keep = 0;
    JSValue keep_v = JS_UNDEFINED;
    JSValue ret = JS_EXCEPTION;
    DynTaView keep = { 0 }, o, q, k, v;
    if (argc == 8 && !JS_IsUndefined(argv[7])) {
        if (dyn_opts_bag(ctx, argc, argv, 7, keys, (int)countof(keys), "attention") < 0
            || opt_f32_any(ctx, argv[7], "scale", "attention", scale, &scale) < 0
            || opt_dim_u32(ctx, argv[7], "ldq", "attention", dh, INT32_MAX, dh, &ldq) < 0
            || opt_dim_u32(ctx, argv[7], "ldk", "attention", dh, INT32_MAX, dh, &ldk) < 0
            || opt_dim_u32(ctx, argv[7], "ldv", "attention", dh, INT32_MAX, dh, &ldv) < 0
            || opt_dim_u32(ctx, argv[7], "ldo", "attention", dh, INT32_MAX, dh, &ldo) < 0)
            goto done;
        keep_v = JS_GetPropertyStr(ctx, argv[7], "keep");
        if (JS_IsException(keep_v))
            goto done;
    }
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_WRITE, "attention", "out", &o) < 0
        || dyn_ta_view(ctx, argv[1], DYN_TA_F32 | DYN_TA_NO_SAB, "attention", "q", &q) < 0
        || dyn_ta_view(ctx, argv[2], DYN_TA_F32 | DYN_TA_NO_SAB, "attention", "k", &k) < 0
        || dyn_ta_view(ctx, argv[3], DYN_TA_F32 | DYN_TA_NO_SAB, "attention", "v", &v) < 0
        || check_opt_u8_view(ctx, keep_v, "attention", "keep", &has_keep, &keep) < 0)
        goto done;
    if (check_mat_span(nq, ldo, dh, o.n) < 0 || check_mat_span(nq, ldq, dh, q.n) < 0
        || check_mat_span(nk, ldk, dh, k.n) < 0 || check_mat_span(nk, ldv, dh, v.n) < 0) {
        JS_ThrowRangeError(ctx, "attention: matrix view smaller than dimensions");
        goto done;
    }
    if (has_keep && keep.n != nk) {
        JS_ThrowRangeError(ctx, "attention: keep length must equal nk");
        goto done;
    }
    if (dyn_ta_overlap(&o, &q) || dyn_ta_overlap(&o, &k) || dyn_ta_overlap(&o, &v)
        || (has_keep && dyn_ta_overlap(&o, &keep))) {
        JS_ThrowRangeError(ctx, "attention: out must not overlap q, k, v, or keep");
        goto done;
    }
    if (nq == 0 || dh == 0) {
        ret = JS_DupValue(ctx, argv[0]);
        goto done;
    }
    {
        const tk_kern_t* kern = tk_kern_best();
        const tk_ops_t* ops = tk_ops_best();
        assert(kern && ops);
        for (size_t i = 0; i < nq; i += 16u) {
            if (i > 0 && JS_CheckInterrupt(ctx))
                goto done;
            tk_attn_t a;
            a.q = (const float*)q.ptr + i * ldq;
            a.k = (const float*)k.ptr;
            a.v = (const float*)v.ptr;
            a.o = (float*)o.ptr + i * ldo;
            a.ldq = ldq;
            a.ldk = ldk;
            a.ldv = ldv;
            a.ldo = ldo;
            a.nq = nq - i < 16u ? nq - i : 16u;
            a.nk = nk;
            a.dh = dh;
            a.scale = scale;
            a.keep = has_keep ? keep.base : NULL;
            int rc = tk_attention(kern, ops, &a);
            if (rc != TK_OK) {
                if (rc == TK_ENOMEM) JS_ThrowOutOfMemory(ctx);
                else JS_ThrowRangeError(ctx, "attention: invalid arguments");
                goto done;
            }
        }
    }
    ret = JS_DupValue(ctx, argv[0]);
done:
    JS_FreeValue(ctx, keep_v);
    return ret;
}

static JSValue nn_op_pool_mean(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 4 || argc > 6)
        return JS_ThrowTypeError(ctx, "poolMean: expected (out, x, rows, dim[, keep, ldx])");
    int64_t rows_i = 0, dim_i = 0, ldx_i = 0;
    if (dyn_arg_int(ctx, argv[2], "poolMean", "rows", 0, INT32_MAX, &rows_i) < 0
        || dyn_arg_int(ctx, argv[3], "poolMean", "dim", 0, INT32_MAX, &dim_i) < 0)
        return JS_EXCEPTION;
    size_t rows = (size_t)rows_i, dim = (size_t)dim_i, ldx = dim;
    if (argc == 6 && !JS_IsUndefined(argv[5])) {
        if (dyn_arg_int(ctx, argv[5], "poolMean", "ldx", (int64_t)dim, INT32_MAX, &ldx_i) < 0)
            return JS_EXCEPTION;
        ldx = (size_t)ldx_i;
    }
    DynTaView o, x, keep = { 0 };
    int has_keep = 0;
    if (dyn_ta_view(ctx, argv[0], DYN_TA_F32 | DYN_TA_WRITE, "poolMean", "out", &o) < 0
        || dyn_ta_view(ctx, argv[1], DYN_TA_F32 | DYN_TA_NO_SAB, "poolMean", "x", &x) < 0)
        return JS_EXCEPTION;
    if (argc >= 5 && check_opt_u8_view(ctx, argv[4], "poolMean", "keep", &has_keep, &keep) < 0)
        return JS_EXCEPTION;
    if (o.n != dim || check_mat_span(rows, ldx, dim, x.n) < 0 || (has_keep && keep.n != rows))
        return JS_ThrowRangeError(ctx, "poolMean: buffer length mismatch");
    if (dyn_ta_overlap(&o, &x) || (has_keep && dyn_ta_overlap(&o, &keep)))
        return JS_ThrowRangeError(ctx, "poolMean: out must not overlap x or keep");
    if (dim == 0)
        return JS_DupValue(ctx, argv[0]);
    const tk_kern_t* kern = tk_kern_best();
    assert(kern && kern->axpy_f32);
    float* out = (float*)o.ptr;
    const float* xp = (const float*)x.ptr;
    const uint8_t* kp = has_keep ? keep.base : NULL;
    memset(out, 0, dim * sizeof(float));
    size_t cnt = 0, step = row_step(dim);
    for (size_t r0 = 0; r0 < rows; r0 += step) {
        if (r0 > 0 && JS_CheckInterrupt(ctx))
            return JS_EXCEPTION;
        size_t end = rows - r0 < step ? rows : r0 + step;
        for (size_t t = r0; t < end; t++) {
            if (kp && !kp[t])
                continue;
            kern->axpy_f32(out, 1.0f, xp + t * ldx, dim);
            cnt++;
        }
    }
    if (cnt) {
        float inv = 1.0f / (float)cnt;
        for (size_t i = 0; i < dim; i++)
            out[i] *= inv;
    }
    return JS_DupValue(ctx, argv[0]);
}

static const JSCFunctionListEntry nn_ops_funcs[] = {
    JS_CFUNC_DEF("rmsnorm", 5, nn_op_rmsnorm),
    JS_CFUNC_DEF("layernorm", 6, nn_op_layernorm),
    JS_CFUNC_DEF("softmax", 4, nn_op_softmax),
    JS_CFUNC_DEF("l2norm", 3, nn_op_l2norm),
    JS_CFUNC_DEF("gelu", 2, nn_op_gelu),
    JS_CFUNC_DEF("attention", 7, nn_op_attention),
    JS_CFUNC_DEF("poolMean", 4, nn_op_pool_mean),
};

int nn_ops_init(JSContext* ctx, JSModuleDef* m)
{
    return JS_SetModuleExportList(ctx, m, nn_ops_funcs, (int)countof(nn_ops_funcs));
}

int nn_ops_exports(JSContext* ctx, JSModuleDef* m)
{
    return JS_AddModuleExportList(ctx, m, nn_ops_funcs, (int)countof(nn_ops_funcs));
}

#endif
