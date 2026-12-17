#include "structures-internal.h"
#include "core/ds/ds-topk.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_STRUCTURES)

typedef struct {
    dyn_topk_t t;
} sdb_tk_w;

JSClassID sdb_tk_class_id;

static void sdb_tk_free(void* native)
{
    sdb_tk_w* w = (sdb_tk_w*)native;
    if (!w)
        return;
    dyn_topk_free(&w->t);
    dyn_ds_free(w);
}

static void sdb_tk_finalizer(JSRuntime* rt, JSValue val)
{
    (void)rt;
    sdb_tk_free(JS_GetOpaque(val, sdb_tk_class_id));
}

const JSClassDef sdb_tk_class = {
    "TopK",
    .finalizer = sdb_tk_finalizer,
};

static JSValue sdb_tk_err(JSContext* ctx, const char* what, int rc)
{
    switch (rc) {
    case DYN_TOPK_ENOMEM:
        return ds2_oom(ctx);
    case DYN_TOPK_EOVERFLOW:
        return JS_ThrowRangeError(ctx, "%s: the total would overflow", what);
    case DYN_TOPK_ESELF:
        return JS_ThrowTypeError(ctx, "%s: cannot merge a TopK into itself", what);
    case DYN_TOPK_EK:
        return JS_ThrowTypeError(ctx, "%s requires equal k", what);
    default:
        return JS_ThrowRangeError(ctx, "%s: count must be a positive finite number", what);
    }
}

static JSValue sdb_tk_wrap(JSContext* ctx, JSValueConst new_target, sdb_tk_w* w)
{
    return dyn_plain_wrap(ctx, new_target, sdb_tk_class_id, w, sdb_tk_free);
}

JSValue sdb_tk_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    sdb_tk_w* w;
    uint32_t k;
    uint64_t seed;
    (void)argc;
    if (dyn_size_arg(ctx, argv[0], DYN_TOPK_MAX_K, &k))
        return JS_EXCEPTION;
    if (k == 0)
        return JS_ThrowRangeError(ctx, "k must be at least 1");
    if (ds_sketch_default_seed(ctx, "TopK", &seed) < 0)
        return JS_EXCEPTION;
    w = (sdb_tk_w*)dyn_ds_calloc(1, sizeof(*w));
    if (!w)
        return ds2_oom(ctx);
    if (dyn_topk_init(&w->t, k, seed)) {
        dyn_ds_free(w);
        return ds2_oom(ctx);
    }
    return sdb_tk_wrap(ctx, new_target, w);
}

static JSValue sdb_tk_add(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    sdb_tk_w* w;
    ds2_str k;
    double c = 1;
    char* ev;
    size_t evn = 0;
    int rc;
    JSValue r = JS_UNDEFINED;
    const dyn_topk_slot* vs;
    uint64_t h;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (JS_ToFloat64(ctx, &c, argv[1]))
            return JS_EXCEPTION;
        if (!(c > 0) || !isfinite(c))
            return JS_ThrowRangeError(ctx, "count must be a positive finite number");
    }
    if (ds2_str_get(ctx, &k, argv[0]))
        return JS_EXCEPTION;
    w = (sdb_tk_w*)dyn_plain_get(ctx, this_val, sdb_tk_class_id);
    if (!w) {
        ds2_str_release(ctx, &k);
        return JS_EXCEPTION;
    }
    h = dyn_topk_key_hash(&w->t, k.p, k.n);
    vs = dyn_topk_victim(&w->t, k.p, k.n, h);
    if (vs) {
        r = JS_NewStringLenWtf8(ctx, vs->key, vs->klen);
        if (JS_IsException(r)) {
            ds2_str_release(ctx, &k);
            return r;
        }
    }
    rc = dyn_topk_add_hashed(&w->t, k.p, k.n, h, c, &ev, &evn);
    ds2_str_release(ctx, &k);
    dyn_ds_free(ev);
    if (rc) {
        JS_FreeValue(ctx, r);
        return sdb_tk_err(ctx, "add", rc);
    }
    return r;
}

static JSValue sdb_tk_add_many(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    sdb_tk_w* w;
    dyn_ds_keybuf kb;
    double* counts = NULL;
    uint32_t m, done = 0;
    int rc = 0;
    if (ds_keys_collect(ctx, argv[0], "addMany", &kb) < 0)
        return JS_EXCEPTION;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (ds_f64_source(ctx, argv[1], "addMany counts", &counts, &m) < 0) {
            dyn_ds_keybuf_free(&kb);
            return JS_EXCEPTION;
        }
        if (m != kb.n) {
            dyn_ds_keybuf_free(&kb);
            dyn_ds_free(counts);
            return JS_ThrowRangeError(ctx, "addMany: %u keys but %u counts", (unsigned)kb.n, (unsigned)m);
        }
    }
    w = (sdb_tk_w*)dyn_plain_get(ctx, this_val, sdb_tk_class_id);
    if (w)
        rc = dyn_topk_add_many(&w->t, kb.buf, kb.off, counts, kb.n, &done);
    dyn_ds_keybuf_free(&kb);
    dyn_ds_free(counts);
    if (!w)
        return JS_EXCEPTION;
    if (rc == DYN_TOPK_EINVAL)
        return JS_ThrowRangeError(ctx, "addMany: counts[%u] must be a positive finite number", (unsigned)done);
    if (rc)
        return sdb_tk_err(ctx, "addMany", rc);
    return JS_DupValue(ctx, this_val);
}

static JSValue sdb_tk_query(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    sdb_tk_w* w;
    ds2_str k;
    const dyn_topk_slot* s;
    (void)argc;
    if (ds2_str_get(ctx, &k, argv[0]))
        return JS_EXCEPTION;
    w = (sdb_tk_w*)dyn_plain_get(ctx, this_val, sdb_tk_class_id);
    if (!w) {
        ds2_str_release(ctx, &k);
        return JS_EXCEPTION;
    }
    s = dyn_topk_find(&w->t, k.p, k.n);
    ds2_str_release(ctx, &k);
    if (magic == 1)
        return JS_NewBool(ctx, s != NULL);
    if (magic == 2)
        return s ? JS_NewFloat64(ctx, s->err) : JS_UNDEFINED;
    return JS_NewFloat64(ctx, s ? s->count : 0);
}

static JSValue sdb_tk_query_many(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    sdb_tk_w* w;
    dyn_ds_keybuf kb;
    void* out;
    JSValue r;
    (void)argc;
    if (ds_keys_collect(ctx, argv[0], magic ? "hasMany" : "countMany", &kb) < 0)
        return JS_EXCEPTION;
    out = dyn_ds_malloc((magic ? 1 : sizeof(double)) * ((size_t)kb.n + 1));
    if (!out) {
        dyn_ds_keybuf_free(&kb);
        return ds2_oom(ctx);
    }
    w = (sdb_tk_w*)dyn_plain_get(ctx, this_val, sdb_tk_class_id);
    if (w)
        dyn_topk_query_many(&w->t, kb.buf, kb.off, kb.n, magic ? NULL : (double*)out, magic ? (uint8_t*)out : NULL);
    r = w ? sdb_typed_out(ctx, out, kb.n, magic ? JS_TYPED_ARRAY_UINT8 : JS_TYPED_ARRAY_FLOAT64) : JS_EXCEPTION;
    dyn_ds_keybuf_free(&kb);
    dyn_ds_free(out);
    return r;
}

static JSValue sdb_tk_list(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    sdb_tk_w* w = (sdb_tk_w*)dyn_plain_get(ctx, this_val, sdb_tk_class_id);
    uint32_t *ord, i, out = 0;
    JSValue arr;
    (void)argc;
    (void)argv;
    if (!w)
        return JS_EXCEPTION;
    ord = (uint32_t*)dyn_ds_malloc(sizeof(uint32_t) * ((size_t)w->t.n + 1));
    if (!ord || dyn_topk_sorted(&w->t, ord) < 0) {
        dyn_ds_free(ord);
        return ds2_oom(ctx);
    }
    arr = JS_NewArray(ctx);
    for (i = 0; i < w->t.n && !JS_IsException(arr); i++) {
        const dyn_topk_slot* s = &w->t.s[ord[i]];
        JSValue item = JS_NewArray(ctx);
        uint32_t j = 0;
        int bad = JS_IsException(item) || sdb_push(ctx, item, &j, JS_NewStringLenWtf8(ctx, s->key, s->klen)) < 0
            || sdb_push(ctx, item, &j, JS_NewFloat64(ctx, s->count)) < 0
            || sdb_push(ctx, item, &j, JS_NewFloat64(ctx, s->err)) < 0;
        if (bad)
            JS_FreeValue(ctx, item);
        if (bad || sdb_push(ctx, arr, &out, item) < 0) {
            JS_FreeValue(ctx, arr);
            arr = JS_EXCEPTION;
        }
    }
    dyn_ds_free(ord);
    return arr;
}

static JSValue sdb_tk_merge(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    sdb_tk_w *w, *o;
    int rc;
    (void)argc;
    o = (sdb_tk_w*)JS_GetOpaque2(ctx, argv[0], sdb_tk_class_id);
    if (!o)
        return JS_EXCEPTION;
    w = (sdb_tk_w*)dyn_plain_get(ctx, this_val, sdb_tk_class_id);
    if (!w)
        return JS_EXCEPTION;
    rc = dyn_topk_merge(&w->t, &o->t);
    if (rc)
        return sdb_tk_err(ctx, "merge", rc);
    return JS_DupValue(ctx, this_val);
}

static JSValue sdb_tk_misc(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    sdb_tk_w *w, *o, *c;
    uint64_t seed = 0;
    (void)argc;
    if (magic == 1 && ds_sketch_default_seed(ctx, "TopK", &seed) < 0)
        return JS_EXCEPTION;
    w = (sdb_tk_w*)dyn_plain_get(ctx, this_val, sdb_tk_class_id);
    if (!w)
        return JS_EXCEPTION;
    switch (magic) {
    case 0:
        dyn_topk_clear(&w->t);
        return JS_DupValue(ctx, this_val);
    case 1:
        c = (sdb_tk_w*)dyn_ds_calloc(1, sizeof(*c));
        if (!c)
            return ds2_oom(ctx);
        if (dyn_topk_clone(&c->t, &w->t, seed)) {
            dyn_ds_free(c);
            return ds2_oom(ctx);
        }
        return sdb_tk_wrap(ctx, JS_UNDEFINED, c);
    default:
        if (!ds_same_class(ctx, argv[0], sdb_tk_class_id, (void**)&o))
            return JS_FALSE;
        return JS_NewBool(ctx, dyn_topk_equals(&w->t, &o->t));
    }
}

static JSValue sdb_tk_copy_into(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uint32_t start, n;
    dyn_tview_t d;
    sdb_tk_w* w;
    if (ds_copy_args(ctx, argc, argv, &start, &d) < 0)
        return JS_EXCEPTION;
    w = (sdb_tk_w*)dyn_plain_get(ctx, this_val, sdb_tk_class_id);
    if (!w)
        return JS_EXCEPTION;
    if (dyn_topk_copy_into(&w->t, start, &d, &n))
        return ds2_oom(ctx);
    return JS_NewInt64(ctx, n);
}

static JSValue sdb_tk_getter(JSContext* ctx, JSValueConst this_val, int magic)
{
    sdb_tk_w* w = (sdb_tk_w*)dyn_plain_get(ctx, this_val, sdb_tk_class_id);
    if (!w)
        return JS_EXCEPTION;
    switch (magic) {
    case 0:
        return JS_NewInt64(ctx, w->t.k);
    case 1:
        return JS_NewInt64(ctx, w->t.n);
    case 2:
        return JS_NewFloat64(ctx, w->t.total);
    default:
        return JS_NewInt64(ctx, (int64_t)dyn_topk_bytes(&w->t));
    }
}

const JSCFunctionListEntry sdb_tk_proto[] = {
    JS_CFUNC_DEF("add", 1, sdb_tk_add),
    JS_CFUNC_DEF("addMany", 1, sdb_tk_add_many),
    JS_CFUNC_MAGIC_DEF("count", 1, sdb_tk_query, 0),
    JS_CFUNC_MAGIC_DEF("has", 1, sdb_tk_query, 1),
    JS_CFUNC_MAGIC_DEF("error", 1, sdb_tk_query, 2),
    JS_CFUNC_MAGIC_DEF("countMany", 1, sdb_tk_query_many, 0),
    JS_CFUNC_MAGIC_DEF("hasMany", 1, sdb_tk_query_many, 1),
    JS_CFUNC_DEF("list", 0, sdb_tk_list),
    JS_CFUNC_DEF("merge", 1, sdb_tk_merge),
    JS_CFUNC_MAGIC_DEF("clear", 0, sdb_tk_misc, 0),
    JS_CFUNC_MAGIC_DEF("clone", 0, sdb_tk_misc, 1),
    JS_CFUNC_MAGIC_DEF("equals", 1, sdb_tk_misc, 2),
    JS_CFUNC_DEF("copyInto", 1, sdb_tk_copy_into),
    JS_CGETSET_MAGIC_DEF("k", sdb_tk_getter, NULL, 0),
    JS_CGETSET_MAGIC_DEF("size", sdb_tk_getter, NULL, 1),
    JS_CGETSET_MAGIC_DEF("total", sdb_tk_getter, NULL, 2),
    JS_CGETSET_MAGIC_DEF("bytes", sdb_tk_getter, NULL, 3),
};

int sdb_tk_write(JSContext* ctx, dyn_ser_t* w, JSValueConst obj)
{
    sdb_tk_w* t = (sdb_tk_w*)JS_GetOpaque(obj, sdb_tk_class_id);
    dyn_ds_sink sink = ds_sink_of(w);
    (void)ctx;
    if (!t)
        return -1;
    return dyn_topk_encode(&t->t, &sink);
}

JSValue sdb_tk_read(JSContext* ctx, dyn_de_t* r, JSValueConst opts)
{
    dyn_ds_source src = ds_source_of(r);
    sdb_tk_w* t;
    uint64_t seed;
    int rc;
    (void)opts;
    if (ds_sketch_default_seed(ctx, "TopK", &seed) < 0)
        return JS_EXCEPTION;
    t = (sdb_tk_w*)dyn_ds_calloc(1, sizeof(*t));
    if (!t)
        return ds2_oom(ctx);
    rc = dyn_topk_decode(&t->t, &src, seed);
    if (rc == 0 && dyn_de_ok(r))
        return sdb_tk_wrap(ctx, JS_UNDEFINED, t);
    sdb_tk_free(t);
    if (rc == -2)
        return ds2_oom(ctx);
    return sdb_bad(ctx);
}

#endif
