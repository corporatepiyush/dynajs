#include "structures-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_STRUCTURES)

static void ds2_mmheap_free(void* native)
{
    ds2_mmheap_w* w = (ds2_mmheap_w*)native;
    if (!w)
        return;
    dyn_mmheap_free(w->c, ds_cell_release, w->rt);
    dyn_ds_free(w);
}

JSClassID ds2_mmheap_class_id;

DS2_FINALIZER(ds2_mmheap)

static void ds2_mmheap_gc_mark(JSRuntime* rt, JSValueConst val,
    JS_MarkFunc* mark_func)
{
    ds2_mmheap_w* w = JS_GetOpaque(val, ds2_mmheap_class_id);
    ds_marker m = { rt, mark_func };
    if (w)
        dyn_mmheap_each(w->c, ds_cell_mark, &m);
}

const JSClassDef ds2_mmheap_class = {
    "MinMaxHeap",
    .finalizer = ds2_mmheap_finalizer,
    .gc_mark = ds2_mmheap_gc_mark,
};

JSValue ds2_mmheap_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    ds2_mmheap_w* w;
    uint32_t cap = 0;
    if (argc > 0 && ds_cap_opt(ctx, argv[0], DYN_DS_MAX_ITEMS, &cap) < 0)
        return JS_EXCEPTION;
    w = (ds2_mmheap_w*)dyn_ds_malloc(sizeof(*w));
    if (!w)
        return ds2_oom(ctx);
    w->rt = JS_GetRuntime(ctx);
    w->c = dyn_mmheap_new();
    if (!w->c) {
        dyn_ds_free(w);
        return ds2_oom(ctx);
    }
    if (cap && dyn_mmheap_reserve(w->c, cap) < 0) {
        dyn_mmheap_free(w->c, NULL, NULL);
        dyn_ds_free(w);
        return ds2_oom(ctx);
    }
    return dyn_plain_wrap(ctx, new_target, ds2_mmheap_class_id, w, ds2_mmheap_free);
}

static JSValue ds2_mmheap_push(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    ds2_mmheap_w* w;
    double pri;
    dyn_cell_t cell;

    if (JS_ToFloat64(ctx, &pri, argv[0]))
        return JS_EXCEPTION;
    if (isnan(pri))
        return JS_ThrowRangeError(ctx, "priority must not be NaN");
    w = (ds2_mmheap_w*)dyn_plain_get(ctx, this_val, ds2_mmheap_class_id);
    if (!w)
        return JS_EXCEPTION;
    cell = ds_val_cell(JS_DupValue(ctx, argc >= 2 ? argv[1] : argv[0]));
    if (dyn_mmheap_push(w->c, pri, &cell) < 0) {
        JS_FreeValue(ctx, ds_cell_val(&cell));
        return ds2_oom(ctx);
    }
    return JS_DupValue(ctx, this_val);
}

static JSValue ds2_mmheap_take(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    ds2_mmheap_w* w = (ds2_mmheap_w*)dyn_plain_get(ctx, this_val, ds2_mmheap_class_id);
    double pri;
    (void)argc;
    (void)argv;
    if (!w)
        return JS_EXCEPTION;
    if (magic < 2) {
        dyn_cell_t out;
        int ok = magic ? dyn_mmheap_pop_max(w->c, &pri, &out)
                       : dyn_mmheap_pop_min(w->c, &pri, &out);
        return ok ? ds_cell_val(&out) : JS_UNDEFINED;
    } else {
        const dyn_cell_t* v;
        int ok = magic == 3 ? dyn_mmheap_peek_max(w->c, &pri, &v)
                            : dyn_mmheap_peek_min(w->c, &pri, &v);
        return ok ? JS_DupValue(ctx, ds_cell_val(v)) : JS_UNDEFINED;
    }
}

static JSValue ds2_mmheap_size(JSContext* ctx, JSValueConst this_val)
{
    ds2_mmheap_w* w = (ds2_mmheap_w*)dyn_plain_get(ctx, this_val, ds2_mmheap_class_id);
    if (!w)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, (int64_t)dyn_mmheap_size(w->c));
}

static int ds2_mmheap_collect(JSContext* ctx, int argc, JSValueConst* argv, const char* what, double** pri, dyn_cell_t** cells, uint32_t* pn)
{
    uint32_t n, nv, i;
    int64_t bad;
    *cells = NULL;
    if (ds_f64_source(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, what, pri, &n))
        return -1;
    if ((bad = dyn_f64_find_nan(*pri, n)) >= 0) {
        dyn_ds_free(*pri);
        JS_ThrowRangeError(ctx, "%s: priority %u is NaN", what, (unsigned)bad);
        return -1;
    }
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        if (ds_cells_collect(ctx, argv[1], what, DYN_DS_MAX_ITEMS, cells, &nv) < 0) {
            dyn_ds_free(*pri);
            return -1;
        }
        if (nv != n) {
            ds_cells_free(ctx, *cells, nv);
            dyn_ds_free(*pri);
            JS_ThrowRangeError(ctx, "%s: %u priorities but %u values", what, (unsigned)n, (unsigned)nv);
            return -1;
        }
    } else {
        *cells = ds_cells_alloc(ctx, n);
        if (!*cells) {
            dyn_ds_free(*pri);
            return -1;
        }
        for (i = 0; i < n; i++)
            (*cells)[i] = ds_val_cell(JS_NewFloat64(ctx, (*pri)[i]));
    }
    *pn = n;
    return 0;
}

static JSValue ds2_mmheap_add(JSContext* ctx, dyn_mmheap_t* h, double* pri, dyn_cell_t* cells, uint32_t n)
{
    int rc = dyn_mmheap_push_many(h, pri, cells, n);
    dyn_ds_free(pri);
    if (rc < 0) {
        ds_cells_free(ctx, cells, n);
        return ds2_oom(ctx);
    }
    dyn_ds_free(cells);
    return JS_NewInt64(ctx, (int64_t)dyn_mmheap_size(h));
}

static JSValue ds2_mmheap_push_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    ds2_mmheap_w* w;
    double* pri;
    dyn_cell_t* cells;
    uint32_t n;
    if (ds2_mmheap_collect(ctx, argc, argv, "pushMany", &pri, &cells, &n) < 0)
        return JS_EXCEPTION;
    w = (ds2_mmheap_w*)dyn_plain_get(ctx, this_val, ds2_mmheap_class_id);
    if (!w) {
        ds_cells_free(ctx, cells, n);
        dyn_ds_free(pri);
        return JS_EXCEPTION;
    }
    return ds2_mmheap_add(ctx, w->c, pri, cells, n);
}

static JSValue ds2_mmheap_take_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    ds2_mmheap_w* w;
    dyn_cell_t* cells;
    uint32_t want, n;
    if (ds_count_arg(ctx, argc, argv, 0, "count", &want) < 0)
        return JS_EXCEPTION;
    w = (ds2_mmheap_w*)dyn_plain_get(ctx, this_val, ds2_mmheap_class_id);
    if (!w)
        return JS_EXCEPTION;
    n = dyn_mmheap_size(w->c);
    cells = ds_cells_alloc(ctx, want < n ? want : n);
    if (!cells)
        return JS_EXCEPTION;
    return ds_cells_take(ctx, cells, dyn_mmheap_pop_many(w->c, want, magic, cells, NULL), 0);
}

static JSValue ds2_mmheap_drain_into(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    ds2_mmheap_w* w;
    ds_tdest t;
    (void)argc;
    if (ds_tdest_open(ctx, argv[0], magic ? "drainMaxInto" : "drainMinInto", 0, &t) < 0)
        return JS_EXCEPTION;
    w = (ds2_mmheap_w*)dyn_plain_get(ctx, this_val, ds2_mmheap_class_id);
    if (!w)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, (int64_t)dyn_mmheap_drain_typed(w->c, &t, magic, ds_cell_release, w->rt));
}

static JSValue ds2_mmheap_peek_pri(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    ds2_mmheap_w* w = (ds2_mmheap_w*)dyn_plain_get(ctx, this_val, ds2_mmheap_class_id);
    const dyn_cell_t* v;
    double pri;
    (void)argc;
    (void)argv;
    if (!w)
        return JS_EXCEPTION;
    if (!(magic ? dyn_mmheap_peek_max(w->c, &pri, &v) : dyn_mmheap_peek_min(w->c, &pri, &v)))
        return JS_UNDEFINED;
    return JS_NewFloat64(ctx, pri);
}

static JSValue ds2_mmheap_snapshot(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    ds2_mmheap_w* w = (ds2_mmheap_w*)dyn_plain_get(ctx, this_val, ds2_mmheap_class_id);
    dyn_cell_t* cells;
    double* pri = NULL;
    int64_t n;
    uint32_t i;
    int rev = magic == 2 && argc > 0 && JS_ToBool(ctx, argv[0]);
    if (!w)
        return JS_EXCEPTION;
    cells = ds_cells_alloc(ctx, dyn_mmheap_size(w->c));
    if (cells && magic == 1 && !(pri = (double*)dyn_ds_malloc(sizeof(double) * ((size_t)dyn_mmheap_size(w->c) + 1)))) {
        dyn_ds_free(cells);
        return ds2_oom(ctx);
    }
    if (!cells)
        return JS_EXCEPTION;
    n = dyn_mmheap_copy(w->c, magic == 2, rev, cells, pri, ds_cell_dup, w->rt);
    if (n < 0) {
        dyn_ds_free(cells);
        dyn_ds_free(pri);
        return ds2_oom(ctx);
    }
    for (i = 0; pri && i < (uint32_t)n; i++) {
        JSValue pair = sdb_pair(ctx, JS_NewFloat64(ctx, pri[i]), ds_cell_val(&cells[i]));
        if (JS_IsException(pair)) {
            dyn_cells_release(cells + i + 1, (uint32_t)n - i - 1, ds_cell_release, w->rt);
            ds_cells_free(ctx, cells, i);
            dyn_ds_free(pri);
            return JS_EXCEPTION;
        }
        cells[i] = ds_val_cell(pair);
    }
    dyn_ds_free(pri);
    return ds_cells_take(ctx, cells, (uint32_t)n, magic != 2);
}

static JSValue ds2_mmheap_misc(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    ds2_mmheap_w* w = (ds2_mmheap_w*)dyn_plain_get(ctx, this_val, ds2_mmheap_class_id);
    (void)argc;
    (void)argv;
    if (!w)
        return JS_EXCEPTION;
    if (magic == 0) {
        dyn_mmheap_clear(w->c, ds_cell_release, w->rt);
        return JS_UNDEFINED;
    }
    dyn_mmheap_shrink(w->c);
    return JS_DupValue(ctx, this_val);
}

static JSValue ds2_mmheap_clone(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    ds2_mmheap_w *w, *c;
    JSValue obj;
    (void)argc;
    (void)argv;
    w = (ds2_mmheap_w*)dyn_plain_get(ctx, this_val, ds2_mmheap_class_id);
    if (!w)
        return JS_EXCEPTION;
    obj = ds2_mmheap_ctor(ctx, JS_UNDEFINED, 0, NULL);
    if (JS_IsException(obj))
        return obj;
    c = (ds2_mmheap_w*)JS_GetOpaque(obj, ds2_mmheap_class_id);
    if (dyn_mmheap_clone(c->c, w->c, ds_cell_dup, w->rt) < 0) {
        JS_FreeValue(ctx, obj);
        return ds2_oom(ctx);
    }
    return obj;
}

static JSValue ds2_mmheap_equals(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    ds2_mmheap_w *w, *o;
    int r;
    (void)argc;
    w = (ds2_mmheap_w*)dyn_plain_get(ctx, this_val, ds2_mmheap_class_id);
    if (!w)
        return JS_EXCEPTION;
    if (!ds_same_class(ctx, argv[0], ds2_mmheap_class_id, (void**)&o))
        return JS_FALSE;
    r = dyn_mmheap_equal(w->c, o->c, ds_cell_same, ctx);
    return r < 0 ? ds2_oom(ctx) : JS_NewBool(ctx, r);
}

static JSValue ds2_mmheap_bytes(JSContext* ctx, JSValueConst this_val)
{
    ds2_mmheap_w* w = (ds2_mmheap_w*)dyn_plain_get(ctx, this_val, ds2_mmheap_class_id);
    if (!w)
        return JS_EXCEPTION;
    return ds_bytes_js(ctx, sizeof(*w) + dyn_mmheap_bytes(w->c));
}

JSValue ds2_mmheap_from(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    double* pri;
    dyn_cell_t* cells;
    uint32_t n;
    JSValue obj, r;
    (void)this_val;
    if (ds2_mmheap_collect(ctx, argc, argv, "MinMaxHeap.from", &pri, &cells, &n) < 0)
        return JS_EXCEPTION;
    obj = ds2_mmheap_ctor(ctx, JS_UNDEFINED, 0, NULL);
    if (JS_IsException(obj)) {
        ds_cells_free(ctx, cells, n);
        dyn_ds_free(pri);
        return obj;
    }
    r = ds2_mmheap_add(ctx, ((ds2_mmheap_w*)JS_GetOpaque(obj, ds2_mmheap_class_id))->c, pri, cells, n);
    if (JS_IsException(r)) {
        JS_FreeValue(ctx, obj);
        return r;
    }
    return obj;
}

const JSCFunctionListEntry ds2_mmheap_proto[] = {
    JS_CFUNC_DEF("push", 1, ds2_mmheap_push),
    JS_CFUNC_MAGIC_DEF("popMin", 0, ds2_mmheap_take, 0),
    JS_CFUNC_MAGIC_DEF("popMax", 0, ds2_mmheap_take, 1),
    JS_CFUNC_MAGIC_DEF("peekMin", 0, ds2_mmheap_take, 2),
    JS_CFUNC_MAGIC_DEF("peekMax", 0, ds2_mmheap_take, 3),
    JS_CGETSET_DEF("size", ds2_mmheap_size, NULL),
    JS_CGETSET_DEF("bytes", ds2_mmheap_bytes, NULL),
    JS_CFUNC_DEF("pushMany", 2, ds2_mmheap_push_many),
    JS_CFUNC_MAGIC_DEF("popMinMany", 1, ds2_mmheap_take_many, 0),
    JS_CFUNC_MAGIC_DEF("popMaxMany", 1, ds2_mmheap_take_many, 1),
    JS_CFUNC_MAGIC_DEF("drainMinInto", 1, ds2_mmheap_drain_into, 0),
    JS_CFUNC_MAGIC_DEF("drainMaxInto", 1, ds2_mmheap_drain_into, 1),
    JS_CFUNC_MAGIC_DEF("peekMinPriority", 0, ds2_mmheap_peek_pri, 0),
    JS_CFUNC_MAGIC_DEF("peekMaxPriority", 0, ds2_mmheap_peek_pri, 1),
    JS_CFUNC_MAGIC_DEF("values", 0, ds2_mmheap_snapshot, 0),
    JS_CFUNC_MAGIC_DEF("[Symbol.iterator]", 0, ds2_mmheap_snapshot, 0),
    JS_CFUNC_MAGIC_DEF("entries", 0, ds2_mmheap_snapshot, 1),
    JS_CFUNC_MAGIC_DEF("toSortedArray", 0, ds2_mmheap_snapshot, 2),
    JS_CFUNC_MAGIC_DEF("clear", 0, ds2_mmheap_misc, 0),
    JS_CFUNC_MAGIC_DEF("shrinkToFit", 0, ds2_mmheap_misc, 1),
    JS_CFUNC_DEF("clone", 0, ds2_mmheap_clone),
    JS_CFUNC_DEF("equals", 1, ds2_mmheap_equals),
};
static const dyn_cell_t* ds2_mmheap_cell(void* native, uint32_t i)
{
    return dyn_mmheap_cell_at((dyn_mmheap_t*)native, i);
}

int ds2_mmheap_write(JSContext* ctx, dyn_ser_t* w, JSValueConst obj)
{
    ds2_mmheap_w* o = (ds2_mmheap_w*)JS_GetOpaque(obj, ds2_mmheap_class_id);
    uint32_t n = dyn_mmheap_size(o->c);
    double* b;
    int rc;
    if (dyn_ser_u32(w, DS_NUM_EXT) < 0)
        return -1;
    b = (double*)dyn_ds_malloc(sizeof(*b) * ((size_t)n + 1));
    if (!b)
        return -1;
    dyn_mmheap_copy(o->c, 0, 0, NULL, b, NULL, NULL);
    rc = dyn_num_write(w, b, n);
    dyn_ds_free(b);
    if (rc < 0)
        return -1;
    return ds2_write_cells(ctx, w, o->c, n, ds2_mmheap_cell);
}

JSValue ds2_mmheap_read(JSContext* ctx, dyn_de_t* r, JSValueConst opts)
{
    dyn_mmheap_t* h;
    dyn_cell_t* cells;
    uint32_t n, i;
    JSValue vals;
    double* pri;
    (void)opts;

    {
        uint32_t e, first = dyn_de_u32(r);
        if (!dyn_de_ok(r))
            return dyn_codec_throw(ctx, DYN_DE_TRUNCATED);
        pri = dyn_num_read_pairs(r, first, 1, &n, &e);
        if (!pri)
            return dyn_codec_throw(ctx, DYN_DE_TRUNCATED);
    }
    vals = ds2_read_cells(ctx, r, n);
    if (JS_IsException(vals)) {
        dyn_ds_free(pri);
        return vals;
    }
    h = dyn_mmheap_new();
    cells = h ? ds_cells_alloc(ctx, n) : NULL;
    if (!cells) {
        dyn_mmheap_free(h, NULL, NULL);
        JS_FreeValue(ctx, vals);
        dyn_ds_free(pri);
        return h ? JS_EXCEPTION : ds2_oom(ctx);
    }
    for (i = 0; i < n; i++) {
        JSValue v = JS_GetPropertyUint32(ctx, vals, i);
        if (JS_IsException(v)) {
            ds_cells_free(ctx, cells, i);
            dyn_mmheap_free(h, NULL, NULL);
            JS_FreeValue(ctx, vals);
            dyn_ds_free(pri);
            return JS_EXCEPTION;
        }
        cells[i] = ds_val_cell(v);
    }
    JS_FreeValue(ctx, vals);
    if (dyn_mmheap_push_many(h, pri, cells, n) < 0) {
        ds_cells_free(ctx, cells, n);
        dyn_mmheap_free(h, NULL, NULL);
        dyn_ds_free(pri);
        return ds2_oom(ctx);
    }
    dyn_ds_free(cells);
    dyn_ds_free(pri);
    DS2_WRAP(ds2_mmheap, dyn_mmheap_free(h, ds_cell_release, JS_GetRuntime(ctx)),
        h);
}

#endif
