#include "structures-internal.h"
#include "core/ds/ds-tdigest.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_STRUCTURES)

typedef struct {
    dyn_tdigest_t t;
} sdb_td_w;

JSClassID sdb_td_class_id;

static void sdb_td_free(void* native)
{
    sdb_td_w* w = (sdb_td_w*)native;
    if (!w)
        return;
    dyn_tdigest_free(&w->t);
    dyn_ds_free(w);
}

static void sdb_td_finalizer(JSRuntime* rt, JSValue val)
{
    (void)rt;
    sdb_td_free(JS_GetOpaque(val, sdb_td_class_id));
}

const JSClassDef sdb_td_class = {
    "TDigest",
    .finalizer = sdb_td_finalizer,
};

static JSValue sdb_td_err(JSContext* ctx, const char* what, int rc, uint32_t at)
{
    if (rc == DYN_TDIGEST_ENOMEM)
        return ds2_oom(ctx);
    if (rc == DYN_TDIGEST_EOVERFLOW && at == UINT32_MAX)
        return JS_ThrowRangeError(ctx, "%s: the total weight would pass 2^1023 or the weighted sum would overflow", what);
    if (rc == DYN_TDIGEST_EOVERFLOW)
        return JS_ThrowRangeError(ctx, "%s: the total weight would pass 2^1023 or the weighted sum would overflow at element %u", what, (unsigned)at);
    return JS_ThrowRangeError(ctx, "%s: element %u needs a finite value and a positive finite weight", what, (unsigned)at);
}

static JSValue sdb_td_wrap(JSContext* ctx, JSValueConst new_target, sdb_td_w* w)
{
    return dyn_plain_wrap(ctx, new_target, sdb_td_class_id, w, sdb_td_free);
}

JSValue sdb_td_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    sdb_td_w* w;
    double d = 100;
    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (JS_ToFloat64(ctx, &d, argv[0]))
            return JS_EXCEPTION;
        if (!(d >= DYN_TDIGEST_MIN_DELTA && d <= DYN_TDIGEST_MAX_DELTA))
            return JS_ThrowRangeError(ctx, "compression must be in %g..%g", DYN_TDIGEST_MIN_DELTA, DYN_TDIGEST_MAX_DELTA);
    }
    w = (sdb_td_w*)dyn_ds_calloc(1, sizeof(*w));
    if (!w)
        return ds2_oom(ctx);
    if (dyn_tdigest_init(&w->t, d) < 0) {
        dyn_ds_free(w);
        return ds2_oom(ctx);
    }
    return sdb_td_wrap(ctx, new_target, w);
}

static JSValue sdb_td_add(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    sdb_td_w* w;
    double x, wt = 1;
    int rc;
    if (JS_ToFloat64(ctx, &x, argv[0]))
        return JS_EXCEPTION;
    if (!isfinite(x))
        return JS_ThrowRangeError(ctx, "value must be a finite number");
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (JS_ToFloat64(ctx, &wt, argv[1]))
            return JS_EXCEPTION;
        if (!(wt > 0) || !isfinite(wt))
            return JS_ThrowRangeError(ctx, "weight must be a positive finite number");
    }
    w = (sdb_td_w*)dyn_plain_get(ctx, this_val, sdb_td_class_id);
    if (!w)
        return JS_EXCEPTION;
    rc = dyn_tdigest_add(&w->t, x, wt);
    if (rc)
        return sdb_td_err(ctx, "add", rc, UINT32_MAX);
    return JS_DupValue(ctx, this_val);
}

static JSValue sdb_td_add_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    sdb_td_w* w;
    double *v, *wt = NULL;
    uint32_t n, m, bad;
    int rc;
    if (ds_f64_source(ctx, argv[0], "addMany", &v, &n))
        return JS_EXCEPTION;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (ds_f64_source(ctx, argv[1], "addMany weights", &wt, &m)) {
            dyn_ds_free(v);
            return JS_EXCEPTION;
        }
        if (m != n) {
            dyn_ds_free(v);
            dyn_ds_free(wt);
            return JS_ThrowRangeError(ctx, "addMany: %u values but %u weights", (unsigned)n, (unsigned)m);
        }
    }
    w = (sdb_td_w*)dyn_plain_get(ctx, this_val, sdb_td_class_id);
    rc = w ? dyn_tdigest_add_many(&w->t, v, wt, n, &bad) : 0;
    dyn_ds_free(v);
    dyn_ds_free(wt);
    if (!w)
        return JS_EXCEPTION;
    if (rc)
        return sdb_td_err(ctx, "addMany", rc, bad);
    return JS_DupValue(ctx, this_val);
}

static JSValue sdb_td_query(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    sdb_td_w* w;
    double x;
    (void)argc;
    if (sdb_num_arg(ctx, argv[0], magic ? "value" : "q", &x))
        return JS_EXCEPTION;
    if (!magic && !(x >= 0 && x <= 1))
        return JS_ThrowRangeError(ctx, "q must be in 0..1");
    w = (sdb_td_w*)dyn_plain_get(ctx, this_val, sdb_td_class_id);
    if (!w)
        return JS_EXCEPTION;
    return JS_NewFloat64(ctx, magic ? dyn_tdigest_cdf(&w->t, x) : dyn_tdigest_quantile(&w->t, x));
}

static JSValue sdb_td_query_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    const char* what = magic ? "cdfs" : "quantiles";
    sdb_td_w* w;
    double* q;
    uint32_t n, i;
    JSValue out;
    (void)argc;
    if (ds_f64_source(ctx, argv[0], what, &q, &n))
        return JS_EXCEPTION;
    for (i = 0; i < n; i++)
        if (magic ? q[i] != q[i] : !(q[i] >= 0 && q[i] <= 1)) {
            dyn_ds_free(q);
            return magic ? JS_ThrowTypeError(ctx, "%s: element %u is NaN", what, (unsigned)i)
                         : JS_ThrowRangeError(ctx, "%s: element %u is not in 0..1", what, (unsigned)i);
        }
    w = (sdb_td_w*)dyn_plain_get(ctx, this_val, sdb_td_class_id);
    if (!w) {
        dyn_ds_free(q);
        return JS_EXCEPTION;
    }
    dyn_tdigest_query_many(&w->t, q, q, n, magic);
    out = sdb_typed_out(ctx, q, n, JS_TYPED_ARRAY_FLOAT64);
    dyn_ds_free(q);
    return out;
}

static JSValue sdb_td_merge(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    sdb_td_w *w, *o;
    int rc;
    (void)argc;
    o = (sdb_td_w*)JS_GetOpaque2(ctx, argv[0], sdb_td_class_id);
    if (!o)
        return JS_EXCEPTION;
    w = (sdb_td_w*)dyn_plain_get(ctx, this_val, sdb_td_class_id);
    if (!w)
        return JS_EXCEPTION;
    rc = dyn_tdigest_merge(&w->t, &o->t);
    if (rc)
        return sdb_td_err(ctx, "merge", rc, UINT32_MAX);
    return JS_DupValue(ctx, this_val);
}

static JSValue sdb_td_misc(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    sdb_td_w *w = (sdb_td_w*)dyn_plain_get(ctx, this_val, sdb_td_class_id), *o, *c;
    (void)argc;
    if (!w)
        return JS_EXCEPTION;
    switch (magic) {
    case 0:
        dyn_tdigest_clear(&w->t);
        return JS_DupValue(ctx, this_val);
    case 1:
        c = (sdb_td_w*)dyn_ds_calloc(1, sizeof(*c));
        if (!c)
            return ds2_oom(ctx);
        if (dyn_tdigest_clone(&c->t, &w->t)) {
            dyn_ds_free(c);
            return ds2_oom(ctx);
        }
        return sdb_td_wrap(ctx, JS_UNDEFINED, c);
    default:
        if (!ds_same_class(ctx, argv[0], sdb_td_class_id, (void**)&o))
            return JS_FALSE;
        return JS_NewBool(ctx, dyn_tdigest_equals(&w->t, &o->t));
    }
}

static uint32_t sdb_td_copy(const void* native, uint64_t start, const dyn_tview_t* t)
{
    return dyn_tdigest_copy_into(&((sdb_td_w*)DYN_UNCONST(native))->t, start, t);
}

static JSValue sdb_td_copy_into(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return ds_sketch_copy_into(ctx, argc, argv, this_val, sdb_td_class_id, sdb_td_copy);
}

static JSValue sdb_td_getter(JSContext* ctx, JSValueConst this_val, int magic)
{
    sdb_td_w* w = (sdb_td_w*)dyn_plain_get(ctx, this_val, sdb_td_class_id);
    if (!w)
        return JS_EXCEPTION;
    switch (magic) {
    case 0:
        return JS_NewFloat64(ctx, w->t.total);
    case 1:
        return w->t.total > 0 ? JS_NewFloat64(ctx, w->t.min) : JS_UNDEFINED;
    case 2:
        return w->t.total > 0 ? JS_NewFloat64(ctx, w->t.max) : JS_UNDEFINED;
    case 3:
        return w->t.total > 0 ? JS_NewFloat64(ctx, dyn_tdigest_mean(&w->t)) : JS_UNDEFINED;
    case 4: {
        uint32_t n;
        double total;
        dyn_tdigest_view(&w->t, &n, &total);
        return JS_NewInt64(ctx, n);
    }
    case 5:
        return JS_NewFloat64(ctx, w->t.delta);
    default:
        return JS_NewInt64(ctx, (int64_t)dyn_tdigest_bytes(&w->t));
    }
}

const JSCFunctionListEntry sdb_td_proto[] = {
    JS_CFUNC_DEF("add", 1, sdb_td_add),
    JS_CFUNC_DEF("addMany", 1, sdb_td_add_many),
    JS_CFUNC_MAGIC_DEF("quantile", 1, sdb_td_query, 0),
    JS_CFUNC_MAGIC_DEF("cdf", 1, sdb_td_query, 1),
    JS_CFUNC_MAGIC_DEF("quantiles", 1, sdb_td_query_many, 0),
    JS_CFUNC_MAGIC_DEF("cdfs", 1, sdb_td_query_many, 1),
    JS_CFUNC_DEF("merge", 1, sdb_td_merge),
    JS_CFUNC_MAGIC_DEF("clear", 0, sdb_td_misc, 0),
    JS_CFUNC_MAGIC_DEF("clone", 0, sdb_td_misc, 1),
    JS_CFUNC_MAGIC_DEF("equals", 1, sdb_td_misc, 2),
    JS_CFUNC_DEF("copyInto", 1, sdb_td_copy_into),
    JS_CGETSET_MAGIC_DEF("count", sdb_td_getter, NULL, 0),
    JS_CGETSET_MAGIC_DEF("min", sdb_td_getter, NULL, 1),
    JS_CGETSET_MAGIC_DEF("max", sdb_td_getter, NULL, 2),
    JS_CGETSET_MAGIC_DEF("mean", sdb_td_getter, NULL, 3),
    JS_CGETSET_MAGIC_DEF("centroids", sdb_td_getter, NULL, 4),
    JS_CGETSET_MAGIC_DEF("compression", sdb_td_getter, NULL, 5),
    JS_CGETSET_MAGIC_DEF("bytes", sdb_td_getter, NULL, 6),
};

int sdb_td_write(JSContext* ctx, dyn_ser_t* w, JSValueConst obj)
{
    sdb_td_w* t = (sdb_td_w*)JS_GetOpaque(obj, sdb_td_class_id);
    dyn_ds_sink sink = ds_sink_of(w);
    (void)ctx;
    if (!t)
        return -1;
    return dyn_tdigest_encode(&t->t, &sink);
}

JSValue sdb_td_read(JSContext* ctx, dyn_de_t* r, JSValueConst opts)
{
    dyn_ds_source src = ds_source_of(r);
    sdb_td_w* t;
    int rc;
    (void)opts;
    t = (sdb_td_w*)dyn_ds_calloc(1, sizeof(*t));
    if (!t)
        return ds2_oom(ctx);
    rc = dyn_tdigest_decode(&t->t, &src);
    if (rc == 0 && dyn_de_ok(r))
        return sdb_td_wrap(ctx, JS_UNDEFINED, t);
    sdb_td_free(t);
    if (rc == -2)
        return ds2_oom(ctx);
    return sdb_bad(ctx);
}

#endif
