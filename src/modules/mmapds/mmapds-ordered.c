#include "mmapds-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

#include "core/mmapds/mds-bptree.h"
#include "core/mmapds/mds-sbpt.h"
#include <math.h>
#include <stdlib.h>

MDS_DEFINE_VAL_STORE_OPS(mds_bpt_ops, bpt, mds_bpt_compact(s));
MDS_DEFINE_VAL_STORE_OPS(mds_sbpt_ops, sbpt, mds_sbpt_compact(s));
static int mds_bpt_val_open(void* st) { return mds_bpt_validate_open((bpt_store_t*)st); }
static int mds_sbpt_val_open(void* st) { return mds_sbpt_validate_open((sbpt_store_t*)st); }

static JSClassID mds_sset_cid;
static JSClassID mds_smap_cid;
static JSClassID mds_rb_cid;
static JSClassID mds_wb_cid;
static JSClassID mds_sl_cid;
static JSClassID mds_omap_cid;

static int mds_ord_is_str(const mds_js_obj_t* o)
{
    return o->ops == &mds_sbpt_ops;
}

static JSValue mds_sbpt_key_to_js(JSContext* ctx, sbpt_store_t* st, sbpt_dval_t key)
{
    if (sbpt_dval_tag(key) == (uint8_t)SBPT_VAL_STR_INLINE) {
        char tmp[15];
        size_t len = sbpt_dval_inline_str_bytes(key, tmp);
        return JS_NewStringLen(ctx, tmp, len);
    }
    const uint8_t* ptr = NULL;
    size_t len = 0u;
    uint32_t pid = MDS_INVALID_ID;
    int rc = mds_sbpt_key_pin_ro(st, key, &ptr, &len, &pid);
    if (rc == MDS_OK) {
        JSValue s = JS_NewStringLen(ctx, (const char*)ptr, len);
        sbpt_part_release_ro(st, pid);
        return s;
    }
    if (rc != MDS_ERR_INVALID)
        return mds_js_throw(ctx, rc, "mmapds");
    uint8_t* buf = NULL;
    rc = mds_sbpt_key_read(st, key, &buf, &len);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "mmapds");
    JSValue s = JS_NewStringLen(ctx, (const char*)buf, len);
    free(buf);
    return s;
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
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "SortedSet: expected a single options object");
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc >= 1 && mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "SortedSet") < 0)
        return JS_EXCEPTION;
    if (argc < 1)
        memset(&opts, 0, sizeof(opts));
    bpt_store_t* st = NULL;
    int rc = mds_bpt_ops_create_st(MDS_KIND_SORTEDSET, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "SortedSet");
    rc = mds_bpt_init(st, MDS_BPT_SET);
    if (rc != MDS_OK) {
        (void)bpt_store_close(st);
        return mds_js_throw(ctx, rc, "SortedSet");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)bpt_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_bpt_ops;
    obj->kind = MDS_KIND_SORTEDSET;
    return dyn_res_wrap(ctx, new_target, mds_sset_cid, obj, mds_js_common_dispose);
}

static JSValue mds_sset_open_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_SORTEDSET, mds_sset_cid,
        &mds_bpt_ops, mds_bpt_ops_open_st, mds_bpt_val_open, "SortedSet.open");
}

static JSValue mds_sset_add_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_sset_cid, 1, "SortedSet.add");
    if (!o)
        return JS_EXCEPTION;
    if (bpt_store_is_readonly(o->st))
        return mds_js_throw(ctx, MDS_ERR_RDONLY, "SortedSet.add");
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "SortedSet.add: key required");
    uint64_t k = 0u;
    if (mds_ord_num_key(ctx, argv[0], 0, &k, NULL, "SortedSet.add") < 0)
        return JS_EXCEPTION;
    int rep = 0;
    int rc = mds_bpt_set(o->st, k, bpt_dval_undef(), 0u, &rep);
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
    if (bpt_store_is_readonly(o->st))
        return mds_js_throw(ctx, MDS_ERR_RDONLY, "SortedSet.delete");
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

static JSValue mds_bpt_range_js(JSContext* ctx, bpt_store_t* st, uint64_t lo, uint64_t hi, int kv_mode, const char* who)
{
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return JS_EXCEPTION;
    if (lo > hi || mds_bpt_size(st) == 0u)
        return arr;
    uint64_t kbuf[256];
    bpt_dval_t vbuf[256];
    int has_after = 0;
    uint64_t after = 0u;
    uint32_t out_i = 0u;
    uint64_t vep = kv_mode ? bpt_store_val_pin(st) : 0u;
    if (kv_mode && vep == 0u) {
        JS_FreeValue(ctx, arr);
        return JS_ThrowOutOfMemory(ctx);
    }
    for (;;) {
        size_t got = 0u;
        int more = 0;
        uint64_t next_c = 0u;
        int rc = mds_bpt_scan(st, lo, hi, has_after, after, 256u, kbuf, kv_mode ? vbuf : NULL, &got, &more, &next_c);
        if (rc != MDS_OK) {
            if (vep) {
                bpt_store_val_unpin_only(st, vep);
                bpt_store_val_sweep(st, 0);
            }
            JS_FreeValue(ctx, arr);
            return mds_js_throw(ctx, rc, who);
        }
        if (!kv_mode) {
            for (size_t i = 0; i < got; i++) {
                if (JS_DefinePropertyValueUint32(ctx, arr, out_i++, JS_NewFloat64(ctx, mds_ord_to_f64(kbuf[i])),
                        JS_PROP_C_W_E) < 0) {
                    JS_FreeValue(ctx, arr);
                    return JS_EXCEPTION;
                }
            }
        } else if (kv_mode == 1) {
            for (size_t i = 0; i < got; i++) {
                JSValue kv = JS_NewFloat64(ctx, mds_ord_to_f64(kbuf[i]));
                JSValue vv = mds_bpt_ops_dval_to_js(ctx, st, vbuf[i]);
                JSValue pair = JS_NewArray(ctx);
                if (JS_IsException(vv) || JS_IsException(pair)) {
                    JS_FreeValue(ctx, kv);
                    JS_FreeValue(ctx, vv);
                    JS_FreeValue(ctx, pair);
                    bpt_store_val_unpin_only(st, vep);
                    bpt_store_val_sweep(st, 0);
                    JS_FreeValue(ctx, arr);
                    return JS_EXCEPTION;
                }
                if (JS_DefinePropertyValueUint32(ctx, pair, 0, kv, JS_PROP_C_W_E) < 0
                    || JS_DefinePropertyValueUint32(ctx, pair, 1, vv, JS_PROP_C_W_E) < 0
                    || JS_DefinePropertyValueUint32(ctx, arr, out_i++, pair, JS_PROP_C_W_E) < 0) {
                    bpt_store_val_unpin_only(st, vep);
                    bpt_store_val_sweep(st, 0);
                    JS_FreeValue(ctx, arr);
                    return JS_EXCEPTION;
                }
            }
        } else {
            for (size_t i = 0; i < got; i++) {
                JSValue vv = mds_bpt_ops_dval_to_js(ctx, st, vbuf[i]);
                if (JS_IsException(vv) || JS_DefinePropertyValueUint32(ctx, arr, out_i++, vv, JS_PROP_C_W_E) < 0) {
                    bpt_store_val_unpin_only(st, vep);
                    bpt_store_val_sweep(st, 0);
                    JS_FreeValue(ctx, arr);
                    return JS_EXCEPTION;
                }
            }
        }
        if (!more || got == 0u)
            break;
        has_after = 1;
        after = next_c;
    }
    if (vep) {
        bpt_store_val_unpin_only(st, vep);
        bpt_store_val_sweep(st, 0);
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
    bpt_dval_t* vals;
    size_t n;
    uint64_t next_c;
    int has_after;
    int is_kv;
    int has_more;
    int pad0;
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
        const bpt_dval_t* vals = u->vals;
        bpt_store_t* st = (bpt_store_t*)job->obj->st;
        for (size_t i = 0; i < n; i++) {
            JSValue kv = JS_NewFloat64(ctx, mds_ord_to_f64(keys[i]));
            JSValue vv = mds_bpt_ops_dval_to_js(ctx, st, vals[i]);
            JSValue pair = JS_NewArray(ctx);
            if (JS_IsException(vv) || JS_IsException(pair)) {
                JS_FreeValue(ctx, kv);
                JS_FreeValue(ctx, vv);
                JS_FreeValue(ctx, pair);
                JS_FreeValue(ctx, items);
                JS_FreeValue(ctx, res);
                return JS_EXCEPTION;
            }
            if (JS_DefinePropertyValueUint32(ctx, pair, 0, kv, JS_PROP_C_W_E) < 0
                || JS_DefinePropertyValueUint32(ctx, pair, 1, vv, JS_PROP_C_W_E) < 0
                || JS_DefinePropertyValueUint32(ctx, items, (uint32_t)i, pair, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, items);
                JS_FreeValue(ctx, res);
                return JS_EXCEPTION;
            }
        }
    }
    if (JS_DefinePropertyValueStr(ctx, res, "items", items, JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, res, "done", JS_NewBool(ctx, !u->has_more), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, res, "nextCursor",
            u->has_more ? JS_NewFloat64(ctx, mds_ord_to_f64(u->next_c)) : JS_UNDEFINED, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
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
        if (!JS_IsObject(argv[2]) || JS_IsArray(ctx, argv[2]) || JS_IsFunction(ctx, argv[2]))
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
            double dl = 0.0;
            if (!JS_IsNumber(lv) || JS_ToFloat64(ctx, &dl, lv) < 0 || !isfinite(dl)
                || dl != floor(dl) || dl < 1.0 || dl > 1000000.0) {
                JS_FreeValue(ctx, lv);
                return JS_ThrowRangeError(ctx, "%s: invalid limit", who);
            }
            limit = (size_t)dl;
        }
        JS_FreeValue(ctx, lv);
    }
    if (limit > SIZE_MAX / sizeof(bpt_dval_t))
        return JS_ThrowOutOfMemory(ctx);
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
    u->vals = is_kv ? (bpt_dval_t*)malloc(limit * sizeof(bpt_dval_t)) : NULL;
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
static const JSCFunctionListEntry mds_sset_static[] = { JS_CFUNC_DEF("open", 1, mds_sset_open_fn) };
static JSClassDef mds_sset_cls = { "SortedSet", .finalizer = dyn_res_finalizer };

// =========================================================================
// SortedMap (MDS_BPT_KV over numeric keys)
// =========================================================================

static JSValue mds_smap_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "SortedMap: expected a single options object");
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc >= 1 && mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "SortedMap") < 0)
        return JS_EXCEPTION;
    if (argc < 1)
        memset(&opts, 0, sizeof(opts));
    bpt_store_t* st = NULL;
    int rc = mds_bpt_ops_create_st(MDS_KIND_SORTEDMAP, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "SortedMap");
    rc = mds_bpt_init(st, MDS_BPT_KV);
    if (rc != MDS_OK) {
        (void)bpt_store_close(st);
        return mds_js_throw(ctx, rc, "SortedMap");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)bpt_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_bpt_ops;
    obj->kind = MDS_KIND_SORTEDMAP;
    return dyn_res_wrap(ctx, new_target, mds_smap_cid, obj, mds_js_common_dispose);
}

static JSValue mds_smap_open_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_SORTEDMAP, mds_smap_cid,
        &mds_bpt_ops, mds_bpt_ops_open_st, mds_bpt_val_open, "SortedMap.open");
}

static JSValue mds_smap_set_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_smap_cid, 1, "SortedMap.set");
    if (!o)
        return JS_EXCEPTION;
    if (bpt_store_is_readonly(o->st))
        return mds_js_throw(ctx, MDS_ERR_RDONLY, "SortedMap.set");
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "SortedMap.set: key and value required");
    uint64_t k = 0u;
    if (mds_ord_num_key(ctx, argv[0], 0, &k, NULL, "SortedMap.set") < 0)
        return JS_EXCEPTION;
    bpt_dval_t dv = bpt_dval_undef();
    if (mds_bpt_ops_js_to_dval(ctx, o->st, mds_bpt_blob_part_ptr(o->st), argv[1], &dv) < 0)
        return JS_EXCEPTION;
    int rep = 0;
    int rc = mds_bpt_set(o->st, k, dv, 0u, &rep);
    if (rc != MDS_OK) {
        if (bpt_dval_is_ref(dv))
            bpt_dval_release(o->st, dv);
        return mds_js_throw(ctx, rc, "SortedMap.set");
    }
    return JS_DupValue(ctx, tv);
}

static JSValue mds_smap_ghd_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    MDS_GET_OBJ(o, ctx, tv, mds_smap_cid, magic == 2, "SortedMap");
    if (!o)
        return JS_EXCEPTION;
    if (magic == 2 && bpt_store_is_readonly(o->st))
        return mds_js_throw(ctx, MDS_ERR_RDONLY, "SortedMap.delete");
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
    bpt_dval_t dv = bpt_dval_undef();
    int fnd = 0;
    int rc = mds_bpt_get(o->st, k, &dv, NULL, &fnd);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "SortedMap");
    if (magic == 1)
        return JS_NewBool(ctx, fnd);
    return fnd ? mds_bpt_ops_dval_to_js(ctx, o->st, dv) : JS_UNDEFINED;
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
static const JSCFunctionListEntry mds_smap_static[] = { JS_CFUNC_DEF("open", 1, mds_smap_open_fn) };
static JSClassDef mds_smap_cls = { "SortedMap", .finalizer = dyn_res_finalizer };

// =========================================================================
// Shared Ordered Tree Binding: RBTree, WBTree, SkipList, OrderedMap
// (Automatically dispatches mds_bpt for number keys & mds_sbpt for string keys)
// =========================================================================

static JSValue mds_ord_ctor_impl(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv,
    mds_kind_t kind, JSClassID cid, int force_str, const char* who)
{
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "%s: expected a single options object", who);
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

    void* st = NULL;
    const mds_store_ops_t* ops = is_str ? &mds_sbpt_ops : &mds_bpt_ops;
    int rc = MDS_OK;
    if (is_str) {
        sbpt_store_t* sst = NULL;
        rc = mds_sbpt_ops_create_st(kind, &opts, &sst);
        st = sst;
    } else {
        bpt_store_t* bst = NULL;
        rc = mds_bpt_ops_create_st(kind, &opts, &bst);
        st = bst;
    }
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, who);
    rc = is_str ? mds_sbpt_init((sbpt_store_t*)st) : mds_bpt_init((bpt_store_t*)st, MDS_BPT_KV);
    if (rc != MDS_OK) {
        (void)ops->close_fn(st);
        return mds_js_throw(ctx, rc, who);
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)ops->close_fn(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = ops;
    obj->kind = kind;
    return dyn_res_wrap(ctx, new_target, cid, obj, mds_js_common_dispose);
}

static JSValue mds_ord_open_dual(JSContext* ctx, int argc, JSValueConst* argv,
    mds_kind_t kind, JSClassID cid, const char* who)
{
    if (argc != 1 || !JS_IsObject(argv[0]) || JS_IsNull(argv[0]) || JS_IsArray(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "%s: options object with path is required", who);
    static const char* const open_keys[] = {
        "path", "readOnly", "preload", "partitionSize", "metaPartitionSize", "maxResidentBytes",
    };
    if (dyn_opts_strict(ctx, argv[0], open_keys, (int)countof(open_keys)) < 0)
        return JS_EXCEPTION;
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, who) < 0)
        return JS_EXCEPTION;
    if (!opts.path || !opts.path[0]) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_ThrowTypeError(ctx, "%s: options.path is required", who);
    }
    bpt_opts_t bo;
    MDS_COPY_OPTS(bo, opts);
    bpt_store_t* bst = NULL;
    int rc = bpt_store_open((bpt_kind_t)kind, &bo, &bst);
    if (rc != MDS_OK) {
        mds_js_release_opts(ctx, ph, pv);
        return mds_js_throw(ctx, rc, who);
    }
    uint32_t magic = 0u;
    memcpy(&magic, bpt_store_smeta_const(bst), sizeof(magic));
    void* st = bst;
    const mds_store_ops_t* ops = &mds_bpt_ops;
    if (magic == MDS_SBPT_MAGIC) {
        (void)bpt_store_close(bst);
        sbpt_opts_t so;
        MDS_COPY_OPTS(so, opts);
        sbpt_store_t* sst = NULL;
        rc = sbpt_store_open((sbpt_kind_t)kind, &so, &sst);
        mds_js_release_opts(ctx, ph, pv);
        if (rc != MDS_OK)
            return mds_js_throw(ctx, rc, who);
        st = sst;
        ops = &mds_sbpt_ops;
        rc = mds_sbpt_validate_open(sst);
    } else {
        mds_js_release_opts(ctx, ph, pv);
        rc = mds_bpt_validate_open(bst);
    }
    if (rc != MDS_OK) {
        (void)ops->close_fn(st);
        return mds_js_throw(ctx, rc, who);
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)ops->close_fn(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = ops;
    obj->kind = kind;
    return dyn_res_wrap(ctx, JS_UNDEFINED, cid, obj, mds_js_common_dispose);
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
    return mds_ord_open_dual(ctx, argc, argv, MDS_KIND_RBTREE, mds_rb_cid, "RBTree.open");
}
static JSValue mds_wb_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_ord_open_dual(ctx, argc, argv, MDS_KIND_WBTREE, mds_wb_cid, "WBTree.open");
}
static JSValue mds_sl_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_ord_open_dual(ctx, argc, argv, MDS_KIND_SKIPLIST, mds_sl_cid, "SkipList.open");
}
static JSValue mds_omap_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_ORDEREDMAP, mds_omap_cid,
        &mds_sbpt_ops, mds_sbpt_ops_open_st, mds_sbpt_val_open, "OrderedMap.open");
}

static JSValue mds_ord_set_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int which)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ord_cid_for(which), 1, "OrderedTree.set");
    if (!o)
        return JS_EXCEPTION;
    if (o->ops->is_readonly(o->st))
        return mds_js_throw(ctx, MDS_ERR_RDONLY, "OrderedTree.set");
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "set: key and value required");
    if (mds_ord_is_str(o)) {
        size_t kl = 0u;
        const char* ks = JS_ToCStringLen(ctx, &kl, argv[0]);
        if (!ks)
            return JS_EXCEPTION;
        sbpt_dval_t dv = sbpt_dval_undef();
        if (mds_sbpt_ops_js_to_dval(ctx, o->st, mds_sbpt_blob_part_ptr(o->st), argv[1], &dv) < 0) {
            JS_FreeCString(ctx, ks);
            return JS_EXCEPTION;
        }
        int rep = 0;
        int rc = mds_sbpt_set(o->st, ks, kl, dv, &rep);
        JS_FreeCString(ctx, ks);
        if (rc != MDS_OK) {
            if (sbpt_dval_is_ref(dv))
                sbpt_dval_release(o->st, dv);
            return mds_js_throw(ctx, rc, "set");
        }
        return JS_DupValue(ctx, tv);
    }
    uint64_t k = 0u;
    if (mds_ord_num_key(ctx, argv[0], 0, &k, NULL, "set") < 0)
        return JS_EXCEPTION;
    bpt_dval_t dv = bpt_dval_undef();
    if (mds_bpt_ops_js_to_dval(ctx, o->st, mds_bpt_blob_part_ptr(o->st), argv[1], &dv) < 0)
        return JS_EXCEPTION;
    int rep = 0;
    int rc = mds_bpt_set(o->st, k, dv, 0u, &rep);
    if (rc != MDS_OK) {
        if (bpt_dval_is_ref(dv))
            bpt_dval_release(o->st, dv);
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
    if (is_write && o->ops->is_readonly(o->st))
        return mds_js_throw(ctx, MDS_ERR_RDONLY, op == 14 ? "clear" : "delete");
    int is_str = mds_ord_is_str(o);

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
            sbpt_dval_t dv = sbpt_dval_undef();
            int fnd = 0;
            int rc = mds_sbpt_get(o->st, ks, kl, &dv, &fnd);
            JS_FreeCString(ctx, ks);
            if (rc != MDS_OK)
                return mds_js_throw(ctx, rc, "get");
            if (op == 1)
                return JS_NewBool(ctx, fnd);
            return fnd ? mds_sbpt_ops_dval_to_js(ctx, o->st, dv) : JS_UNDEFINED;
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
        bpt_dval_t dv = bpt_dval_undef();
        int fnd = 0;
        int rc = mds_bpt_get(o->st, k, &dv, NULL, &fnd);
        if (rc != MDS_OK)
            return mds_js_throw(ctx, rc, "get");
        if (op == 1)
            return JS_NewBool(ctx, fnd);
        return fnd ? mds_bpt_ops_dval_to_js(ctx, o->st, dv) : JS_UNDEFINED;
    }

    if (op >= 3 && op <= 8) {
        if (is_str) {
            sbpt_dval_t out_k = sbpt_dval_undef();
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
            return fnd ? mds_sbpt_key_to_js(ctx, o->st, out_k) : JS_UNDEFINED;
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
        JSValue vv = JS_UNDEFINED;
        int fnd = 0;
        int rc = MDS_OK;
        if (is_str) {
            sbpt_dval_t kd = sbpt_dval_undef();
            sbpt_dval_t dv = sbpt_dval_undef();
            rc = mds_sbpt_at(o->st, (uint64_t)idx, &kd, &dv, &fnd);
            if (rc != MDS_OK)
                return mds_js_throw(ctx, rc, "at");
            if (!fnd)
                return JS_UNDEFINED;
            kv = mds_sbpt_key_to_js(ctx, o->st, kd);
            if (JS_IsException(kv))
                return JS_EXCEPTION;
            vv = mds_sbpt_ops_dval_to_js(ctx, o->st, dv);
        } else {
            uint64_t k = 0u;
            bpt_dval_t dv = bpt_dval_undef();
            rc = mds_bpt_at(o->st, (uint64_t)idx, &k, &dv, &fnd);
            if (rc != MDS_OK)
                return mds_js_throw(ctx, rc, "at");
            if (!fnd)
                return JS_UNDEFINED;
            kv = JS_NewFloat64(ctx, mds_ord_to_f64(k));
            if (JS_IsException(kv))
                return JS_EXCEPTION;
            vv = mds_bpt_ops_dval_to_js(ctx, o->st, dv);
        }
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
    if (op == 11) {
        for (size_t i = 0; i < n; i++) {
            JSValue ks = mds_sbpt_key_to_js(ctx, o->st, items[i].key);
            if (JS_IsException(ks)) {
                free(items);
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
            JS_SetPropertyUint32(ctx, arr, (uint32_t)i, ks);
        }
        free(items);
        return arr;
    }
    if (op == 13) {
        // Materialize all leaf-local keys BEFORE decoding any JS value (blocks re-entrant globalThis.Date mutation)
        for (size_t i = 0; i < n; i++) {
            JSValue ks = mds_sbpt_key_to_js(ctx, o->st, items[i].key);
            if (JS_IsException(ks)) {
                free(items);
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
            JSValue pair = JS_NewArray(ctx);
            if (JS_IsException(pair)) {
                JS_FreeValue(ctx, ks);
                free(items);
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
            JS_SetPropertyUint32(ctx, pair, 0, ks);
            JS_SetPropertyUint32(ctx, arr, (uint32_t)i, pair);
        }
    }
    uint64_t vep = sbpt_store_val_pin(o->st);
    for (size_t i = 0; i < n; i++) {
        JSValue vs = mds_sbpt_ops_dval_to_js(ctx, o->st, items[i].val);
        if (JS_IsException(vs)) {
            if (vep) {
                sbpt_store_val_unpin_only(o->st, vep);
                sbpt_store_val_sweep(o->st, 0);
            }
            free(items);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (op == 12) {
            JS_SetPropertyUint32(ctx, arr, (uint32_t)i, vs);
        } else {
            JSValue pair = JS_GetPropertyUint32(ctx, arr, (uint32_t)i);
            if (JS_IsException(pair)) {
                JS_FreeValue(ctx, vs);
                if (vep) {
                    sbpt_store_val_unpin_only(o->st, vep);
                    sbpt_store_val_sweep(o->st, 0);
                }
                free(items);
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
            JS_SetPropertyUint32(ctx, pair, 1, vs);
            JS_FreeValue(ctx, pair);
        }
    }
    if (vep) {
        sbpt_store_val_unpin_only(o->st, vep);
        sbpt_store_val_sweep(o->st, 0);
    }
    free(items);
    return arr;
}

static int mds_parse_opt_nonneg_limit(JSContext* ctx, JSValueConst v, size_t* out, const char* who, const char* field)
{
    double d = 0.0;
    if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) < 0) {
        JS_ThrowTypeError(ctx, "%s: %s must be a non-negative integer", who, field);
        return -1;
    }
    if (!isfinite(d) || d != floor(d) || d < 0.0 || d > 9007199254740991.0) {
        JS_ThrowRangeError(ctx, "%s: %s must be a safe non-negative integer", who, field);
        return -1;
    }
    *out = (size_t)(uint64_t)d;
    return 0;
}

static JSValue mds_omap_pairs_to_js(JSContext* ctx, sbpt_store_t* st, const mds_sbpt_kv_t* items, size_t n)
{
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return JS_EXCEPTION;
    // Pass 1: materialize all keys (including leaf-local arena keys) before invoking any JS value constructor
    for (size_t i = 0; i < n; i++) {
        JSValue ks = mds_sbpt_key_to_js(ctx, st, items[i].key);
        if (JS_IsException(ks)) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        JSValue pair = JS_NewArray(ctx);
        if (JS_IsException(pair)) {
            JS_FreeValue(ctx, ks);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        JS_SetPropertyUint32(ctx, pair, 0, ks);
        JS_SetPropertyUint32(ctx, arr, (uint32_t)i, pair);
    }
    // Pass 2: decode values under val_epoch pin so re-entrant JS overrides cannot UAF blob values
    uint64_t vep = sbpt_store_val_pin(st);
    for (size_t i = 0; i < n; i++) {
        JSValue vs = mds_sbpt_ops_dval_to_js(ctx, st, items[i].val);
        if (JS_IsException(vs)) {
            if (vep) {
                sbpt_store_val_unpin_only(st, vep);
                sbpt_store_val_sweep(st, 0);
            }
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        JSValue pair = JS_GetPropertyUint32(ctx, arr, (uint32_t)i);
        if (JS_IsException(pair)) {
            JS_FreeValue(ctx, vs);
            if (vep) {
                sbpt_store_val_unpin_only(st, vep);
                sbpt_store_val_sweep(st, 0);
            }
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        JS_SetPropertyUint32(ctx, pair, 1, vs);
        JS_FreeValue(ctx, pair);
    }
    if (vep) {
        sbpt_store_val_unpin_only(st, vep);
        sbpt_store_val_sweep(st, 0);
    }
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
    if (argc >= 3 && !JS_IsUndefined(argv[2])) {
        static const char* const range_keys[] = { "limit", "reverse" };
        if (!JS_IsObject(argv[2]) || JS_IsNull(argv[2]) || JS_IsArray(ctx, argv[2])
            || dyn_opts_strict(ctx, argv[2], range_keys, 2) < 0) {
            JS_FreeCString(ctx, ls);
            JS_FreeCString(ctx, hs);
            return JS_HasException(ctx) ? JS_EXCEPTION
                                        : JS_ThrowTypeError(ctx, "OrderedMap.rangeQuery: options must be an object");
        }
        JSValue lv = JS_GetPropertyStr(ctx, argv[2], "limit");
        if (JS_IsException(lv)) {
            JS_FreeCString(ctx, ls);
            JS_FreeCString(ctx, hs);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(lv)) {
            if (mds_parse_opt_nonneg_limit(ctx, lv, &limit, "OrderedMap.rangeQuery", "limit") < 0) {
                JS_FreeValue(ctx, lv);
                JS_FreeCString(ctx, ls);
                JS_FreeCString(ctx, hs);
                return JS_EXCEPTION;
            }
        }
        JS_FreeValue(ctx, lv);
        JSValue rv = JS_GetPropertyStr(ctx, argv[2], "reverse");
        if (JS_IsException(rv)) {
            JS_FreeCString(ctx, ls);
            JS_FreeCString(ctx, hs);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(rv)) {
            if (!JS_IsBool(rv)) {
                JS_FreeValue(ctx, rv);
                JS_FreeCString(ctx, ls);
                JS_FreeCString(ctx, hs);
                return JS_ThrowTypeError(ctx, "OrderedMap.rangeQuery: reverse must be a boolean");
            }
            rev = JS_ToBool(ctx, rv) > 0;
        }
        JS_FreeValue(ctx, rv);
    }
    mds_sbpt_kv_t* items = NULL;
    size_t n = 0u;
    int rc = mds_sbpt_range(o->st, 1, ls, ll, 1, hs, hl, rev, limit, &items, &n);
    JS_FreeCString(ctx, ls);
    JS_FreeCString(ctx, hs);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "OrderedMap.rangeQuery");
    JSValue arr = mds_omap_pairs_to_js(ctx, o->st, items, n);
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
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        static const char* const pfx_keys[] = { "limit" };
        if (!JS_IsObject(argv[1]) || JS_IsNull(argv[1]) || JS_IsArray(ctx, argv[1])
            || dyn_opts_strict(ctx, argv[1], pfx_keys, 1) < 0) {
            JS_FreeCString(ctx, ps);
            return JS_HasException(ctx) ? JS_EXCEPTION
                                        : JS_ThrowTypeError(ctx, "OrderedMap.prefix: options must be an object");
        }
        JSValue lv = JS_GetPropertyStr(ctx, argv[1], "limit");
        if (JS_IsException(lv)) {
            JS_FreeCString(ctx, ps);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(lv)) {
            if (mds_parse_opt_nonneg_limit(ctx, lv, &limit, "OrderedMap.prefix", "limit") < 0) {
                JS_FreeValue(ctx, lv);
                JS_FreeCString(ctx, ps);
                return JS_EXCEPTION;
            }
        }
        JS_FreeValue(ctx, lv);
    }
    mds_sbpt_kv_t* items = NULL;
    size_t n = 0u;
    int rc = mds_sbpt_prefix(o->st, ps, pl, limit, &items, &n);
    JS_FreeCString(ctx, ps);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "OrderedMap.prefix");
    JSValue arr = mds_omap_pairs_to_js(ctx, o->st, items, n);
    free(items);
    return arr;
}

static JSValue mds_omap_del_range_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_omap_cid, 1, "OrderedMap.deleteRange");
    if (!o)
        return JS_EXCEPTION;
    if (sbpt_store_is_readonly(o->st))
        return mds_js_throw(ctx, MDS_ERR_RDONLY, "OrderedMap.deleteRange");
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
    uint64_t sz = mds_ord_is_str(o) ? mds_sbpt_size(o->st) : mds_bpt_size(o->st);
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

static const JSCFunctionListEntry mds_rb_static[] = { JS_CFUNC_DEF("open", 1, mds_rb_open) };
static const JSCFunctionListEntry mds_wb_static[] = { JS_CFUNC_DEF("open", 1, mds_wb_open) };
static const JSCFunctionListEntry mds_sl_static[] = { JS_CFUNC_DEF("open", 1, mds_sl_open) };
static const JSCFunctionListEntry mds_omap_static[] = { JS_CFUNC_DEF("open", 1, mds_omap_open) };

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
