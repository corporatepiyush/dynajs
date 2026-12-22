#include "mmapds-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

#include "core/mmapds/mds-linear.h"

MDS_DEFINE_VAL_STORE_OPS(mds_deq_ops, lin, mds_deq_compact(s));
MDS_DEFINE_VAL_STORE_OPS(mds_list_ops, lin, mds_list_compact(s));
static int mds_deq_val_open(void* st) { return mds_deq_validate_open((lin_store_t*)st, 0); }
static int mds_ring_val_open(void* st) { return mds_deq_validate_open((lin_store_t*)st, 1); }
static int mds_list_val_open(void* st) { return mds_list_validate_open((lin_store_t*)st); }

#include <math.h>
#include <stdlib.h>

static JSClassID mds_deq_cid;
static JSClassID mds_ring_cid;
static JSClassID mds_list_cid;

static int mds_parse_opt_count(JSContext* ctx, int argc, JSValueConst* argv, uint64_t avail, uint64_t* out, const char* who)
{
    if (argc < 1 || JS_IsUndefined(argv[0])) {
        *out = avail;
        return 0;
    }
    double d = 0.0;
    if (JS_ToFloat64(ctx, &d, argv[0]) < 0)
        return -1;
    if (isnan(d)) {
        *out = 0u;
        return 0;
    }
    if (d < 0.0) {
        JS_ThrowRangeError(ctx, "%s: count must be >= 0", who);
        return -1;
    }
    double fl = floor(d);
    *out = (fl >= (double)avail) ? avail : (uint64_t)fl;
    return 0;
}

static inline void mds_lin_js_release_dval(lin_store_t* st, uint32_t* bp, lin_dval_t dv)
{
    if (!lin_dval_is_ref(dv))
        return;
    lin_dval_release(st, dv);
    if (bp && *bp != MDS_INVALID_ID) {
        const lin_part_entry_t* pe = lin_store_part_entry_const(st, *bp);
        if (!pe || (pe->flags & LIN_PART_FREE) != 0u) {
            *bp = MDS_INVALID_ID;
            lin_store_mark_meta_dirty(st);
        }
    }
}

static int mds_extract_js_array(JSContext* ctx, JSValueConst arr_val, JSValue** out_vals, size_t* out_n)
{
    JSValue lv = JS_GetPropertyStr(ctx, arr_val, "length");
    int64_t len = 0;
    int lrc = JS_ToInt64(ctx, &len, lv);
    JS_FreeValue(ctx, lv);
    if (lrc < 0 || len < 0)
        return -1;
    size_t n = (size_t)len;
    if (n == 0u)
        return 0;
    if (n > SIZE_MAX / sizeof(JSValue)) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    JSValue* arr = (JSValue*)malloc(n * sizeof(JSValue));
    if (!arr) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    for (size_t i = 0; i < n; i++) {
        arr[i] = JS_GetPropertyUint32(ctx, arr_val, (uint32_t)i);
        if (JS_IsException(arr[i])) {
            for (size_t j = 0; j < i; j++)
                JS_FreeValue(ctx, arr[j]);
            free(arr);
            return -1;
        }
    }
    *out_vals = arr;
    *out_n = n;
    return 0;
}

static int mds_iter_to_array(JSContext* ctx, JSValueConst src, JSValue** out_vals, size_t* out_n, const char* who)
{
    *out_vals = NULL;
    *out_n = 0u;
    if (JS_IsArray(ctx, src))
        return mds_extract_js_array(ctx, src, out_vals, out_n);
    JSValue glob = JS_GetGlobalObject(ctx);
    JSValue arr_ctor = JS_GetPropertyStr(ctx, glob, "Array");
    JS_FreeValue(ctx, glob);
    if (JS_IsException(arr_ctor))
        return -1;
    JSValue from_fn = JS_GetPropertyStr(ctx, arr_ctor, "from");
    if (JS_IsException(from_fn)) {
        JS_FreeValue(ctx, arr_ctor);
        return -1;
    }
    JSValue a = JS_Call(ctx, from_fn, arr_ctor, 1, &src);
    JS_FreeValue(ctx, from_fn);
    JS_FreeValue(ctx, arr_ctor);
    if (JS_IsException(a))
        return -1;
    if (!JS_IsArray(ctx, a)) {
        JS_FreeValue(ctx, a);
        JS_ThrowTypeError(ctx, "%s: iterable did not produce an array", who);
        return -1;
    }
    int rc = mds_extract_js_array(ctx, a, out_vals, out_n);
    JS_FreeValue(ctx, a);
    return rc;
}

static void mds_free_js_arr(JSContext* ctx, JSValue* vals, size_t n)
{
    if (!vals)
        return;
    for (size_t i = 0; i < n; i++)
        JS_FreeValue(ctx, vals[i]);
    free(vals);
}

// =========================================================================
// Deque
// =========================================================================

static JSValue mds_deq_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "Deque: expected a single options object");
    uint64_t cap = 16u;
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc == 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        if (mds_js_is_plain_opts(ctx, argv[0]) <= 0)
            return JS_HasException(ctx) ? JS_EXCEPTION
                                        : JS_ThrowTypeError(ctx, "Deque: options must be a plain object");
        if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "Deque") < 0)
            return JS_EXCEPTION;
        JSValue cv = mds_js_get_own_prop(ctx, argv[0], "capacity");
        if (JS_IsException(cv)) {
            mds_js_release_opts(ctx, ph, pv);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(cv)) {
            double d = 0.0;
            if (!JS_IsNumber(cv) || JS_ToFloat64(ctx, &d, cv) < 0 || !isfinite(d) || d != floor(d)
                || d < 0.0 || d > 268435456.0) {
                JS_FreeValue(ctx, cv);
                mds_js_release_opts(ctx, ph, pv);
                return JS_ThrowRangeError(ctx, "Deque: capacity out of range");
            }
            if (d > 16.0)
                cap = (uint64_t)d;
        }
        JS_FreeValue(ctx, cv);
    } else {
        memset(&opts, 0, sizeof(opts));
    }

    lin_store_t* st = NULL;
    int rc = mds_deq_ops_create_st(MDS_KIND_DEQUE, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Deque");
    rc = mds_deq_init(st, cap, 0);
    if (rc != MDS_OK) {
        (void)lin_store_close(st);
        return mds_js_throw(ctx, rc, "Deque");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)lin_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_deq_ops;
    obj->kind = MDS_KIND_DEQUE;
    return dyn_res_wrap(ctx, new_target, mds_deq_cid, obj, mds_js_common_dispose);
}

static JSValue mds_deq_open_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_DEQUE, mds_deq_cid, &mds_deq_ops, mds_deq_ops_open_st, mds_deq_val_open, "Deque.open");
}

static JSValue mds_deq_push_back_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_deq_cid, 1, "Deque.pushBack");
    if (!o)
        return JS_EXCEPTION;
    lin_dval_t dv = lin_dval_undef();
    if (mds_deq_ops_js_to_dval(ctx, o->st, mds_circ_blob_part_ptr(o->st), argc >= 1 ? argv[0] : JS_UNDEFINED, &dv) < 0)
        return JS_EXCEPTION;
    int rc = mds_deq_push_back(o->st, dv);
    if (rc != MDS_OK) {
        mds_lin_js_release_dval(o->st, mds_circ_blob_part_ptr(o->st), dv);
        return mds_js_throw(ctx, rc, "Deque.pushBack");
    }
    return JS_NewFloat64(ctx, (double)((const mds_circ_smeta_t*)lin_store_smeta_const(o->st))->len);
}

static JSValue mds_deq_push_front_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_deq_cid, 1, "Deque.pushFront");
    if (!o)
        return JS_EXCEPTION;
    lin_dval_t dv = lin_dval_undef();
    if (mds_deq_ops_js_to_dval(ctx, o->st, mds_circ_blob_part_ptr(o->st), argc >= 1 ? argv[0] : JS_UNDEFINED, &dv) < 0)
        return JS_EXCEPTION;
    int rc = mds_deq_push_front(o->st, dv);
    if (rc != MDS_OK) {
        mds_lin_js_release_dval(o->st, mds_circ_blob_part_ptr(o->st), dv);
        return mds_js_throw(ctx, rc, "Deque.pushFront");
    }
    return JS_NewFloat64(ctx, (double)((const mds_circ_smeta_t*)lin_store_smeta_const(o->st))->len);
}

static JSValue mds_deq_push_many_impl(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int front, const char* who)
{
    MDS_GET_OBJ(o, ctx, tv, mds_deq_cid, 1, who);
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "%s: source required", who);
    JSValue* items = NULL;
    size_t n = 0u;
    if (mds_iter_to_array(ctx, argv[0], &items, &n, who) < 0)
        return JS_EXCEPTION;
    if (!o->st) {
        mds_free_js_arr(ctx, items, n);
        return mds_js_throw(ctx, MDS_ERR_CLOSED, who);
    }
    for (size_t i = 0; i < n; i++) {
        lin_dval_t dv = lin_dval_undef();
        if (mds_deq_ops_js_to_dval(ctx, o->st, mds_circ_blob_part_ptr(o->st), items[i], &dv) < 0) {
            mds_free_js_arr(ctx, items, n);
            return JS_EXCEPTION;
        }
        int rc = front ? mds_deq_push_front(o->st, dv) : mds_deq_push_back(o->st, dv);
        if (rc != MDS_OK) {
            mds_lin_js_release_dval(o->st, mds_circ_blob_part_ptr(o->st), dv);
            mds_free_js_arr(ctx, items, n);
            return mds_js_throw(ctx, rc, who);
        }
    }
    mds_free_js_arr(ctx, items, n);
    return JS_NewFloat64(ctx, (double)((const mds_circ_smeta_t*)lin_store_smeta_const(o->st))->len);
}

static JSValue mds_deq_push_back_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_deq_push_many_impl(ctx, tv, argc, argv, 0, "Deque.pushBackMany");
}

static JSValue mds_deq_push_front_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_deq_push_many_impl(ctx, tv, argc, argv, 1, "Deque.pushFrontMany");
}

static JSValue mds_deq_pop_impl(JSContext* ctx, JSValueConst tv, JSClassID cid, int back, const char* who)
{
    MDS_GET_OBJ(o, ctx, tv, cid, 1, who);
    if (!o)
        return JS_EXCEPTION;
    lin_dval_t dv = lin_dval_undef();
    int ok = 0;
    int rc = back ? mds_deq_pop_back(o->st, &dv, &ok) : mds_deq_pop_front(o->st, &dv, &ok);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, who);
    if (!ok)
        return JS_UNDEFINED;
    JSValue res = mds_deq_ops_dval_to_js(ctx, o->st, dv);
    mds_lin_js_release_dval(o->st, mds_circ_blob_part_ptr(o->st), dv);
    return res;
}

static JSValue mds_deq_pop_front_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_deq_pop_impl(ctx, tv, mds_deq_cid, 0, "Deque.popFront");
}

static JSValue mds_deq_pop_back_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_deq_pop_impl(ctx, tv, mds_deq_cid, 1, "Deque.popBack");
}

static JSValue mds_circ_pop_many_impl(JSContext* ctx, JSValueConst tv, JSClassID cid, int argc, JSValueConst* argv,
    int back, const char* who)
{
    MDS_GET_OBJ(o, ctx, tv, cid, 1, who);
    if (!o)
        return JS_EXCEPTION;
    uint64_t avail = ((const mds_circ_smeta_t*)lin_store_smeta_const(o->st))->len;
    uint64_t cnt = 0u;
    if (mds_parse_opt_count(ctx, argc, argv, avail, &cnt, who) < 0)
        return JS_EXCEPTION;
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return JS_EXCEPTION;
    for (uint64_t i = 0; i < cnt; i++) {
        lin_dval_t dv = lin_dval_undef();
        int ok = 0;
        int rc = back ? mds_deq_pop_back(o->st, &dv, &ok) : mds_deq_pop_front(o->st, &dv, &ok);
        if (rc != MDS_OK) {
            JS_FreeValue(ctx, arr);
            return mds_js_throw(ctx, rc, who);
        }
        if (!ok)
            break;
        JSValue v = mds_deq_ops_dval_to_js(ctx, o->st, dv);
        mds_lin_js_release_dval(o->st, mds_circ_blob_part_ptr(o->st), dv);
        if (JS_IsException(v)) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, v, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static JSValue mds_deq_shift_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_circ_pop_many_impl(ctx, tv, mds_deq_cid, argc, argv, 0, "Deque.shiftMany");
}

static JSValue mds_deq_pop_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_circ_pop_many_impl(ctx, tv, mds_deq_cid, argc, argv, 1, "Deque.popMany");
}

static JSValue mds_circ_peek_many_impl(JSContext* ctx, JSValueConst tv, JSClassID cid, int argc, JSValueConst* argv,
    const char* who)
{
    MDS_GET_OBJ(o, ctx, tv, cid, 0, who);
    if (!o)
        return JS_EXCEPTION;
    uint64_t len = ((const mds_circ_smeta_t*)lin_store_smeta_const(o->st))->len;
    int64_t start = 0;
    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (JS_ToInt64(ctx, &start, argv[0]) < 0)
            return JS_EXCEPTION;
        if (start < 0)
            start = 0;
    }
    uint64_t ustart = (uint64_t)start;
    uint64_t avail = ustart < len ? (len - ustart) : 0u;
    uint64_t cnt = avail;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        JSValueConst a1 = argv[1];
        if (mds_parse_opt_count(ctx, 1, &a1, avail, &cnt, who) < 0)
            return JS_EXCEPTION;
    }
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return JS_EXCEPTION;
    for (uint64_t i = 0; i < cnt; i++) {
        lin_dval_t dv = lin_dval_undef();
        int ok = 0;
        int rc = mds_deq_get(o->st, ustart + i, &dv, &ok);
        if (rc != MDS_OK) {
            JS_FreeValue(ctx, arr);
            return mds_js_throw(ctx, rc, who);
        }
        JSValue v = mds_deq_ops_dval_to_js(ctx, o->st, dv);
        if (JS_IsException(v)) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, v, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static JSValue mds_deq_peek_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_circ_peek_many_impl(ctx, tv, mds_deq_cid, argc, argv, "Deque.peekMany");
}

static JSValue mds_circ_get_impl(JSContext* ctx, JSValueConst tv, JSClassID cid, int argc, JSValueConst* argv, const char* who)
{
    MDS_GET_OBJ(o, ctx, tv, cid, 0, who);
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_UNDEFINED;
    double d = 0.0;
    if (JS_ToFloat64(ctx, &d, argv[0]) < 0)
        return JS_EXCEPTION;
    if (!isfinite(d) || d < 0.0 || d != floor(d) || d > 9007199254740991.0)
        return JS_UNDEFINED;
    lin_dval_t dv = lin_dval_undef();
    int ok = 0;
    int rc = mds_deq_get(o->st, (uint64_t)d, &dv, &ok);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, who);
    return ok ? mds_deq_ops_dval_to_js(ctx, o->st, dv) : JS_UNDEFINED;
}

static JSValue mds_deq_get_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_circ_get_impl(ctx, tv, mds_deq_cid, argc, argv, "Deque.get");
}

static JSValue mds_deq_peek_front_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_deq_cid, 0, "Deque.peekFront");
    if (!o)
        return JS_EXCEPTION;
    lin_dval_t dv = lin_dval_undef();
    int ok = 0;
    int rc = mds_deq_get(o->st, 0u, &dv, &ok);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Deque.peekFront");
    return ok ? mds_deq_ops_dval_to_js(ctx, o->st, dv) : JS_UNDEFINED;
}

static JSValue mds_deq_peek_back_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_deq_cid, 0, "Deque.peekBack");
    if (!o)
        return JS_EXCEPTION;
    uint64_t len = ((const mds_circ_smeta_t*)lin_store_smeta_const(o->st))->len;
    if (len == 0u)
        return JS_UNDEFINED;
    lin_dval_t dv = lin_dval_undef();
    int ok = 0;
    int rc = mds_deq_get(o->st, len - 1u, &dv, &ok);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Deque.peekBack");
    return ok ? mds_deq_ops_dval_to_js(ctx, o->st, dv) : JS_UNDEFINED;
}

static JSValue mds_circ_rotate_impl(JSContext* ctx, JSValueConst tv, JSClassID cid, int argc, JSValueConst* argv, const char* who)
{
    MDS_GET_OBJ(o, ctx, tv, cid, 1, who);
    if (!o)
        return JS_EXCEPTION;
    int64_t k = 1;
    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (JS_ToInt64(ctx, &k, argv[0]) < 0)
            return JS_EXCEPTION;
    }
    int rc = mds_deq_rotate(o->st, k);
    return rc == MDS_OK ? JS_DupValue(ctx, tv) : mds_js_throw(ctx, rc, who);
}

static JSValue mds_deq_rotate_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_circ_rotate_impl(ctx, tv, mds_deq_cid, argc, argv, "Deque.rotate");
}

static JSValue mds_circ_to_array_impl(JSContext* ctx, JSValueConst tv, JSClassID cid, const char* who)
{
    return mds_circ_peek_many_impl(ctx, tv, cid, 0, NULL, who);
}

static JSValue mds_deq_to_array_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_circ_to_array_impl(ctx, tv, mds_deq_cid, "Deque.toArray");
}

static JSValue mds_deq_clear_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_deq_cid, 1, "Deque.clear");
    if (!o)
        return JS_EXCEPTION;
    int rc = mds_deq_clear(o->st);
    return rc == MDS_OK ? JS_UNDEFINED : mds_js_throw(ctx, rc, "Deque.clear");
}

static JSValue mds_deq_len_get(JSContext* ctx, JSValueConst tv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_deq_cid, 0, "Deque");
    if (!o)
        return JS_EXCEPTION;
    return JS_NewFloat64(ctx, (double)((const mds_circ_smeta_t*)lin_store_smeta_const(o->st))->len);
}

static JSValue mds_deq_persist_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_deq_cid, "Deque.persist");
}
static JSValue mds_deq_verify_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_deq_cid, "Deque.verify");
}
static JSValue mds_deq_evict_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_deq_cid, "Deque.evictCold");
}
static JSValue mds_deq_compact_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_deq_cid, "Deque.compact");
}
static JSValue mds_deq_stats_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_deq_cid, "Deque.stats");
}

static const JSCFunctionListEntry mds_deq_proto[] = {
    JS_CFUNC_DEF("pushBack", 1, mds_deq_push_back_fn),
    JS_CFUNC_DEF("pushFront", 1, mds_deq_push_front_fn),
    JS_CFUNC_DEF("pushBackMany", 1, mds_deq_push_back_many_fn),
    JS_CFUNC_DEF("pushFrontMany", 1, mds_deq_push_front_many_fn),
    JS_CFUNC_DEF("popFront", 0, mds_deq_pop_front_fn),
    JS_CFUNC_DEF("popBack", 0, mds_deq_pop_back_fn),
    JS_CFUNC_DEF("shiftMany", 1, mds_deq_shift_many_fn),
    JS_CFUNC_DEF("popMany", 1, mds_deq_pop_many_fn),
    JS_CFUNC_DEF("peekMany", 2, mds_deq_peek_many_fn),
    JS_CFUNC_DEF("peekFront", 0, mds_deq_peek_front_fn),
    JS_CFUNC_DEF("peekBack", 0, mds_deq_peek_back_fn),
    JS_CFUNC_DEF("get", 1, mds_deq_get_fn),
    JS_CFUNC_DEF("rotate", 1, mds_deq_rotate_fn),
    JS_CFUNC_DEF("toArray", 0, mds_deq_to_array_fn),
    JS_CFUNC_DEF("clear", 0, mds_deq_clear_fn),
    JS_CFUNC_DEF("persist", 1, mds_deq_persist_fn),
    JS_CFUNC_DEF("verify", 0, mds_deq_verify_fn),
    JS_CFUNC_DEF("evictCold", 0, mds_deq_evict_fn),
    JS_CFUNC_DEF("compact", 0, mds_deq_compact_fn),
    JS_CFUNC_DEF("stats", 0, mds_deq_stats_fn),
    JS_CGETSET_DEF("length", mds_deq_len_get, NULL),
    JS_CGETSET_DEF("size", mds_deq_len_get, NULL),
};

static const JSCFunctionListEntry mds_deq_static[] = {
    JS_CFUNC_DEF("open", 1, mds_deq_open_fn),
};

// =========================================================================
// RingBuffer
// =========================================================================

static JSValue mds_ring_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc != 1 || mds_js_is_plain_opts(ctx, argv[0]) <= 0)
        return JS_HasException(ctx) ? JS_EXCEPTION
                                    : JS_ThrowTypeError(ctx, "RingBuffer: options object with capacity is required");
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "RingBuffer") < 0)
        return JS_EXCEPTION;
    JSValue cv = mds_js_get_own_prop(ctx, argv[0], "capacity");
    if (JS_IsException(cv)) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }
    double cap_d = 0.0;
    if (!JS_IsNumber(cv) || JS_ToFloat64(ctx, &cap_d, cv) < 0 || !isfinite(cap_d)
        || cap_d != floor(cap_d) || cap_d < 1.0 || cap_d > 16777216.0) {
        JS_FreeValue(ctx, cv);
        mds_js_release_opts(ctx, ph, pv);
        return JS_ThrowRangeError(ctx, "RingBuffer: capacity must be an integer in 1..16777216");
    }
    JS_FreeValue(ctx, cv);

    lin_store_t* st = NULL;
    int rc = mds_deq_ops_create_st(MDS_KIND_RINGBUFFER, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "RingBuffer");
    rc = mds_deq_init(st, (uint64_t)cap_d, 1);
    if (rc != MDS_OK) {
        (void)lin_store_close(st);
        return mds_js_throw(ctx, rc, "RingBuffer");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)lin_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_deq_ops;
    obj->kind = MDS_KIND_RINGBUFFER;
    return dyn_res_wrap(ctx, new_target, mds_ring_cid, obj, mds_js_common_dispose);
}

static JSValue mds_ring_open_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_RINGBUFFER, mds_ring_cid, &mds_deq_ops, mds_deq_ops_open_st, mds_ring_val_open, "RingBuffer.open");
}

static JSValue mds_ring_push_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ring_cid, 1, "RingBuffer.push");
    if (!o)
        return JS_EXCEPTION;
    lin_dval_t dv = lin_dval_undef();
    if (mds_deq_ops_js_to_dval(ctx, o->st, mds_circ_blob_part_ptr(o->st), argc >= 1 ? argv[0] : JS_UNDEFINED, &dv) < 0)
        return JS_EXCEPTION;
    int rc = mds_ring_push(o->st, dv);
    if (rc != MDS_OK) {
        mds_lin_js_release_dval(o->st, mds_circ_blob_part_ptr(o->st), dv);
        return mds_js_throw(ctx, rc, "RingBuffer.push");
    }
    return JS_NewFloat64(ctx, (double)((const mds_circ_smeta_t*)lin_store_smeta_const(o->st))->len);
}

static JSValue mds_ring_push_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ring_cid, 1, "RingBuffer.pushMany");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "RingBuffer.pushMany: source required");
    JSValue* items = NULL;
    size_t n = 0u;
    if (mds_iter_to_array(ctx, argv[0], &items, &n, "RingBuffer.pushMany") < 0)
        return JS_EXCEPTION;
    if (!o->st) {
        mds_free_js_arr(ctx, items, n);
        return mds_js_throw(ctx, MDS_ERR_CLOSED, "RingBuffer.pushMany");
    }
    for (size_t i = 0; i < n; i++) {
        lin_dval_t dv = lin_dval_undef();
        if (mds_deq_ops_js_to_dval(ctx, o->st, mds_circ_blob_part_ptr(o->st), items[i], &dv) < 0) {
            mds_free_js_arr(ctx, items, n);
            return JS_EXCEPTION;
        }
        int rc = mds_ring_push(o->st, dv);
        if (rc != MDS_OK) {
            mds_lin_js_release_dval(o->st, mds_circ_blob_part_ptr(o->st), dv);
            mds_free_js_arr(ctx, items, n);
            return mds_js_throw(ctx, rc, "RingBuffer.pushMany");
        }
    }
    mds_free_js_arr(ctx, items, n);
    return JS_NewFloat64(ctx, (double)((const mds_circ_smeta_t*)lin_store_smeta_const(o->st))->len);
}

static JSValue mds_ring_shift_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_deq_pop_impl(ctx, tv, mds_ring_cid, 0, "RingBuffer.shift");
}

static JSValue mds_ring_pop_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_deq_pop_impl(ctx, tv, mds_ring_cid, 1, "RingBuffer.pop");
}

static JSValue mds_ring_shift_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_circ_pop_many_impl(ctx, tv, mds_ring_cid, argc, argv, 0, "RingBuffer.shiftMany");
}

static JSValue mds_ring_pop_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_circ_pop_many_impl(ctx, tv, mds_ring_cid, argc, argv, 1, "RingBuffer.popMany");
}

static JSValue mds_ring_peek_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_circ_peek_many_impl(ctx, tv, mds_ring_cid, argc, argv, "RingBuffer.peekMany");
}

static JSValue mds_ring_get_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_circ_get_impl(ctx, tv, mds_ring_cid, argc, argv, "RingBuffer.get");
}

static JSValue mds_ring_rotate_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_circ_rotate_impl(ctx, tv, mds_ring_cid, argc, argv, "RingBuffer.rotate");
}

static JSValue mds_ring_to_array_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_circ_to_array_impl(ctx, tv, mds_ring_cid, "RingBuffer.toArray");
}

static JSValue mds_ring_clear_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_ring_cid, 1, "RingBuffer.clear");
    if (!o)
        return JS_EXCEPTION;
    int rc = mds_deq_clear(o->st);
    return rc == MDS_OK ? JS_UNDEFINED : mds_js_throw(ctx, rc, "RingBuffer.clear");
}

static JSValue mds_ring_prop(JSContext* ctx, JSValueConst tv, int magic)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ring_cid, 0, "RingBuffer");
    if (!o)
        return JS_EXCEPTION;
    const mds_circ_smeta_t* sm = (const mds_circ_smeta_t*)lin_store_smeta_const(o->st);
    if (magic == 0)
        return JS_NewFloat64(ctx, (double)sm->len);
    if (magic == 1)
        return JS_NewFloat64(ctx, (double)sm->cap);
    return JS_NewBool(ctx, sm->len == sm->cap);
}

static JSValue mds_ring_persist_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_ring_cid, "RingBuffer.persist");
}
static JSValue mds_ring_verify_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_ring_cid, "RingBuffer.verify");
}
static JSValue mds_ring_evict_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_ring_cid, "RingBuffer.evictCold");
}
static JSValue mds_ring_compact_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_ring_cid, "RingBuffer.compact");
}
static JSValue mds_ring_stats_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_ring_cid, "RingBuffer.stats");
}

static const JSCFunctionListEntry mds_ring_proto[] = {
    JS_CFUNC_DEF("push", 1, mds_ring_push_fn),
    JS_CFUNC_DEF("pushMany", 1, mds_ring_push_many_fn),
    JS_CFUNC_DEF("shift", 0, mds_ring_shift_fn),
    JS_CFUNC_DEF("pop", 0, mds_ring_pop_fn),
    JS_CFUNC_DEF("shiftMany", 1, mds_ring_shift_many_fn),
    JS_CFUNC_DEF("popMany", 1, mds_ring_pop_many_fn),
    JS_CFUNC_DEF("peekMany", 2, mds_ring_peek_many_fn),
    JS_CFUNC_DEF("get", 1, mds_ring_get_fn),
    JS_CFUNC_DEF("rotate", 1, mds_ring_rotate_fn),
    JS_CFUNC_DEF("toArray", 0, mds_ring_to_array_fn),
    JS_CFUNC_DEF("clear", 0, mds_ring_clear_fn),
    JS_CFUNC_DEF("persist", 1, mds_ring_persist_fn),
    JS_CFUNC_DEF("verify", 0, mds_ring_verify_fn),
    JS_CFUNC_DEF("evictCold", 0, mds_ring_evict_fn),
    JS_CFUNC_DEF("compact", 0, mds_ring_compact_fn),
    JS_CFUNC_DEF("stats", 0, mds_ring_stats_fn),
    JS_CGETSET_MAGIC_DEF("length", mds_ring_prop, NULL, 0),
    JS_CGETSET_MAGIC_DEF("size", mds_ring_prop, NULL, 0),
    JS_CGETSET_MAGIC_DEF("capacity", mds_ring_prop, NULL, 1),
    JS_CGETSET_MAGIC_DEF("full", mds_ring_prop, NULL, 2),
};

static const JSCFunctionListEntry mds_ring_static[] = {
    JS_CFUNC_DEF("open", 1, mds_ring_open_fn),
};

// =========================================================================
// List
// =========================================================================

static JSValue mds_list_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "List: expected a single options object");
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc >= 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        if (mds_js_is_plain_opts(ctx, argv[0]) <= 0)
            return JS_HasException(ctx) ? JS_EXCEPTION
                                        : JS_ThrowTypeError(ctx, "List: options must be a plain object");
        if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "List") < 0)
            return JS_EXCEPTION;
    } else {
        memset(&opts, 0, sizeof(opts));
    }
    lin_store_t* st = NULL;
    int rc = mds_deq_ops_create_st(MDS_KIND_LIST, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "List");
    rc = mds_list_init(st);
    if (rc != MDS_OK) {
        (void)lin_store_close(st);
        return mds_js_throw(ctx, rc, "List");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)lin_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_list_ops;
    obj->kind = MDS_KIND_LIST;
    return dyn_res_wrap(ctx, new_target, mds_list_cid, obj, mds_js_common_dispose);
}

static JSValue mds_list_open_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_LIST, mds_list_cid, &mds_list_ops, mds_list_ops_open_st, mds_list_val_open, "List.open");
}

static JSValue mds_list_push_impl(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int back, const char* who)
{
    MDS_GET_OBJ(o, ctx, tv, mds_list_cid, 1, who);
    if (!o)
        return JS_EXCEPTION;
    lin_dval_t dv = lin_dval_undef();
    if (mds_deq_ops_js_to_dval(ctx, o->st, mds_list_blob_part_ptr(o->st), argc >= 1 ? argv[0] : JS_UNDEFINED, &dv) < 0)
        return JS_EXCEPTION;
    int rc = back ? mds_list_push_back(o->st, dv) : mds_list_push_front(o->st, dv);
    if (rc != MDS_OK) {
        mds_lin_js_release_dval(o->st, mds_list_blob_part_ptr(o->st), dv);
        return mds_js_throw(ctx, rc, who);
    }
    return JS_NewFloat64(ctx, (double)((const mds_list_smeta_t*)lin_store_smeta_const(o->st))->len);
}

static JSValue mds_list_push_front_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_list_push_impl(ctx, tv, argc, argv, 0, "List.pushFront");
}

static JSValue mds_list_push_back_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_list_push_impl(ctx, tv, argc, argv, 1, "List.pushBack");
}

static JSValue mds_list_push_many_impl(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int back, const char* who)
{
    MDS_GET_OBJ(o, ctx, tv, mds_list_cid, 1, who);
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "%s: source required", who);
    JSValue* items = NULL;
    size_t n = 0u;
    if (mds_iter_to_array(ctx, argv[0], &items, &n, who) < 0)
        return JS_EXCEPTION;
    if (!o->st) {
        mds_free_js_arr(ctx, items, n);
        return mds_js_throw(ctx, MDS_ERR_CLOSED, who);
    }
    for (size_t i = 0; i < n; i++) {
        lin_dval_t dv = lin_dval_undef();
        if (mds_deq_ops_js_to_dval(ctx, o->st, mds_list_blob_part_ptr(o->st), items[i], &dv) < 0) {
            mds_free_js_arr(ctx, items, n);
            return JS_EXCEPTION;
        }
        int rc = back ? mds_list_push_back(o->st, dv) : mds_list_push_front(o->st, dv);
        if (rc != MDS_OK) {
            mds_lin_js_release_dval(o->st, mds_list_blob_part_ptr(o->st), dv);
            mds_free_js_arr(ctx, items, n);
            return mds_js_throw(ctx, rc, who);
        }
    }
    mds_free_js_arr(ctx, items, n);
    return JS_NewFloat64(ctx, (double)((const mds_list_smeta_t*)lin_store_smeta_const(o->st))->len);
}

static JSValue mds_list_push_front_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_list_push_many_impl(ctx, tv, argc, argv, 0, "List.pushFrontMany");
}

static JSValue mds_list_push_back_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_list_push_many_impl(ctx, tv, argc, argv, 1, "List.pushBackMany");
}

static JSValue mds_list_pop_impl(JSContext* ctx, JSValueConst tv, int back, const char* who)
{
    MDS_GET_OBJ(o, ctx, tv, mds_list_cid, 1, who);
    if (!o)
        return JS_EXCEPTION;
    lin_dval_t dv = lin_dval_undef();
    int ok = 0;
    int rc = back ? mds_list_pop_back(o->st, &dv, &ok) : mds_list_pop_front(o->st, &dv, &ok);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, who);
    if (!ok)
        return JS_UNDEFINED;
    JSValue v = mds_deq_ops_dval_to_js(ctx, o->st, dv);
    mds_lin_js_release_dval(o->st, mds_list_blob_part_ptr(o->st), dv);
    return v;
}

static JSValue mds_list_pop_front_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_list_pop_impl(ctx, tv, 0, "List.popFront");
}

static JSValue mds_list_pop_back_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_list_pop_impl(ctx, tv, 1, "List.popBack");
}

static JSValue mds_list_pop_many_impl(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int back, const char* who)
{
    MDS_GET_OBJ(o, ctx, tv, mds_list_cid, 1, who);
    if (!o)
        return JS_EXCEPTION;
    uint64_t avail = ((const mds_list_smeta_t*)lin_store_smeta_const(o->st))->len;
    uint64_t cnt = 0u;
    if (mds_parse_opt_count(ctx, argc, argv, avail, &cnt, who) < 0)
        return JS_EXCEPTION;
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return JS_EXCEPTION;
    for (uint64_t i = 0; i < cnt; i++) {
        lin_dval_t dv = lin_dval_undef();
        int ok = 0;
        int rc = back ? mds_list_pop_back(o->st, &dv, &ok) : mds_list_pop_front(o->st, &dv, &ok);
        if (rc != MDS_OK) {
            JS_FreeValue(ctx, arr);
            return mds_js_throw(ctx, rc, who);
        }
        if (!ok)
            break;
        JSValue v = mds_deq_ops_dval_to_js(ctx, o->st, dv);
        mds_lin_js_release_dval(o->st, mds_list_blob_part_ptr(o->st), dv);
        if (JS_IsException(v)) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, v, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static JSValue mds_list_pop_front_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_list_pop_many_impl(ctx, tv, argc, argv, 0, "List.popFrontMany");
}

static JSValue mds_list_pop_back_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_list_pop_many_impl(ctx, tv, argc, argv, 1, "List.popBackMany");
}

static JSValue mds_list_front_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_list_cid, 0, "List.front");
    if (!o)
        return JS_EXCEPTION;
    lin_dval_t dv = lin_dval_undef();
    int ok = 0;
    int rc = mds_list_front(o->st, &dv, &ok);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "List.front");
    return ok ? mds_deq_ops_dval_to_js(ctx, o->st, dv) : JS_UNDEFINED;
}

static JSValue mds_list_back_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_list_cid, 0, "List.back");
    if (!o)
        return JS_EXCEPTION;
    lin_dval_t dv = lin_dval_undef();
    int ok = 0;
    int rc = mds_list_back(o->st, &dv, &ok);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "List.back");
    return ok ? mds_deq_ops_dval_to_js(ctx, o->st, dv) : JS_UNDEFINED;
}

static JSValue mds_list_reverse_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_list_cid, 1, "List.reverse");
    if (!o)
        return JS_EXCEPTION;
    int rc = mds_list_reverse(o->st);
    return rc == MDS_OK ? JS_DupValue(ctx, tv) : mds_js_throw(ctx, rc, "List.reverse");
}

static JSValue mds_list_to_array_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_list_cid, 0, "List.toArray");
    if (!o)
        return JS_EXCEPTION;
    lin_dval_t* vals = NULL;
    size_t n = 0u;
    int rc = mds_list_to_array(o->st, 0, &vals, &n);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "List.toArray");
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) {
        free(vals);
        return JS_EXCEPTION;
    }
    for (size_t i = 0; i < n; i++) {
        JSValue v = mds_deq_ops_dval_to_js(ctx, o->st, vals[i]);
        if (JS_IsException(v)) {
            free(vals);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, v, JS_PROP_C_W_E) < 0) {
            free(vals);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    free(vals);
    return arr;
}

static JSValue mds_list_clear_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_list_cid, 1, "List.clear");
    if (!o)
        return JS_EXCEPTION;
    int rc = mds_list_clear(o->st);
    return rc == MDS_OK ? JS_UNDEFINED : mds_js_throw(ctx, rc, "List.clear");
}

static JSValue mds_list_len_get(JSContext* ctx, JSValueConst tv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_list_cid, 0, "List");
    if (!o)
        return JS_EXCEPTION;
    return JS_NewFloat64(ctx, (double)((const mds_list_smeta_t*)lin_store_smeta_const(o->st))->len);
}

static JSValue mds_list_persist_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_list_cid, "List.persist");
}
static JSValue mds_list_verify_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_list_cid, "List.verify");
}
static JSValue mds_list_evict_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_list_cid, "List.evictCold");
}
static JSValue mds_list_compact_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_list_cid, "List.compact");
}
static JSValue mds_list_stats_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_list_cid, "List.stats");
}

static const JSCFunctionListEntry mds_list_proto[] = {
    JS_CFUNC_DEF("pushFront", 1, mds_list_push_front_fn),
    JS_CFUNC_DEF("pushBack", 1, mds_list_push_back_fn),
    JS_CFUNC_DEF("pushFrontMany", 1, mds_list_push_front_many_fn),
    JS_CFUNC_DEF("pushBackMany", 1, mds_list_push_back_many_fn),
    JS_CFUNC_DEF("popFront", 0, mds_list_pop_front_fn),
    JS_CFUNC_DEF("popBack", 0, mds_list_pop_back_fn),
    JS_CFUNC_DEF("popFrontMany", 1, mds_list_pop_front_many_fn),
    JS_CFUNC_DEF("popBackMany", 1, mds_list_pop_back_many_fn),
    JS_CFUNC_DEF("front", 0, mds_list_front_fn),
    JS_CFUNC_DEF("back", 0, mds_list_back_fn),
    JS_CFUNC_DEF("reverse", 0, mds_list_reverse_fn),
    JS_CFUNC_DEF("toArray", 0, mds_list_to_array_fn),
    JS_CFUNC_DEF("clear", 0, mds_list_clear_fn),
    JS_CFUNC_DEF("persist", 1, mds_list_persist_fn),
    JS_CFUNC_DEF("verify", 0, mds_list_verify_fn),
    JS_CFUNC_DEF("evictCold", 0, mds_list_evict_fn),
    JS_CFUNC_DEF("compact", 0, mds_list_compact_fn),
    JS_CFUNC_DEF("stats", 0, mds_list_stats_fn),
    JS_CGETSET_DEF("length", mds_list_len_get, NULL),
    JS_CGETSET_DEF("size", mds_list_len_get, NULL),
};

static const JSCFunctionListEntry mds_list_static[] = {
    JS_CFUNC_DEF("open", 1, mds_list_open_fn),
};

static JSClassDef mds_deq_cls = { "Deque", .finalizer = dyn_res_finalizer };
static JSClassDef mds_ring_cls = { "RingBuffer", .finalizer = dyn_res_finalizer };
static JSClassDef mds_list_cls = { "List", .finalizer = dyn_res_finalizer };

int mds_linear_register(JSContext* ctx, JSModuleDef* m)
{
    if (dyn_register_class_static(ctx, m, &mds_deq_cid, &mds_deq_cls,
            mds_deq_proto, countof(mds_deq_proto), mds_deq_static, countof(mds_deq_static),
            mds_deq_ctor, "Deque") < 0)
        return -1;
    if (dyn_register_class_static(ctx, m, &mds_ring_cid, &mds_ring_cls,
            mds_ring_proto, countof(mds_ring_proto), mds_ring_static, countof(mds_ring_static),
            mds_ring_ctor, "RingBuffer") < 0)
        return -1;
    if (dyn_register_class_static(ctx, m, &mds_list_cid, &mds_list_cls,
            mds_list_proto, countof(mds_list_proto), mds_list_static, countof(mds_list_static),
            mds_list_ctor, "List") < 0)
        return -1;
    return 0;
}

#endif
