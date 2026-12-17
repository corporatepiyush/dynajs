#include "structures-internal.h"
#include "core/ds/ds-list.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_STRUCTURES)

typedef dyn_list_t dsw_list_t;

static void dsw_list_free(void* native)
{
    dsw_list_t* l = (dsw_list_t*)native;
    if (!l)
        return;
    dyn_list_free(l);
    dyn_ds_free(l);
}

JSClassID dsw_list_class_id;

static void dsw_list_finalizer(JSRuntime* rt, JSValue val)
{
    (void)rt;
    dsw_list_free(JS_GetOpaque(val, dsw_list_class_id));
}

static void dsw_list_gc_mark(JSRuntime* rt, JSValueConst val,
    JS_MarkFunc* mark_func)
{
    dsw_list_t* l = JS_GetOpaque(val, dsw_list_class_id);
    ds_marker m = { rt, mark_func };
    if (l)
        dyn_list_each(l, ds_cell_mark, &m);
}

const JSClassDef dsw_list_class = {
    "List",
    .finalizer = dsw_list_finalizer,
    .gc_mark = dsw_list_gc_mark,
};

JSValue dsw_list_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    dsw_list_t* l;
    (void)argc;
    (void)argv;
    l = (dsw_list_t*)dyn_ds_malloc(sizeof(*l));
    if (!l)
        return JS_ThrowOutOfMemory(ctx);
    dyn_list_init(l, ds_cell_release, JS_GetRuntime(ctx));
    return dyn_plain_wrap(ctx, new_target, dsw_list_class_id, l, dsw_list_free);
}

static JSValue dsw_list_push(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int front)
{
    dsw_list_t* l;
    dyn_cell_t c;
    (void)argc;
    l = (dsw_list_t*)dyn_plain_get(ctx, this_val, dsw_list_class_id);
    if (!l)
        return JS_EXCEPTION;
    c = ds_val_cell(argv[0]);
    if ((front ? dyn_list_push_front(l, &c) : dyn_list_push_back(l, &c)) < 0)
        return JS_ThrowOutOfMemory(ctx);
    JS_DupValue(ctx, argv[0]);
    return JS_NewInt64(ctx, (int64_t)l->length);
}

static JSValue dsw_list_pop(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int front)
{
    dsw_list_t* l;
    dyn_cell_t c;
    (void)argc;
    (void)argv;
    l = (dsw_list_t*)dyn_plain_get(ctx, this_val, dsw_list_class_id);
    if (!l)
        return JS_EXCEPTION;
    if ((front ? dyn_list_pop_front(l, &c) : dyn_list_pop_back(l, &c)) < 0)
        return JS_UNDEFINED;
    return ds_cell_val(&c);
}

static JSValue dsw_list_peek(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int front)
{
    dsw_list_t* l;
    dyn_list_node_t* n;
    (void)argc;
    (void)argv;
    l = (dsw_list_t*)dyn_plain_get(ctx, this_val, dsw_list_class_id);
    if (!l)
        return JS_EXCEPTION;
    n = front ? l->head : l->tail;
    if (!n)
        return JS_UNDEFINED;
    return JS_DupValue(ctx, ds_cell_val(&n->value));
}

static JSValue dsw_list_length(JSContext* ctx, JSValueConst this_val)
{
    dsw_list_t* l = (dsw_list_t*)dyn_plain_get(ctx, this_val, dsw_list_class_id);
    if (!l)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, (int64_t)l->length);
}

static JSValue dsw_list_copy_out(JSContext* ctx, JSValueConst this_val, int reverse, int as_iter)
{
    dsw_list_t* l = (dsw_list_t*)dyn_plain_get(ctx, this_val, dsw_list_class_id);
    dyn_cell_t* cells;
    if (!l)
        return JS_EXCEPTION;
    cells = ds_cells_alloc(ctx, l->length);
    if (!cells)
        return JS_EXCEPTION;
    return ds_cells_take(ctx, cells, dyn_list_copy(l, reverse, cells, ds_cell_dup, JS_GetRuntime(ctx)), as_iter);
}

static JSValue dsw_list_to_array(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return dsw_list_copy_out(ctx, this_val, 0, 0);
}

static JSValue dsw_list_push_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int front)
{
    dsw_list_t* l;
    dyn_cell_t* cells;
    uint32_t n;
    int rc = 0;
    (void)argc;
    if (ds_cells_collect(ctx, argv[0], front ? "pushFrontMany" : "pushBackMany", DYN_DS_MAX_ITEMS, &cells, &n) < 0)
        return JS_EXCEPTION;
    l = (dsw_list_t*)dyn_plain_get(ctx, this_val, dsw_list_class_id);
    if (!l || (rc = dyn_list_push_many(l, cells, n, front)) < 0) {
        ds_cells_free(ctx, cells, n);
        if (!l)
            return JS_EXCEPTION;
        if (rc == -2)
            return JS_ThrowRangeError(ctx, "List: more than %u elements", DYN_DS_MAX_ITEMS);
        return JS_ThrowOutOfMemory(ctx);
    }
    dyn_ds_free(cells);
    return JS_NewInt64(ctx, (int64_t)l->length);
}

static JSValue dsw_list_take_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int front)
{
    dsw_list_t* l;
    dyn_cell_t* cells;
    uint32_t want;
    if (ds_count_arg(ctx, argc, argv, 0, "count", &want) < 0)
        return JS_EXCEPTION;
    l = (dsw_list_t*)dyn_plain_get(ctx, this_val, dsw_list_class_id);
    if (!l)
        return JS_EXCEPTION;
    cells = ds_cells_alloc(ctx, want < l->length ? want : l->length);
    if (!cells)
        return JS_EXCEPTION;
    return ds_cells_take(ctx, cells, dyn_list_take(l, want, front, cells), 0);
}

static JSValue dsw_list_drain_into(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_list_t* l;
    ds_tdest t;
    uint32_t bad = 0;
    int64_t n;
    (void)argc;
    if (ds_tdest_open(ctx, argv[0], "drainInto", 0, &t) < 0)
        return JS_EXCEPTION;
    l = (dsw_list_t*)dyn_plain_get(ctx, this_val, dsw_list_class_id);
    if (!l)
        return JS_EXCEPTION;
    n = dyn_list_drain_typed(l, &t, ds_cell_num, NULL, &bad);
    if (n < 0)
        return JS_ThrowTypeError(ctx, "drainInto: element %u is not a number", (unsigned)bad);
    return JS_NewInt64(ctx, n);
}

static JSValue dsw_list_misc(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    dsw_list_t* l = (dsw_list_t*)dyn_plain_get(ctx, this_val, dsw_list_class_id);
    (void)argc;
    (void)argv;
    if (!l)
        return JS_EXCEPTION;
    if (magic == 0) {
        dyn_list_free(l);
        return JS_UNDEFINED;
    }
    if (magic == 1)
        dyn_list_reverse(l);
    return JS_DupValue(ctx, this_val);
}

static JSValue dsw_list_snapshot(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    (void)argc;
    (void)argv;
    return dsw_list_copy_out(ctx, this_val, magic, 1);
}

static JSValue dsw_list_clone(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_list_t *l, *c;
    JSValue obj;
    (void)argc;
    (void)argv;
    l = (dsw_list_t*)dyn_plain_get(ctx, this_val, dsw_list_class_id);
    if (!l)
        return JS_EXCEPTION;
    obj = dsw_list_ctor(ctx, JS_UNDEFINED, 0, NULL);
    if (JS_IsException(obj))
        return obj;
    c = (dsw_list_t*)JS_GetOpaque(obj, dsw_list_class_id);
    if (dyn_list_clone(c, l, ds_cell_dup, JS_GetRuntime(ctx)) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_ThrowOutOfMemory(ctx);
    }
    return obj;
}

static JSValue dsw_list_equals(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_list_t *l, *o;
    (void)argc;
    l = (dsw_list_t*)dyn_plain_get(ctx, this_val, dsw_list_class_id);
    if (!l)
        return JS_EXCEPTION;
    if (!ds_same_class(ctx, argv[0], dsw_list_class_id, (void**)&o))
        return JS_FALSE;
    return JS_NewBool(ctx, dyn_list_equal(l, o, ds_cell_same, ctx) == 1);
}

static JSValue dsw_list_bytes(JSContext* ctx, JSValueConst this_val)
{
    dsw_list_t* l = (dsw_list_t*)dyn_plain_get(ctx, this_val, dsw_list_class_id);
    if (!l)
        return JS_EXCEPTION;
    return ds_bytes_js(ctx, sizeof(*l) + dyn_list_bytes(l));
}

JSValue dsw_list_from(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue obj = dsw_list_ctor(ctx, JS_UNDEFINED, 0, NULL), r;
    JSValueConst a[1];
    (void)this_val;
    if (JS_IsException(obj))
        return obj;
    a[0] = argc > 0 ? argv[0] : JS_UNDEFINED;
    r = dsw_list_push_many(ctx, obj, 1, a, 0);
    if (JS_IsException(r)) {
        JS_FreeValue(ctx, obj);
        return r;
    }
    JS_FreeValue(ctx, r);
    return obj;
}

const JSCFunctionListEntry dsw_list_proto[] = {
    JS_CFUNC_MAGIC_DEF("pushFront", 1, dsw_list_push, 1),
    JS_CFUNC_MAGIC_DEF("pushBack", 1, dsw_list_push, 0),
    JS_CFUNC_MAGIC_DEF("popFront", 0, dsw_list_pop, 1),
    JS_CFUNC_MAGIC_DEF("popBack", 0, dsw_list_pop, 0),
    JS_CFUNC_MAGIC_DEF("front", 0, dsw_list_peek, 1),
    JS_CFUNC_MAGIC_DEF("back", 0, dsw_list_peek, 0),
    JS_CFUNC_DEF("toArray", 0, dsw_list_to_array),
    JS_CFUNC_MAGIC_DEF("[Symbol.iterator]", 0, dsw_list_snapshot, 0),
    JS_CFUNC_MAGIC_DEF("values", 0, dsw_list_snapshot, 0),
    JS_CFUNC_MAGIC_DEF("rvalues", 0, dsw_list_snapshot, 1),
    JS_CGETSET_DEF("length", dsw_list_length, NULL),
    JS_CGETSET_DEF("size", dsw_list_length, NULL),
    JS_CGETSET_DEF("bytes", dsw_list_bytes, NULL),
    JS_CFUNC_MAGIC_DEF("pushFrontMany", 1, dsw_list_push_many, 1),
    JS_CFUNC_MAGIC_DEF("pushBackMany", 1, dsw_list_push_many, 0),
    JS_CFUNC_MAGIC_DEF("popFrontMany", 1, dsw_list_take_many, 1),
    JS_CFUNC_MAGIC_DEF("popBackMany", 1, dsw_list_take_many, 0),
    JS_CFUNC_DEF("drainInto", 1, dsw_list_drain_into),
    JS_CFUNC_MAGIC_DEF("clear", 0, dsw_list_misc, 0),
    JS_CFUNC_MAGIC_DEF("reverse", 0, dsw_list_misc, 1),
    JS_CFUNC_MAGIC_DEF("shrinkToFit", 0, dsw_list_misc, 2),
    JS_CFUNC_DEF("clone", 0, dsw_list_clone),
    JS_CFUNC_DEF("equals", 1, dsw_list_equals),
};
int dsw_list_write(JSContext* ctx, dyn_ser_t* w, JSValueConst obj)
{
    JSValue arr, len, fn;
    uint32_t n = 0;
    int r;

    fn = JS_GetPropertyStr(ctx, obj, "toArray");
    if (JS_IsException(fn))
        return -1;
    arr = JS_Call(ctx, fn, obj, 0, NULL);
    JS_FreeValue(ctx, fn);
    if (JS_IsException(arr))
        return -1;
    len = JS_GetPropertyStr(ctx, arr, "length");
    if (JS_ToUint32(ctx, &n, len)) {
        JS_FreeValue(ctx, len);
        JS_FreeValue(ctx, arr);
        return -1;
    }
    JS_FreeValue(ctx, len);
    if (dyn_ser_u32(w, n) < 0) {
        JS_FreeValue(ctx, arr);
        return -1;
    }
    r = dyn_codec_write_values(ctx, w, arr);
    JS_FreeValue(ctx, arr);
    return r;
}

JSValue dsw_list_read(JSContext* ctx, dyn_de_t* r, JSValueConst opts)
{
    (void)opts;
    return dyn_ds_read_pushed(ctx, r, dsw_list_class_id, "pushBack", 0,
        JS_UNDEFINED);
}

#endif
