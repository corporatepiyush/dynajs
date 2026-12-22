#include "mmapds-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

#include "core/mmapds/mds-flat.h"

MDS_DEFINE_STORE_OPS_NOCOMPACT(mds_flt_ops, flt);
static int mds_fw_val_open(void* st) { return mds_fenwick_validate_open((flt_store_t*)st); }
static int mds_seg_val_open(void* st) { return mds_segtree_validate_open((flt_store_t*)st); }
static int mds_uf_val_open(void* st) { return mds_uf_validate_open((flt_store_t*)st); }

#include <math.h>
#include <stdlib.h>

static JSClassID mds_fw_cid;
static JSClassID mds_seg_cid;
static JSClassID mds_uf_cid;

#define MDS_FL_GET(var, ctx, tv, cid, w, who) MDS_GET_OBJ(var, ctx, tv, cid, w, who)

static JSValue mds_fl_open_common(JSContext* ctx, int argc, JSValueConst* argv,
    mds_kind_t kind, JSClassID cid, mds_validate_store_fn val_fn, const char* who)
{
    return mds_js_open_common(ctx, argc, argv, kind, cid, &mds_flt_ops, mds_flt_ops_open_st, val_fn, who);
}

static JSValue mds_fl_wrap_f64_ta(JSContext* ctx, const double* src, size_t n)
{
    return mds_js_copy_ta(ctx, src, n * sizeof(double), "Float64Array");
}

static JSValue mds_fl_wrap_u32_ta(JSContext* ctx, const uint32_t* src, size_t n)
{
    return mds_js_copy_ta(ctx, src, n * sizeof(uint32_t), "Uint32Array");
}

static int mds_fl_u32_idx(JSContext* ctx, JSValueConst v, uint32_t max_excl, uint32_t* out, const char* who)
{
    double d = 0.0;
    if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) < 0 || !isfinite(d) || d != floor(d)
        || d < 0.0 || d >= (double)max_excl) {
        JS_ThrowRangeError(ctx, "%s: index out of range", who);
        return -1;
    }
    *out = (uint32_t)d;
    return 0;
}

// ==================== Fenwick ====================

static JSValue mds_fw_ctor(JSContext* ctx, JSValueConst nt, int argc, JSValueConst* argv)
{
    if (JS_IsUndefined(nt))
        return JS_ThrowTypeError(ctx, "Fenwick requires 'new'");
    if (argc != 1 || mds_js_is_plain_opts(ctx, argv[0]) <= 0)
        return JS_HasException(ctx) ? JS_EXCEPTION
                                    : JS_ThrowTypeError(ctx, "Fenwick: options object with size or values is required");
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "Fenwick") < 0)
        return JS_EXCEPTION;

    JSValue vv = mds_js_get_own_prop(ctx, argv[0], "values");
    if (JS_IsException(vv)) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }
    double* vals = NULL;
    size_t n = 0u;
    if (!JS_IsUndefined(vv)) {
        int erc = mds_js_extract_f64_array(ctx, vv, &vals, &n, "Fenwick");
        JS_FreeValue(ctx, vv);
        if (erc < 0) {
            mds_js_release_opts(ctx, ph, pv);
            return JS_EXCEPTION;
        }
        if (n > (1u << 26)) {
            free(vals);
            mds_js_release_opts(ctx, ph, pv);
            return JS_ThrowRangeError(ctx, "Fenwick: length exceeds 2^26");
        }
    } else {
        JS_FreeValue(ctx, vv);
        JSValue sv = mds_js_get_own_prop(ctx, argv[0], "size");
        if (JS_IsException(sv)) {
            mds_js_release_opts(ctx, ph, pv);
            return JS_EXCEPTION;
        }
        double dn = 0.0;
        if (!JS_IsNumber(sv) || JS_ToFloat64(ctx, &dn, sv) < 0 || !isfinite(dn) || dn != floor(dn)
            || dn < 0.0 || dn > (double)(1u << 26)) {
            JS_FreeValue(ctx, sv);
            mds_js_release_opts(ctx, ph, pv);
            return JS_ThrowRangeError(ctx, "Fenwick: size must be an integer in [0, 2^26]");
        }
        JS_FreeValue(ctx, sv);
        n = (size_t)dn;
    }

    flt_store_t* st = NULL;
    int rc = mds_flt_ops_create_st(MDS_KIND_FENWICK, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK) {
        free(vals);
        return mds_js_throw(ctx, rc, "Fenwick");
    }
    rc = mds_fenwick_init(st, (uint32_t)n, vals);
    free(vals);
    if (rc != MDS_OK) {
        (void)flt_store_close(st);
        return mds_js_throw(ctx, rc, "Fenwick");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)flt_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_flt_ops;
    obj->kind = MDS_KIND_FENWICK;
    return dyn_res_wrap(ctx, nt, mds_fw_cid, obj, mds_js_common_dispose);
}

static JSValue mds_fw_from(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    if (argc != 1 || mds_js_is_plain_opts(ctx, argv[0]) <= 0)
        return JS_HasException(ctx) ? JS_EXCEPTION
                                    : JS_ThrowTypeError(ctx, "Fenwick.from: options object with values is required");
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "Fenwick.from") < 0)
        return JS_EXCEPTION;
    JSValue vv = mds_js_get_own_prop(ctx, argv[0], "values");
    if (JS_IsException(vv)) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }
    if (JS_IsUndefined(vv)) {
        JS_FreeValue(ctx, vv);
        mds_js_release_opts(ctx, ph, pv);
        return JS_ThrowTypeError(ctx, "Fenwick.from: options.values is required");
    }
    double* vals = NULL;
    size_t n = 0;
    int erc = mds_js_extract_f64_array(ctx, vv, &vals, &n, "Fenwick.from");
    JS_FreeValue(ctx, vv);
    if (erc < 0) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }
    if (n > (1u << 26)) {
        free(vals);
        mds_js_release_opts(ctx, ph, pv);
        return JS_ThrowRangeError(ctx, "Fenwick.from: length exceeds 2^26");
    }

    flt_store_t* st = NULL;
    int rc = mds_flt_ops_create_st(MDS_KIND_FENWICK, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK) {
        free(vals);
        return mds_js_throw(ctx, rc, "Fenwick.from");
    }
    rc = mds_fenwick_init(st, (uint32_t)n, vals);
    free(vals);
    if (rc != MDS_OK) {
        (void)flt_store_close(st);
        return mds_js_throw(ctx, rc, "Fenwick.from");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)flt_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_flt_ops;
    obj->kind = MDS_KIND_FENWICK;
    return dyn_res_wrap(ctx, JS_UNDEFINED, mds_fw_cid, obj, mds_js_common_dispose);
}

static JSValue mds_fw_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_fl_open_common(ctx, argc, argv, MDS_KIND_FENWICK, mds_fw_cid, mds_fw_val_open, "Fenwick.open");
}

static JSValue mds_fw_size_js(JSContext* ctx, JSValueConst tv)
{
    MDS_FL_GET(obj, ctx, tv, mds_fw_cid, 0, "Fenwick.size");
    if (!obj)
        return JS_EXCEPTION;
    const mds_fenwick_smeta_t* sm = (const mds_fenwick_smeta_t*)flt_store_smeta_const(obj->st);
    return JS_NewInt64(ctx, (int64_t)sm->n);
}

static JSValue mds_fw_update_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_FL_GET(obj, ctx, tv, mds_fw_cid, 1, "Fenwick.update");
    if (!obj)
        return JS_EXCEPTION;
    const mds_fenwick_smeta_t* sm = (const mds_fenwick_smeta_t*)flt_store_smeta_const(obj->st);
    uint32_t idx = 0;
    double delta = 0.0;
    if (argc < 2 || mds_fl_u32_idx(ctx, argv[0], sm->n, &idx, "Fenwick.update") < 0
        || !JS_IsNumber(argv[1]) || JS_ToFloat64(ctx, &delta, argv[1]) < 0)
        return JS_HasException(ctx) ? JS_EXCEPTION : JS_ThrowTypeError(ctx, "Fenwick.update: delta must be a number");
    int rc = mds_fenwick_update(obj->st, idx, delta);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Fenwick.update");
    return JS_DupValue(ctx, tv);
}

static JSValue mds_fw_get_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_FL_GET(obj, ctx, tv, mds_fw_cid, 0, "Fenwick.get");
    if (!obj)
        return JS_EXCEPTION;
    const mds_fenwick_smeta_t* sm = (const mds_fenwick_smeta_t*)flt_store_smeta_const(obj->st);
    uint32_t idx = 0;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Fenwick.get: index required");
    if (mds_fl_u32_idx(ctx, argv[0], sm->n, &idx, "Fenwick.get") < 0)
        return JS_EXCEPTION;
    double out = 0.0;
    int rc = mds_fenwick_get(obj->st, idx, &out);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Fenwick.get");
    return JS_NewFloat64(ctx, out);
}

static JSValue mds_fw_psum_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_FL_GET(obj, ctx, tv, mds_fw_cid, 0, "Fenwick.prefixSum");
    if (!obj)
        return JS_EXCEPTION;
    const mds_fenwick_smeta_t* sm = (const mds_fenwick_smeta_t*)flt_store_smeta_const(obj->st);
    uint32_t idx = 0;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Fenwick.prefixSum: index required");
    if (mds_fl_u32_idx(ctx, argv[0], sm->n, &idx, "Fenwick.prefixSum") < 0)
        return JS_EXCEPTION;
    double out = 0.0;
    int rc = mds_fenwick_prefix_sum(obj->st, idx, &out);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Fenwick.prefixSum");
    return JS_NewFloat64(ctx, out);
}

static JSValue mds_fw_rquery_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_FL_GET(obj, ctx, tv, mds_fw_cid, 0, "Fenwick.rangeQuery");
    if (!obj)
        return JS_EXCEPTION;
    const mds_fenwick_smeta_t* sm = (const mds_fenwick_smeta_t*)flt_store_smeta_const(obj->st);
    uint32_t lo = 0, hi = 0;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "Fenwick.rangeQuery: lo and hi required");
    if (mds_fl_u32_idx(ctx, argv[0], sm->n, &lo, "Fenwick.rangeQuery") < 0
        || mds_fl_u32_idx(ctx, argv[1], sm->n, &hi, "Fenwick.rangeQuery") < 0)
        return JS_EXCEPTION;
    double out = 0.0;
    int rc = mds_fenwick_range_query(obj->st, lo, hi, &out);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Fenwick.rangeQuery");
    return JS_NewFloat64(ctx, out);
}

static JSValue mds_fw_bound_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    const char* who = magic ? "Fenwick.upperBound" : "Fenwick.lowerBound";
    MDS_FL_GET(obj, ctx, tv, mds_fw_cid, 0, who);
    if (!obj)
        return JS_EXCEPTION;
    double target = 0.0;
    if (argc < 1 || !JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &target, argv[0]) < 0 || isnan(target))
        return JS_ThrowRangeError(ctx, "%s: target must be a non-NaN number", who);
    uint32_t pos = 0;
    int rc = mds_fenwick_lower_bound(obj->st, target, magic, &pos);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, who);
    return JS_NewInt64(ctx, (int64_t)pos);
}

static JSValue mds_fw_clear_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_FL_GET(obj, ctx, tv, mds_fw_cid, 1, "Fenwick.clear");
    if (!obj)
        return JS_EXCEPTION;
    int rc = mds_fenwick_clear(obj->st);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Fenwick.clear");
    return JS_UNDEFINED;
}

typedef struct {
    uint32_t* a;
    uint32_t* b;
    double* d;
    double* out;
    size_t n;
    int mode;
    int pad0;
} mds_fw_job_t;

static void mds_fw_job_work(mds_async_job_t* j)
{
    mds_fw_job_t* x = (mds_fw_job_t*)j->udata;
    for (size_t i = 0; i < x->n; i++) {
        int rc = MDS_OK;
        if (x->mode == 0)
            rc = mds_fenwick_update(j->obj->st, x->a[i], x->d[i]);
        else if (x->mode == 1)
            rc = mds_fenwick_prefix_sum(j->obj->st, x->a[i], &x->out[i]);
        else
            rc = mds_fenwick_range_query(j->obj->st, x->a[i], x->b[i], &x->out[i]);
        if (rc != MDS_OK) {
            j->err = rc;
            return;
        }
    }
    j->err = MDS_OK;
}

static JSValue mds_fw_job_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_fw_job_t* x = (mds_fw_job_t*)j->udata;
    return mds_fl_wrap_f64_ta(ctx, x->out, x->n);
}

static void mds_fw_job_cleanup(mds_async_job_t* j)
{
    mds_fw_job_t* x = (mds_fw_job_t*)j->udata;
    if (!x)
        return;
    free(x->a);
    free(x->b);
    free(x->d);
    free(x->out);
    free(x);
    j->udata = NULL;
}

static JSValue mds_fw_many_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    const char* who = (magic == 0) ? "Fenwick.updateMany"
        : ((magic == 1) ? "Fenwick.prefixSumMany" : "Fenwick.rangeQueryMany");
    MDS_FL_GET(obj, ctx, tv, mds_fw_cid, magic == 0, who);
    if (!obj)
        return JS_EXCEPTION;
    uint32_t max_n = ((const mds_fenwick_smeta_t*)flt_store_smeta_const(obj->st))->n;
    if (argc < (magic == 1 ? 1 : 2))
        return JS_ThrowTypeError(ctx, "%s: missing arguments", who);

    mds_fw_job_t* x = (mds_fw_job_t*)calloc(1, sizeof(*x));
    if (!x)
        return JS_ThrowOutOfMemory(ctx);
    x->mode = magic;
    if (mds_js_extract_u32_array(ctx, argv[0], &x->a, &x->n, max_n, who) < 0) {
        free(x);
        return JS_EXCEPTION;
    }
    if (magic == 0) {
        size_t dn = 0;
        if (mds_js_extract_f64_array(ctx, argv[1], &x->d, &dn, who) < 0 || dn != x->n) {
            if (!JS_HasException(ctx))
                JS_ThrowRangeError(ctx, "%s: length mismatch", who);
            free(x->a);
            free(x->d);
            free(x);
            return JS_EXCEPTION;
        }
    } else if (magic == 2) {
        size_t bn = 0;
        if (mds_js_extract_u32_array(ctx, argv[1], &x->b, &bn, max_n, who) < 0 || bn != x->n) {
            if (!JS_HasException(ctx))
                JS_ThrowRangeError(ctx, "%s: length mismatch", who);
            free(x->a);
            free(x->b);
            free(x);
            return JS_EXCEPTION;
        }
    }
    if (magic != 0 && x->n > 0) {
        x->out = (double*)calloc(x->n, sizeof(double));
        if (!x->out) {
            free(x->a);
            free(x->b);
            free(x);
            return JS_ThrowOutOfMemory(ctx);
        }
    }
    return mds_js_submit_job(ctx, tv, mds_fw_cid, magic == 0,
        mds_fw_job_work, magic == 0 ? NULL : mds_fw_job_finish, mds_fw_job_cleanup, x, who);
}

static JSValue mds_fw_persist(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_fw_cid, "Fenwick.persist");
}
static JSValue mds_fw_verify(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_fw_cid, "Fenwick.verify");
}
static JSValue mds_fw_evict(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_fw_cid, "Fenwick.evictCold");
}
static JSValue mds_fw_stats(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_fw_cid, "Fenwick.mmapStats");
}

static const JSCFunctionListEntry mds_fw_proto[] = {
    JS_CGETSET_DEF("size", mds_fw_size_js, NULL),
    JS_CFUNC_DEF("update", 2, mds_fw_update_js),
    JS_CFUNC_DEF("get", 1, mds_fw_get_js),
    JS_CFUNC_DEF("prefixSum", 1, mds_fw_psum_js),
    JS_CFUNC_DEF("rangeQuery", 2, mds_fw_rquery_js),
    JS_CFUNC_MAGIC_DEF("lowerBound", 1, mds_fw_bound_js, 0),
    JS_CFUNC_MAGIC_DEF("upperBound", 1, mds_fw_bound_js, 1),
    JS_CFUNC_MAGIC_DEF("updateMany", 2, mds_fw_many_js, 0),
    JS_CFUNC_MAGIC_DEF("prefixSumMany", 1, mds_fw_many_js, 1),
    JS_CFUNC_MAGIC_DEF("rangeQueryMany", 2, mds_fw_many_js, 2),
    JS_CFUNC_DEF("clear", 0, mds_fw_clear_js),
    JS_CFUNC_DEF("persist", 1, mds_fw_persist),
    JS_CFUNC_DEF("verify", 0, mds_fw_verify),
    JS_CFUNC_DEF("evictCold", 0, mds_fw_evict),
    JS_CFUNC_DEF("mmapStats", 0, mds_fw_stats),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "MmapFenwick", JS_PROP_CONFIGURABLE),
};
static const JSCFunctionListEntry mds_fw_static[] = {
    JS_CFUNC_DEF("from", 1, mds_fw_from),
    JS_CFUNC_DEF("open", 1, mds_fw_open),
};
static JSClassDef mds_fw_class = { "Fenwick", .finalizer = dyn_res_finalizer };

// ==================== SegTree ====================

static int mds_parse_seg_op(JSContext* ctx, JSValueConst v, mds_seg_op_t* out, const char* who)
{
    if (JS_IsUndefined(v)) {
        *out = MDS_SEG_SUM;
        return 0;
    }
    const char* s = dyn_arg_cstr_nonul(ctx, v, who, "op");
    if (!s)
        return -1;
    int rc = 0;
    if (strcmp(s, "sum") == 0)
        *out = MDS_SEG_SUM;
    else if (strcmp(s, "min") == 0)
        *out = MDS_SEG_MIN;
    else if (strcmp(s, "max") == 0)
        *out = MDS_SEG_MAX;
    else {
        JS_ThrowTypeError(ctx, "%s: op must be 'sum', 'min', or 'max'", who);
        rc = -1;
    }
    JS_FreeCString(ctx, s);
    return rc;
}

static JSValue mds_seg_ctor(JSContext* ctx, JSValueConst nt, int argc, JSValueConst* argv)
{
    if (JS_IsUndefined(nt))
        return JS_ThrowTypeError(ctx, "SegTree requires 'new'");
    if (argc != 1 || mds_js_is_plain_opts(ctx, argv[0]) <= 0)
        return JS_HasException(ctx) ? JS_EXCEPTION
                                    : JS_ThrowTypeError(ctx, "SegTree: options object with size or values is required");
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "SegTree") < 0)
        return JS_EXCEPTION;

    mds_seg_op_t op = MDS_SEG_SUM;
    JSValue ov = mds_js_get_own_prop(ctx, argv[0], "op");
    if (JS_IsException(ov)) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }
    if (!JS_IsUndefined(ov)) {
        int orc = mds_parse_seg_op(ctx, ov, &op, "SegTree");
        JS_FreeValue(ctx, ov);
        if (orc < 0) {
            mds_js_release_opts(ctx, ph, pv);
            return JS_EXCEPTION;
        }
    } else {
        JS_FreeValue(ctx, ov);
    }

    JSValue vv = mds_js_get_own_prop(ctx, argv[0], "values");
    if (JS_IsException(vv)) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }
    double* vals = NULL;
    size_t n = 0u;
    if (!JS_IsUndefined(vv)) {
        int erc = mds_js_extract_f64_array(ctx, vv, &vals, &n, "SegTree");
        JS_FreeValue(ctx, vv);
        if (erc < 0) {
            mds_js_release_opts(ctx, ph, pv);
            return JS_EXCEPTION;
        }
        if (n == 0u || n > (1u << 26)) {
            free(vals);
            mds_js_release_opts(ctx, ph, pv);
            return JS_ThrowRangeError(ctx, "SegTree: values length must be in [1, 2^26]");
        }
    } else {
        JS_FreeValue(ctx, vv);
        JSValue sv = mds_js_get_own_prop(ctx, argv[0], "size");
        if (JS_IsException(sv)) {
            mds_js_release_opts(ctx, ph, pv);
            return JS_EXCEPTION;
        }
        double dn = 0.0;
        if (!JS_IsNumber(sv) || JS_ToFloat64(ctx, &dn, sv) < 0 || !isfinite(dn) || dn != floor(dn)
            || dn < 1.0 || dn > (double)(1u << 26)) {
            JS_FreeValue(ctx, sv);
            mds_js_release_opts(ctx, ph, pv);
            return JS_ThrowRangeError(ctx, "SegTree: size must be an integer in [1, 2^26]");
        }
        JS_FreeValue(ctx, sv);
        n = (size_t)dn;
    }

    flt_store_t* st = NULL;
    int rc = mds_flt_ops_create_st(MDS_KIND_SEGTREE, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK) {
        free(vals);
        return mds_js_throw(ctx, rc, "SegTree");
    }
    rc = mds_segtree_init(st, (uint32_t)n, op, vals);
    free(vals);
    if (rc != MDS_OK) {
        (void)flt_store_close(st);
        return mds_js_throw(ctx, rc, "SegTree");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)flt_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_flt_ops;
    obj->kind = MDS_KIND_SEGTREE;
    return dyn_res_wrap(ctx, nt, mds_seg_cid, obj, mds_js_common_dispose);
}

static JSValue mds_seg_from(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    if (argc != 1 || mds_js_is_plain_opts(ctx, argv[0]) <= 0)
        return JS_HasException(ctx) ? JS_EXCEPTION
                                    : JS_ThrowTypeError(ctx, "SegTree.from: options object with values is required");
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "SegTree.from") < 0)
        return JS_EXCEPTION;
    mds_seg_op_t op = MDS_SEG_SUM;
    JSValue ov = mds_js_get_own_prop(ctx, argv[0], "op");
    if (JS_IsException(ov)) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }
    if (!JS_IsUndefined(ov)) {
        int orc = mds_parse_seg_op(ctx, ov, &op, "SegTree.from");
        JS_FreeValue(ctx, ov);
        if (orc < 0) {
            mds_js_release_opts(ctx, ph, pv);
            return JS_EXCEPTION;
        }
    } else {
        JS_FreeValue(ctx, ov);
    }
    JSValue vv = mds_js_get_own_prop(ctx, argv[0], "values");
    if (JS_IsException(vv)) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }
    if (JS_IsUndefined(vv)) {
        JS_FreeValue(ctx, vv);
        mds_js_release_opts(ctx, ph, pv);
        return JS_ThrowTypeError(ctx, "SegTree.from: options.values is required");
    }
    double* vals = NULL;
    size_t n = 0;
    int erc = mds_js_extract_f64_array(ctx, vv, &vals, &n, "SegTree.from");
    JS_FreeValue(ctx, vv);
    if (erc < 0) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }
    if (n == 0u || n > (1u << 26)) {
        free(vals);
        mds_js_release_opts(ctx, ph, pv);
        return JS_ThrowRangeError(ctx, "SegTree.from: length must be in [1, 2^26]");
    }

    flt_store_t* st = NULL;
    int rc = mds_flt_ops_create_st(MDS_KIND_SEGTREE, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK) {
        free(vals);
        return mds_js_throw(ctx, rc, "SegTree.from");
    }
    rc = mds_segtree_init(st, (uint32_t)n, op, vals);
    free(vals);
    if (rc != MDS_OK) {
        (void)flt_store_close(st);
        return mds_js_throw(ctx, rc, "SegTree.from");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)flt_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_flt_ops;
    obj->kind = MDS_KIND_SEGTREE;
    return dyn_res_wrap(ctx, JS_UNDEFINED, mds_seg_cid, obj, mds_js_common_dispose);
}

static JSValue mds_seg_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_fl_open_common(ctx, argc, argv, MDS_KIND_SEGTREE, mds_seg_cid, mds_seg_val_open, "SegTree.open");
}

static JSValue mds_seg_prop(JSContext* ctx, JSValueConst tv, int magic)
{
    MDS_FL_GET(obj, ctx, tv, mds_seg_cid, 0, "SegTree");
    if (!obj)
        return JS_EXCEPTION;
    const mds_segtree_smeta_t* sm = (const mds_segtree_smeta_t*)flt_store_smeta_const(obj->st);
    if (magic == 0)
        return JS_NewInt64(ctx, (int64_t)sm->n);
    const char* name = (sm->op == (uint32_t)MDS_SEG_MIN) ? "min"
        : ((sm->op == (uint32_t)MDS_SEG_MAX) ? "max" : "sum");
    return JS_NewString(ctx, name);
}

static JSValue mds_seg_update_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_FL_GET(obj, ctx, tv, mds_seg_cid, 1, "SegTree.update");
    if (!obj)
        return JS_EXCEPTION;
    uint32_t max_n = ((const mds_segtree_smeta_t*)flt_store_smeta_const(obj->st))->n;
    uint32_t idx = 0;
    double val = 0.0;
    if (argc < 2 || mds_fl_u32_idx(ctx, argv[0], max_n, &idx, "SegTree.update") < 0
        || !JS_IsNumber(argv[1]) || JS_ToFloat64(ctx, &val, argv[1]) < 0)
        return JS_HasException(ctx) ? JS_EXCEPTION : JS_ThrowTypeError(ctx, "SegTree.update: value must be a number");
    int rc = mds_segtree_update(obj->st, idx, val);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "SegTree.update");
    return JS_DupValue(ctx, tv);
}

static JSValue mds_seg_get_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_FL_GET(obj, ctx, tv, mds_seg_cid, 0, "SegTree.get");
    if (!obj)
        return JS_EXCEPTION;
    uint32_t max_n = ((const mds_segtree_smeta_t*)flt_store_smeta_const(obj->st))->n;
    uint32_t idx = 0;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "SegTree.get: index required");
    if (mds_fl_u32_idx(ctx, argv[0], max_n, &idx, "SegTree.get") < 0)
        return JS_EXCEPTION;
    double out = 0.0;
    int rc = mds_segtree_get(obj->st, idx, &out);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "SegTree.get");
    return JS_NewFloat64(ctx, out);
}

static JSValue mds_seg_rquery_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_FL_GET(obj, ctx, tv, mds_seg_cid, 0, "SegTree.rangeQuery");
    if (!obj)
        return JS_EXCEPTION;
    uint32_t max_n = ((const mds_segtree_smeta_t*)flt_store_smeta_const(obj->st))->n;
    uint32_t lo = 0, hi = 0;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "SegTree.rangeQuery: lo and hi required");
    if (mds_fl_u32_idx(ctx, argv[0], max_n, &lo, "SegTree.rangeQuery") < 0
        || mds_fl_u32_idx(ctx, argv[1], max_n, &hi, "SegTree.rangeQuery") < 0)
        return JS_EXCEPTION;
    double out = 0.0;
    int rc = mds_segtree_range_query(obj->st, lo, hi, &out);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "SegTree.rangeQuery");
    return JS_NewFloat64(ctx, out);
}

static JSValue mds_seg_clear_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_FL_GET(obj, ctx, tv, mds_seg_cid, 1, "SegTree.clear");
    if (!obj)
        return JS_EXCEPTION;
    int rc = mds_segtree_clear(obj->st);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "SegTree.clear");
    return JS_UNDEFINED;
}

static void mds_seg_job_work(mds_async_job_t* j)
{
    mds_fw_job_t* x = (mds_fw_job_t*)j->udata;
    for (size_t i = 0; i < x->n; i++) {
        int rc = (x->mode == 0)
            ? mds_segtree_update(j->obj->st, x->a[i], x->d[i])
            : mds_segtree_range_query(j->obj->st, x->a[i], x->b[i], &x->out[i]);
        if (rc != MDS_OK) {
            j->err = rc;
            return;
        }
    }
    j->err = MDS_OK;
}

static JSValue mds_seg_many_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    const char* who = (magic == 0) ? "SegTree.updateMany" : "SegTree.rangeQueryMany";
    MDS_FL_GET(obj, ctx, tv, mds_seg_cid, magic == 0, who);
    if (!obj)
        return JS_EXCEPTION;
    uint32_t max_n = ((const mds_segtree_smeta_t*)flt_store_smeta_const(obj->st))->n;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "%s: missing arguments", who);
    mds_fw_job_t* x = (mds_fw_job_t*)calloc(1, sizeof(*x));
    if (!x)
        return JS_ThrowOutOfMemory(ctx);
    x->mode = magic;
    if (mds_js_extract_u32_array(ctx, argv[0], &x->a, &x->n, max_n, who) < 0) {
        free(x);
        return JS_EXCEPTION;
    }
    if (magic == 0) {
        size_t dn = 0;
        if (mds_js_extract_f64_array(ctx, argv[1], &x->d, &dn, who) < 0 || dn != x->n) {
            if (!JS_HasException(ctx))
                JS_ThrowRangeError(ctx, "%s: length mismatch", who);
            free(x->a);
            free(x->d);
            free(x);
            return JS_EXCEPTION;
        }
    } else {
        size_t bn = 0;
        if (mds_js_extract_u32_array(ctx, argv[1], &x->b, &bn, max_n, who) < 0 || bn != x->n) {
            if (!JS_HasException(ctx))
                JS_ThrowRangeError(ctx, "%s: length mismatch", who);
            free(x->a);
            free(x->b);
            free(x);
            return JS_EXCEPTION;
        }
        if (x->n > 0) {
            x->out = (double*)calloc(x->n, sizeof(double));
            if (!x->out) {
                free(x->a);
                free(x->b);
                free(x);
                return JS_ThrowOutOfMemory(ctx);
            }
        }
    }
    return mds_js_submit_job(ctx, tv, mds_seg_cid, magic == 0,
        mds_seg_job_work, magic == 0 ? NULL : mds_fw_job_finish, mds_fw_job_cleanup, x, who);
}

static JSValue mds_seg_persist(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_seg_cid, "SegTree.persist");
}
static JSValue mds_seg_verify(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_seg_cid, "SegTree.verify");
}
static JSValue mds_seg_evict(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_seg_cid, "SegTree.evictCold");
}
static JSValue mds_seg_stats(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_seg_cid, "SegTree.mmapStats");
}

static const JSCFunctionListEntry mds_seg_proto[] = {
    JS_CGETSET_MAGIC_DEF("size", mds_seg_prop, NULL, 0),
    JS_CGETSET_MAGIC_DEF("op", mds_seg_prop, NULL, 1),
    JS_CFUNC_DEF("update", 2, mds_seg_update_js),
    JS_CFUNC_DEF("get", 1, mds_seg_get_js),
    JS_CFUNC_DEF("rangeQuery", 2, mds_seg_rquery_js),
    JS_CFUNC_MAGIC_DEF("updateMany", 2, mds_seg_many_js, 0),
    JS_CFUNC_MAGIC_DEF("rangeQueryMany", 2, mds_seg_many_js, 1),
    JS_CFUNC_DEF("clear", 0, mds_seg_clear_js),
    JS_CFUNC_DEF("persist", 1, mds_seg_persist),
    JS_CFUNC_DEF("verify", 0, mds_seg_verify),
    JS_CFUNC_DEF("evictCold", 0, mds_seg_evict),
    JS_CFUNC_DEF("mmapStats", 0, mds_seg_stats),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "MmapSegTree", JS_PROP_CONFIGURABLE),
};
static const JSCFunctionListEntry mds_seg_static[] = {
    JS_CFUNC_DEF("from", 1, mds_seg_from),
    JS_CFUNC_DEF("open", 1, mds_seg_open),
};
static JSClassDef mds_seg_class = { "SegTree", .finalizer = dyn_res_finalizer };

// ==================== UnionFind ====================

static JSValue mds_uf_ctor(JSContext* ctx, JSValueConst nt, int argc, JSValueConst* argv)
{
    if (JS_IsUndefined(nt))
        return JS_ThrowTypeError(ctx, "UnionFind requires 'new'");
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "UnionFind: expected a single options object");
    uint32_t n = 0u;
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc == 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        if (mds_js_is_plain_opts(ctx, argv[0]) <= 0)
            return JS_HasException(ctx) ? JS_EXCEPTION
                                        : JS_ThrowTypeError(ctx, "UnionFind: options must be a plain object");
        if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "UnionFind") < 0)
            return JS_EXCEPTION;
        JSValue sv = mds_js_get_own_prop(ctx, argv[0], "size");
        if (JS_IsException(sv)) {
            mds_js_release_opts(ctx, ph, pv);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(sv)) {
            double dn = 0.0;
            if (!JS_IsNumber(sv) || JS_ToFloat64(ctx, &dn, sv) < 0 || !isfinite(dn) || dn != floor(dn)
                || dn < 0.0 || dn > (double)(1u << 26)) {
                JS_FreeValue(ctx, sv);
                mds_js_release_opts(ctx, ph, pv);
                return JS_ThrowRangeError(ctx, "UnionFind: size must be an integer in [0, 2^26]");
            }
            n = (uint32_t)dn;
        }
        JS_FreeValue(ctx, sv);
    } else {
        memset(&opts, 0, sizeof(opts));
    }

    flt_store_t* st = NULL;
    int rc = mds_flt_ops_create_st(MDS_KIND_UNIONFIND, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "UnionFind");
    rc = mds_uf_init(st, n);
    if (rc != MDS_OK) {
        (void)flt_store_close(st);
        return mds_js_throw(ctx, rc, "UnionFind");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)flt_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_flt_ops;
    obj->kind = MDS_KIND_UNIONFIND;
    return dyn_res_wrap(ctx, nt, mds_uf_cid, obj, mds_js_common_dispose);
}

static JSValue mds_uf_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_fl_open_common(ctx, argc, argv, MDS_KIND_UNIONFIND, mds_uf_cid, mds_uf_val_open, "UnionFind.open");
}

static JSValue mds_uf_prop(JSContext* ctx, JSValueConst tv, int magic)
{
    MDS_FL_GET(obj, ctx, tv, mds_uf_cid, 0, "UnionFind");
    if (!obj)
        return JS_EXCEPTION;
    const mds_uf_smeta_t* sm = (const mds_uf_smeta_t*)flt_store_smeta_const(obj->st);
    return JS_NewInt64(ctx, magic == 0 ? (int64_t)sm->count : (int64_t)sm->n);
}

static mds_js_obj_t* mds_uf_get_find_guarded(JSContext* ctx, JSValueConst tv, const char* who, mds_js_guard_t* g)
{
    DynResource* r = dyn_res_get(ctx, tv, mds_uf_cid);
    if (!r)
        return NULL;
    mds_js_obj_t* obj = (mds_js_obj_t*)r->native;
    if (!obj || !obj->st) {
        (void)mds_js_throw(ctx, MDS_ERR_CLOSED, who);
        return NULL;
    }
    int w = !flt_store_is_readonly(obj->st);
    if (w ? dyn_res_check_write(ctx, r, who) < 0 : dyn_res_check_read(ctx, r, who) < 0)
        return NULL;
    mds_js_guard_lock_obj(obj, w, g);
    dyn_res_hold(ctx, r);
    return obj;
}

#define MDS_UF_GET_FIND(var, ctx, tv, who) \
    __attribute__((cleanup(mds_js_guard_cleanup))) mds_js_guard_t var##_guard_ = { NULL, NULL, 0u }; \
    mds_js_obj_t* var = mds_uf_get_find_guarded((ctx), (tv), (who), &var##_guard_)

static JSValue mds_uf_find_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_UF_GET_FIND(obj, ctx, tv, "UnionFind.find");
    if (!obj)
        return JS_EXCEPTION;
    uint32_t max_n = ((const mds_uf_smeta_t*)flt_store_smeta_const(obj->st))->n;
    uint32_t x = 0;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "UnionFind.find: element required");
    if (mds_fl_u32_idx(ctx, argv[0], max_n, &x, "UnionFind.find") < 0)
        return JS_EXCEPTION;
    uint32_t root = 0;
    int rc = mds_uf_find(obj->st, x, &root);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "UnionFind.find");
    return JS_NewInt64(ctx, (int64_t)root);
}

static JSValue mds_uf_union_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_FL_GET(obj, ctx, tv, mds_uf_cid, 1, "UnionFind.union");
    if (!obj)
        return JS_EXCEPTION;
    uint32_t max_n = ((const mds_uf_smeta_t*)flt_store_smeta_const(obj->st))->n;
    uint32_t x = 0, y = 0;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "UnionFind.union: two elements required");
    if (mds_fl_u32_idx(ctx, argv[0], max_n, &x, "UnionFind.union") < 0
        || mds_fl_u32_idx(ctx, argv[1], max_n, &y, "UnionFind.union") < 0)
        return JS_EXCEPTION;
    int merged = 0;
    int rc = mds_uf_union(obj->st, x, y, &merged);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "UnionFind.union");
    return merged ? JS_TRUE : JS_FALSE;
}

static JSValue mds_uf_conn_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_UF_GET_FIND(obj, ctx, tv, "UnionFind.connected");
    if (!obj)
        return JS_EXCEPTION;
    uint32_t max_n = ((const mds_uf_smeta_t*)flt_store_smeta_const(obj->st))->n;
    uint32_t x = 0, y = 0;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "UnionFind.connected: two elements required");
    if (mds_fl_u32_idx(ctx, argv[0], max_n, &x, "UnionFind.connected") < 0
        || mds_fl_u32_idx(ctx, argv[1], max_n, &y, "UnionFind.connected") < 0)
        return JS_EXCEPTION;
    int conn = 0;
    int rc = mds_uf_connected(obj->st, x, y, &conn);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "UnionFind.connected");
    return conn ? JS_TRUE : JS_FALSE;
}

static JSValue mds_uf_set_size_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_UF_GET_FIND(obj, ctx, tv, "UnionFind.setSize");
    if (!obj)
        return JS_EXCEPTION;
    uint32_t max_n = ((const mds_uf_smeta_t*)flt_store_smeta_const(obj->st))->n;
    uint32_t x = 0;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "UnionFind.setSize: element required");
    if (mds_fl_u32_idx(ctx, argv[0], max_n, &x, "UnionFind.setSize") < 0)
        return JS_EXCEPTION;
    uint32_t sz = 0;
    int rc = mds_uf_set_size(obj->st, x, &sz);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "UnionFind.setSize");
    return JS_NewInt64(ctx, (int64_t)sz);
}

static JSValue mds_uf_clear_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_FL_GET(obj, ctx, tv, mds_uf_cid, 1, "UnionFind.clear");
    if (!obj)
        return JS_EXCEPTION;
    int rc = mds_uf_clear(obj->st);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "UnionFind.clear");
    return JS_UNDEFINED;
}

typedef struct {
    uint32_t* xs;
    uint32_t* ys;
    uint8_t* out_u8;
    uint32_t* out_u32;
    uint64_t merges;
    size_t n;
    int mode;
    int pad0;
} mds_uf_job_t;

static void mds_uf_job_work(mds_async_job_t* j)
{
    mds_uf_job_t* x = (mds_uf_job_t*)j->udata;
    flt_store_t* st = j->obj->st;
    if (x->mode == 0)
        j->err = mds_uf_union_many(st, x->xs, x->ys, x->n, &x->merges);
    else if (x->mode == 1)
        j->err = mds_uf_connected_many(st, x->xs, x->ys, x->n, x->out_u8);
    else
        j->err = mds_uf_find_many(st, x->xs, x->n, x->out_u32);
}

static JSValue mds_uf_job_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_uf_job_t* x = (mds_uf_job_t*)j->udata;
    if (x->mode == 0)
        return JS_NewInt64(ctx, (int64_t)x->merges);
    if (x->mode == 1)
        return dyn_nat_u8_copy(ctx, x->out_u8, x->n);
    return mds_fl_wrap_u32_ta(ctx, x->out_u32, x->n);
}

static void mds_uf_job_cleanup(mds_async_job_t* j)
{
    mds_uf_job_t* x = (mds_uf_job_t*)j->udata;
    if (!x)
        return;
    free(x->xs);
    free(x->ys);
    free(x->out_u8);
    free(x->out_u32);
    free(x);
    j->udata = NULL;
}

static JSValue mds_uf_many_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    const char* who = (magic == 0) ? "UnionFind.unionMany"
        : ((magic == 1) ? "UnionFind.connectedMany" : "UnionFind.findMany");
    MDS_FL_GET(obj, ctx, tv, mds_uf_cid, magic == 0, who);
    if (!obj)
        return JS_EXCEPTION;
    uint32_t max_n = ((const mds_uf_smeta_t*)flt_store_smeta_const(obj->st))->n;
    if (argc < (magic == 2 ? 1 : 2))
        return JS_ThrowTypeError(ctx, "%s: missing arguments", who);
    mds_uf_job_t* x = (mds_uf_job_t*)calloc(1, sizeof(*x));
    if (!x)
        return JS_ThrowOutOfMemory(ctx);
    x->mode = magic;
    if (mds_js_extract_u32_array(ctx, argv[0], &x->xs, &x->n, max_n, who) < 0) {
        free(x);
        return JS_EXCEPTION;
    }
    if (magic != 2) {
        size_t yn = 0;
        if (mds_js_extract_u32_array(ctx, argv[1], &x->ys, &yn, max_n, who) < 0 || yn != x->n) {
            if (!JS_HasException(ctx))
                JS_ThrowRangeError(ctx, "%s: length mismatch", who);
            free(x->xs);
            free(x->ys);
            free(x);
            return JS_EXCEPTION;
        }
    }
    if (magic == 1 && x->n > 0) {
        x->out_u8 = (uint8_t*)calloc(x->n, 1u);
        if (!x->out_u8) {
            free(x->xs);
            free(x->ys);
            free(x);
            return JS_ThrowOutOfMemory(ctx);
        }
    } else if (magic == 2 && x->n > 0) {
        x->out_u32 = (uint32_t*)calloc(x->n, sizeof(uint32_t));
        if (!x->out_u32) {
            free(x->xs);
            free(x);
            return JS_ThrowOutOfMemory(ctx);
        }
    }
    // Note: writable UnionFind.find does path halving, so acquire write lock unless readOnly
    int wlock = (magic == 0) || !flt_store_is_readonly(obj->st);
    return mds_js_submit_job(ctx, tv, mds_uf_cid, wlock,
        mds_uf_job_work, mds_uf_job_finish, mds_uf_job_cleanup, x, who);
}

static JSValue mds_uf_persist(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_uf_cid, "UnionFind.persist");
}
static JSValue mds_uf_verify(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_uf_cid, "UnionFind.verify");
}
static JSValue mds_uf_evict(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_uf_cid, "UnionFind.evictCold");
}
static JSValue mds_uf_stats(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_uf_cid, "UnionFind.mmapStats");
}

static const JSCFunctionListEntry mds_uf_proto[] = {
    JS_CGETSET_MAGIC_DEF("count", mds_uf_prop, NULL, 0),
    JS_CGETSET_MAGIC_DEF("size", mds_uf_prop, NULL, 1),
    JS_CFUNC_DEF("find", 1, mds_uf_find_js),
    JS_CFUNC_DEF("union", 2, mds_uf_union_js),
    JS_CFUNC_DEF("connected", 2, mds_uf_conn_js),
    JS_CFUNC_DEF("setSize", 1, mds_uf_set_size_js),
    JS_CFUNC_MAGIC_DEF("unionMany", 2, mds_uf_many_js, 0),
    JS_CFUNC_MAGIC_DEF("connectedMany", 2, mds_uf_many_js, 1),
    JS_CFUNC_MAGIC_DEF("findMany", 1, mds_uf_many_js, 2),
    JS_CFUNC_DEF("clear", 0, mds_uf_clear_js),
    JS_CFUNC_DEF("persist", 1, mds_uf_persist),
    JS_CFUNC_DEF("verify", 0, mds_uf_verify),
    JS_CFUNC_DEF("evictCold", 0, mds_uf_evict),
    JS_CFUNC_DEF("mmapStats", 0, mds_uf_stats),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "MmapUnionFind", JS_PROP_CONFIGURABLE),
};
static const JSCFunctionListEntry mds_uf_static[] = { JS_CFUNC_DEF("open", 1, mds_uf_open) };
static JSClassDef mds_uf_class = { "UnionFind", .finalizer = dyn_res_finalizer };

int mds_flat_register(JSContext* ctx, JSModuleDef* m)
{
    if (dyn_register_class_static(ctx, m, &mds_fw_cid, &mds_fw_class,
            mds_fw_proto, countof(mds_fw_proto), mds_fw_static, countof(mds_fw_static),
            mds_fw_ctor, "Fenwick") < 0)
        return -1;
    if (dyn_register_class_static(ctx, m, &mds_seg_cid, &mds_seg_class,
            mds_seg_proto, countof(mds_seg_proto), mds_seg_static, countof(mds_seg_static),
            mds_seg_ctor, "SegTree") < 0)
        return -1;
    if (dyn_register_class_static(ctx, m, &mds_uf_cid, &mds_uf_class,
            mds_uf_proto, countof(mds_uf_proto), mds_uf_static, countof(mds_uf_static),
            mds_uf_ctor, "UnionFind") < 0)
        return -1;
    return 0;
}

#endif
