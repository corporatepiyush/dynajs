#include "mathx-internal.h"
#include "mathx-nd.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MATHX)

static int la_alloc_f64(JSContext* ctx, size_t r, size_t c, int zero, double** out)
{
    size_t n;
    *out = NULL;
    if (r == 0 || c == 0)
        return 0;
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

static JSValue throw_lak_err(JSContext* ctx, int rc, const char* fn)
{
    switch (rc) {
    case LAK_ENOMEM:
        return JS_ThrowOutOfMemory(ctx);
    case LAK_ESINGULAR:
        return JS_ThrowRangeError(ctx, "mathx.linalg.%s: singular matrix", fn);
    case LAK_ENOTSPD:
        return JS_ThrowRangeError(ctx, "mathx.linalg.%s: matrix is not symmetric positive definite", fn);
    case LAK_ENOTCONV:
        return JS_ThrowRangeError(ctx, "mathx.linalg.%s: algorithm failed to converge", fn);
    case LAK_EDIM:
        return JS_ThrowRangeError(ctx, "mathx.linalg.%s: incompatible dimensions", fn);
    default:
        return JS_ThrowRangeError(ctx, "mathx.linalg.%s: invalid or non-finite array input", fn);
    }
}

static int nd_require_float(JSContext* ctx, JSValueConst arg, const char* fn, JSValue* keep_out, dyn_nd_t* v_out)
{
    *keep_out = dyna_nd_from_value(ctx, arg, -1, v_out);
    if (JS_IsException(*keep_out))
        return -1;
    if (!dyn_nd_is_float(v_out->dtype)) {
        JS_FreeValue(ctx, *keep_out);
        *keep_out = JS_UNDEFINED;
        JS_ThrowTypeError(ctx, "mathx.linalg.%s: expected float64 or float32 NDArray", fn);
        return -1;
    }
    return 0;
}

static int nd_extract_f64(JSContext* ctx, const dyn_nd_t* v, const char* fn, double** buf_out, int* is_owned)
{
    if (v->size == 0) {
        *buf_out = NULL;
        *is_owned = 0;
        return 0;
    }
    if (v->dtype == DYN_ND_F64 && dyn_nd_is_contig(v) && v->base) {
        *buf_out = (double*)(uintptr_t)((const double*)v->base + v->offset);
        *is_owned = 0;
        return 0;
    }
    {
        size_t n = (size_t)v->size;
        double* buf = (double*)malloc(n * sizeof(double));
        if (!buf) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        dyn_nd_to_f64(v, buf);
        *buf_out = buf;
        *is_owned = 1;
        (void)fn;
        return 0;
    }
}

static void nd_release_f64(double* buf, int is_owned)
{
    if (is_owned)
        free(buf);
}

static JSValue make_nd_f64(JSContext* ctx, int ndim, const int64_t* shape, int out_dtype, const double* src)
{
    void* ptr = NULL;
    JSValue res = dyna_nd_new(ctx, out_dtype, ndim, shape, &ptr);
    if (JS_IsException(res))
        return res;
    if (src && ptr) {
        size_t i, n = 1;
        for (i = 0; i < (size_t)ndim; i++)
            n *= (size_t)shape[i];
        if (out_dtype == DYN_ND_F64) {
            memcpy(ptr, src, n * sizeof(double));
        } else {
            float* fp = (float*)ptr;
            for (i = 0; i < n; i++)
                fp[i] = (float)src[i];
        }
    }
    return res;
}

// Compute NumPy-style batch broadcast shape for shapes [0..na) and [0..nb).
static int broadcast_batch(JSContext* ctx, const int64_t* sa, int na, const int64_t* sb, int nb,
    int* nd_out, int64_t* s_out, int64_t* sta_out, const int64_t* rsa,
    int64_t* stb_out, const int64_t* rsb, int64_t* batches_out, const char* fn)
{
    int nd = na > nb ? na : nb, i;
    int64_t b = 1;
    *nd_out = nd;
    for (i = 0; i < nd; i++) {
        int ia = i - (nd - na);
        int ib = i - (nd - nb);
        int64_t da = ia >= 0 ? sa[ia] : 1;
        int64_t db = ib >= 0 ? sb[ib] : 1;
        if (da != db && da != 1 && db != 1) {
            JS_ThrowRangeError(ctx, "mathx.linalg.%s: batch dimensions are not broadcast-compatible", fn);
            return -1;
        }
        s_out[i] = da == 1 ? db : da;
        sta_out[i] = (ia >= 0 && da > 1) ? rsa[ia] : 0;
        stb_out[i] = (ib >= 0 && db > 1) ? rsb[ib] : 0;
        b *= s_out[i];
    }
    *batches_out = b;
    return 0;
}

static size_t batch_offset(int64_t linear, int nd, const int64_t* shape, const int64_t* strides)
{
    int64_t off = 0;
    int i;
    for (i = nd - 1; i >= 0; i--) {
        int64_t d = shape[i];
        if (d > 0) {
            int64_t coord = linear % d;
            linear /= d;
            off += coord * strides[i];
        }
    }
    return (size_t)off;
}

static int matmul_core(JSContext* ctx, const dyn_nd_t* a, const dyn_nd_t* b, JSValueConst out_opt,
    int parallel, JSValue* out_res)
{
    int a1d = (a->ndim == 1), b1d = (b->ndim == 1);
    int64_t sa_buf[DYN_ND_MAXDIM], sb_buf[DYN_ND_MAXDIM], sta_buf[DYN_ND_MAXDIM], stb_buf[DYN_ND_MAXDIM];
    int64_t bshape[DYN_ND_MAXDIM], bsta[DYN_ND_MAXDIM], bstb[DYN_ND_MAXDIM];
    int na, nb, batch_nd = 0;
    int64_t M, K, Kb, N, batches = 1;
    int out_dtype = (a->dtype == DYN_ND_F64 || b->dtype == DYN_ND_F64) ? DYN_ND_F64 : DYN_ND_F32;
    int64_t out_shape[DYN_ND_MAXDIM];
    int out_nd = 0;
    JSValue res = JS_UNDEFINED;
    dyn_nd_t out_nd_view;
    int has_out = !JS_IsUndefined(out_opt), aliased = 0;
    size_t bi;

    if (a->ndim == 0 || b->ndim == 0) {
        JS_ThrowRangeError(ctx, "mathx.linalg.matmul: inputs must have at least 1 dimension");
        return -1;
    }
    if (a1d) {
        na = 2;
        sa_buf[0] = 1; sa_buf[1] = a->shape[0];
        sta_buf[0] = 0; sta_buf[1] = a->strides[0];
    } else {
        na = a->ndim;
        memcpy(sa_buf, a->shape, (size_t)na * sizeof(int64_t));
        memcpy(sta_buf, a->strides, (size_t)na * sizeof(int64_t));
    }
    if (b1d) {
        nb = 2;
        sb_buf[0] = b->shape[0]; sb_buf[1] = 1;
        stb_buf[0] = b->strides[0]; stb_buf[1] = 0;
    } else {
        nb = b->ndim;
        memcpy(sb_buf, b->shape, (size_t)nb * sizeof(int64_t));
        memcpy(stb_buf, b->strides, (size_t)nb * sizeof(int64_t));
    }
    M = sa_buf[na - 2]; K = sa_buf[na - 1];
    Kb = sb_buf[nb - 2]; N = sb_buf[nb - 1];
    if (K != Kb) {
        JS_ThrowRangeError(ctx, "mathx.linalg.matmul: inner dimension mismatch (%lld vs %lld)",
            (long long)K, (long long)Kb);
        return -1;
    }
    if (broadcast_batch(ctx, sa_buf, na - 2, sb_buf, nb - 2, &batch_nd, bshape, bsta, sta_buf, bstb, stb_buf,
            &batches, "matmul") < 0)
        return -1;

    if (batch_nd < 0 || batch_nd > DYN_ND_MAXDIM)
        return -1;
    for (bi = 0; bi < (size_t)batch_nd && bi < DYN_ND_MAXDIM; bi++)
        out_shape[out_nd++] = bshape[bi];
    if (!a1d)
        out_shape[out_nd++] = M;
    if (!b1d)
        out_shape[out_nd++] = N;
    if (a1d && b1d) {
        double acc = 0.0;
        const char* pa = (const char*)a->base;
        const char* pb = (const char*)b->base;
        size_t esa = dyn_nd_esize(a->dtype), esb = dyn_nd_esize(b->dtype);
        int64_t p;
        if (has_out) {
            JS_ThrowTypeError(ctx, "mathx.linalg.matmul: out cannot be provided when returning a 0-D scalar dot product");
            return -1;
        }
        for (p = 0; p < K; p++) {
            double va = dyn_nd_load(a->dtype, pa + (size_t)(a->offset + p * a->strides[0]) * esa);
            double vb = dyn_nd_load(b->dtype, pb + (size_t)(b->offset + p * b->strides[0]) * esb);
            acc += va * vb;
        }
        *out_res = JS_NewFloat64(ctx, acc);
        return 0;
    }
    if (out_nd > DYN_ND_MAXDIM) {
        JS_ThrowRangeError(ctx, "mathx.linalg.matmul: result exceeds 8 dimensions");
        return -1;
    }

    if (has_out) {
        int i;
        if (dyna_nd_view(ctx, out_opt, &out_nd_view) < 0)
            return -1;
        if (dyna_nd_writable(ctx, out_opt) < 0)
            return -1;
        if (!dyn_nd_is_float(out_nd_view.dtype) || out_nd_view.ndim != out_nd) {
            JS_ThrowTypeError(ctx, "mathx.linalg.matmul: out must be a float NDArray with matching shape");
            return -1;
        }
        for (i = 0; i < out_nd; i++) {
            if (out_nd_view.shape[i] != out_shape[i]) {
                JS_ThrowRangeError(ctx, "mathx.linalg.matmul: out shape does not match result");
                return -1;
            }
        }
        out_dtype = out_nd_view.dtype;
        aliased = dyn_nd_overlap(&out_nd_view, a) || dyn_nd_overlap(&out_nd_view, b);
        if (!aliased) {
            res = JS_DupValue(ctx, out_opt);
        } else {
            res = dyna_nd_new(ctx, out_dtype, out_nd, out_shape, NULL);
            if (JS_IsException(res) || dyna_nd_view(ctx, res, &out_nd_view) < 0) {
                JS_FreeValue(ctx, res);
                return -1;
            }
        }
    } else {
        res = dyna_nd_new(ctx, out_dtype, out_nd, out_shape, NULL);
        if (JS_IsException(res) || dyna_nd_view(ctx, res, &out_nd_view) < 0) {
            JS_FreeValue(ctx, res);
            return -1;
        }
    }

    {
        int64_t rsc = (a1d ? 0 : (b1d ? out_nd_view.strides[out_nd - 1] : out_nd_view.strides[out_nd - 2]));
        int64_t csc = (b1d ? 0 : out_nd_view.strides[out_nd - 1]);
        int64_t batch_sc[DYN_ND_MAXDIM];
        if (batch_nd > 0)
            memcpy(batch_sc, out_nd_view.strides, (size_t)batch_nd * sizeof(int64_t));

        for (bi = 0; bi < (size_t)batches; bi++) {
            size_t oa = (size_t)a->offset + batch_offset((int64_t)bi, batch_nd, bshape, bsta);
            size_t ob = (size_t)b->offset + batch_offset((int64_t)bi, batch_nd, bshape, bstb);
            size_t oc = (size_t)out_nd_view.offset + batch_offset((int64_t)bi, batch_nd, bshape, batch_sc);
            int par = (parallel && batches == 1);
            if (out_dtype == DYN_ND_F32 && a->dtype == DYN_ND_F32 && b->dtype == DYN_ND_F32) {
                lak_gemm_f32((size_t)M, (size_t)N, (size_t)K, 1.0f,
                    (const float*)a->base + oa, sta_buf[na - 2], sta_buf[na - 1],
                    (const float*)b->base + ob, stb_buf[nb - 2], stb_buf[nb - 1],
                    0.0f, (float*)out_nd_view.base + oc, rsc, csc, par);
            } else if (out_dtype == DYN_ND_F64 && a->dtype == DYN_ND_F64 && b->dtype == DYN_ND_F64) {
                lak_gemm_f64((size_t)M, (size_t)N, (size_t)K, 1.0,
                    (const double*)a->base + oa, sta_buf[na - 2], sta_buf[na - 1],
                    (const double*)b->base + ob, stb_buf[nb - 2], stb_buf[nb - 1],
                    0.0, (double*)out_nd_view.base + oc, rsc, csc, par);
            } else {
                // Mixed float32/float64: cast slice to double or direct loop.
                int64_t i, j, p;
                for (i = 0; i < M; i++)
                    for (j = 0; j < N; j++) {
                        double s = 0.0;
                        for (p = 0; p < K; p++) {
                            double va = a->dtype == DYN_ND_F64
                                ? ((const double*)a->base)[oa + (size_t)(i * sta_buf[na - 2] + p * sta_buf[na - 1])]
                                : (double)((const float*)a->base)[oa + (size_t)(i * sta_buf[na - 2] + p * sta_buf[na - 1])];
                            double vb = b->dtype == DYN_ND_F64
                                ? ((const double*)b->base)[ob + (size_t)(p * stb_buf[nb - 2] + j * stb_buf[nb - 1])]
                                : (double)((const float*)b->base)[ob + (size_t)(p * stb_buf[nb - 2] + j * stb_buf[nb - 1])];
                            s += va * vb;
                        }
                        if (out_dtype == DYN_ND_F64)
                            ((double*)out_nd_view.base)[oc + (size_t)(i * rsc + j * csc)] = s;
                        else
                            ((float*)out_nd_view.base)[oc + (size_t)(i * rsc + j * csc)] = (float)s;
                    }
            }
        }
    }

    if (aliased) {
        dyn_nd_t orig_out;
        if (dyna_nd_view(ctx, out_opt, &orig_out) < 0 || dyn_nd_copy(&orig_out, &out_nd_view) < 0) {
            JS_FreeValue(ctx, res);
            if (!JS_HasException(ctx))
                JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        JS_FreeValue(ctx, res);
        res = JS_DupValue(ctx, out_opt);
    }
    *out_res = res;
    return 0;
}

static JSValue la_matmul(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const opt_keys[] = { "out" };
    JSValue ka = JS_UNDEFINED, kb = JS_UNDEFINED, out_opt = JS_UNDEFINED, res = JS_EXCEPTION;
    dyn_nd_t va, vb;
    (void)this_val;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "mathx.linalg.matmul(a, b, opts?): two arrays are required");
    if (argc >= 3 && !JS_IsUndefined(argv[2])) {
        if (!JS_IsObject(argv[2]) || dyn_opts_strict(ctx, argv[2], opt_keys, countof(opt_keys))) {
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "mathx.linalg.matmul: options must be an object");
            return JS_EXCEPTION;
        }
        out_opt = JS_GetPropertyStr(ctx, argv[2], "out");
        if (JS_IsException(out_opt))
            return JS_EXCEPTION;
    }
    if (nd_require_float(ctx, argv[0], "matmul", &ka, &va) < 0
        || nd_require_float(ctx, argv[1], "matmul", &kb, &vb) < 0) {
        JS_FreeValue(ctx, out_opt);
        JS_FreeValue(ctx, ka);
        JS_FreeValue(ctx, kb);
        return JS_EXCEPTION;
    }
    if (matmul_core(ctx, &va, &vb, out_opt, 1, &res) < 0)
        res = JS_EXCEPTION;
    JS_FreeValue(ctx, out_opt);
    JS_FreeValue(ctx, ka);
    JS_FreeValue(ctx, kb);
    return res;
}

static JSValue la_dot(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue ka = JS_UNDEFINED, kb = JS_UNDEFINED, res = JS_EXCEPTION;
    dyn_nd_t va, vb;
    double* ba = NULL, *bb = NULL;
    int oa = 0, ob = 0;
    size_t i, n;
    (void)this_val;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "mathx.linalg.dot(a, b): two vectors are required");
    if (nd_require_float(ctx, argv[0], "dot", &ka, &va) < 0
        || nd_require_float(ctx, argv[1], "dot", &kb, &vb) < 0) {
        JS_FreeValue(ctx, ka);
        JS_FreeValue(ctx, kb);
        return JS_EXCEPTION;
    }
    if (va.ndim != 1 || vb.ndim != 1 || va.shape[0] != vb.shape[0]) {
        JS_FreeValue(ctx, ka);
        JS_FreeValue(ctx, kb);
        return JS_ThrowRangeError(ctx, "mathx.linalg.dot: vectors must be 1-D of matching length");
    }
    n = (size_t)va.shape[0];
    if (nd_extract_f64(ctx, &va, "dot", &ba, &oa) < 0 || nd_extract_f64(ctx, &vb, "dot", &bb, &ob) < 0) {
        nd_release_f64(ba, oa);
        nd_release_f64(bb, ob);
        JS_FreeValue(ctx, ka);
        JS_FreeValue(ctx, kb);
        return JS_EXCEPTION;
    }
    {
        double s = 0.0;
        for (i = 0; i < n; i++)
            s += ba[i] * bb[i];
        res = JS_NewFloat64(ctx, s);
    }
    nd_release_f64(ba, oa);
    nd_release_f64(bb, ob);
    JS_FreeValue(ctx, ka);
    JS_FreeValue(ctx, kb);
    return res;
}

static JSValue la_outer(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue ka = JS_UNDEFINED, kb = JS_UNDEFINED, res = JS_EXCEPTION;
    dyn_nd_t va, vb;
    double *ba = NULL, *bb = NULL, *out = NULL;
    int oa = 0, ob = 0;
    size_t m, n, i, j;
    int64_t sh[2];
    (void)this_val;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "mathx.linalg.outer(a, b): two arrays are required");
    if (nd_require_float(ctx, argv[0], "outer", &ka, &va) < 0
        || nd_require_float(ctx, argv[1], "outer", &kb, &vb) < 0) {
        JS_FreeValue(ctx, ka);
        JS_FreeValue(ctx, kb);
        return JS_EXCEPTION;
    }
    m = (size_t)va.size;
    n = (size_t)vb.size;
    if ((m && n && m > SIZE_MAX / n) || (m && n && m * n > SIZE_MAX / sizeof(double))) {
        JS_FreeValue(ctx, ka);
        JS_FreeValue(ctx, kb);
        return JS_ThrowOutOfMemory(ctx);
    }
    if (nd_extract_f64(ctx, &va, "outer", &ba, &oa) < 0 || nd_extract_f64(ctx, &vb, "outer", &bb, &ob) < 0) {
        nd_release_f64(ba, oa); nd_release_f64(bb, ob);
        JS_FreeValue(ctx, ka); JS_FreeValue(ctx, kb);
        return JS_EXCEPTION;
    }
    sh[0] = (int64_t)m; sh[1] = (int64_t)n;
    if (la_alloc_f64(ctx, m, n, 0, &out) < 0) {
        nd_release_f64(ba, oa); nd_release_f64(bb, ob);
        JS_FreeValue(ctx, ka); JS_FreeValue(ctx, kb);
        return JS_EXCEPTION;
    }
    for (i = 0; i < m; i++)
        for (j = 0; j < n; j++)
            out[i * n + j] = ba[i] * bb[j];
    res = make_nd_f64(ctx, 2, sh, (va.dtype == DYN_ND_F64 || vb.dtype == DYN_ND_F64) ? DYN_ND_F64 : DYN_ND_F32, out);
    free(out);
    nd_release_f64(ba, oa); nd_release_f64(bb, ob);
    JS_FreeValue(ctx, ka); JS_FreeValue(ctx, kb);
    return res;
}

static JSValue la_norm(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const opt_keys[] = { "ord" };
    JSValue ka = JS_UNDEFINED, ord_v = JS_UNDEFINED;
    dyn_nd_t va;
    double *ba = NULL, p_ord = 2.0, val = 0.0;
    int oa = 0, kind = LAK_NORM_2, rc;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "mathx.linalg.norm(x, opts?): array is required");
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (JS_IsObject(argv[1]) && !JS_IsArray(ctx, argv[1])) {
            if (dyn_opts_strict(ctx, argv[1], opt_keys, countof(opt_keys)))
                return JS_EXCEPTION;
            ord_v = JS_GetPropertyStr(ctx, argv[1], "ord");
            if (JS_IsException(ord_v))
                return JS_EXCEPTION;
        } else {
            ord_v = JS_DupValue(ctx, argv[1]);
        }
    }
    if (nd_require_float(ctx, argv[0], "norm", &ka, &va) < 0) {
        JS_FreeValue(ctx, ord_v);
        return JS_EXCEPTION;
    }
    if (va.ndim != 1 && va.ndim != 2) {
        JS_FreeValue(ctx, ord_v);
        JS_FreeValue(ctx, ka);
        return JS_ThrowRangeError(ctx, "mathx.linalg.norm: expects 1-D or 2-D array");
    }
    if (!JS_IsUndefined(ord_v)) {
        if (JS_IsString(ord_v)) {
            const char* s = JS_ToCString(ctx, ord_v);
            if (!s) { JS_FreeValue(ctx, ord_v); JS_FreeValue(ctx, ka); return JS_EXCEPTION; }
            if (strcmp(s, "fro") == 0) kind = LAK_NORM_FRO;
            else if (strcmp(s, "nuc") == 0) kind = LAK_NORM_NUC;
            else {
                JS_FreeCString(ctx, s);
                JS_FreeValue(ctx, ord_v);
                JS_FreeValue(ctx, ka);
                return JS_ThrowTypeError(ctx, "mathx.linalg.norm: unknown norm order string");
            }
            JS_FreeCString(ctx, s);
            if (va.ndim == 1) {
                JS_FreeValue(ctx, ord_v);
                JS_FreeValue(ctx, ka);
                return JS_ThrowTypeError(ctx, "mathx.linalg.norm: 'fro' and 'nuc' require a 2-D matrix");
            }
        } else if (JS_IsNumber(ord_v)) {
            if (JS_ToFloat64(ctx, &p_ord, ord_v) < 0 || isnan(p_ord)) {
                JS_FreeValue(ctx, ord_v);
                JS_FreeValue(ctx, ka);
                return JS_ThrowRangeError(ctx, "mathx.linalg.norm: invalid numeric ord");
            }
            if (isinf(p_ord)) kind = p_ord > 0 ? LAK_NORM_INF : LAK_NORM_NEGINF;
            else if (p_ord == 1.0) kind = LAK_NORM_1;
            else if (p_ord == -1.0) kind = LAK_NORM_NEG1;
            else if (p_ord == 2.0) kind = LAK_NORM_2;
            else if (p_ord == -2.0) kind = LAK_NORM_NEG2;
            else if (va.ndim == 2) {
                JS_FreeValue(ctx, ord_v);
                JS_FreeValue(ctx, ka);
                return JS_ThrowRangeError(ctx, "mathx.linalg.norm: invalid matrix norm order");
            } else {
                kind = LAK_NORM_P;
            }
        } else {
            JS_FreeValue(ctx, ord_v);
            JS_FreeValue(ctx, ka);
            return JS_ThrowTypeError(ctx, "mathx.linalg.norm: ord must be a number or 'fro' | 'nuc'");
        }
    } else if (va.ndim == 2) {
        kind = LAK_NORM_FRO;
    }
    JS_FreeValue(ctx, ord_v);
    if (va.ndim == 1 && (kind == LAK_NORM_NEG1)) kind = LAK_NORM_P;

    if (nd_extract_f64(ctx, &va, "norm", &ba, &oa) < 0) {
        JS_FreeValue(ctx, ka);
        return JS_EXCEPTION;
    }
    rc = lak_norm_f64((size_t)va.shape[0],
        va.ndim == 1 ? 1u : (size_t)va.shape[1], ba, va.ndim == 1, kind, p_ord, &val);
    nd_release_f64(ba, oa);
    JS_FreeValue(ctx, ka);
    if (rc != LAK_OK)
        return throw_lak_err(ctx, rc, "norm");
    return JS_NewFloat64(ctx, val);
}

static int parse_mat2(JSContext* ctx, JSValueConst arg, const char* fn, JSValue* keep, dyn_nd_t* v,
    size_t* m, size_t* n, double** buf, int* owned)
{
    if (nd_require_float(ctx, arg, fn, keep, v) < 0)
        return -1;
    if (v->ndim != 2) {
        JS_FreeValue(ctx, *keep);
        *keep = JS_UNDEFINED;
        JS_ThrowRangeError(ctx, "mathx.linalg.%s: matrix must be 2-D", fn);
        return -1;
    }
    *m = (size_t)v->shape[0];
    *n = (size_t)v->shape[1];
    if (nd_extract_f64(ctx, v, fn, buf, owned) < 0) {
        JS_FreeValue(ctx, *keep);
        *keep = JS_UNDEFINED;
        return -1;
    }
    return 0;
}

static JSValue la_lu(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue ka = JS_UNDEFINED, res, L_js = JS_UNDEFINED, U_js = JS_UNDEFINED, P_js = JS_UNDEFINED, piv_js = JS_UNDEFINED;
    dyn_nd_t va;
    size_t m = 0, n = 0, k, i;
    double *ba = NULL, *L = NULL, *U = NULL, *P = NULL;
    int32_t* piv = NULL;
    int oa = 0, rc;
    int64_t lsh[2], ush[2], psh[2], pivsh[1];
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "mathx.linalg.lu(a): matrix is required");
    if (parse_mat2(ctx, argv[0], "lu", &ka, &va, &m, &n, &ba, &oa) < 0)
        return JS_EXCEPTION;
    k = m < n ? m : n;
    lsh[0] = (int64_t)m; lsh[1] = (int64_t)k;
    ush[0] = (int64_t)k; ush[1] = (int64_t)n;
    psh[0] = (int64_t)m; psh[1] = (int64_t)m;
    pivsh[0] = (int64_t)m;
    piv = m ? (int32_t*)malloc(m * sizeof(int32_t)) : NULL;
    if (la_alloc_f64(ctx, m, k, 0, &L) < 0 || la_alloc_f64(ctx, k, n, 0, &U) < 0
        || la_alloc_f64(ctx, m, m, 1, &P) < 0 || (m && !piv)) {
        free(L); free(U); free(P); free(piv);
        nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
        if (!JS_HasException(ctx)) JS_ThrowOutOfMemory(ctx);
        return JS_EXCEPTION;
    }
    rc = lak_lu_f64(m, n, ba, L, U, piv, NULL);
    nd_release_f64(ba, oa);
    JS_FreeValue(ctx, ka);
    if (rc != LAK_OK) {
        free(L); free(U); free(P); free(piv);
        return throw_lak_err(ctx, rc, "lu");
    }
    for (i = 0; i < m; i++)
        P[i * m + (size_t)piv[i]] = 1.0;

    res = JS_NewObject(ctx);
    L_js = make_nd_f64(ctx, 2, lsh, DYN_ND_F64, L);
    U_js = make_nd_f64(ctx, 2, ush, DYN_ND_F64, U);
    P_js = make_nd_f64(ctx, 2, psh, DYN_ND_F64, P);
    {
        void* pp = NULL;
        piv_js = dyna_nd_new(ctx, DYN_ND_I32, 1, pivsh, &pp);
        if (!JS_IsException(piv_js) && pp && m)
            memcpy(pp, piv, m * sizeof(int32_t));
    }
    free(L); free(U); free(P); free(piv);
    if (JS_IsException(res) || JS_IsException(L_js) || JS_IsException(U_js) || JS_IsException(P_js) || JS_IsException(piv_js)) {
        JS_FreeValue(ctx, L_js); JS_FreeValue(ctx, U_js); JS_FreeValue(ctx, P_js); JS_FreeValue(ctx, piv_js); JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, res, "L", L_js, JS_PROP_C_W_E) < 0) { L_js = JS_UNDEFINED; goto fail_def; }
    L_js = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, res, "U", U_js, JS_PROP_C_W_E) < 0) { U_js = JS_UNDEFINED; goto fail_def; }
    U_js = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, res, "P", P_js, JS_PROP_C_W_E) < 0) { P_js = JS_UNDEFINED; goto fail_def; }
    P_js = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, res, "piv", piv_js, JS_PROP_C_W_E) < 0) { piv_js = JS_UNDEFINED; goto fail_def; }
    return res;
fail_def:
    JS_FreeValue(ctx, L_js); JS_FreeValue(ctx, U_js); JS_FreeValue(ctx, P_js); JS_FreeValue(ctx, piv_js); JS_FreeValue(ctx, res);
    return JS_EXCEPTION;
}

static JSValue la_qr(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const opt_keys[] = { "mode" };
    static const char* const modes[] = { "reduced", "complete", "r" };
    JSValue ka = JS_UNDEFINED, res, Q_js = JS_UNDEFINED, R_js = JS_UNDEFINED;
    dyn_nd_t va;
    size_t m = 0, n = 0, k, q_cols, r_rows;
    double *ba = NULL, *Q = NULL, *R = NULL;
    int oa = 0, rc, mode_idx = 0;
    int64_t qsh[2], rsh[2];
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "mathx.linalg.qr(a, opts?): matrix is required");
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        JSValue mv;
        if (!JS_IsObject(argv[1]) || dyn_opts_strict(ctx, argv[1], opt_keys, countof(opt_keys))) {
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "mathx.linalg.qr: options must be an object");
            return JS_EXCEPTION;
        }
        mv = JS_GetPropertyStr(ctx, argv[1], "mode");
        if (JS_IsException(mv)) return JS_EXCEPTION;
        if (!JS_IsUndefined(mv)) {
            const char* s = JS_ToCString(ctx, mv);
            int found = -1, i;
            if (!s) { JS_FreeValue(ctx, mv); return JS_EXCEPTION; }
            for (i = 0; i < 3; i++)
                if (strcmp(s, modes[i]) == 0) { found = i; break; }
            JS_FreeCString(ctx, s);
            JS_FreeValue(ctx, mv);
            if (found < 0)
                return JS_ThrowTypeError(ctx, "mathx.linalg.qr: mode must be 'reduced', 'complete', or 'r'");
            mode_idx = found;
        }
    }
    if (parse_mat2(ctx, argv[0], "qr", &ka, &va, &m, &n, &ba, &oa) < 0)
        return JS_EXCEPTION;
    k = m < n ? m : n;
    q_cols = (mode_idx == 1) ? m : k;
    r_rows = (mode_idx == 1) ? m : k;
    if ((mode_idx != 2 && la_alloc_f64(ctx, m, q_cols, 0, &Q) < 0)
        || la_alloc_f64(ctx, r_rows, n, 0, &R) < 0) {
        free(Q); free(R); nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
        return JS_EXCEPTION;
    }
    rc = lak_qr_f64(m, n, ba, mode_idx == 1, Q, R);
    nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
    if (rc != LAK_OK) {
        free(Q); free(R);
        return throw_lak_err(ctx, rc, "qr");
    }
    rsh[0] = (int64_t)r_rows; rsh[1] = (int64_t)n;
    R_js = make_nd_f64(ctx, 2, rsh, DYN_ND_F64, R);
    free(R);
    if (mode_idx == 2) {
        free(Q);
        return R_js;
    }
    qsh[0] = (int64_t)m; qsh[1] = (int64_t)q_cols;
    Q_js = make_nd_f64(ctx, 2, qsh, DYN_ND_F64, Q);
    free(Q);
    res = JS_NewObject(ctx);
    if (JS_IsException(res) || JS_IsException(Q_js) || JS_IsException(R_js)) {
        JS_FreeValue(ctx, Q_js); JS_FreeValue(ctx, R_js); JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, res, "Q", Q_js, JS_PROP_C_W_E) < 0) { Q_js = JS_UNDEFINED; goto fail_qr; }
    Q_js = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, res, "R", R_js, JS_PROP_C_W_E) < 0) { R_js = JS_UNDEFINED; goto fail_qr; }
    return res;
fail_qr:
    JS_FreeValue(ctx, Q_js); JS_FreeValue(ctx, R_js); JS_FreeValue(ctx, res);
    return JS_EXCEPTION;
}

static JSValue la_cholesky(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const opt_keys[] = { "upper" };
    JSValue ka = JS_UNDEFINED, res;
    dyn_nd_t va;
    size_t m = 0, n = 0;
    double *ba = NULL, *out = NULL;
    int oa = 0, rc, upper = 0;
    int64_t sh[2];
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "mathx.linalg.cholesky(a, opts?): matrix is required");
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        JSValue uv;
        if (!JS_IsObject(argv[1]) || dyn_opts_strict(ctx, argv[1], opt_keys, countof(opt_keys))) {
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "mathx.linalg.cholesky: options must be an object");
            return JS_EXCEPTION;
        }
        uv = JS_GetPropertyStr(ctx, argv[1], "upper");
        if (JS_IsException(uv)) return JS_EXCEPTION;
        if (!JS_IsUndefined(uv)) {
            if (!JS_IsBool(uv)) { JS_FreeValue(ctx, uv); return JS_ThrowTypeError(ctx, "mathx.linalg.cholesky: upper must be boolean"); }
            upper = JS_ToBool(ctx, uv);
        }
    }
    if (parse_mat2(ctx, argv[0], "cholesky", &ka, &va, &m, &n, &ba, &oa) < 0)
        return JS_EXCEPTION;
    if (m != n) {
        nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
        return JS_ThrowRangeError(ctx, "mathx.linalg.cholesky: matrix must be square");
    }
    if (la_alloc_f64(ctx, n, n, 0, &out) < 0) {
        nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
        return JS_EXCEPTION;
    }
    rc = lak_cholesky_f64(n, ba, upper, out);
    nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
    if (rc != LAK_OK) {
        free(out);
        return throw_lak_err(ctx, rc, "cholesky");
    }
    sh[0] = (int64_t)n; sh[1] = (int64_t)n;
    res = make_nd_f64(ctx, 2, sh, DYN_ND_F64, out);
    free(out);
    return res;
}

static JSValue la_solve(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue ka = JS_UNDEFINED, kb = JS_UNDEFINED, res;
    dyn_nd_t va, vb;
    size_t m = 0, n = 0, nrhs = 1;
    double *ba = NULL, *bb = NULL, *out = NULL;
    int oa = 0, ob = 0, rc, is_1d;
    int64_t sh[2];
    (void)this_val;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "mathx.linalg.solve(a, b): A and b are required");
    if (parse_mat2(ctx, argv[0], "solve", &ka, &va, &m, &n, &ba, &oa) < 0)
        return JS_EXCEPTION;
    if (m != n) {
        nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
        return JS_ThrowRangeError(ctx, "mathx.linalg.solve: A must be square");
    }
    if (nd_require_float(ctx, argv[1], "solve", &kb, &vb) < 0) {
        nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
        return JS_EXCEPTION;
    }
    is_1d = (vb.ndim == 1);
    if ((vb.ndim != 1 && vb.ndim != 2) || (size_t)vb.shape[0] != n) {
        nd_release_f64(ba, oa); JS_FreeValue(ctx, ka); JS_FreeValue(ctx, kb);
        return JS_ThrowRangeError(ctx, "mathx.linalg.solve: b shape does not match A");
    }
    nrhs = is_1d ? 1u : (size_t)vb.shape[1];
    if (nd_extract_f64(ctx, &vb, "solve", &bb, &ob) < 0) {
        nd_release_f64(ba, oa); JS_FreeValue(ctx, ka); JS_FreeValue(ctx, kb);
        return JS_EXCEPTION;
    }
    if (la_alloc_f64(ctx, n, nrhs, 0, &out) < 0) {
        nd_release_f64(ba, oa); nd_release_f64(bb, ob);
        JS_FreeValue(ctx, ka); JS_FreeValue(ctx, kb);
        return JS_EXCEPTION;
    }
    rc = lak_solve_lu_f64(n, nrhs, ba, bb, out);
    nd_release_f64(ba, oa); nd_release_f64(bb, ob);
    JS_FreeValue(ctx, ka); JS_FreeValue(ctx, kb);
    if (rc != LAK_OK) {
        free(out);
        return throw_lak_err(ctx, rc, "solve");
    }
    sh[0] = (int64_t)n; sh[1] = (int64_t)nrhs;
    res = make_nd_f64(ctx, is_1d ? 1 : 2, sh, DYN_ND_F64, out);
    free(out);
    return res;
}

static JSValue la_solve_tri(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const opt_keys[] = { "lower", "unitDiagonal", "trans" };
    JSValue ka = JS_UNDEFINED, kb = JS_UNDEFINED, res;
    dyn_nd_t va, vb;
    size_t m = 0, n = 0, nrhs = 1;
    double *ba = NULL, *bb = NULL, *out = NULL;
    int oa = 0, ob = 0, rc, is_1d, lower = 1, unit_d = 0, trans = 0;
    int64_t sh[2];
    (void)this_val;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "mathx.linalg.solveTriangular(a, b, opts?): A and b are required");
    if (argc >= 3 && !JS_IsUndefined(argv[2])) {
        JSValue lv, uv, tv;
        if (!JS_IsObject(argv[2]) || dyn_opts_strict(ctx, argv[2], opt_keys, countof(opt_keys))) {
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "mathx.linalg.solveTriangular: options must be an object");
            return JS_EXCEPTION;
        }
        lv = JS_GetPropertyStr(ctx, argv[2], "lower");
        uv = JS_GetPropertyStr(ctx, argv[2], "unitDiagonal");
        tv = JS_GetPropertyStr(ctx, argv[2], "trans");
        if (JS_IsException(lv) || JS_IsException(uv) || JS_IsException(tv)) {
            JS_FreeValue(ctx, lv); JS_FreeValue(ctx, uv); JS_FreeValue(ctx, tv);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(lv)) lower = JS_ToBool(ctx, lv);
        if (!JS_IsUndefined(uv)) unit_d = JS_ToBool(ctx, uv);
        if (!JS_IsUndefined(tv)) trans = JS_ToBool(ctx, tv);
        JS_FreeValue(ctx, lv); JS_FreeValue(ctx, uv); JS_FreeValue(ctx, tv);
    }
    if (parse_mat2(ctx, argv[0], "solveTriangular", &ka, &va, &m, &n, &ba, &oa) < 0)
        return JS_EXCEPTION;
    if (m != n) {
        nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
        return JS_ThrowRangeError(ctx, "mathx.linalg.solveTriangular: A must be square");
    }
    if (nd_require_float(ctx, argv[1], "solveTriangular", &kb, &vb) < 0) {
        nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
        return JS_EXCEPTION;
    }
    is_1d = (vb.ndim == 1);
    if ((vb.ndim != 1 && vb.ndim != 2) || (size_t)vb.shape[0] != n) {
        nd_release_f64(ba, oa); JS_FreeValue(ctx, ka); JS_FreeValue(ctx, kb);
        return JS_ThrowRangeError(ctx, "mathx.linalg.solveTriangular: b shape does not match A");
    }
    nrhs = is_1d ? 1u : (size_t)vb.shape[1];
    if (nd_extract_f64(ctx, &vb, "solveTriangular", &bb, &ob) < 0) {
        nd_release_f64(ba, oa); JS_FreeValue(ctx, ka); JS_FreeValue(ctx, kb);
        return JS_EXCEPTION;
    }
    if (la_alloc_f64(ctx, n, nrhs, 0, &out) < 0) {
        nd_release_f64(ba, oa); nd_release_f64(bb, ob);
        JS_FreeValue(ctx, ka); JS_FreeValue(ctx, kb);
        return JS_EXCEPTION;
    }
    rc = lak_solve_tri_f64(n, nrhs, ba, lower, unit_d, trans, bb, out);
    nd_release_f64(ba, oa); nd_release_f64(bb, ob);
    JS_FreeValue(ctx, ka); JS_FreeValue(ctx, kb);
    if (rc != LAK_OK) {
        free(out);
        return throw_lak_err(ctx, rc, "solveTriangular");
    }
    sh[0] = (int64_t)n; sh[1] = (int64_t)nrhs;
    res = make_nd_f64(ctx, is_1d ? 1 : 2, sh, DYN_ND_F64, out);
    free(out);
    return res;
}

static JSValue la_inv(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue ka = JS_UNDEFINED, res;
    dyn_nd_t va;
    size_t m = 0, n = 0;
    double *ba = NULL, *out = NULL;
    int oa = 0, rc;
    int64_t sh[2];
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "mathx.linalg.inv(a): matrix is required");
    if (parse_mat2(ctx, argv[0], "inv", &ka, &va, &m, &n, &ba, &oa) < 0)
        return JS_EXCEPTION;
    if (m != n) {
        nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
        return JS_ThrowRangeError(ctx, "mathx.linalg.inv: matrix must be square");
    }
    if (la_alloc_f64(ctx, n, n, 0, &out) < 0) {
        nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
        return JS_EXCEPTION;
    }
    rc = lak_inv_f64(n, ba, out);
    nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
    if (rc != LAK_OK) {
        free(out);
        return throw_lak_err(ctx, rc, "inv");
    }
    sh[0] = (int64_t)n; sh[1] = (int64_t)n;
    res = make_nd_f64(ctx, 2, sh, DYN_ND_F64, out);
    free(out);
    return res;
}

static JSValue la_det_slogdet(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    JSValue ka = JS_UNDEFINED;
    dyn_nd_t va;
    size_t m = 0, n = 0;
    double *ba = NULL, detv = 0.0, logv = 0.0;
    int oa = 0, rc, sign = 0;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "mathx.linalg.%s(a): matrix is required", magic ? "slogdet" : "det");
    if (parse_mat2(ctx, argv[0], magic ? "slogdet" : "det", &ka, &va, &m, &n, &ba, &oa) < 0)
        return JS_EXCEPTION;
    if (m != n) {
        nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
        return JS_ThrowRangeError(ctx, "mathx.linalg.%s: matrix must be square", magic ? "slogdet" : "det");
    }
    rc = lak_det_f64(n, ba, &sign, &logv, &detv);
    nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
    if (rc != LAK_OK)
        return throw_lak_err(ctx, rc, magic ? "slogdet" : "det");
    if (!magic)
        return JS_NewFloat64(ctx, detv);
    {
        JSValue obj = JS_NewObject(ctx);
        if (JS_IsException(obj)) return obj;
        if (JS_DefinePropertyValueStr(ctx, obj, "sign", JS_NewInt32(ctx, sign), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(ctx, obj, "logabsdet", JS_NewFloat64(ctx, logv), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
        return obj;
    }
}

static JSValue la_svd(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const opt_keys[] = { "fullMatrices", "computeUv" };
    JSValue ka = JS_UNDEFINED, res, U_js = JS_UNDEFINED, S_js = JS_UNDEFINED, Vt_js = JS_UNDEFINED;
    dyn_nd_t va;
    size_t m = 0, n = 0, k, u_cols, vt_rows;
    double *ba = NULL, *U = NULL, *S = NULL, *Vt = NULL;
    int oa = 0, rc, full_m = 1, want_uv = 1;
    int64_t ush[2], ssh[1], vsh[2];
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "mathx.linalg.svd(a, opts?): matrix is required");
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        JSValue fv, cv;
        if (!JS_IsObject(argv[1]) || dyn_opts_strict(ctx, argv[1], opt_keys, countof(opt_keys))) {
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "mathx.linalg.svd: options must be an object");
            return JS_EXCEPTION;
        }
        fv = JS_GetPropertyStr(ctx, argv[1], "fullMatrices");
        cv = JS_GetPropertyStr(ctx, argv[1], "computeUv");
        if (JS_IsException(fv) || JS_IsException(cv)) {
            JS_FreeValue(ctx, fv); JS_FreeValue(ctx, cv);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(fv)) full_m = JS_ToBool(ctx, fv);
        if (!JS_IsUndefined(cv)) want_uv = JS_ToBool(ctx, cv);
        JS_FreeValue(ctx, fv); JS_FreeValue(ctx, cv);
    }
    if (parse_mat2(ctx, argv[0], "svd", &ka, &va, &m, &n, &ba, &oa) < 0)
        return JS_EXCEPTION;
    k = m < n ? m : n;
    u_cols = full_m ? m : k;
    vt_rows = full_m ? n : k;
    S = k ? (double*)malloc(k * sizeof(double)) : NULL;
    if ((k && !S)
        || (want_uv && (la_alloc_f64(ctx, m, u_cols, 0, &U) < 0 || la_alloc_f64(ctx, vt_rows, n, 0, &Vt) < 0))) {
        free(U); free(S); free(Vt); nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
        if (!JS_HasException(ctx)) JS_ThrowOutOfMemory(ctx);
        return JS_EXCEPTION;
    }
    rc = lak_svd_f64(m, n, ba, full_m, want_uv, U, S, Vt);
    nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
    if (rc != LAK_OK) {
        free(U); free(S); free(Vt);
        return throw_lak_err(ctx, rc, "svd");
    }
    ssh[0] = (int64_t)k;
    S_js = make_nd_f64(ctx, 1, ssh, DYN_ND_F64, S);
    free(S);
    if (!want_uv) {
        free(U); free(Vt);
        return S_js;
    }
    ush[0] = (int64_t)m; ush[1] = (int64_t)u_cols;
    vsh[0] = (int64_t)vt_rows; vsh[1] = (int64_t)n;
    U_js = make_nd_f64(ctx, 2, ush, DYN_ND_F64, U);
    Vt_js = make_nd_f64(ctx, 2, vsh, DYN_ND_F64, Vt);
    free(U); free(Vt);
    res = JS_NewObject(ctx);
    if (JS_IsException(res) || JS_IsException(U_js) || JS_IsException(S_js) || JS_IsException(Vt_js)) {
        JS_FreeValue(ctx, U_js); JS_FreeValue(ctx, S_js); JS_FreeValue(ctx, Vt_js); JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, res, "U", U_js, JS_PROP_C_W_E) < 0) { U_js = JS_UNDEFINED; goto fail_svd; }
    U_js = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, res, "S", S_js, JS_PROP_C_W_E) < 0) { S_js = JS_UNDEFINED; goto fail_svd; }
    S_js = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, res, "Vt", Vt_js, JS_PROP_C_W_E) < 0) { Vt_js = JS_UNDEFINED; goto fail_svd; }
    return res;
fail_svd:
    JS_FreeValue(ctx, U_js); JS_FreeValue(ctx, S_js); JS_FreeValue(ctx, Vt_js); JS_FreeValue(ctx, res);
    return JS_EXCEPTION;
}

static JSValue la_eigh(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int want_vec)
{
    static const char* const opt_keys[] = { "uplo" };
    JSValue ka = JS_UNDEFINED, res, val_js = JS_UNDEFINED, vec_js = JS_UNDEFINED;
    dyn_nd_t va;
    size_t m = 0, n = 0;
    double *ba = NULL, *evals = NULL, *evecs = NULL;
    int oa = 0, rc, upper = 0;
    int64_t vsh[1], esh[2];
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "mathx.linalg.%s(a, opts?): matrix is required", want_vec ? "eigh" : "eigvalsh");
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        JSValue uv;
        if (!JS_IsObject(argv[1]) || dyn_opts_strict(ctx, argv[1], opt_keys, countof(opt_keys))) {
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "mathx.linalg.eigh: options must be an object");
            return JS_EXCEPTION;
        }
        uv = JS_GetPropertyStr(ctx, argv[1], "uplo");
        if (JS_IsException(uv)) return JS_EXCEPTION;
        if (!JS_IsUndefined(uv)) {
            const char* s = JS_ToCString(ctx, uv);
            if (!s) { JS_FreeValue(ctx, uv); return JS_EXCEPTION; }
            if (strcmp(s, "U") == 0) upper = 1;
            else if (strcmp(s, "L") != 0) {
                JS_FreeCString(ctx, s); JS_FreeValue(ctx, uv);
                return JS_ThrowTypeError(ctx, "mathx.linalg.eigh: uplo must be 'L' or 'U'");
            }
            JS_FreeCString(ctx, s); JS_FreeValue(ctx, uv);
        }
    }
    if (parse_mat2(ctx, argv[0], want_vec ? "eigh" : "eigvalsh", &ka, &va, &m, &n, &ba, &oa) < 0)
        return JS_EXCEPTION;
    if (m != n) {
        nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
        return JS_ThrowRangeError(ctx, "mathx.linalg.%s: matrix must be square", want_vec ? "eigh" : "eigvalsh");
    }
    evals = n ? (double*)malloc(n * sizeof(double)) : NULL;
    if ((n && !evals) || (want_vec && la_alloc_f64(ctx, n, n, 0, &evecs) < 0)) {
        free(evals); free(evecs); nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
        if (!JS_HasException(ctx)) JS_ThrowOutOfMemory(ctx);
        return JS_EXCEPTION;
    }
    rc = lak_eigh_f64(n, ba, upper, want_vec, evals, evecs);
    nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
    if (rc != LAK_OK) {
        free(evals); free(evecs);
        return throw_lak_err(ctx, rc, want_vec ? "eigh" : "eigvalsh");
    }
    vsh[0] = (int64_t)n;
    val_js = make_nd_f64(ctx, 1, vsh, DYN_ND_F64, evals);
    free(evals);
    if (!want_vec) {
        free(evecs);
        return val_js;
    }
    esh[0] = (int64_t)n; esh[1] = (int64_t)n;
    vec_js = make_nd_f64(ctx, 2, esh, DYN_ND_F64, evecs);
    free(evecs);
    res = JS_NewObject(ctx);
    if (JS_IsException(res) || JS_IsException(val_js) || JS_IsException(vec_js)) {
        JS_FreeValue(ctx, val_js); JS_FreeValue(ctx, vec_js); JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, res, "eigenvalues", val_js, JS_PROP_C_W_E) < 0) { val_js = JS_UNDEFINED; goto fail_eigh; }
    val_js = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, res, "eigenvectors", vec_js, JS_PROP_C_W_E) < 0) { vec_js = JS_UNDEFINED; goto fail_eigh; }
    return res;
fail_eigh:
    JS_FreeValue(ctx, val_js); JS_FreeValue(ctx, vec_js); JS_FreeValue(ctx, res);
    return JS_EXCEPTION;
}

static JSValue la_eig(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int want_vec)
{
    JSValue ka = JS_UNDEFINED, res, wr_js = JS_UNDEFINED, wi_js = JS_UNDEFINED, vr_js = JS_UNDEFINED, vi_js = JS_UNDEFINED;
    dyn_nd_t va;
    size_t m = 0, n = 0;
    double *ba = NULL, *wr = NULL, *wi = NULL, *vr = NULL, *vi = NULL;
    int oa = 0, rc;
    int64_t vsh[1], msh[2];
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "mathx.linalg.%s(a): matrix is required", want_vec ? "eig" : "eigvals");
    if (parse_mat2(ctx, argv[0], want_vec ? "eig" : "eigvals", &ka, &va, &m, &n, &ba, &oa) < 0)
        return JS_EXCEPTION;
    if (m != n) {
        nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
        return JS_ThrowRangeError(ctx, "mathx.linalg.%s: matrix must be square", want_vec ? "eig" : "eigvals");
    }
    wr = n ? (double*)malloc(n * sizeof(double)) : NULL;
    wi = n ? (double*)malloc(n * sizeof(double)) : NULL;
    if ((n && (!wr || !wi)) || (want_vec && (la_alloc_f64(ctx, n, n, 0, &vr) < 0 || la_alloc_f64(ctx, n, n, 0, &vi) < 0))) {
        free(wr); free(wi); free(vr); free(vi); nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
        if (!JS_HasException(ctx)) JS_ThrowOutOfMemory(ctx);
        return JS_EXCEPTION;
    }
    rc = lak_eig_f64(n, ba, want_vec, wr, wi, vr, vi);
    nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
    if (rc != LAK_OK) {
        free(wr); free(wi); free(vr); free(vi);
        return throw_lak_err(ctx, rc, want_vec ? "eig" : "eigvals");
    }
    vsh[0] = (int64_t)n;
    wr_js = make_nd_f64(ctx, 1, vsh, DYN_ND_F64, wr);
    wi_js = make_nd_f64(ctx, 1, vsh, DYN_ND_F64, wi);
    free(wr); free(wi);
    res = JS_NewObject(ctx);
    if (JS_IsException(res) || JS_IsException(wr_js) || JS_IsException(wi_js)) {
        free(vr); free(vi); vr = NULL; vi = NULL;
        JS_FreeValue(ctx, wr_js); JS_FreeValue(ctx, wi_js); JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, res, "valuesReal", wr_js, JS_PROP_C_W_E) < 0) { wr_js = JS_UNDEFINED; goto fail_eig; }
    wr_js = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, res, "valuesImag", wi_js, JS_PROP_C_W_E) < 0) { wi_js = JS_UNDEFINED; goto fail_eig; }
    wi_js = JS_UNDEFINED;
    if (!want_vec) {
        free(vr); free(vi); vr = NULL; vi = NULL;
        return res;
    }
    msh[0] = (int64_t)n; msh[1] = (int64_t)n;
    vr_js = make_nd_f64(ctx, 2, msh, DYN_ND_F64, vr);
    vi_js = make_nd_f64(ctx, 2, msh, DYN_ND_F64, vi);
    free(vr); free(vi); vr = NULL; vi = NULL;
    if (JS_IsException(vr_js) || JS_IsException(vi_js))
        goto fail_eig;
    if (JS_DefinePropertyValueStr(ctx, res, "vectorsReal", vr_js, JS_PROP_C_W_E) < 0) { vr_js = JS_UNDEFINED; goto fail_eig; }
    vr_js = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, res, "vectorsImag", vi_js, JS_PROP_C_W_E) < 0) { vi_js = JS_UNDEFINED; goto fail_eig; }
    return res;
fail_eig:
    free(vr); free(vi);
    JS_FreeValue(ctx, wr_js); JS_FreeValue(ctx, wi_js); JS_FreeValue(ctx, vr_js); JS_FreeValue(ctx, vi_js);
    JS_FreeValue(ctx, res);
    return JS_EXCEPTION;
}

static JSValue la_lstsq(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const opt_keys[] = { "rcond" };
    JSValue ka = JS_UNDEFINED, kb = JS_UNDEFINED, res, x_js = JS_UNDEFINED, r_js = JS_UNDEFINED, s_js = JS_UNDEFINED;
    dyn_nd_t va, vb;
    size_t m = 0, n = 0, nrhs = 1, k, rank = 0;
    double *ba = NULL, *bb = NULL, *x = NULL, *rs = NULL, *sv = NULL, rcond = -1.0;
    int oa = 0, ob = 0, rc, is_1d;
    int64_t xsh[2], rsh[1], ssh[1];
    (void)this_val;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "mathx.linalg.lstsq(a, b, opts?): A and b are required");
    if (argc >= 3 && !JS_IsUndefined(argv[2])) {
        JSValue rv;
        if (!JS_IsObject(argv[2]) || dyn_opts_strict(ctx, argv[2], opt_keys, countof(opt_keys))) {
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "mathx.linalg.lstsq: options must be an object");
            return JS_EXCEPTION;
        }
        rv = JS_GetPropertyStr(ctx, argv[2], "rcond");
        if (JS_IsException(rv)) return JS_EXCEPTION;
        if (!JS_IsUndefined(rv) && !JS_IsNull(rv)) {
            if (JS_ToFloat64(ctx, &rcond, rv) < 0 || !isfinite(rcond) || rcond < 0.0) {
                JS_FreeValue(ctx, rv);
                return JS_ThrowRangeError(ctx, "mathx.linalg.lstsq: rcond must be non-negative");
            }
        }
        JS_FreeValue(ctx, rv);
    }
    if (parse_mat2(ctx, argv[0], "lstsq", &ka, &va, &m, &n, &ba, &oa) < 0)
        return JS_EXCEPTION;
    if (nd_require_float(ctx, argv[1], "lstsq", &kb, &vb) < 0) {
        nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
        return JS_EXCEPTION;
    }
    is_1d = (vb.ndim == 1);
    if ((vb.ndim != 1 && vb.ndim != 2) || (size_t)vb.shape[0] != m) {
        nd_release_f64(ba, oa); JS_FreeValue(ctx, ka); JS_FreeValue(ctx, kb);
        return JS_ThrowRangeError(ctx, "mathx.linalg.lstsq: b shape does not match A rows");
    }
    nrhs = is_1d ? 1u : (size_t)vb.shape[1];
    if (nd_extract_f64(ctx, &vb, "lstsq", &bb, &ob) < 0) {
        nd_release_f64(ba, oa); JS_FreeValue(ctx, ka); JS_FreeValue(ctx, kb);
        return JS_EXCEPTION;
    }
    k = m < n ? m : n;
    sv = k ? (double*)malloc(k * sizeof(double)) : NULL;
    rs = (m > n && nrhs) ? (double*)calloc(nrhs, sizeof(double)) : NULL;
    if (la_alloc_f64(ctx, n, nrhs, 0, &x) < 0 || (k && !sv) || (m > n && nrhs && !rs)) {
        free(x); free(sv); free(rs); nd_release_f64(ba, oa); nd_release_f64(bb, ob);
        JS_FreeValue(ctx, ka); JS_FreeValue(ctx, kb);
        if (!JS_HasException(ctx)) JS_ThrowOutOfMemory(ctx);
        return JS_EXCEPTION;
    }
    rc = lak_lstsq_f64(m, n, nrhs, ba, bb, rcond, x, rs, &rank, sv);
    nd_release_f64(ba, oa); nd_release_f64(bb, ob);
    JS_FreeValue(ctx, ka); JS_FreeValue(ctx, kb);
    if (rc != LAK_OK) {
        free(x); free(sv); free(rs);
        return throw_lak_err(ctx, rc, "lstsq");
    }
    xsh[0] = (int64_t)n; xsh[1] = (int64_t)nrhs;
    rsh[0] = (int64_t)((m > n && rank == n) ? nrhs : 0);
    ssh[0] = (int64_t)k;
    x_js = make_nd_f64(ctx, is_1d ? 1 : 2, xsh, DYN_ND_F64, x);
    r_js = make_nd_f64(ctx, 1, rsh, DYN_ND_F64, rs);
    s_js = make_nd_f64(ctx, 1, ssh, DYN_ND_F64, sv);
    free(x); free(rs); free(sv);
    res = JS_NewObject(ctx);
    if (JS_IsException(res) || JS_IsException(x_js) || JS_IsException(r_js) || JS_IsException(s_js)) {
        JS_FreeValue(ctx, x_js); JS_FreeValue(ctx, r_js); JS_FreeValue(ctx, s_js); JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, res, "x", x_js, JS_PROP_C_W_E) < 0) { x_js = JS_UNDEFINED; goto fail_ls; }
    x_js = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, res, "residuals", r_js, JS_PROP_C_W_E) < 0) { r_js = JS_UNDEFINED; goto fail_ls; }
    r_js = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, res, "rank", JS_NewInt64(ctx, (int64_t)rank), JS_PROP_C_W_E) < 0) goto fail_ls;
    if (JS_DefinePropertyValueStr(ctx, res, "s", s_js, JS_PROP_C_W_E) < 0) { s_js = JS_UNDEFINED; goto fail_ls; }
    return res;
fail_ls:
    JS_FreeValue(ctx, x_js); JS_FreeValue(ctx, r_js); JS_FreeValue(ctx, s_js); JS_FreeValue(ctx, res);
    return JS_EXCEPTION;
}

static JSValue la_pinv(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const opt_keys[] = { "rcond" };
    JSValue ka = JS_UNDEFINED, res;
    dyn_nd_t va;
    size_t m = 0, n = 0;
    double *ba = NULL, *out = NULL, rcond = 1e-15;
    int oa = 0, rc;
    int64_t sh[2];
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "mathx.linalg.pinv(a, opts?): matrix is required");
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        JSValue rv;
        if (!JS_IsObject(argv[1]) || dyn_opts_strict(ctx, argv[1], opt_keys, countof(opt_keys))) {
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "mathx.linalg.pinv: options must be an object");
            return JS_EXCEPTION;
        }
        rv = JS_GetPropertyStr(ctx, argv[1], "rcond");
        if (JS_IsException(rv)) return JS_EXCEPTION;
        if (!JS_IsUndefined(rv) && (JS_ToFloat64(ctx, &rcond, rv) < 0 || !isfinite(rcond) || rcond < 0.0)) {
            JS_FreeValue(ctx, rv);
            return JS_ThrowRangeError(ctx, "mathx.linalg.pinv: rcond must be non-negative");
        }
        JS_FreeValue(ctx, rv);
    }
    if (parse_mat2(ctx, argv[0], "pinv", &ka, &va, &m, &n, &ba, &oa) < 0)
        return JS_EXCEPTION;
    if (la_alloc_f64(ctx, n, m, 0, &out) < 0) {
        nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
        return JS_EXCEPTION;
    }
    rc = lak_pinv_f64(m, n, ba, rcond, out);
    nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
    if (rc != LAK_OK) {
        free(out);
        return throw_lak_err(ctx, rc, "pinv");
    }
    sh[0] = (int64_t)n; sh[1] = (int64_t)m;
    res = make_nd_f64(ctx, 2, sh, DYN_ND_F64, out);
    free(out);
    return res;
}

static JSValue la_matrix_rank(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const opt_keys[] = { "tol" };
    JSValue ka = JS_UNDEFINED;
    dyn_nd_t va;
    size_t m = 0, n = 0, k, i, rank = 0;
    double *ba = NULL, *s = NULL, tol = -1.0;
    int oa = 0, rc;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "mathx.linalg.matrixRank(a, opts?): matrix is required");
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        JSValue tv;
        if (!JS_IsObject(argv[1]) || dyn_opts_strict(ctx, argv[1], opt_keys, countof(opt_keys))) {
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "mathx.linalg.matrixRank: options must be an object");
            return JS_EXCEPTION;
        }
        tv = JS_GetPropertyStr(ctx, argv[1], "tol");
        if (JS_IsException(tv)) return JS_EXCEPTION;
        if (!JS_IsUndefined(tv) && (JS_ToFloat64(ctx, &tol, tv) < 0 || !isfinite(tol) || tol < 0.0)) {
            JS_FreeValue(ctx, tv);
            return JS_ThrowRangeError(ctx, "mathx.linalg.matrixRank: tol must be non-negative");
        }
        JS_FreeValue(ctx, tv);
    }
    if (parse_mat2(ctx, argv[0], "matrixRank", &ka, &va, &m, &n, &ba, &oa) < 0)
        return JS_EXCEPTION;
    k = m < n ? m : n;
    if (k == 0) {
        nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
        return JS_NewInt64(ctx, 0);
    }
    s = (double*)malloc(k * sizeof(double));
    if (!s) {
        nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
        return JS_ThrowOutOfMemory(ctx);
    }
    rc = lak_svd_f64(m, n, ba, 0, 0, NULL, s, NULL);
    nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
    if (rc != LAK_OK) {
        free(s);
        return throw_lak_err(ctx, rc, "matrixRank");
    }
    {
        double cutoff = tol >= 0.0 ? tol : s[0] * (double)(m > n ? m : n) * 2.2204460492503131e-16;
        for (i = 0; i < k; i++)
            if (s[i] > cutoff)
                rank++;
    }
    free(s);
    return JS_NewInt64(ctx, (int64_t)rank);
}

static JSValue la_cond(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue ka = JS_UNDEFINED;
    dyn_nd_t va;
    size_t m = 0, n = 0, k;
    double *ba = NULL, *s = NULL, ans = 0.0;
    int oa = 0, rc;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "mathx.linalg.cond(a): matrix is required");
    if (parse_mat2(ctx, argv[0], "cond", &ka, &va, &m, &n, &ba, &oa) < 0)
        return JS_EXCEPTION;
    k = m < n ? m : n;
    if (k == 0) {
        nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
        return JS_NewFloat64(ctx, HUGE_VAL);
    }
    s = (double*)malloc(k * sizeof(double));
    if (!s) {
        nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
        return JS_ThrowOutOfMemory(ctx);
    }
    rc = lak_svd_f64(m, n, ba, 0, 0, NULL, s, NULL);
    nd_release_f64(ba, oa); JS_FreeValue(ctx, ka);
    if (rc != LAK_OK) {
        free(s);
        return throw_lak_err(ctx, rc, "cond");
    }
    ans = s[k - 1u] == 0.0 ? HUGE_VAL : s[0] / s[k - 1u];
    free(s);
    return JS_NewFloat64(ctx, ans);
}

static JSValue la_trace(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue ka = JS_UNDEFINED;
    dyn_nd_t va;
    size_t m = 0, n = 0, k, i;
    double *ba = NULL, s = 0.0;
    int oa = 0;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "mathx.linalg.trace(a): matrix is required");
    if (parse_mat2(ctx, argv[0], "trace", &ka, &va, &m, &n, &ba, &oa) < 0)
        return JS_EXCEPTION;
    k = m < n ? m : n;
    if (ba) {
        for (i = 0; i < k; i++)
            s += ba[i * n + i];
    }
    nd_release_f64(ba, oa);
    JS_FreeValue(ctx, ka);
    return JS_NewFloat64(ctx, s);
}

typedef struct {
    lak_csr_view_t view;
    double* own_val;
    uint32_t* own_col;
    size_t* own_ptr;
} csr_hold_t;

static void csr_hold_free(csr_hold_t* h)
{
    free(h->own_val);
    free(h->own_col);
    free(h->own_ptr);
    memset(h, 0, sizeof *h);
}

static int csr_u32_view(JSContext* ctx, JSValueConst v, const uint32_t** out_p, size_t* out_n, JSValue* out_ab)
{
    double doff = 0.0, dlen = 0.0;
    int vtype = -1;
    size_t boff = 0, blen = 0, asz = 0;
    JSValue ab = JS_UNDEFINED;
    uint8_t* raw;
    *out_p = NULL;
    *out_n = 0;
    *out_ab = JS_UNDEFINED;
    {
        int vr = JS_GetBufferKind(v) == JS_BUFFER_KIND_VIEW
            ? JS_GetViewInfo(ctx, v, &ab, &doff, &dlen, &vtype)
            : 0;
        if (vr < 0)
            return -1;
        if (vr == 0)
            return 0;
    }
    if (vtype != JS_TYPED_ARRAY_UINT32) {
        JS_FreeValue(ctx, ab);
        return 0;
    }
    boff = (size_t)doff;
    blen = (size_t)dlen;
    raw = JS_GetArrayBuffer(ctx, &asz, ab);
    if (!raw || boff > asz || blen > asz - boff || (boff & 3u) != 0 || (blen & 3u) != 0) {
        JS_FreeValue(ctx, ab);
        JS_ThrowTypeError(ctx, "mathx.linalg: detached or misaligned Uint32Array");
        return -1;
    }
    *out_p = (const uint32_t*)(const void*)(raw + boff);
    *out_n = blen / sizeof(uint32_t);
    *out_ab = ab;
    return 1;
}

static int csr_extract(JSContext* ctx, JSValueConst v, const char* fn, csr_hold_t* out)
{
    memset(out, 0, sizeof *out);
#ifdef CONFIG_NATIVE_MODULE_ML
    {
        int r = dyn_ml_csr_view(ctx, v, &out->view.rows, &out->view.cols, &out->view.nnz,
            &out->view.val, &out->view.col, &out->view.ptr);
        if (r < 0)
            return -1;
        if (r > 0)
            return 0;
    }
#endif
    if (!JS_IsObject(v)) {
        JS_ThrowTypeError(ctx, "mathx.linalg.%s: expected CSR sparse matrix", fn);
        return -1;
    }
    {
        JSValue vv = JS_GetPropertyStr(ctx, v, "values");
        JSValue cv = JS_GetPropertyStr(ctx, v, "columns");
        JSValue pv = JS_GetPropertyStr(ctx, v, "rowPointers");
        JSValue colsv = JS_GetPropertyStr(ctx, v, "cols");
        int64_t cols_i = 0;
        dyn_nd_t ndv = { 0 }, ndc = { 0 }, ndp = { 0 };
        JSValue kv = JS_UNDEFINED, kc = JS_UNDEFINED, kp = JS_UNDEFINED;
        const uint32_t *uc = NULL, *up = NULL;
        size_t ucn = 0, upn = 0;
        int c_is_u32 = 0, p_is_u32 = 0;
        size_t i, rows, nnz, c_len, p_len;
        if (JS_IsException(vv) || JS_IsException(cv) || JS_IsException(pv) || JS_IsException(colsv)) {
            JS_FreeValue(ctx, vv); JS_FreeValue(ctx, cv); JS_FreeValue(ctx, pv); JS_FreeValue(ctx, colsv);
            return -1;
        }
        if (JS_ToInt64(ctx, &cols_i, colsv) < 0 || cols_i <= 0) {
            JS_FreeValue(ctx, vv); JS_FreeValue(ctx, cv); JS_FreeValue(ctx, pv); JS_FreeValue(ctx, colsv);
            JS_ThrowRangeError(ctx, "mathx.linalg.%s: CSR cols must be a positive integer", fn);
            return -1;
        }
        JS_FreeValue(ctx, colsv);
        kv = dyna_nd_from_value(ctx, vv, DYN_ND_F64, &ndv);
        c_is_u32 = csr_u32_view(ctx, cv, &uc, &ucn, &kc);
        if (c_is_u32 == 0)
            kc = dyna_nd_from_value(ctx, cv, DYN_ND_I32, &ndc);
        p_is_u32 = csr_u32_view(ctx, pv, &up, &upn, &kp);
        if (p_is_u32 == 0)
            kp = dyna_nd_from_value(ctx, pv, DYN_ND_I32, &ndp);
        JS_FreeValue(ctx, vv); JS_FreeValue(ctx, cv); JS_FreeValue(ctx, pv);
        c_len = c_is_u32 > 0 ? ucn : (size_t)ndc.size;
        p_len = p_is_u32 > 0 ? upn : (size_t)ndp.size;
        if (c_is_u32 < 0 || p_is_u32 < 0
            || JS_IsException(kv) || JS_IsException(kc) || JS_IsException(kp)
            || ndv.ndim != 1 || (c_is_u32 == 0 && ndc.ndim != 1) || (p_is_u32 == 0 && ndp.ndim != 1)
            || (size_t)ndv.size != c_len || p_len < 1) {
            JS_FreeValue(ctx, kv); JS_FreeValue(ctx, kc); JS_FreeValue(ctx, kp);
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "mathx.linalg.%s: invalid CSR fields", fn);
            return -1;
        }
        nnz = (size_t)ndv.size;
        rows = p_len - 1u;
        out->own_val = (double*)malloc((nnz ? nnz : 1u) * sizeof(double));
        out->own_col = (uint32_t*)malloc((nnz ? nnz : 1u) * sizeof(uint32_t));
        out->own_ptr = (size_t*)malloc((rows + 1u) * sizeof(size_t));
        if (!out->own_val || !out->own_col || !out->own_ptr) {
            JS_FreeValue(ctx, kv); JS_FreeValue(ctx, kc); JS_FreeValue(ctx, kp);
            csr_hold_free(out);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        if (nnz)
            dyn_nd_to_f64(&ndv, out->own_val);
        for (i = 0; i < nnz; i++) {
            double c = c_is_u32 > 0 ? (double)uc[i] : dyn_nd_get(&ndc, (int64_t)i);
            if (!(c >= 0.0) || c >= (double)cols_i || !isfinite(c)) {
                JS_FreeValue(ctx, kv); JS_FreeValue(ctx, kc); JS_FreeValue(ctx, kp);
                csr_hold_free(out);
                JS_ThrowRangeError(ctx, "mathx.linalg.%s: CSR column index out of range", fn);
                return -1;
            }
            out->own_col[i] = (uint32_t)c;
        }
        for (i = 0; i <= rows; i++) {
            double rp = p_is_u32 > 0 ? (double)up[i] : dyn_nd_get(&ndp, (int64_t)i);
            if (!(rp >= 0.0) || rp > (double)nnz || (i > 0 && (size_t)rp < out->own_ptr[i - 1u])) {
                JS_FreeValue(ctx, kv); JS_FreeValue(ctx, kc); JS_FreeValue(ctx, kp);
                csr_hold_free(out);
                JS_ThrowRangeError(ctx, "mathx.linalg.%s: CSR rowPointers invalid", fn);
                return -1;
            }
            out->own_ptr[i] = (size_t)rp;
        }
        if (out->own_ptr[0] != 0 || out->own_ptr[rows] != nnz) {
            JS_FreeValue(ctx, kv); JS_FreeValue(ctx, kc); JS_FreeValue(ctx, kp);
            csr_hold_free(out);
            JS_ThrowRangeError(ctx, "mathx.linalg.%s: CSR rowPointers must span 0..nnz", fn);
            return -1;
        }
        JS_FreeValue(ctx, kv); JS_FreeValue(ctx, kc); JS_FreeValue(ctx, kp);
        out->view.rows = rows;
        out->view.cols = (size_t)cols_i;
        out->view.nnz = nnz;
        out->view.val = out->own_val;
        out->view.col = out->own_col;
        out->view.ptr = out->own_ptr;
    }
    return 0;
}

static JSValue la_sparse_matvec(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    csr_hold_t ch;
    JSValue kx = JS_UNDEFINED, res;
    dyn_nd_t vx;
    double *bx = NULL, *y = NULL;
    int ox = 0, rc;
    int64_t sh[1];
    (void)this_val;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "mathx.linalg.sparseMatvec(A, x): CSR A and vector x required");
    if (csr_extract(ctx, argv[0], "sparseMatvec", &ch) < 0)
        return JS_EXCEPTION;
    if (nd_require_float(ctx, argv[1], "sparseMatvec", &kx, &vx) < 0) {
        csr_hold_free(&ch);
        return JS_EXCEPTION;
    }
    if (vx.ndim != 1 || (size_t)vx.shape[0] != ch.view.cols) {
        csr_hold_free(&ch); JS_FreeValue(ctx, kx);
        return JS_ThrowRangeError(ctx, "mathx.linalg.sparseMatvec: vector length does not match CSR cols");
    }
    if (nd_extract_f64(ctx, &vx, "sparseMatvec", &bx, &ox) < 0) {
        csr_hold_free(&ch); JS_FreeValue(ctx, kx);
        return JS_EXCEPTION;
    }
    y = ch.view.rows ? (double*)malloc(ch.view.rows * sizeof(double)) : NULL;
    if (ch.view.rows && !y) {
        nd_release_f64(bx, ox); csr_hold_free(&ch); JS_FreeValue(ctx, kx);
        return JS_ThrowOutOfMemory(ctx);
    }
    sh[0] = (int64_t)ch.view.rows;
    rc = lak_csr_spmv(&ch.view, bx, y);
    nd_release_f64(bx, ox); csr_hold_free(&ch); JS_FreeValue(ctx, kx);
    if (rc != LAK_OK) {
        free(y);
        return throw_lak_err(ctx, rc, "sparseMatvec");
    }
    res = make_nd_f64(ctx, 1, sh, DYN_ND_F64, y);
    free(y);
    return res;
}

static JSValue la_sparse_matmul(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    csr_hold_t ch;
    JSValue kb = JS_UNDEFINED, res;
    dyn_nd_t vb;
    size_t bm = 0, bn = 0;
    double *bb = NULL, *c = NULL;
    int ob = 0, rc;
    int64_t sh[2];
    (void)this_val;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "mathx.linalg.sparseMatmul(A, B): CSR A and matrix B required");
    if (csr_extract(ctx, argv[0], "sparseMatmul", &ch) < 0)
        return JS_EXCEPTION;
    if (parse_mat2(ctx, argv[1], "sparseMatmul", &kb, &vb, &bm, &bn, &bb, &ob) < 0) {
        csr_hold_free(&ch);
        return JS_EXCEPTION;
    }
    if (bm != ch.view.cols) {
        nd_release_f64(bb, ob); JS_FreeValue(ctx, kb); csr_hold_free(&ch);
        return JS_ThrowRangeError(ctx, "mathx.linalg.sparseMatmul: B rows must match CSR cols");
    }
    if (la_alloc_f64(ctx, ch.view.rows, bn, 0, &c) < 0) {
        nd_release_f64(bb, ob); JS_FreeValue(ctx, kb); csr_hold_free(&ch);
        return JS_EXCEPTION;
    }
    sh[0] = (int64_t)ch.view.rows; sh[1] = (int64_t)bn;
    rc = lak_csr_spmm(&ch.view, bn, bb, c);
    nd_release_f64(bb, ob); JS_FreeValue(ctx, kb); csr_hold_free(&ch);
    if (rc != LAK_OK) {
        free(c);
        return throw_lak_err(ctx, rc, "sparseMatmul");
    }
    res = make_nd_f64(ctx, 2, sh, DYN_ND_F64, c);
    free(c);
    return res;
}

static JSValue la_sparse_solve(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int solver_kind)
{
    static const char* const cg_keys[] = { "tol", "maxIter", "preconditioner", "x0" };
    static const char* const gm_keys[] = { "tol", "maxIter", "preconditioner", "restart", "x0" };
    const char* fn = solver_kind == 0 ? "cg" : solver_kind == 1 ? "bicgstab" : "gmres";
    csr_hold_t ch;
    JSValue kb = JS_UNDEFINED, kx0 = JS_UNDEFINED, res, x_js;
    dyn_nd_t vb, vx0;
    double *bb = NULL, *x = NULL, tol = 1e-8, r_norm = 0.0;
    int ob = 0, pre = LAK_PRE_NONE, conv = 0, rc;
    int64_t max_iter = 0, restart = 30, sh[1];
    size_t iters = 0;
    (void)this_val;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "mathx.linalg.%s(A, b, opts?): A and b required", fn);
    if (argc >= 3 && !JS_IsUndefined(argv[2])) {
        const char* const* allowed = solver_kind == 2 ? gm_keys : cg_keys;
        int nallowed = solver_kind == 2 ? (int)countof(gm_keys) : (int)countof(cg_keys);
        JSValue tv, mv, pv, x0v, rv;
        if (!JS_IsObject(argv[2]) || dyn_opts_strict(ctx, argv[2], allowed, nallowed)) {
            if (!JS_HasException(ctx)) JS_ThrowTypeError(ctx, "mathx.linalg.%s: options must be an object", fn);
            return JS_EXCEPTION;
        }
        tv = JS_GetPropertyStr(ctx, argv[2], "tol");
        mv = JS_GetPropertyStr(ctx, argv[2], "maxIter");
        pv = JS_GetPropertyStr(ctx, argv[2], "preconditioner");
        x0v = JS_GetPropertyStr(ctx, argv[2], "x0");
        rv = solver_kind == 2 ? JS_GetPropertyStr(ctx, argv[2], "restart") : JS_UNDEFINED;
        if (JS_IsException(tv) || JS_IsException(mv) || JS_IsException(pv) || JS_IsException(x0v) || JS_IsException(rv)) {
            JS_FreeValue(ctx, tv); JS_FreeValue(ctx, mv); JS_FreeValue(ctx, pv); JS_FreeValue(ctx, x0v); JS_FreeValue(ctx, rv);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(tv) && (JS_ToFloat64(ctx, &tol, tv) < 0 || !isfinite(tol) || tol <= 0.0)) {
            JS_FreeValue(ctx, tv); JS_FreeValue(ctx, mv); JS_FreeValue(ctx, pv); JS_FreeValue(ctx, x0v); JS_FreeValue(ctx, rv);
            return JS_ThrowRangeError(ctx, "mathx.linalg.%s: tol must be > 0", fn);
        }
        if (!JS_IsUndefined(mv) && (JS_ToInt64(ctx, &max_iter, mv) < 0 || max_iter < 0)) {
            JS_FreeValue(ctx, tv); JS_FreeValue(ctx, mv); JS_FreeValue(ctx, pv); JS_FreeValue(ctx, x0v); JS_FreeValue(ctx, rv);
            return JS_ThrowRangeError(ctx, "mathx.linalg.%s: maxIter must be non-negative integer", fn);
        }
        if (!JS_IsUndefined(rv) && (JS_ToInt64(ctx, &restart, rv) < 0 || restart < 1)) {
            JS_FreeValue(ctx, tv); JS_FreeValue(ctx, mv); JS_FreeValue(ctx, pv); JS_FreeValue(ctx, x0v); JS_FreeValue(ctx, rv);
            return JS_ThrowRangeError(ctx, "mathx.linalg.%s: restart must be >= 1", fn);
        }
        if (!JS_IsUndefined(pv)) {
            const char* ps = JS_ToCString(ctx, pv);
            if (!ps) {
                JS_FreeValue(ctx, tv); JS_FreeValue(ctx, mv); JS_FreeValue(ctx, pv); JS_FreeValue(ctx, x0v); JS_FreeValue(ctx, rv);
                return JS_EXCEPTION;
            }
            if (strcmp(ps, "none") == 0) pre = LAK_PRE_NONE;
            else if (strcmp(ps, "jacobi") == 0) pre = LAK_PRE_JACOBI;
            else if (strcmp(ps, "ic0") == 0 && solver_kind == 0) pre = LAK_PRE_IC0;
            else if (strcmp(ps, "ilu0") == 0 && solver_kind != 0) pre = LAK_PRE_ILU0;
            else {
                JS_FreeCString(ctx, ps);
                JS_FreeValue(ctx, tv); JS_FreeValue(ctx, mv); JS_FreeValue(ctx, pv); JS_FreeValue(ctx, x0v); JS_FreeValue(ctx, rv);
                return JS_ThrowTypeError(ctx, "mathx.linalg.%s: unsupported preconditioner for %s", fn, fn);
            }
            JS_FreeCString(ctx, ps);
        }
        if (!JS_IsUndefined(x0v))
            kx0 = x0v;
        else
            JS_FreeValue(ctx, x0v);
        JS_FreeValue(ctx, tv); JS_FreeValue(ctx, mv); JS_FreeValue(ctx, pv); JS_FreeValue(ctx, rv);
    }

    if (csr_extract(ctx, argv[0], fn, &ch) < 0) {
        JS_FreeValue(ctx, kx0);
        return JS_EXCEPTION;
    }
    if (ch.view.rows != ch.view.cols) {
        csr_hold_free(&ch); JS_FreeValue(ctx, kx0);
        return JS_ThrowRangeError(ctx, "mathx.linalg.%s: sparse matrix must be square", fn);
    }
    if (nd_require_float(ctx, argv[1], fn, &kb, &vb) < 0) {
        csr_hold_free(&ch); JS_FreeValue(ctx, kx0);
        return JS_EXCEPTION;
    }
    if (vb.ndim != 1 || (size_t)vb.shape[0] != ch.view.rows) {
        nd_release_f64(bb, ob); JS_FreeValue(ctx, kb); csr_hold_free(&ch); JS_FreeValue(ctx, kx0);
        return JS_ThrowRangeError(ctx, "mathx.linalg.%s: b length must equal matrix dimension", fn);
    }
    if (nd_extract_f64(ctx, &vb, fn, &bb, &ob) < 0) {
        JS_FreeValue(ctx, kb); csr_hold_free(&ch); JS_FreeValue(ctx, kx0);
        return JS_EXCEPTION;
    }
    x = ch.view.rows ? (double*)calloc(ch.view.rows, sizeof(double)) : NULL;
    if (ch.view.rows && !x) {
        nd_release_f64(bb, ob); JS_FreeValue(ctx, kb); csr_hold_free(&ch); JS_FreeValue(ctx, kx0);
        return JS_ThrowOutOfMemory(ctx);
    }
    if (!JS_IsUndefined(kx0)) {
        JSValue keep_x0 = JS_UNDEFINED;
        if (nd_require_float(ctx, kx0, fn, &keep_x0, &vx0) < 0 || vx0.ndim != 1 || (size_t)vx0.shape[0] != ch.view.rows) {
            JS_FreeValue(ctx, keep_x0);
            free(x); nd_release_f64(bb, ob); JS_FreeValue(ctx, kb); csr_hold_free(&ch); JS_FreeValue(ctx, kx0);
            if (!JS_HasException(ctx)) JS_ThrowRangeError(ctx, "mathx.linalg.%s: x0 length mismatch", fn);
            return JS_EXCEPTION;
        }
        if (ch.view.rows)
            dyn_nd_to_f64(&vx0, x);
        JS_FreeValue(ctx, keep_x0);
        JS_FreeValue(ctx, kx0);
    }

    sh[0] = (int64_t)ch.view.rows;
    if (solver_kind == 0)
        rc = lak_csr_cg(&ch.view, bb, x, pre, tol, (size_t)max_iter, &conv, &iters, &r_norm);
    else if (solver_kind == 1)
        rc = lak_csr_bicgstab(&ch.view, bb, x, pre, tol, (size_t)max_iter, &conv, &iters, &r_norm);
    else
        rc = lak_csr_gmres(&ch.view, bb, x, pre, (size_t)restart, tol, (size_t)max_iter, &conv, &iters, &r_norm);

    nd_release_f64(bb, ob); JS_FreeValue(ctx, kb); csr_hold_free(&ch);
    if (rc != LAK_OK) {
        free(x);
        return throw_lak_err(ctx, rc, fn);
    }
    x_js = make_nd_f64(ctx, 1, sh, DYN_ND_F64, x);
    free(x);
    res = JS_NewObject(ctx);
    if (JS_IsException(res) || JS_IsException(x_js)) {
        JS_FreeValue(ctx, x_js); JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, res, "x", x_js, JS_PROP_C_W_E) < 0) { x_js = JS_UNDEFINED; goto fail_sp; }
    x_js = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, res, "converged", JS_NewBool(ctx, conv), JS_PROP_C_W_E) < 0) goto fail_sp;
    if (JS_DefinePropertyValueStr(ctx, res, "iterations", JS_NewInt64(ctx, (int64_t)iters), JS_PROP_C_W_E) < 0) goto fail_sp;
    if (JS_DefinePropertyValueStr(ctx, res, "residual", JS_NewFloat64(ctx, r_norm), JS_PROP_C_W_E) < 0) goto fail_sp;
    return res;
fail_sp:
    JS_FreeValue(ctx, x_js); JS_FreeValue(ctx, res);
    return JS_EXCEPTION;
}

// Asynchronous off-event-loop offload via dyn_fiber_start + DYN_OFFLOAD_CPU for large problems.
enum {
    LA_OFF_MATMUL = 1,
    LA_OFF_LU,
    LA_OFF_QR,
    LA_OFF_CHOL,
    LA_OFF_SOLVE,
    LA_OFF_INV,
    LA_OFF_SVD,
    LA_OFF_EIGH,
    LA_OFF_EIG,
    LA_OFF_LSTSQ,
    LA_OFF_PINV
};

typedef struct {
    int op;
    double *a, *b, *o1, *o2, *o3, *o4;
    int32_t* piv;
    size_t m, n, k, nrhs, rank;
    int flag1, flag2;
    double param;
    int rc;
    int64_t s1[2], s2[2], s3[2], s4[2];
    int nd1, nd2, nd3, nd4;
} la_off_job_t;

static void la_off_free(la_off_job_t* j)
{
    free(j->a); free(j->b);
    free(j->o1); free(j->o2); free(j->o3); free(j->o4);
    free(j->piv);
    free(j);
}

static JSValue la_off_entry(JSContext* ctx, void* arg)
{
    la_off_job_t* j = (la_off_job_t*)arg;
    JSValue res = JS_EXCEPTION;
    switch (j->op) {
    case LA_OFF_MATMUL:
        j->rc = DYN_OFFLOAD_CPU((lak_gemm_f64(j->m, j->n, j->k, 1.0, j->a, (int64_t)j->k, 1,
            j->b, (int64_t)j->n, 1, 0.0, j->o1, (int64_t)j->n, 1, 1), LAK_OK));
        break;
    case LA_OFF_LU:
        DYN_OFFLOAD_CPU(j->rc = lak_lu_f64(j->m, j->n, j->a, j->o1, j->o2, j->piv, NULL));
        break;
    case LA_OFF_QR:
        DYN_OFFLOAD_CPU(j->rc = lak_qr_f64(j->m, j->n, j->a, j->flag1, j->o1, j->o2));
        break;
    case LA_OFF_CHOL:
        DYN_OFFLOAD_CPU(j->rc = lak_cholesky_f64(j->n, j->a, j->flag1, j->o1));
        break;
    case LA_OFF_SOLVE:
        DYN_OFFLOAD_CPU(j->rc = lak_solve_lu_f64(j->n, j->nrhs, j->a, j->b, j->o1));
        break;
    case LA_OFF_INV:
        DYN_OFFLOAD_CPU(j->rc = lak_inv_f64(j->n, j->a, j->o1));
        break;
    case LA_OFF_SVD:
        DYN_OFFLOAD_CPU(j->rc = lak_svd_f64(j->m, j->n, j->a, j->flag1, j->flag2, j->o1, j->o2, j->o3));
        break;
    case LA_OFF_EIGH:
        DYN_OFFLOAD_CPU(j->rc = lak_eigh_f64(j->n, j->a, j->flag1, 1, j->o1, j->o2));
        break;
    case LA_OFF_EIG:
        DYN_OFFLOAD_CPU(j->rc = lak_eig_f64(j->n, j->a, 1, j->o1, j->o2, j->o3, j->o4));
        break;
    case LA_OFF_LSTSQ:
        DYN_OFFLOAD_CPU(j->rc = lak_lstsq_f64(j->m, j->n, j->nrhs, j->a, j->b, j->param, j->o1, j->o2, &j->rank, j->o3));
        break;
    case LA_OFF_PINV:
        DYN_OFFLOAD_CPU(j->rc = lak_pinv_f64(j->m, j->n, j->a, j->param, j->o1));
        break;
    default:
        j->rc = LAK_EINVAL;
        break;
    }

    if (j->rc != LAK_OK) {
        res = throw_lak_err(ctx, j->rc, "async");
        la_off_free(j);
        return res;
    }

    if (j->op == LA_OFF_MATMUL || j->op == LA_OFF_CHOL || j->op == LA_OFF_SOLVE || j->op == LA_OFF_INV || j->op == LA_OFF_PINV) {
        res = make_nd_f64(ctx, j->nd1, j->s1, DYN_ND_F64, j->o1);
    } else if (j->op == LA_OFF_QR && j->flag2) {
        res = make_nd_f64(ctx, j->nd2, j->s2, DYN_ND_F64, j->o2);
    } else if (j->op == LA_OFF_SVD && !j->flag2) {
        res = make_nd_f64(ctx, j->nd2, j->s2, DYN_ND_F64, j->o2);
    } else {
        JSValue obj = JS_NewObject(ctx);
        if (JS_IsException(obj)) { la_off_free(j); return JS_EXCEPTION; }
        if (j->op == LA_OFF_LU) {
            size_t i;
            double* pmat = NULL;
            void* pp = NULL;
            int64_t psh[2] = { (int64_t)j->m, (int64_t)j->m }, ivsh[1] = { (int64_t)j->m };
            if (la_alloc_f64(ctx, j->m, j->m, 1, &pmat) < 0) { JS_FreeValue(ctx, obj); la_off_free(j); return JS_EXCEPTION; }
            for (i = 0; i < j->m; i++) pmat[i * j->m + (size_t)j->piv[i]] = 1.0;
            JSValue ljs = make_nd_f64(ctx, j->nd1, j->s1, DYN_ND_F64, j->o1);
            JSValue ujs = make_nd_f64(ctx, j->nd2, j->s2, DYN_ND_F64, j->o2);
            JSValue pjs = make_nd_f64(ctx, 2, psh, DYN_ND_F64, pmat);
            JSValue pivjs = dyna_nd_new(ctx, DYN_ND_I32, 1, ivsh, &pp);
            if (!JS_IsException(pivjs) && pp && j->m) memcpy(pp, j->piv, j->m * sizeof(int32_t));
            free(pmat);
            if (JS_IsException(ljs) || JS_IsException(ujs) || JS_IsException(pjs) || JS_IsException(pivjs)
                || JS_DefinePropertyValueStr(ctx, obj, "L", ljs, JS_PROP_C_W_E) < 0
                || JS_DefinePropertyValueStr(ctx, obj, "U", ujs, JS_PROP_C_W_E) < 0
                || JS_DefinePropertyValueStr(ctx, obj, "P", pjs, JS_PROP_C_W_E) < 0
                || JS_DefinePropertyValueStr(ctx, obj, "piv", pivjs, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, obj);
                res = JS_EXCEPTION;
            } else {
                res = obj;
            }
        } else if (j->op == LA_OFF_QR) {
            JSValue qjs = make_nd_f64(ctx, j->nd1, j->s1, DYN_ND_F64, j->o1);
            JSValue rjs = make_nd_f64(ctx, j->nd2, j->s2, DYN_ND_F64, j->o2);
            if (JS_IsException(qjs) || JS_IsException(rjs)
                || JS_DefinePropertyValueStr(ctx, obj, "Q", qjs, JS_PROP_C_W_E) < 0
                || JS_DefinePropertyValueStr(ctx, obj, "R", rjs, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, obj);
                res = JS_EXCEPTION;
            } else {
                res = obj;
            }
        } else if (j->op == LA_OFF_SVD) {
            JSValue ujs = make_nd_f64(ctx, j->nd1, j->s1, DYN_ND_F64, j->o1);
            JSValue sjs = make_nd_f64(ctx, j->nd2, j->s2, DYN_ND_F64, j->o2);
            JSValue vjs = make_nd_f64(ctx, j->nd3, j->s3, DYN_ND_F64, j->o3);
            if (JS_IsException(ujs) || JS_IsException(sjs) || JS_IsException(vjs)
                || JS_DefinePropertyValueStr(ctx, obj, "U", ujs, JS_PROP_C_W_E) < 0
                || JS_DefinePropertyValueStr(ctx, obj, "S", sjs, JS_PROP_C_W_E) < 0
                || JS_DefinePropertyValueStr(ctx, obj, "Vt", vjs, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, obj);
                res = JS_EXCEPTION;
            } else {
                res = obj;
            }
        } else if (j->op == LA_OFF_EIGH) {
            JSValue v1 = make_nd_f64(ctx, j->nd1, j->s1, DYN_ND_F64, j->o1);
            JSValue v2 = make_nd_f64(ctx, j->nd2, j->s2, DYN_ND_F64, j->o2);
            if (JS_IsException(v1) || JS_IsException(v2)
                || JS_DefinePropertyValueStr(ctx, obj, "eigenvalues", v1, JS_PROP_C_W_E) < 0
                || JS_DefinePropertyValueStr(ctx, obj, "eigenvectors", v2, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, obj);
                res = JS_EXCEPTION;
            } else {
                res = obj;
            }
        } else if (j->op == LA_OFF_EIG) {
            JSValue w1 = make_nd_f64(ctx, j->nd1, j->s1, DYN_ND_F64, j->o1);
            JSValue w2 = make_nd_f64(ctx, j->nd2, j->s2, DYN_ND_F64, j->o2);
            JSValue v1 = make_nd_f64(ctx, j->nd3, j->s3, DYN_ND_F64, j->o3);
            JSValue v2 = make_nd_f64(ctx, j->nd4, j->s4, DYN_ND_F64, j->o4);
            if (JS_IsException(w1) || JS_IsException(w2) || JS_IsException(v1) || JS_IsException(v2)
                || JS_DefinePropertyValueStr(ctx, obj, "valuesReal", w1, JS_PROP_C_W_E) < 0
                || JS_DefinePropertyValueStr(ctx, obj, "valuesImag", w2, JS_PROP_C_W_E) < 0
                || JS_DefinePropertyValueStr(ctx, obj, "vectorsReal", v1, JS_PROP_C_W_E) < 0
                || JS_DefinePropertyValueStr(ctx, obj, "vectorsImag", v2, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, obj);
                res = JS_EXCEPTION;
            } else {
                res = obj;
            }
        } else if (j->op == LA_OFF_LSTSQ) {
            int64_t rsh[1] = { (int64_t)((j->m > j->n && j->rank == j->n) ? j->nrhs : 0) };
            JSValue xjs = make_nd_f64(ctx, j->nd1, j->s1, DYN_ND_F64, j->o1);
            JSValue rjs = make_nd_f64(ctx, 1, rsh, DYN_ND_F64, j->o2);
            JSValue sjs = make_nd_f64(ctx, j->nd3, j->s3, DYN_ND_F64, j->o3);
            if (JS_IsException(xjs) || JS_IsException(rjs) || JS_IsException(sjs)
                || JS_DefinePropertyValueStr(ctx, obj, "x", xjs, JS_PROP_C_W_E) < 0
                || JS_DefinePropertyValueStr(ctx, obj, "residuals", rjs, JS_PROP_C_W_E) < 0
                || JS_DefinePropertyValueStr(ctx, obj, "rank", JS_NewInt64(ctx, (int64_t)j->rank), JS_PROP_C_W_E) < 0
                || JS_DefinePropertyValueStr(ctx, obj, "s", sjs, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, obj);
                res = JS_EXCEPTION;
            } else {
                res = obj;
            }
        }
    }
    la_off_free(j);
    return res;
}

static int snapshot_mat2(JSContext* ctx, JSValueConst arg, const char* fn, size_t* m, size_t* n, double** out)
{
    JSValue keep = JS_UNDEFINED;
    dyn_nd_t v;
    if (nd_require_float(ctx, arg, fn, &keep, &v) < 0)
        return -1;
    if (v.ndim != 2) {
        JS_FreeValue(ctx, keep);
        JS_ThrowRangeError(ctx, "mathx.linalg.async.%s: matrix must be 2-D", fn);
        return -1;
    }
    *m = (size_t)v.shape[0];
    *n = (size_t)v.shape[1];
    if (la_alloc_f64(ctx, *m, *n, 0, out) < 0) {
        JS_FreeValue(ctx, keep);
        return -1;
    }
    if (*m && *n)
        dyn_nd_to_f64(&v, *out);
    JS_FreeValue(ctx, keep);
    return 0;
}

static JSValue la_offload(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int op)
{
    la_off_job_t* j;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "mathx.linalg.async: array argument is required");
    j = (la_off_job_t*)calloc(1, sizeof *j);
    if (!j)
        return JS_ThrowOutOfMemory(ctx);
    j->op = op;
    j->param = -1.0;

    if (op == LA_OFF_MATMUL) {
        if (argc < 2) { la_off_free(j); return JS_ThrowTypeError(ctx, "mathx.linalg.async.matmul(a, b): two matrices required"); }
        if (snapshot_mat2(ctx, argv[0], "matmul", &j->m, &j->k, &j->a) < 0
            || snapshot_mat2(ctx, argv[1], "matmul", &j->nrhs, &j->n, &j->b) < 0) {
            la_off_free(j);
            return JS_EXCEPTION;
        }
        if (j->k != j->nrhs) {
            la_off_free(j);
            return JS_ThrowRangeError(ctx, "mathx.linalg.async.matmul: inner dimensions mismatch");
        }
        if (la_alloc_f64(ctx, j->m, j->n, 0, &j->o1) < 0) { la_off_free(j); return JS_EXCEPTION; }
        j->nd1 = 2; j->s1[0] = (int64_t)j->m; j->s1[1] = (int64_t)j->n;
    } else if (op == LA_OFF_SOLVE || op == LA_OFF_LSTSQ) {
        JSValue kb = JS_UNDEFINED;
        dyn_nd_t vb;
        int is_1d;
        if (argc < 2) { la_off_free(j); return JS_ThrowTypeError(ctx, "mathx.linalg.async: two arrays required"); }
        if (snapshot_mat2(ctx, argv[0], op == LA_OFF_SOLVE ? "solve" : "lstsq", &j->m, &j->n, &j->a) < 0) {
            la_off_free(j);
            return JS_EXCEPTION;
        }
        if (op == LA_OFF_SOLVE && j->m != j->n) {
            la_off_free(j);
            return JS_ThrowRangeError(ctx, "mathx.linalg.async.solve: matrix must be square");
        }
        if (nd_require_float(ctx, argv[1], op == LA_OFF_SOLVE ? "solve" : "lstsq", &kb, &vb) < 0) {
            la_off_free(j);
            return JS_EXCEPTION;
        }
        is_1d = (vb.ndim == 1);
        if ((vb.ndim != 1 && vb.ndim != 2) || (size_t)vb.shape[0] != j->m) {
            JS_FreeValue(ctx, kb); la_off_free(j);
            return JS_ThrowRangeError(ctx, "mathx.linalg.async: b dimension mismatch");
        }
        j->nrhs = is_1d ? 1u : (size_t)vb.shape[1];
        if (la_alloc_f64(ctx, j->m, j->nrhs, 0, &j->b) < 0) { JS_FreeValue(ctx, kb); la_off_free(j); return JS_EXCEPTION; }
        if (j->m && j->nrhs) dyn_nd_to_f64(&vb, j->b);
        JS_FreeValue(ctx, kb);
        if (la_alloc_f64(ctx, j->n, j->nrhs, 0, &j->o1) < 0) { la_off_free(j); return JS_EXCEPTION; }
        j->nd1 = is_1d ? 1 : 2; j->s1[0] = (int64_t)j->n; j->s1[1] = (int64_t)j->nrhs;
        if (op == LA_OFF_LSTSQ) {
            size_t k = j->m < j->n ? j->m : j->n;
            j->o2 = (j->m > j->n && j->nrhs) ? (double*)calloc(j->nrhs, sizeof(double)) : NULL;
            j->o3 = k ? (double*)malloc(k * sizeof(double)) : NULL;
            j->nd3 = 1; j->s3[0] = (int64_t)k;
            if ((j->m > j->n && j->nrhs && !j->o2) || (k && !j->o3)) { la_off_free(j); return JS_ThrowOutOfMemory(ctx); }
        }
    } else {
        size_t k;
        if (snapshot_mat2(ctx, argv[0], "async", &j->m, &j->n, &j->a) < 0) {
            la_off_free(j);
            return JS_EXCEPTION;
        }
        if ((op == LA_OFF_CHOL || op == LA_OFF_INV || op == LA_OFF_EIGH || op == LA_OFF_EIG) && j->m != j->n) {
            la_off_free(j);
            return JS_ThrowRangeError(ctx, "mathx.linalg.async: matrix must be square");
        }
        k = j->m < j->n ? j->m : j->n;
        if (op == LA_OFF_LU) {
            j->piv = j->m ? (int32_t*)malloc(j->m * sizeof(int32_t)) : NULL;
            j->nd1 = 2; j->s1[0] = (int64_t)j->m; j->s1[1] = (int64_t)k;
            j->nd2 = 2; j->s2[0] = (int64_t)k; j->s2[1] = (int64_t)j->n;
            if (la_alloc_f64(ctx, j->m, k, 0, &j->o1) < 0 || la_alloc_f64(ctx, k, j->n, 0, &j->o2) < 0
                || (j->m && !j->piv)) {
                la_off_free(j);
                if (!JS_HasException(ctx)) JS_ThrowOutOfMemory(ctx);
                return JS_EXCEPTION;
            }
        } else if (op == LA_OFF_QR) {
            j->nd1 = 2; j->s1[0] = (int64_t)j->m; j->s1[1] = (int64_t)k;
            j->nd2 = 2; j->s2[0] = (int64_t)k; j->s2[1] = (int64_t)j->n;
            if (la_alloc_f64(ctx, j->m, k, 0, &j->o1) < 0 || la_alloc_f64(ctx, k, j->n, 0, &j->o2) < 0) {
                la_off_free(j);
                return JS_EXCEPTION;
            }
        } else if (op == LA_OFF_CHOL || op == LA_OFF_INV || op == LA_OFF_PINV) {
            if (op == LA_OFF_PINV) j->param = 1e-15;
            j->nd1 = 2; j->s1[0] = (int64_t)(op == LA_OFF_PINV ? j->n : j->m); j->s1[1] = (int64_t)(op == LA_OFF_PINV ? j->m : j->n);
            if (la_alloc_f64(ctx, j->m, j->n, 0, &j->o1) < 0) { la_off_free(j); return JS_EXCEPTION; }
        } else if (op == LA_OFF_SVD) {
            j->flag1 = 1; j->flag2 = 1;
            j->o2 = k ? (double*)malloc(k * sizeof(double)) : NULL;
            j->nd1 = 2; j->s1[0] = (int64_t)j->m; j->s1[1] = (int64_t)j->m;
            j->nd2 = 1; j->s2[0] = (int64_t)k;
            j->nd3 = 2; j->s3[0] = (int64_t)j->n; j->s3[1] = (int64_t)j->n;
            if (la_alloc_f64(ctx, j->m, j->m, 0, &j->o1) < 0 || (k && !j->o2) || la_alloc_f64(ctx, j->n, j->n, 0, &j->o3) < 0) {
                la_off_free(j);
                if (!JS_HasException(ctx)) JS_ThrowOutOfMemory(ctx);
                return JS_EXCEPTION;
            }
        } else if (op == LA_OFF_EIGH) {
            j->o1 = j->n ? (double*)malloc(j->n * sizeof(double)) : NULL;
            j->nd1 = 1; j->s1[0] = (int64_t)j->n;
            j->nd2 = 2; j->s2[0] = (int64_t)j->n; j->s2[1] = (int64_t)j->n;
            if ((j->n && !j->o1) || la_alloc_f64(ctx, j->n, j->n, 0, &j->o2) < 0) {
                la_off_free(j);
                if (!JS_HasException(ctx)) JS_ThrowOutOfMemory(ctx);
                return JS_EXCEPTION;
            }
        } else if (op == LA_OFF_EIG) {
            j->o1 = j->n ? (double*)malloc(j->n * sizeof(double)) : NULL;
            j->o2 = j->n ? (double*)malloc(j->n * sizeof(double)) : NULL;
            j->nd1 = 1; j->s1[0] = (int64_t)j->n;
            j->nd2 = 1; j->s2[0] = (int64_t)j->n;
            j->nd3 = 2; j->s3[0] = (int64_t)j->n; j->s3[1] = (int64_t)j->n;
            j->nd4 = 2; j->s4[0] = (int64_t)j->n; j->s4[1] = (int64_t)j->n;
            if ((j->n && (!j->o1 || !j->o2))
                || la_alloc_f64(ctx, j->n, j->n, 0, &j->o3) < 0
                || la_alloc_f64(ctx, j->n, j->n, 0, &j->o4) < 0) {
                la_off_free(j);
                if (!JS_HasException(ctx)) JS_ThrowOutOfMemory(ctx);
                return JS_EXCEPTION;
            }
        }
    }
    {
        JSValue p = dyn_fiber_start(ctx, la_off_entry, j);
        if (JS_IsException(p))
            la_off_free(j);
        return p;
    }
}

static const JSCFunctionListEntry la_funcs[] = {
    JS_CFUNC_DEF("matmul", 2, la_matmul),
    JS_CFUNC_DEF("dot", 2, la_dot),
    JS_CFUNC_DEF("outer", 2, la_outer),
    JS_CFUNC_DEF("norm", 1, la_norm),
    JS_CFUNC_DEF("lu", 1, la_lu),
    JS_CFUNC_DEF("qr", 1, la_qr),
    JS_CFUNC_DEF("cholesky", 1, la_cholesky),
    JS_CFUNC_DEF("solve", 2, la_solve),
    JS_CFUNC_DEF("solveTriangular", 2, la_solve_tri),
    JS_CFUNC_DEF("inv", 1, la_inv),
    JS_CFUNC_MAGIC_DEF("det", 1, la_det_slogdet, 0),
    JS_CFUNC_MAGIC_DEF("slogdet", 1, la_det_slogdet, 1),
    JS_CFUNC_DEF("svd", 1, la_svd),
    JS_CFUNC_MAGIC_DEF("eigh", 1, la_eigh, 1),
    JS_CFUNC_MAGIC_DEF("eigvalsh", 1, la_eigh, 0),
    JS_CFUNC_MAGIC_DEF("eig", 1, la_eig, 1),
    JS_CFUNC_MAGIC_DEF("eigvals", 1, la_eig, 0),
    JS_CFUNC_DEF("lstsq", 2, la_lstsq),
    JS_CFUNC_DEF("pinv", 1, la_pinv),
    JS_CFUNC_DEF("matrixRank", 1, la_matrix_rank),
    JS_CFUNC_DEF("cond", 1, la_cond),
    JS_CFUNC_DEF("trace", 1, la_trace),
    JS_CFUNC_DEF("sparseMatvec", 2, la_sparse_matvec),
    JS_CFUNC_DEF("sparseMatmul", 2, la_sparse_matmul),
    JS_CFUNC_MAGIC_DEF("cg", 2, la_sparse_solve, 0),
    JS_CFUNC_MAGIC_DEF("bicgstab", 2, la_sparse_solve, 1),
    JS_CFUNC_MAGIC_DEF("gmres", 2, la_sparse_solve, 2),
};

static const JSCFunctionListEntry la_async_funcs[] = {
    JS_CFUNC_MAGIC_DEF("matmul", 2, la_offload, LA_OFF_MATMUL),
    JS_CFUNC_MAGIC_DEF("lu", 1, la_offload, LA_OFF_LU),
    JS_CFUNC_MAGIC_DEF("qr", 1, la_offload, LA_OFF_QR),
    JS_CFUNC_MAGIC_DEF("cholesky", 1, la_offload, LA_OFF_CHOL),
    JS_CFUNC_MAGIC_DEF("solve", 2, la_offload, LA_OFF_SOLVE),
    JS_CFUNC_MAGIC_DEF("inv", 1, la_offload, LA_OFF_INV),
    JS_CFUNC_MAGIC_DEF("svd", 1, la_offload, LA_OFF_SVD),
    JS_CFUNC_MAGIC_DEF("eigh", 1, la_offload, LA_OFF_EIGH),
    JS_CFUNC_MAGIC_DEF("eig", 1, la_offload, LA_OFF_EIG),
    JS_CFUNC_MAGIC_DEF("lstsq", 2, la_offload, LA_OFF_LSTSQ),
    JS_CFUNC_MAGIC_DEF("pinv", 1, la_offload, LA_OFF_PINV),
};

int dyn_mathx_linalg_register(JSContext* ctx, JSValue linalg)
{
    JSValue async_obj;
    if (JS_SetPropertyFunctionList(ctx, linalg, la_funcs, countof(la_funcs)) < 0)
        return -1;
    async_obj = JS_NewObject(ctx);
    if (JS_IsException(async_obj))
        return -1;
    if (JS_SetPropertyFunctionList(ctx, async_obj, la_async_funcs, countof(la_async_funcs)) < 0) {
        JS_FreeValue(ctx, async_obj);
        return -1;
    }
    if (JS_DefinePropertyValueStr(ctx, linalg, "async", async_obj, JS_PROP_C_W_E) < 0)
        return -1;
    return 0;
}

#endif
