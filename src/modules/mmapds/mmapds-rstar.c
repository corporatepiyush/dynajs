#include "mmapds-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

#include "core/mmapds/mds-rstar.h"
#include "core/mmapds/mds-rset.h"
#include "core/mmapds/mds-tdigest.h"

MDS_DEFINE_STORE_OPS(mds_rs_ops, rst, mds_rstar_compact(s));
MDS_DEFINE_VAL_STORE_OPS(mds_rset_ops, bpt, mds_bpt_compact(s));
MDS_DEFINE_STORE_OPS(mds_td_ops, td, mds_td_compact(s));
static int mds_rs_val_open(void* st) { return mds_rstar_validate_open((rst_store_t*)st); }
static int mds_rset_val_open(void* st) { return mds_bpt_validate_open((bpt_store_t*)st); }
static int mds_td_val_open(void* st) { return mds_td_validate_open((td_store_t*)st); }

#include <math.h>
#include <stdlib.h>

static JSClassID mds_rs_cid;
static JSClassID mds_rset_cid;
static JSClassID mds_td_cid;

// ============================================================================
// RStarTree
// ============================================================================

static int mds_rs_read_vec(JSContext* ctx, JSValueConst val, uint32_t dims, double* out, const char* who)
{
    if (JS_GetBufferKind(val) == JS_BUFFER_KIND_VIEW) {
        JSValue ab;
        double off = 0.0, blen = 0.0;
        int type = 0;
        int vi = JS_GetViewInfo(ctx, val, &ab, &off, &blen, &type);
        if (vi < 0)
            return -1;
        if (vi > 0) {
            if (type == JS_TYPED_ARRAY_FLOAT64 && !JS_IsSharedArrayBuffer(ab)) {
                size_t total = 0u;
                uint8_t* p = JS_GetArrayBuffer(ctx, &total, ab);
                JS_FreeValue(ctx, ab);
                if (!p || off + blen > (double)total) {
                    if (!JS_HasException(ctx))
                        JS_ThrowTypeError(ctx, "%s: invalid Float64Array", who);
                    return -1;
                }
                if ((size_t)blen != (size_t)dims * sizeof(double)) {
                    JS_ThrowRangeError(ctx, "%s: expected %u coordinates", who, dims);
                    return -1;
                }
                memcpy(out, p + (size_t)off, (size_t)dims * sizeof(double));
                for (uint32_t d = 0u; d < dims; d++) {
                    if (!isfinite(out[d])) {
                        JS_ThrowRangeError(ctx, "%s: coordinates must be finite", who);
                        return -1;
                    }
                }
                return 0;
            }
            JS_FreeValue(ctx, ab);
        }
    }
    if (!JS_IsArray(ctx, val)) {
        JS_ThrowTypeError(ctx, "%s: expected Array or Float64Array", who);
        return -1;
    }
    JSValue* fast = NULL;
    uint32_t fast_n = 0u;
    if (JS_GetFastArray(ctx, val, &fast, &fast_n) && fast_n == dims) {
        int all_num = 1;
        for (uint32_t d = 0u; d < dims; d++) {
            if (!JS_IsNumber(fast[d])) {
                all_num = 0;
                break;
            }
            double x = 0.0;
            if (JS_ToFloat64(ctx, &x, fast[d]) < 0 || !isfinite(x)) {
                JS_ThrowRangeError(ctx, "%s: coordinates must be finite", who);
                return -1;
            }
            out[d] = x;
        }
        if (all_num)
            return 0;
    }
    JSValue lv = JS_GetPropertyStr(ctx, val, "length");
    uint32_t n = 0u;
    if (JS_IsException(lv) || JS_ToUint32(ctx, &n, lv) < 0) {
        JS_FreeValue(ctx, lv);
        return -1;
    }
    JS_FreeValue(ctx, lv);
    if (n != dims) {
        JS_ThrowRangeError(ctx, "%s: expected %u coordinates", who, dims);
        return -1;
    }
    for (uint32_t d = 0u; d < dims; d++) {
        JSValue ev = JS_GetPropertyUint32(ctx, val, d);
        if (JS_IsException(ev))
            return -1;
        double x = 0.0;
        if (!JS_IsNumber(ev) || JS_ToFloat64(ctx, &x, ev) < 0) {
            JS_FreeValue(ctx, ev);
            JS_ThrowTypeError(ctx, "%s: elements must be numbers", who);
            return -1;
        }
        JS_FreeValue(ctx, ev);
        if (!isfinite(x)) {
            JS_ThrowRangeError(ctx, "%s: coordinates must be finite", who);
            return -1;
        }
        out[d] = x;
    }
    return 0;
}

static JSValue mds_rs_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "RStarTree: expected a single options object");
    uint32_t dims = 2u;
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc == 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        int plain = mds_js_is_plain_opts(ctx, argv[0]);
        if (plain < 0)
            return JS_EXCEPTION;
        if (!plain)
            return JS_ThrowTypeError(ctx, "RStarTree: options must be a plain object");
        if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "RStarTree") < 0)
            return JS_EXCEPTION;
        JSValue dv = mds_js_get_own_prop(ctx, argv[0], "dims");
        if (JS_IsException(dv)) {
            mds_js_release_opts(ctx, ph, pv);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(dv)) {
            double dd = 0.0;
            if (!JS_IsNumber(dv) || JS_ToFloat64(ctx, &dd, dv) < 0 || !isfinite(dd) || dd != floor(dd)
                || dd < 1.0 || dd > (double)MDS_RSTAR_MAX_DIMS) {
                JS_FreeValue(ctx, dv);
                mds_js_release_opts(ctx, ph, pv);
                return JS_ThrowRangeError(ctx, "RStarTree: dims must be 1..8");
            }
            dims = (uint32_t)dd;
        }
        JS_FreeValue(ctx, dv);
    } else {
        memset(&opts, 0, sizeof(opts));
    }
    rst_store_t* st = NULL;
    int rc = mds_rs_ops_create_st(MDS_KIND_RSTARTREE, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "RStarTree");
    rc = mds_rstar_init(st, dims);
    if (rc != MDS_OK) {
        (void)rst_store_close(st);
        return mds_js_throw(ctx, rc, "RStarTree");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)rst_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_rs_ops;
    obj->kind = MDS_KIND_RSTARTREE;
    return dyn_res_wrap(ctx, new_target, mds_rs_cid, obj, mds_js_common_dispose);
}

static JSValue mds_rs_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_RSTARTREE, mds_rs_cid, &mds_rs_ops, mds_rs_ops_open_st, mds_rs_val_open, "RStarTree.open");
}

static JSValue mds_rs_insert_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_rs_cid, 1, "RStarTree.insert");
    if (!o)
        return JS_EXCEPTION;
    if (rst_store_is_readonly(o->st))
        return mds_js_throw(ctx, MDS_ERR_RDONLY, "RStarTree.insert");
    if (argc < 3)
        return JS_ThrowTypeError(ctx, "RStarTree.insert: lo, hi, id required");
    const mds_rstar_smeta_t* sm = (const mds_rstar_smeta_t*)rst_store_smeta_const(o->st);
    double lo[MDS_RSTAR_MAX_DIMS], hi[MDS_RSTAR_MAX_DIMS];
    if (mds_rs_read_vec(ctx, argv[0], sm->dims, lo, "RStarTree.insert") < 0
        || mds_rs_read_vec(ctx, argv[1], sm->dims, hi, "RStarTree.insert") < 0)
        return JS_EXCEPTION;
    double did = 0.0;
    if (!JS_IsNumber(argv[2]) || JS_ToFloat64(ctx, &did, argv[2]) < 0 || !isfinite(did)
        || did != floor(did) || did < 0.0 || did > 9007199254740991.0)
        return JS_ThrowRangeError(ctx, "RStarTree.insert: id must be a non-negative safe integer");
    int rc = mds_rstar_insert(o->st, lo, hi, (uint64_t)did);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "RStarTree.insert");
    return JS_DupValue(ctx, tv);
}

static JSValue mds_rs_remove_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_rs_cid, 1, "RStarTree.remove");
    if (!o)
        return JS_EXCEPTION;
    if (rst_store_is_readonly(o->st))
        return mds_js_throw(ctx, MDS_ERR_RDONLY, "RStarTree.remove");
    if (argc < 3)
        return JS_ThrowTypeError(ctx, "RStarTree.remove: lo, hi, id required");
    const mds_rstar_smeta_t* sm = (const mds_rstar_smeta_t*)rst_store_smeta_const(o->st);
    double lo[MDS_RSTAR_MAX_DIMS], hi[MDS_RSTAR_MAX_DIMS];
    if (mds_rs_read_vec(ctx, argv[0], sm->dims, lo, "RStarTree.remove") < 0
        || mds_rs_read_vec(ctx, argv[1], sm->dims, hi, "RStarTree.remove") < 0)
        return JS_EXCEPTION;
    double did = 0.0;
    if (!JS_IsNumber(argv[2]) || JS_ToFloat64(ctx, &did, argv[2]) < 0 || !isfinite(did)
        || did != floor(did) || did < 0.0 || did > 9007199254740991.0)
        return JS_ThrowRangeError(ctx, "RStarTree.remove: id must be a non-negative safe integer");
    int rem = 0;
    int rc = mds_rstar_remove(o->st, lo, hi, (uint64_t)did, &rem);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "RStarTree.remove");
    return JS_NewBool(ctx, rem);
}

typedef struct {
    double lo[MDS_RSTAR_MAX_DIMS];
    double hi[MDS_RSTAR_MAX_DIMS];
    uint64_t* ids;
    size_t n;
} mds_rs_search_ud_t;

static void mds_rs_search_work(mds_async_job_t* j)
{
    mds_rs_search_ud_t* u = (mds_rs_search_ud_t*)j->udata;
    j->err = mds_rstar_search(j->obj->st, u->lo, u->hi, &u->ids, &u->n);
}

static JSValue mds_rs_search_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_rs_search_ud_t* u = (mds_rs_search_ud_t*)j->udata;
    size_t n = u->n;
    double* out = (double*)malloc((n ? n : 1u) * sizeof(double));
    if (!out)
        return JS_ThrowOutOfMemory(ctx);
    const uint64_t* ids = u->ids;
    for (size_t i = 0; i < n; i++)
        out[i] = (double)ids[i];
    return mds_js_take_ta(ctx, out, n * sizeof(double), "Float64Array");
}

static void mds_rs_search_free(mds_async_job_t* j)
{
    mds_rs_search_ud_t* u = (mds_rs_search_ud_t*)j->udata;
    free(u->ids);
    free(u);
}

static JSValue mds_rs_search_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_rs_cid, 0, "RStarTree.search");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "RStarTree.search: lo and hi required");
    const mds_rstar_smeta_t* sm = (const mds_rstar_smeta_t*)rst_store_smeta_const(o->st);
    mds_rs_search_ud_t* u = (mds_rs_search_ud_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    if (mds_rs_read_vec(ctx, argv[0], sm->dims, u->lo, "RStarTree.search") < 0
        || mds_rs_read_vec(ctx, argv[1], sm->dims, u->hi, "RStarTree.search") < 0) {
        free(u);
        return JS_EXCEPTION;
    }
    return mds_js_submit_job(ctx, tv, mds_rs_cid, 0, mds_rs_search_work, mds_rs_search_finish,
        mds_rs_search_free, u, "RStarTree.search");
}

typedef struct {
    double pt[MDS_RSTAR_MAX_DIMS];
    size_t k;
    uint64_t* ids;
    double* dists;
    size_t n;
} mds_rs_near_ud_t;

static void mds_rs_near_work(mds_async_job_t* j)
{
    mds_rs_near_ud_t* u = (mds_rs_near_ud_t*)j->udata;
    if (u->k > SIZE_MAX / sizeof(uint64_t)) {
        j->err = MDS_ERR_OOM;
        return;
    }
    u->ids = (uint64_t*)malloc(u->k * sizeof(uint64_t));
    u->dists = (double*)malloc(u->k * sizeof(double));
    if (!u->ids || !u->dists) {
        j->err = MDS_ERR_OOM;
        return;
    }
    j->err = mds_rstar_nearest(j->obj->st, u->pt, u->k, u->ids, u->dists, &u->n);
}

static JSValue mds_rs_near_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_rs_near_ud_t* u = (mds_rs_near_ud_t*)j->udata;
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return arr;
    for (size_t i = 0u; i < u->n; i++) {
        JSValue item = JS_NewObject(ctx);
        if (JS_IsException(item)) {
            JS_FreeValue(ctx, arr);
            return item;
        }
        if (JS_DefinePropertyValueStr(ctx, item, "id", JS_NewInt64(ctx, (int64_t)u->ids[i]), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(ctx, item, "distance", JS_NewFloat64(ctx, u->dists[i]), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, item);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, item, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static void mds_rs_near_free(mds_async_job_t* j)
{
    mds_rs_near_ud_t* u = (mds_rs_near_ud_t*)j->udata;
    free(u->ids);
    free(u->dists);
    free(u);
}

static JSValue mds_rs_near_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_rs_cid, 0, "RStarTree.nearest");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "RStarTree.nearest: point required");
    const mds_rstar_smeta_t* sm = (const mds_rstar_smeta_t*)rst_store_smeta_const(o->st);
    size_t k = 1u;
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        double dk = 0.0;
        if (!JS_IsNumber(argv[1]) || JS_ToFloat64(ctx, &dk, argv[1]) < 0 || !isfinite(dk)
            || dk != floor(dk) || dk < 1.0 || dk > 100000.0)
            return JS_ThrowRangeError(ctx, "RStarTree.nearest: k must be 1..100000");
        k = (size_t)dk;
    }
    mds_rs_near_ud_t* u = (mds_rs_near_ud_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->k = k;
    if (mds_rs_read_vec(ctx, argv[0], sm->dims, u->pt, "RStarTree.nearest") < 0) {
        free(u);
        return JS_EXCEPTION;
    }
    return mds_js_submit_job(ctx, tv, mds_rs_cid, 0, mds_rs_near_work, mds_rs_near_finish,
        mds_rs_near_free, u, "RStarTree.nearest");
}

static JSValue mds_rs_size(JSContext* ctx, JSValueConst tv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_rs_cid, 0, "RStarTree.size");
    if (!o)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, (int64_t)((const mds_rstar_smeta_t*)rst_store_smeta_const(o->st))->size);
}

static JSValue mds_rs_height(JSContext* ctx, JSValueConst tv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_rs_cid, 0, "RStarTree.height");
    if (!o)
        return JS_EXCEPTION;
    return JS_NewUint32(ctx, ((const mds_rstar_smeta_t*)rst_store_smeta_const(o->st))->height);
}

static JSValue mds_rs_dims(JSContext* ctx, JSValueConst tv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_rs_cid, 0, "RStarTree.dims");
    if (!o)
        return JS_EXCEPTION;
    return JS_NewUint32(ctx, ((const mds_rstar_smeta_t*)rst_store_smeta_const(o->st))->dims);
}

static JSValue mds_rs_persist(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_rs_cid, "RStarTree.persist");
}

static JSValue mds_rs_verify(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_rs_cid, "RStarTree.verify");
}

static JSValue mds_rs_evict(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_rs_cid, "RStarTree.evictCold");
}

static JSValue mds_rs_compact(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_rs_cid, "RStarTree.compact");
}

static JSValue mds_rs_stats(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_rs_cid, "RStarTree.mmapStats");
}

static const JSCFunctionListEntry mds_rs_proto[] = {
    JS_CGETSET_DEF("size", mds_rs_size, NULL),
    JS_CGETSET_DEF("height", mds_rs_height, NULL),
    JS_CGETSET_DEF("dims", mds_rs_dims, NULL),
    JS_CFUNC_DEF("insert", 3, mds_rs_insert_js),
    JS_CFUNC_DEF("remove", 3, mds_rs_remove_js),
    JS_CFUNC_DEF("search", 2, mds_rs_search_js),
    JS_CFUNC_DEF("nearest", 2, mds_rs_near_js),
    JS_CFUNC_DEF("persist", 1, mds_rs_persist),
    JS_CFUNC_DEF("verify", 0, mds_rs_verify),
    JS_CFUNC_DEF("evictCold", 0, mds_rs_evict),
    JS_CFUNC_DEF("compact", 0, mds_rs_compact),
    JS_CFUNC_DEF("mmapStats", 0, mds_rs_stats),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "MmapRStarTree", JS_PROP_CONFIGURABLE),
};

static const JSCFunctionListEntry mds_rs_static[] = {
    JS_CFUNC_DEF("open", 1, mds_rs_open),
};

// ============================================================================
// RangeSet
// ============================================================================

static JSValue mds_rset_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "RangeSet: expected a single options object");
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc > 0) {
        if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "RangeSet") < 0)
            return JS_EXCEPTION;
    } else {
        memset(&opts, 0, sizeof(opts));
    }
    bpt_store_t* st = NULL;
    int rc = mds_rset_ops_create_st(MDS_KIND_RANGESET, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "RangeSet");
    rc = mds_rset_init(st);
    if (rc != MDS_OK) {
        (void)bpt_store_close(st);
        return mds_js_throw(ctx, rc, "RangeSet");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)bpt_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_rset_ops;
    obj->kind = MDS_KIND_RANGESET;
    return dyn_res_wrap(ctx, new_target, mds_rset_cid, obj, mds_js_common_dispose);
}

static JSValue mds_rset_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_RANGESET, mds_rset_cid, &mds_rset_ops, mds_rset_ops_open_st, mds_rset_val_open, "RangeSet.open");
}

static JSValue mds_rset_add_rm(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    const char* who = magic ? "RangeSet.remove" : "RangeSet.add";
    MDS_GET_OBJ(o, ctx, tv, mds_rset_cid, 1, who);
    if (!o)
        return JS_EXCEPTION;
    if (bpt_store_is_readonly(o->st))
        return mds_js_throw(ctx, MDS_ERR_RDONLY, who);
    double lo = 0.0, hi = 0.0;
    if (argc < 2 || !JS_IsNumber(argv[0]) || !JS_IsNumber(argv[1])
        || JS_ToFloat64(ctx, &lo, argv[0]) < 0 || JS_ToFloat64(ctx, &hi, argv[1]) < 0
        || isnan(lo) || isnan(hi))
        return JS_ThrowRangeError(ctx, "%s: bounds must be non-NaN numbers", who);
    int rc = magic ? mds_rset_remove(o->st, lo, hi) : mds_rset_add(o->st, lo, hi);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, who);
    return JS_DupValue(ctx, tv);
}

static JSValue mds_rset_contains_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_rset_cid, 0, "RangeSet.contains");
    if (!o)
        return JS_EXCEPTION;
    double x = 0.0;
    if (argc < 1 || !JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &x, argv[0]) < 0)
        return JS_FALSE;
    int has = 0;
    int rc = mds_rset_contains(o->st, x, &has);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "RangeSet.contains");
    return JS_NewBool(ctx, has);
}

static JSValue mds_rset_pred(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    const char* who = magic ? "RangeSet.intersects" : "RangeSet.encloses";
    MDS_GET_OBJ(o, ctx, tv, mds_rset_cid, 0, who);
    if (!o)
        return JS_EXCEPTION;
    double lo = 0.0, hi = 0.0;
    if (argc < 2 || !JS_IsNumber(argv[0]) || !JS_IsNumber(argv[1])
        || JS_ToFloat64(ctx, &lo, argv[0]) < 0 || JS_ToFloat64(ctx, &hi, argv[1]) < 0
        || isnan(lo) || isnan(hi))
        return JS_ThrowRangeError(ctx, "%s: bounds must be non-NaN numbers", who);
    int has = 0;
    int rc = magic ? mds_rset_intersects(o->st, lo, hi, &has) : mds_rset_encloses(o->st, lo, hi, &has);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, who);
    return JS_NewBool(ctx, has);
}

static JSValue mds_rset_clear_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_rset_cid, 1, "RangeSet.clear");
    if (!o)
        return JS_EXCEPTION;
    if (bpt_store_is_readonly(o->st))
        return mds_js_throw(ctx, MDS_ERR_RDONLY, "RangeSet.clear");
    int rc = mds_rset_clear(o->st);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "RangeSet.clear");
    return JS_UNDEFINED;
}

typedef struct {
    double qlo;
    double qhi;
    double* lo;
    double* hi;
    size_t n;
    int is_comp;
    int pad0;
} mds_rset_list_ud_t;

static void mds_rset_list_work(mds_async_job_t* j)
{
    mds_rset_list_ud_t* u = (mds_rset_list_ud_t*)j->udata;
    if (u->is_comp)
        j->err = mds_rset_complement(j->obj->st, u->qlo, u->qhi, &u->lo, &u->hi, &u->n);
    else
        j->err = mds_rset_ranges(j->obj->st, &u->lo, &u->hi, &u->n);
}

static JSValue mds_rset_list_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_rset_list_ud_t* u = (mds_rset_list_ud_t*)j->udata;
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return arr;
    for (size_t i = 0; i < u->n; i++) {
        JSValue pair = JS_NewArray(ctx);
        if (JS_IsException(pair)) {
            JS_FreeValue(ctx, arr);
            return pair;
        }
        if (JS_DefinePropertyValueUint32(ctx, pair, 0, JS_NewFloat64(ctx, u->lo[i]), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueUint32(ctx, pair, 1, JS_NewFloat64(ctx, u->hi[i]), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, pair, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static void mds_rset_list_free(mds_async_job_t* j)
{
    mds_rset_list_ud_t* u = (mds_rset_list_ud_t*)j->udata;
    free(u->lo);
    free(u->hi);
    free(u);
}

static JSValue mds_rset_ranges_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    mds_rset_list_ud_t* u = (mds_rset_list_ud_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    return mds_js_submit_job(ctx, tv, mds_rset_cid, 0, mds_rset_list_work, mds_rset_list_finish,
        mds_rset_list_free, u, "RangeSet.ranges");
}

static JSValue mds_rset_comp_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    double lo = 0.0, hi = 0.0;
    if (argc < 2 || !JS_IsNumber(argv[0]) || !JS_IsNumber(argv[1])
        || JS_ToFloat64(ctx, &lo, argv[0]) < 0 || JS_ToFloat64(ctx, &hi, argv[1]) < 0
        || isnan(lo) || isnan(hi))
        return JS_ThrowRangeError(ctx, "RangeSet.complement: bounds must be non-NaN numbers");
    mds_rset_list_ud_t* u = (mds_rset_list_ud_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->is_comp = 1;
    u->qlo = lo;
    u->qhi = hi;
    return mds_js_submit_job(ctx, tv, mds_rset_cid, 0, mds_rset_list_work, mds_rset_list_finish,
        mds_rset_list_free, u, "RangeSet.complement");
}

typedef struct {
    double qlo;
    double qhi;
    double after;
    size_t limit;
    double* lo;
    double* hi;
    size_t n;
    double next_cursor;
    int has_after;
    int has_more;
} mds_rset_scan_ud_t;

static void mds_rset_scan_work(mds_async_job_t* j)
{
    mds_rset_scan_ud_t* u = (mds_rset_scan_ud_t*)j->udata;
    if (u->limit > SIZE_MAX / sizeof(double)) {
        j->err = MDS_ERR_OOM;
        return;
    }
    double* lo = (double*)malloc(u->limit * sizeof(double));
    if (!lo) {
        j->err = MDS_ERR_OOM;
        return;
    }
    double* hi = (double*)malloc(u->limit * sizeof(double));
    if (!hi) {
        free(lo);
        j->err = MDS_ERR_OOM;
        return;
    }
    u->lo = lo;
    u->hi = hi;
    j->err = mds_rset_scan(j->obj->st, u->qlo, u->qhi, u->has_after, u->after, u->limit,
        u->lo, u->hi, &u->n, &u->has_more, &u->next_cursor);
}

static JSValue mds_rset_scan_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_rset_scan_ud_t* u = (mds_rset_scan_ud_t*)j->udata;
    JSValue items = JS_NewArray(ctx);
    if (JS_IsException(items))
        return items;
    for (size_t i = 0; i < u->n; i++) {
        JSValue pair = JS_NewArray(ctx);
        if (JS_IsException(pair)) {
            JS_FreeValue(ctx, items);
            return pair;
        }
        if (JS_DefinePropertyValueUint32(ctx, pair, 0, JS_NewFloat64(ctx, u->lo[i]), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueUint32(ctx, pair, 1, JS_NewFloat64(ctx, u->hi[i]), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueUint32(ctx, items, (uint32_t)i, pair, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, items);
            return JS_EXCEPTION;
        }
    }
    JSValue res = JS_NewObject(ctx);
    if (JS_IsException(res)) {
        JS_FreeValue(ctx, items);
        return res;
    }
    if (JS_DefinePropertyValueStr(ctx, res, "items", items, JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, res, "nextCursor",
            u->has_more ? JS_NewFloat64(ctx, u->next_cursor) : JS_UNDEFINED, JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, res, "done", JS_NewBool(ctx, !u->has_more), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    return res;
}

static void mds_rset_scan_free(mds_async_job_t* j)
{
    mds_rset_scan_ud_t* u = (mds_rset_scan_ud_t*)j->udata;
    free(u->lo);
    free(u->hi);
    free(u);
}

static JSValue mds_rset_scan_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    double lo = -(double)INFINITY;
    double hi = (double)INFINITY;
    int has_after = 0;
    double after = 0.0;
    size_t limit = 1024u;
    if (argc > 0 && !JS_IsUndefined(argv[0])) {
        if (!JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &lo, argv[0]) < 0 || isnan(lo))
            return JS_ThrowRangeError(ctx, "RangeSet.scan: invalid lo");
    }
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        if (!JS_IsNumber(argv[1]) || JS_ToFloat64(ctx, &hi, argv[1]) < 0 || isnan(hi))
            return JS_ThrowRangeError(ctx, "RangeSet.scan: invalid hi");
    }
    if (argc > 2 && !JS_IsUndefined(argv[2]) && !JS_IsNull(argv[2])) {
        static const char* const rset_scan_keys[] = { "after", "limit" };
        if (!JS_IsObject(argv[2]) || JS_IsArray(ctx, argv[2]) || JS_IsFunction(ctx, argv[2])
            || dyn_opts_strict(ctx, argv[2], rset_scan_keys, 2) < 0)
            return JS_HasException(ctx) ? JS_EXCEPTION
                                        : JS_ThrowTypeError(ctx, "RangeSet.scan: options must be an object");
        JSValue av = JS_GetPropertyStr(ctx, argv[2], "after");
        if (JS_IsException(av))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(av)) {
            if (!JS_IsNumber(av) || JS_ToFloat64(ctx, &after, av) < 0 || isnan(after)) {
                JS_FreeValue(ctx, av);
                return JS_ThrowRangeError(ctx, "RangeSet.scan: invalid after");
            }
            has_after = 1;
        }
        JS_FreeValue(ctx, av);
        JSValue lv = JS_GetPropertyStr(ctx, argv[2], "limit");
        if (JS_IsException(lv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(lv)) {
            double dl = 0.0;
            if (!JS_IsNumber(lv) || JS_ToFloat64(ctx, &dl, lv) < 0 || !isfinite(dl)
                || dl != floor(dl) || dl < 1.0 || dl > 1000000.0) {
                JS_FreeValue(ctx, lv);
                return JS_ThrowRangeError(ctx, "RangeSet.scan: limit must be 1..1000000");
            }
            limit = (size_t)dl;
        }
        JS_FreeValue(ctx, lv);
    }
    mds_rset_scan_ud_t* u = (mds_rset_scan_ud_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->qlo = lo;
    u->qhi = hi;
    u->has_after = has_after;
    u->after = after;
    u->limit = limit;
    return mds_js_submit_job(ctx, tv, mds_rset_cid, 0, mds_rset_scan_work, mds_rset_scan_finish,
        mds_rset_scan_free, u, "RangeSet.scan");
}

static JSValue mds_rset_size_js(JSContext* ctx, JSValueConst tv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_rset_cid, 0, "RangeSet.size");
    if (!o)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, (int64_t)mds_rset_size(o->st));
}

static JSValue mds_rset_measure_js(JSContext* ctx, JSValueConst tv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_rset_cid, 0, "RangeSet.measure");
    if (!o)
        return JS_EXCEPTION;
    double m = 0.0;
    int rc = mds_rset_measure(o->st, &m);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "RangeSet.measure");
    return JS_NewFloat64(ctx, m);
}

static JSValue mds_rset_persist(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_rset_cid, "RangeSet.persist");
}

static JSValue mds_rset_verify(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_rset_cid, "RangeSet.verify");
}

static JSValue mds_rset_evict(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_rset_cid, "RangeSet.evictCold");
}

static JSValue mds_rset_compact(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_rset_cid, "RangeSet.compact");
}

static JSValue mds_rset_stats(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_rset_cid, "RangeSet.mmapStats");
}

static const JSCFunctionListEntry mds_rset_proto[] = {
    JS_CGETSET_DEF("size", mds_rset_size_js, NULL),
    JS_CGETSET_DEF("measure", mds_rset_measure_js, NULL),
    JS_CFUNC_MAGIC_DEF("add", 2, mds_rset_add_rm, 0),
    JS_CFUNC_MAGIC_DEF("remove", 2, mds_rset_add_rm, 1),
    JS_CFUNC_DEF("contains", 1, mds_rset_contains_js),
    JS_CFUNC_MAGIC_DEF("encloses", 2, mds_rset_pred, 0),
    JS_CFUNC_MAGIC_DEF("intersects", 2, mds_rset_pred, 1),
    JS_CFUNC_DEF("ranges", 0, mds_rset_ranges_js),
    JS_CFUNC_DEF("complement", 2, mds_rset_comp_js),
    JS_CFUNC_DEF("scan", 3, mds_rset_scan_js),
    JS_CFUNC_DEF("clear", 0, mds_rset_clear_js),
    JS_CFUNC_DEF("persist", 1, mds_rset_persist),
    JS_CFUNC_DEF("verify", 0, mds_rset_verify),
    JS_CFUNC_DEF("evictCold", 0, mds_rset_evict),
    JS_CFUNC_DEF("compact", 0, mds_rset_compact),
    JS_CFUNC_DEF("mmapStats", 0, mds_rset_stats),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "MmapRangeSet", JS_PROP_CONFIGURABLE),
};

static const JSCFunctionListEntry mds_rset_static[] = {
    JS_CFUNC_DEF("open", 1, mds_rset_open),
};

// ============================================================================
// TDigest
// ============================================================================

static JSValue mds_td_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "TDigest: expected a single options object");
    double delta = 100.0;
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc == 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "TDigest") < 0)
            return JS_EXCEPTION;
        JSValue cv = JS_GetPropertyStr(ctx, argv[0], "compression");
        if (JS_IsException(cv)) {
            mds_js_release_opts(ctx, ph, pv);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(cv)) {
            if (!JS_IsNumber(cv) || JS_ToFloat64(ctx, &delta, cv) < 0
                || !(delta >= MDS_TDIGEST_MIN_DELTA && delta <= MDS_TDIGEST_MAX_DELTA)) {
                JS_FreeValue(ctx, cv);
                mds_js_release_opts(ctx, ph, pv);
                return JS_ThrowRangeError(ctx, "TDigest: compression must be 10..10000");
            }
        }
        JS_FreeValue(ctx, cv);
    } else {
        memset(&opts, 0, sizeof(opts));
    }
    td_store_t* st = NULL;
    int rc = mds_td_ops_create_st(MDS_KIND_TDIGEST, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "TDigest");
    rc = mds_td_init(st, delta);
    if (rc != MDS_OK) {
        (void)td_store_close(st);
        return mds_js_throw(ctx, rc, "TDigest");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)td_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_td_ops;
    obj->kind = MDS_KIND_TDIGEST;
    return dyn_res_wrap(ctx, new_target, mds_td_cid, obj, mds_js_common_dispose);
}

static JSValue mds_td_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_TDIGEST, mds_td_cid, &mds_td_ops, mds_td_ops_open_st, mds_td_val_open, "TDigest.open");
}

static JSValue mds_td_add_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_td_cid, 1, "TDigest.add");
    if (!o)
        return JS_EXCEPTION;
    if (td_store_is_readonly(o->st))
        return mds_js_throw(ctx, MDS_ERR_RDONLY, "TDigest.add");
    double x = 0.0, w = 1.0;
    if (argc < 1 || !JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &x, argv[0]) < 0 || !isfinite(x))
        return JS_ThrowRangeError(ctx, "TDigest.add: value must be finite");
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        if (!JS_IsNumber(argv[1]) || JS_ToFloat64(ctx, &w, argv[1]) < 0 || !isfinite(w) || !(w > 0.0))
            return JS_ThrowRangeError(ctx, "TDigest.add: weight must be positive finite");
    }
    int rc = mds_td_add(o->st, x, w);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "TDigest.add");
    return JS_DupValue(ctx, tv);
}

typedef struct {
    double* vals;
    double* weights;
    size_t n;
} mds_td_am_ud_t;

static void mds_td_am_work(mds_async_job_t* j)
{
    mds_td_am_ud_t* u = (mds_td_am_ud_t*)j->udata;
    j->err = mds_td_add_many(j->obj->st, u->vals, u->weights, u->n);
}

static JSValue mds_td_am_finish(JSContext* ctx, mds_async_job_t* j)
{
    (void)ctx;
    (void)j;
    return JS_UNDEFINED;
}

static void mds_td_am_free(mds_async_job_t* j)
{
    mds_td_am_ud_t* u = (mds_td_am_ud_t*)j->udata;
    free(u->vals);
    free(u->weights);
    free(u);
}

static JSValue mds_td_add_many_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    {
        MDS_GET_OBJ(o, ctx, tv, mds_td_cid, 0, "TDigest.addMany");
        if (!o)
            return JS_EXCEPTION;
        if (td_store_is_readonly(o->st)) {
            JSValue funcs[2];
            JSValue p = JS_NewPromiseCapability(ctx, funcs);
            if (JS_IsException(p))
                return JS_EXCEPTION;
            (void)mds_js_throw(ctx, MDS_ERR_RDONLY, "TDigest.addMany");
            if (JS_HasUncatchableException(ctx)) {
                JS_FreeValue(ctx, funcs[0]);
                JS_FreeValue(ctx, funcs[1]);
                JS_FreeValue(ctx, p);
                return JS_EXCEPTION;
            }
            JSValue exc = JS_GetException(ctx);
            JSValue r = JS_Call(ctx, funcs[1], JS_UNDEFINED, 1, &exc);
            JS_FreeValue(ctx, r);
            JS_FreeValue(ctx, exc);
            JS_FreeValue(ctx, funcs[0]);
            JS_FreeValue(ctx, funcs[1]);
            return p;
        }
    }
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "TDigest.addMany: values required");
    double* vals = NULL;
    double* weights = NULL;
    size_t n = 0, wn = 0;
    if (mds_js_extract_f64_array(ctx, argv[0], &vals, &n, "TDigest.addMany") < 0)
        return JS_EXCEPTION;
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        if (mds_js_extract_f64_array(ctx, argv[1], &weights, &wn, "TDigest.addMany") < 0) {
            free(vals);
            return JS_EXCEPTION;
        }
        if (wn != n) {
            free(vals);
            free(weights);
            return JS_ThrowRangeError(ctx, "TDigest.addMany: values and weights must have same length");
        }
    }
    mds_td_am_ud_t* u = (mds_td_am_ud_t*)calloc(1, sizeof(*u));
    if (!u) {
        free(vals);
        free(weights);
        return JS_ThrowOutOfMemory(ctx);
    }
    u->vals = vals;
    u->weights = weights;
    u->n = n;
    return mds_js_submit_job(ctx, tv, mds_td_cid, 1, mds_td_am_work, mds_td_am_finish,
        mds_td_am_free, u, "TDigest.addMany");
}

static JSValue mds_td_q_one(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    const char* who = magic ? "TDigest.cdf" : "TDigest.quantile";
    MDS_GET_OBJ(o, ctx, tv, mds_td_cid, 0, who);
    if (!o)
        return JS_EXCEPTION;
    double q = 0.0;
    if (argc < 1 || !JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &q, argv[0]) < 0 || isnan(q))
        return JS_ThrowTypeError(ctx, "%s: argument must be a non-NaN number", who);
    double out = 0.0;
    int rc = magic ? mds_td_cdf(o->st, q, &out) : mds_td_quantile(o->st, q, &out);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, who);
    return JS_NewFloat64(ctx, out);
}

typedef struct {
    double* qs;
    double* out;
    size_t n;
    int is_cdf;
    int pad0;
} mds_td_qm_ud_t;

static void mds_td_qm_work(mds_async_job_t* j)
{
    mds_td_qm_ud_t* u = (mds_td_qm_ud_t*)j->udata;
    u->out = (double*)malloc((u->n ? u->n : 1u) * sizeof(double));
    if (!u->out) {
        j->err = MDS_ERR_OOM;
        return;
    }
    j->err = u->is_cdf ? mds_td_cdfs(j->obj->st, u->qs, u->out, u->n)
                       : mds_td_quantiles(j->obj->st, u->qs, u->out, u->n);
}

static JSValue mds_td_qm_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_td_qm_ud_t* u = (mds_td_qm_ud_t*)j->udata;
    double* out = u->out;
    u->out = NULL;
    return mds_js_take_ta(ctx, out, u->n * sizeof(double), "Float64Array");
}

static void mds_td_qm_free(mds_async_job_t* j)
{
    mds_td_qm_ud_t* u = (mds_td_qm_ud_t*)j->udata;
    free(u->qs);
    free(u->out);
    free(u);
}

static JSValue mds_td_q_many(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    const char* who = magic ? "TDigest.cdfs" : "TDigest.quantiles";
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "%s: array required", who);
    double* qs = NULL;
    size_t n = 0;
    if (mds_js_extract_f64_array(ctx, argv[0], &qs, &n, who) < 0)
        return JS_EXCEPTION;
    mds_td_qm_ud_t* u = (mds_td_qm_ud_t*)calloc(1, sizeof(*u));
    if (!u) {
        free(qs);
        return JS_ThrowOutOfMemory(ctx);
    }
    u->is_cdf = magic;
    u->qs = qs;
    u->n = n;
    return mds_js_submit_job(ctx, tv, mds_td_cid, 0, mds_td_qm_work, mds_td_qm_finish, mds_td_qm_free, u, who);
}

static JSValue mds_td_merge_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(dst, ctx, tv, mds_td_cid, 1, "TDigest.merge");
    if (!dst)
        return JS_EXCEPTION;
    if (td_store_is_readonly(dst->st))
        return mds_js_throw(ctx, MDS_ERR_RDONLY, "TDigest.merge");
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "TDigest.merge: other TDigest required");
    MDS_GET_OBJ(src, ctx, argv[0], mds_td_cid, 0, "TDigest.merge");
    if (!src)
        return JS_EXCEPTION;
    int rc = mds_td_merge(dst->st, src->st);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "TDigest.merge");
    return JS_DupValue(ctx, tv);
}

static JSValue mds_td_clear_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_td_cid, 1, "TDigest.clear");
    if (!o)
        return JS_EXCEPTION;
    int rc = mds_td_clear(o->st);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "TDigest.clear");
    return JS_DupValue(ctx, tv);
}

static JSValue mds_td_getter(JSContext* ctx, JSValueConst tv, int magic)
{
    MDS_GET_OBJ(o, ctx, tv, mds_td_cid, 0, "TDigest");
    if (!o)
        return JS_EXCEPTION;
    const mds_td_smeta_t* sm = (const mds_td_smeta_t*)td_store_smeta_const(o->st);
    switch (magic) {
    case 0:
        return JS_NewFloat64(ctx, sm->total);
    case 1:
        return sm->total > 0.0 ? JS_NewFloat64(ctx, sm->min) : JS_UNDEFINED;
    case 2:
        return sm->total > 0.0 ? JS_NewFloat64(ctx, sm->max) : JS_UNDEFINED;
    case 3:
        return sm->total > 0.0 ? JS_NewFloat64(ctx, sm->sum / sm->total) : JS_UNDEFINED;
    case 4: {
        uint32_t cn = 0;
        int rc = mds_td_centroid_count(o->st, &cn);
        if (rc != MDS_OK)
            return mds_js_throw(ctx, rc, "TDigest.centroids");
        return JS_NewUint32(ctx, cn);
    }
    case 5:
        return JS_NewFloat64(ctx, sm->delta);
    default:
        return JS_UNDEFINED;
    }
}

static JSValue mds_td_persist(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_td_cid, "TDigest.persist");
}

static JSValue mds_td_verify(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_td_cid, "TDigest.verify");
}

static JSValue mds_td_evict(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_td_cid, "TDigest.evictCold");
}

static JSValue mds_td_compact_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_td_cid, "TDigest.compact");
}

static JSValue mds_td_stats(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_td_cid, "TDigest.mmapStats");
}

static const JSCFunctionListEntry mds_td_proto[] = {
    JS_CGETSET_MAGIC_DEF("count", mds_td_getter, NULL, 0),
    JS_CGETSET_MAGIC_DEF("min", mds_td_getter, NULL, 1),
    JS_CGETSET_MAGIC_DEF("max", mds_td_getter, NULL, 2),
    JS_CGETSET_MAGIC_DEF("mean", mds_td_getter, NULL, 3),
    JS_CGETSET_MAGIC_DEF("centroids", mds_td_getter, NULL, 4),
    JS_CGETSET_MAGIC_DEF("compression", mds_td_getter, NULL, 5),
    JS_CFUNC_DEF("add", 2, mds_td_add_js),
    JS_CFUNC_DEF("addMany", 2, mds_td_add_many_js),
    JS_CFUNC_MAGIC_DEF("quantile", 1, mds_td_q_one, 0),
    JS_CFUNC_MAGIC_DEF("quantiles", 1, mds_td_q_many, 0),
    JS_CFUNC_MAGIC_DEF("cdf", 1, mds_td_q_one, 1),
    JS_CFUNC_MAGIC_DEF("cdfs", 1, mds_td_q_many, 1),
    JS_CFUNC_DEF("merge", 1, mds_td_merge_js),
    JS_CFUNC_DEF("clear", 0, mds_td_clear_js),
    JS_CFUNC_DEF("persist", 1, mds_td_persist),
    JS_CFUNC_DEF("verify", 0, mds_td_verify),
    JS_CFUNC_DEF("evictCold", 0, mds_td_evict),
    JS_CFUNC_DEF("compact", 0, mds_td_compact_js),
    JS_CFUNC_DEF("mmapStats", 0, mds_td_stats),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "MmapTDigest", JS_PROP_CONFIGURABLE),
};

static const JSCFunctionListEntry mds_td_static[] = {
    JS_CFUNC_DEF("open", 1, mds_td_open),
};

static JSClassDef mds_rs_class = { "RStarTree", .finalizer = dyn_res_finalizer };
static JSClassDef mds_rset_class = { "RangeSet", .finalizer = dyn_res_finalizer };
static JSClassDef mds_td_class = { "TDigest", .finalizer = dyn_res_finalizer };

int mds_rstar_register(JSContext* ctx, JSModuleDef* m)
{
    if (dyn_register_class_static(ctx, m, &mds_rs_cid, &mds_rs_class,
            mds_rs_proto, countof(mds_rs_proto), mds_rs_static, countof(mds_rs_static),
            mds_rs_ctor, "RStarTree") < 0)
        return -1;
    if (dyn_register_class_static(ctx, m, &mds_rset_cid, &mds_rset_class,
            mds_rset_proto, countof(mds_rset_proto), mds_rset_static, countof(mds_rset_static),
            mds_rset_ctor, "RangeSet") < 0)
        return -1;
    return dyn_register_class_static(ctx, m, &mds_td_cid, &mds_td_class,
        mds_td_proto, countof(mds_td_proto), mds_td_static, countof(mds_td_static),
        mds_td_ctor, "TDigest");
}

#endif
