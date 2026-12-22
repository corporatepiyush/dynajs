#include "mmapds-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

#include "core/mmapds/mds-xarray.h"

MDS_DEFINE_VAL_STORE_OPS(mds_xa_ops, bpt, mds_bpt_compact(s));
static int mds_xa_ops_val_open(void* st) { return mds_bpt_validate_open((bpt_store_t*)st); }

#include <math.h>
#include <stdlib.h>

static JSClassID mds_xa_cid;

static int mds_xa_u64_arg(JSContext* ctx, JSValueConst v, uint64_t* out, const char* who)
{
    if (JS_IsBigInt(ctx, v)) {
        int64_t s = 0;
        if (JS_ToBigInt64(ctx, &s, v) < 0)
            return -1;
        uint64_t u = (uint64_t)s;
        JSValue back = JS_NewBigUint64(ctx, u);
        if (JS_IsException(back))
            return -1;
        int same = JS_StrictEq(ctx, back, v);
        JS_FreeValue(ctx, back);
        if (!same) {
            JS_ThrowRangeError(ctx, "%s: index must be in 0..2^64-1", who);
            return -1;
        }
        *out = u;
        return 0;
    }
    if (JS_IsNumber(v)) {
        double d = 0.0;
        if (JS_ToFloat64(ctx, &d, v) < 0 || !isfinite(d) || d != floor(d) || d < 0.0 || d > 9007199254740991.0) {
            JS_ThrowRangeError(ctx, "%s: index must be a non-negative safe integer or uint64 bigint", who);
            return -1;
        }
        *out = (uint64_t)d;
        return 0;
    }
    JS_ThrowTypeError(ctx, "%s: index must be a number or bigint", who);
    return -1;
}

static JSValue mds_xa_u64_to_js(JSContext* ctx, uint64_t u)
{
    if (u <= 9007199254740991ull)
        return JS_NewInt64(ctx, (int64_t)u);
    return JS_NewBigUint64(ctx, u);
}

static JSValue mds_xa_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "XArray: expected a single options object");
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc > 0) {
        if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "XArray") < 0)
            return JS_EXCEPTION;
    } else {
        memset(&opts, 0, sizeof(opts));
    }
    bpt_store_t* st = NULL;
    int rc = mds_xa_ops_create_st(MDS_KIND_XARRAY, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "XArray");
    rc = mds_xa_init(st);
    if (rc != MDS_OK) {
        (void)bpt_store_close(st);
        return mds_js_throw(ctx, rc, "XArray");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)bpt_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_xa_ops;
    obj->kind = MDS_KIND_XARRAY;
    return dyn_res_wrap(ctx, new_target, mds_xa_cid, obj, mds_js_common_dispose);
}

static JSValue mds_xa_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_XARRAY, mds_xa_cid, &mds_xa_ops, mds_xa_ops_open_st, mds_xa_ops_val_open, "XArray.open");
}

static JSValue mds_xa_set_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_xa_cid, 1, "XArray.set");
    if (!o)
        return JS_EXCEPTION;
    if (bpt_store_is_readonly(o->st))
        return mds_js_throw(ctx, MDS_ERR_RDONLY, "XArray.set");
    uint64_t idx = 0u;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "XArray.set: index and value required");
    if (mds_xa_u64_arg(ctx, argv[0], &idx, "XArray.set") < 0)
        return JS_EXCEPTION;
    bpt_dval_t v = bpt_dval_undef();
    if (mds_xa_ops_js_to_dval(ctx, o->st, mds_xa_blob_part_ptr(o->st), argv[1], &v) < 0)
        return JS_EXCEPTION;
    int rc = mds_xa_set(o->st, idx, v);
    if (rc != MDS_OK) {
        if (bpt_dval_is_ref(v))
            bpt_dval_release(o->st, v);
        return mds_js_throw(ctx, rc, "XArray.set");
    }
    return JS_DupValue(ctx, tv);
}

static JSValue mds_xa_get_has_del(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    const char* who = magic == 0 ? "XArray.get" : magic == 1 ? "XArray.has" : "XArray.delete";
    MDS_GET_OBJ(o, ctx, tv, mds_xa_cid, magic == 2, who);
    if (!o)
        return JS_EXCEPTION;
    if (magic == 2 && bpt_store_is_readonly(o->st))
        return mds_js_throw(ctx, MDS_ERR_RDONLY, who);
    uint64_t idx = 0u;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "%s: index required", who);
    if (mds_xa_u64_arg(ctx, argv[0], &idx, who) < 0)
        return JS_EXCEPTION;
    int flag = 0;
    bpt_dval_t val = bpt_dval_undef();
    int rc = (magic == 2) ? mds_xa_delete(o->st, idx, &flag)
                          : mds_xa_get(o->st, idx, magic == 0 ? &val : NULL, &flag);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, who);
    if (magic == 0)
        return flag ? mds_xa_ops_dval_to_js(ctx, o->st, val) : JS_UNDEFINED;
    return JS_NewBool(ctx, flag);
}

static JSValue mds_xa_mark_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    const char* who = magic ? "XArray.isMarked" : "XArray.mark";
    MDS_GET_OBJ(o, ctx, tv, mds_xa_cid, !magic, who);
    if (!o)
        return JS_EXCEPTION;
    if (!magic && bpt_store_is_readonly(o->st))
        return mds_js_throw(ctx, MDS_ERR_RDONLY, who);
    uint64_t idx = 0u;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "%s: index and mark required", who);
    if (mds_xa_u64_arg(ctx, argv[0], &idx, who) < 0)
        return JS_EXCEPTION;
    double dm = 0.0;
    if (!JS_IsNumber(argv[1]) || JS_ToFloat64(ctx, &dm, argv[1]) < 0 || !isfinite(dm)
        || dm != floor(dm) || dm < 0.0 || dm > 2.0)
        return JS_ThrowRangeError(ctx, "%s: mark must be 0, 1, or 2", who);
    int on = 1;
    if (!magic && argc > 2 && !JS_IsUndefined(argv[2])) {
        if (!JS_IsBool(argv[2]))
            return JS_ThrowTypeError(ctx, "%s: on must be a boolean", who);
        on = JS_ToBool(ctx, argv[2]) ? 1 : 0;
    }
    int res = 0;
    int rc = magic ? mds_xa_is_marked(o->st, idx, (uint32_t)dm, &res)
                   : mds_xa_mark(o->st, idx, (uint32_t)dm, on, &res);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, who);
    return JS_NewBool(ctx, res);
}

static JSValue mds_xa_next_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    const char* who = magic ? "XArray.nextMarked" : "XArray.next";
    MDS_GET_OBJ(o, ctx, tv, mds_xa_cid, 0, who);
    if (!o)
        return JS_EXCEPTION;
    uint32_t mark = 0u;
    int arg0 = 0;
    if (magic) {
        double dm = 0.0;
        if (argc < 1 || !JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &dm, argv[0]) < 0
            || !isfinite(dm) || dm != floor(dm) || dm < 0.0 || dm > 2.0)
            return JS_ThrowRangeError(ctx, "%s: mark must be 0, 1, or 2", who);
        mark = (uint32_t)dm;
        arg0 = 1;
    }
    uint64_t from = 0u, max = UINT64_MAX;
    if (argc > arg0 && !JS_IsUndefined(argv[arg0]) && mds_xa_u64_arg(ctx, argv[arg0], &from, who) < 0)
        return JS_EXCEPTION;
    if (argc > arg0 + 1 && !JS_IsUndefined(argv[arg0 + 1]) && mds_xa_u64_arg(ctx, argv[arg0 + 1], &max, who) < 0)
        return JS_EXCEPTION;
    uint64_t k = 0u;
    bpt_dval_t v = bpt_dval_undef();
    int found = 0;
    int rc = magic ? mds_xa_next_marked(o->st, mark, from, max, &k, &v, &found)
                   : mds_xa_next(o->st, from, max, &k, &v, &found);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, who);
    if (!found)
        return JS_UNDEFINED;
    JSValue kv = mds_xa_u64_to_js(ctx, k);
    if (JS_IsException(kv))
        return kv;
    JSValue vv = mds_xa_ops_dval_to_js(ctx, o->st, v);
    if (JS_IsException(vv)) {
        JS_FreeValue(ctx, kv);
        return vv;
    }
    JSValue pair = JS_NewArray(ctx);
    if (JS_IsException(pair)) {
        JS_FreeValue(ctx, kv);
        JS_FreeValue(ctx, vv);
        return pair;
    }
    if (JS_DefinePropertyValueUint32(ctx, pair, 0, kv, JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueUint32(ctx, pair, 1, vv, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, pair);
        return JS_EXCEPTION;
    }
    return pair;
}

static JSValue mds_xa_erase_range_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_xa_cid, 1, "XArray.eraseRange");
    if (!o)
        return JS_EXCEPTION;
    if (bpt_store_is_readonly(o->st))
        return mds_js_throw(ctx, MDS_ERR_RDONLY, "XArray.eraseRange");
    uint64_t from = 0u, max = UINT64_MAX;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "XArray.eraseRange: from and max required");
    if (mds_xa_u64_arg(ctx, argv[0], &from, "XArray.eraseRange") < 0
        || mds_xa_u64_arg(ctx, argv[1], &max, "XArray.eraseRange") < 0)
        return JS_EXCEPTION;
    uint64_t rem = 0u;
    int rc = mds_xa_erase_range(o->st, from, max, &rem);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "XArray.eraseRange");
    return JS_NewInt64(ctx, (int64_t)rem);
}

typedef struct {
    uint64_t from;
    uint64_t max;
    size_t limit;
    uint64_t* idx;
    size_t n;
    uint32_t mark;
    uint32_t pad0;
} mds_xa_fm_ud_t;

static void mds_xa_fm_work(mds_async_job_t* j)
{
    mds_xa_fm_ud_t* u = (mds_xa_fm_ud_t*)j->udata;
    j->err = mds_xa_find_marked(j->obj->st, u->mark, u->from, u->max, u->limit, &u->idx, &u->n);
}

static JSValue mds_xa_fm_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_xa_fm_ud_t* u = (mds_xa_fm_ud_t*)j->udata;
    double* out = (double*)malloc((u->n ? u->n : 1u) * sizeof(double));
    if (!out)
        return JS_ThrowOutOfMemory(ctx);
    for (size_t i = 0; i < u->n; i++) {
        if (u->idx[i] > 9007199254740991ull) {
            free(out);
            return JS_ThrowRangeError(ctx, "XArray.findMarked: index exceeds 2^53-1");
        }
        out[i] = (double)u->idx[i];
    }
    return mds_js_take_ta(ctx, out, u->n * sizeof(double), "Float64Array");
}

static void mds_xa_fm_free(mds_async_job_t* j)
{
    mds_xa_fm_ud_t* u = (mds_xa_fm_ud_t*)j->udata;
    free(u->idx);
    free(u);
}

static JSValue mds_xa_find_marked_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    double dm = 0.0;
    if (argc < 1 || !JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &dm, argv[0]) < 0
        || !isfinite(dm) || dm != floor(dm) || dm < 0.0 || dm > 2.0)
        return JS_ThrowRangeError(ctx, "XArray.findMarked: mark must be 0..2");
    uint64_t from = 0u, max = UINT64_MAX;
    size_t limit = 65536u;
    if (argc > 1 && !JS_IsUndefined(argv[1]) && mds_xa_u64_arg(ctx, argv[1], &from, "XArray.findMarked") < 0)
        return JS_EXCEPTION;
    if (argc > 2 && !JS_IsUndefined(argv[2]) && mds_xa_u64_arg(ctx, argv[2], &max, "XArray.findMarked") < 0)
        return JS_EXCEPTION;
    if (argc > 3 && !JS_IsUndefined(argv[3])) {
        double dl = 0.0;
        if (!JS_IsNumber(argv[3]) || JS_ToFloat64(ctx, &dl, argv[3]) < 0 || !isfinite(dl)
            || dl != floor(dl) || dl < 0.0 || dl > 10000000.0)
            return JS_ThrowRangeError(ctx, "XArray.findMarked: invalid limit");
        limit = (size_t)dl;
    }
    mds_xa_fm_ud_t* u = (mds_xa_fm_ud_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->mark = (uint32_t)dm;
    u->from = from;
    u->max = max;
    u->limit = limit;
    return mds_js_submit_job(ctx, tv, mds_xa_cid, 0, mds_xa_fm_work, mds_xa_fm_finish,
        mds_xa_fm_free, u, "XArray.findMarked");
}

typedef struct {
    uint64_t lo;
    uint64_t hi;
    uint64_t after;
    size_t limit;
    uint64_t* keys;
    bpt_dval_t* vals;
    size_t n;
    uint64_t next;
    int has_after;
    int has_more;
} mds_xa_scan_ud_t;

static void mds_xa_scan_work(mds_async_job_t* j)
{
    mds_xa_scan_ud_t* u = (mds_xa_scan_ud_t*)j->udata;
    if (u->limit > SIZE_MAX / sizeof(bpt_dval_t)) {
        j->err = MDS_ERR_OOM;
        return;
    }
    uint64_t* keys = (uint64_t*)malloc(u->limit * sizeof(uint64_t));
    if (!keys) {
        j->err = MDS_ERR_OOM;
        return;
    }
    bpt_dval_t* vals = (bpt_dval_t*)malloc(u->limit * sizeof(bpt_dval_t));
    if (!vals) {
        free(keys);
        j->err = MDS_ERR_OOM;
        return;
    }
    u->keys = keys;
    u->vals = vals;
    j->err = mds_bpt_scan(j->obj->st, u->lo, u->hi, u->has_after, u->after, u->limit,
        u->keys, u->vals, &u->n, &u->has_more, &u->next);
}

static JSValue mds_xa_scan_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_xa_scan_ud_t* u = (mds_xa_scan_ud_t*)j->udata;
    JSValue items = JS_NewArray(ctx);
    if (JS_IsException(items))
        return items;
    for (size_t i = 0; i < u->n; i++) {
        JSValue kv = mds_xa_u64_to_js(ctx, u->keys[i]);
        if (JS_IsException(kv)) {
            JS_FreeValue(ctx, items);
            return kv;
        }
        JSValue vv = mds_xa_ops_dval_to_js(ctx, j->obj->st, u->vals[i]);
        if (JS_IsException(vv)) {
            JS_FreeValue(ctx, kv);
            JS_FreeValue(ctx, items);
            return vv;
        }
        JSValue pair = JS_NewArray(ctx);
        if (JS_IsException(pair)) {
            JS_FreeValue(ctx, kv);
            JS_FreeValue(ctx, vv);
            JS_FreeValue(ctx, items);
            return pair;
        }
        if (JS_DefinePropertyValueUint32(ctx, pair, 0, kv, JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueUint32(ctx, pair, 1, vv, JS_PROP_C_W_E) < 0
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
    JSValue nc = u->has_more ? mds_xa_u64_to_js(ctx, u->next) : JS_UNDEFINED;
    if (JS_IsException(nc)) {
        JS_FreeValue(ctx, items);
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, res, "items", items, JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, res, "nextCursor", nc, JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, res, "done", JS_NewBool(ctx, !u->has_more), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    return res;
}

static void mds_xa_scan_free(mds_async_job_t* j)
{
    mds_xa_scan_ud_t* u = (mds_xa_scan_ud_t*)j->udata;
    free(u->keys);
    free(u->vals);
    free(u);
}

static JSValue mds_xa_scan_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    uint64_t lo = 0u, hi = UINT64_MAX, after = 0u;
    int has_after = 0;
    size_t limit = 1024u;
    if (argc > 0 && !JS_IsUndefined(argv[0]) && mds_xa_u64_arg(ctx, argv[0], &lo, "XArray.scan") < 0)
        return JS_EXCEPTION;
    if (argc > 1 && !JS_IsUndefined(argv[1]) && mds_xa_u64_arg(ctx, argv[1], &hi, "XArray.scan") < 0)
        return JS_EXCEPTION;
    if (argc > 2 && !JS_IsUndefined(argv[2])) {
        static const char* const scan_keys[] = { "after", "limit" };
        if (!JS_IsObject(argv[2]) || JS_IsNull(argv[2]) || JS_IsArray(ctx, argv[2]) || JS_IsFunction(ctx, argv[2]))
            return JS_ThrowTypeError(ctx, "XArray.scan: options must be an object");
        if (dyn_opts_strict(ctx, argv[2], scan_keys, 2) < 0)
            return JS_EXCEPTION;
        JSValue av = JS_GetPropertyStr(ctx, argv[2], "after");
        if (JS_IsException(av))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(av)) {
            if (mds_xa_u64_arg(ctx, av, &after, "XArray.scan") < 0) {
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
            if (!JS_IsNumber(lv) || JS_ToFloat64(ctx, &dl, lv) < 0 || !isfinite(dl) || dl != floor(dl)
                || dl < 1.0 || dl > 1000000.0) {
                JS_FreeValue(ctx, lv);
                return JS_ThrowRangeError(ctx, "XArray.scan: limit must be 1..1000000");
            }
            limit = (size_t)dl;
        }
        JS_FreeValue(ctx, lv);
    }
    mds_xa_scan_ud_t* u = (mds_xa_scan_ud_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->lo = lo;
    u->hi = hi;
    u->has_after = has_after;
    u->after = after;
    u->limit = limit;
    return mds_js_submit_job(ctx, tv, mds_xa_cid, 0, mds_xa_scan_work, mds_xa_scan_finish,
        mds_xa_scan_free, u, "XArray.scan");
}

static JSValue mds_xa_clear_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_xa_cid, 1, "XArray.clear");
    if (!o)
        return JS_EXCEPTION;
    if (bpt_store_is_readonly(o->st))
        return mds_js_throw(ctx, MDS_ERR_RDONLY, "XArray.clear");
    int rc = mds_xa_clear(o->st);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "XArray.clear");
    return JS_UNDEFINED;
}

static JSValue mds_xa_size_js(JSContext* ctx, JSValueConst tv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_xa_cid, 0, "XArray.size");
    if (!o)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, (int64_t)mds_xa_size(o->st));
}

static JSValue mds_xa_persist(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_xa_cid, "XArray.persist");
}
static JSValue mds_xa_verify(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_xa_cid, "XArray.verify");
}
static JSValue mds_xa_evict(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_xa_cid, "XArray.evictCold");
}
static JSValue mds_xa_compact(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_xa_cid, "XArray.compact");
}
static JSValue mds_xa_stats(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_xa_cid, "XArray.mmapStats");
}

static const JSCFunctionListEntry mds_xa_proto[] = {
    JS_CGETSET_DEF("size", mds_xa_size_js, NULL),
    JS_CFUNC_DEF("set", 2, mds_xa_set_js),
    JS_CFUNC_MAGIC_DEF("get", 1, mds_xa_get_has_del, 0),
    JS_CFUNC_MAGIC_DEF("has", 1, mds_xa_get_has_del, 1),
    JS_CFUNC_MAGIC_DEF("delete", 1, mds_xa_get_has_del, 2),
    JS_CFUNC_MAGIC_DEF("mark", 3, mds_xa_mark_js, 0),
    JS_CFUNC_MAGIC_DEF("isMarked", 2, mds_xa_mark_js, 1),
    JS_CFUNC_MAGIC_DEF("next", 2, mds_xa_next_js, 0),
    JS_CFUNC_MAGIC_DEF("nextMarked", 3, mds_xa_next_js, 1),
    JS_CFUNC_DEF("eraseRange", 2, mds_xa_erase_range_js),
    JS_CFUNC_DEF("findMarked", 4, mds_xa_find_marked_js),
    JS_CFUNC_DEF("scan", 3, mds_xa_scan_js),
    JS_CFUNC_DEF("clear", 0, mds_xa_clear_js),
    JS_CFUNC_DEF("persist", 1, mds_xa_persist),
    JS_CFUNC_DEF("verify", 0, mds_xa_verify),
    JS_CFUNC_DEF("evictCold", 0, mds_xa_evict),
    JS_CFUNC_DEF("compact", 0, mds_xa_compact),
    JS_CFUNC_DEF("mmapStats", 0, mds_xa_stats),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "MmapXArray", JS_PROP_CONFIGURABLE),
};

static const JSCFunctionListEntry mds_xa_static[] = { JS_CFUNC_DEF("open", 1, mds_xa_open) };
static JSClassDef mds_xa_class = { "XArray", .finalizer = dyn_res_finalizer };

int mds_xarray_register(JSContext* ctx, JSModuleDef* m)
{
    return dyn_register_class_static(ctx, m, &mds_xa_cid, &mds_xa_class,
        mds_xa_proto, countof(mds_xa_proto), mds_xa_static, countof(mds_xa_static),
        mds_xa_ctor, "XArray");
}

#endif
