#include "structures-internal.h"
#include "core/ds/ds-xarray.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_STRUCTURES)

typedef struct {
    JSRuntime* rt;
    dyn_xarray_t* x;
} dsx_xarray_t;

static int dsx_index_arg(JSContext* ctx, JSValueConst v, uint64_t* out)
{
    if (JS_IsBigInt(ctx, v)) {
        int64_t x;
        if (JS_ToBigInt64(ctx, &x, v))
            return -1;
        {
            JSValue back = JS_NewBigUint64(ctx, (uint64_t)x);
            int same;
            if (JS_IsException(back))
                return -1;
            same = JS_StrictEq(ctx, back, v);
            JS_FreeValue(ctx, back);
            if (!same) {
                JS_ThrowRangeError(ctx, "index must be a non-negative integer below 2^64");
                return -1;
            }
        }
        *out = (uint64_t)x;
        return 0;
    } else {
        double d;
        if (JS_ToFloat64(ctx, &d, v))
            return -1;
        if (!(d >= 0) || d > 9007199254740991.0 || d != (double)(uint64_t)d) {
            JS_ThrowRangeError(ctx, "index must be a non-negative safe integer (or a BigInt below 2^64)");
            return -1;
        }
        *out = (uint64_t)d;
        return 0;
    }
}

static JSValue dsx_index_value(JSContext* ctx, uint64_t i)
{
    if (i <= 9007199254740991ULL)
        return JS_NewInt64(ctx, (int64_t)i);
    return JS_NewBigUint64(ctx, i);
}

static void dsx_xarray_free(void* native)
{
    dsx_xarray_t* x = (dsx_xarray_t*)native;
    if (!x)
        return;
    dyn_xarray_free(x->x);
    dyn_ds_free(x);
}

JSClassID dsx_xarray_class_id;

DYN_FINALIZER(dsx_xarray)

static void dsx_xarray_mark_one(void* ud, uint64_t index, const void* val)
{
    dsx_mark_ctx* m = (dsx_mark_ctx*)ud;
    (void)index;
    dsx_mark_value(m->rt, val, m->mark_func);
}

static void dsx_xarray_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    dsx_xarray_t* x = JS_GetOpaque(val, dsx_xarray_class_id);
    dsx_mark_ctx m;
    if (!x)
        return;
    m.rt = rt;
    m.mark_func = mark_func;
    dyn_xarray_each(x->x, dsx_xarray_mark_one, &m);
}

const JSClassDef dsx_xarray_class = { "XArray", .finalizer = dsx_xarray_finalizer, .gc_mark = dsx_xarray_gc_mark };

JSValue dsx_xarray_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    dsx_xarray_t* x = (dsx_xarray_t*)dyn_ds_malloc(sizeof(*x));
    dyn_ds_ops vo;
    (void)argc;
    (void)argv;
    if (!x)
        return JS_ThrowOutOfMemory(ctx);
    x->rt = JS_GetRuntime(ctx);
    vo = dsx_val_ops(x->rt);
    x->x = dyn_xarray_new(&vo);
    if (!x->x) {
        dyn_ds_free(x);
        return JS_ThrowOutOfMemory(ctx);
    }
    return dyn_plain_wrap(ctx, new_target, dsx_xarray_class_id, x, dsx_xarray_free);
}

static JSValue dsx_xarray_set(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uint64_t i;
    dsx_xarray_t* x;
    JSValueConst v = argc > 1 ? argv[1] : JS_UNDEFINED;
    if (dsx_index_arg(ctx, argv[0], &i))
        return JS_EXCEPTION;
    x = dyn_plain_get(ctx, this_val, dsx_xarray_class_id);
    if (!x)
        return JS_EXCEPTION;
    if (dyn_xarray_store(x->x, i, &v) < 0)
        return JS_ThrowOutOfMemory(ctx);
    return JS_DupValue(ctx, this_val);
}

static JSValue dsx_xarray_get_has(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    uint64_t i;
    dsx_xarray_t* x;
    void* v;
    (void)argc;
    if (dsx_index_arg(ctx, argv[0], &i))
        return JS_EXCEPTION;
    x = dyn_plain_get(ctx, this_val, dsx_xarray_class_id);
    if (!x)
        return JS_EXCEPTION;
    v = dyn_xarray_load(x->x, i);
    if (magic)
        return JS_NewBool(ctx, v != NULL);
    return v ? JS_DupValue(ctx, dsx_val_get(v)) : JS_UNDEFINED;
}

static JSValue dsx_xarray_delete(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uint64_t i;
    dsx_xarray_t* x;
    (void)argc;
    if (dsx_index_arg(ctx, argv[0], &i))
        return JS_EXCEPTION;
    x = dyn_plain_get(ctx, this_val, dsx_xarray_class_id);
    if (!x)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, dyn_xarray_erase(x->x, i));
}

static JSValue dsx_xarray_size(JSContext* ctx, JSValueConst this_val)
{
    dsx_xarray_t* x = dyn_plain_get(ctx, this_val, dsx_xarray_class_id);
    if (!x)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, (int64_t)dyn_xarray_count(x->x));
}

static int dsx_mark_arg(JSContext* ctx, JSValueConst v, unsigned* out)
{
    int32_t m;
    if (JS_ToInt32(ctx, &m, v))
        return -1;
    if (m < 0 || m > 2) {
        JS_ThrowRangeError(ctx, "mark must be 0, 1 or 2");
        return -1;
    }
    *out = (unsigned)m;
    return 0;
}

static JSValue dsx_xarray_next(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    uint64_t from = 0, max = UINT64_MAX;
    unsigned mark = 0;
    dsx_xarray_t* x;
    void* v;
    int found;
    int ai = 0;
    if (magic) {
        if (dsx_mark_arg(ctx, argv[0], &mark))
            return JS_EXCEPTION;
        ai = 1;
    }
    if (argc > ai && !JS_IsUndefined(argv[ai]) && dsx_index_arg(ctx, argv[ai], &from))
        return JS_EXCEPTION;
    if (argc > ai + 1 && !JS_IsUndefined(argv[ai + 1]) && dsx_index_arg(ctx, argv[ai + 1], &max))
        return JS_EXCEPTION;
    x = dyn_plain_get(ctx, this_val, dsx_xarray_class_id);
    if (!x)
        return JS_EXCEPTION;
    found = magic ? dyn_xarray_find_marked(x->x, &from, max, mark, &v) : dyn_xarray_find(x->x, &from, max, &v);
    if (!found)
        return JS_UNDEFINED;
    if (magic)
        v = dyn_xarray_load(x->x, from);
    {
        JSValue pair[2];
        pair[0] = dsx_index_value(ctx, from);
        pair[1] = JS_DupValue(ctx, dsx_val_get(v));
        return JS_NewArrayFrom(ctx, 2, pair);
    }
}

static JSValue dsx_xarray_mark(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    uint64_t i;
    unsigned m;
    int on = 1;
    dsx_xarray_t* x;
    if (dsx_index_arg(ctx, argv[0], &i) || dsx_mark_arg(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, &m))
        return JS_EXCEPTION;
    if (magic == 0 && argc > 2 && !JS_IsUndefined(argv[2]))
        on = JS_ToBool(ctx, argv[2]);
    x = dyn_plain_get(ctx, this_val, dsx_xarray_class_id);
    if (!x)
        return JS_EXCEPTION;
    if (magic)
        return JS_NewBool(ctx, dyn_xarray_get_mark(x->x, i, m));
    return JS_NewBool(ctx, dyn_xarray_set_mark(x->x, i, m, on) == 0);
}

static JSValue dsx_xarray_list(JSContext* ctx, dsx_xarray_t* x, uint64_t from, uint64_t max, int what, int reverse, int as_iter)
{
    size_t cnt = dyn_xarray_count(x->x);
    uint32_t n = cnt > DYN_DS_MAX_ITEMS ? DYN_DS_MAX_ITEMS : (uint32_t)cnt, k, i;
    uint64_t* idx = (uint64_t*)dyn_ds_malloc(sizeof(uint64_t) * ((size_t)n + 1));
    const void** vp = idx ? (const void**)dyn_ds_malloc(sizeof(void*) * ((size_t)n + 1)) : NULL;
    JSValue* vals = vp ? ds_vals_alloc(ctx, n) : NULL;
    if (!vals) {
        dyn_ds_free(idx);
        dyn_ds_free(vp);
        return vp ? JS_EXCEPTION : JS_ThrowOutOfMemory(ctx);
    }
    k = dyn_xarray_collect(x->x, from, max, n, reverse, idx, vp, NULL);
    for (i = 0; i < k; i++) {
        vals[i] = what == 0 ? dsx_index_value(ctx, idx[i]) : what == 1 ? JS_DupValue(ctx, dsx_val_get(vp[i])) : sdb_pair(ctx, dsx_index_value(ctx, idx[i]), JS_DupValue(ctx, dsx_val_get(vp[i])));
        if (JS_IsException(vals[i])) {
            ds_vals_free(ctx, vals, i);
            dyn_ds_free(idx);
            dyn_ds_free(vp);
            return JS_EXCEPTION;
        }
    }
    dyn_ds_free(idx);
    dyn_ds_free(vp);
    return as_iter ? ds_iter_take(ctx, vals, k) : ds_arr_take(ctx, vals, k);
}

static JSValue dsx_xarray_entries(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uint64_t from = 0, max = UINT64_MAX;
    dsx_xarray_t* x;
    if (argc > 0 && !JS_IsUndefined(argv[0]) && dsx_index_arg(ctx, argv[0], &from))
        return JS_EXCEPTION;
    if (argc > 1 && !JS_IsUndefined(argv[1]) && dsx_index_arg(ctx, argv[1], &max))
        return JS_EXCEPTION;
    x = dyn_plain_get(ctx, this_val, dsx_xarray_class_id);
    if (!x)
        return JS_EXCEPTION;
    return dsx_xarray_list(ctx, x, from, max, 2, 0, 0);
}

static int dsx_indices(JSContext* ctx, JSValueConst src, const char* what, uint64_t** out, uint32_t* pn)
{
    int kind = sdb_typed_kind_pub(src);
    uint64_t* ix;
    uint32_t n, i;
    *out = NULL;
    *pn = 0;
    if (kind == JS_TYPED_ARRAY_BIG_UINT64 || kind == JS_TYPED_ARRAY_BIG_INT64) {
        size_t len;
        const uint8_t* p = sdb_typed_bytes_pub(ctx, src, &len);
        if (!p)
            return -1;
        if (len / 8 > DYN_DS_MAX_ITEMS) {
            JS_ThrowRangeError(ctx, "%s: more than %u indices", what, DYN_DS_MAX_ITEMS);
            return -1;
        }
        n = (uint32_t)(len / 8);
        ix = (uint64_t*)dyn_ds_malloc(sizeof(uint64_t) * ((size_t)n + 1));
        if (!ix) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        memcpy(ix, p, (size_t)n * 8);
        if (kind == JS_TYPED_ARRAY_BIG_INT64)
            for (i = 0; i < n; i++)
                if ((int64_t)ix[i] < 0) {
                    dyn_ds_free(ix);
                    JS_ThrowRangeError(ctx, "%s: index %u is negative", what, (unsigned)i);
                    return -1;
                }
        *out = ix;
        *pn = n;
        return 0;
    }
    {
        JSValue* vals;
        if (ds_vals_collect(ctx, src, what, DYN_DS_MAX_ITEMS, &vals, &n) < 0)
            return -1;
        ix = (uint64_t*)dyn_ds_malloc(sizeof(uint64_t) * ((size_t)n + 1));
        if (!ix) {
            ds_vals_free(ctx, vals, n);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        for (i = 0; i < n; i++)
            if (dsx_index_arg(ctx, vals[i], &ix[i]) < 0) {
                ds_vals_free(ctx, vals, n);
                dyn_ds_free(ix);
                return -1;
            }
        ds_vals_free(ctx, vals, n);
        *out = ix;
        *pn = n;
        return 0;
    }
}

static JSValue dsx_xarray_get_many(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    dsx_xarray_t* x;
    uint64_t* ix;
    uint32_t n, i;
    (void)argc;
    if (dsx_indices(ctx, argv[0], magic == 0 ? "getMany" : magic == 1 ? "hasMany" : "deleteMany", &ix, &n) < 0)
        return JS_EXCEPTION;
    x = dyn_plain_get(ctx, this_val, dsx_xarray_class_id);
    if (!x) {
        dyn_ds_free(ix);
        return JS_EXCEPTION;
    }
    if (magic == 0) {
        const void** vp = (const void**)dyn_ds_malloc(sizeof(void*) * ((size_t)n + 1));
        JSValue* vals = vp ? ds_vals_alloc(ctx, n) : NULL;
        if (!vals) {
            dyn_ds_free(vp);
            dyn_ds_free(ix);
            return vp ? JS_EXCEPTION : JS_ThrowOutOfMemory(ctx);
        }
        dyn_xarray_load_many(x->x, ix, n, vp);
        for (i = 0; i < n; i++)
            vals[i] = vp[i] ? JS_DupValue(ctx, dsx_val_get(vp[i])) : JS_UNDEFINED;
        dyn_ds_free(vp);
        dyn_ds_free(ix);
        return ds_arr_take(ctx, vals, n);
    }
    if (magic == 1) {
        uint8_t* b = (uint8_t*)dyn_ds_malloc((size_t)n + 1);
        JSValue r;
        if (!b) {
            dyn_ds_free(ix);
            return JS_ThrowOutOfMemory(ctx);
        }
        dyn_xarray_has_many(x->x, ix, n, b);
        dyn_ds_free(ix);
        r = sdb_typed_out(ctx, b, n, JS_TYPED_ARRAY_UINT8);
        dyn_ds_free(b);
        return r;
    }
    {
        uint64_t cnt = dyn_xarray_erase_many(x->x, ix, n);
        dyn_ds_free(ix);
        return JS_NewInt64(ctx, (int64_t)cnt);
    }
}

static JSValue dsx_xarray_set_many(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dsx_xarray_t* x;
    uint64_t* ix;
    JSValue* vals;
    uint32_t n, nv;
    int rc = 0;
    (void)argc;
    if (dsx_indices(ctx, argv[0], "setMany", &ix, &n) < 0)
        return JS_EXCEPTION;
    if (ds_vals_collect(ctx, argv[1], "setMany", DYN_DS_MAX_ITEMS, &vals, &nv) < 0) {
        dyn_ds_free(ix);
        return JS_EXCEPTION;
    }
    if (nv != n) {
        dyn_ds_free(ix);
        ds_vals_free(ctx, vals, nv);
        return JS_ThrowRangeError(ctx, "setMany: %u indices but %u values", (unsigned)n, (unsigned)nv);
    }
    x = dyn_plain_get(ctx, this_val, dsx_xarray_class_id);
    if (x)
        rc = dyn_xarray_store_many(x->x, ix, vals, sizeof(JSValue), n);
    dyn_ds_free(ix);
    ds_vals_free(ctx, vals, n);
    if (rc < 0)
        return JS_ThrowOutOfMemory(ctx);
    return x ? JS_DupValue(ctx, this_val) : JS_EXCEPTION;
}

static int dsx_range_args(JSContext* ctx, int argc, JSValueConst* argv, int at, uint64_t* from, uint64_t* max)
{
    *from = 0;
    *max = UINT64_MAX;
    if (argc > at && !JS_IsUndefined(argv[at]) && dsx_index_arg(ctx, argv[at], from))
        return -1;
    if (argc > at + 1 && !JS_IsUndefined(argv[at + 1]) && dsx_index_arg(ctx, argv[at + 1], max))
        return -1;
    return 0;
}

static JSValue dsx_xarray_erase_range(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dsx_xarray_t* x;
    uint64_t from, max;
    if (dsx_range_args(ctx, argc, argv, 0, &from, &max) < 0)
        return JS_EXCEPTION;
    x = dyn_plain_get(ctx, this_val, dsx_xarray_class_id);
    if (!x)
        return JS_EXCEPTION;
    if (from > max)
        return JS_NewInt64(ctx, 0);
    return JS_NewInt64(ctx, (int64_t)dyn_xarray_erase_range(x->x, from, max));
}

static JSValue dsx_xarray_find_marked(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int into)
{
    dsx_xarray_t* x;
    unsigned mark;
    uint64_t from, max;
    uint32_t limit = UINT32_MAX;
    ds_tdest t;
    int big = 0;
    int64_t n;
    double* d;
    JSValue r;
    if (dsx_mark_arg(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, &mark) < 0)
        return JS_EXCEPTION;
    if (dsx_range_args(ctx, argc, argv, into ? 2 : 1, &from, &max) < 0)
        return JS_EXCEPTION;
    if (!into && ds_count_arg(ctx, argc, argv, 3, "limit", &limit) < 0)
        return JS_EXCEPTION;
    if (into) {
        if (ds_tdest_open(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, "findMarkedInto", 1, &t) < 0)
            return JS_EXCEPTION;
        big = t.kind == DYN_ELEM_U64 || t.kind == DYN_ELEM_I64;
        if (t.kind != DYN_ELEM_F64 && !big)
            return JS_ThrowTypeError(ctx, "findMarkedInto: destination must be a Float64Array or a BigUint64Array");
    }
    x = dyn_plain_get(ctx, this_val, dsx_xarray_class_id);
    if (!x)
        return JS_EXCEPTION;
    if (into)
        n = dyn_xarray_find_marked_into(x->x, mark, from, max, &t, big ? UINT64_MAX : 9007199254740991ULL);
    else
        n = dyn_xarray_find_marked_many(x->x, mark, from, max, limit, 9007199254740991ULL, &d);
    if (n == -2)
        return JS_ThrowRangeError(ctx, "findMarked: index above 2^53-1; use findMarkedInto with a BigUint64Array");
    if (n < 0)
        return JS_ThrowOutOfMemory(ctx);
    if (into)
        return JS_NewInt64(ctx, n);
    r = sdb_typed_out(ctx, d, (uint32_t)n, JS_TYPED_ARRAY_FLOAT64);
    dyn_ds_free(d);
    return r;
}

static JSValue dsx_xarray_snapshot(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    dsx_xarray_t* x;
    (void)argc;
    (void)argv;
    x = dyn_plain_get(ctx, this_val, dsx_xarray_class_id);
    if (!x)
        return JS_EXCEPTION;
    return dsx_xarray_list(ctx, x, 0, UINT64_MAX, magic & 3, magic & 4, 1);
}

static JSValue dsx_xarray_misc(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    dsx_xarray_t* x = dyn_plain_get(ctx, this_val, dsx_xarray_class_id);
    (void)argc;
    (void)argv;
    if (!x)
        return JS_EXCEPTION;
    if (magic == 0) {
        dyn_xarray_erase_range(x->x, 0, UINT64_MAX);
        dyn_xarray_shrink(x->x);
        return JS_UNDEFINED;
    }
    dyn_xarray_shrink(x->x);
    return JS_DupValue(ctx, this_val);
}

static JSValue dsx_xarray_clone(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dsx_xarray_t *x, *c;
    JSValue obj;
    (void)argc;
    (void)argv;
    x = dyn_plain_get(ctx, this_val, dsx_xarray_class_id);
    if (!x)
        return JS_EXCEPTION;
    obj = dsx_xarray_ctor(ctx, JS_UNDEFINED, 0, NULL);
    if (JS_IsException(obj))
        return obj;
    c = JS_GetOpaque(obj, dsx_xarray_class_id);
    if (dyn_xarray_clone(c->x, x->x) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_ThrowOutOfMemory(ctx);
    }
    return obj;
}

static int dsx_xarray_same(void* ud, const void* a, const void* b)
{
    return JS_SameValueZero((JSContext*)ud, dsx_val_get(a), dsx_val_get(b)) ? 1 : 0;
}

static JSValue dsx_xarray_equals(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dsx_xarray_t *x, *o;
    (void)argc;
    x = dyn_plain_get(ctx, this_val, dsx_xarray_class_id);
    if (!x)
        return JS_EXCEPTION;
    if (!ds_same_class(ctx, argv[0], dsx_xarray_class_id, (void**)&o))
        return JS_FALSE;
    return JS_NewBool(ctx, dyn_xarray_equal(x->x, o->x, dsx_xarray_same, ctx) == 1);
}

static JSValue dsx_xarray_bytes(JSContext* ctx, JSValueConst this_val)
{
    dsx_xarray_t* x = dyn_plain_get(ctx, this_val, dsx_xarray_class_id);
    if (!x)
        return JS_EXCEPTION;
    return ds_bytes_js(ctx, sizeof(*x) + dyn_xarray_bytes(x->x));
}

JSValue dsx_xarray_from(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValueConst src = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue obj, *vals;
    dsx_xarray_t* x;
    uint64_t* ix = NULL;
    uint32_t n, i;
    int kind = sdb_typed_kind_pub(src);
    (void)this_val;
    if (ds_vals_collect(ctx, src, "XArray.from", DYN_DS_MAX_ITEMS, &vals, &n) < 0)
        return JS_EXCEPTION;
    ix = (uint64_t*)dyn_ds_malloc(sizeof(uint64_t) * ((size_t)n + 1));
    if (!ix) {
        ds_vals_free(ctx, vals, n);
        return JS_ThrowOutOfMemory(ctx);
    }
    for (i = 0; i < n; i++) {
        JSValue k, v;
        if (kind >= 0) {
            ix[i] = i;
            continue;
        }
        if (!JS_IsObject(vals[i])) {
            JS_ThrowTypeError(ctx, "XArray.from: entry %u is not an [index, value] pair", (unsigned)i);
            goto fail;
        }
        k = JS_GetPropertyUint32(ctx, vals[i], 0);
        if (JS_IsException(k))
            goto fail;
        v = JS_GetPropertyUint32(ctx, vals[i], 1);
        if (JS_IsException(v)) {
            JS_FreeValue(ctx, k);
            goto fail;
        }
        if (dsx_index_arg(ctx, k, &ix[i]) < 0) {
            JS_FreeValue(ctx, k);
            JS_FreeValue(ctx, v);
            goto fail;
        }
        JS_FreeValue(ctx, k);
        JS_FreeValue(ctx, vals[i]);
        vals[i] = v;
    }
    obj = dsx_xarray_ctor(ctx, JS_UNDEFINED, 0, NULL);
    if (JS_IsException(obj))
        goto fail;
    x = JS_GetOpaque(obj, dsx_xarray_class_id);
    if (dyn_xarray_store_many(x->x, ix, vals, sizeof(JSValue), n) < 0) {
        JS_FreeValue(ctx, obj);
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    dyn_ds_free(ix);
    ds_vals_free(ctx, vals, n);
    return obj;
fail:
    dyn_ds_free(ix);
    ds_vals_free(ctx, vals, n);
    return JS_EXCEPTION;
}

const JSCFunctionListEntry dsx_xarray_proto[] = {
    JS_CFUNC_DEF("set", 2, dsx_xarray_set),
    JS_CFUNC_MAGIC_DEF("get", 1, dsx_xarray_get_has, 0),
    JS_CFUNC_MAGIC_DEF("has", 1, dsx_xarray_get_has, 1),
    JS_CFUNC_DEF("delete", 1, dsx_xarray_delete),
    JS_CFUNC_MAGIC_DEF("next", 2, dsx_xarray_next, 0),
    JS_CFUNC_MAGIC_DEF("nextMarked", 3, dsx_xarray_next, 1),
    JS_CFUNC_MAGIC_DEF("mark", 3, dsx_xarray_mark, 0),
    JS_CFUNC_MAGIC_DEF("isMarked", 2, dsx_xarray_mark, 1),
    JS_CFUNC_DEF("entries", 2, dsx_xarray_entries),
    JS_CFUNC_MAGIC_DEF("[Symbol.iterator]", 0, dsx_xarray_snapshot, 2),
    JS_CGETSET_DEF("size", dsx_xarray_size, NULL),
    JS_CGETSET_DEF("bytes", dsx_xarray_bytes, NULL),
    JS_CFUNC_MAGIC_DEF("keys", 0, dsx_xarray_snapshot, 0),
    JS_CFUNC_MAGIC_DEF("values", 0, dsx_xarray_snapshot, 1),
    JS_CFUNC_MAGIC_DEF("rkeys", 0, dsx_xarray_snapshot, 4),
    JS_CFUNC_MAGIC_DEF("rvalues", 0, dsx_xarray_snapshot, 5),
    JS_CFUNC_MAGIC_DEF("rentries", 0, dsx_xarray_snapshot, 6),
    JS_CFUNC_MAGIC_DEF("getMany", 1, dsx_xarray_get_many, 0),
    JS_CFUNC_MAGIC_DEF("hasMany", 1, dsx_xarray_get_many, 1),
    JS_CFUNC_MAGIC_DEF("deleteMany", 1, dsx_xarray_get_many, 2),
    JS_CFUNC_DEF("setMany", 2, dsx_xarray_set_many),
    JS_CFUNC_DEF("eraseRange", 2, dsx_xarray_erase_range),
    JS_CFUNC_MAGIC_DEF("findMarked", 4, dsx_xarray_find_marked, 0),
    JS_CFUNC_MAGIC_DEF("findMarkedInto", 4, dsx_xarray_find_marked, 1),
    JS_CFUNC_MAGIC_DEF("clear", 0, dsx_xarray_misc, 0),
    JS_CFUNC_MAGIC_DEF("shrinkToFit", 0, dsx_xarray_misc, 1),
    JS_CFUNC_DEF("clone", 0, dsx_xarray_clone),
    JS_CFUNC_DEF("equals", 1, dsx_xarray_equals),
};
int dsx_xarray_write(JSContext* ctx, dyn_ser_t* w, JSValueConst obj)
{
    dsx_xarray_t* x = JS_GetOpaque(obj, dsx_xarray_class_id);
    size_t cnt;
    uint32_t n, k, i;
    uint64_t* idx;
    const void** vp;
    uint8_t* mk;
    dsx_flat f;
    if (!x)
        return -1;
    cnt = dyn_xarray_count(x->x);
    n = cnt > DYN_DS_MAX_ITEMS ? DYN_DS_MAX_ITEMS : (uint32_t)cnt;
    idx = (uint64_t*)dyn_ds_malloc(sizeof(uint64_t) * ((size_t)n + 1));
    vp = idx ? (const void**)dyn_ds_malloc(sizeof(void*) * ((size_t)n + 1)) : NULL;
    mk = vp ? (uint8_t*)dyn_ds_malloc((size_t)n + 1) : NULL;
    if (!mk || dsx_flat_open(ctx, &f) < 0) {
        dyn_ds_free(idx);
        dyn_ds_free(vp);
        dyn_ds_free(mk);
        return -1;
    }
    k = dyn_xarray_collect(x->x, 0, UINT64_MAX, n, 0, idx, vp, mk);
    for (i = 0; i < k; i++) {
        dsx_flat_push(&f, dsx_index_value(ctx, idx[i]));
        dsx_flat_push(&f, JS_DupValue(ctx, dsx_val_get(vp[i])));
        dsx_flat_push(&f, JS_NewInt32(ctx, (int32_t)mk[i]));
    }
    dyn_ds_free(idx);
    dyn_ds_free(vp);
    dyn_ds_free(mk);
    return dsx_flat_close(&f, w);
}

static JSValue dsx_xarray_restore(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int32_t bits;
    JSValue r;
    unsigned m;
    (void)argc;
    if (!JS_IsNumber(argv[2]) || JS_ToInt32(ctx, &bits, argv[2]) || bits < 0 || bits > 7)
        return JS_ThrowTypeError(ctx, "malformed DYNS record: XArray mark bits must be 0..7");
    r = dsx_xarray_set(ctx, this_val, 2, argv);
    if (JS_IsException(r))
        return r;
    JS_FreeValue(ctx, r);
    for (m = 0; m < 3; m++) {
        if (bits & (1 << m)) {
            JSValue a[3];
            a[0] = argv[0];
            a[1] = JS_NewInt32(ctx, (int32_t)m);
            a[2] = JS_TRUE;
            r = dsx_xarray_mark(ctx, this_val, 3, (JSValueConst*)a, 0);
            if (JS_IsException(r))
                return r;
            JS_FreeValue(ctx, r);
        }
    }
    return JS_UNDEFINED;
}

JSValue dsx_xarray_read(JSContext* ctx, dyn_de_t* r, JSValueConst opts)
{
    uint32_t n;
    JSValue arr, obj;
    (void)opts;
    arr = dsx_flat_read(ctx, r, 3, &n);
    if (JS_IsException(arr))
        return arr;
    obj = dsx_xarray_ctor(ctx, JS_UNDEFINED, 0, NULL);
    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, arr);
        return obj;
    }
    return dsx_replay(ctx, obj, arr, n, 3, dsx_xarray_restore);
}

#endif
