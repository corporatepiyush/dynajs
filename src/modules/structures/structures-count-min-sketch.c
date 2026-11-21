#include "structures-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_STRUCTURES)

static void ds2_cms_free(void* native)
{
    ds2_cms_w* w = (ds2_cms_w*)native;
    if (!w)
        return;
    if (w->ps.map)
        dyn_cms_swap_counters(w->c, w->own);
    dyn_ds_pstate_free(&w->ps);
    dyn_cms_free(w->c);
    dyn_ds_free(w);
}

JSClassID ds2_cms_class_id;

DS2_FINALIZER(ds2_cms)

const JSClassDef ds2_cms_class = {
    "CountMinSketch",
    .finalizer = ds2_cms_finalizer,
};

static JSValue ds2_cms_wrap(JSContext* ctx, JSValueConst new_target, dyn_cms_t* s)
{
    ds2_cms_w* w;
    if (!s)
        return ds2_oom(ctx);
    w = (ds2_cms_w*)dyn_ds_calloc(1, sizeof(*w));
    if (!w) {
        dyn_cms_free(s);
        return ds2_oom(ctx);
    }
    w->rt = JS_GetRuntime(ctx);
    w->c = s;
    return dyn_plain_wrap(ctx, new_target, ds2_cms_class_id, w, ds2_cms_free);
}

JSValue ds2_cms_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    uint32_t width, depth = 5;
    uint64_t seed;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "width required");
    if (JS_ToUint32(ctx, &width, argv[0]))
        return JS_EXCEPTION;
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && JS_ToUint32(ctx, &depth, argv[1]))
        return JS_EXCEPTION;
    if (ds_sketch_seed(ctx, argc >= 3 ? argv[2] : JS_UNDEFINED, "CountMinSketch", &seed) < 0)
        return JS_EXCEPTION;
    if (width == 0 || depth == 0)
        return JS_ThrowRangeError(ctx, "width and depth must be > 0");
    if (depth > DYN_CMS_MAX_DEPTH)
        return JS_ThrowRangeError(ctx, "depth must be <= 64");
    if ((uint64_t)width * depth > DYN_CMS_MAX_COUNTERS)
        return JS_ThrowRangeError(ctx, "width * depth is too large");
    return ds2_cms_wrap(ctx, new_target, dyn_cms_new_seeded(width, depth, seed));
}

static JSValue ds2_cms_add(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    ds2_cms_w* w;
    ds2_str k;
    uint64_t n;
    if (ds2_str_get(ctx, &k, argv[0]))
        return JS_EXCEPTION;
    if (ds_sketch_count(ctx, argc >= 2 ? argv[1] : JS_UNDEFINED, &n) < 0) {
        ds2_str_release(ctx, &k);
        return JS_EXCEPTION;
    }
    w = (ds2_cms_w*)dyn_plain_get(ctx, this_val, ds2_cms_class_id);
    if (!w) {
        ds2_str_release(ctx, &k);
        return JS_EXCEPTION;
    }
    dyn_cms_add(w->c, k.p, k.n, n);
    ds2_str_release(ctx, &k);
    return JS_DupValue(ctx, this_val);
}

static JSValue ds2_cms_count(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    ds2_cms_w* w;
    ds2_str k;
    uint64_t c;
    (void)argc;
    if (ds2_str_get(ctx, &k, argv[0]))
        return JS_EXCEPTION;
    w = (ds2_cms_w*)dyn_plain_get(ctx, this_val, ds2_cms_class_id);
    if (!w) {
        ds2_str_release(ctx, &k);
        return JS_EXCEPTION;
    }
    c = dyn_cms_count(w->c, k.p, k.n);
    ds2_str_release(ctx, &k);
    return ds2_u64_js(ctx, c);
}

static JSValue ds2_cms_add_many(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    ds2_cms_w* w;
    dyn_ds_keybuf kb;
    uint64_t* counts;
    if (ds_keys_collect(ctx, argv[0], "addMany", &kb) < 0)
        return JS_EXCEPTION;
    if (ds_sketch_counts(ctx, argc >= 2 ? argv[1] : JS_UNDEFINED, kb.n, &counts) < 0) {
        dyn_ds_keybuf_free(&kb);
        return JS_EXCEPTION;
    }
    w = (ds2_cms_w*)dyn_plain_get(ctx, this_val, ds2_cms_class_id);
    if (w)
        dyn_cms_add_many(w->c, kb.buf, kb.off, counts, kb.n);
    dyn_ds_free(counts);
    dyn_ds_keybuf_free(&kb);
    return w ? JS_DupValue(ctx, this_val) : JS_EXCEPTION;
}

static int ds2_cms_count_run(JSContext* ctx, JSValueConst this_val, const dyn_ds_keybuf* kb, uint64_t** out)
{
    ds2_cms_w* w = (ds2_cms_w*)dyn_plain_get(ctx, this_val, ds2_cms_class_id);
    double* d;
    uint32_t i;
    *out = NULL;
    if (!w)
        return -1;
    *out = (uint64_t*)dyn_ds_malloc(sizeof(uint64_t) * ((size_t)kb->n + 1));
    if (!*out)
        return -2;
    dyn_cms_count_many(w->c, kb->buf, kb->off, kb->n, *out);
    d = (double*)*out;
    for (i = 0; i < kb->n; i++)
        d[i] = (double)(*out)[i];
    return 0;
}

static JSValue ds2_cms_count_many(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_ds_keybuf kb;
    uint64_t* u;
    JSValue r;
    int rc;
    (void)argc;
    if (ds_keys_collect(ctx, argv[0], "countMany", &kb) < 0)
        return JS_EXCEPTION;
    rc = ds2_cms_count_run(ctx, this_val, &kb, &u);
    if (rc < 0) {
        dyn_ds_keybuf_free(&kb);
        return rc == -1 ? JS_EXCEPTION : ds2_oom(ctx);
    }
    r = sdb_typed_out(ctx, (double*)u, kb.n, JS_TYPED_ARRAY_FLOAT64);
    dyn_ds_free(u);
    dyn_ds_keybuf_free(&kb);
    return r;
}

static JSValue ds2_cms_merge(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    ds2_cms_w *w, *o;
    int rc;
    (void)argc;
    o = (ds2_cms_w*)JS_GetOpaque2(ctx, argv[0], ds2_cms_class_id);
    if (!o)
        return JS_EXCEPTION;
    w = (ds2_cms_w*)dyn_plain_get(ctx, this_val, ds2_cms_class_id);
    if (!w)
        return JS_EXCEPTION;
    if (w == o)
        return JS_ThrowTypeError(ctx, "cannot merge a sketch into itself");
    rc = dyn_cms_merge(w->c, o->c);
    if (rc == -1)
        return JS_ThrowTypeError(ctx, "merge requires identical width and depth");
    if (rc == -2)
        return JS_ThrowTypeError(ctx, "merge requires the same hash seed (pass { seed } to both sketches)");
    return JS_DupValue(ctx, this_val);
}

static JSValue ds2_cms_misc(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    ds2_cms_w *w = (ds2_cms_w*)dyn_plain_get(ctx, this_val, ds2_cms_class_id), *o;
    (void)argc;
    if (!w)
        return JS_EXCEPTION;
    if (magic == 0) {
        dyn_cms_clear(w->c);
        return JS_DupValue(ctx, this_val);
    }
    if (magic == 1)
        return ds2_cms_wrap(ctx, JS_UNDEFINED, dyn_cms_clone(w->c));
    if (!ds_same_class(ctx, argv[0], ds2_cms_class_id, (void**)&o))
        return JS_FALSE;
    return JS_NewBool(ctx, dyn_cms_equals(w->c, o->c));
}

static uint32_t ds2_cms_copy(const void* native, uint64_t start, const dyn_tview_t* t)
{
    return dyn_cms_copy_into(((const ds2_cms_w*)native)->c, start, t);
}

static JSValue ds2_cms_copy_into(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return ds_sketch_copy_into(ctx, argc, argv, this_val, ds2_cms_class_id, ds2_cms_copy);
}

static JSValue ds2_cms_getter(JSContext* ctx, JSValueConst this_val, int magic)
{
    ds2_cms_w* w = (ds2_cms_w*)dyn_plain_get(ctx, this_val, ds2_cms_class_id);
    if (!w)
        return JS_EXCEPTION;
    switch (magic) {
    case 0:
        return JS_NewInt64(ctx, (int64_t)dyn_cms_width(w->c));
    case 1:
        return JS_NewInt64(ctx, (int64_t)dyn_cms_depth(w->c));
    case 2:
        return ds2_u64_js(ctx, dyn_cms_total(w->c));
    case 3:
        return JS_NewBigUint64(ctx, dyn_cms_seed(w->c));
    default:
        return JS_NewInt64(ctx, (int64_t)dyn_cms_bytes(w->c));
    }
}

const JSCFunctionListEntry ds2_cms_proto[] = {
    JS_CFUNC_DEF("add", 1, ds2_cms_add),
    JS_CFUNC_DEF("count", 1, ds2_cms_count),
    JS_CFUNC_DEF("addMany", 1, ds2_cms_add_many),
    JS_CFUNC_DEF("countMany", 1, ds2_cms_count_many),
    JS_CFUNC_DEF("merge", 1, ds2_cms_merge),
    JS_CFUNC_MAGIC_DEF("clear", 0, ds2_cms_misc, 0),
    JS_CFUNC_MAGIC_DEF("clone", 0, ds2_cms_misc, 1),
    JS_CFUNC_MAGIC_DEF("equals", 1, ds2_cms_misc, 2),
    JS_CFUNC_DEF("copyInto", 1, ds2_cms_copy_into),
    JS_CGETSET_MAGIC_DEF("width", ds2_cms_getter, NULL, 0),
    JS_CGETSET_MAGIC_DEF("depth", ds2_cms_getter, NULL, 1),
    JS_CGETSET_MAGIC_DEF("totalCount", ds2_cms_getter, NULL, 2),
    JS_CGETSET_MAGIC_DEF("seed", ds2_cms_getter, NULL, 3),
    JS_CGETSET_MAGIC_DEF("bytes", ds2_cms_getter, NULL, 4),
};

int ds2_cms_write(JSContext* ctx, dyn_ser_t* w, JSValueConst obj)
{
    ds2_cms_w* o = (ds2_cms_w*)JS_GetOpaque(obj, ds2_cms_class_id);
    dyn_ds_sink sink = ds_sink_of(w);
    (void)ctx;
    if (!o)
        return -1;
    return dyn_cms_encode(o->c, &sink);
}

JSValue ds2_cms_read(JSContext* ctx, dyn_de_t* r, JSValueConst opts)
{
    dyn_ds_source src = ds_source_of(r);
    dyn_cms_t* s;
    int rc;
    (void)opts;
    rc = dyn_cms_decode(&s, &src);
    if (rc == 0 && dyn_de_ok(r))
        return ds2_cms_wrap(ctx, JS_UNDEFINED, s);
    dyn_cms_free(s);
    if (rc == -2)
        return ds2_oom(ctx);
    return dyn_codec_throw(ctx, DYN_DE_TRUNCATED);
}

static dyn_ds_pstate* ds2_cms_pstate(JSValueConst obj)
{
    ds2_cms_w* w = (ds2_cms_w*)JS_GetOpaque(obj, ds2_cms_class_id);
    return w ? &w->ps : NULL;
}

static int ds2_cms_sections(JSContext* ctx, JSValueConst obj, dyn_persist_w* pw)
{
    ds2_cms_w* w = (ds2_cms_w*)JS_GetOpaque(obj, ds2_cms_class_id);
    uint64_t len;
    (void)ctx;
    if (!w)
        return -1;
    len = (uint64_t)dyn_cms_width(w->c) * dyn_cms_depth(w->c) * 8u;
    if (dyn_ds_pstate_track(&w->ps, dyn_cms_counters(w->c), len) < 0)
        return -1;
    pw->count = dyn_cms_total(w->c);
    dyn_persist_w_param(pw, 0, dyn_cms_width(w->c));
    dyn_persist_w_param(pw, 1, dyn_cms_depth(w->c));
    dyn_persist_w_param(pw, 2, dyn_cms_total(w->c));
    dyn_persist_w_param(pw, 3, dyn_cms_seed(w->c));
    return dyn_persist_w_ref_dirty(pw, DYN_PKIND_WORDS, 0, 8, DYN_PERSIST_S_PAGE,
        dyn_cms_counters(w->c), len, w->ps.dirty, 14);
}

static JSValue ds2_cms_load(JSContext* ctx, dyn_persist_r* r, int borrow)
{
    const dyn_persist_rsect* s = dyn_persist_find(r, DYN_PKIND_WORDS, 0);
    uint64_t width = r->params[0], depth = r->params[1];
    JSValue obj;
    ds2_cms_w* w;
    if (!s || width == 0 || depth == 0 || depth > DYN_CMS_MAX_DEPTH || width > DYN_CMS_MAX_COUNTERS
        || width * depth > DYN_CMS_MAX_COUNTERS || s->len != width * depth * 8 || s->elem != 8)
        return dyn_ds_persist_bad(ctx, "CountMinSketch layout");
    obj = ds2_cms_wrap(ctx, JS_UNDEFINED, dyn_cms_new_seeded((uint32_t)width, (uint32_t)depth, r->params[3]));
    if (JS_IsException(obj))
        return obj;
    w = (ds2_cms_w*)JS_GetOpaque(obj, ds2_cms_class_id);
    if (borrow && (s->flags & DYN_PERSIST_S_PAGE)) {
        w->own = dyn_cms_swap_counters(w->c, (uint64_t*)DYN_UNCONST(s->p));
        dyn_persist_retain(r);
        w->ps.map = r;
    } else {
        memcpy(dyn_cms_counters_mut(w->c), s->p, (size_t)s->len);
    }
    dyn_cms_set_total(w->c, r->params[2]);
    return obj;
}

static void ds2_cms_committed(JSValueConst obj, int ok)
{
    dyn_ds_pstate_committed(ds2_cms_pstate(obj), ok);
}

const dyn_codec_persist_t ds2_cms_persist = {
    ds2_cms_sections,
    ds2_cms_pstate,
    ds2_cms_load,
    ds2_cms_committed,
};

#endif
