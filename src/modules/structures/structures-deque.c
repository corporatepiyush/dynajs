#include "structures-internal.h"
#include "core/ds/ds-deque.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_STRUCTURES)

typedef dyn_deque_t dsw_deque_t;

static void dsw_deque_free(void* native)
{
    dsw_deque_t* d = (dsw_deque_t*)native;
    if (!d)
        return;
    dyn_deque_free(d);
    dyn_ds_free(d);
}

JSClassID dsw_deque_class_id;

DYN_FINALIZER(dsw_deque)

static void dsw_deque_gc_mark(JSRuntime* rt, JSValueConst val,
    JS_MarkFunc* mark_func)
{
    dsw_deque_t* d = JS_GetOpaque(val, dsw_deque_class_id);
    ds_marker m = { rt, mark_func };
    if (d)
        dyn_deque_each(d, ds_cell_mark, &m);
}

const JSClassDef dsw_deque_class = {
    "Deque",
    .finalizer = dsw_deque_finalizer,
    .gc_mark = dsw_deque_gc_mark,
};

JSValue dsw_deque_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    dsw_deque_t* d;
    uint32_t cap = 0;
    if (argc > 0 && ds_cap_opt(ctx, argv[0], DYN_DS_MAX_ITEMS, &cap) < 0)
        return JS_EXCEPTION;
    d = (dsw_deque_t*)dyn_ds_malloc(sizeof(*d));
    if (!d)
        return JS_ThrowOutOfMemory(ctx);
    dyn_deque_init(d, ds_cell_release, JS_GetRuntime(ctx));
    if (cap && dyn_deque_reserve(d, cap) < 0) {
        dyn_ds_free(d);
        return JS_ThrowOutOfMemory(ctx);
    }
    return dyn_plain_wrap(ctx, new_target, dsw_deque_class_id, d, dsw_deque_free);
}

static JSValue dsw_deque_push(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int front)
{
    dsw_deque_t* d;
    dyn_cell_t c;
    (void)argc;
    d = (dsw_deque_t*)dyn_plain_get(ctx, this_val, dsw_deque_class_id);
    if (!d)
        return JS_EXCEPTION;
    c = ds_val_cell(argv[0]);
    if ((front ? dyn_deque_push_front(d, &c) : dyn_deque_push_back(d, &c)) < 0)
        return JS_ThrowOutOfMemory(ctx);
    JS_DupValue(ctx, argv[0]);
    return JS_NewInt64(ctx, (int64_t)d->count);
}

static JSValue dsw_deque_pop(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int front)
{
    dsw_deque_t* d;
    dyn_cell_t c;
    (void)argc;
    (void)argv;
    d = (dsw_deque_t*)dyn_plain_get(ctx, this_val, dsw_deque_class_id);
    if (!d)
        return JS_EXCEPTION;
    if ((front ? dyn_deque_pop_front(d, &c) : dyn_deque_pop_back(d, &c)) < 0)
        return JS_UNDEFINED;
    return ds_cell_val(&c);
}

static JSValue dsw_deque_peek(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int front)
{
    dsw_deque_t* d;
    (void)argc;
    (void)argv;
    d = (dsw_deque_t*)dyn_plain_get(ctx, this_val, dsw_deque_class_id);
    if (!d)
        return JS_EXCEPTION;
    if (d->count == 0)
        return JS_UNDEFINED;
    return JS_DupValue(ctx, ds_cell_val(dyn_deque_at(d, front ? 0 : d->count - 1)));
}

static JSValue dsw_deque_get(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_deque_t* d;
    uint32_t i;
    (void)argc;
    if (dyn_idx_arg(ctx, argv[0], &i))
        return JS_EXCEPTION;
    d = (dsw_deque_t*)dyn_plain_get(ctx, this_val, dsw_deque_class_id);
    if (!d)
        return JS_EXCEPTION;
    if (i >= d->count)
        return JS_UNDEFINED;
    return JS_DupValue(ctx, ds_cell_val(dyn_deque_at(d, i)));
}

static JSValue dsw_deque_length(JSContext* ctx, JSValueConst this_val)
{
    dsw_deque_t* d = (dsw_deque_t*)dyn_plain_get(ctx, this_val, dsw_deque_class_id);
    if (!d)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, (int64_t)d->count);
}

static JSValue dsw_deque_copy_out(JSContext* ctx, JSValueConst this_val,
    uint32_t start, uint32_t want, int reverse, int as_iter)
{
    dsw_deque_t* d = (dsw_deque_t*)dyn_plain_get(ctx, this_val, dsw_deque_class_id);
    dyn_cell_t* cells;
    if (!d)
        return JS_EXCEPTION;
    cells = ds_cells_alloc(ctx, d->count);
    if (!cells)
        return JS_EXCEPTION;
    return ds_cells_take(ctx, cells, dyn_deque_copy(d, start, want, reverse, cells, ds_cell_dup, JS_GetRuntime(ctx)), as_iter);
}

static JSValue dsw_deque_snapshot(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    (void)argc;
    (void)argv;
    return dsw_deque_copy_out(ctx, this_val, 0, UINT32_MAX, magic & 1, !(magic & 2));
}

static JSValue dsw_deque_push_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int front)
{
    dsw_deque_t* d;
    dyn_cell_t* cells;
    uint32_t n;
    (void)argc;
    if (ds_cells_collect(ctx, argv[0], front ? "pushFrontMany" : "pushBackMany", DYN_DS_MAX_ITEMS, &cells, &n) < 0)
        return JS_EXCEPTION;
    d = (dsw_deque_t*)dyn_plain_get(ctx, this_val, dsw_deque_class_id);
    if (!d || dyn_deque_push_many(d, cells, n, front) < 0) {
        ds_cells_free(ctx, cells, n);
        return d ? JS_ThrowOutOfMemory(ctx) : JS_EXCEPTION;
    }
    dyn_ds_free(cells);
    return JS_NewInt64(ctx, (int64_t)d->count);
}

static JSValue dsw_deque_take_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int front)
{
    dsw_deque_t* d;
    dyn_cell_t* cells;
    uint32_t want;
    if (ds_count_arg(ctx, argc, argv, 0, "count", &want) < 0)
        return JS_EXCEPTION;
    d = (dsw_deque_t*)dyn_plain_get(ctx, this_val, dsw_deque_class_id);
    if (!d)
        return JS_EXCEPTION;
    cells = ds_cells_alloc(ctx, want < d->count ? want : d->count);
    if (!cells)
        return JS_EXCEPTION;
    return ds_cells_take(ctx, cells, dyn_deque_take(d, want, front, cells), 0);
}

static JSValue dsw_deque_peek_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    uint32_t start = 0, want;
    if (ds_count_arg(ctx, argc, argv, 0, "start", &start) < 0 || ds_count_arg(ctx, argc, argv, 1, "count", &want) < 0)
        return JS_EXCEPTION;
    if (argc < 1 || JS_IsUndefined(argv[0]))
        start = 0;
    return dsw_deque_copy_out(ctx, this_val, start, want, 0, 0);
}

static JSValue dsw_deque_rotate(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_deque_t* d;
    int64_t k = 1;
    if (argc > 0 && !JS_IsUndefined(argv[0]) && ds_int_arg(ctx, argv[0], &k) < 0)
        return JS_EXCEPTION;
    d = (dsw_deque_t*)dyn_plain_get(ctx, this_val, dsw_deque_class_id);
    if (!d)
        return JS_EXCEPTION;
    dyn_deque_rotate(d, k);
    return JS_DupValue(ctx, this_val);
}

static JSValue dsw_deque_drain_into(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_deque_t* d;
    ds_tdest t;
    uint32_t bad = 0;
    int64_t n;
    (void)argc;
    if (ds_tdest_open(ctx, argv[0], "drainInto", 0, &t) < 0)
        return JS_EXCEPTION;
    d = (dsw_deque_t*)dyn_plain_get(ctx, this_val, dsw_deque_class_id);
    if (!d)
        return JS_EXCEPTION;
    n = dyn_deque_drain_typed(d, &t, ds_cell_num, NULL, &bad);
    if (n < 0)
        return JS_ThrowTypeError(ctx, "drainInto: element %u is not a number", (unsigned)bad);
    return JS_NewInt64(ctx, n);
}

static JSValue dsw_deque_misc(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    dsw_deque_t* d = (dsw_deque_t*)dyn_plain_get(ctx, this_val, dsw_deque_class_id);
    (void)argc;
    (void)argv;
    if (!d)
        return JS_EXCEPTION;
    if (magic == 0) {
        dyn_deque_clear(d);
        dyn_deque_trim(d);
        return JS_UNDEFINED;
    }
    dyn_deque_shrink_to_fit(d);
    return JS_DupValue(ctx, this_val);
}

static JSValue dsw_deque_build(JSContext* ctx, JSValueConst obj, JSValueConst src)
{
    JSValue r;
    JSValueConst a[1];
    if (JS_IsException(obj))
        return obj;
    a[0] = src;
    r = dsw_deque_push_many(ctx, obj, 1, a, 0);
    if (JS_IsException(r)) {
        JS_FreeValue(ctx, obj);
        return r;
    }
    JS_FreeValue(ctx, r);
    return obj;
}

static JSValue dsw_deque_clone(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_deque_t *d, *c;
    JSValue obj;
    (void)argc;
    (void)argv;
    d = (dsw_deque_t*)dyn_plain_get(ctx, this_val, dsw_deque_class_id);
    if (!d)
        return JS_EXCEPTION;
    obj = dsw_deque_ctor(ctx, JS_UNDEFINED, 0, NULL);
    if (JS_IsException(obj))
        return obj;
    c = (dsw_deque_t*)JS_GetOpaque(obj, dsw_deque_class_id);
    if (dyn_deque_clone(c, d, ds_cell_dup, JS_GetRuntime(ctx)) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_ThrowOutOfMemory(ctx);
    }
    return obj;
}

static JSValue dsw_deque_equals(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_deque_t *d, *o;
    (void)argc;
    d = (dsw_deque_t*)dyn_plain_get(ctx, this_val, dsw_deque_class_id);
    if (!d)
        return JS_EXCEPTION;
    if (!ds_same_class(ctx, argv[0], dsw_deque_class_id, (void**)&o))
        return JS_FALSE;
    return JS_NewBool(ctx, dyn_deque_equal(d, o, ds_cell_same, ctx) == 1);
}

static JSValue dsw_deque_bytes(JSContext* ctx, JSValueConst this_val)
{
    dsw_deque_t* d = (dsw_deque_t*)dyn_plain_get(ctx, this_val, dsw_deque_class_id);
    if (!d)
        return JS_EXCEPTION;
    return ds_bytes_js(ctx, sizeof(*d) + dyn_deque_bytes(d));
}

JSValue dsw_deque_from(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    (void)this_val;
    return dsw_deque_build(ctx, dsw_deque_ctor(ctx, JS_UNDEFINED, argc > 1 ? 1 : 0, argv + 1), argc > 0 ? argv[0] : JS_UNDEFINED);
}

const JSCFunctionListEntry dsw_deque_proto[] = {
    JS_CFUNC_MAGIC_DEF("pushBack", 1, dsw_deque_push, 0),
    JS_CFUNC_MAGIC_DEF("pushFront", 1, dsw_deque_push, 1),
    JS_CFUNC_MAGIC_DEF("popFront", 0, dsw_deque_pop, 1),
    JS_CFUNC_MAGIC_DEF("popBack", 0, dsw_deque_pop, 0),
    JS_CFUNC_MAGIC_DEF("peekFront", 0, dsw_deque_peek, 1),
    JS_CFUNC_MAGIC_DEF("peekBack", 0, dsw_deque_peek, 0),
    JS_CFUNC_DEF("get", 1, dsw_deque_get),
    JS_CFUNC_MAGIC_DEF("toArray", 0, dsw_deque_snapshot, 2),
    JS_CFUNC_MAGIC_DEF("[Symbol.iterator]", 0, dsw_deque_snapshot, 0),
    JS_CFUNC_MAGIC_DEF("values", 0, dsw_deque_snapshot, 0),
    JS_CFUNC_MAGIC_DEF("rvalues", 0, dsw_deque_snapshot, 1),
    JS_CGETSET_DEF("length", dsw_deque_length, NULL),
    JS_CGETSET_DEF("size", dsw_deque_length, NULL),
    JS_CGETSET_DEF("bytes", dsw_deque_bytes, NULL),
    JS_CFUNC_MAGIC_DEF("pushBackMany", 1, dsw_deque_push_many, 0),
    JS_CFUNC_MAGIC_DEF("pushFrontMany", 1, dsw_deque_push_many, 1),
    JS_CFUNC_MAGIC_DEF("shiftMany", 1, dsw_deque_take_many, 1),
    JS_CFUNC_MAGIC_DEF("popMany", 1, dsw_deque_take_many, 0),
    JS_CFUNC_DEF("peekMany", 2, dsw_deque_peek_many),
    JS_CFUNC_DEF("rotate", 1, dsw_deque_rotate),
    JS_CFUNC_DEF("drainInto", 1, dsw_deque_drain_into),
    JS_CFUNC_MAGIC_DEF("clear", 0, dsw_deque_misc, 0),
    JS_CFUNC_MAGIC_DEF("shrinkToFit", 0, dsw_deque_misc, 1),
    JS_CFUNC_DEF("clone", 0, dsw_deque_clone),
    JS_CFUNC_DEF("equals", 1, dsw_deque_equals),
};
static JSValue dsw_deque_val_at(void* native, uint32_t i)
{
    dsw_deque_t* d = (dsw_deque_t*)native;
    return ds_cell_val(dyn_deque_at(d, i));
}

int dsw_deque_write(JSContext* ctx, dyn_ser_t* w, JSValueConst obj)
{
    dsw_deque_t* d = JS_GetOpaque(obj, dsw_deque_class_id);
    if (!d || dyn_ser_u32(w, d->count) < 0)
        return -1;
    return dyn_ds_write_values(ctx, w, d, d->count, dsw_deque_val_at);
}

JSValue dsw_deque_read(JSContext* ctx, dyn_de_t* r, JSValueConst opts)
{
    (void)opts;
    return dyn_ds_read_pushed(ctx, r, dsw_deque_class_id, "pushBack", 0,
        JS_UNDEFINED);
}

#endif
