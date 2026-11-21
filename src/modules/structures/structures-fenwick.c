#include "structures-internal.h"
#include "core/ds/ds-fenwick.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_STRUCTURES)

typedef dyn_fenwick_t dsw_fenwick_t;

static void dsw_fenwick_free(void* native)
{
    dsw_fenwick_t* f = (dsw_fenwick_t*)native;
    if (!f)
        return;
    dyn_fenwick_free(f);
    dyn_ds_free(f);
}

JSClassID dsw_fenwick_class_id;

DYN_FINALIZER(dsw_fenwick)

const JSClassDef dsw_fenwick_class = {
    "Fenwick",
    .finalizer = dsw_fenwick_finalizer,
};

static dsw_fenwick_t* dsw_fenwick_this(JSContext* ctx, JSValueConst this_val)
{
    return (dsw_fenwick_t*)dyn_plain_get(ctx, this_val, dsw_fenwick_class_id);
}

JSValue dsw_fenwick_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    dsw_fenwick_t* f;
    uint32_t n = 0;
    if (argc >= 1 && !JS_IsUndefined(argv[0]) && dyn_size_arg(ctx, argv[0], DYN_UF_MAX_N, &n))
        return JS_EXCEPTION;
    f = (dsw_fenwick_t*)dyn_ds_malloc(sizeof(*f));
    if (!f)
        return JS_ThrowOutOfMemory(ctx);
    if (dyn_fenwick_init(f, n) < 0) {
        dyn_ds_free(f);
        return JS_ThrowOutOfMemory(ctx);
    }
    return dyn_plain_wrap(ctx, new_target, dsw_fenwick_class_id, f, dsw_fenwick_free);
}

JSValue dsw_fenwick_from(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_fenwick_t* f;
    double* v;
    uint32_t n;
    JSValue obj = JS_EXCEPTION;
    (void)this_val;
    if (ds_f64_source(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "Fenwick.from", &v, &n) < 0)
        return JS_EXCEPTION;
    if (n > DYN_UF_MAX_N) {
        JS_ThrowRangeError(ctx, "Fenwick.from: more than %u values", (unsigned)DYN_UF_MAX_N);
    } else {
        f = (dsw_fenwick_t*)dyn_ds_malloc(sizeof(*f));
        if (f && dyn_fenwick_from(f, v, n) == 0) {
            obj = dyn_plain_wrap(ctx, JS_UNDEFINED, dsw_fenwick_class_id, f, dsw_fenwick_free);
        } else {
            dyn_ds_free(f);
            JS_ThrowOutOfMemory(ctx);
        }
    }
    dyn_ds_free(v);
    return obj;
}

static JSValue dsw_fenwick_update(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_fenwick_t* f;
    uint32_t i;
    double delta;
    (void)argc;
    if (dyn_idx_arg(ctx, argv[0], &i))
        return JS_EXCEPTION;
    if (JS_ToFloat64(ctx, &delta, argv[1]))
        return JS_EXCEPTION;
    f = (dsw_fenwick_t*)dyn_plain_get(ctx, this_val, dsw_fenwick_class_id);
    if (!f)
        return JS_EXCEPTION;
    if (i >= f->n)
        return JS_ThrowRangeError(ctx, "index out of range");
    dyn_fenwick_add(f, i, delta);
    return JS_DupValue(ctx, this_val);
}

static JSValue dsw_fenwick_prefix_sum(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_fenwick_t* f;
    uint32_t i;
    (void)argc;
    if (dyn_idx_arg(ctx, argv[0], &i))
        return JS_EXCEPTION;
    f = (dsw_fenwick_t*)dyn_plain_get(ctx, this_val, dsw_fenwick_class_id);
    if (!f)
        return JS_EXCEPTION;
    if (i >= f->n)
        return JS_ThrowRangeError(ctx, "index out of range");
    return JS_NewFloat64(ctx, dyn_fenwick_prefix(f, i));
}

static JSValue dsw_fenwick_range_query(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_fenwick_t* f;
    uint32_t lo, hi;
    (void)argc;
    if (dyn_idx_arg(ctx, argv[0], &lo))
        return JS_EXCEPTION;
    if (dyn_idx_arg(ctx, argv[1], &hi))
        return JS_EXCEPTION;
    f = (dsw_fenwick_t*)dyn_plain_get(ctx, this_val, dsw_fenwick_class_id);
    if (!f)
        return JS_EXCEPTION;
    if (lo >= f->n || hi >= f->n)
        return JS_ThrowRangeError(ctx, "index out of range");
    return JS_NewFloat64(ctx, dyn_fenwick_range(f, lo, hi));
}

static JSValue dsw_fenwick_size(JSContext* ctx, JSValueConst this_val)
{
    dsw_fenwick_t* f = (dsw_fenwick_t*)dyn_plain_get(ctx, this_val, dsw_fenwick_class_id);
    if (!f)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, (int64_t)f->n);
}

static double dsw_fenwick_at(void* native, uint32_t i)
{
    return dyn_fenwick_get((const dsw_fenwick_t*)native, i);
}

static JSValue dsw_fenwick_snapshot(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    dsw_fenwick_t* s = dsw_fenwick_this(ctx, this_val);
    (void)argc;
    (void)argv;
    if (!s)
        return JS_EXCEPTION;
    return ds_num_snapshot(ctx, dsw_fenwick_at, s, s->n, magic);
}

static JSValue dsw_fenwick_copy_into(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_fenwick_t* s;
    dyn_tview_t d;
    uint32_t start;
    if (ds_copy_args(ctx, argc, argv, &start, &d) < 0)
        return JS_EXCEPTION;
    s = dsw_fenwick_this(ctx, this_val);
    if (!s)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, dyn_fenwick_copy_into(s, start, &d));
}

static JSValue dsw_fenwick_misc(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    dsw_fenwick_t* s = dsw_fenwick_this(ctx, this_val);
    (void)argc;
    (void)argv;
    if (!s)
        return JS_EXCEPTION;
    if (magic == 0) {
        dyn_fenwick_clear(s);
        return JS_UNDEFINED;
    }
    return JS_DupValue(ctx, this_val);
}

static JSValue dsw_fenwick_clone(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_fenwick_t *s = dsw_fenwick_this(ctx, this_val), *c;
    (void)argc;
    (void)argv;
    if (!s)
        return JS_EXCEPTION;
    c = (dsw_fenwick_t*)dyn_ds_malloc(sizeof(*c));
    if (!c)
        return JS_ThrowOutOfMemory(ctx);
    if (dyn_fenwick_clone(c, s) < 0) {
        dyn_ds_free(c);
        return JS_ThrowOutOfMemory(ctx);
    }
    return dyn_plain_wrap(ctx, JS_UNDEFINED, dsw_fenwick_class_id, c, dsw_fenwick_free);
}

static JSValue dsw_fenwick_equals(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_fenwick_t *s = dsw_fenwick_this(ctx, this_val), *o;
    (void)argc;
    if (!s)
        return JS_EXCEPTION;
    if (!ds_same_class(ctx, argv[0], dsw_fenwick_class_id, (void**)&o))
        return JS_FALSE;
    return JS_NewBool(ctx, dyn_fenwick_equal(s, o));
}

static JSValue dsw_fenwick_bytes(JSContext* ctx, JSValueConst this_val)
{
    dsw_fenwick_t* s = dsw_fenwick_this(ctx, this_val);
    if (!s)
        return JS_EXCEPTION;
    return ds_bytes_js(ctx, sizeof(*s) + dyn_fenwick_bytes(s));
}

static JSValue dsw_fenwick_get(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_fenwick_t* s;
    uint32_t i;
    (void)argc;
    if (dyn_idx_arg(ctx, argv[0], &i))
        return JS_EXCEPTION;
    s = dsw_fenwick_this(ctx, this_val);
    if (!s)
        return JS_EXCEPTION;
    if (i >= s->n)
        return JS_ThrowRangeError(ctx, "index out of range");
    return JS_NewFloat64(ctx, dsw_fenwick_at(s, i));
}

static JSValue dsw_fenwick_update_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_fenwick_t* s;
    uint32_t *idx, k;
    double* v;
    JSValue out = JS_EXCEPTION;
    (void)argc;
    if (ds_u32_f64_pair(ctx, argv[0], argv[1], "updateMany", &idx, &v, &k) < 0)
        return JS_EXCEPTION;
    s = dsw_fenwick_this(ctx, this_val);
    if (s && ds_idx_check(ctx, idx, k, s->n, "updateMany") == 0) {
        dyn_fenwick_add_many(s, idx, v, k);
        out = JS_DupValue(ctx, this_val);
    }
    dyn_ds_free(idx);
    dyn_ds_free(v);
    return out;
}

static JSValue dsw_fenwick_range_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_fenwick_t* s;
    uint32_t *lo, *hi, k;
    double* res = NULL;
    JSValue out = JS_EXCEPTION;
    (void)argc;
    if (ds_u32_pair(ctx, argv[0], argv[1], "rangeQueryMany", &lo, &hi, &k) < 0)
        return JS_EXCEPTION;
    s = dsw_fenwick_this(ctx, this_val);
    if (!s || ds_idx_check(ctx, lo, k, s->n, "rangeQueryMany") < 0 || ds_idx_check(ctx, hi, k, s->n, "rangeQueryMany") < 0)
        goto done;
    res = (double*)dyn_ds_malloc(sizeof(double) * ((size_t)k + 1));
    if (!res) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }
    dyn_fenwick_range_many(s, lo, hi, k, res);
    out = sdb_typed_out(ctx, res, k, JS_TYPED_ARRAY_FLOAT64);
done:
    dyn_ds_free(res);
    dyn_ds_free(lo);
    dyn_ds_free(hi);
    return out;
}

static JSValue dsw_fenwick_prefix_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_fenwick_t* f;
    uint32_t *idx, k;
    double* res = NULL;
    JSValue out = JS_EXCEPTION;
    (void)argc;
    if (ds_u32_source(ctx, argv[0], "prefixSumMany", &idx, &k) < 0)
        return JS_EXCEPTION;
    f = dsw_fenwick_this(ctx, this_val);
    if (!f || ds_idx_check(ctx, idx, k, f->n, "prefixSumMany") < 0)
        goto done;
    res = (double*)dyn_ds_malloc(sizeof(double) * ((size_t)k + 1));
    if (!res) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }
    dyn_fenwick_prefix_many(f, idx, k, res);
    out = sdb_typed_out(ctx, res, k, JS_TYPED_ARRAY_FLOAT64);
done:
    dyn_ds_free(res);
    dyn_ds_free(idx);
    return out;
}

static JSValue dsw_fenwick_bound(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    dsw_fenwick_t* f;
    double target;
    (void)argc;
    if (JS_ToFloat64(ctx, &target, argv[0]))
        return JS_EXCEPTION;
    f = dsw_fenwick_this(ctx, this_val);
    if (!f)
        return JS_EXCEPTION;
    if (target != target)
        return JS_ThrowRangeError(ctx, "%s: the sum must not be NaN", magic ? "upperBound" : "lowerBound");
    return JS_NewInt64(ctx, dyn_fenwick_bound(f, target, magic));
}

const JSCFunctionListEntry dsw_fenwick_proto[] = {
    JS_CFUNC_DEF("update", 2, dsw_fenwick_update),
    JS_CFUNC_DEF("prefixSum", 1, dsw_fenwick_prefix_sum),
    JS_CFUNC_DEF("rangeQuery", 2, dsw_fenwick_range_query),
    JS_CGETSET_DEF("size", dsw_fenwick_size, NULL),
    JS_CFUNC_DEF("prefixSumMany", 1, dsw_fenwick_prefix_many),
    JS_CFUNC_MAGIC_DEF("lowerBound", 1, dsw_fenwick_bound, 0),
    JS_CFUNC_MAGIC_DEF("upperBound", 1, dsw_fenwick_bound, 1),
    JS_CFUNC_DEF("get", 1, dsw_fenwick_get),
    JS_CFUNC_DEF("updateMany", 2, dsw_fenwick_update_many),
    JS_CFUNC_DEF("rangeQueryMany", 2, dsw_fenwick_range_many),
    JS_CFUNC_MAGIC_DEF("[Symbol.iterator]", 0, dsw_fenwick_snapshot, DS_SNAP_VALUES * 2),
    JS_CFUNC_MAGIC_DEF("values", 0, dsw_fenwick_snapshot, DS_SNAP_VALUES * 2),
    JS_CFUNC_MAGIC_DEF("rvalues", 0, dsw_fenwick_snapshot, DS_SNAP_VALUES * 2 + 1),
    JS_CFUNC_MAGIC_DEF("keys", 0, dsw_fenwick_snapshot, DS_SNAP_KEYS * 2),
    JS_CFUNC_MAGIC_DEF("rkeys", 0, dsw_fenwick_snapshot, DS_SNAP_KEYS * 2 + 1),
    JS_CFUNC_MAGIC_DEF("entries", 0, dsw_fenwick_snapshot, DS_SNAP_ENTRIES * 2),
    JS_CFUNC_MAGIC_DEF("rentries", 0, dsw_fenwick_snapshot, DS_SNAP_ENTRIES * 2 + 1),
    JS_CFUNC_MAGIC_DEF("toArray", 0, dsw_fenwick_snapshot, DS_SNAP_ARRAY * 2),
    JS_CFUNC_DEF("copyInto", 1, dsw_fenwick_copy_into),
    JS_CFUNC_MAGIC_DEF("clear", 0, dsw_fenwick_misc, 0),
    JS_CFUNC_MAGIC_DEF("shrinkToFit", 0, dsw_fenwick_misc, 1),
    JS_CFUNC_DEF("clone", 0, dsw_fenwick_clone),
    JS_CFUNC_DEF("equals", 1, dsw_fenwick_equals),
    JS_CGETSET_DEF("bytes", dsw_fenwick_bytes, NULL),
};

int dsw_fenwick_write(JSContext* ctx, dyn_ser_t* w, JSValueConst obj)
{
    dsw_fenwick_t* f = JS_GetOpaque(obj, dsw_fenwick_class_id);
    if (!f)
        return -1;
    if (f->n > DS_NUM_MAX) {
        JS_ThrowRangeError(ctx, "Fenwick: more than %u positions cannot be serialized", (unsigned)DS_NUM_MAX);
        return -1;
    }
    if (dyn_ser_u32(w, DS_NUM_EXT) < 0)
        return -1;
    return dyn_num_write(w, f->tree + 1, f->n);
}

JSValue dsw_fenwick_read(JSContext* ctx, dyn_de_t* r, JSValueConst opts)
{
    uint32_t n, first;
    uint8_t kind;
    JSValue obj, arg;
    dsw_fenwick_t* f;
    (void)opts;

    first = dyn_de_u32(r);
    if (!dyn_de_ok(r))
        return dyn_codec_throw(ctx, DYN_DE_TRUNCATED);
    if (first == DS_NUM_EXT) {
        if (dyn_num_read_header(r, &n, &kind) < 0)
            return dyn_codec_throw(ctx, DYN_DE_TRUNCATED);
    } else {
        n = first;
        kind = DS_NUM_RAW;
        if ((uint64_t)n * 8 > (uint64_t)dyn_de_left(r))
            return dyn_codec_throw(ctx, DYN_DE_TRUNCATED);
    }
    arg = JS_NewInt64(ctx, (int64_t)n);
    obj = dyn_ds_construct(ctx, dsw_fenwick_class_id, 1, (JSValueConst*)&arg);
    JS_FreeValue(ctx, arg);
    if (JS_IsException(obj))
        return obj;
    f = JS_GetOpaque(obj, dsw_fenwick_class_id);
    if (dyn_num_fill(r, kind, f->tree + 1, n) < 0) {
        JS_FreeValue(ctx, obj);
        return dyn_codec_throw(ctx, DYN_DE_TRUNCATED);
    }
    return obj;
}

#endif
