#include "structures-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_STRUCTURES)

static void dsw_heap_free(void* native)
{
    dsw_heap_t* h = (dsw_heap_t*)native;
    if (!h)
        return;
    dyn_heap_free(&h->heap, ds_cell_release, h->rt);
    JS_FreeValueRT(h->rt, h->cmp);
    dyn_ds_free(h);
}

JSClassID dsw_heap_class_id;

static void dsw_heap_finalizer(JSRuntime* rt, JSValue val)
{
    (void)rt;
    dsw_heap_free(JS_GetOpaque(val, dsw_heap_class_id));
}

static void dsw_heap_gc_mark(JSRuntime* rt, JSValueConst val,
    JS_MarkFunc* mark_func)
{
    dsw_heap_t* h = JS_GetOpaque(val, dsw_heap_class_id);
    ds_marker m = { rt, mark_func };
    if (!h)
        return;
    JS_MarkValue(rt, h->cmp, mark_func);
    dyn_heap_each(&h->heap, ds_cell_mark, &m);
}

const JSClassDef dsw_heap_class = {
    "Heap",
    .finalizer = dsw_heap_finalizer,
    .gc_mark = dsw_heap_gc_mark,
};

JSValue dsw_heap_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    dsw_heap_t* h;
    uint32_t cap = 0;
    int natural = (argc < 1 || JS_IsUndefined(argv[0]));
    if (!natural && !JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "Heap(comparator) requires a comparator function");
    if (argc > 1 && ds_cap_opt(ctx, argv[1], DYN_DS_MAX_ITEMS, &cap) < 0)
        return JS_EXCEPTION;
    h = (dsw_heap_t*)dyn_ds_malloc(sizeof(*h));
    if (!h)
        return JS_ThrowOutOfMemory(ctx);
    h->rt = JS_GetRuntime(ctx);
    h->natural = natural;
    h->cmp = natural ? JS_UNDEFINED : JS_DupValue(ctx, argv[0]);
    dyn_heap_init(&h->heap);
    h->busy = 0;
    if (cap && dyn_heap_reserve(&h->heap, cap)) {
        JS_FreeValue(ctx, h->cmp);
        dyn_ds_free(h);
        return JS_ThrowOutOfMemory(ctx);
    }
    return dyn_plain_wrap(ctx, new_target, dsw_heap_class_id, h, dsw_heap_free);
}

static int dsw_heap_number(JSValueConst v, double* out)
{
    int tag = JS_VALUE_GET_TAG(v);
    if (tag == JS_TAG_INT) {
        *out = (double)JS_VALUE_GET_INT(v);
        return 1;
    }
    if (JS_TAG_IS_FLOAT64(tag)) {
        *out = JS_VALUE_GET_FLOAT64(v);
        return 1;
    }
    return 0;
}

static int dsw_heap_cmp_nat(void* ud, const dyn_cell_t* a, const dyn_cell_t* b)
{
    dsw_heap_cmpctx* c = (dsw_heap_cmpctx*)ud;
    double x, y;
    if (!dsw_heap_number(ds_cell_val(a), &x) || !dsw_heap_number(ds_cell_val(b), &y)) {
        JS_ThrowTypeError(c->ctx, "a Heap built without a comparator orders "
                                  "numbers only; pass a comparator for other values");
        return DYN_HEAP_ABORT;
    }
    return x < y ? -1 : (x > y ? 1 : 0);
}

static dyn_heap_cmp_fn dsw_heap_fn(JSContext* ctx, JSValueConst this_val, dsw_heap_t* h, dsw_heap_cmpctx* c)
{
    c->ctx = ctx;
    c->this_val = this_val;
    c->h = h;
    return h->natural ? dsw_heap_cmp_nat : dsw_heap_cmp_js;
}

static void dsw_heap_unbusy(JSContext* ctx, JSValueConst this_val, dsw_heap_t* h)
{
    if (dyn_plain_get(ctx, this_val, dsw_heap_class_id))
        h->busy = 0;
}

static dsw_heap_t* dsw_heap_enter(JSContext* ctx, JSValueConst this_val)
{
    dsw_heap_t* h = (dsw_heap_t*)dyn_plain_get(ctx, this_val, dsw_heap_class_id);
    if (!h)
        return NULL;
    if (h->busy) {
        JS_ThrowTypeError(ctx, "Heap: comparator must not push/pop its own heap");
        return NULL;
    }
    return h;
}

static JSValue dsw_heap_rc(JSContext* ctx, int rc)
{
    return rc == -1 ? JS_ThrowOutOfMemory(ctx) : JS_EXCEPTION;
}

static JSValue dsw_heap_push(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_heap_t* h;
    dsw_heap_cmpctx c;
    dyn_heap_cmp_fn fn;
    dyn_cell_t v;
    double d;
    int rc;
    (void)argc;
    h = dsw_heap_enter(ctx, this_val);
    if (!h)
        return JS_EXCEPTION;
    if (h->natural && !dsw_heap_number(argv[0], &d))
        return JS_ThrowTypeError(ctx,
            "a Heap built without a comparator orders numbers only; "
            "pass a comparator for other values");
    v = ds_val_cell(JS_DupValue(ctx, argv[0]));
    fn = dsw_heap_fn(ctx, this_val, h, &c);
    h->busy = !h->natural;
    rc = dyn_heap_push(&h->heap, &v, fn, &c);
    dsw_heap_unbusy(ctx, this_val, h);
    if (rc < 0) {
        JS_FreeValue(ctx, ds_cell_val(&v));
        return dsw_heap_rc(ctx, rc);
    }
    return JS_NewInt64(ctx, (int64_t)h->heap.count);
}

static JSValue dsw_heap_pop(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_heap_t* h;
    dsw_heap_cmpctx c;
    dyn_heap_cmp_fn fn;
    dyn_cell_t out;
    int r;
    (void)argc;
    (void)argv;
    h = dsw_heap_enter(ctx, this_val);
    if (!h)
        return JS_EXCEPTION;
    if (h->heap.count == 0)
        return JS_UNDEFINED;
    fn = dsw_heap_fn(ctx, this_val, h, &c);
    h->busy = !h->natural;
    r = dyn_heap_pop(&h->heap, &out, fn, &c);
    dsw_heap_unbusy(ctx, this_val, h);
    if (r < 0)
        return JS_EXCEPTION;
    return ds_cell_val(&out);
}

static JSValue dsw_heap_peek(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_heap_t* h;

    (void)argc;
    (void)argv;
    h = (dsw_heap_t*)dyn_plain_get(ctx, this_val, dsw_heap_class_id);
    if (!h)
        return JS_EXCEPTION;
    if (h->heap.count == 0)
        return JS_UNDEFINED;
    return JS_DupValue(ctx, ds_cell_val(&h->heap.items[0]));
}

static JSValue dsw_heap_size(JSContext* ctx, JSValueConst this_val)
{
    dsw_heap_t* h = (dsw_heap_t*)dyn_plain_get(ctx, this_val, dsw_heap_class_id);
    if (!h)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, (int64_t)h->heap.count);
}

static JSValue dsw_heap_push_vals(JSContext* ctx, JSValueConst this_val, dyn_cell_t* cells, uint32_t n)
{
    dsw_heap_t* h = dsw_heap_enter(ctx, this_val);
    dsw_heap_cmpctx c;
    dyn_heap_cmp_fn fn;
    uint32_t bad = 0;
    int rc;
    if (!h) {
        ds_cells_free(ctx, cells, n);
        return JS_EXCEPTION;
    }
    fn = dsw_heap_fn(ctx, this_val, h, &c);
    h->busy = !h->natural;
    rc = dyn_heap_push_many(&h->heap, cells, n, h->natural ? ds_cell_num : NULL, NULL, &bad, !h->natural, fn, &c);
    dsw_heap_unbusy(ctx, this_val, h);
    if (rc < 0) {
        ds_cells_free(ctx, cells, n);
        if (rc == -3)
            return JS_ThrowTypeError(ctx, "a Heap built without a comparator orders numbers only; "
                                          "pass a comparator for other values (element %u)",
                (unsigned)bad);
        return dsw_heap_rc(ctx, rc);
    }
    dyn_ds_free(cells);
    return JS_NewInt64(ctx, (int64_t)h->heap.count);
}

static JSValue dsw_heap_push_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_cell_t* cells;
    uint32_t n;
    (void)argc;
    if (ds_cells_collect(ctx, argv[0], "pushMany", DYN_DS_MAX_ITEMS, &cells, &n) < 0)
        return JS_EXCEPTION;
    return dsw_heap_push_vals(ctx, this_val, cells, n);
}

static int64_t dsw_heap_take(JSContext* ctx, JSValueConst this_val, dsw_heap_t* h, uint32_t want, int numbers_only,
    dyn_cell_t** pcells, uint64_t** plog)
{
    dsw_heap_cmpctx c;
    dyn_heap_cmp_fn fn;
    int64_t r;
    *pcells = ds_cells_alloc(ctx, want);
    *plog = *pcells ? (uint64_t*)dyn_ds_malloc(sizeof(uint64_t) * ((size_t)want + 1)) : NULL;
    if (!*plog) {
        dyn_ds_free(*pcells);
        if (*pcells)
            JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    fn = dsw_heap_fn(ctx, this_val, h, &c);
    h->busy = !h->natural;
    r = dyn_heap_take(&h->heap, want, *pcells, *plog, numbers_only ? ds_cell_num : NULL, NULL, fn, &c);
    dsw_heap_unbusy(ctx, this_val, h);
    if (r < 0) {
        dyn_ds_free(*pcells);
        dyn_ds_free(*plog);
    }
    return r;
}

static JSValue dsw_heap_pop_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_heap_t* h;
    dyn_cell_t* cells;
    uint64_t* log;
    uint32_t want;
    int64_t n;
    if (ds_count_arg(ctx, argc, argv, 0, "count", &want) < 0)
        return JS_EXCEPTION;
    h = dsw_heap_enter(ctx, this_val);
    if (!h)
        return JS_EXCEPTION;
    n = dsw_heap_take(ctx, this_val, h, want < h->heap.count ? want : h->heap.count, 0, &cells, &log);
    if (n < 0)
        return JS_EXCEPTION;
    dyn_ds_free(log);
    return ds_cells_take(ctx, cells, (uint32_t)n, 0);
}

static JSValue dsw_heap_drain_into(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_heap_t* h;
    ds_tdest t;
    dyn_cell_t* cells;
    uint64_t* log;
    int64_t n;
    (void)argc;
    if (ds_tdest_open(ctx, argv[0], "drainInto", 0, &t) < 0)
        return JS_EXCEPTION;
    h = dsw_heap_enter(ctx, this_val);
    if (!h)
        return JS_EXCEPTION;
    n = dsw_heap_take(ctx, this_val, h, t.n < h->heap.count ? (uint32_t)t.n : h->heap.count, 1, &cells, &log);
    if (n < 0)
        return JS_EXCEPTION;
    if (!h->natural && n && (ds_tdest_open(ctx, argv[0], "drainInto", 0, &t) < 0 || t.n < (size_t)n)) {
        dyn_heap_untake(&h->heap, cells, log, (uint32_t)n);
        dyn_ds_free(cells);
        dyn_ds_free(log);
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "drainInto: the destination shrank while the comparator ran");
        return JS_EXCEPTION;
    }
    dyn_tview_put_cells(&t, cells, (uint32_t)n, ds_cell_num, NULL);
    ds_cells_free(ctx, cells, (uint32_t)n);
    dyn_ds_free(log);
    return JS_NewInt64(ctx, n);
}

static JSValue dsw_heap_push_pop(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int replace)
{
    dsw_heap_t* h;
    dsw_heap_cmpctx c;
    dyn_heap_cmp_fn fn;
    dyn_cell_t in, out;
    double d;
    int rc;
    (void)argc;
    h = dsw_heap_enter(ctx, this_val);
    if (!h)
        return JS_EXCEPTION;
    if (h->natural && !dsw_heap_number(argv[0], &d))
        return JS_ThrowTypeError(ctx, "a Heap built without a comparator orders numbers only; "
                                      "pass a comparator for other values");
    in = ds_val_cell(JS_DupValue(ctx, argv[0]));
    fn = dsw_heap_fn(ctx, this_val, h, &c);
    h->busy = !h->natural;
    rc = dyn_heap_push_pop(&h->heap, &in, &out, replace, fn, &c);
    dsw_heap_unbusy(ctx, this_val, h);
    if (rc == DYN_HEAP_REJECTED)
        return ds_cell_val(&in);
    if (rc == DYN_HEAP_INSERTED)
        return JS_UNDEFINED;
    if (rc == DYN_HEAP_SWAPPED)
        return ds_cell_val(&out);
    JS_FreeValue(ctx, ds_cell_val(&in));
    return dsw_heap_rc(ctx, rc);
}

static int dsw_heap_copy_sorted(JSContext* ctx, JSValueConst this_val, dsw_heap_t* h, uint32_t k, int reverse,
    dyn_cell_t** out, uint32_t* pn)
{
    dsw_heap_t* owner = (dsw_heap_t*)JS_GetOpaque(this_val, dsw_heap_class_id);
    dsw_heap_cmpctx c;
    dyn_heap_cmp_fn fn;
    dyn_cell_t* cells = ds_cells_alloc(ctx, k);
    int64_t r;
    if (!cells)
        return -1;
    fn = dsw_heap_fn(ctx, this_val, h, &c);
    if (owner)
        owner->busy = !h->natural;
    r = dyn_heap_sorted(&h->heap, k, reverse, cells, ds_cell_dup, ds_cell_release, JS_GetRuntime(ctx), fn, &c);
    if (owner)
        dsw_heap_unbusy(ctx, this_val, owner);
    if (r < 0) {
        dyn_ds_free(cells);
        if (r == -1)
            JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    *out = cells;
    *pn = (uint32_t)r;
    return 0;
}

static JSValue dsw_heap_sorted(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    dsw_heap_t* h;
    dyn_cell_t* cells;
    uint32_t k = UINT32_MAX, n;
    int reverse = 0;
    if (magic == 1 && ds_count_arg(ctx, argc, argv, 0, "k", &k) < 0)
        return JS_EXCEPTION;
    h = dsw_heap_enter(ctx, this_val);
    if (!h)
        return JS_EXCEPTION;
    if (k > h->heap.count)
        k = h->heap.count;
    if (magic == 0 && argc > 0)
        reverse = JS_ToBool(ctx, argv[0]);
    if (dsw_heap_copy_sorted(ctx, this_val, h, k, reverse, &cells, &n) < 0)
        return JS_EXCEPTION;
    return ds_cells_take(ctx, cells, n, 0);
}

static JSValue dsw_heap_values(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_heap_t* h = (dsw_heap_t*)dyn_plain_get(ctx, this_val, dsw_heap_class_id);
    dyn_cell_t* cells;
    (void)argc;
    (void)argv;
    if (!h)
        return JS_EXCEPTION;
    cells = ds_cells_alloc(ctx, h->heap.count);
    if (!cells)
        return JS_EXCEPTION;
    return ds_cells_take(ctx, cells, dyn_heap_copy(&h->heap, cells, ds_cell_dup, JS_GetRuntime(ctx)), 1);
}

static JSValue dsw_heap_misc(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    dsw_heap_t* h = dsw_heap_enter(ctx, this_val);
    (void)argc;
    (void)argv;
    if (!h)
        return JS_EXCEPTION;
    if (magic == 0) {
        dyn_heap_free(&h->heap, ds_cell_release, h->rt);
        return JS_UNDEFINED;
    }
    dyn_heap_shrink(&h->heap);
    return JS_DupValue(ctx, this_val);
}

static JSValue dsw_heap_make(JSContext* ctx, JSValueConst cmp)
{
    JSValueConst a[1];
    a[0] = cmp;
    return dsw_heap_ctor(ctx, JS_UNDEFINED, JS_IsUndefined(cmp) ? 0 : 1, a);
}

static JSValue dsw_heap_clone(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_heap_t *h, *c;
    JSValue obj;
    (void)argc;
    (void)argv;
    h = (dsw_heap_t*)dyn_plain_get(ctx, this_val, dsw_heap_class_id);
    if (!h)
        return JS_EXCEPTION;
    obj = dsw_heap_make(ctx, h->natural ? JS_UNDEFINED : h->cmp);
    if (JS_IsException(obj))
        return obj;
    c = (dsw_heap_t*)JS_GetOpaque(obj, dsw_heap_class_id);
    if (dyn_heap_clone(&c->heap, &h->heap, ds_cell_dup, JS_GetRuntime(ctx))) {
        JS_FreeValue(ctx, obj);
        return JS_ThrowOutOfMemory(ctx);
    }
    return obj;
}

static JSValue dsw_heap_equals(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_heap_t *h, *o;
    dyn_cell_t *a = NULL, *b = NULL;
    JSValue res;
    uint32_t na, nb = 0;
    dsw_heap_cmpctx c;
    dyn_heap_cmp_fn fn;
    int r;
    (void)argc;
    h = dsw_heap_enter(ctx, this_val);
    if (!h)
        return JS_EXCEPTION;
    if (!ds_same_class(ctx, argv[0], dsw_heap_class_id, (void**)&o) || o->heap.count != h->heap.count || o->natural != h->natural)
        return JS_FALSE;
    if (o->busy)
        return JS_ThrowTypeError(ctx, "Heap: comparator must not push/pop its own heap");
    if (dsw_heap_copy_sorted(ctx, this_val, h, h->heap.count, 0, &a, &na) < 0)
        return JS_EXCEPTION;
    o = (dsw_heap_t*)JS_GetOpaque(argv[0], dsw_heap_class_id);
    if (!o || o->busy) {
        ds_cells_free(ctx, a, na);
        return o ? JS_ThrowTypeError(ctx, "Heap: comparator must not push/pop its own heap") : JS_FALSE;
    }
    {
        dsw_heap_t tmp = *o;
        tmp.cmp = h->cmp;
        tmp.natural = h->natural;
        if (dsw_heap_copy_sorted(ctx, this_val, &tmp, o->heap.count, 0, &b, &nb) < 0) {
            ds_cells_free(ctx, a, na);
            return JS_EXCEPTION;
        }
    }
    h = (dsw_heap_t*)dyn_plain_get(ctx, this_val, dsw_heap_class_id);
    if (!h || na != nb) {
        res = h ? JS_FALSE : JS_EXCEPTION;
    } else {
        fn = dsw_heap_fn(ctx, this_val, h, &c);
        h->busy = !h->natural;
        r = dyn_heap_sorted_equal(a, b, na, h->natural ? NULL : fn, &c, ds_cell_same, ctx);
        dsw_heap_unbusy(ctx, this_val, h);
        res = r == 1 ? JS_TRUE : r == 0 ? JS_FALSE : dsw_heap_rc(ctx, r);
    }
    ds_cells_free(ctx, a, na);
    ds_cells_free(ctx, b, nb);
    return res;
}

static JSValue dsw_heap_bytes(JSContext* ctx, JSValueConst this_val)
{
    dsw_heap_t* h = (dsw_heap_t*)dyn_plain_get(ctx, this_val, dsw_heap_class_id);
    if (!h)
        return JS_EXCEPTION;
    return ds_bytes_js(ctx, sizeof(*h) + dyn_heap_bytes(&h->heap));
}

JSValue dsw_heap_from(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_cell_t* cells;
    uint32_t n;
    JSValue obj, r;
    (void)this_val;
    if (argc > 1 && !JS_IsUndefined(argv[1]) && !JS_IsFunction(ctx, argv[1]))
        return JS_ThrowTypeError(ctx, "Heap.from(values, comparator): comparator must be a function");
    if (ds_cells_collect(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "Heap.from", DYN_DS_MAX_ITEMS, &cells, &n) < 0)
        return JS_EXCEPTION;
    obj = dsw_heap_make(ctx, argc > 1 ? argv[1] : JS_UNDEFINED);
    if (JS_IsException(obj)) {
        ds_cells_free(ctx, cells, n);
        return obj;
    }
    r = dsw_heap_push_vals(ctx, obj, cells, n);
    if (JS_IsException(r)) {
        JS_FreeValue(ctx, obj);
        return r;
    }
    JS_FreeValue(ctx, r);
    return obj;
}

const JSCFunctionListEntry dsw_heap_proto[] = {
    JS_CFUNC_DEF("push", 1, dsw_heap_push),
    JS_CFUNC_DEF("pop", 0, dsw_heap_pop),
    JS_CFUNC_DEF("peek", 0, dsw_heap_peek),
    JS_CGETSET_DEF("size", dsw_heap_size, NULL),
    JS_CGETSET_DEF("length", dsw_heap_size, NULL),
    JS_CGETSET_DEF("bytes", dsw_heap_bytes, NULL),
    JS_CFUNC_DEF("pushMany", 1, dsw_heap_push_many),
    JS_CFUNC_DEF("popMany", 1, dsw_heap_pop_many),
    JS_CFUNC_DEF("drainInto", 1, dsw_heap_drain_into),
    JS_CFUNC_MAGIC_DEF("pushPop", 1, dsw_heap_push_pop, 0),
    JS_CFUNC_MAGIC_DEF("replace", 1, dsw_heap_push_pop, 1),
    JS_CFUNC_MAGIC_DEF("toSortedArray", 0, dsw_heap_sorted, 0),
    JS_CFUNC_MAGIC_DEF("topN", 1, dsw_heap_sorted, 1),
    JS_CFUNC_DEF("values", 0, dsw_heap_values),
    JS_CFUNC_DEF("[Symbol.iterator]", 0, dsw_heap_values),
    JS_CFUNC_MAGIC_DEF("clear", 0, dsw_heap_misc, 0),
    JS_CFUNC_MAGIC_DEF("shrinkToFit", 0, dsw_heap_misc, 1),
    JS_CFUNC_DEF("clone", 0, dsw_heap_clone),
    JS_CFUNC_DEF("equals", 1, dsw_heap_equals),
};
int dsw_heap_write(JSContext* ctx, dyn_ser_t* w, JSValueConst obj)
{
    dsw_heap_t* h = JS_GetOpaque(obj, dsw_heap_class_id);
    dyn_cell_t* cells;
    JSValue arr;
    int r;
    if (!h || dyn_ser_u32(w, h->heap.count) < 0)
        return -1;
    cells = ds_cells_alloc(ctx, h->heap.count);
    if (!cells)
        return -1;
    arr = ds_cells_take(ctx, cells, dyn_heap_copy(&h->heap, cells, ds_cell_dup, JS_GetRuntime(ctx)), 0);
    if (JS_IsException(arr))
        return -1;
    r = dyn_codec_write_values(ctx, w, arr);
    JS_FreeValue(ctx, arr);
    return r;
}

JSValue dsw_heap_read(JSContext* ctx, dyn_de_t* r, JSValueConst opts)
{
    if (!JS_IsUndefined(opts) && !JS_IsFunction(ctx, opts))
        return JS_ThrowTypeError(ctx,
            "decoding a Heap takes its comparator or nothing: "
            "Heap.deserialize(bytes, (a, b) => a - b), or "
            "Heap.deserialize(bytes) for natural order");
    return dyn_ds_read_pushed(ctx, r, dsw_heap_class_id, "push", 0, opts);
}

#endif
