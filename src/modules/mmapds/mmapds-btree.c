#include "mmapds-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

#include "core/mmapds/mds-bptree.h"

MDS_DEFINE_VAL_STORE_OPS(mds_bt_ops, bpt, mds_bpt_compact(s));
static int mds_bt_ops_val_open(void* st) { return mds_bpt_validate_open((bpt_store_t*)st); }

#include <math.h>
#include <stdlib.h>

static JSClassID mds_btree_class_id;

#define MDS_BT_GET(var, ctx, tv, w, who) MDS_GET_OBJ(var, ctx, tv, mds_btree_class_id, w, who)

static int mds_num_key_arg(JSContext* ctx, JSValueConst v, uint64_t* out, const char* who)
{
    double d = 0.0;
    if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) < 0 || isnan(d)) {
        JS_ThrowTypeError(ctx, "%s: key must be a non-NaN number", who);
        return -1;
    }
    *out = mds_f64_to_ord(d);
    return 0;
}

static JSValue mds_btree_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (JS_IsUndefined(new_target))
        return JS_ThrowTypeError(ctx, "BTree constructor requires 'new'");
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "BTree: expected a single options object");
    mds_opts_t opts = { 0 };
    const char* path_hold = NULL;
    JSValue path_val = JS_UNDEFINED;
    if (argc == 1 && mds_js_parse_opts(ctx, argv[0], NULL, &opts, &path_hold, &path_val, "BTree") < 0)
        return JS_EXCEPTION;
    if (argc == 0)
        memset(&opts, 0, sizeof(opts));

    bpt_store_t* st = NULL;
    int rc = mds_bt_ops_create_st(MDS_KIND_BTREE, &opts, &st);
    mds_js_release_opts(ctx, path_hold, path_val);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "BTree");
    rc = mds_bpt_init(st, MDS_BPT_KV);
    if (rc != MDS_OK) {
        (void)bpt_store_close(st);
        return mds_js_throw(ctx, rc, "BTree");
    }

    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)bpt_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_bt_ops;
    obj->kind = MDS_KIND_BTREE;
    return dyn_res_wrap(ctx, new_target, mds_btree_class_id, obj, mds_js_common_dispose);
}

static JSValue mds_btree_open(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_BTREE, mds_btree_class_id, &mds_bt_ops, mds_bt_ops_open_st, mds_bt_ops_val_open, "BTree.open");
}

static JSValue mds_btree_size(JSContext* ctx, JSValueConst this_val)
{
    MDS_BT_GET(obj, ctx, this_val, 0, "BTree.size");
    if (!obj)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, (int64_t)mds_bpt_size(obj->st));
}

static JSValue mds_btree_get(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    MDS_BT_GET(obj, ctx, this_val, 0, "BTree.get");
    if (!obj)
        return JS_EXCEPTION;
    uint64_t key = 0;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "BTree.get: key required");
    if (mds_num_key_arg(ctx, argv[0], &key, "BTree.get") < 0)
        return JS_EXCEPTION;
    bpt_dval_t val = bpt_dval_undef();
    int found = 0;
    int rc = mds_bpt_get(obj->st, key, &val, NULL, &found);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "BTree.get");
    if (!found)
        return JS_UNDEFINED;
    return mds_bt_ops_dval_to_js(ctx, obj->st, val);
}

static JSValue mds_btree_has(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    MDS_BT_GET(obj, ctx, this_val, 0, "BTree.has");
    if (!obj)
        return JS_EXCEPTION;
    uint64_t key = 0;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "BTree.has: key required");
    if (mds_num_key_arg(ctx, argv[0], &key, "BTree.has") < 0)
        return JS_EXCEPTION;
    int found = 0;
    int rc = mds_bpt_get(obj->st, key, NULL, NULL, &found);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "BTree.has");
    return found ? JS_TRUE : JS_FALSE;
}

static JSValue mds_btree_set(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    MDS_BT_GET(obj, ctx, this_val, 1, "BTree.set");
    if (!obj)
        return JS_EXCEPTION;
    if (bpt_store_is_readonly(obj->st))
        return mds_js_throw(ctx, MDS_ERR_RDONLY, "BTree.set");
    uint64_t key = 0;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "BTree.set: key required");
    if (mds_num_key_arg(ctx, argv[0], &key, "BTree.set") < 0)
        return JS_EXCEPTION;
    bpt_dval_t val = bpt_dval_undef();
    JSValueConst varg = argc > 1 ? argv[1] : JS_UNDEFINED;
    if (mds_bt_ops_js_to_dval(ctx, obj->st, mds_bpt_blob_part_ptr(obj->st), varg, &val) < 0)
        return JS_EXCEPTION;
    int replaced = 0;
    int rc = mds_bpt_set(obj->st, key, val, 0u, &replaced);
    if (rc != MDS_OK) {
        bpt_dval_release(obj->st, val);
        return mds_js_throw(ctx, rc, "BTree.set");
    }
    return JS_DupValue(ctx, this_val);
}

static JSValue mds_btree_delete(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    MDS_BT_GET(obj, ctx, this_val, 1, "BTree.delete");
    if (!obj)
        return JS_EXCEPTION;
    if (bpt_store_is_readonly(obj->st))
        return mds_js_throw(ctx, MDS_ERR_RDONLY, "BTree.delete");
    uint64_t key = 0;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "BTree.delete: key required");
    if (mds_num_key_arg(ctx, argv[0], &key, "BTree.delete") < 0)
        return JS_EXCEPTION;
    int existed = 0;
    int rc = mds_bpt_del(obj->st, key, &existed);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "BTree.delete");
    return existed ? JS_TRUE : JS_FALSE;
}

static JSValue mds_btree_clear(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_BT_GET(obj, ctx, this_val, 1, "BTree.clear");
    if (!obj)
        return JS_EXCEPTION;
    if (bpt_store_is_readonly(obj->st))
        return mds_js_throw(ctx, MDS_ERR_RDONLY, "BTree.clear");
    int rc = mds_bpt_clear(obj->st);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "BTree.clear");
    return JS_UNDEFINED;
}

static JSValue mds_btree_first(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_BT_GET(obj, ctx, this_val, 0, "BTree.first");
    if (!obj)
        return JS_EXCEPTION;
    uint64_t k = 0;
    bpt_dval_t v = bpt_dval_undef();
    int found = 0;
    int rc = mds_bpt_first(obj->st, &k, &v, &found);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "BTree.first");
    if (!found)
        return JS_UNDEFINED;
    JSValue arr = JS_NewArray(ctx);
    JSValue jv = mds_bt_ops_dval_to_js(ctx, obj->st, v);
    if (JS_IsException(arr) || JS_IsException(jv)) {
        JS_FreeValue(ctx, arr);
        JS_FreeValue(ctx, jv);
        return JS_EXCEPTION;
    }
    JS_DefinePropertyValueUint32(ctx, arr, 0, JS_NewFloat64(ctx, mds_ord_to_f64(k)), JS_PROP_C_W_E);
    JS_DefinePropertyValueUint32(ctx, arr, 1, jv, JS_PROP_C_W_E);
    return arr;
}

static JSValue mds_btree_last(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_BT_GET(obj, ctx, this_val, 0, "BTree.last");
    if (!obj)
        return JS_EXCEPTION;
    uint64_t k = 0;
    bpt_dval_t v = bpt_dval_undef();
    int found = 0;
    int rc = mds_bpt_last(obj->st, &k, &v, &found);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "BTree.last");
    if (!found)
        return JS_UNDEFINED;
    JSValue arr = JS_NewArray(ctx);
    JSValue jv = mds_bt_ops_dval_to_js(ctx, obj->st, v);
    if (JS_IsException(arr) || JS_IsException(jv)) {
        JS_FreeValue(ctx, arr);
        JS_FreeValue(ctx, jv);
        return JS_EXCEPTION;
    }
    JS_DefinePropertyValueUint32(ctx, arr, 0, JS_NewFloat64(ctx, mds_ord_to_f64(k)), JS_PROP_C_W_E);
    JS_DefinePropertyValueUint32(ctx, arr, 1, jv, JS_PROP_C_W_E);
    return arr;
}

static JSValue mds_btree_rank(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    MDS_BT_GET(obj, ctx, this_val, 0, "BTree.rank");
    if (!obj)
        return JS_EXCEPTION;
    uint64_t key = 0;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "BTree.rank: key required");
    if (mds_num_key_arg(ctx, argv[0], &key, "BTree.rank") < 0)
        return JS_EXCEPTION;
    uint64_t r = 0;
    int rc = mds_bpt_rank(obj->st, key, &r);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "BTree.rank");
    return JS_NewInt64(ctx, (int64_t)r);
}

static JSValue mds_btree_at(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    MDS_BT_GET(obj, ctx, this_val, 0, "BTree.at");
    if (!obj)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_UNDEFINED;
    double di = 0.0;
    if (!JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &di, argv[0]) < 0
        || !isfinite(di) || di != floor(di) || di < 0.0 || di > 9007199254740991.0)
        return JS_UNDEFINED;
    uint64_t idx = (uint64_t)di;
    uint64_t k = 0;
    bpt_dval_t v = bpt_dval_undef();
    int found = 0;
    int rc = mds_bpt_at(obj->st, idx, &k, &v, &found);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "BTree.at");
    if (!found)
        return JS_UNDEFINED;
    JSValue arr = JS_NewArray(ctx);
    JSValue jv = mds_bt_ops_dval_to_js(ctx, obj->st, v);
    if (JS_IsException(arr) || JS_IsException(jv)) {
        JS_FreeValue(ctx, arr);
        JS_FreeValue(ctx, jv);
        return JS_EXCEPTION;
    }
    JS_DefinePropertyValueUint32(ctx, arr, 0, JS_NewFloat64(ctx, mds_ord_to_f64(k)), JS_PROP_C_W_E);
    JS_DefinePropertyValueUint32(ctx, arr, 1, jv, JS_PROP_C_W_E);
    return arr;
}

// Offloaded stateless paginated scan: Promise<{ items: [number, T][], nextCursor: number | undefined, done: boolean }>
typedef struct {
    uint64_t lo;
    uint64_t hi;
    uint64_t after_key;
    size_t limit;
    uint64_t* keys;
    bpt_dval_t* vals;
    size_t n;
    uint64_t next_cursor;
    int has_after;
    int has_more;
} mds_bpt_scan_job_t;

static void mds_bpt_scan_work(mds_async_job_t* j)
{
    mds_bpt_scan_job_t* a = (mds_bpt_scan_job_t*)j->udata;
    j->err = mds_bpt_scan(j->obj->st, a->lo, a->hi, a->has_after, a->after_key, a->limit,
        a->keys, a->vals, &a->n, &a->has_more, &a->next_cursor);
}

static JSValue mds_bpt_scan_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_bpt_scan_job_t* a = (mds_bpt_scan_job_t*)j->udata;
    JSValue res = JS_NewObject(ctx);
    JSValue items = JS_NewArray(ctx);
    if (JS_IsException(res) || JS_IsException(items)) {
        JS_FreeValue(ctx, res);
        JS_FreeValue(ctx, items);
        return JS_EXCEPTION;
    }
    for (size_t i = 0; i < a->n; i++) {
        JSValue pair = JS_NewArray(ctx);
        JSValue jv = mds_bt_ops_dval_to_js(ctx, j->obj->st, a->vals[i]);
        if (JS_IsException(pair) || JS_IsException(jv)) {
            JS_FreeValue(ctx, pair);
            JS_FreeValue(ctx, jv);
            JS_FreeValue(ctx, items);
            JS_FreeValue(ctx, res);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, pair, 0, JS_NewFloat64(ctx, mds_ord_to_f64(a->keys[i])), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueUint32(ctx, pair, 1, jv, JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueUint32(ctx, items, (uint32_t)i, pair, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, items);
            JS_FreeValue(ctx, res);
            return JS_EXCEPTION;
        }
    }
    if (JS_DefinePropertyValueStr(ctx, res, "items", items, JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, res, "nextCursor",
            a->has_more ? JS_NewFloat64(ctx, mds_ord_to_f64(a->next_cursor)) : JS_UNDEFINED, JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, res, "done", a->has_more ? JS_FALSE : JS_TRUE, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    return res;
}

static void mds_bpt_scan_cleanup(mds_async_job_t* j)
{
    mds_bpt_scan_job_t* a = (mds_bpt_scan_job_t*)j->udata;
    if (!a)
        return;
    free(a->keys);
    free(a->vals);
    free(a);
    j->udata = NULL;
}

static JSValue mds_btree_scan(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uint64_t lo = 0u, hi = UINT64_MAX;
    int has_after = 0;
    uint64_t after_key = 0u;
    size_t limit = 1024u;

    if (argc > 0 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        if (mds_num_key_arg(ctx, argv[0], &lo, "BTree.scan") < 0)
            return JS_EXCEPTION;
    }
    if (argc > 1 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        if (mds_num_key_arg(ctx, argv[1], &hi, "BTree.scan") < 0)
            return JS_EXCEPTION;
    }
    if (argc > 2 && !JS_IsUndefined(argv[2])) {
        static const char* const scan_keys[] = { "after", "limit" };
        if (!JS_IsObject(argv[2]) || JS_IsNull(argv[2]) || JS_IsArray(ctx, argv[2]) || JS_IsFunction(ctx, argv[2])
            || dyn_opts_strict(ctx, argv[2], scan_keys, 2) < 0)
            return JS_HasException(ctx) ? JS_EXCEPTION
                                        : JS_ThrowTypeError(ctx, "BTree.scan: options must be an object");
        JSValue av = JS_GetPropertyStr(ctx, argv[2], "after");
        if (JS_IsException(av))
            return av;
        if (!JS_IsUndefined(av)) {
            if (mds_num_key_arg(ctx, av, &after_key, "BTree.scan") < 0) {
                JS_FreeValue(ctx, av);
                return JS_EXCEPTION;
            }
            has_after = 1;
        }
        JS_FreeValue(ctx, av);
        JSValue lv = JS_GetPropertyStr(ctx, argv[2], "limit");
        if (JS_IsException(lv))
            return lv;
        if (!JS_IsUndefined(lv)) {
            double dl = 0.0;
            if (!JS_IsNumber(lv) || JS_ToFloat64(ctx, &dl, lv) < 0
                || !isfinite(dl) || dl != floor(dl) || dl < 1.0 || dl > 1048576.0) {
                JS_FreeValue(ctx, lv);
                return JS_ThrowRangeError(ctx, "BTree.scan: limit must be an integer in [1, 1048576]");
            }
            limit = (size_t)dl;
        }
        JS_FreeValue(ctx, lv);
    }

    if (limit > SIZE_MAX / sizeof(bpt_dval_t))
        return JS_ThrowOutOfMemory(ctx);
    mds_bpt_scan_job_t* a = (mds_bpt_scan_job_t*)calloc(1, sizeof(*a));
    if (!a)
        return JS_ThrowOutOfMemory(ctx);
    a->lo = lo;
    a->hi = hi;
    a->has_after = has_after;
    a->after_key = after_key;
    a->limit = limit;
    a->keys = (uint64_t*)malloc(limit * sizeof(uint64_t));
    a->vals = (bpt_dval_t*)malloc(limit * sizeof(bpt_dval_t));
    if (!a->keys || !a->vals) {
        free(a->keys);
        free(a->vals);
        free(a);
        return JS_ThrowOutOfMemory(ctx);
    }
    return mds_js_submit_job(ctx, this_val, mds_btree_class_id, 0,
        mds_bpt_scan_work, mds_bpt_scan_finish, mds_bpt_scan_cleanup, a, "BTree.scan");
}

// Offloaded batch lookup: getMany(keys: number[]): Promise<(T | undefined)[]>
typedef struct {
    uint64_t* keys;
    bpt_dval_t* vals;
    uint8_t* found;
    size_t n;
} mds_bpt_gm_job_t;

static void mds_bpt_gm_work(mds_async_job_t* j)
{
    mds_bpt_gm_job_t* a = (mds_bpt_gm_job_t*)j->udata;
    for (size_t i = 0; i < a->n; i++) {
        int found = 0;
        bpt_dval_t v = bpt_dval_undef();
        int rc = mds_bpt_get(j->obj->st, a->keys[i], &v, NULL, &found);
        if (rc != MDS_OK) {
            j->err = rc;
            return;
        }
        a->found[i] = (uint8_t)found;
        a->vals[i] = v;
    }
    j->err = MDS_OK;
}

static JSValue mds_bpt_gm_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_bpt_gm_job_t* a = (mds_bpt_gm_job_t*)j->udata;
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return arr;
    for (size_t i = 0; i < a->n; i++) {
        JSValue jv = a->found[i] ? mds_bt_ops_dval_to_js(ctx, j->obj->st, a->vals[i]) : JS_UNDEFINED;
        if (JS_IsException(jv)) {
            JS_FreeValue(ctx, arr);
            return jv;
        }
        JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, jv, JS_PROP_C_W_E);
    }
    return arr;
}

static void mds_bpt_gm_cleanup(mds_async_job_t* j)
{
    mds_bpt_gm_job_t* a = (mds_bpt_gm_job_t*)j->udata;
    if (!a)
        return;
    free(a->keys);
    free(a->vals);
    free(a->found);
    free(a);
    j->udata = NULL;
}

static JSValue mds_btree_get_many(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    if (argc < 1 || !JS_IsArray(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "BTree.getMany: keys must be an array");
    JSValue lv = JS_GetPropertyStr(ctx, argv[0], "length");
    uint32_t len = 0;
    if (JS_IsException(lv) || JS_ToUint32(ctx, &len, lv) < 0) {
        JS_FreeValue(ctx, lv);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, lv);
    mds_bpt_gm_job_t* a = (mds_bpt_gm_job_t*)calloc(1, sizeof(*a));
    if (!a)
        return JS_ThrowOutOfMemory(ctx);
    a->n = (size_t)len;
    if (a->n > 0) {
        if (a->n > SIZE_MAX / sizeof(bpt_dval_t)) {
            free(a);
            return JS_ThrowOutOfMemory(ctx);
        }
        a->keys = (uint64_t*)malloc(a->n * sizeof(uint64_t));
        a->vals = (bpt_dval_t*)malloc(a->n * sizeof(bpt_dval_t));
        a->found = (uint8_t*)calloc(a->n, 1u);
        if (!a->keys || !a->vals || !a->found) {
            free(a->keys);
            free(a->vals);
            free(a->found);
            free(a);
            return JS_ThrowOutOfMemory(ctx);
        }
        for (size_t i = 0; i < a->n; i++) {
            JSValue kv = JS_GetPropertyUint32(ctx, argv[0], (uint32_t)i);
            if (JS_IsException(kv) || mds_num_key_arg(ctx, kv, &a->keys[i], "BTree.getMany") < 0) {
                JS_FreeValue(ctx, kv);
                free(a->keys);
                free(a->vals);
                free(a->found);
                free(a);
                return JS_EXCEPTION;
            }
            JS_FreeValue(ctx, kv);
        }
    }
    return mds_js_submit_job(ctx, this_val, mds_btree_class_id, 0,
        mds_bpt_gm_work, mds_bpt_gm_finish, mds_bpt_gm_cleanup, a, "BTree.getMany");
}

static JSValue mds_btree_persist(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, this_val, argc, argv, mds_btree_class_id, "BTree.persist");
}

static JSValue mds_btree_verify(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, this_val, mds_btree_class_id, "BTree.verify");
}

static JSValue mds_btree_evict_cold(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, this_val, mds_btree_class_id, "BTree.evictCold");
}

static JSValue mds_btree_compact(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, this_val, mds_btree_class_id, "BTree.compact");
}

static JSValue mds_btree_stats(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, this_val, mds_btree_class_id, "BTree.mmapStats");
}

static const JSCFunctionListEntry mds_btree_proto[] = {
    JS_CGETSET_DEF("size", mds_btree_size, NULL),
    JS_CFUNC_DEF("get", 1, mds_btree_get),
    JS_CFUNC_DEF("has", 1, mds_btree_has),
    JS_CFUNC_DEF("set", 2, mds_btree_set),
    JS_CFUNC_DEF("delete", 1, mds_btree_delete),
    JS_CFUNC_DEF("clear", 0, mds_btree_clear),
    JS_CFUNC_DEF("first", 0, mds_btree_first),
    JS_CFUNC_DEF("last", 0, mds_btree_last),
    JS_CFUNC_DEF("rank", 1, mds_btree_rank),
    JS_CFUNC_DEF("at", 1, mds_btree_at),
    JS_CFUNC_DEF("scan", 3, mds_btree_scan),
    JS_CFUNC_DEF("getMany", 1, mds_btree_get_many),
    JS_CFUNC_DEF("persist", 1, mds_btree_persist),
    JS_CFUNC_DEF("verify", 0, mds_btree_verify),
    JS_CFUNC_DEF("evictCold", 0, mds_btree_evict_cold),
    JS_CFUNC_DEF("compact", 0, mds_btree_compact),
    JS_CFUNC_DEF("mmapStats", 0, mds_btree_stats),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "MmapBTree", JS_PROP_CONFIGURABLE),
};

static const JSCFunctionListEntry mds_btree_static[] = {
    JS_CFUNC_DEF("open", 1, mds_btree_open),
};

static JSClassDef mds_btree_class = {
    "BTree",
    .finalizer = dyn_res_finalizer,
};

int mds_btree_register(JSContext* ctx, JSModuleDef* m)
{
    return dyn_register_class_static(ctx, m, &mds_btree_class_id, &mds_btree_class,
        mds_btree_proto, countof(mds_btree_proto),
        mds_btree_static, countof(mds_btree_static),
        mds_btree_ctor, "BTree");
}

#endif
