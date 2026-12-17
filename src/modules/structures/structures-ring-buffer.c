#include "structures-internal.h"
#include "core/ds/ds-circular-buffer.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_STRUCTURES)

typedef dyn_circbuf_t dsw_ringbuf_t;

static void dsw_ringbuf_free(void* native)
{
    dsw_ringbuf_t* r = (dsw_ringbuf_t*)native;
    if (!r)
        return;
    dyn_circbuf_free(r);
    dyn_ds_free(r);
}

JSClassID dsw_ringbuf_class_id;

DYN_FINALIZER(dsw_ringbuf)

static void dsw_ringbuf_gc_mark(JSRuntime* rt, JSValueConst val,
    JS_MarkFunc* mark_func)
{
    dsw_ringbuf_t* r = JS_GetOpaque(val, dsw_ringbuf_class_id);
    ds_marker m = { rt, mark_func };
    if (r)
        dyn_circbuf_each(r, ds_cell_mark, &m);
}

const JSClassDef dsw_ringbuf_class = {
    "RingBuffer",
    .finalizer = dsw_ringbuf_finalizer,
    .gc_mark = dsw_ringbuf_gc_mark,
};

JSValue dsw_ringbuf_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    dsw_ringbuf_t* r;
    uint32_t cap;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "capacity required");
    if (dyn_size_arg(ctx, argv[0], DYN_MAX_CAPACITY, &cap))
        return JS_EXCEPTION;
    if (cap == 0)
        return JS_ThrowRangeError(ctx, "capacity must be > 0");
    r = (dsw_ringbuf_t*)dyn_ds_malloc(sizeof(*r));
    if (!r)
        return JS_ThrowOutOfMemory(ctx);
    if (dyn_circbuf_init(r, cap, ds_cell_release, JS_GetRuntime(ctx)) < 0) {
        dyn_ds_free(r);
        return JS_ThrowOutOfMemory(ctx);
    }
    return dyn_plain_wrap(ctx, new_target, dsw_ringbuf_class_id, r, dsw_ringbuf_free);
}

static JSValue dsw_ringbuf_push(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_ringbuf_t* r;
    (void)argc;
    r = (dsw_ringbuf_t*)dyn_plain_get(ctx, this_val, dsw_ringbuf_class_id);
    if (!r)
        return JS_EXCEPTION;
    {
        dyn_cell_t c = ds_val_cell(JS_DupValue(ctx, argv[0])), old;
        if (dyn_circbuf_push(r, &c, &old))
            JS_FreeValue(ctx, ds_cell_val(&old));
    }
    return JS_NewInt64(ctx, (int64_t)r->count);
}

static JSValue dsw_ringbuf_get(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_ringbuf_t* r;
    uint32_t i;
    (void)argc;
    if (dyn_idx_arg(ctx, argv[0], &i))
        return JS_EXCEPTION;
    r = (dsw_ringbuf_t*)dyn_plain_get(ctx, this_val, dsw_ringbuf_class_id);
    if (!r)
        return JS_EXCEPTION;
    if (i >= r->count)
        return JS_UNDEFINED;
    return JS_DupValue(ctx, ds_cell_val(dyn_circbuf_at(r, i)));
}

static JSValue dsw_ringbuf_copy_out(JSContext* ctx, JSValueConst this_val,
    uint32_t start, uint32_t want, int reverse, int as_iter)
{
    dsw_ringbuf_t* r = (dsw_ringbuf_t*)dyn_plain_get(ctx, this_val, dsw_ringbuf_class_id);
    dyn_cell_t* cells;
    if (!r)
        return JS_EXCEPTION;
    cells = ds_cells_alloc(ctx, r->count);
    if (!cells)
        return JS_EXCEPTION;
    return ds_cells_take(ctx, cells, dyn_circbuf_copy(r, start, want, reverse, cells, ds_cell_dup, JS_GetRuntime(ctx)), as_iter);
}

static JSValue dsw_ringbuf_to_array(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return dsw_ringbuf_copy_out(ctx, this_val, 0, UINT32_MAX, 0, 0);
}

static JSValue dsw_ringbuf_length(JSContext* ctx, JSValueConst this_val)
{
    dsw_ringbuf_t* r = (dsw_ringbuf_t*)dyn_plain_get(ctx, this_val, dsw_ringbuf_class_id);
    if (!r)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, (int64_t)r->count);
}

static JSValue dsw_ringbuf_capacity(JSContext* ctx, JSValueConst this_val)
{
    dsw_ringbuf_t* r = (dsw_ringbuf_t*)dyn_plain_get(ctx, this_val, dsw_ringbuf_class_id);
    if (!r)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, (int64_t)r->cap);
}

static JSValue dsw_ringbuf_full(JSContext* ctx, JSValueConst this_val)
{
    dsw_ringbuf_t* r = (dsw_ringbuf_t*)dyn_plain_get(ctx, this_val, dsw_ringbuf_class_id);
    if (!r)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, r->count == r->cap);
}

static JSValue dsw_ringbuf_push_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_ringbuf_t* r;
    dyn_cell_t* cells;
    uint32_t n;
    (void)argc;
    if (ds_cells_collect(ctx, argv[0], "pushMany", DYN_DS_MAX_ITEMS, &cells, &n) < 0)
        return JS_EXCEPTION;
    r = (dsw_ringbuf_t*)dyn_plain_get(ctx, this_val, dsw_ringbuf_class_id);
    if (!r) {
        ds_cells_free(ctx, cells, n);
        return JS_EXCEPTION;
    }
    dyn_circbuf_push_many(r, cells, n);
    dyn_ds_free(cells);
    return JS_NewInt64(ctx, (int64_t)r->count);
}

static JSValue dsw_ringbuf_take(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    dsw_ringbuf_t* r;
    dyn_cell_t* cells;
    uint32_t want = 1;
    dyn_cell_t c;
    if ((magic & 2) && ds_count_arg(ctx, argc, argv, 0, "count", &want) < 0)
        return JS_EXCEPTION;
    r = (dsw_ringbuf_t*)dyn_plain_get(ctx, this_val, dsw_ringbuf_class_id);
    if (!r)
        return JS_EXCEPTION;
    if (!(magic & 2)) {
        if (!((magic & 1) ? dyn_circbuf_shift(r, &c) : dyn_circbuf_pop(r, &c)))
            return JS_UNDEFINED;
        return ds_cell_val(&c);
    }
    cells = ds_cells_alloc(ctx, want < r->count ? want : r->count);
    if (!cells)
        return JS_EXCEPTION;
    return ds_cells_take(ctx, cells, dyn_circbuf_take(r, want, magic & 1, cells), 0);
}

static JSValue dsw_ringbuf_peek_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    uint32_t start = 0, want;
    if (ds_count_arg(ctx, argc, argv, 0, "start", &start) < 0 || ds_count_arg(ctx, argc, argv, 1, "count", &want) < 0)
        return JS_EXCEPTION;
    if (argc < 1 || JS_IsUndefined(argv[0]))
        start = 0;
    return dsw_ringbuf_copy_out(ctx, this_val, start, want, 0, 0);
}

static JSValue dsw_ringbuf_rotate(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_ringbuf_t* r;
    int64_t k = 1;
    if (argc > 0 && !JS_IsUndefined(argv[0]) && ds_int_arg(ctx, argv[0], &k) < 0)
        return JS_EXCEPTION;
    r = (dsw_ringbuf_t*)dyn_plain_get(ctx, this_val, dsw_ringbuf_class_id);
    if (!r)
        return JS_EXCEPTION;
    dyn_circbuf_rotate(r, k);
    return JS_DupValue(ctx, this_val);
}

static JSValue dsw_ringbuf_drain_into(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_ringbuf_t* r;
    ds_tdest t;
    uint32_t bad = 0;
    int64_t n;
    (void)argc;
    if (ds_tdest_open(ctx, argv[0], "drainInto", 0, &t) < 0)
        return JS_EXCEPTION;
    r = (dsw_ringbuf_t*)dyn_plain_get(ctx, this_val, dsw_ringbuf_class_id);
    if (!r)
        return JS_EXCEPTION;
    n = dyn_circbuf_drain_typed(r, &t, ds_cell_num, NULL, &bad);
    if (n < 0)
        return JS_ThrowTypeError(ctx, "drainInto: element %u is not a number", (unsigned)bad);
    return JS_NewInt64(ctx, n);
}

static JSValue dsw_ringbuf_misc(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    dsw_ringbuf_t* r = (dsw_ringbuf_t*)dyn_plain_get(ctx, this_val, dsw_ringbuf_class_id);
    (void)argc;
    (void)argv;
    if (!r)
        return JS_EXCEPTION;
    if (magic == 0) {
        dyn_circbuf_clear(r);
        return JS_UNDEFINED;
    }
    return JS_DupValue(ctx, this_val);
}

static JSValue dsw_ringbuf_snapshot(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    (void)argc;
    (void)argv;
    return dsw_ringbuf_copy_out(ctx, this_val, 0, UINT32_MAX, magic, 1);
}

static JSValue dsw_ringbuf_clone(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_ringbuf_t *r, *c;
    JSValue obj, cap;
    (void)argc;
    (void)argv;
    r = (dsw_ringbuf_t*)dyn_plain_get(ctx, this_val, dsw_ringbuf_class_id);
    if (!r)
        return JS_EXCEPTION;
    cap = JS_NewInt64(ctx, (int64_t)r->cap);
    obj = dsw_ringbuf_ctor(ctx, JS_UNDEFINED, 1, (JSValueConst*)&cap);
    if (JS_IsException(obj))
        return obj;
    c = (dsw_ringbuf_t*)JS_GetOpaque(obj, dsw_ringbuf_class_id);
    if (dyn_circbuf_clone(c, r, ds_cell_dup, JS_GetRuntime(ctx)) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_ThrowOutOfMemory(ctx);
    }
    return obj;
}

static JSValue dsw_ringbuf_equals(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_ringbuf_t *r, *o;
    (void)argc;
    r = (dsw_ringbuf_t*)dyn_plain_get(ctx, this_val, dsw_ringbuf_class_id);
    if (!r)
        return JS_EXCEPTION;
    if (!ds_same_class(ctx, argv[0], dsw_ringbuf_class_id, (void**)&o))
        return JS_FALSE;
    return JS_NewBool(ctx, dyn_circbuf_equal(r, o, ds_cell_same, ctx) == 1);
}

static JSValue dsw_ringbuf_bytes(JSContext* ctx, JSValueConst this_val)
{
    dsw_ringbuf_t* r = (dsw_ringbuf_t*)dyn_plain_get(ctx, this_val, dsw_ringbuf_class_id);
    if (!r)
        return JS_EXCEPTION;
    return ds_bytes_js(ctx, sizeof(*r) + dyn_circbuf_bytes(r));
}

JSValue dsw_ringbuf_from(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_cell_t* cells;
    uint32_t n, cap = 0;
    JSValue obj, capv;
    (void)this_val;
    if (ds_cells_collect(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "RingBuffer.from", DYN_DS_MAX_ITEMS, &cells, &n) < 0)
        return JS_EXCEPTION;
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        if (dyn_size_arg(ctx, argv[1], DYN_MAX_CAPACITY, &cap)) {
            ds_cells_free(ctx, cells, n);
            return JS_EXCEPTION;
        }
    } else {
        cap = n ? n : 1;
        if (cap > DYN_MAX_CAPACITY)
            cap = DYN_MAX_CAPACITY;
    }
    capv = JS_NewInt64(ctx, (int64_t)cap);
    obj = dsw_ringbuf_ctor(ctx, JS_UNDEFINED, 1, (JSValueConst*)&capv);
    if (JS_IsException(obj)) {
        ds_cells_free(ctx, cells, n);
        return obj;
    }
    dyn_circbuf_push_many((dsw_ringbuf_t*)JS_GetOpaque(obj, dsw_ringbuf_class_id), cells, n);
    dyn_ds_free(cells);
    return obj;
}

const JSCFunctionListEntry dsw_ringbuf_proto[] = {
    JS_CFUNC_DEF("push", 1, dsw_ringbuf_push),
    JS_CFUNC_DEF("get", 1, dsw_ringbuf_get),
    JS_CFUNC_DEF("toArray", 0, dsw_ringbuf_to_array),
    JS_CFUNC_MAGIC_DEF("[Symbol.iterator]", 0, dsw_ringbuf_snapshot, 0),
    JS_CFUNC_MAGIC_DEF("values", 0, dsw_ringbuf_snapshot, 0),
    JS_CFUNC_MAGIC_DEF("rvalues", 0, dsw_ringbuf_snapshot, 1),
    JS_CGETSET_DEF("length", dsw_ringbuf_length, NULL),
    JS_CGETSET_DEF("size", dsw_ringbuf_length, NULL),
    JS_CGETSET_DEF("capacity", dsw_ringbuf_capacity, NULL),
    JS_CGETSET_DEF("full", dsw_ringbuf_full, NULL),
    JS_CGETSET_DEF("bytes", dsw_ringbuf_bytes, NULL),
    JS_CFUNC_DEF("pushMany", 1, dsw_ringbuf_push_many),
    JS_CFUNC_MAGIC_DEF("shift", 0, dsw_ringbuf_take, 1),
    JS_CFUNC_MAGIC_DEF("pop", 0, dsw_ringbuf_take, 0),
    JS_CFUNC_MAGIC_DEF("shiftMany", 1, dsw_ringbuf_take, 3),
    JS_CFUNC_MAGIC_DEF("popMany", 1, dsw_ringbuf_take, 2),
    JS_CFUNC_DEF("peekMany", 2, dsw_ringbuf_peek_many),
    JS_CFUNC_DEF("rotate", 1, dsw_ringbuf_rotate),
    JS_CFUNC_DEF("drainInto", 1, dsw_ringbuf_drain_into),
    JS_CFUNC_MAGIC_DEF("clear", 0, dsw_ringbuf_misc, 0),
    JS_CFUNC_MAGIC_DEF("shrinkToFit", 0, dsw_ringbuf_misc, 1),
    JS_CFUNC_DEF("clone", 0, dsw_ringbuf_clone),
    JS_CFUNC_DEF("equals", 1, dsw_ringbuf_equals),
};
static JSValue dsw_ringbuf_val_at(void* native, uint32_t i)
{
    dsw_ringbuf_t* rb = (dsw_ringbuf_t*)native;
    return ds_cell_val(dyn_circbuf_at(rb, i));
}

int dsw_ringbuf_write(JSContext* ctx, dyn_ser_t* w, JSValueConst obj)
{
    dsw_ringbuf_t* rb = JS_GetOpaque(obj, dsw_ringbuf_class_id);
    if (!rb || dyn_ser_u32(w, rb->cap) < 0 || dyn_ser_u32(w, rb->count) < 0)
        return -1;
    return dyn_ds_write_values(ctx, w, rb, rb->count, dsw_ringbuf_val_at);
}

JSValue dsw_ringbuf_read(JSContext* ctx, dyn_de_t* r, JSValueConst opts)
{
    (void)opts;
    return dyn_ds_read_pushed(ctx, r, dsw_ringbuf_class_id, "push", 1,
        JS_UNDEFINED);
}

#endif
