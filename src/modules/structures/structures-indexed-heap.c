#include "structures-internal.h"
#include "core/ds/ds-indexed-heap.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_STRUCTURES)

typedef struct {
    dyn_iheap_t q;
} sdb_ih_w;

JSClassID sdb_ih_class_id;

static void sdb_ih_free(void* native)
{
    sdb_ih_w* w = (sdb_ih_w*)native;
    if (!w)
        return;
    dyn_iheap_free(&w->q);
    dyn_ds_free(w);
}

static void sdb_ih_finalizer(JSRuntime* rt, JSValue val)
{
    (void)rt;
    sdb_ih_free(JS_GetOpaque(val, sdb_ih_class_id));
}

const JSClassDef sdb_ih_class = {
    "IndexedHeap",
    .finalizer = sdb_ih_finalizer,
};

static sdb_ih_w* sdb_ih_new(int max)
{
    sdb_ih_w* w = (sdb_ih_w*)dyn_ds_calloc(1, sizeof(*w));
    if (!w)
        return NULL;
    dyn_iheap_init(&w->q, max);
    return w;
}

JSValue sdb_ih_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    sdb_ih_w* w;
    int max = 0;
    uint32_t cap = 0;
    if (argc >= 1 && (sdb_opt_bool(ctx, argv[0], "max", &max) || sdb_opt_u32(ctx, argv[0], "capacity", &cap)))
        return JS_EXCEPTION;
    if (cap > DYN_DS_MAX_ITEMS)
        return JS_ThrowRangeError(ctx, "capacity must be <= %u", DYN_DS_MAX_ITEMS);
    w = sdb_ih_new(max);
    if (!w)
        return ds2_oom(ctx);
    if (cap && dyn_iheap_reserve(&w->q, cap) < 0) {
        sdb_ih_free(w);
        return ds2_oom(ctx);
    }
    return dyn_plain_wrap(ctx, new_target, sdb_ih_class_id, w, sdb_ih_free);
}

static JSValue sdb_ih_push(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    sdb_ih_w* w;
    uint32_t id;
    double p;
    (void)argc;
    if (sdb_u32_arg(ctx, argv[0], "id", &id) || sdb_num_arg(ctx, argv[1], "priority", &p))
        return JS_EXCEPTION;
    w = (sdb_ih_w*)dyn_plain_get(ctx, this_val, sdb_ih_class_id);
    if (!w)
        return JS_EXCEPTION;
    if (dyn_iheap_push(&w->q, id, p) < 0)
        return ds2_oom(ctx);
    return JS_DupValue(ctx, this_val);
}

static JSValue sdb_ih_push_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    sdb_ih_w* w;
    uint32_t *ids, n, np;
    double* ps;
    int64_t bad;
    (void)argc;
    if (ds_u32_source(ctx, argv[0], "pushMany ids", &ids, &n))
        return JS_EXCEPTION;
    if (ds_f64_source(ctx, argv[1], "pushMany priorities", &ps, &np)) {
        dyn_ds_free(ids);
        return JS_EXCEPTION;
    }
    if (n != np) {
        dyn_ds_free(ids);
        dyn_ds_free(ps);
        return JS_ThrowRangeError(ctx, "pushMany: %u ids but %u priorities", (unsigned)n, (unsigned)np);
    }
    if ((bad = dyn_f64_find_nan(ps, n)) >= 0) {
        dyn_ds_free(ids);
        dyn_ds_free(ps);
        return JS_ThrowTypeError(ctx, "pushMany: priority %u is NaN", (unsigned)bad);
    }
    w = (sdb_ih_w*)dyn_plain_get(ctx, this_val, sdb_ih_class_id);
    if (w && dyn_iheap_build(&w->q, ids, ps, n) < 0) {
        dyn_ds_free(ids);
        dyn_ds_free(ps);
        return ds2_oom(ctx);
    }
    dyn_ds_free(ids);
    dyn_ds_free(ps);
    return w ? JS_DupValue(ctx, this_val) : JS_EXCEPTION;
}

static JSValue sdb_ih_id_op(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    sdb_ih_w* w;
    uint32_t id;
    double p;
    (void)argc;
    if (sdb_u32_arg(ctx, argv[0], "id", &id))
        return JS_EXCEPTION;
    w = (sdb_ih_w*)dyn_plain_get(ctx, this_val, sdb_ih_class_id);
    if (!w)
        return JS_EXCEPTION;
    if (magic == 0)
        return dyn_iheap_priority(&w->q, id, &p) ? JS_NewFloat64(ctx, p) : JS_UNDEFINED;
    if (magic == 1)
        return JS_NewBool(ctx, dyn_iheap_priority(&w->q, id, NULL));
    return JS_NewBool(ctx, dyn_iheap_delete(&w->q, id));
}

static JSValue sdb_ih_top(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    sdb_ih_w* w = (sdb_ih_w*)dyn_plain_get(ctx, this_val, sdb_ih_class_id);
    uint32_t id;
    double p;
    (void)argc;
    (void)argv;
    if (!w)
        return JS_EXCEPTION;
    if (!(magic == 1 || magic == 2 ? dyn_iheap_peek(&w->q, &id, &p) : dyn_iheap_pop(&w->q, &id, &p)))
        return JS_UNDEFINED;
    if (magic == 2)
        return JS_NewFloat64(ctx, p);
    if (magic == 3)
        return sdb_pair(ctx, JS_NewInt64(ctx, id), JS_NewFloat64(ctx, p));
    return JS_NewInt64(ctx, id);
}

static JSValue sdb_ih_drain(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    sdb_ih_w* w;
    double lim;
    uint32_t cap = UINT32_MAX, *buf;
    int64_t n;
    JSValue out;
    if (sdb_num_arg(ctx, argv[0], "limit", &lim))
        return JS_EXCEPTION;
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && sdb_u32_arg(ctx, argv[1], "max", &cap))
        return JS_EXCEPTION;
    w = (sdb_ih_w*)dyn_plain_get(ctx, this_val, sdb_ih_class_id);
    if (!w)
        return JS_EXCEPTION;
    n = dyn_iheap_pop_until(&w->q, lim, cap, &buf);
    if (n < 0)
        return ds2_oom(ctx);
    out = sdb_typed_out(ctx, buf, (uint32_t)n, JS_TYPED_ARRAY_UINT32);
    dyn_ds_free(buf);
    return out;
}

static JSValue sdb_ih_clear(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    sdb_ih_w* w = (sdb_ih_w*)dyn_plain_get(ctx, this_val, sdb_ih_class_id);
    (void)argc;
    (void)argv;
    if (!w)
        return JS_EXCEPTION;
    dyn_iheap_clear(&w->q);
    return JS_UNDEFINED;
}

static JSValue sdb_ih_getter(JSContext* ctx, JSValueConst this_val, int magic)
{
    sdb_ih_w* w = (sdb_ih_w*)dyn_plain_get(ctx, this_val, sdb_ih_class_id);
    if (!w)
        return JS_EXCEPTION;
    return magic ? JS_NewBool(ctx, w->q.max) : JS_NewInt64(ctx, w->q.n);
}

static int sdb_ih_pairs(JSContext* ctx, JSValueConst a, JSValueConst b, const char* what, uint32_t** ids, double** ps, uint32_t* pn)
{
    uint32_t n, np;
    int64_t bad;
    if (ds_u32_source(ctx, a, what, ids, &n))
        return -1;
    if (ds_f64_source(ctx, b, what, ps, &np)) {
        dyn_ds_free(*ids);
        return -1;
    }
    if (n != np) {
        dyn_ds_free(*ids);
        dyn_ds_free(*ps);
        JS_ThrowRangeError(ctx, "%s: %u ids but %u priorities", what, (unsigned)n, (unsigned)np);
        return -1;
    }
    if ((bad = dyn_f64_find_nan(*ps, n)) >= 0) {
        dyn_ds_free(*ids);
        dyn_ds_free(*ps);
        JS_ThrowTypeError(ctx, "%s: priority %u is NaN", what, (unsigned)bad);
        return -1;
    }
    *pn = n;
    return 0;
}

static JSValue sdb_ih_update_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    sdb_ih_w* w;
    uint32_t *ids, n;
    double* ps;
    int64_t changed = 0;
    (void)argc;
    if (sdb_ih_pairs(ctx, argv[0], argv[1], magic ? "decreaseKeyMany" : "updateMany", &ids, &ps, &n))
        return JS_EXCEPTION;
    w = (sdb_ih_w*)dyn_plain_get(ctx, this_val, sdb_ih_class_id);
    if (w)
        changed = dyn_iheap_update_many(&w->q, ids, ps, n, magic ? DYN_IHEAP_DECREASE : DYN_IHEAP_UPDATE);
    dyn_ds_free(ids);
    dyn_ds_free(ps);
    if (changed < 0)
        return ds2_oom(ctx);
    return w ? JS_NewInt64(ctx, changed) : JS_EXCEPTION;
}

static JSValue sdb_ih_id_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    sdb_ih_w* w;
    uint32_t *ids, n, cnt;
    void* out;
    JSValue r;
    (void)argc;
    if (ds_u32_source(ctx, argv[0], magic == 0 ? "hasMany" : magic == 1 ? "priorityMany" : "deleteMany", &ids, &n))
        return JS_EXCEPTION;
    w = (sdb_ih_w*)dyn_plain_get(ctx, this_val, sdb_ih_class_id);
    if (!w) {
        dyn_ds_free(ids);
        return JS_EXCEPTION;
    }
    if (magic == 2) {
        cnt = dyn_iheap_delete_many(&w->q, ids, n);
        dyn_ds_free(ids);
        return JS_NewInt64(ctx, cnt);
    }
    out = dyn_ds_malloc((magic == 1 ? sizeof(double) : 1) * ((size_t)n + 1));
    if (!out) {
        dyn_ds_free(ids);
        return ds2_oom(ctx);
    }
    if (magic == 0)
        dyn_iheap_has_many(&w->q, ids, n, (uint8_t*)out);
    else
        dyn_iheap_priority_many(&w->q, ids, n, (double*)out);
    dyn_ds_free(ids);
    r = sdb_typed_out(ctx, out, n, magic == 0 ? JS_TYPED_ARRAY_UINT8 : JS_TYPED_ARRAY_FLOAT64);
    dyn_ds_free(out);
    return r;
}

static JSValue sdb_ih_pop_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    sdb_ih_w* w;
    uint32_t want, n, *buf;
    JSValue r;
    if (ds_count_arg(ctx, argc, argv, 0, "count", &want) < 0)
        return JS_EXCEPTION;
    w = (sdb_ih_w*)dyn_plain_get(ctx, this_val, sdb_ih_class_id);
    if (!w)
        return JS_EXCEPTION;
    n = want < w->q.n ? want : w->q.n;
    buf = (uint32_t*)dyn_ds_malloc(sizeof(uint32_t) * ((size_t)n + 1));
    if (!buf)
        return ds2_oom(ctx);
    n = dyn_iheap_pop_many(&w->q, n, buf, NULL);
    r = sdb_typed_out(ctx, buf, n, JS_TYPED_ARRAY_UINT32);
    dyn_ds_free(buf);
    return r;
}

static JSValue sdb_ih_drain_into(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    sdb_ih_w* w;
    ds_tdest ti, tp;
    int has_p = argc > 1 && !JS_IsUndefined(argv[1]);
    if (ds_tdest_open(ctx, argv[0], "drainInto ids", 0, &ti) < 0)
        return JS_EXCEPTION;
    if (has_p && ds_tdest_open(ctx, argv[1], "drainInto priorities", 0, &tp) < 0)
        return JS_EXCEPTION;
    w = (sdb_ih_w*)dyn_plain_get(ctx, this_val, sdb_ih_class_id);
    if (!w)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, (int64_t)dyn_iheap_drain_typed(&w->q, &ti, has_p ? &tp : NULL));
}

static JSValue sdb_ih_top_n(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    sdb_ih_w* w;
    uint32_t k, *ids, *scratch, got;
    JSValue r;
    if (ds_count_arg(ctx, argc, argv, 0, "k", &k) < 0)
        return JS_EXCEPTION;
    w = (sdb_ih_w*)dyn_plain_get(ctx, this_val, sdb_ih_class_id);
    if (!w)
        return JS_EXCEPTION;
    if (k > w->q.n)
        k = w->q.n;
    ids = (uint32_t*)dyn_ds_malloc(sizeof(uint32_t) * ((size_t)k + 1));
    scratch = (uint32_t*)dyn_ds_malloc(sizeof(uint32_t) * ((size_t)k * 2 + 2));
    if (!ids || !scratch) {
        dyn_ds_free(ids);
        dyn_ds_free(scratch);
        return ds2_oom(ctx);
    }
    got = dyn_iheap_top_n(&w->q, k, ids, NULL, scratch);
    dyn_ds_free(scratch);
    r = sdb_typed_out(ctx, ids, got, JS_TYPED_ARRAY_UINT32);
    dyn_ds_free(ids);
    return r;
}

static JSValue sdb_ih_snapshot(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    sdb_ih_w* w = (sdb_ih_w*)dyn_plain_get(ctx, this_val, sdb_ih_class_id);
    JSValue* vals;
    uint32_t *ids, n, i;
    double* ps;
    (void)argc;
    (void)argv;
    if (!w)
        return JS_EXCEPTION;
    n = w->q.n;
    ids = (uint32_t*)dyn_ds_malloc(sizeof(uint32_t) * ((size_t)n + 1));
    if (!ids)
        return ds2_oom(ctx);
    ps = (double*)dyn_ds_malloc(sizeof(double) * ((size_t)n + 1));
    vals = ps ? ds_vals_alloc(ctx, n) : NULL;
    if (!vals) {
        dyn_ds_free(ids);
        dyn_ds_free(ps);
        return ps ? JS_EXCEPTION : ds2_oom(ctx);
    }
    dyn_iheap_copy(&w->q, ids, ps);
    for (i = 0; i < n; i++) {
        vals[i] = magic == 0 ? JS_NewInt64(ctx, ids[i]) : magic == 1 ? JS_NewFloat64(ctx, ps[i]) : sdb_pair(ctx, JS_NewInt64(ctx, ids[i]), JS_NewFloat64(ctx, ps[i]));
        if (JS_IsException(vals[i])) {
            ds_vals_free(ctx, vals, i);
            dyn_ds_free(ids);
            dyn_ds_free(ps);
            return JS_EXCEPTION;
        }
    }
    dyn_ds_free(ids);
    dyn_ds_free(ps);
    return ds_iter_take(ctx, vals, n);
}

static JSValue sdb_ih_misc(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    sdb_ih_w* w = (sdb_ih_w*)dyn_plain_get(ctx, this_val, sdb_ih_class_id);
    (void)argc;
    (void)argv;
    if (!w)
        return JS_EXCEPTION;
    dyn_iheap_shrink(&w->q);
    return JS_DupValue(ctx, this_val);
}

static JSValue sdb_ih_clone(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    sdb_ih_w *w, *c;
    (void)argc;
    (void)argv;
    w = (sdb_ih_w*)dyn_plain_get(ctx, this_val, sdb_ih_class_id);
    if (!w)
        return JS_EXCEPTION;
    c = sdb_ih_new(w->q.max);
    if (!c || dyn_iheap_clone(&c->q, &w->q) < 0) {
        sdb_ih_free(c);
        return ds2_oom(ctx);
    }
    return dyn_plain_wrap(ctx, JS_UNDEFINED, sdb_ih_class_id, c, sdb_ih_free);
}

static JSValue sdb_ih_equals(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    sdb_ih_w *w, *o;
    (void)argc;
    w = (sdb_ih_w*)dyn_plain_get(ctx, this_val, sdb_ih_class_id);
    if (!w)
        return JS_EXCEPTION;
    if (!ds_same_class(ctx, argv[0], sdb_ih_class_id, (void**)&o))
        return JS_FALSE;
    return JS_NewBool(ctx, dyn_iheap_equal(&w->q, &o->q));
}

static JSValue sdb_ih_bytes(JSContext* ctx, JSValueConst this_val)
{
    sdb_ih_w* w = (sdb_ih_w*)dyn_plain_get(ctx, this_val, sdb_ih_class_id);
    if (!w)
        return JS_EXCEPTION;
    return ds_bytes_js(ctx, sizeof(*w) + dyn_iheap_bytes(&w->q));
}

JSValue sdb_ih_from(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    sdb_ih_w* h;
    uint32_t *ids, n;
    double* ps;
    int max = 0;
    (void)this_val;
    if (sdb_ih_pairs(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, argc > 1 ? argv[1] : JS_UNDEFINED, "IndexedHeap.from", &ids, &ps, &n))
        return JS_EXCEPTION;
    if (argc > 2 && sdb_opt_bool(ctx, argv[2], "max", &max)) {
        dyn_ds_free(ids);
        dyn_ds_free(ps);
        return JS_EXCEPTION;
    }
    h = sdb_ih_new(max);
    if (!h || dyn_iheap_build(&h->q, ids, ps, n) < 0) {
        sdb_ih_free(h);
        dyn_ds_free(ids);
        dyn_ds_free(ps);
        return ds2_oom(ctx);
    }
    dyn_ds_free(ids);
    dyn_ds_free(ps);
    return dyn_plain_wrap(ctx, JS_UNDEFINED, sdb_ih_class_id, h, sdb_ih_free);
}

const JSCFunctionListEntry sdb_ih_proto[] = {
    JS_CFUNC_DEF("push", 2, sdb_ih_push),
    JS_CFUNC_DEF("pushMany", 2, sdb_ih_push_many),
    JS_CFUNC_MAGIC_DEF("priority", 1, sdb_ih_id_op, 0),
    JS_CFUNC_MAGIC_DEF("has", 1, sdb_ih_id_op, 1),
    JS_CFUNC_MAGIC_DEF("delete", 1, sdb_ih_id_op, 2),
    JS_CFUNC_MAGIC_DEF("pop", 0, sdb_ih_top, 0),
    JS_CFUNC_MAGIC_DEF("peek", 0, sdb_ih_top, 1),
    JS_CFUNC_MAGIC_DEF("peekPriority", 0, sdb_ih_top, 2),
    JS_CFUNC_MAGIC_DEF("popEntry", 0, sdb_ih_top, 3),
    JS_CFUNC_DEF("popUntil", 1, sdb_ih_drain),
    JS_CFUNC_DEF("clear", 0, sdb_ih_clear),
    JS_CGETSET_MAGIC_DEF("size", sdb_ih_getter, NULL, 0),
    JS_CGETSET_MAGIC_DEF("isMax", sdb_ih_getter, NULL, 1),
    JS_CGETSET_DEF("bytes", sdb_ih_bytes, NULL),
    JS_CFUNC_MAGIC_DEF("updateMany", 2, sdb_ih_update_many, 0),
    JS_CFUNC_MAGIC_DEF("decreaseKeyMany", 2, sdb_ih_update_many, 1),
    JS_CFUNC_MAGIC_DEF("hasMany", 1, sdb_ih_id_many, 0),
    JS_CFUNC_MAGIC_DEF("priorityMany", 1, sdb_ih_id_many, 1),
    JS_CFUNC_MAGIC_DEF("deleteMany", 1, sdb_ih_id_many, 2),
    JS_CFUNC_DEF("popMany", 1, sdb_ih_pop_many),
    JS_CFUNC_DEF("drainInto", 2, sdb_ih_drain_into),
    JS_CFUNC_DEF("topN", 1, sdb_ih_top_n),
    JS_CFUNC_MAGIC_DEF("keys", 0, sdb_ih_snapshot, 0),
    JS_CFUNC_MAGIC_DEF("values", 0, sdb_ih_snapshot, 1),
    JS_CFUNC_MAGIC_DEF("entries", 0, sdb_ih_snapshot, 2),
    JS_CFUNC_MAGIC_DEF("[Symbol.iterator]", 0, sdb_ih_snapshot, 2),
    JS_CFUNC_DEF("shrinkToFit", 0, sdb_ih_misc),
    JS_CFUNC_DEF("clone", 0, sdb_ih_clone),
    JS_CFUNC_DEF("equals", 1, sdb_ih_equals),
};
int sdb_ih_write(JSContext* ctx, dyn_ser_t* w, JSValueConst obj)
{
    sdb_ih_w* h = JS_GetOpaque(obj, sdb_ih_class_id);
    uint32_t i, n = h->q.n, *ids;
    double* ps;
    int rc = 0;
    (void)ctx;
    if (dyn_ser_u8(w, (uint8_t)h->q.max) < 0 || dyn_ser_u32(w, n) < 0)
        return -1;
    ids = (uint32_t*)dyn_ds_malloc(sizeof(uint32_t) * ((size_t)n + 1));
    ps = ids ? (double*)dyn_ds_malloc(sizeof(double) * ((size_t)n + 1)) : NULL;
    if (!ps) {
        dyn_ds_free(ids);
        return -1;
    }
    dyn_iheap_copy(&h->q, ids, ps);
    for (i = 0; i < n && rc == 0; i++)
        if (dyn_ser_u32(w, ids[i]) < 0 || dyn_ser_f64(w, ps[i]) < 0)
            rc = -1;
    dyn_ds_free(ids);
    dyn_ds_free(ps);
    return rc;
}

JSValue sdb_ih_read(JSContext* ctx, dyn_de_t* r, JSValueConst opts)
{
    uint8_t mx = dyn_de_u8(r);
    uint32_t n, i, *ids;
    double* ps;
    sdb_ih_w* h;
    int rc;
    (void)opts;
    if (!dyn_de_ok(r) || mx > 1 || dyn_de_count(r, &n, 12) < 0 || dyn_de_charge(r, (uint64_t)n * 40) < 0)
        return sdb_bad(ctx);
    ids = (uint32_t*)dyn_ds_malloc(sizeof(uint32_t) * ((size_t)n + 1));
    ps = ids ? (double*)dyn_ds_malloc(sizeof(double) * ((size_t)n + 1)) : NULL;
    h = ps ? sdb_ih_new(mx) : NULL;
    if (!h) {
        dyn_ds_free(ids);
        dyn_ds_free(ps);
        return ds2_oom(ctx);
    }
    for (i = 0; i < n; i++) {
        ids[i] = dyn_de_u32(r);
        ps[i] = dyn_de_f64(r);
    }
    rc = dyn_de_ok(r) ? dyn_iheap_load(&h->q, ids, ps, n) : -2;
    dyn_ds_free(ids);
    dyn_ds_free(ps);
    if (rc < 0) {
        sdb_ih_free(h);
        return rc == -1 ? ds2_oom(ctx) : sdb_bad(ctx);
    }
    return dyn_plain_wrap(ctx, JS_UNDEFINED, sdb_ih_class_id, h, sdb_ih_free);
}

#endif
