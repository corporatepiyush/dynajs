#include "structures-internal.h"
#include "core/ds/ds-roaring-bitmap.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_STRUCTURES)

typedef struct {
    dyn_roar_t r;
} sdb_rb_w;

JSClassID sdb_rb_class_id;

static void sdb_rb_free(void* native)
{
    sdb_rb_w* w = (sdb_rb_w*)native;
    if (!w)
        return;
    dyn_roar_clear(&w->r);
    dyn_ds_free(w);
}

static void sdb_rb_finalizer(JSRuntime* rt, JSValue val)
{
    (void)rt;
    sdb_rb_free(JS_GetOpaque(val, sdb_rb_class_id));
}

const JSClassDef sdb_rb_class = {
    "RoaringBitmap",
    .finalizer = sdb_rb_finalizer,
};

static JSValue sdb_rb_make(JSContext* ctx, JSValueConst new_target, JSValueConst src, const char* what)
{
    sdb_rb_w* w;
    uint32_t* v = NULL;
    uint32_t n = 0;
    if (!JS_IsUndefined(src) && ds_u32_source(ctx, src, what, &v, &n) < 0)
        return JS_EXCEPTION;
    w = (sdb_rb_w*)dyn_ds_calloc(1, sizeof(*w));
    if (!w || dyn_roar_add_many(&w->r, v, n) < 0) {
        dyn_ds_free(v);
        sdb_rb_free(w);
        return ds2_oom(ctx);
    }
    dyn_ds_free(v);
    return dyn_plain_wrap(ctx, new_target, sdb_rb_class_id, w, sdb_rb_free);
}

JSValue sdb_rb_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    return sdb_rb_make(ctx, new_target, argc >= 1 ? argv[0] : JS_UNDEFINED, "RoaringBitmap");
}

JSValue sdb_rb_from(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    (void)this_val;
    return sdb_rb_make(ctx, JS_UNDEFINED, argc >= 1 ? argv[0] : JS_UNDEFINED, "RoaringBitmap.from");
}

static sdb_rb_w* sdb_rb_get(JSContext* ctx, JSValueConst v)
{
    return (sdb_rb_w*)dyn_plain_get(ctx, v, sdb_rb_class_id);
}

static JSValue sdb_rb_elem(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    sdb_rb_w* w;
    uint32_t x;
    int rc;
    (void)argc;
    if (sdb_u32_arg(ctx, argv[0], "value", &x))
        return JS_EXCEPTION;
    w = sdb_rb_get(ctx, this_val);
    if (!w)
        return JS_EXCEPTION;
    switch (magic) {
    case 0:
        if (dyn_roar_add(&w->r, x) < 0)
            return ds2_oom(ctx);
        return JS_DupValue(ctx, this_val);
    case 1:
        rc = dyn_roar_remove(&w->r, x);
        if (rc < 0)
            return ds2_oom(ctx);
        return JS_NewBool(ctx, rc);
    case 2:
        return JS_NewBool(ctx, dyn_roar_has(&w->r, x));
    case 3:
        return JS_NewInt64(ctx, (int64_t)dyn_roar_rank(&w->r, x));
    default:
        rc = dyn_roar_add(&w->r, x);
        if (rc < 0)
            return ds2_oom(ctx);
        return JS_NewBool(ctx, rc);
    }
}

static JSValue sdb_rb_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    static const char* const what[] = { "addMany", "removeMany", "hasMany" };
    sdb_rb_w* w;
    uint32_t *v, n;
    int64_t rc;
    uint8_t* bits;
    JSValue out = JS_EXCEPTION;
    (void)argc;
    if (ds_u32_source(ctx, argv[0], what[magic], &v, &n) < 0)
        return JS_EXCEPTION;
    w = sdb_rb_get(ctx, this_val);
    if (!w)
        goto done;
    if (magic == 2) {
        bits = (uint8_t*)dyn_ds_malloc((size_t)n + 1);
        if (!bits) {
            ds2_oom(ctx);
            goto done;
        }
        dyn_roar_has_many(&w->r, v, n, bits);
        out = sdb_typed_out(ctx, bits, n, JS_TYPED_ARRAY_UINT8);
        dyn_ds_free(bits);
        goto done;
    }
    rc = magic ? dyn_roar_remove_many(&w->r, v, n) : dyn_roar_add_many(&w->r, v, n);
    if (rc < 0)
        ds2_oom(ctx);
    else
        out = magic ? JS_NewInt64(ctx, rc) : JS_DupValue(ctx, this_val);
done:
    dyn_ds_free(v);
    return out;
}

static int sdb_rb_bounds(JSContext* ctx, JSValueConst a, JSValueConst b, uint64_t* lo, uint64_t* hi)
{
    double x, y;
    if (JS_ToFloat64(ctx, &x, a) || JS_ToFloat64(ctx, &y, b))
        return -1;
    if (!(x >= 0 && x <= 4294967296.0) || x != trunc(x) || !(y >= 0 && y <= 4294967296.0) || y != trunc(y)) {
        JS_ThrowRangeError(ctx, "range bounds must be integers in 0..2^32");
        return -1;
    }
    *lo = (uint64_t)x;
    *hi = (uint64_t)y;
    return 0;
}

static JSValue sdb_rb_range_op(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    sdb_rb_w* w;
    uint64_t lo, hi;
    (void)argc;
    if (sdb_rb_bounds(ctx, argv[0], argv[1], &lo, &hi))
        return JS_EXCEPTION;
    w = sdb_rb_get(ctx, this_val);
    if (!w)
        return JS_EXCEPTION;
    if (magic == 2) {
        uint64_t a = lo ? dyn_roar_rank(&w->r, (uint32_t)(lo - 1)) : 0;
        uint64_t b = hi ? dyn_roar_rank(&w->r, (uint32_t)(hi - 1)) : 0;
        return JS_NewInt64(ctx, hi > lo ? (int64_t)(b - a) : 0);
    }
    if (dyn_roar_range(&w->r, lo, hi, magic == 0) < 0)
        return ds2_oom(ctx);
    return JS_DupValue(ctx, this_val);
}

static JSValue sdb_rb_setop(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    sdb_rb_w *w, *o;
    (void)argc;
    if (magic == 10) {
        w = sdb_rb_get(ctx, this_val);
        if (!w)
            return JS_EXCEPTION;
        if (!ds_same_class(ctx, argv[0], sdb_rb_class_id, (void**)&o))
            return JS_FALSE;
        return JS_NewBool(ctx, dyn_roar_equal(&w->r, &o->r));
    }
    o = sdb_rb_get(ctx, argv[0]);
    if (!o)
        return JS_EXCEPTION;
    w = sdb_rb_get(ctx, this_val);
    if (!w)
        return JS_EXCEPTION;
    if (magic < 4) {
        if (dyn_roar_op(&w->r, &o->r, magic) < 0)
            return ds2_oom(ctx);
        return JS_DupValue(ctx, this_val);
    }
    if (magic < 8)
        return JS_NewInt64(ctx, (int64_t)dyn_roar_op_card(&w->r, &o->r, magic - 4));
    {
        uint64_t inter = dyn_roar_op_card(&w->r, &o->r, DYN_ROAR_AND);
        uint64_t ca = dyn_roar_card(&w->r), cb = dyn_roar_card(&o->r);
        switch (magic) {
        case 8:
            return JS_NewBool(ctx, inter != 0);
        case 9:
            return JS_NewBool(ctx, inter == ca);
        default:
            return JS_NewFloat64(ctx, ca + cb - inter ? (double)inter / (double)(ca + cb - inter) : 1.0);
        }
    }
}

static JSValue sdb_rb_misc(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    sdb_rb_w* w = sdb_rb_get(ctx, this_val);
    uint32_t x;
    (void)argc;
    (void)argv;
    if (!w)
        return JS_EXCEPTION;
    switch (magic) {
    case 0:
        if (!w->r.n)
            return JS_UNDEFINED;
        return dyn_roar_select(&w->r, 0, &x) ? JS_NewInt64(ctx, x) : JS_UNDEFINED;
    case 1:
        if (!w->r.n)
            return JS_UNDEFINED;
        return dyn_roar_select(&w->r, dyn_roar_card(&w->r) - 1, &x) ? JS_NewInt64(ctx, x) : JS_UNDEFINED;
    case 2:
        dyn_roar_shrink(&w->r);
        return JS_DupValue(ctx, this_val);
    case 3: {
        sdb_rb_w* c = (sdb_rb_w*)dyn_ds_calloc(1, sizeof(*c));
        if (!c || dyn_roar_clone(&c->r, &w->r) < 0) {
            dyn_ds_free(c);
            return ds2_oom(ctx);
        }
        return dyn_plain_wrap(ctx, JS_UNDEFINED, sdb_rb_class_id, c, sdb_rb_free);
    }
    case 4:
        dyn_roar_clear(&w->r);
        return JS_UNDEFINED;
    default:
        return JS_NewBool(ctx, w->r.n == 0);
    }
}

static JSValue sdb_rb_select_m(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    sdb_rb_w* w;
    double d;
    uint32_t x;
    (void)argc;
    if (JS_ToFloat64(ctx, &d, argv[0]))
        return JS_EXCEPTION;
    w = sdb_rb_get(ctx, this_val);
    if (!w)
        return JS_EXCEPTION;
    if (!(d >= 0) || d != trunc(d))
        return JS_ThrowRangeError(ctx, "select: the position must be a non-negative integer");
    if (d >= 4294967296.0)
        return JS_UNDEFINED;
    return dyn_roar_select(&w->r, (uint64_t)d, &x) ? JS_NewInt64(ctx, x) : JS_UNDEFINED;
}

static JSValue sdb_rb_getter(JSContext* ctx, JSValueConst this_val, int magic)
{
    sdb_rb_w* w = sdb_rb_get(ctx, this_val);
    if (!w)
        return JS_EXCEPTION;
    if (magic == 0)
        return JS_NewInt64(ctx, (int64_t)dyn_roar_card(&w->r));
    return ds_bytes_js(ctx, sizeof(*w) + dyn_roar_bytes(&w->r));
}

static JSValue sdb_rb_snapshot(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    sdb_rb_w* w = sdb_rb_get(ctx, this_val);
    uint64_t n;
    uint32_t* v;
    JSValue out;
    (void)argc;
    (void)argv;
    if (!w)
        return JS_EXCEPTION;
    n = dyn_roar_card(&w->r);
    if (n > DYN_DS_MAX_ITEMS)
        return JS_ThrowRangeError(ctx, "RoaringBitmap: %llu values exceed the %u materialisation limit", (unsigned long long)n, DYN_DS_MAX_ITEMS);
    v = (uint32_t*)dyn_ds_malloc(sizeof(uint32_t) * ((size_t)n + 1));
    if (!v)
        return ds2_oom(ctx);
    dyn_roar_fill(&w->r, v);
    out = sdb_typed_out(ctx, v, (size_t)n, JS_TYPED_ARRAY_UINT32);
    dyn_ds_free(v);
    return out;
}

static int sdb_rb_step(void* native, int rev, uint32_t from, uint32_t* out, uint64_t* hint)
{
    const dyn_roar_t* r = &((sdb_rb_w*)native)->r;
    dyn_roar_hint h;
    int rc;
    h.ci = (uint32_t)(*hint >> 32);
    h.pos = (uint32_t)*hint;
    rc = rev ? dyn_roar_prev_le_hint(r, from, out, &h) : dyn_roar_next_ge_hint(r, from, out, &h);
    *hint = ((uint64_t)h.ci << 32) | h.pos;
    return rc;
}

static JSValue sdb_rb_cursor(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    (void)argc;
    (void)argv;
    return ds_cursor_new(ctx, this_val, sdb_rb_class_id, sdb_rb_step, magic);
}

static JSValue sdb_rb_copy_into(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    sdb_rb_w* w;
    dyn_tview_t d;
    uint32_t start;
    if (ds_copy_args(ctx, argc, argv, &start, &d) < 0)
        return JS_EXCEPTION;
    w = sdb_rb_get(ctx, this_val);
    if (!w)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, dyn_roar_copy_into(&w->r, start, &d));
}

const JSCFunctionListEntry sdb_rb_proto[] = {
    JS_CFUNC_MAGIC_DEF("add", 1, sdb_rb_elem, 0),
    JS_CFUNC_MAGIC_DEF("tryAdd", 1, sdb_rb_elem, 4),
    JS_CFUNC_MAGIC_DEF("delete", 1, sdb_rb_elem, 1),
    JS_CFUNC_MAGIC_DEF("has", 1, sdb_rb_elem, 2),
    JS_CFUNC_MAGIC_DEF("rank", 1, sdb_rb_elem, 3),
    JS_CFUNC_MAGIC_DEF("addMany", 1, sdb_rb_many, 0),
    JS_CFUNC_MAGIC_DEF("removeMany", 1, sdb_rb_many, 1),
    JS_CFUNC_MAGIC_DEF("hasMany", 1, sdb_rb_many, 2),
    JS_CFUNC_MAGIC_DEF("addRange", 2, sdb_rb_range_op, 0),
    JS_CFUNC_MAGIC_DEF("removeRange", 2, sdb_rb_range_op, 1),
    JS_CFUNC_MAGIC_DEF("rangeCardinality", 2, sdb_rb_range_op, 2),
    JS_CFUNC_MAGIC_DEF("and", 1, sdb_rb_setop, DYN_ROAR_AND),
    JS_CFUNC_MAGIC_DEF("or", 1, sdb_rb_setop, DYN_ROAR_OR),
    JS_CFUNC_MAGIC_DEF("xor", 1, sdb_rb_setop, DYN_ROAR_XOR),
    JS_CFUNC_MAGIC_DEF("andNot", 1, sdb_rb_setop, DYN_ROAR_ANDNOT),
    JS_CFUNC_MAGIC_DEF("andCardinality", 1, sdb_rb_setop, 4 + DYN_ROAR_AND),
    JS_CFUNC_MAGIC_DEF("orCardinality", 1, sdb_rb_setop, 4 + DYN_ROAR_OR),
    JS_CFUNC_MAGIC_DEF("xorCardinality", 1, sdb_rb_setop, 4 + DYN_ROAR_XOR),
    JS_CFUNC_MAGIC_DEF("andNotCardinality", 1, sdb_rb_setop, 4 + DYN_ROAR_ANDNOT),
    JS_CFUNC_MAGIC_DEF("intersects", 1, sdb_rb_setop, 8),
    JS_CFUNC_MAGIC_DEF("isSubsetOf", 1, sdb_rb_setop, 9),
    JS_CFUNC_MAGIC_DEF("equals", 1, sdb_rb_setop, 10),
    JS_CFUNC_MAGIC_DEF("jaccard", 1, sdb_rb_setop, 11),
    JS_CFUNC_DEF("select", 1, sdb_rb_select_m),
    JS_CFUNC_MAGIC_DEF("min", 0, sdb_rb_misc, 0),
    JS_CFUNC_MAGIC_DEF("max", 0, sdb_rb_misc, 1),
    JS_CFUNC_DEF("toArray", 0, sdb_rb_snapshot),
    JS_CFUNC_MAGIC_DEF("shrinkToFit", 0, sdb_rb_misc, 2),
    JS_CFUNC_MAGIC_DEF("clone", 0, sdb_rb_misc, 3),
    JS_CFUNC_MAGIC_DEF("clear", 0, sdb_rb_misc, 4),
    JS_CFUNC_MAGIC_DEF("isEmpty", 0, sdb_rb_misc, 5),
    JS_CFUNC_MAGIC_DEF("[Symbol.iterator]", 0, sdb_rb_cursor, DS_SNAP_VALUES * 2),
    JS_CFUNC_MAGIC_DEF("values", 0, sdb_rb_cursor, DS_SNAP_VALUES * 2),
    JS_CFUNC_MAGIC_DEF("rvalues", 0, sdb_rb_cursor, DS_SNAP_VALUES * 2 + 1),
    JS_CFUNC_MAGIC_DEF("keys", 0, sdb_rb_cursor, DS_SNAP_KEYS * 2),
    JS_CFUNC_MAGIC_DEF("rkeys", 0, sdb_rb_cursor, DS_SNAP_KEYS * 2 + 1),
    JS_CFUNC_MAGIC_DEF("entries", 0, sdb_rb_cursor, DS_SNAP_ENTRIES * 2),
    JS_CFUNC_MAGIC_DEF("rentries", 0, sdb_rb_cursor, DS_SNAP_ENTRIES * 2 + 1),
    JS_CFUNC_DEF("copyInto", 1, sdb_rb_copy_into),
    JS_CGETSET_MAGIC_DEF("size", sdb_rb_getter, NULL, 0),
    JS_CGETSET_MAGIC_DEF("bytes", sdb_rb_getter, NULL, 2),
};

int sdb_rb_write(JSContext* ctx, dyn_ser_t* w, JSValueConst obj)
{
    sdb_rb_w* b = JS_GetOpaque(obj, sdb_rb_class_id);
    dyn_ds_sink sink = ds_sink_of(w);
    (void)ctx;
    if (!b)
        return -1;
    return dyn_roar_encode(&b->r, &sink);
}

JSValue sdb_rb_read(JSContext* ctx, dyn_de_t* r, JSValueConst opts)
{
    dyn_ds_source src = ds_source_of(r);
    sdb_rb_w* b;
    int rc;
    (void)opts;
    b = (sdb_rb_w*)dyn_ds_calloc(1, sizeof(*b));
    if (!b)
        return ds2_oom(ctx);
    rc = dyn_roar_decode(&b->r, &src);
    if (rc == 0 && dyn_de_ok(r))
        return dyn_plain_wrap(ctx, JS_UNDEFINED, sdb_rb_class_id, b, sdb_rb_free);
    sdb_rb_free(b);
    return rc == -2 ? ds2_oom(ctx) : sdb_bad(ctx);
}

JSValue sdb_rb_wrap_roar(JSContext* ctx, dyn_roar_t* r)
{
    sdb_rb_w* w = (sdb_rb_w*)dyn_ds_calloc(1, sizeof(*w));
    if (!w) {
        dyn_roar_clear(r);
        return ds2_oom(ctx);
    }
    w->r = *r;
    memset(r, 0, sizeof(*r));
    return dyn_plain_wrap(ctx, JS_UNDEFINED, sdb_rb_class_id, w, sdb_rb_free);
}

#endif
