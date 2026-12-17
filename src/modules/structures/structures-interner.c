#include "structures-internal.h"
#include "core/ds/ds-interner.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_STRUCTURES)

typedef struct {
    dyn_interner_t t;
} sdb_in_w;

JSClassID sdb_in_class_id;

static void sdb_in_free(void* native)
{
    sdb_in_w* w = (sdb_in_w*)native;
    if (!w)
        return;
    dyn_interner_free(&w->t);
    dyn_ds_free(w);
}

static void sdb_in_finalizer(JSRuntime* rt, JSValue val)
{
    (void)rt;
    sdb_in_free(JS_GetOpaque(val, sdb_in_class_id));
}

const JSClassDef sdb_in_class = {
    "Interner",
    .finalizer = sdb_in_finalizer,
};

JSValue sdb_in_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    sdb_in_w* w;
    (void)argc;
    (void)argv;
    w = (sdb_in_w*)dyn_ds_calloc(1, sizeof(*w));
    if (!w)
        return ds2_oom(ctx);
    return dyn_plain_wrap(ctx, new_target, sdb_in_class_id, w, sdb_in_free);
}

static JSValue sdb_in_op(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    sdb_in_w* w;
    ds2_str k;
    int64_t id;
    (void)argc;
    if (ds2_str_get(ctx, &k, argv[0]))
        return JS_EXCEPTION;
    w = (sdb_in_w*)dyn_plain_get(ctx, this_val, sdb_in_class_id);
    if (!w) {
        ds2_str_release(ctx, &k);
        return JS_EXCEPTION;
    }
    id = dyn_interner_intern(&w->t, k.p, k.n, magic == 0);
    ds2_str_release(ctx, &k);
    if (id == DYN_INTERNER_NOMEM)
        return ds2_oom(ctx);
    if (id == DYN_INTERNER_LIMIT)
        return JS_ThrowRangeError(ctx, "Interner: more than %u strings or a string over 4 GiB", DYN_INTERNER_MAX_IDS);
    if (magic == 2)
        return JS_NewBool(ctx, id >= 0);
    return id >= 0 ? JS_NewInt64(ctx, id) : JS_UNDEFINED;
}

static JSValue sdb_in_get(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    sdb_in_w* w;
    double d;
    (void)argc;
    if (JS_ToFloat64(ctx, &d, argv[0]))
        return JS_EXCEPTION;
    w = (sdb_in_w*)dyn_plain_get(ctx, this_val, sdb_in_class_id);
    if (!w)
        return JS_EXCEPTION;
    if (!(d >= 0) || d != trunc(d) || d >= (double)w->t.n)
        return JS_UNDEFINED;
    return JS_NewStringLenWtf8(ctx, w->t.s[(uint32_t)d].p, w->t.s[(uint32_t)d].len);
}

static int sdb_in_strings(JSContext* ctx, JSValueConst src, JSValue* vals, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) {
        vals[i] = JS_GetPropertyUint32(ctx, src, i);
        if (JS_IsException(vals[i]))
            break;
        if (!JS_IsString(vals[i]))
            break;
    }
    if (i == n)
        return 0;
    if (!JS_IsException(vals[i])) {
        JS_FreeValue(ctx, vals[i]);
        JS_ThrowTypeError(ctx, "internMany: element %u is not a string", (unsigned)i);
    }
    while (i-- > 0)
        JS_FreeValue(ctx, vals[i]);
    return -1;
}

static int64_t sdb_in_add(JSContext* ctx, JSValueConst this_val, JSValueConst e)
{
    sdb_in_w* w;
    ds2_str k;
    int64_t id;
    if (ds2_str_get(ctx, &k, e))
        return -4;
    w = (sdb_in_w*)dyn_plain_get(ctx, this_val, sdb_in_class_id);
    id = w ? dyn_interner_intern(&w->t, k.p, k.n, 1) : -4;
    ds2_str_release(ctx, &k);
    return id;
}

static JSValue sdb_in_intern_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue lv, out = JS_EXCEPTION;
    JSValue* vals;
    uint32_t n, i;
    uint32_t* ids;
    (void)argc;
    if (JS_IsArray(ctx, argv[0]) <= 0)
        return JS_ThrowTypeError(ctx, "internMany: expected an array of strings");
    lv = JS_GetPropertyStr(ctx, argv[0], "length");
    if (JS_ToUint32(ctx, &n, lv)) {
        JS_FreeValue(ctx, lv);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, lv);
    if (n > DYN_DS_MAX_ITEMS)
        return JS_ThrowRangeError(ctx, "internMany: more than %u strings", DYN_DS_MAX_ITEMS);
    if (!dyn_plain_get(ctx, this_val, sdb_in_class_id))
        return JS_EXCEPTION;
    vals = ds_vals_alloc(ctx, n);
    if (!vals)
        return JS_EXCEPTION;
    if (sdb_in_strings(ctx, argv[0], vals, n) < 0) {
        dyn_ds_free(vals);
        return JS_EXCEPTION;
    }
    ids = (uint32_t*)dyn_ds_malloc(sizeof(uint32_t) * ((size_t)n + 1));
    if (!ids) {
        ds_vals_free(ctx, vals, n);
        return ds2_oom(ctx);
    }
    for (i = 0; i < n; i++) {
        int64_t id = sdb_in_add(ctx, this_val, vals[i]);
        if (unlikely(id < 0)) {
            if (id == DYN_INTERNER_NOMEM)
                JS_ThrowOutOfMemory(ctx);
            else if (id == DYN_INTERNER_LIMIT)
                JS_ThrowRangeError(ctx, "Interner: more than %u strings or a string over 4 GiB", DYN_INTERNER_MAX_IDS);
            break;
        }
        ids[i] = (uint32_t)id;
    }
    if (i == n)
        out = sdb_typed_out(ctx, ids, n, JS_TYPED_ARRAY_UINT32);
    dyn_ds_free(ids);
    ds_vals_free(ctx, vals, n);
    return out;
}

static JSValue sdb_in_get_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    sdb_in_w* w;
    uint32_t *ids, n, i, out = 0;
    JSValue arr;
    (void)argc;
    if (ds_u32_source(ctx, argv[0], "getMany", &ids, &n))
        return JS_EXCEPTION;
    w = (sdb_in_w*)dyn_plain_get(ctx, this_val, sdb_in_class_id);
    if (!w) {
        dyn_ds_free(ids);
        return JS_EXCEPTION;
    }
    arr = JS_NewArray(ctx);
    for (i = 0; i < n && !JS_IsException(arr); i++) {
        JSValue v = ids[i] < w->t.n ? JS_NewStringLenWtf8(ctx, w->t.s[ids[i]].p, w->t.s[ids[i]].len) : JS_UNDEFINED;
        if (sdb_push(ctx, arr, &out, v) < 0) {
            JS_FreeValue(ctx, arr);
            arr = JS_EXCEPTION;
        }
    }
    dyn_ds_free(ids);
    return arr;
}

static JSValue sdb_in_getter(JSContext* ctx, JSValueConst this_val)
{
    sdb_in_w* w = (sdb_in_w*)dyn_plain_get(ctx, this_val, sdb_in_class_id);
    if (!w)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, w->t.n);
}

static int sdb_in_step(void* native, int rev, uint32_t from, uint32_t* out, uint64_t* hint)
{
    const dyn_interner_t* t = &((sdb_in_w*)native)->t;
    if (*hint != t->gen || !t->n)
        return 0;
    if (rev)
        *out = from < t->n ? from : t->n - 1;
    else if (from < t->n)
        *out = from;
    else
        return 0;
    return 1;
}

static JSValue sdb_in_emit(JSContext* ctx, void* native, uint32_t id, int kind)
{
    uint32_t len = 0;
    const char* p = dyn_interner_get(&((sdb_in_w*)native)->t, id, &len);
    JSValue pair[2];
    if (kind == DS_SNAP_KEYS)
        return JS_NewUint32(ctx, id);
    pair[1] = JS_NewStringLenWtf8(ctx, p, len);
    if (kind != DS_SNAP_ENTRIES || JS_IsException(pair[1]))
        return pair[1];
    pair[0] = JS_NewUint32(ctx, id);
    return JS_NewArrayFrom(ctx, 2, pair);
}

static JSValue sdb_in_cursor(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    sdb_in_w* w = (sdb_in_w*)dyn_plain_get(ctx, this_val, sdb_in_class_id);
    (void)argc;
    (void)argv;
    if (!w)
        return JS_EXCEPTION;
    return ds_cursor_new_emit(ctx, this_val, sdb_in_class_id, sdb_in_step, sdb_in_emit, w->t.gen, magic);
}

static JSValue sdb_in_misc(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    sdb_in_w *w = (sdb_in_w*)dyn_plain_get(ctx, this_val, sdb_in_class_id), *o;
    (void)argc;
    if (!w)
        return JS_EXCEPTION;
    switch (magic) {
    case 0:
        dyn_interner_clear(&w->t);
        return JS_UNDEFINED;
    case 1:
        dyn_interner_shrink(&w->t);
        return JS_DupValue(ctx, this_val);
    case 2:
        o = (sdb_in_w*)dyn_ds_calloc(1, sizeof(*o));
        if (!o || dyn_interner_clone(&o->t, &w->t) < 0) {
            dyn_ds_free(o);
            return ds2_oom(ctx);
        }
        return dyn_plain_wrap(ctx, JS_UNDEFINED, sdb_in_class_id, o, sdb_in_free);
    default:
        if (!ds_same_class(ctx, argv[0], sdb_in_class_id, (void**)&o))
            return JS_FALSE;
        return JS_NewBool(ctx, dyn_interner_equal(&w->t, &o->t));
    }
}

JSValue sdb_in_from(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_ds_keybuf kb;
    sdb_in_w* w;
    uint32_t i;
    (void)this_val;
    if (ds_keys_collect(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "Interner.from", &kb) < 0)
        return JS_EXCEPTION;
    w = (sdb_in_w*)dyn_ds_calloc(1, sizeof(*w));
    if (!w) {
        dyn_ds_keybuf_free(&kb);
        return ds2_oom(ctx);
    }
    for (i = 0; i < kb.n; i++) {
        int64_t id = dyn_interner_intern(&w->t, (const char*)kb.buf + kb.off[i], kb.off[i + 1] - kb.off[i], 1);
        if (unlikely(id < 0)) {
            dyn_ds_keybuf_free(&kb);
            sdb_in_free(w);
            if (id == DYN_INTERNER_LIMIT)
                return JS_ThrowRangeError(ctx, "Interner: more than %u strings or a string over 4 GiB", DYN_INTERNER_MAX_IDS);
            return ds2_oom(ctx);
        }
    }
    dyn_ds_keybuf_free(&kb);
    return dyn_plain_wrap(ctx, JS_UNDEFINED, sdb_in_class_id, w, sdb_in_free);
}

static JSValue sdb_in_lookup_many(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_ds_keybuf kb;
    sdb_in_w* w;
    int32_t* out;
    JSValue r;
    (void)argc;
    if (ds_keys_collect(ctx, argv[0], "lookupMany", &kb) < 0)
        return JS_EXCEPTION;
    w = (sdb_in_w*)dyn_plain_get(ctx, this_val, sdb_in_class_id);
    out = w ? (int32_t*)dyn_ds_malloc(sizeof(int32_t) * ((size_t)kb.n + 1)) : NULL;
    if (!out) {
        dyn_ds_keybuf_free(&kb);
        return w ? ds2_oom(ctx) : JS_EXCEPTION;
    }
    if (kb.n)
        dyn_interner_lookup_many(&w->t, kb.buf, kb.off, kb.n, out);
    r = sdb_typed_out(ctx, out, kb.n, JS_TYPED_ARRAY_INT32);
    dyn_ds_free(out);
    dyn_ds_keybuf_free(&kb);
    return r;
}

static JSValue sdb_in_mem(JSContext* ctx, JSValueConst this_val)
{
    sdb_in_w* w = (sdb_in_w*)dyn_plain_get(ctx, this_val, sdb_in_class_id);
    if (!w)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, (int64_t)(sizeof(*w) + dyn_interner_mem(&w->t)));
}

const JSCFunctionListEntry sdb_in_proto[] = {
    JS_CFUNC_MAGIC_DEF("intern", 1, sdb_in_op, 0),
    JS_CFUNC_MAGIC_DEF("lookup", 1, sdb_in_op, 1),
    JS_CFUNC_MAGIC_DEF("has", 1, sdb_in_op, 2),
    JS_CFUNC_DEF("get", 1, sdb_in_get),
    JS_CFUNC_DEF("internMany", 1, sdb_in_intern_many),
    JS_CFUNC_DEF("getMany", 1, sdb_in_get_many),
    JS_CFUNC_DEF("lookupMany", 1, sdb_in_lookup_many),
    JS_CFUNC_MAGIC_DEF("[Symbol.iterator]", 0, sdb_in_cursor, DS_SNAP_VALUES * 2),
    JS_CFUNC_MAGIC_DEF("values", 0, sdb_in_cursor, DS_SNAP_VALUES * 2),
    JS_CFUNC_MAGIC_DEF("rvalues", 0, sdb_in_cursor, DS_SNAP_VALUES * 2 + 1),
    JS_CFUNC_MAGIC_DEF("keys", 0, sdb_in_cursor, DS_SNAP_KEYS * 2),
    JS_CFUNC_MAGIC_DEF("rkeys", 0, sdb_in_cursor, DS_SNAP_KEYS * 2 + 1),
    JS_CFUNC_MAGIC_DEF("entries", 0, sdb_in_cursor, DS_SNAP_ENTRIES * 2),
    JS_CFUNC_MAGIC_DEF("rentries", 0, sdb_in_cursor, DS_SNAP_ENTRIES * 2 + 1),
    JS_CFUNC_MAGIC_DEF("clear", 0, sdb_in_misc, 0),
    JS_CFUNC_MAGIC_DEF("shrinkToFit", 0, sdb_in_misc, 1),
    JS_CFUNC_MAGIC_DEF("clone", 0, sdb_in_misc, 2),
    JS_CFUNC_MAGIC_DEF("equals", 1, sdb_in_misc, 3),
    JS_CGETSET_DEF("size", sdb_in_getter, NULL),
    JS_CGETSET_DEF("bytes", sdb_in_mem, NULL),
};

int sdb_in_write(JSContext* ctx, dyn_ser_t* w, JSValueConst obj)
{
    sdb_in_w* t = JS_GetOpaque(obj, sdb_in_class_id);
    dyn_ds_sink s = ds_sink_of(w);
    (void)ctx;
    return t ? dyn_interner_encode(&t->t, &s) : -1;
}

JSValue sdb_in_read(JSContext* ctx, dyn_de_t* r, JSValueConst opts)
{
    dyn_ds_source s = ds_source_of(r);
    sdb_in_w* t;
    int rc;
    (void)opts;
    t = (sdb_in_w*)dyn_ds_calloc(1, sizeof(*t));
    if (!t)
        return ds2_oom(ctx);
    rc = dyn_interner_decode(&t->t, &s);
    if (rc < 0) {
        dyn_ds_free(t);
        return rc == -1 ? ds2_oom(ctx) : sdb_bad(ctx);
    }
    return dyn_plain_wrap(ctx, JS_UNDEFINED, sdb_in_class_id, t, sdb_in_free);
}

#endif
