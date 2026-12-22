#include "mmapds-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

#include <math.h>
#include <stdlib.h>

static JSClassID mds_rmap_cid;
static JSClassID mds_ivt_cid;
static JSClassID mds_zset_cid;

// =========================================================================
// RangeMap
// =========================================================================

static JSValue mds_rmap_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc >= 1 && mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "RangeMap") < 0)
        return JS_EXCEPTION;
    if (argc < 1)
        memset(&opts, 0, sizeof(opts));
    mds_store_t* st = NULL;
    int rc = mds_store_create(MDS_KIND_RANGEMAP, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "RangeMap");
    rc = mds_rmap_init(st);
    if (rc != MDS_OK) {
        (void)mds_store_close(st);
        return mds_js_throw(ctx, rc, "RangeMap");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)mds_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->kind = MDS_KIND_RANGEMAP;
    return dyn_res_wrap(ctx, new_target, mds_rmap_cid, obj, mds_js_common_dispose);
}

static JSValue mds_rmap_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_RANGEMAP, mds_rmap_cid, "RangeMap.open");
}

static JSValue mds_rmap_put_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_rmap_cid, 1, "RangeMap.put");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 3)
        return JS_ThrowTypeError(ctx, "RangeMap.put: lo, hi, value required");
    double lo = 0.0, hi = 0.0;
    if (!JS_IsNumber(argv[0]) || !JS_IsNumber(argv[1]) || JS_ToFloat64(ctx, &lo, argv[0]) < 0
        || JS_ToFloat64(ctx, &hi, argv[1]) < 0 || isnan(lo) || isnan(hi))
        return JS_ThrowRangeError(ctx, "RangeMap.put: lo and hi must be non-NaN numbers");
    dval_t dv = dval_undef();
    if (mds_js_to_dval(ctx, o->st, mds_rmap_blob_part_ptr(o->st), argv[2], &dv) < 0)
        return JS_EXCEPTION;
    int rc = mds_rmap_put(o->st, lo, hi, dv);
    if (rc != MDS_OK) {
        if (dval_is_ref(dv))
            dval_release(o->st, dv);
        return mds_js_throw(ctx, rc, "RangeMap.put");
    }
    return JS_DupValue(ctx, tv);
}

static JSValue mds_rmap_get_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_rmap_cid, 0, "RangeMap.get");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_UNDEFINED;
    double x = 0.0;
    if (!JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &x, argv[0]) < 0 || isnan(x))
        return JS_UNDEFINED;
    dval_t dv = dval_undef();
    int fnd = 0;
    int rc = mds_rmap_get(o->st, x, &dv, &fnd);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "RangeMap.get");
    return fnd ? mds_dval_to_js(ctx, o->st, dv) : JS_UNDEFINED;
}

static JSValue mds_rmap_rem_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_rmap_cid, 1, "RangeMap.remove");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "RangeMap.remove: lo and hi required");
    double lo = 0.0, hi = 0.0;
    if (!JS_IsNumber(argv[0]) || !JS_IsNumber(argv[1]) || JS_ToFloat64(ctx, &lo, argv[0]) < 0
        || JS_ToFloat64(ctx, &hi, argv[1]) < 0 || isnan(lo) || isnan(hi))
        return JS_ThrowRangeError(ctx, "RangeMap.remove: lo and hi must be non-NaN numbers");
    int rc = mds_rmap_remove(o->st, lo, hi);
    return rc == MDS_OK ? JS_DupValue(ctx, tv) : mds_js_throw(ctx, rc, "RangeMap.remove");
}

static JSValue mds_rmap_entries_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_rmap_cid, 0, "RangeMap.entries");
    if (!o)
        return JS_EXCEPTION;
    mds_rmap_entry_t* items = NULL;
    size_t n = 0u;
    int rc = mds_rmap_entries(o->st, &items, &n);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "RangeMap.entries");
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) {
        free(items);
        return JS_EXCEPTION;
    }
    for (size_t i = 0; i < n; i++) {
        JSValue tup = JS_NewArray(ctx);
        JSValue vv = mds_dval_to_js(ctx, o->st, items[i].val);
        if (JS_IsException(tup) || JS_IsException(vv)) {
            JS_FreeValue(ctx, tup);
            JS_FreeValue(ctx, vv);
            JS_FreeValue(ctx, arr);
            free(items);
            return JS_EXCEPTION;
        }
        JS_SetPropertyUint32(ctx, tup, 0, JS_NewFloat64(ctx, items[i].lo));
        JS_SetPropertyUint32(ctx, tup, 1, JS_NewFloat64(ctx, items[i].hi));
        JS_SetPropertyUint32(ctx, tup, 2, vv);
        JS_SetPropertyUint32(ctx, arr, (uint32_t)i, tup);
    }
    free(items);
    return arr;
}

static JSValue mds_rmap_clear_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_rmap_cid, 1, "RangeMap.clear");
    if (!o)
        return JS_EXCEPTION;
    int rc = mds_rmap_clear(o->st);
    return rc == MDS_OK ? JS_UNDEFINED : mds_js_throw(ctx, rc, "RangeMap.clear");
}

static JSValue mds_rmap_size_get(JSContext* ctx, JSValueConst tv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_rmap_cid, 0, "RangeMap");
    if (!o)
        return JS_EXCEPTION;
    return JS_NewFloat64(ctx, (double)mds_rmap_size(o->st));
}

static JSValue mds_rmap_persist(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_rmap_cid, "RangeMap.persist");
}
static JSValue mds_rmap_verify(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_rmap_cid, "RangeMap.verify");
}
static JSValue mds_rmap_evict(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_rmap_cid, "RangeMap.evictCold");
}
static JSValue mds_rmap_compact(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_rmap_cid, "RangeMap.compact");
}
static JSValue mds_rmap_stats(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_rmap_cid, "RangeMap.stats");
}

static const JSCFunctionListEntry mds_rmap_proto[] = {
    JS_CFUNC_DEF("put", 3, mds_rmap_put_fn),
    JS_CFUNC_DEF("get", 1, mds_rmap_get_fn),
    JS_CFUNC_DEF("remove", 2, mds_rmap_rem_fn),
    JS_CFUNC_DEF("entries", 0, mds_rmap_entries_fn),
    JS_CFUNC_DEF("clear", 0, mds_rmap_clear_fn),
    JS_CFUNC_DEF("persist", 1, mds_rmap_persist),
    JS_CFUNC_DEF("verify", 0, mds_rmap_verify),
    JS_CFUNC_DEF("evictCold", 0, mds_rmap_evict),
    JS_CFUNC_DEF("compact", 0, mds_rmap_compact),
    JS_CFUNC_DEF("stats", 0, mds_rmap_stats),
    JS_CGETSET_DEF("size", mds_rmap_size_get, NULL),
};
static const JSCFunctionListEntry mds_rmap_static[] = { JS_CFUNC_DEF("open", 2, mds_rmap_open) };
static JSClassDef mds_rmap_cls = { "RangeMap", .finalizer = dyn_res_finalizer };

// =========================================================================
// IntervalTree
// =========================================================================

static JSValue mds_ivt_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc >= 1 && mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "IntervalTree") < 0)
        return JS_EXCEPTION;
    if (argc < 1)
        memset(&opts, 0, sizeof(opts));
    mds_store_t* st = NULL;
    int rc = mds_store_create(MDS_KIND_INTERVALTREE, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "IntervalTree");
    rc = mds_ivt_init(st);
    if (rc != MDS_OK) {
        (void)mds_store_close(st);
        return mds_js_throw(ctx, rc, "IntervalTree");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)mds_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->kind = MDS_KIND_INTERVALTREE;
    return dyn_res_wrap(ctx, new_target, mds_ivt_cid, obj, mds_js_common_dispose);
}

static JSValue mds_ivt_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_INTERVALTREE, mds_ivt_cid, "IntervalTree.open");
}

static JSValue mds_ivt_ins_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ivt_cid, 1, "IntervalTree.insert");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 3)
        return JS_ThrowTypeError(ctx, "IntervalTree.insert: lo, hi, value required");
    double lo = 0.0, hi = 0.0;
    if (!JS_IsNumber(argv[0]) || !JS_IsNumber(argv[1]) || JS_ToFloat64(ctx, &lo, argv[0]) < 0
        || JS_ToFloat64(ctx, &hi, argv[1]) < 0 || isnan(lo) || isnan(hi) || lo > hi)
        return JS_ThrowRangeError(ctx, "IntervalTree.insert: invalid interval [lo, hi]");
    dval_t dv = dval_undef();
    if (mds_js_to_dval(ctx, o->st, mds_ivt_blob_part_ptr(o->st), argv[2], &dv) < 0)
        return JS_EXCEPTION;
    int rc = mds_ivt_insert(o->st, lo, hi, dv);
    if (rc != MDS_OK) {
        if (dval_is_ref(dv))
            dval_release(o->st, dv);
        return mds_js_throw(ctx, rc, "IntervalTree.insert");
    }
    return JS_DupValue(ctx, tv);
}

typedef struct {
    double lo;
    double hi;
    mds_ivt_entry_t* items;
    size_t n;
} mds_ivt_q_t;

static void mds_ivt_q_work(mds_async_job_t* job)
{
    mds_ivt_q_t* u = (mds_ivt_q_t*)job->udata;
    job->err = mds_ivt_overlapping(job->obj->st, u->lo, u->hi, &u->items, &u->n);
}

static JSValue mds_ivt_q_finish(JSContext* ctx, mds_async_job_t* job)
{
    mds_ivt_q_t* u = (mds_ivt_q_t*)job->udata;
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return JS_EXCEPTION;
    for (size_t i = 0; i < u->n; i++) {
        JSValue tup = JS_NewArray(ctx);
        JSValue vv = mds_dval_to_js(ctx, job->obj->st, u->items[i].val);
        if (JS_IsException(tup) || JS_IsException(vv)) {
            JS_FreeValue(ctx, tup);
            JS_FreeValue(ctx, vv);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        JS_SetPropertyUint32(ctx, tup, 0, JS_NewFloat64(ctx, u->items[i].lo));
        JS_SetPropertyUint32(ctx, tup, 1, JS_NewFloat64(ctx, u->items[i].hi));
        JS_SetPropertyUint32(ctx, tup, 2, vv);
        JS_SetPropertyUint32(ctx, arr, (uint32_t)i, tup);
    }
    return arr;
}

static void mds_ivt_q_free(mds_async_job_t* job)
{
    mds_ivt_q_t* u = (mds_ivt_q_t*)job->udata;
    if (u) {
        free(u->items);
        free(u);
    }
}

static JSValue mds_ivt_ov_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "IntervalTree.overlapping: lo and hi required");
    double lo = 0.0, hi = 0.0;
    if (!JS_IsNumber(argv[0]) || !JS_IsNumber(argv[1]) || JS_ToFloat64(ctx, &lo, argv[0]) < 0
        || JS_ToFloat64(ctx, &hi, argv[1]) < 0)
        return JS_ThrowTypeError(ctx, "IntervalTree.overlapping: lo and hi must be numbers");
    mds_ivt_q_t* u = (mds_ivt_q_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->lo = lo;
    u->hi = hi;
    return mds_js_submit_job(ctx, tv, mds_ivt_cid, 0, mds_ivt_q_work, mds_ivt_q_finish, mds_ivt_q_free, u,
        "IntervalTree.overlapping");
}

static JSValue mds_ivt_at_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "IntervalTree.at: x required");
    double x = 0.0;
    if (!JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &x, argv[0]) < 0)
        return JS_ThrowTypeError(ctx, "IntervalTree.at: x must be a number");
    mds_ivt_q_t* u = (mds_ivt_q_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->lo = x;
    u->hi = x;
    return mds_js_submit_job(ctx, tv, mds_ivt_cid, 0, mds_ivt_q_work, mds_ivt_q_finish, mds_ivt_q_free, u,
        "IntervalTree.at");
}

static JSValue mds_ivt_clear_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_ivt_cid, 1, "IntervalTree.clear");
    if (!o)
        return JS_EXCEPTION;
    int rc = mds_ivt_clear(o->st);
    return rc == MDS_OK ? JS_UNDEFINED : mds_js_throw(ctx, rc, "IntervalTree.clear");
}

static JSValue mds_ivt_size_get(JSContext* ctx, JSValueConst tv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ivt_cid, 0, "IntervalTree");
    if (!o)
        return JS_EXCEPTION;
    return JS_NewFloat64(ctx, (double)mds_ivt_size(o->st));
}

static JSValue mds_ivt_persist(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_ivt_cid, "IntervalTree.persist");
}
static JSValue mds_ivt_verify(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_ivt_cid, "IntervalTree.verify");
}
static JSValue mds_ivt_evict(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_ivt_cid, "IntervalTree.evictCold");
}
static JSValue mds_ivt_compact(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_ivt_cid, "IntervalTree.compact");
}
static JSValue mds_ivt_stats(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_ivt_cid, "IntervalTree.stats");
}

static const JSCFunctionListEntry mds_ivt_proto[] = {
    JS_CFUNC_DEF("insert", 3, mds_ivt_ins_fn),
    JS_CFUNC_DEF("overlapping", 2, mds_ivt_ov_fn),
    JS_CFUNC_DEF("at", 1, mds_ivt_at_fn),
    JS_CFUNC_DEF("clear", 0, mds_ivt_clear_fn),
    JS_CFUNC_DEF("persist", 1, mds_ivt_persist),
    JS_CFUNC_DEF("verify", 0, mds_ivt_verify),
    JS_CFUNC_DEF("evictCold", 0, mds_ivt_evict),
    JS_CFUNC_DEF("compact", 0, mds_ivt_compact),
    JS_CFUNC_DEF("stats", 0, mds_ivt_stats),
    JS_CGETSET_DEF("size", mds_ivt_size_get, NULL),
};
static const JSCFunctionListEntry mds_ivt_static[] = { JS_CFUNC_DEF("open", 2, mds_ivt_open) };
static JSClassDef mds_ivt_cls = { "IntervalTree", .finalizer = dyn_res_finalizer };

// =========================================================================
// ZSet (Redis-style sorted set)
// =========================================================================

static JSValue mds_zset_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc >= 1 && mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "ZSet") < 0)
        return JS_EXCEPTION;
    if (argc < 1)
        memset(&opts, 0, sizeof(opts));
    mds_store_t* st = NULL;
    int rc = mds_store_create(MDS_KIND_ZSET, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "ZSet");
    rc = mds_zset_init(st);
    if (rc != MDS_OK) {
        (void)mds_store_close(st);
        return mds_js_throw(ctx, rc, "ZSet");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)mds_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->kind = MDS_KIND_ZSET;
    return dyn_res_wrap(ctx, new_target, mds_zset_cid, obj, mds_js_common_dispose);
}

static JSValue mds_zset_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_ZSET, mds_zset_cid, "ZSet.open");
}

static JSValue mds_zs_entries_to_js(JSContext* ctx, mds_store_t* st, const mds_zset_entry_t* items, size_t n)
{
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return JS_EXCEPTION;
    for (size_t i = 0; i < n; i++) {
        JSValue pair = JS_NewArray(ctx);
        JSValue ms = mds_dval_to_js(ctx, st, items[i].member);
        if (JS_IsException(pair) || JS_IsException(ms)) {
            JS_FreeValue(ctx, pair);
            JS_FreeValue(ctx, ms);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        JS_SetPropertyUint32(ctx, pair, 0, ms);
        JS_SetPropertyUint32(ctx, pair, 1, JS_NewFloat64(ctx, items[i].score));
        JS_SetPropertyUint32(ctx, arr, (uint32_t)i, pair);
    }
    return arr;
}

static JSValue mds_zset_add_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_zset_cid, 1, "ZSet.add");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "ZSet.add: member and score required");
    size_t ml = 0u;
    const char* ms = JS_ToCStringLen(ctx, &ml, argv[0]);
    if (!ms)
        return JS_EXCEPTION;
    double sc = 0.0;
    if (!JS_IsNumber(argv[1]) || JS_ToFloat64(ctx, &sc, argv[1]) < 0 || isnan(sc)) {
        JS_FreeCString(ctx, ms);
        return JS_ThrowTypeError(ctx, "ZSet.add: score must be a non-NaN number");
    }
    int is_new = 0;
    int rc = mds_zset_add(o->st, ms, ml, sc, &is_new);
    JS_FreeCString(ctx, ms);
    return rc == MDS_OK ? JS_NewBool(ctx, is_new) : mds_js_throw(ctx, rc, "ZSet.add");
}

static JSValue mds_zset_incr_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_zset_cid, 1, "ZSet.incrBy");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "ZSet.incrBy: member and delta required");
    size_t ml = 0u;
    const char* ms = JS_ToCStringLen(ctx, &ml, argv[0]);
    if (!ms)
        return JS_EXCEPTION;
    double d = 0.0;
    if (!JS_IsNumber(argv[1]) || JS_ToFloat64(ctx, &d, argv[1]) < 0 || isnan(d)) {
        JS_FreeCString(ctx, ms);
        return JS_ThrowTypeError(ctx, "ZSet.incrBy: delta must be a non-NaN number");
    }
    double out = 0.0;
    int rc = mds_zset_incr_by(o->st, ms, ml, d, &out);
    JS_FreeCString(ctx, ms);
    return rc == MDS_OK ? JS_NewFloat64(ctx, out) : mds_js_throw(ctx, rc, "ZSet.incrBy");
}

static JSValue mds_zset_shd_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    MDS_GET_OBJ(o, ctx, tv, mds_zset_cid, magic == 2, "ZSet");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return magic == 0 ? JS_UNDEFINED : JS_FALSE;
    size_t ml = 0u;
    const char* ms = JS_ToCStringLen(ctx, &ml, argv[0]);
    if (!ms)
        return JS_EXCEPTION;
    if (magic == 2) {
        int ex = 0;
        int rc = mds_zset_del(o->st, ms, ml, &ex);
        JS_FreeCString(ctx, ms);
        return rc == MDS_OK ? JS_NewBool(ctx, ex) : mds_js_throw(ctx, rc, "ZSet.delete");
    }
    double sc = 0.0;
    int fnd = 0;
    int rc = mds_zset_score(o->st, ms, ml, &sc, &fnd);
    JS_FreeCString(ctx, ms);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "ZSet");
    if (magic == 1)
        return JS_NewBool(ctx, fnd);
    return fnd ? JS_NewFloat64(ctx, sc) : JS_UNDEFINED;
}

static JSValue mds_zset_rank_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int rev)
{
    MDS_GET_OBJ(o, ctx, tv, mds_zset_cid, 0, "ZSet.rank");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_UNDEFINED;
    size_t ml = 0u;
    const char* ms = JS_ToCStringLen(ctx, &ml, argv[0]);
    if (!ms)
        return JS_EXCEPTION;
    uint64_t r = 0u;
    int fnd = 0;
    int rc = mds_zset_rank(o->st, ms, ml, rev, &r, &fnd);
    JS_FreeCString(ctx, ms);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "ZSet.rank");
    return fnd ? JS_NewFloat64(ctx, (double)r) : JS_UNDEFINED;
}

static JSValue mds_zset_at_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_zset_cid, 0, "ZSet.at");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_UNDEFINED;
    double di = 0.0;
    if (!JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &di, argv[0]) < 0
        || !isfinite(di) || di != floor(di) || di < -9007199254740991.0 || di > 9007199254740991.0)
        return JS_UNDEFINED;
    int64_t idx = (int64_t)di;
    uint64_t sz = mds_zset_size(o->st);
    if (idx < 0)
        idx += (int64_t)sz;
    if (idx < 0 || (uint64_t)idx >= sz)
        return JS_UNDEFINED;
    dval_t mem = dval_undef();
    double sc = 0.0;
    int fnd = 0;
    int rc = mds_zset_at(o->st, (uint64_t)idx, &mem, &sc, &fnd);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "ZSet.at");
    if (!fnd)
        return JS_UNDEFINED;
    JSValue pair = JS_NewArray(ctx);
    JSValue ms = mds_dval_to_js(ctx, o->st, mem);
    if (JS_IsException(pair) || JS_IsException(ms)) {
        JS_FreeValue(ctx, pair);
        JS_FreeValue(ctx, ms);
        return JS_EXCEPTION;
    }
    JS_SetPropertyUint32(ctx, pair, 0, ms);
    JS_SetPropertyUint32(ctx, pair, 1, JS_NewFloat64(ctx, sc));
    return pair;
}

static int mds_zset_norm_span(int64_t sz, int64_t s, int64_t e, uint64_t* out_s, uint64_t* out_e)
{
    if (sz <= 0)
        return 0;
    if (s < 0)
        s += sz;
    if (e < 0)
        e += sz;
    if (s < 0)
        s = 0;
    if (e >= sz)
        e = sz - 1;
    if (s > e || s >= sz)
        return 0;
    *out_s = (uint64_t)s;
    *out_e = (uint64_t)e;
    return 1;
}

static JSValue mds_zset_range_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_zset_cid, 0, "ZSet.range");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "ZSet.range: start and stop required");
    double ds = 0.0, de = 0.0;
    if (JS_ToFloat64(ctx, &ds, argv[0]) < 0 || JS_ToFloat64(ctx, &de, argv[1]) < 0)
        return JS_EXCEPTION;
    if (!isfinite(ds) || !isfinite(de) || ds != floor(ds) || de != floor(de)
        || ds < -9007199254740991.0 || ds > 9007199254740991.0
        || de < -9007199254740991.0 || de > 9007199254740991.0)
        return JS_NewArray(ctx);
    int64_t s = (int64_t)ds, e = (int64_t)de;
    int rev = 0;
    if (argc >= 3 && JS_IsObject(argv[2]) && !JS_IsNull(argv[2])) {
        JSValue rv = JS_GetPropertyStr(ctx, argv[2], "reverse");
        if (JS_IsException(rv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(rv) && JS_ToBool(ctx, rv) > 0)
            rev = 1;
        JS_FreeValue(ctx, rv);
    }
    uint64_t us = 0u, ue = 0u;
    if (!mds_zset_norm_span((int64_t)mds_zset_size(o->st), s, e, &us, &ue))
        return JS_NewArray(ctx);
    mds_zset_entry_t* items = NULL;
    size_t n = 0u;
    int rc = mds_zset_range_rank(o->st, us, ue, rev, &items, &n);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "ZSet.range");
    JSValue arr = mds_zs_entries_to_js(ctx, o->st, items, n);
    free(items);
    return arr;
}

static JSValue mds_zset_entries_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_zset_cid, 0, "ZSet.entries");
    if (!o)
        return JS_EXCEPTION;
    uint64_t sz = mds_zset_size(o->st);
    if (sz == 0u)
        return JS_NewArray(ctx);
    mds_zset_entry_t* items = NULL;
    size_t n = 0u;
    int rc = mds_zset_range_rank(o->st, 0u, sz - 1u, 0, &items, &n);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "ZSet.entries");
    JSValue arr = mds_zs_entries_to_js(ctx, o->st, items, n);
    free(items);
    return arr;
}

static JSValue mds_zset_rbs_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_zset_cid, 0, "ZSet.rangeByScore");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "ZSet.rangeByScore: min and max required");
    double lo = 0.0, hi = 0.0;
    if (JS_ToFloat64(ctx, &lo, argv[0]) < 0 || JS_ToFloat64(ctx, &hi, argv[1]) < 0)
        return JS_EXCEPTION;
    size_t offset = 0u, limit = SIZE_MAX;
    int rev = 0;
    if (argc >= 3 && JS_IsObject(argv[2]) && !JS_IsNull(argv[2])) {
        JSValue ov = JS_GetPropertyStr(ctx, argv[2], "offset");
        if (JS_IsException(ov))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(ov)) {
            int64_t x = 0;
            if (JS_ToInt64(ctx, &x, ov) < 0) {
                JS_FreeValue(ctx, ov);
                return JS_EXCEPTION;
            }
            if (x > 0)
                offset = (size_t)x;
        }
        JS_FreeValue(ctx, ov);
        JSValue lv = JS_GetPropertyStr(ctx, argv[2], "limit");
        if (JS_IsException(lv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(lv)) {
            int64_t x = 0;
            if (JS_ToInt64(ctx, &x, lv) < 0) {
                JS_FreeValue(ctx, lv);
                return JS_EXCEPTION;
            }
            if (x < 0) {
                JS_FreeValue(ctx, lv);
                return JS_ThrowRangeError(ctx, "ZSet.rangeByScore: limit must be >= 0");
            }
            limit = (size_t)x;
        }
        JS_FreeValue(ctx, lv);
        JSValue rv = JS_GetPropertyStr(ctx, argv[2], "reverse");
        if (JS_IsException(rv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(rv) && JS_ToBool(ctx, rv) > 0)
            rev = 1;
        JS_FreeValue(ctx, rv);
    }
    mds_zset_entry_t* items = NULL;
    size_t n = 0u;
    int rc = mds_zset_range_score(o->st, lo, hi, offset, limit, rev, &items, &n);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "ZSet.rangeByScore");
    JSValue arr = mds_zs_entries_to_js(ctx, o->st, items, n);
    free(items);
    return arr;
}

static JSValue mds_zset_cbs_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_zset_cid, 0, "ZSet.countByScore");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "ZSet.countByScore: min and max required");
    double lo = 0.0, hi = 0.0;
    if (JS_ToFloat64(ctx, &lo, argv[0]) < 0 || JS_ToFloat64(ctx, &hi, argv[1]) < 0)
        return JS_EXCEPTION;
    uint64_t cnt = 0u;
    int rc = mds_zset_count_score(o->st, lo, hi, &cnt);
    return rc == MDS_OK ? JS_NewFloat64(ctx, (double)cnt) : mds_js_throw(ctx, rc, "ZSet.countByScore");
}

static JSValue mds_zset_rem_sc_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_zset_cid, 1, "ZSet.removeRangeByScore");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "ZSet.removeRangeByScore: min and max required");
    double lo = 0.0, hi = 0.0;
    if (JS_ToFloat64(ctx, &lo, argv[0]) < 0 || JS_ToFloat64(ctx, &hi, argv[1]) < 0)
        return JS_EXCEPTION;
    uint64_t rem = 0u;
    int rc = mds_zset_rem_score(o->st, lo, hi, &rem);
    return rc == MDS_OK ? JS_NewFloat64(ctx, (double)rem) : mds_js_throw(ctx, rc, "ZSet.removeRangeByScore");
}

static JSValue mds_zset_rem_rk_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_zset_cid, 1, "ZSet.removeRangeByRank");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "ZSet.removeRangeByRank: start and stop required");
    double ds = 0.0, de = 0.0;
    if (JS_ToFloat64(ctx, &ds, argv[0]) < 0 || JS_ToFloat64(ctx, &de, argv[1]) < 0)
        return JS_EXCEPTION;
    if (!isfinite(ds) || !isfinite(de) || ds != floor(ds) || de != floor(de)
        || ds < -9007199254740991.0 || ds > 9007199254740991.0
        || de < -9007199254740991.0 || de > 9007199254740991.0)
        return JS_NewInt32(ctx, 0);
    int64_t s = (int64_t)ds, e = (int64_t)de;
    uint64_t us = 0u, ue = 0u;
    if (!mds_zset_norm_span((int64_t)mds_zset_size(o->st), s, e, &us, &ue))
        return JS_NewInt32(ctx, 0);
    uint64_t rem = 0u;
    int rc = mds_zset_rem_rank(o->st, us, ue, &rem);
    return rc == MDS_OK ? JS_NewFloat64(ctx, (double)rem) : mds_js_throw(ctx, rc, "ZSet.removeRangeByRank");
}

static JSValue mds_zset_pop_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int is_max)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_zset_cid, 1, is_max ? "ZSet.popMax" : "ZSet.popMin");
    if (!o)
        return JS_EXCEPTION;
    dval_t mem = dval_undef();
    double sc = 0.0;
    int ok = 0;
    int rc = mds_zset_pop(o->st, is_max, &mem, &sc, &ok);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "ZSet.pop");
    if (!ok)
        return JS_UNDEFINED;
    JSValue ms = mds_dval_to_js(ctx, o->st, mem);
    if (dval_is_ref(mem))
        dval_release(o->st, mem);
    JSValue pair = JS_NewArray(ctx);
    if (JS_IsException(ms) || JS_IsException(pair)) {
        JS_FreeValue(ctx, ms);
        JS_FreeValue(ctx, pair);
        return JS_EXCEPTION;
    }
    JS_SetPropertyUint32(ctx, pair, 0, ms);
    JS_SetPropertyUint32(ctx, pair, 1, JS_NewFloat64(ctx, sc));
    return pair;
}

static JSValue mds_zset_clear_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_zset_cid, 1, "ZSet.clear");
    if (!o)
        return JS_EXCEPTION;
    int rc = mds_zset_clear(o->st);
    return rc == MDS_OK ? JS_UNDEFINED : mds_js_throw(ctx, rc, "ZSet.clear");
}

static JSValue mds_zset_size_get(JSContext* ctx, JSValueConst tv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_zset_cid, 0, "ZSet");
    if (!o)
        return JS_EXCEPTION;
    return JS_NewFloat64(ctx, (double)mds_zset_size(o->st));
}

static JSValue mds_zset_persist(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_zset_cid, "ZSet.persist");
}
static JSValue mds_zset_verify(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_zset_cid, "ZSet.verify");
}
static JSValue mds_zset_evict(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_zset_cid, "ZSet.evictCold");
}
static JSValue mds_zset_compact(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_zset_cid, "ZSet.compact");
}
static JSValue mds_zset_stats(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_zset_cid, "ZSet.stats");
}

static const JSCFunctionListEntry mds_zset_proto[] = {
    JS_CFUNC_DEF("add", 2, mds_zset_add_fn),
    JS_CFUNC_DEF("incrBy", 2, mds_zset_incr_fn),
    JS_CFUNC_MAGIC_DEF("score", 1, mds_zset_shd_fn, 0),
    JS_CFUNC_MAGIC_DEF("has", 1, mds_zset_shd_fn, 1),
    JS_CFUNC_MAGIC_DEF("delete", 1, mds_zset_shd_fn, 2),
    JS_CFUNC_MAGIC_DEF("rank", 1, mds_zset_rank_fn, 0),
    JS_CFUNC_MAGIC_DEF("revRank", 1, mds_zset_rank_fn, 1),
    JS_CFUNC_DEF("at", 1, mds_zset_at_fn),
    JS_CFUNC_DEF("range", 3, mds_zset_range_fn),
    JS_CFUNC_DEF("entries", 0, mds_zset_entries_fn),
    JS_CFUNC_DEF("rangeByScore", 3, mds_zset_rbs_fn),
    JS_CFUNC_DEF("countByScore", 2, mds_zset_cbs_fn),
    JS_CFUNC_DEF("removeRangeByScore", 2, mds_zset_rem_sc_fn),
    JS_CFUNC_DEF("removeRangeByRank", 2, mds_zset_rem_rk_fn),
    JS_CFUNC_MAGIC_DEF("popMin", 0, mds_zset_pop_fn, 0),
    JS_CFUNC_MAGIC_DEF("popMax", 0, mds_zset_pop_fn, 1),
    JS_CFUNC_DEF("clear", 0, mds_zset_clear_fn),
    JS_CFUNC_DEF("persist", 1, mds_zset_persist),
    JS_CFUNC_DEF("verify", 0, mds_zset_verify),
    JS_CFUNC_DEF("evictCold", 0, mds_zset_evict),
    JS_CFUNC_DEF("compact", 0, mds_zset_compact),
    JS_CFUNC_DEF("stats", 0, mds_zset_stats),
    JS_CGETSET_DEF("size", mds_zset_size_get, NULL),
};
static const JSCFunctionListEntry mds_zset_static[] = { JS_CFUNC_DEF("open", 2, mds_zset_open) };
static JSClassDef mds_zset_cls = { "ZSet", .finalizer = dyn_res_finalizer };

int mds_ranges_zset_register(JSContext* ctx, JSModuleDef* m)
{
    if (dyn_register_class_static(ctx, m, &mds_rmap_cid, &mds_rmap_cls,
            mds_rmap_proto, countof(mds_rmap_proto), mds_rmap_static, countof(mds_rmap_static),
            mds_rmap_ctor, "RangeMap") < 0)
        return -1;
    if (dyn_register_class_static(ctx, m, &mds_ivt_cid, &mds_ivt_cls,
            mds_ivt_proto, countof(mds_ivt_proto), mds_ivt_static, countof(mds_ivt_static),
            mds_ivt_ctor, "IntervalTree") < 0)
        return -1;
    if (dyn_register_class_static(ctx, m, &mds_zset_cid, &mds_zset_cls,
            mds_zset_proto, countof(mds_zset_proto), mds_zset_static, countof(mds_zset_static),
            mds_zset_ctor, "ZSet") < 0)
        return -1;
    return 0;
}

#endif
