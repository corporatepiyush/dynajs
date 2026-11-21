#include "structures-internal.h"
#include "core/ds/ds-cuckoo-filter.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_STRUCTURES)

typedef struct {
    dyn_cuckoo_t c;
} sdb_cf_w;

JSClassID sdb_cf_class_id;

static void sdb_cf_free(void* native)
{
    sdb_cf_w* w = (sdb_cf_w*)native;
    if (!w)
        return;
    dyn_cuckoo_free(&w->c);
    dyn_ds_free(w);
}

static void sdb_cf_finalizer(JSRuntime* rt, JSValue val)
{
    (void)rt;
    sdb_cf_free(JS_GetOpaque(val, sdb_cf_class_id));
}

const JSClassDef sdb_cf_class = {
    "CuckooFilter",
    .finalizer = sdb_cf_finalizer,
};

JSValue sdb_cf_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    sdb_cf_w* w;
    uint32_t cap;
    uint64_t seed;
    if (dyn_size_arg(ctx, argc >= 1 ? argv[0] : JS_UNDEFINED, DYN_CUCKOO_MAX_CAPACITY, &cap))
        return JS_EXCEPTION;
    if (ds_sketch_seed(ctx, argc >= 2 ? argv[1] : JS_UNDEFINED, "CuckooFilter", &seed) < 0)
        return JS_EXCEPTION;
    if (cap == 0)
        return JS_ThrowRangeError(ctx, "capacity must be at least 1");
    w = (sdb_cf_w*)dyn_ds_calloc(1, sizeof(*w));
    if (!w)
        return ds2_oom(ctx);
    if (dyn_cuckoo_init_seeded(&w->c, dyn_cuckoo_buckets_for(cap), seed) < 0) {
        dyn_ds_free(w);
        return ds2_oom(ctx);
    }
    return dyn_plain_wrap(ctx, new_target, sdb_cf_class_id, w, sdb_cf_free);
}

static JSValue sdb_cf_op(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    sdb_cf_w* w;
    ds2_str k;
    uint32_t i;
    uint16_t fp;
    int r;
    (void)argc;
    if (ds2_str_get(ctx, &k, argv[0]))
        return JS_EXCEPTION;
    w = (sdb_cf_w*)dyn_plain_get(ctx, this_val, sdb_cf_class_id);
    if (!w) {
        ds2_str_release(ctx, &k);
        return JS_EXCEPTION;
    }
    dyn_cuckoo_hash(&w->c, k.p, k.n, &i, &fp);
    ds2_str_release(ctx, &k);
    r = magic == 0 ? dyn_cuckoo_insert(&w->c, i, fp) : magic == 1 ? dyn_cuckoo_contains(&w->c, i, fp)
                                                                  : dyn_cuckoo_delete(&w->c, i, fp);
    return JS_NewBool(ctx, r);
}

static int sdb_cf_many_run(JSContext* ctx, JSValueConst this_val, int magic, const dyn_ds_keybuf* kb, uint8_t** out, uint32_t* n)
{
    sdb_cf_w* w = (sdb_cf_w*)dyn_plain_get(ctx, this_val, sdb_cf_class_id);
    *out = NULL;
    *n = 0;
    if (!w)
        return -1;
    if (magic != 1) {
        *n = magic == 0 ? dyn_cuckoo_add_many(&w->c, kb->buf, kb->off, kb->n) : dyn_cuckoo_delete_many(&w->c, kb->buf, kb->off, kb->n);
        return 0;
    }
    *out = (uint8_t*)dyn_ds_malloc((size_t)kb->n + 1);
    if (!*out)
        return -2;
    dyn_cuckoo_has_many(&w->c, kb->buf, kb->off, kb->n, *out);
    return 0;
}

static JSValue sdb_cf_many(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    static const char* const what[] = { "addMany", "mayContainMany", "deleteMany" };
    dyn_ds_keybuf kb;
    uint8_t* out;
    uint32_t n;
    JSValue r;
    int rc;
    (void)argc;
    if (ds_keys_collect(ctx, argv[0], what[magic], &kb) < 0)
        return JS_EXCEPTION;
    rc = sdb_cf_many_run(ctx, this_val, magic, &kb, &out, &n);
    if (rc < 0 || magic != 1) {
        dyn_ds_keybuf_free(&kb);
        return rc == -1 ? JS_EXCEPTION : rc == -2 ? ds2_oom(ctx) : JS_NewInt64(ctx, n);
    }
    r = sdb_typed_out(ctx, out, kb.n, JS_TYPED_ARRAY_UINT8);
    dyn_ds_free(out);
    dyn_ds_keybuf_free(&kb);
    return r;
}

static int sdb_cf_clone_of(JSContext* ctx, JSValueConst this_val, sdb_cf_w** out)
{
    sdb_cf_w *w = (sdb_cf_w*)dyn_plain_get(ctx, this_val, sdb_cf_class_id), *o;
    *out = NULL;
    if (!w)
        return -1;
    o = (sdb_cf_w*)dyn_ds_calloc(1, sizeof(*o));
    if (!o || dyn_cuckoo_clone(&o->c, &w->c) < 0) {
        dyn_ds_free(o);
        return -2;
    }
    *out = o;
    return 0;
}

static JSValue sdb_cf_misc(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    sdb_cf_w *w, *o;
    int rc;
    (void)argc;
    if (magic == 1) {
        rc = sdb_cf_clone_of(ctx, this_val, &o);
        if (rc < 0)
            return rc == -1 ? JS_EXCEPTION : ds2_oom(ctx);
        return dyn_plain_wrap(ctx, JS_UNDEFINED, sdb_cf_class_id, o, sdb_cf_free);
    }
    w = (sdb_cf_w*)dyn_plain_get(ctx, this_val, sdb_cf_class_id);
    if (!w)
        return JS_EXCEPTION;
    if (magic == 0) {
        dyn_cuckoo_clear(&w->c);
        return JS_DupValue(ctx, this_val);
    }
    if (!ds_same_class(ctx, argv[0], sdb_cf_class_id, (void**)&o))
        return JS_FALSE;
    return JS_NewBool(ctx, dyn_cuckoo_equals(&w->c, &o->c));
}

static uint32_t sdb_cf_copy(const void* native, uint64_t start, const dyn_tview_t* t)
{
    return dyn_cuckoo_copy_into(&((const sdb_cf_w*)native)->c, start, t);
}

static JSValue sdb_cf_copy_into(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return ds_sketch_copy_into(ctx, argc, argv, this_val, sdb_cf_class_id, sdb_cf_copy);
}

static JSValue sdb_cf_getter(JSContext* ctx, JSValueConst this_val, int magic)
{
    sdb_cf_w* w = (sdb_cf_w*)dyn_plain_get(ctx, this_val, sdb_cf_class_id);
    if (!w)
        return JS_EXCEPTION;
    switch (magic) {
    case 0:
        return JS_NewInt64(ctx, w->c.count);
    case 1:
        return JS_NewInt64(ctx, (int64_t)w->c.nb * DYN_CUCKOO_SLOTS);
    case 2:
        return JS_NewFloat64(ctx, (double)w->c.count / ((double)w->c.nb * DYN_CUCKOO_SLOTS));
    case 3:
        return JS_NewBigUint64(ctx, w->c.seed);
    default:
        return JS_NewInt64(ctx, (int64_t)dyn_cuckoo_bytes(&w->c));
    }
}

const JSCFunctionListEntry sdb_cf_proto[] = {
    JS_CFUNC_MAGIC_DEF("add", 1, sdb_cf_op, 0),
    JS_CFUNC_MAGIC_DEF("mayContain", 1, sdb_cf_op, 1),
    JS_CFUNC_MAGIC_DEF("delete", 1, sdb_cf_op, 2),
    JS_CFUNC_MAGIC_DEF("addMany", 1, sdb_cf_many, 0),
    JS_CFUNC_MAGIC_DEF("mayContainMany", 1, sdb_cf_many, 1),
    JS_CFUNC_MAGIC_DEF("deleteMany", 1, sdb_cf_many, 2),
    JS_CFUNC_MAGIC_DEF("clear", 0, sdb_cf_misc, 0),
    JS_CFUNC_MAGIC_DEF("clone", 0, sdb_cf_misc, 1),
    JS_CFUNC_MAGIC_DEF("equals", 1, sdb_cf_misc, 2),
    JS_CFUNC_DEF("copyInto", 1, sdb_cf_copy_into),
    JS_CGETSET_MAGIC_DEF("size", sdb_cf_getter, NULL, 0),
    JS_CGETSET_MAGIC_DEF("capacity", sdb_cf_getter, NULL, 1),
    JS_CGETSET_MAGIC_DEF("loadFactor", sdb_cf_getter, NULL, 2),
    JS_CGETSET_MAGIC_DEF("seed", sdb_cf_getter, NULL, 3),
    JS_CGETSET_MAGIC_DEF("bytes", sdb_cf_getter, NULL, 4),
};

int sdb_cf_write(JSContext* ctx, dyn_ser_t* w, JSValueConst obj)
{
    sdb_cf_w* f = JS_GetOpaque(obj, sdb_cf_class_id);
    dyn_ds_sink sink = ds_sink_of(w);
    (void)ctx;
    if (!f)
        return -1;
    return dyn_cuckoo_encode(&f->c, &sink);
}

JSValue sdb_cf_read(JSContext* ctx, dyn_de_t* r, JSValueConst opts)
{
    dyn_ds_source src = ds_source_of(r);
    sdb_cf_w* f;
    int rc;
    (void)opts;
    f = (sdb_cf_w*)dyn_ds_calloc(1, sizeof(*f));
    if (!f)
        return ds2_oom(ctx);
    rc = dyn_cuckoo_decode(&f->c, &src);
    if (rc == 0 && dyn_de_ok(r))
        return dyn_plain_wrap(ctx, JS_UNDEFINED, sdb_cf_class_id, f, sdb_cf_free);
    sdb_cf_free(f);
    if (rc == -2)
        return ds2_oom(ctx);
    return sdb_bad(ctx);
}

#endif
