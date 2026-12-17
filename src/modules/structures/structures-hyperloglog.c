#include "structures-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_STRUCTURES)

static void ds2_hll_free(void* native)
{
    ds2_hll_w* w = (ds2_hll_w*)native;
    if (!w)
        return;
    if (w->ps.map)
        dyn_hll_swap_regs(w->c, w->own);
    dyn_ds_pstate_free(&w->ps);
    dyn_hll_free(w->c);
    dyn_ds_free(w);
}

JSClassID ds2_hll_class_id;

DS2_FINALIZER(ds2_hll)

const JSClassDef ds2_hll_class = {
    "HyperLogLog",
    .finalizer = ds2_hll_finalizer,
};

static JSValue ds2_hll_wrap(JSContext* ctx, JSValueConst new_target, dyn_hll_t* h)
{
    ds2_hll_w* w;
    if (!h)
        return ds2_oom(ctx);
    w = (ds2_hll_w*)dyn_ds_calloc(1, sizeof(*w));
    if (!w) {
        dyn_hll_free(h);
        return ds2_oom(ctx);
    }
    w->rt = JS_GetRuntime(ctx);
    w->c = h;
    return dyn_plain_wrap(ctx, new_target, ds2_hll_class_id, w, ds2_hll_free);
}

JSValue ds2_hll_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    uint32_t p = 14;
    uint64_t seed;
    if (argc >= 1 && !JS_IsUndefined(argv[0]) && JS_ToUint32(ctx, &p, argv[0]))
        return JS_EXCEPTION;
    if (ds_sketch_seed(ctx, argc >= 2 ? argv[1] : JS_UNDEFINED, "HyperLogLog", &seed) < 0)
        return JS_EXCEPTION;
    if (p < DYN_HLL_MIN_PRECISION || p > DYN_HLL_MAX_PRECISION)
        return JS_ThrowRangeError(ctx, "precision must be %d..%d",
            DYN_HLL_MIN_PRECISION,
            DYN_HLL_MAX_PRECISION);
    return ds2_hll_wrap(ctx, new_target, dyn_hll_new_seeded(p, seed));
}

static JSValue ds2_hll_add(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    ds2_hll_w* w;
    ds2_str k;
    (void)argc;
    if (ds2_str_get(ctx, &k, argv[0]))
        return JS_EXCEPTION;
    w = (ds2_hll_w*)dyn_plain_get(ctx, this_val, ds2_hll_class_id);
    if (!w) {
        ds2_str_release(ctx, &k);
        return JS_EXCEPTION;
    }
    dyn_hll_add(w->c, k.p, k.n);
    ds2_str_release(ctx, &k);
    return JS_DupValue(ctx, this_val);
}

static JSValue ds2_hll_add_many(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    ds2_hll_w* w;
    dyn_ds_keybuf kb;
    (void)argc;
    if (ds_keys_collect(ctx, argv[0], "addMany", &kb) < 0)
        return JS_EXCEPTION;
    w = (ds2_hll_w*)dyn_plain_get(ctx, this_val, ds2_hll_class_id);
    if (w)
        dyn_hll_add_many(w->c, kb.buf, kb.off, kb.n);
    dyn_ds_keybuf_free(&kb);
    return w ? JS_DupValue(ctx, this_val) : JS_EXCEPTION;
}

static JSValue ds2_hll_misc(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    ds2_hll_w *w = (ds2_hll_w*)dyn_plain_get(ctx, this_val, ds2_hll_class_id), *o;
    (void)argc;
    if (!w)
        return JS_EXCEPTION;
    switch (magic) {
    case 0:
        return JS_NewFloat64(ctx, dyn_hll_count(w->c));
    case 1:
        dyn_hll_clear(w->c);
        return JS_DupValue(ctx, this_val);
    case 2:
        return ds2_hll_wrap(ctx, JS_UNDEFINED, dyn_hll_clone(w->c));
    default:
        if (!ds_same_class(ctx, argv[0], ds2_hll_class_id, (void**)&o))
            return JS_FALSE;
        return JS_NewBool(ctx, dyn_hll_equals(w->c, o->c));
    }
}

static JSValue ds2_hll_merge(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    ds2_hll_w *w, *o;
    int rc;
    (void)argc;
    o = (ds2_hll_w*)JS_GetOpaque2(ctx, argv[0], ds2_hll_class_id);
    if (!o)
        return JS_EXCEPTION;
    w = (ds2_hll_w*)dyn_plain_get(ctx, this_val, ds2_hll_class_id);
    if (!w)
        return JS_EXCEPTION;
    if (w == o)
        return JS_DupValue(ctx, this_val);
    rc = dyn_hll_merge(w->c, o->c);
    if (rc == -1)
        return JS_ThrowTypeError(ctx, "merge requires equal precision");
    if (rc == -2)
        return JS_ThrowTypeError(ctx, "merge requires the same hash seed (pass { seed } to both estimators)");
    return JS_DupValue(ctx, this_val);
}

static uint32_t ds2_hll_copy(const void* native, uint64_t start, const dyn_tview_t* t)
{
    return dyn_hll_copy_into(((const ds2_hll_w*)native)->c, start, t);
}

static JSValue ds2_hll_copy_into(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return ds_sketch_copy_into(ctx, argc, argv, this_val, ds2_hll_class_id, ds2_hll_copy);
}

static JSValue ds2_hll_getter(JSContext* ctx, JSValueConst this_val, int magic)
{
    ds2_hll_w* w = (ds2_hll_w*)dyn_plain_get(ctx, this_val, ds2_hll_class_id);
    if (!w)
        return JS_EXCEPTION;
    switch (magic) {
    case 0:
        return JS_NewInt64(ctx, (int64_t)dyn_hll_precision(w->c));
    case 1:
        return JS_NewInt64(ctx, (int64_t)dyn_hll_registers(w->c));
    case 2:
        return JS_NewBigUint64(ctx, dyn_hll_seed(w->c));
    default:
        return JS_NewInt64(ctx, (int64_t)dyn_hll_bytes(w->c));
    }
}

const JSCFunctionListEntry ds2_hll_proto[] = {
    JS_CFUNC_DEF("add", 1, ds2_hll_add),
    JS_CFUNC_DEF("addMany", 1, ds2_hll_add_many),
    JS_CFUNC_MAGIC_DEF("count", 0, ds2_hll_misc, 0),
    JS_CFUNC_MAGIC_DEF("clear", 0, ds2_hll_misc, 1),
    JS_CFUNC_MAGIC_DEF("clone", 0, ds2_hll_misc, 2),
    JS_CFUNC_MAGIC_DEF("equals", 1, ds2_hll_misc, 3),
    JS_CFUNC_DEF("merge", 1, ds2_hll_merge),
    JS_CFUNC_DEF("copyInto", 1, ds2_hll_copy_into),
    JS_CGETSET_MAGIC_DEF("precision", ds2_hll_getter, NULL, 0),
    JS_CGETSET_MAGIC_DEF("registers", ds2_hll_getter, NULL, 1),
    JS_CGETSET_MAGIC_DEF("seed", ds2_hll_getter, NULL, 2),
    JS_CGETSET_MAGIC_DEF("bytes", ds2_hll_getter, NULL, 3),
};

int ds2_hll_write(JSContext* ctx, dyn_ser_t* w, JSValueConst obj)
{
    ds2_hll_w* o = (ds2_hll_w*)JS_GetOpaque(obj, ds2_hll_class_id);
    dyn_ds_sink sink = ds_sink_of(w);
    (void)ctx;
    if (!o)
        return -1;
    return dyn_hll_encode(o->c, &sink);
}

JSValue ds2_hll_read(JSContext* ctx, dyn_de_t* r, JSValueConst opts)
{
    dyn_ds_source src = ds_source_of(r);
    dyn_hll_t* h;
    int rc;
    (void)opts;
    rc = dyn_hll_decode(&h, &src);
    if (rc == 0 && dyn_de_ok(r))
        return ds2_hll_wrap(ctx, JS_UNDEFINED, h);
    dyn_hll_free(h);
    if (rc == -2)
        return ds2_oom(ctx);
    return dyn_codec_throw(ctx, DYN_DE_TRUNCATED);
}

static dyn_ds_pstate* ds2_hll_pstate(JSValueConst obj)
{
    ds2_hll_w* w = (ds2_hll_w*)JS_GetOpaque(obj, ds2_hll_class_id);
    return w ? &w->ps : NULL;
}

static int ds2_hll_sections(JSContext* ctx, JSValueConst obj, dyn_persist_w* pw)
{
    ds2_hll_w* w = (ds2_hll_w*)JS_GetOpaque(obj, ds2_hll_class_id);
    uint64_t len;
    (void)ctx;
    if (!w)
        return -1;
    len = dyn_hll_registers(w->c);
    if (dyn_ds_pstate_track(&w->ps, dyn_hll_data(w->c), len) < 0)
        return -1;
    pw->count = len;
    dyn_persist_w_param(pw, 0, dyn_hll_precision(w->c));
    dyn_persist_w_param(pw, 1, dyn_hll_seed(w->c));
    return dyn_persist_w_ref_dirty(pw, DYN_PKIND_WORDS, 0, 1, DYN_PERSIST_S_PAGE,
        dyn_hll_data(w->c), len, w->ps.dirty, 14);
}

static int ds2_hll_fill(JSValueConst obj, dyn_persist_r* r, const dyn_persist_rsect* s, int borrow)
{
    ds2_hll_w* w = (ds2_hll_w*)JS_GetOpaque(obj, ds2_hll_class_id);
    if (borrow && (s->flags & DYN_PERSIST_S_PAGE)) {
        w->own = dyn_hll_swap_regs(w->c, (uint8_t*)DYN_UNCONST(s->p));
        dyn_persist_retain(r);
        w->ps.map = r;
    } else {
        memcpy(dyn_hll_data_mut(w->c), s->p, (size_t)s->len);
    }
    return dyn_hll_regs_valid(w->c);
}

static JSValue ds2_hll_load(JSContext* ctx, dyn_persist_r* r, int borrow)
{
    const dyn_persist_rsect* s = dyn_persist_find(r, DYN_PKIND_WORDS, 0);
    uint64_t p = r->params[0];
    JSValue obj;
    if (!s || p < DYN_HLL_MIN_PRECISION || p > DYN_HLL_MAX_PRECISION || s->len != ((uint64_t)1 << p) || s->elem != 1)
        return dyn_ds_persist_bad(ctx, "HyperLogLog layout");
    obj = ds2_hll_wrap(ctx, JS_UNDEFINED, dyn_hll_new_seeded((uint32_t)p, r->params[1]));
    if (JS_IsException(obj))
        return obj;
    if (ds2_hll_fill(obj, r, s, borrow) < 0) {
        JS_FreeValue(ctx, obj);
        return dyn_ds_persist_bad(ctx, "HyperLogLog register out of range");
    }
    return obj;
}

static void ds2_hll_committed(JSValueConst obj, int ok)
{
    dyn_ds_pstate_committed(ds2_hll_pstate(obj), ok);
}

const dyn_codec_persist_t ds2_hll_persist = {
    ds2_hll_sections,
    ds2_hll_pstate,
    ds2_hll_load,
    ds2_hll_committed,
};

#endif
