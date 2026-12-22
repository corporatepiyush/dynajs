#include "mmapds-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

#include <math.h>
#include <stdlib.h>

static JSClassID mds_sset_cid;
static JSClassID mds_smap_cid;
static JSClassID mds_rb_cid;
static JSClassID mds_wb_cid;
static JSClassID mds_sl_cid;
static JSClassID mds_omap_cid;

static int mds_ord_is_str(const mds_store_t* st)
{
    uint32_t magic = 0u;
    memcpy(&magic, mds_store_smeta_const(st), 4u);
    return magic == MDS_SBPT_MAGIC;
}

static int mds_ord_num_key(JSContext* ctx, JSValueConst v, int allow_nan, uint64_t* out, int* is_nan, const char* who)
{
    double d = 0.0;
    if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) < 0) {
        JS_ThrowTypeError(ctx, "%s: key must be a number", who);
        return -1;
    }
    if (isnan(d)) {
        if (!allow_nan) {
            JS_ThrowRangeError(ctx, "%s: NaN key is not allowed", who);
            return -1;
        }
        if (is_nan)
            *is_nan = 1;
        return 0;
    }
    if (is_nan)
        *is_nan = 0;
    *out = mds_f64_to_ord(d);
    return 0;
}

static JSClassID mds_ord_cid_for(int which)
{
    if (which == 0)
        return mds_rb_cid;
    if (which == 1)
        return mds_wb_cid;
    if (which == 2)
        return mds_sl_cid;
    return mds_omap_cid;
}

// =========================================================================
// SortedSet (MDS_BPT_SET over numeric keys + stateless async scan)
// =========================================================================

static JSValue mds_sset_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc >= 1 && mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "SortedSet") < 0)
        return JS_EXCEPTION;
    if (argc < 1)
        memset(&opts, 0, sizeof(opts));
    mds_store_t* st = NULL;
    int rc = mds_store_create(MDS_KIND_SORTEDSET, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "SortedSet");
    rc = mds_bpt_init(st, MDS_BPT_SET);
    if (rc != MDS_OK) {
        (void)mds_store_close(st);
        return mds_js_throw(ctx, rc, "SortedSet");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)mds_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->kind = MDS_KIND_SORTEDSET;
    return dyn_res_wrap(ctx, new_target, mds_sset_cid, obj, mds_js_common_dispose);
}

static JSValue mds_sset_open_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_SORTEDSET, mds_sset_cid, "SortedSet.open");
}

static JSValue mds_sset_add_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_sset_cid, 1, "SortedSet.add");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "SortedSet.add: key required");
    uint64_t k = 0u;
    if (mds_ord_num_key(ctx, argv[0], 0, &k, NULL, "SortedSet.add") < 0)
        return JS_EXCEPTION;
    int rep = 0;
    int rc = mds_bpt_set(o->st, k, dval_undef(), 0u, &rep);
    return rc == MDS_OK ? JS_DupValue(ctx, tv) : mds_js_throw(ctx, rc, "SortedSet.add");
}

static JSValue mds_sset_has_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_sset_cid, 0, "SortedSet.has");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_FALSE;
    uint64_t k = 0u;
    int is_nan = 0;
    if (mds_ord_num_key(ctx, argv[0], 1, &k, &is_nan, "SortedSet.has") < 0)
        return JS_EXCEPTION;
    if (is_nan)
        return JS_FALSE;
    int fnd = 0;
    int rc = mds_bpt_get(o->st, k, NULL, NULL, &fnd);
    return rc == MDS_OK ? JS_NewBool(ctx, fnd) : mds_js_throw(ctx, rc, "SortedSet.has");
}

static JSValue mds_sset_del_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_sset_cid, 1, "SortedSet.delete");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_FALSE;
    uint64_t k = 0u;
    int is_nan = 0;
    if (mds_ord_num_key(ctx, argv[0], 1, &k, &is_nan, "SortedSet.delete") < 0)
        return JS_EXCEPTION;
    if (is_nan)
        return JS_FALSE;
    int ex = 0;
    int rc = mds_bpt_del(o->st, k, &ex);
    return rc == MDS_OK ? JS_NewBool(ctx, ex) : mds_js_throw(ctx, rc, "SortedSet.delete");
}

static JSValue mds_sset_ext_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    MDS_GET_OBJ(o, ctx, tv, mds_sset_cid, 0, "SortedSet");
    if (!o)
        return JS_EXCEPTION;
    uint64_t out_k = 0u;
    int fnd = 0;
    int rc = MDS_OK;
    if (magic == 0) {
        rc = mds_bpt_first(o->st, &out_k, NULL, &fnd);
    } else if (magic == 1) {
        rc = mds_bpt_last(o->st, &out_k, NULL, &fnd);
    } else {
        if (argc < 1)
            return JS_UNDEFINED;
        uint64_t k = 0u;
        int is_nan = 0;
        if (mds_ord_num_key(ctx, argv[0], 1, &k, &is_nan, "SortedSet") < 0)
            return JS_EXCEPTION;
        if (is_nan)
            return JS_UNDEFINED;
        rc = (magic == 2) ? mds_bpt_floor(o->st, k, &out_k, NULL, &fnd)
                          : mds_bpt_ceil(o->st, k, &out_k, NULL, &fnd);
    }
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "SortedSet");
    return fnd ? JS_NewFloat64(ctx, mds_ord_to_f64(out_k)) : JS_UNDEFINED;
}

static JSValue mds_sset_rank_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_sset_cid, 0, "SortedSet.rank");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "SortedSet.rank: key required");
    uint64_t k = 0u;
    int is_nan = 0;
    if (mds_ord_num_key(ctx, argv[0], 1, &k, &is_nan, "SortedSet.rank") < 0)
        return JS_EXCEPTION;
    if (is_nan)
        return JS_NewFloat64(ctx, (double)mds_bpt_size(o->st));
    uint64_t r = 0u;
    int rc = mds_bpt_rank(o->st, k, &r);
    return rc == MDS_OK ? JS_NewFloat64(ctx, (double)r) : mds_js_throw(ctx, rc, "SortedSet.rank");
}

static JSValue mds_sset_at_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_sset_cid, 0, "SortedSet.at");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_UNDEFINED;
    double di = 0.0;
    if (!JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &di, argv[0]) < 0
        || !isfinite(di) || di != floor(di) || di < -9007199254740991.0 || di > 9007199254740991.0)
        return JS_UNDEFINED;
    int64_t idx = (int64_t)di;
    uint64_t sz = mds_bpt_size(o->st);
    if (idx < 0)
        idx += (int64_t)sz;
    if (idx < 0 || (uint64_t)idx >= sz)
        return JS_UNDEFINED;
    uint64_t k = 0u;
    int fnd = 0;
    int rc = mds_bpt_at(o->st, (uint64_t)idx, &k, NULL, &fnd);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "SortedSet.at");
    return fnd ? JS_NewFloat64(ctx, mds_ord_to_f64(k)) : JS_UNDEFINED;
}

static JSValue mds_bpt_range_js(JSContext* ctx, mds_store_t* st, uint64_t lo, uint64_t hi, int kv_mode, const char* who)
{
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return JS_EXCEPTION;
    if (lo > hi || mds_bpt_size(st) == 0u)
        return arr;
    uint64_t kbuf[256];
    dval_t vbuf[256];
    int has_after = 0;
    uint64_t after = 0u;
    uint32_t out_i = 0u;
    for (;;) {
        size_t got = 0u;
        int more = 0;
        uint64_t next_c = 0u;
        int rc = mds_bpt_scan(st, lo, hi, has_after, after, 256u, kbuf, kv_mode ? vbuf : NULL, &got, &more, &next_c);
        if (rc != MDS_OK) {
            JS_FreeValue(ctx, arr);
            return mds_js_throw(ctx, rc, who);
        }
        if (!kv_mode) {
            for (size_t i = 0; i < got; i++)
                JS_SetPropertyUint32(ctx, arr, out_i++, JS_NewFloat64(ctx, mds_ord_to_f64(kbuf[i])));
        } else if (kv_mode == 1) {
            for (size_t i = 0; i < got; i++) {
                JSValue kv = JS_NewFloat64(ctx, mds_ord_to_f64(kbuf[i]));
                JSValue vv = mds_dval_to_js(ctx, st, vbuf[i]);
                JSValue pair = JS_NewArray(ctx);
                if (JS_IsException(vv) || JS_IsException(pair)) {
                    JS_FreeValue(ctx, kv);
                    JS_FreeValue(ctx, vv);
                    JS_FreeValue(ctx, pair);
                    JS_FreeValue(ctx, arr);
                    return JS_EXCEPTION;
                }
                JS_SetPropertyUint32(ctx, pair, 0, kv);
                JS_SetPropertyUint32(ctx, pair, 1, vv);
                JS_SetPropertyUint32(ctx, arr, out_i++, pair);
            }
        } else {
            for (size_t i = 0; i < got; i++) {
                JSValue vv = mds_dval_to_js(ctx, st, vbuf[i]);
                if (JS_IsException(vv)) {
                    JS_FreeValue(ctx, arr);
                    return JS_EXCEPTION;
                }
                JS_SetPropertyUint32(ctx, arr, out_i++, vv);
            }
        }
        if (!more || got == 0u)
            break;
        has_after = 1;
        after = next_c;
    }
    return arr;
}

static JSValue mds_sset_rq_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_sset_cid, 0, "SortedSet.rangeQuery");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "SortedSet.rangeQuery: lo and hi required");
    uint64_t lo = 0u, hi = 0u;
    int n1 = 0, n2 = 0;
    if (mds_ord_num_key(ctx, argv[0], 1, &lo, &n1, "SortedSet.rangeQuery") < 0
        || mds_ord_num_key(ctx, argv[1], 1, &hi, &n2, "SortedSet.rangeQuery") < 0)
        return JS_EXCEPTION;
    if (n1 || n2)
        return JS_NewArray(ctx);
    return mds_bpt_range_js(ctx, o->st, lo, hi, 0, "SortedSet.rangeQuery");
}

static JSValue mds_sset_to_arr_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_sset_cid, 0, "SortedSet.toArray");
    if (!o)
        return JS_EXCEPTION;
    return mds_bpt_range_js(ctx, o->st, 0u, UINT64_MAX, 0, "SortedSet.toArray");
}

typedef struct {
    uint64_t lo;
    uint64_t hi;
    uint64_t after;
    size_t limit;
    uint64_t* keys;
    dval_t* vals;
    size_t n;
    uint64_t next_c;
    int has_after;
    int is_kv;
    int has_more;
} mds_num_scan_t;

static void mds_num_scan_work(mds_async_job_t* job)
{
    mds_num_scan_t* u = (mds_num_scan_t*)job->udata;
    job->err = mds_bpt_scan(job->obj->st, u->lo, u->hi, u->has_after, u->after, u->limit,
        u->keys, u->is_kv ? u->vals : NULL, &u->n, &u->has_more, &u->next_c);
}

static JSValue mds_num_scan_finish(JSContext* ctx, mds_async_job_t* job)
{
    mds_num_scan_t* u = (mds_num_scan_t*)job->udata;
    size_t n = u->n;
    const uint64_t* keys = u->keys;
    JSValue res = JS_NewObject(ctx);
    if (JS_IsException(res))
        return res;
    JSValue items = JS_UNDEFINED;
    if (!u->is_kv) {
        double* out = (double*)malloc((n ? n : 1u) * sizeof(double));
        if (!out) {
            JS_FreeValue(ctx, res);
            return JS_ThrowOutOfMemory(ctx);
        }
        for (size_t i = 0; i < n; i++)
            out[i] = mds_ord_to_f64(keys[i]);
        items = mds_js_take_ta(ctx, out, n * sizeof(double), "Float64Array");
        if (JS_IsException(items)) {
            JS_FreeValue(ctx, res);
            return items;
        }
    } else {
        items = JS_NewArray(ctx);
        if (JS_IsException(items)) {
            JS_FreeValue(ctx, res);
            return items;
        }
        const dval_t* vals = u->vals;
        mds_store_t* st = job->obj->st;
        for (size_t i = 0; i < n; i++) {
            JSValue kv = JS_NewFloat64(ctx, mds_ord_to_f64(keys[i]));
            JSValue vv = mds_dval_to_js(ctx, st, vals[i]);
            JSValue pair = JS_NewArray(ctx);
            if (JS_IsException(vv) || JS_IsException(pair)) {
                JS_FreeValue(ctx, kv);
                JS_FreeValue(ctx, vv);
                JS_FreeValue(ctx, pair);
                JS_FreeValue(ctx, items);
                JS_FreeValue(ctx, res);
                return JS_EXCEPTION;
            }
            JS_SetPropertyUint32(ctx, pair, 0, kv);
            JS_SetPropertyUint32(ctx, pair, 1, vv);
            JS_SetPropertyUint32(ctx, items, (uint32_t)i, pair);
        }
    }
    JS_SetPropertyStr(ctx, res, "items", items);
    JS_SetPropertyStr(ctx, res, "done", JS_NewBool(ctx, !u->has_more));
    JS_SetPropertyStr(ctx, res, "nextCursor",
        u->has_more ? JS_NewFloat64(ctx, mds_ord_to_f64(u->next_c)) : JS_UNDEFINED);
    return res;
}

static void mds_num_scan_free(mds_async_job_t* job)
{
    mds_num_scan_t* u = (mds_num_scan_t*)job->udata;
    if (u) {
        free(u->keys);
        free(u->vals);
        free(u);
    }
}

static JSValue mds_num_scan_submit(JSContext* ctx, JSValueConst tv, JSClassID cid, int is_kv,
    int argc, JSValueConst* argv, const char* who)
{
    uint64_t lo = 0u, hi = UINT64_MAX;
    int has_after = 0;
    uint64_t after = 0u;
    size_t limit = 1000u;
    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (mds_ord_num_key(ctx, argv[0], 0, &lo, NULL, who) < 0)
            return JS_EXCEPTION;
    }
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (mds_ord_num_key(ctx, argv[1], 0, &hi, NULL, who) < 0)
            return JS_EXCEPTION;
    }
    if (argc >= 3 && !JS_IsUndefined(argv[2]) && !JS_IsNull(argv[2])) {
        static const char* const scan_keys[] = { "after", "limit" };
        if (!JS_IsObject(argv[2]) || JS_IsArray(ctx, argv[2]))
            return JS_ThrowTypeError(ctx, "%s: options must be an object", who);
        if (dyn_opts_strict(ctx, argv[2], scan_keys, 2) < 0)
            return JS_EXCEPTION;
        JSValue av = JS_GetPropertyStr(ctx, argv[2], "after");
        if (JS_IsException(av))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(av)) {
            if (mds_ord_num_key(ctx, av, 0, &after, NULL, who) < 0) {
                JS_FreeValue(ctx, av);
                return JS_EXCEPTION;
            }
            has_after = 1;
        }
        JS_FreeValue(ctx, av);
        JSValue lv = JS_GetPropertyStr(ctx, argv[2], "limit");
        if (JS_IsException(lv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(lv)) {
            int32_t l = 0;
            if (JS_ToInt32(ctx, &l, lv) < 0 || l < 1 || l > 1000000) {
                JS_FreeValue(ctx, lv);
                return JS_ThrowRangeError(ctx, "%s: invalid limit", who);
            }
            limit = (size_t)l;
        }
        JS_FreeValue(ctx, lv);
    }
    mds_num_scan_t* u = (mds_num_scan_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->lo = lo;
    u->hi = hi;
    u->has_after = has_after;
    u->after = after;
    u->limit = limit;
    u->is_kv = is_kv;
    u->keys = (uint64_t*)malloc(limit * sizeof(uint64_t));
    u->vals = is_kv ? (dval_t*)malloc(limit * sizeof(dval_t)) : NULL;
    if (!u->keys || (is_kv && !u->vals)) {
        free(u->keys);
        free(u->vals);
        free(u);
        return JS_ThrowOutOfMemory(ctx);
    }
    return mds_js_submit_job(ctx, tv, cid, 0, mds_num_scan_work, mds_num_scan_finish, mds_num_scan_free, u, who);
}

static JSValue mds_sset_scan_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_num_scan_submit(ctx, tv, mds_sset_cid, 0, argc, argv, "SortedSet.scan");
}

static JSValue mds_sset_clear_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_sset_cid, 1, "SortedSet.clear");
    if (!o)
        return JS_EXCEPTION;
    int rc = mds_bpt_clear(o->st);
    return rc == MDS_OK ? JS_UNDEFINED : mds_js_throw(ctx, rc, "SortedSet.clear");
}

static JSValue mds_sset_size_get(JSContext* ctx, JSValueConst tv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_sset_cid, 0, "SortedSet");
    if (!o)
        return JS_EXCEPTION;
    return JS_NewFloat64(ctx, (double)mds_bpt_size(o->st));
}

static JSValue mds_sset_persist_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_sset_cid, "SortedSet.persist");
}
static JSValue mds_sset_verify_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_sset_cid, "SortedSet.verify");
}
static JSValue mds_sset_evict_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_sset_cid, "SortedSet.evictCold");
}
static JSValue mds_sset_compact_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_sset_cid, "SortedSet.compact");
}
static JSValue mds_sset_stats_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_sset_cid, "SortedSet.stats");
}

static const JSCFunctionListEntry mds_sset_proto[] = {
    JS_CFUNC_DEF("add", 1, mds_sset_add_fn),
    JS_CFUNC_DEF("has", 1, mds_sset_has_fn),
    JS_CFUNC_DEF("delete", 1, mds_sset_del_fn),
    JS_CFUNC_MAGIC_DEF("first", 0, mds_sset_ext_fn, 0),
    JS_CFUNC_MAGIC_DEF("last", 0, mds_sset_ext_fn, 1),
    JS_CFUNC_MAGIC_DEF("floor", 1, mds_sset_ext_fn, 2),
    JS_CFUNC_MAGIC_DEF("ceil", 1, mds_sset_ext_fn, 3),
    JS_CFUNC_DEF("rank", 1, mds_sset_rank_fn),
    JS_CFUNC_DEF("at", 1, mds_sset_at_fn),
    JS_CFUNC_DEF("rangeQuery", 2, mds_sset_rq_fn),
    JS_CFUNC_DEF("scan", 3, mds_sset_scan_fn),
    JS_CFUNC_DEF("toArray", 0, mds_sset_to_arr_fn),
    JS_CFUNC_DEF("clear", 0, mds_sset_clear_fn),
    JS_CFUNC_DEF("persist", 1, mds_sset_persist_fn),
    JS_CFUNC_DEF("verify", 0, mds_sset_verify_fn),
    JS_CFUNC_DEF("evictCold", 0, mds_sset_evict_fn),
    JS_CFUNC_DEF("compact", 0, mds_sset_compact_fn),
    JS_CFUNC_DEF("stats", 0, mds_sset_stats_fn),
    JS_CGETSET_DEF("size", mds_sset_size_get, NULL),
};
static const JSCFunctionListEntry mds_sset_static[] = { JS_CFUNC_DEF("open", 2, mds_sset_open_fn) };
static JSClassDef mds_sset_cls = { "SortedSet", .finalizer = dyn_res_finalizer };

// =========================================================================
// SortedMap (MDS_BPT_KV over numeric keys)
// =========================================================================

static JSValue mds_smap_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc >= 1 && mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "SortedMap") < 0)
        return JS_EXCEPTION;
    if (argc < 1)
        memset(&opts, 0, sizeof(opts));
    mds_store_t* st = NULL;
    int rc = mds_store_create(MDS_KIND_SORTEDMAP, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "SortedMap");
    rc = mds_bpt_init(st, MDS_BPT_KV);
    if (rc != MDS_OK) {
        (void)mds_store_close(st);
        return mds_js_throw(ctx, rc, "SortedMap");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)mds_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->kind = MDS_KIND_SORTEDMAP;
    return dyn_res_wrap(ctx, new_target, mds_smap_cid, obj, mds_js_common_dispose);
}

static JSValue mds_smap_open_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_SORTEDMAP, mds_smap_cid, "SortedMap.open");
}

static JSValue mds_smap_set_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_smap_cid, 1, "SortedMap.set");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "SortedMap.set: key and value required");
    uint64_t k = 0u;
    if (mds_ord_num_key(ctx, argv[0], 0, &k, NULL, "SortedMap.set") < 0)
        return JS_EXCEPTION;
    dval_t dv = dval_undef();
    if (mds_js_to_dval(ctx, o->st, mds_bpt_blob_part_ptr(o->st), argv[1], &dv) < 0)
        return JS_EXCEPTION;
    int rep = 0;
    int rc = mds_bpt_set(o->st, k, dv, 0u, &rep);
    if (rc != MDS_OK) {
        if (dval_is_ref(dv))
            dval_release(o->st, dv);
        return mds_js_throw(ctx, rc, "SortedMap.set");
    }
    return JS_DupValue(ctx, tv);
}

static JSValue mds_smap_ghd_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    MDS_GET_OBJ(o, ctx, tv, mds_smap_cid, magic == 2, "SortedMap");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return magic == 0 ? JS_UNDEFINED : JS_FALSE;
    uint64_t k = 0u;
    int is_nan = 0;
    if (mds_ord_num_key(ctx, argv[0], 1, &k, &is_nan, "SortedMap") < 0)
        return JS_EXCEPTION;
    if (is_nan)
        return magic == 0 ? JS_UNDEFINED : JS_FALSE;
    if (magic == 2) {
        int ex = 0;
        int rc = mds_bpt_del(o->st, k, &ex);
        return rc == MDS_OK ? JS_NewBool(ctx, ex) : mds_js_throw(ctx, rc, "SortedMap.delete");
    }
    dval_t dv = dval_undef();
    int fnd = 0;
    int rc = mds_bpt_get(o->st, k, &dv, NULL, &fnd);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "SortedMap");
    if (magic == 1)
        return JS_NewBool(ctx, fnd);
    return fnd ? mds_dval_to_js(ctx, o->st, dv) : JS_UNDEFINED;
}

static JSValue mds_smap_ext_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    MDS_GET_OBJ(o, ctx, tv, mds_smap_cid, 0, "SortedMap");
    if (!o)
        return JS_EXCEPTION;
    uint64_t out_k = 0u;
    int fnd = 0;
    int rc = MDS_OK;
    if (magic == 0)
        rc = mds_bpt_first(o->st, &out_k, NULL, &fnd);
    else if (magic == 1)
        rc = mds_bpt_last(o->st, &out_k, NULL, &fnd);
    else {
        if (argc < 1)
            return JS_UNDEFINED;
        uint64_t k = 0u;
        int is_nan = 0;
        if (mds_ord_num_key(ctx, argv[0], 1, &k, &is_nan, "SortedMap") < 0)
            return JS_EXCEPTION;
        if (is_nan)
            return JS_UNDEFINED;
        rc = (magic == 2) ? mds_bpt_floor(o->st, k, &out_k, NULL, &fnd)
                          : mds_bpt_ceil(o->st, k, &out_k, NULL, &fnd);
    }
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "SortedMap");
    return fnd ? JS_NewFloat64(ctx, mds_ord_to_f64(out_k)) : JS_UNDEFINED;
}

static JSValue mds_smap_rq_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_smap_cid, 0, "SortedMap.rangeQuery");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "SortedMap.rangeQuery: lo and hi required");
    uint64_t lo = 0u, hi = 0u;
    int n1 = 0, n2 = 0;
    if (mds_ord_num_key(ctx, argv[0], 1, &lo, &n1, "SortedMap.rangeQuery") < 0
        || mds_ord_num_key(ctx, argv[1], 1, &hi, &n2, "SortedMap.rangeQuery") < 0)
        return JS_EXCEPTION;
    if (n1 || n2)
        return JS_NewArray(ctx);
    return mds_bpt_range_js(ctx, o->st, lo, hi, 1, "SortedMap.rangeQuery");
}

static JSValue mds_smap_keys_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_smap_cid, 0, "SortedMap.keys");
    if (!o)
        return JS_EXCEPTION;
    return mds_bpt_range_js(ctx, o->st, 0u, UINT64_MAX, 0, "SortedMap.keys");
}

static JSValue mds_smap_scan_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_num_scan_submit(ctx, tv, mds_smap_cid, 1, argc, argv, "SortedMap.scan");
}

static JSValue mds_smap_clear_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_smap_cid, 1, "SortedMap.clear");
    if (!o)
        return JS_EXCEPTION;
    int rc = mds_bpt_clear(o->st);
    return rc == MDS_OK ? JS_UNDEFINED : mds_js_throw(ctx, rc, "SortedMap.clear");
}

static JSValue mds_smap_size_get(JSContext* ctx, JSValueConst tv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_smap_cid, 0, "SortedMap");
    if (!o)
        return JS_EXCEPTION;
    return JS_NewFloat64(ctx, (double)mds_bpt_size(o->st));
}

static JSValue mds_smap_persist_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_smap_cid, "SortedMap.persist");
}
static JSValue mds_smap_verify_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_smap_cid, "SortedMap.verify");
}
static JSValue mds_smap_evict_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_smap_cid, "SortedMap.evictCold");
}
static JSValue mds_smap_compact_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_smap_cid, "SortedMap.compact");
}
static JSValue mds_smap_stats_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_smap_cid, "SortedMap.stats");
}

static const JSCFunctionListEntry mds_smap_proto[] = {
    JS_CFUNC_DEF("set", 2, mds_smap_set_fn),
    JS_CFUNC_MAGIC_DEF("get", 1, mds_smap_ghd_fn, 0),
    JS_CFUNC_MAGIC_DEF("has", 1, mds_smap_ghd_fn, 1),
    JS_CFUNC_MAGIC_DEF("delete", 1, mds_smap_ghd_fn, 2),
    JS_CFUNC_MAGIC_DEF("firstKey", 0, mds_smap_ext_fn, 0),
    JS_CFUNC_MAGIC_DEF("lastKey", 0, mds_smap_ext_fn, 1),
    JS_CFUNC_MAGIC_DEF("floorKey", 1, mds_smap_ext_fn, 2),
    JS_CFUNC_MAGIC_DEF("ceilKey", 1, mds_smap_ext_fn, 3),
    JS_CFUNC_DEF("rangeQuery", 2, mds_smap_rq_fn),
    JS_CFUNC_DEF("keys", 0, mds_smap_keys_fn),
    JS_CFUNC_DEF("scan", 3, mds_smap_scan_fn),
    JS_CFUNC_DEF("clear", 0, mds_smap_clear_fn),
    JS_CFUNC_DEF("persist", 1, mds_smap_persist_fn),
    JS_CFUNC_DEF("verify", 0, mds_smap_verify_fn),
    JS_CFUNC_DEF("evictCold", 0, mds_smap_evict_fn),
    JS_CFUNC_DEF("compact", 0, mds_smap_compact_fn),
    JS_CFUNC_DEF("stats", 0, mds_smap_stats_fn),
    JS_CGETSET_DEF("size", mds_smap_size_get, NULL),
};
static const JSCFunctionListEntry mds_smap_static[] = { JS_CFUNC_DEF("open", 2, mds_smap_open_fn) };
static JSClassDef mds_smap_cls = { "SortedMap", .finalizer = dyn_res_finalizer };

// =========================================================================
// Shared Ordered Tree Binding: RBTree, WBTree, SkipList, OrderedMap
// (Automatically dispatches mds_bpt for number keys & mds_sbpt for string keys)
// =========================================================================

static JSValue mds_ord_ctor_impl(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv,
    mds_kind_t kind, JSClassID cid, int force_str, const char* who)
{
    int is_str = force_str;
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc >= 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, who) < 0)
            return JS_EXCEPTION;
        if (!force_str) {
            JSValue kv = JS_GetPropertyStr(ctx, argv[0], "keys");
            if (JS_IsException(kv)) {
                mds_js_release_opts(ctx, ph, pv);
                return JS_EXCEPTION;
            }
            if (!JS_IsUndefined(kv)) {
                const char* ks = dyn_arg_cstr_nonul(ctx, kv, who, "keys");
                JS_FreeValue(ctx, kv);
                if (!ks) {
                    mds_js_release_opts(ctx, ph, pv);
                    return JS_EXCEPTION;
                }
                if (strcmp(ks, "string") == 0) {
                    is_str = 1;
                } else if (strcmp(ks, "number") != 0) {
                    JS_FreeCString(ctx, ks);
                    mds_js_release_opts(ctx, ph, pv);
                    return JS_ThrowTypeError(ctx, "%s: keys must be \"number\" or \"string\"", who);
                }
                JS_FreeCString(ctx, ks);
            } else {
                JS_FreeValue(ctx, kv);
            }
        }
    } else {
        memset(&opts, 0, sizeof(opts));
    }

    mds_store_t* st = NULL;
    int rc = mds_store_create(kind, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, who);
    rc = is_str ? mds_sbpt_init(st) : mds_bpt_init(st, MDS_BPT_KV);
    if (rc != MDS_OK) {
        (void)mds_store_close(st);
        return mds_js_throw(ctx, rc, who);
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)mds_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->kind = kind;
    return dyn_res_wrap(ctx, new_target, cid, obj, mds_js_common_dispose);
}

static JSValue mds_rb_ctor(JSContext* ctx, JSValueConst nt, int argc, JSValueConst* argv)
{
    return mds_ord_ctor_impl(ctx, nt, argc, argv, MDS_KIND_RBTREE, mds_rb_cid, 0, "RBTree");
}
static JSValue mds_wb_ctor(JSContext* ctx, JSValueConst nt, int argc, JSValueConst* argv)
{
    return mds_ord_ctor_impl(ctx, nt, argc, argv, MDS_KIND_WBTREE, mds_wb_cid, 0, "WBTree");
}
static JSValue mds_sl_ctor(JSContext* ctx, JSValueConst nt, int argc, JSValueConst* argv)
{
    return mds_ord_ctor_impl(ctx, nt, argc, argv, MDS_KIND_SKIPLIST, mds_sl_cid, 0, "SkipList");
}
static JSValue mds_omap_ctor(JSContext* ctx, JSValueConst nt, int argc, JSValueConst* argv)
{
    return mds_ord_ctor_impl(ctx, nt, argc, argv, MDS_KIND_ORDEREDMAP, mds_omap_cid, 1, "OrderedMap");
}

static JSValue mds_rb_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_RBTREE, mds_rb_cid, "RBTree.open");
}
static JSValue mds_wb_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_WBTREE, mds_wb_cid, "WBTree.open");
}
static JSValue mds_sl_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_SKIPLIST, mds_sl_cid, "SkipList.open");
}
static JSValue mds_omap_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_ORDEREDMAP, mds_omap_cid, "OrderedMap.open");
}

static JSValue mds_ord_set_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int which)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ord_cid_for(which), 1, "OrderedTree.set");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "set: key and value required");
    if (mds_ord_is_str(o->st)) {
        size_t kl = 0u;
        const char* ks = JS_ToCStringLen(ctx, &kl, argv[0]);
        if (!ks)
            return JS_EXCEPTION;
        dval_t dv = dval_undef();
        if (mds_js_to_dval(ctx, o->st, mds_sbpt_blob_part_ptr(o->st), argv[1], &dv) < 0) {
            JS_FreeCString(ctx, ks);
            return JS_EXCEPTION;
        }
        int rep = 0;
        int rc = mds_sbpt_set(o->st, ks, kl, dv, &rep);
        JS_FreeCString(ctx, ks);
        if (rc != MDS_OK) {
            if (dval_is_ref(dv))
                dval_release(o->st, dv);
            return mds_js_throw(ctx, rc, "set");
        }
        return JS_DupValue(ctx, tv);
    }
    uint64_t k = 0u;
    if (mds_ord_num_key(ctx, argv[0], 0, &k, NULL, "set") < 0)
        return JS_EXCEPTION;
    dval_t dv = dval_undef();
    if (mds_js_to_dval(ctx, o->st, mds_bpt_blob_part_ptr(o->st), argv[1], &dv) < 0)
        return JS_EXCEPTION;
    int rep = 0;
    int rc = mds_bpt_set(o->st, k, dv, 0u, &rep);
    if (rc != MDS_OK) {
        if (dval_is_ref(dv))
            dval_release(o->st, dv);
        return mds_js_throw(ctx, rc, "set");
    }
    return JS_DupValue(ctx, tv);
}

// magic: (which << 4) | op, where op: 0=get, 1=has, 2=delete, 3=firstKey, 4=lastKey,
// 5=floorKey, 6=ceilKey, 7=lowerKey, 8=higherKey, 9=rank, 10=at, 11=keys, 12=values, 13=entries, 14=clear
static JSValue mds_ord_op(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    int which = magic >> 4;
    int op = magic & 0xF;
    int is_write = (op == 2 || op == 14);
    MDS_GET_OBJ(o, ctx, tv, mds_ord_cid_for(which), is_write, "OrderedTree");
    if (!o)
        return JS_EXCEPTION;
    int is_str = mds_ord_is_str(o->st);

    if (op == 14) {
        int rc = is_str ? mds_sbpt_clear(o->st) : mds_bpt_clear(o->st);
        return rc == MDS_OK ? JS_UNDEFINED : mds_js_throw(ctx, rc, "clear");
    }

    if (op == 0 || op == 1 || op == 2) {
        if (argc < 1)
            return op == 0 ? JS_UNDEFINED : JS_FALSE;
        if (is_str) {
            size_t kl = 0u;
            const char* ks = JS_ToCStringLen(ctx, &kl, argv[0]);
            if (!ks)
                return JS_EXCEPTION;
            if (op == 2) {
                int ex = 0;
                int rc = mds_sbpt_del(o->st, ks, kl, &ex);
                JS_FreeCString(ctx, ks);
                return rc == MDS_OK ? JS_NewBool(ctx, ex) : mds_js_throw(ctx, rc, "delete");
            }
            dval_t dv = dval_undef();
            int fnd = 0;
            int rc = mds_sbpt_get(o->st, ks, kl, &dv, &fnd);
            JS_FreeCString(ctx, ks);
            if (rc != MDS_OK)
                return mds_js_throw(ctx, rc, "get");
            if (op == 1)
                return JS_NewBool(ctx, fnd);
            return fnd ? mds_dval_to_js(ctx, o->st, dv) : JS_UNDEFINED;
        }
        uint64_t k = 0u;
        int is_nan = 0;
        if (mds_ord_num_key(ctx, argv[0], 1, &k, &is_nan, "OrderedTree") < 0)
            return JS_EXCEPTION;
        if (is_nan)
            return op == 0 ? JS_UNDEFINED : JS_FALSE;
        if (op == 2) {
            int ex = 0;
            int rc = mds_bpt_del(o->st, k, &ex);
            return rc == MDS_OK ? JS_NewBool(ctx, ex) : mds_js_throw(ctx, rc, "delete");
        }
        dval_t dv = dval_undef();
        int fnd = 0;
        int rc = mds_bpt_get(o->st, k, &dv, NULL, &fnd);
        if (rc != MDS_OK)
            return mds_js_throw(ctx, rc, "get");
        if (op == 1)
            return JS_NewBool(ctx, fnd);
        return fnd ? mds_dval_to_js(ctx, o->st, dv) : JS_UNDEFINED;
    }

    if (op >= 3 && op <= 8) {
        if (is_str) {
            dval_t out_k = dval_undef();
            int fnd = 0;
            int rc = MDS_OK;
            if (op == 3)
                rc = mds_sbpt_first(o->st, &out_k, NULL, &fnd);
            else if (op == 4)
                rc = mds_sbpt_last(o->st, &out_k, NULL, &fnd);
            else {
                if (argc < 1)
                    return JS_UNDEFINED;
                size_t kl = 0u;
                const char* ks = JS_ToCStringLen(ctx, &kl, argv[0]);
                if (!ks)
                    return JS_EXCEPTION;
                if (op == 5)
                    rc = mds_sbpt_floor(o->st, ks, kl, 0, &out_k, &fnd);
                else if (op == 6)
                    rc = mds_sbpt_ceil(o->st, ks, kl, 0, &out_k, &fnd);
                else if (op == 7)
                    rc = mds_sbpt_floor(o->st, ks, kl, 1, &out_k, &fnd);
                else
                    rc = mds_sbpt_ceil(o->st, ks, kl, 1, &out_k, &fnd);
                JS_FreeCString(ctx, ks);
            }
            if (rc != MDS_OK)
                return mds_js_throw(ctx, rc, "OrderedTree");
            return fnd ? mds_dval_to_js(ctx, o->st, out_k) : JS_UNDEFINED;
        }
        uint64_t out_k = 0u;
        int fnd = 0;
        int rc = MDS_OK;
        if (op == 3)
            rc = mds_bpt_first(o->st, &out_k, NULL, &fnd);
        else if (op == 4)
            rc = mds_bpt_last(o->st, &out_k, NULL, &fnd);
        else {
            if (argc < 1)
                return JS_UNDEFINED;
            uint64_t k = 0u;
            int is_nan = 0;
            if (mds_ord_num_key(ctx, argv[0], 1, &k, &is_nan, "OrderedTree") < 0)
                return JS_EXCEPTION;
            if (is_nan)
                return JS_UNDEFINED;
            if (op == 5)
                rc = mds_bpt_floor(o->st, k, &out_k, NULL, &fnd);
            else if (op == 6)
                rc = mds_bpt_ceil(o->st, k, &out_k, NULL, &fnd);
            else if (op == 7)
                rc = (k > 0u) ? mds_bpt_floor(o->st, k - 1u, &out_k, NULL, &fnd) : MDS_OK;
            else
                rc = (k < UINT64_MAX) ? mds_bpt_ceil(o->st, k + 1u, &out_k, NULL, &fnd) : MDS_OK;
        }
        if (rc != MDS_OK)
            return mds_js_throw(ctx, rc, "OrderedTree");
        return fnd ? JS_NewFloat64(ctx, mds_ord_to_f64(out_k)) : JS_UNDEFINED;
    }

    if (op == 9) {
        if (argc < 1)
            return JS_ThrowTypeError(ctx, "rank: key required");
        uint64_t r = 0u;
        int rc = MDS_OK;
        if (is_str) {
            size_t kl = 0u;
            const char* ks = JS_ToCStringLen(ctx, &kl, argv[0]);
            if (!ks)
                return JS_EXCEPTION;
            rc = mds_sbpt_rank(o->st, ks, kl, &r);
            JS_FreeCString(ctx, ks);
        } else {
            uint64_t k = 0u;
            int is_nan = 0;
            if (mds_ord_num_key(ctx, argv[0], 1, &k, &is_nan, "rank") < 0)
                return JS_EXCEPTION;
            if (is_nan)
                return JS_NewFloat64(ctx, (double)mds_bpt_size(o->st));
            rc = mds_bpt_rank(o->st, k, &r);
        }
        return rc == MDS_OK ? JS_NewFloat64(ctx, (double)r) : mds_js_throw(ctx, rc, "rank");
    }

    if (op == 10) {
        if (argc < 1)
            return JS_UNDEFINED;
        double di = 0.0;
        if (!JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &di, argv[0]) < 0
            || !isfinite(di) || di != floor(di) || di < -9007199254740991.0 || di > 9007199254740991.0)
            return JS_UNDEFINED;
        int64_t idx = (int64_t)di;
        uint64_t sz = is_str ? mds_sbpt_size(o->st) : mds_bpt_size(o->st);
        if (idx < 0)
            idx += (int64_t)sz;
        if (idx < 0 || (uint64_t)idx >= sz)
            return JS_UNDEFINED;
        JSValue kv = JS_UNDEFINED;
        dval_t dv = dval_undef();
        int fnd = 0;
        int rc = MDS_OK;
        if (is_str) {
            dval_t kd = dval_undef();
            rc = mds_sbpt_at(o->st, (uint64_t)idx, &kd, &dv, &fnd);
            if (rc == MDS_OK && fnd)
                kv = mds_dval_to_js(ctx, o->st, kd);
        } else {
            uint64_t k = 0u;
            rc = mds_bpt_at(o->st, (uint64_t)idx, &k, &dv, &fnd);
            if (rc == MDS_OK && fnd)
                kv = JS_NewFloat64(ctx, mds_ord_to_f64(k));
        }
        if (rc != MDS_OK)
            return mds_js_throw(ctx, rc, "at");
        if (!fnd)
            return JS_UNDEFINED;
        if (JS_IsException(kv))
            return JS_EXCEPTION;
        JSValue vv = mds_dval_to_js(ctx, o->st, dv);
        if (JS_IsException(vv)) {
            JS_FreeValue(ctx, kv);
            return JS_EXCEPTION;
        }
        JSValue pair = JS_NewArray(ctx);
        if (JS_IsException(pair)) {
            JS_FreeValue(ctx, kv);
            JS_FreeValue(ctx, vv);
            return JS_EXCEPTION;
        }
        JS_SetPropertyUint32(ctx, pair, 0, kv);
        JS_SetPropertyUint32(ctx, pair, 1, vv);
        return pair;
    }

    // op 11=keys, 12=values, 13=entries
    if (!is_str) {
        int mode = (op == 11) ? 0 : ((op == 13) ? 1 : 2);
        return mds_bpt_range_js(ctx, o->st, 0u, UINT64_MAX, mode, "OrderedTree");
    }
    mds_sbpt_kv_t* items = NULL;
    size_t n = 0u;
    int rc = mds_sbpt_range(o->st, 0, NULL, 0u, 0, NULL, 0u, 0, SIZE_MAX, &items, &n);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "OrderedTree");
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) {
        free(items);
        return JS_EXCEPTION;
    }
    for (size_t i = 0; i < n; i++) {
        JSValue elem;
        if (op == 11) {
            elem = mds_dval_to_js(ctx, o->st, items[i].key);
        } else if (op == 12) {
            elem = mds_dval_to_js(ctx, o->st, items[i].val);
        } else {
            JSValue ks = mds_dval_to_js(ctx, o->st, items[i].key);
            if (JS_IsException(ks)) {
                elem = JS_EXCEPTION;
            } else {
                JSValue vs = mds_dval_to_js(ctx, o->st, items[i].val);
                if (JS_IsException(vs)) {
                    JS_FreeValue(ctx, ks);
                    elem = JS_EXCEPTION;
                } else {
                    elem = JS_NewArray(ctx);
                    if (JS_IsException(elem)) {
                        JS_FreeValue(ctx, ks);
                        JS_FreeValue(ctx, vs);
                    } else {
                        JS_SetPropertyUint32(ctx, elem, 0, ks);
                        JS_SetPropertyUint32(ctx, elem, 1, vs);
                    }
                }
            }
        }
        if (JS_IsException(elem)) {
            free(items);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        JS_SetPropertyUint32(ctx, arr, (uint32_t)i, elem);
    }
    free(items);
    return arr;
}

static JSValue mds_omap_rq_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_omap_cid, 0, "OrderedMap.rangeQuery");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "OrderedMap.rangeQuery: lo and hi required");
    size_t ll = 0u, hl = 0u;
    const char* ls = JS_ToCStringLen(ctx, &ll, argv[0]);
    if (!ls)
        return JS_EXCEPTION;
    const char* hs = JS_ToCStringLen(ctx, &hl, argv[1]);
    if (!hs) {
        JS_FreeCString(ctx, ls);
        return JS_EXCEPTION;
    }
    size_t limit = SIZE_MAX;
    int rev = 0;
    if (argc >= 3 && !JS_IsUndefined(argv[2]) && !JS_IsNull(argv[2])) {
        static const char* const range_keys[] = { "limit", "reverse" };
        if (!JS_IsObject(argv[2]) || JS_IsArray(ctx, argv[2])
            || dyn_opts_strict(ctx, argv[2], range_keys, 2) < 0) {
            JS_FreeCString(ctx, ls);
            JS_FreeCString(ctx, hs);
            return JS_HasException(ctx) ? JS_EXCEPTION
                                        : JS_ThrowTypeError(ctx, "OrderedMap.range: options must be an object");
        }
        JSValue lv = JS_GetPropertyStr(ctx, argv[2], "limit");
        if (JS_IsException(lv)) {
            JS_FreeCString(ctx, ls);
            JS_FreeCString(ctx, hs);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(lv)) {
            int64_t l = 0;
            if (JS_ToInt64(ctx, &l, lv) < 0) {
                JS_FreeValue(ctx, lv);
                JS_FreeCString(ctx, ls);
                JS_FreeCString(ctx, hs);
                return JS_EXCEPTION;
            }
            if (l < 0) {
                JS_FreeValue(ctx, lv);
                JS_FreeCString(ctx, ls);
                JS_FreeCString(ctx, hs);
                return JS_ThrowRangeError(ctx, "OrderedMap.rangeQuery: limit must be >= 0");
            }
            limit = (size_t)l;
        }
        JS_FreeValue(ctx, lv);
        JSValue rv = JS_GetPropertyStr(ctx, argv[2], "reverse");
        if (JS_IsException(rv)) {
            JS_FreeCString(ctx, ls);
            JS_FreeCString(ctx, hs);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(rv) && JS_ToBool(ctx, rv) > 0)
            rev = 1;
        JS_FreeValue(ctx, rv);
    }
    mds_sbpt_kv_t* items = NULL;
    size_t n = 0u;
    int rc = mds_sbpt_range(o->st, 1, ls, ll, 1, hs, hl, rev, limit, &items, &n);
    JS_FreeCString(ctx, ls);
    JS_FreeCString(ctx, hs);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "OrderedMap.rangeQuery");
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) {
        free(items);
        return JS_EXCEPTION;
    }
    for (size_t i = 0; i < n; i++) {
        JSValue ks = mds_dval_to_js(ctx, o->st, items[i].key);
        if (JS_IsException(ks)) {
            JS_FreeValue(ctx, arr);
            free(items);
            return JS_EXCEPTION;
        }
        JSValue vs = mds_dval_to_js(ctx, o->st, items[i].val);
        if (JS_IsException(vs)) {
            JS_FreeValue(ctx, ks);
            JS_FreeValue(ctx, arr);
            free(items);
            return JS_EXCEPTION;
        }
        JSValue pair = JS_NewArray(ctx);
        if (JS_IsException(pair)) {
            JS_FreeValue(ctx, ks);
            JS_FreeValue(ctx, vs);
            JS_FreeValue(ctx, arr);
            free(items);
            return JS_EXCEPTION;
        }
        JS_SetPropertyUint32(ctx, pair, 0, ks);
        JS_SetPropertyUint32(ctx, pair, 1, vs);
        JS_SetPropertyUint32(ctx, arr, (uint32_t)i, pair);
    }
    free(items);
    return arr;
}

static JSValue mds_omap_pfx_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_omap_cid, 0, "OrderedMap.prefix");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "OrderedMap.prefix: prefix required");
    size_t pl = 0u;
    const char* ps = JS_ToCStringLen(ctx, &pl, argv[0]);
    if (!ps)
        return JS_EXCEPTION;
    size_t limit = SIZE_MAX;
    if (argc >= 2 && JS_IsObject(argv[1]) && !JS_IsNull(argv[1])) {
        JSValue lv = JS_GetPropertyStr(ctx, argv[1], "limit");
        if (JS_IsException(lv)) {
            JS_FreeCString(ctx, ps);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(lv)) {
            int64_t l = 0;
            if (JS_ToInt64(ctx, &l, lv) < 0) {
                JS_FreeValue(ctx, lv);
                JS_FreeCString(ctx, ps);
                return JS_EXCEPTION;
            }
            if (l < 0) {
                JS_FreeValue(ctx, lv);
                JS_FreeCString(ctx, ps);
                return JS_ThrowRangeError(ctx, "OrderedMap.prefix: limit must be >= 0");
            }
            limit = (size_t)l;
        }
        JS_FreeValue(ctx, lv);
    }
    mds_sbpt_kv_t* items = NULL;
    size_t n = 0u;
    int rc = mds_sbpt_prefix(o->st, ps, pl, limit, &items, &n);
    JS_FreeCString(ctx, ps);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "OrderedMap.prefix");
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) {
        free(items);
        return JS_EXCEPTION;
    }
    for (size_t i = 0; i < n; i++) {
        JSValue ks = mds_dval_to_js(ctx, o->st, items[i].key);
        if (JS_IsException(ks)) {
            JS_FreeValue(ctx, arr);
            free(items);
            return JS_EXCEPTION;
        }
        JSValue vs = mds_dval_to_js(ctx, o->st, items[i].val);
        if (JS_IsException(vs)) {
            JS_FreeValue(ctx, ks);
            JS_FreeValue(ctx, arr);
            free(items);
            return JS_EXCEPTION;
        }
        JSValue pair = JS_NewArray(ctx);
        if (JS_IsException(pair)) {
            JS_FreeValue(ctx, ks);
            JS_FreeValue(ctx, vs);
            JS_FreeValue(ctx, arr);
            free(items);
            return JS_EXCEPTION;
        }
        JS_SetPropertyUint32(ctx, pair, 0, ks);
        JS_SetPropertyUint32(ctx, pair, 1, vs);
        JS_SetPropertyUint32(ctx, arr, (uint32_t)i, pair);
    }
    free(items);
    return arr;
}

static JSValue mds_omap_del_range_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_omap_cid, 1, "OrderedMap.deleteRange");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "OrderedMap.deleteRange: lo and hi required");
    size_t ll = 0u, hl = 0u;
    const char* ls = JS_ToCStringLen(ctx, &ll, argv[0]);
    if (!ls)
        return JS_EXCEPTION;
    const char* hs = JS_ToCStringLen(ctx, &hl, argv[1]);
    if (!hs) {
        JS_FreeCString(ctx, ls);
        return JS_EXCEPTION;
    }
    uint64_t rem = 0u;
    int rc = mds_sbpt_delete_range(o->st, ls, ll, hs, hl, &rem);
    JS_FreeCString(ctx, ls);
    JS_FreeCString(ctx, hs);
    return rc == MDS_OK ? JS_NewFloat64(ctx, (double)rem) : mds_js_throw(ctx, rc, "OrderedMap.deleteRange");
}

static JSValue mds_ord_size_get(JSContext* ctx, JSValueConst tv, int which)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ord_cid_for(which), 0, "OrderedTree");
    if (!o)
        return JS_EXCEPTION;
    uint64_t sz = mds_ord_is_str(o->st) ? mds_sbpt_size(o->st) : mds_bpt_size(o->st);
    return JS_NewFloat64(ctx, (double)sz);
}

static JSValue mds_ord_life(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    int which = magic >> 4;
    int op = magic & 0xF;
    JSClassID cid = mds_ord_cid_for(which);
    if (op == 0)
        return mds_js_common_persist(ctx, tv, argc, argv, cid, "OrderedTree.persist");
    if (op == 1)
        return mds_js_common_verify(ctx, tv, cid, "OrderedTree.verify");
    if (op == 2)
        return mds_js_common_evict_cold(ctx, tv, cid, "OrderedTree.evictCold");
    if (op == 3)
        return mds_js_common_compact(ctx, tv, cid, "OrderedTree.compact");
    return mds_js_common_stats(ctx, tv, cid, "OrderedTree.stats");
}

#define MDS_ORD_COMMON_FUNCS(W) \
    JS_CFUNC_MAGIC_DEF("set", 2, mds_ord_set_fn, W), \
    JS_CFUNC_MAGIC_DEF("get", 1, mds_ord_op, ((W) << 4) | 0), \
    JS_CFUNC_MAGIC_DEF("has", 1, mds_ord_op, ((W) << 4) | 1), \
    JS_CFUNC_MAGIC_DEF("delete", 1, mds_ord_op, ((W) << 4) | 2), \
    JS_CFUNC_MAGIC_DEF("firstKey", 0, mds_ord_op, ((W) << 4) | 3), \
    JS_CFUNC_MAGIC_DEF("lastKey", 0, mds_ord_op, ((W) << 4) | 4), \
    JS_CFUNC_MAGIC_DEF("floorKey", 1, mds_ord_op, ((W) << 4) | 5), \
    JS_CFUNC_MAGIC_DEF("ceilKey", 1, mds_ord_op, ((W) << 4) | 6), \
    JS_CFUNC_MAGIC_DEF("keys", 0, mds_ord_op, ((W) << 4) | 11), \
    JS_CFUNC_MAGIC_DEF("values", 0, mds_ord_op, ((W) << 4) | 12), \
    JS_CFUNC_MAGIC_DEF("entries", 0, mds_ord_op, ((W) << 4) | 13), \
    JS_CFUNC_MAGIC_DEF("clear", 0, mds_ord_op, ((W) << 4) | 14), \
    JS_CFUNC_MAGIC_DEF("persist", 1, mds_ord_life, ((W) << 4) | 0), \
    JS_CFUNC_MAGIC_DEF("verify", 0, mds_ord_life, ((W) << 4) | 1), \
    JS_CFUNC_MAGIC_DEF("evictCold", 0, mds_ord_life, ((W) << 4) | 2), \
    JS_CFUNC_MAGIC_DEF("compact", 0, mds_ord_life, ((W) << 4) | 3), \
    JS_CFUNC_MAGIC_DEF("stats", 0, mds_ord_life, ((W) << 4) | 4), \
    JS_CGETSET_MAGIC_DEF("size", mds_ord_size_get, NULL, W)

static const JSCFunctionListEntry mds_rb_proto[] = {
    MDS_ORD_COMMON_FUNCS(0),
};
static const JSCFunctionListEntry mds_wb_proto[] = {
    MDS_ORD_COMMON_FUNCS(1),
    JS_CFUNC_MAGIC_DEF("rank", 1, mds_ord_op, (1 << 4) | 9),
    JS_CFUNC_MAGIC_DEF("at", 1, mds_ord_op, (1 << 4) | 10),
};
static const JSCFunctionListEntry mds_sl_proto[] = {
    MDS_ORD_COMMON_FUNCS(2),
    JS_CFUNC_MAGIC_DEF("rank", 1, mds_ord_op, (2 << 4) | 9),
    JS_CFUNC_MAGIC_DEF("at", 1, mds_ord_op, (2 << 4) | 10),
};
static const JSCFunctionListEntry mds_omap_proto[] = {
    MDS_ORD_COMMON_FUNCS(3),
    JS_CFUNC_MAGIC_DEF("lowerKey", 1, mds_ord_op, (3 << 4) | 7),
    JS_CFUNC_MAGIC_DEF("higherKey", 1, mds_ord_op, (3 << 4) | 8),
    JS_CFUNC_MAGIC_DEF("rank", 1, mds_ord_op, (3 << 4) | 9),
    JS_CFUNC_MAGIC_DEF("at", 1, mds_ord_op, (3 << 4) | 10),
    JS_CFUNC_DEF("rangeQuery", 3, mds_omap_rq_fn),
    JS_CFUNC_DEF("prefix", 2, mds_omap_pfx_fn),
    JS_CFUNC_DEF("deleteRange", 2, mds_omap_del_range_fn),
};

static const JSCFunctionListEntry mds_rb_static[] = { JS_CFUNC_DEF("open", 2, mds_rb_open) };
static const JSCFunctionListEntry mds_wb_static[] = { JS_CFUNC_DEF("open", 2, mds_wb_open) };
static const JSCFunctionListEntry mds_sl_static[] = { JS_CFUNC_DEF("open", 2, mds_sl_open) };
static const JSCFunctionListEntry mds_omap_static[] = { JS_CFUNC_DEF("open", 2, mds_omap_open) };

static JSClassDef mds_rb_cls = { "RBTree", .finalizer = dyn_res_finalizer };
static JSClassDef mds_wb_cls = { "WBTree", .finalizer = dyn_res_finalizer };
static JSClassDef mds_sl_cls = { "SkipList", .finalizer = dyn_res_finalizer };
static JSClassDef mds_omap_cls = { "OrderedMap", .finalizer = dyn_res_finalizer };

int mds_ordered_register(JSContext* ctx, JSModuleDef* m)
{
    if (dyn_register_class_static(ctx, m, &mds_sset_cid, &mds_sset_cls,
            mds_sset_proto, countof(mds_sset_proto), mds_sset_static, countof(mds_sset_static),
            mds_sset_ctor, "SortedSet") < 0)
        return -1;
    if (dyn_register_class_static(ctx, m, &mds_smap_cid, &mds_smap_cls,
            mds_smap_proto, countof(mds_smap_proto), mds_smap_static, countof(mds_smap_static),
            mds_smap_ctor, "SortedMap") < 0)
        return -1;
    if (dyn_register_class_static(ctx, m, &mds_rb_cid, &mds_rb_cls,
            mds_rb_proto, countof(mds_rb_proto), mds_rb_static, countof(mds_rb_static),
            mds_rb_ctor, "RBTree") < 0)
        return -1;
    if (dyn_register_class_static(ctx, m, &mds_wb_cid, &mds_wb_cls,
            mds_wb_proto, countof(mds_wb_proto), mds_wb_static, countof(mds_wb_static),
            mds_wb_ctor, "WBTree") < 0)
        return -1;
    if (dyn_register_class_static(ctx, m, &mds_sl_cid, &mds_sl_cls,
            mds_sl_proto, countof(mds_sl_proto), mds_sl_static, countof(mds_sl_static),
            mds_sl_ctor, "SkipList") < 0)
        return -1;
    if (dyn_register_class_static(ctx, m, &mds_omap_cid, &mds_omap_cls,
            mds_omap_proto, countof(mds_omap_proto), mds_omap_static, countof(mds_omap_static),
            mds_omap_ctor, "OrderedMap") < 0)
        return -1;
    return 0;
}

#endif
