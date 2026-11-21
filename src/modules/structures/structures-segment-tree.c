#include "structures-internal.h"
#include "core/ds/ds-segment-tree.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_STRUCTURES)

typedef dyn_segtree_t dsw_segtree_t;

#define DYN_SEG_MAX_N 67108864u

static void dsw_segtree_free(void* native)
{
    dsw_segtree_t* s = (dsw_segtree_t*)native;
    if (!s)
        return;
    dyn_segtree_free(s);
    dyn_ds_free(s);
}

JSClassID dsw_segtree_class_id;

DYN_FINALIZER(dsw_segtree)

const JSClassDef dsw_segtree_class = {
    "SegTree",
    .finalizer = dsw_segtree_finalizer,
};

static const char* const dsw_seg_ops[] = { "sum", "min", "max" };

_Static_assert(DYN_SEG_SUM == 0 && DYN_SEG_MIN == 1 && DYN_SEG_MAX == 2, "dsw_seg_ops is indexed by the op");

static dsw_segtree_t* dsw_segtree_this(JSContext* ctx, JSValueConst this_val)
{
    return (dsw_segtree_t*)dyn_plain_get(ctx, this_val, dsw_segtree_class_id);
}

static int dsw_seg_op_arg(JSContext* ctx, int argc, JSValueConst* argv, int at, int* op)
{
    const char* o;
    size_t len;
    int i, found = -1;
    *op = DYN_SEG_SUM;
    if (argc <= at || JS_IsUndefined(argv[at]))
        return 0;
    o = JS_ToCStringLen(ctx, &len, argv[at]);
    if (!o)
        return -1;
    for (i = 0; i < (int)countof(dsw_seg_ops); i++)
        if (len == strlen(dsw_seg_ops[i]) && !memcmp(o, dsw_seg_ops[i], len))
            found = i;
    JS_FreeCString(ctx, o);
    if (found < 0) {
        JS_ThrowRangeError(ctx, "op must be sum|min|max");
        return -1;
    }
    *op = found;
    return 0;
}

JSValue dsw_segtree_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    dsw_segtree_t* s;
    double nd;
    uint32_t n;
    int op;

    if (argc < 1)
        return JS_ThrowTypeError(ctx, "size required");
    if (JS_ToFloat64(ctx, &nd, argv[0]))
        return JS_EXCEPTION;
    if (!(nd >= 1) || nd > (double)DYN_SEG_MAX_N || nd != (double)(uint32_t)nd)
        return JS_ThrowRangeError(ctx,
            "size must be an integer in 1..%u", (unsigned)DYN_SEG_MAX_N);
    n = (uint32_t)nd;
    if (dsw_seg_op_arg(ctx, argc, argv, 1, &op) < 0)
        return JS_EXCEPTION;
    s = (dsw_segtree_t*)dyn_ds_malloc(sizeof(*s));
    if (!s)
        return JS_ThrowOutOfMemory(ctx);
    if (dyn_segtree_init(s, n, op) < 0) {
        dyn_ds_free(s);
        return JS_ThrowOutOfMemory(ctx);
    }
    return dyn_plain_wrap(ctx, new_target, dsw_segtree_class_id, s, dsw_segtree_free);
}

JSValue dsw_segtree_from(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_segtree_t* s;
    double* v;
    uint32_t n;
    int op;
    JSValue obj = JS_EXCEPTION;
    (void)this_val;
    if (ds_f64_source(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "SegTree.from", &v, &n) < 0)
        return JS_EXCEPTION;
    if (dsw_seg_op_arg(ctx, argc, argv, 1, &op) < 0) {
        dyn_ds_free(v);
        return JS_EXCEPTION;
    }
    if (n < 1 || n > DYN_SEG_MAX_N) {
        JS_ThrowRangeError(ctx, "SegTree.from: needs 1..%u values", (unsigned)DYN_SEG_MAX_N);
    } else {
        s = (dsw_segtree_t*)dyn_ds_malloc(sizeof(*s));
        if (s && dyn_segtree_from(s, v, n, op) == 0) {
            obj = dyn_plain_wrap(ctx, JS_UNDEFINED, dsw_segtree_class_id, s, dsw_segtree_free);
        } else {
            dyn_ds_free(s);
            JS_ThrowOutOfMemory(ctx);
        }
    }
    dyn_ds_free(v);
    return obj;
}

static JSValue dsw_segtree_update(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_segtree_t* s;
    uint32_t i;
    double v;
    (void)argc;
    if (dyn_idx_arg(ctx, argv[0], &i))
        return JS_EXCEPTION;
    if (JS_ToFloat64(ctx, &v, argv[1]))
        return JS_EXCEPTION;
    s = (dsw_segtree_t*)dyn_plain_get(ctx, this_val, dsw_segtree_class_id);
    if (!s)
        return JS_EXCEPTION;
    if (i >= s->n)
        return JS_ThrowRangeError(ctx, "index out of range");
    dyn_segtree_set(s, i, v);
    return JS_DupValue(ctx, this_val);
}

static JSValue dsw_segtree_range_query(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_segtree_t* s;
    uint32_t lo, hi;
    (void)argc;
    if (dyn_idx_arg(ctx, argv[0], &lo))
        return JS_EXCEPTION;
    if (dyn_idx_arg(ctx, argv[1], &hi))
        return JS_EXCEPTION;
    s = (dsw_segtree_t*)dyn_plain_get(ctx, this_val, dsw_segtree_class_id);
    if (!s)
        return JS_EXCEPTION;
    if (lo >= s->n || hi >= s->n)
        return JS_ThrowRangeError(ctx, "index out of range");
    return JS_NewFloat64(ctx, dyn_segtree_query(s, lo, hi));
}

static JSValue dsw_segtree_size(JSContext* ctx, JSValueConst this_val)
{
    dsw_segtree_t* s = (dsw_segtree_t*)dyn_plain_get(ctx, this_val, dsw_segtree_class_id);
    if (!s)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, (int64_t)s->n);
}

static double dsw_segtree_at(void* native, uint32_t i)
{
    return dyn_segtree_get((const dsw_segtree_t*)native, i);
}

static JSValue dsw_segtree_snapshot(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    dsw_segtree_t* s = dsw_segtree_this(ctx, this_val);
    (void)argc;
    (void)argv;
    if (!s)
        return JS_EXCEPTION;
    return ds_num_snapshot(ctx, dsw_segtree_at, s, s->n, magic);
}

static JSValue dsw_segtree_copy_into(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_segtree_t* s;
    dyn_tview_t d;
    uint32_t start;
    if (ds_copy_args(ctx, argc, argv, &start, &d) < 0)
        return JS_EXCEPTION;
    s = dsw_segtree_this(ctx, this_val);
    if (!s)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, dyn_segtree_copy_into(s, start, &d));
}

static JSValue dsw_segtree_misc(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    dsw_segtree_t* s = dsw_segtree_this(ctx, this_val);
    (void)argc;
    (void)argv;
    if (!s)
        return JS_EXCEPTION;
    if (magic == 0) {
        dyn_segtree_clear(s);
        return JS_UNDEFINED;
    }
    return JS_DupValue(ctx, this_val);
}

static JSValue dsw_segtree_clone(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_segtree_t *s = dsw_segtree_this(ctx, this_val), *c;
    (void)argc;
    (void)argv;
    if (!s)
        return JS_EXCEPTION;
    c = (dsw_segtree_t*)dyn_ds_malloc(sizeof(*c));
    if (!c)
        return JS_ThrowOutOfMemory(ctx);
    if (dyn_segtree_clone(c, s) < 0) {
        dyn_ds_free(c);
        return JS_ThrowOutOfMemory(ctx);
    }
    return dyn_plain_wrap(ctx, JS_UNDEFINED, dsw_segtree_class_id, c, dsw_segtree_free);
}

static JSValue dsw_segtree_equals(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_segtree_t *s = dsw_segtree_this(ctx, this_val), *o;
    (void)argc;
    if (!s)
        return JS_EXCEPTION;
    if (!ds_same_class(ctx, argv[0], dsw_segtree_class_id, (void**)&o))
        return JS_FALSE;
    return JS_NewBool(ctx, dyn_segtree_equal(s, o));
}

static JSValue dsw_segtree_bytes(JSContext* ctx, JSValueConst this_val)
{
    dsw_segtree_t* s = dsw_segtree_this(ctx, this_val);
    if (!s)
        return JS_EXCEPTION;
    return ds_bytes_js(ctx, sizeof(*s) + dyn_segtree_bytes(s));
}

static JSValue dsw_segtree_get(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_segtree_t* s;
    uint32_t i;
    (void)argc;
    if (dyn_idx_arg(ctx, argv[0], &i))
        return JS_EXCEPTION;
    s = dsw_segtree_this(ctx, this_val);
    if (!s)
        return JS_EXCEPTION;
    if (i >= s->n)
        return JS_ThrowRangeError(ctx, "index out of range");
    return JS_NewFloat64(ctx, dsw_segtree_at(s, i));
}

static JSValue dsw_segtree_update_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_segtree_t* s;
    uint32_t *idx, k;
    double* v;
    JSValue out = JS_EXCEPTION;
    (void)argc;
    if (ds_u32_f64_pair(ctx, argv[0], argv[1], "updateMany", &idx, &v, &k) < 0)
        return JS_EXCEPTION;
    s = dsw_segtree_this(ctx, this_val);
    if (s && ds_idx_check(ctx, idx, k, s->n, "updateMany") == 0) {
        dyn_segtree_set_many(s, idx, v, k);
        out = JS_DupValue(ctx, this_val);
    }
    dyn_ds_free(idx);
    dyn_ds_free(v);
    return out;
}

static JSValue dsw_segtree_range_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_segtree_t* s;
    uint32_t *lo, *hi, k;
    double* res = NULL;
    JSValue out = JS_EXCEPTION;
    (void)argc;
    if (ds_u32_pair(ctx, argv[0], argv[1], "rangeQueryMany", &lo, &hi, &k) < 0)
        return JS_EXCEPTION;
    s = dsw_segtree_this(ctx, this_val);
    if (!s || ds_idx_check(ctx, lo, k, s->n, "rangeQueryMany") < 0 || ds_idx_check(ctx, hi, k, s->n, "rangeQueryMany") < 0)
        goto done;
    res = (double*)dyn_ds_malloc(sizeof(double) * ((size_t)k + 1));
    if (!res) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }
    dyn_segtree_query_many(s, lo, hi, k, res);
    out = sdb_typed_out(ctx, res, k, JS_TYPED_ARRAY_FLOAT64);
done:
    dyn_ds_free(res);
    dyn_ds_free(lo);
    dyn_ds_free(hi);
    return out;
}

static JSValue dsw_segtree_op(JSContext* ctx, JSValueConst this_val)
{
    dsw_segtree_t* s = dsw_segtree_this(ctx, this_val);
    if (!s)
        return JS_EXCEPTION;
    return JS_NewStringWtf8(ctx, dsw_seg_ops[s->op]);
}

const JSCFunctionListEntry dsw_segtree_proto[] = {
    JS_CFUNC_DEF("update", 2, dsw_segtree_update),
    JS_CFUNC_DEF("rangeQuery", 2, dsw_segtree_range_query),
    JS_CGETSET_DEF("size", dsw_segtree_size, NULL),
    JS_CGETSET_DEF("op", dsw_segtree_op, NULL),
    JS_CFUNC_DEF("get", 1, dsw_segtree_get),
    JS_CFUNC_DEF("updateMany", 2, dsw_segtree_update_many),
    JS_CFUNC_DEF("rangeQueryMany", 2, dsw_segtree_range_many),
    JS_CFUNC_MAGIC_DEF("[Symbol.iterator]", 0, dsw_segtree_snapshot, DS_SNAP_VALUES * 2),
    JS_CFUNC_MAGIC_DEF("values", 0, dsw_segtree_snapshot, DS_SNAP_VALUES * 2),
    JS_CFUNC_MAGIC_DEF("rvalues", 0, dsw_segtree_snapshot, DS_SNAP_VALUES * 2 + 1),
    JS_CFUNC_MAGIC_DEF("keys", 0, dsw_segtree_snapshot, DS_SNAP_KEYS * 2),
    JS_CFUNC_MAGIC_DEF("rkeys", 0, dsw_segtree_snapshot, DS_SNAP_KEYS * 2 + 1),
    JS_CFUNC_MAGIC_DEF("entries", 0, dsw_segtree_snapshot, DS_SNAP_ENTRIES * 2),
    JS_CFUNC_MAGIC_DEF("rentries", 0, dsw_segtree_snapshot, DS_SNAP_ENTRIES * 2 + 1),
    JS_CFUNC_MAGIC_DEF("toArray", 0, dsw_segtree_snapshot, DS_SNAP_ARRAY * 2),
    JS_CFUNC_DEF("copyInto", 1, dsw_segtree_copy_into),
    JS_CFUNC_MAGIC_DEF("clear", 0, dsw_segtree_misc, 0),
    JS_CFUNC_MAGIC_DEF("shrinkToFit", 0, dsw_segtree_misc, 1),
    JS_CFUNC_DEF("clone", 0, dsw_segtree_clone),
    JS_CFUNC_DEF("equals", 1, dsw_segtree_equals),
    JS_CGETSET_DEF("bytes", dsw_segtree_bytes, NULL),
};

int dsw_segtree_write(JSContext* ctx, dyn_ser_t* w, JSValueConst obj)
{
    dsw_segtree_t* s = JS_GetOpaque(obj, dsw_segtree_class_id);
    if (!s)
        return -1;
    if (2 * (uint64_t)s->n - 1 > DS_NUM_MAX) {
        JS_ThrowRangeError(ctx, "SegTree: more than %u leaves cannot be serialized", (unsigned)(DS_NUM_MAX / 2));
        return -1;
    }
    if (dyn_ser_u32(w, DS_NUM_EXT) < 0 || dyn_ser_u32(w, (uint32_t)s->op) < 0)
        return -1;
    return dyn_num_write(w, s->tree + 1, (size_t)2 * s->n - 1);
}

JSValue dsw_segtree_read(JSContext* ctx, dyn_de_t* r, JSValueConst opts)
{
    uint32_t first = dyn_de_u32(r), op = dyn_de_u32(r), n, elems;
    uint8_t kind;
    JSValue obj, args[2];
    dsw_segtree_t* s;
    (void)opts;

    if (!dyn_de_ok(r) || op >= countof(dsw_seg_ops))
        return dyn_codec_throw(ctx, DYN_DE_TRUNCATED);
    if (first == DS_NUM_EXT) {
        if (dyn_num_read_header(r, &elems, &kind) < 0 || !elems || !(elems & 1))
            return dyn_codec_throw(ctx, DYN_DE_TRUNCATED);
        n = (elems + 1) / 2;
    } else {
        n = first;
        kind = DS_NUM_RAW;
        if ((uint64_t)n * 16 > (uint64_t)dyn_de_left(r))
            return dyn_codec_throw(ctx, DYN_DE_TRUNCATED);
    }
    args[0] = JS_NewInt64(ctx, (int64_t)n);
    args[1] = JS_NewStringWtf8(ctx, dsw_seg_ops[op]);
    obj = dyn_ds_construct(ctx, dsw_segtree_class_id, 2,
        (JSValueConst*)args);
    JS_FreeValue(ctx, args[0]);
    JS_FreeValue(ctx, args[1]);
    if (JS_IsException(obj))
        return obj;
    s = JS_GetOpaque(obj, dsw_segtree_class_id);
    if (dyn_num_fill(r, kind, s->tree + 1, 2 * n - 1) < 0) {
        JS_FreeValue(ctx, obj);
        return dyn_codec_throw(ctx, DYN_DE_TRUNCATED);
    }
    dyn_segtree_rebuild(s);
    return obj;
}

#endif
