#include "structures-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_STRUCTURES)

static void dsw_bitset_free(void* native)
{
    dsw_bitset_t* b = (dsw_bitset_t*)native;
    if (!b)
        return;
    dyn_bitset_free(b);
    dyn_ds_free(b);
}

JSClassID dsw_bitset_class_id;

DYN_FINALIZER(dsw_bitset)

const JSClassDef dsw_bitset_class = {
    "BitSet",
    .finalizer = dsw_bitset_finalizer,
};

#define DSW_BS_CC_ON 0x80000000u
#define DSW_BS_CC_DIRTY 0x7FFFFFFFu

static int dsw_bs_cache_opt(JSContext* ctx, JSValueConst opts, int* on)
{
    *on = 0;
    if (JS_IsUndefined(opts))
        return 0;
    if (!JS_IsObject(opts)) {
        JS_ThrowTypeError(ctx, "BitSet: the options must be an object");
        return -1;
    }
    if (!dsx_opt_keys_ok(ctx, opts, "cache", "BitSet", "constructor"))
        return -1;
    return dsx_cache_opt(ctx, opts, "BitSet", "count", on);
}

static void dsw_bs_cc_add(dsw_bitset_t* b, int64_t delta)
{
    if ((b->cc & DSW_BS_CC_ON) && (b->cc & DSW_BS_CC_DIRTY) != DSW_BS_CC_DIRTY)
        b->cc = (uint32_t)((int64_t)b->cc + delta);
}

static int dsw_bs_idx(JSContext* ctx, JSValueConst v, uint32_t* out)
{
    double d;
    if (JS_ToFloat64(ctx, &d, v))
        return -1;
    if (!(d >= 0 && d <= 4294967295.0) || d != trunc(d)) {
        JS_ThrowRangeError(ctx, "index out of range");
        return -1;
    }
    *out = (uint32_t)d;
    return 0;
}

static dsw_bitset_t* dsw_bs_this(JSContext* ctx, JSValueConst v)
{
    return (dsw_bitset_t*)dyn_plain_get(ctx, v, dsw_bitset_class_id);
}

static JSValue dsw_bs_wrap(JSContext* ctx, JSValueConst new_target, dsw_bitset_t* b)
{
    return dyn_plain_wrap(ctx, new_target, dsw_bitset_class_id, b, dsw_bitset_free);
}

static dsw_bitset_t* dsw_bs_alloc(JSContext* ctx)
{
    dsw_bitset_t* b = (dsw_bitset_t*)dyn_ds_malloc(sizeof(*b));
    if (!b) {
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    dyn_bitset_init(b);
    return b;
}

JSValue dsw_bitset_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    dsw_bitset_t* b;
    uint32_t nbits = 0;
    int cache = 0;

    if (argc >= 1 && !JS_IsUndefined(argv[0]) && dyn_size_arg(ctx, argv[0], 1u << 30, &nbits))
        return JS_EXCEPTION;
    if (dsw_bs_cache_opt(ctx, argc >= 2 ? argv[1] : JS_UNDEFINED, &cache) < 0)
        return JS_EXCEPTION;
    b = dsw_bs_alloc(ctx);
    if (!b)
        return JS_EXCEPTION;
    b->cc = cache ? DSW_BS_CC_ON : 0;
    if (nbits && dyn_bitset_reserve(b, (nbits - 1) >> 6)) {
        dsw_bitset_free(b);
        return JS_ThrowOutOfMemory(ctx);
    }
    return dsw_bs_wrap(ctx, new_target, b);
}

static JSValue dsw_bs_set_many_rc(JSContext* ctx, dsw_bitset_t* b, const uint32_t* v, uint32_t n, const char* what)
{
    int64_t rc = dyn_bitset_set_many(b, v, n);
    if (rc == -2)
        return JS_ThrowRangeError(ctx, "%s: bit index too large (max %u)", what, DYN_BITSET_MAX_BITS - 1);
    if (rc < 0)
        return JS_ThrowOutOfMemory(ctx);
    dsw_bs_cc_add(b, rc);
    return JS_UNDEFINED;
}

JSValue dsw_bitset_from(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    uint32_t *v, n;
    dsw_bitset_t* b;
    (void)this_val;
    if (ds_u32_source(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "BitSet.from", &v, &n) < 0)
        return JS_EXCEPTION;
    b = dsw_bs_alloc(ctx);
    if (!b || JS_IsException(dsw_bs_set_many_rc(ctx, b, v, n, "BitSet.from"))) {
        dyn_ds_free(v);
        dsw_bitset_free(b);
        return JS_EXCEPTION;
    }
    dyn_ds_free(v);
    return dsw_bs_wrap(ctx, JS_UNDEFINED, b);
}

static JSValue dsw_bitset_set(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_bitset_t* b;
    uint32_t i;
    (void)argc;
    if (dsw_bs_idx(ctx, argv[0], &i))
        return JS_EXCEPTION;
    b = dsw_bs_this(ctx, this_val);
    if (!b)
        return JS_EXCEPTION;
    if (i >= DYN_BITSET_MAX_BITS)
        return JS_ThrowRangeError(ctx, "bit index too large (max %u)", DYN_BITSET_MAX_BITS - 1);
    {
        int was = dyn_bitset_get(b, i);
        if (dyn_bitset_set(b, i) < 0)
            return JS_ThrowOutOfMemory(ctx);
        if (!was)
            dsw_bs_cc_add(b, 1);
    }
    return JS_DupValue(ctx, this_val);
}

static JSValue dsw_bitset_clear(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_bitset_t* b;
    uint32_t i;
    (void)argc;
    if (dsw_bs_idx(ctx, argv[0], &i))
        return JS_EXCEPTION;
    b = dsw_bs_this(ctx, this_val);
    if (!b)
        return JS_EXCEPTION;
    if (dyn_bitset_get(b, i))
        dsw_bs_cc_add(b, -1);
    dyn_bitset_clear(b, i);
    return JS_DupValue(ctx, this_val);
}

static JSValue dsw_bitset_flip(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_bitset_t* b;
    uint32_t i;
    (void)argc;
    if (dsw_bs_idx(ctx, argv[0], &i))
        return JS_EXCEPTION;
    b = dsw_bs_this(ctx, this_val);
    if (!b)
        return JS_EXCEPTION;
    if (i >= DYN_BITSET_MAX_BITS)
        return JS_ThrowRangeError(ctx, "bit index too large (max %u)", DYN_BITSET_MAX_BITS - 1);
    {
        int was = dyn_bitset_get(b, i);
        if (dyn_bitset_flip(b, i) < 0)
            return JS_ThrowOutOfMemory(ctx);
        dsw_bs_cc_add(b, was ? -1 : 1);
    }
    return JS_DupValue(ctx, this_val);
}

static JSValue dsw_bitset_get(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_bitset_t* b;
    uint32_t i;
    (void)argc;
    if (dsw_bs_idx(ctx, argv[0], &i))
        return JS_EXCEPTION;
    b = dsw_bs_this(ctx, this_val);
    if (!b)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, dyn_bitset_get(b, i));
}

static JSValue dsw_bitset_count(JSContext* ctx, JSValueConst this_val)
{
    dsw_bitset_t* b = dsw_bs_this(ctx, this_val);
    if (!b)
        return JS_EXCEPTION;
    if (b->cc & DSW_BS_CC_ON) {
        if ((b->cc & DSW_BS_CC_DIRTY) == DSW_BS_CC_DIRTY)
            b->cc = DSW_BS_CC_ON | (uint32_t)dyn_bitset_count(b);
        return JS_NewInt64(ctx, (int64_t)(b->cc & DSW_BS_CC_DIRTY));
    }
    return JS_NewInt64(ctx, (int64_t)dyn_bitset_count(b));
}

static JSValue dsw_bitset_bytes(JSContext* ctx, JSValueConst this_val)
{
    dsw_bitset_t* b = dsw_bs_this(ctx, this_val);
    if (!b)
        return JS_EXCEPTION;
    return ds_bytes_js(ctx, sizeof(*b) + dyn_bitset_bytes(b));
}

static JSValue dsw_bitset_next_set(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_bitset_t* b;
    uint32_t from;
    (void)argc;
    if (dsw_bs_idx(ctx, argv[0], &from))
        return JS_EXCEPTION;
    b = dsw_bs_this(ctx, this_val);
    if (!b)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, dyn_bitset_next_set(b, from));
}

static JSValue dsw_bitset_bulk(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int op)
{
    dsw_bitset_t *a, *o;
    (void)argc;
    o = dsw_bs_this(ctx, argv[0]);
    if (!o)
        return JS_EXCEPTION;
    a = dsw_bs_this(ctx, this_val);
    if (!a)
        return JS_EXCEPTION;
    if (dyn_bitset_combine(a, o, op) < 0)
        return JS_ThrowOutOfMemory(ctx);
    if (a->cc & DSW_BS_CC_ON)
        a->cc = DSW_BS_CC_ON | DSW_BS_CC_DIRTY;
    return JS_DupValue(ctx, this_val);
}

static JSValue dsw_bitset_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    static const char* const what[] = { "setMany", "clearMany", "getMany" };
    dsw_bitset_t* b;
    uint32_t *v, n;
    uint8_t* bits;
    JSValue out = JS_EXCEPTION;
    (void)argc;
    if (ds_u32_source(ctx, argv[0], what[magic], &v, &n) < 0)
        return JS_EXCEPTION;
    b = dsw_bs_this(ctx, this_val);
    if (!b)
        goto done;
    if (magic == 0) {
        if (!JS_IsException(dsw_bs_set_many_rc(ctx, b, v, n, what[magic])))
            out = JS_DupValue(ctx, this_val);
    } else if (magic == 1) {
        dsw_bs_cc_add(b, -(int64_t)dyn_bitset_clear_many(b, v, n));
        out = JS_DupValue(ctx, this_val);
    } else {
        bits = (uint8_t*)dyn_ds_malloc((size_t)n + 1);
        if (!bits) {
            JS_ThrowOutOfMemory(ctx);
            goto done;
        }
        dyn_bitset_get_many(b, v, n, bits);
        out = sdb_typed_out(ctx, bits, n, JS_TYPED_ARRAY_UINT8);
        dyn_ds_free(bits);
    }
done:
    dyn_ds_free(v);
    return out;
}

static JSValue dsw_bitset_misc(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    dsw_bitset_t *b = dsw_bs_this(ctx, this_val), *c;
    (void)argc;
    if (!b)
        return JS_EXCEPTION;
    switch (magic) {
    case 0:
        dyn_bitset_reset(b);
        if (b->cc & DSW_BS_CC_ON)
            b->cc = DSW_BS_CC_ON;
        return JS_UNDEFINED;
    case 1:
        dyn_bitset_shrink(b);
        return JS_DupValue(ctx, this_val);
    case 2:
        c = (dsw_bitset_t*)dyn_ds_malloc(sizeof(*c));
        if (!c)
            return JS_ThrowOutOfMemory(ctx);
        if (dyn_bitset_clone(c, b) < 0) {
            dyn_ds_free(c);
            return JS_ThrowOutOfMemory(ctx);
        }
        return dsw_bs_wrap(ctx, JS_UNDEFINED, c);
    default:
        if (!ds_same_class(ctx, argv[0], dsw_bitset_class_id, (void**)&c))
            return JS_FALSE;
        return JS_NewBool(ctx, dyn_bitset_equal(b, c));
    }
}

static JSValue dsw_bitset_snapshot(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_bitset_t* b = dsw_bs_this(ctx, this_val);
    uint64_t n;
    uint32_t* v;
    JSValue out;
    (void)argc;
    (void)argv;
    if (!b)
        return JS_EXCEPTION;
    n = dyn_bitset_count(b);
    if (n > DYN_DS_MAX_ITEMS)
        return JS_ThrowRangeError(ctx, "BitSet: %llu set bits exceed the %u materialisation limit", (unsigned long long)n, DYN_DS_MAX_ITEMS);
    v = (uint32_t*)dyn_ds_malloc(sizeof(uint32_t) * ((size_t)n + 1));
    if (!v)
        return JS_ThrowOutOfMemory(ctx);
    dyn_bitset_fill(b, 0, v, (uint32_t)n);
    out = ds_u32_set_snapshot(ctx, v, (uint32_t)n);
    dyn_ds_free(v);
    return out;
}

static int dsw_bs_step(void* native, int rev, uint32_t from, uint32_t* out, uint64_t* hint)
{
    (void)hint;
    int64_t r = rev ? dyn_bitset_prev_set((dsw_bitset_t*)native, from) : dyn_bitset_next_set((dsw_bitset_t*)native, from);
    if (r < 0)
        return 0;
    *out = (uint32_t)r;
    return 1;
}

static JSValue dsw_bitset_cursor(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    (void)argc;
    (void)argv;
    return ds_cursor_new(ctx, this_val, dsw_bitset_class_id, dsw_bs_step, magic);
}

static JSValue dsw_bitset_copy_into(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_bitset_t* b;
    dyn_tview_t d;
    uint32_t start;
    if (ds_copy_args(ctx, argc, argv, &start, &d) < 0)
        return JS_EXCEPTION;
    b = dsw_bs_this(ctx, this_val);
    if (!b)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, dyn_bitset_copy_into(b, start, &d));
}

const JSCFunctionListEntry dsw_bitset_proto[] = {
    JS_CFUNC_DEF("set", 1, dsw_bitset_set),
    JS_CFUNC_DEF("clear", 1, dsw_bitset_clear),
    JS_CFUNC_DEF("flip", 1, dsw_bitset_flip),
    JS_CFUNC_DEF("get", 1, dsw_bitset_get),
    JS_CFUNC_DEF("nextSet", 1, dsw_bitset_next_set),
    JS_CFUNC_MAGIC_DEF("and", 1, dsw_bitset_bulk, DYN_BITSET_AND),
    JS_CFUNC_MAGIC_DEF("or", 1, dsw_bitset_bulk, DYN_BITSET_OR),
    JS_CFUNC_MAGIC_DEF("xor", 1, dsw_bitset_bulk, DYN_BITSET_XOR),
    JS_CFUNC_MAGIC_DEF("setMany", 1, dsw_bitset_many, 0),
    JS_CFUNC_MAGIC_DEF("clearMany", 1, dsw_bitset_many, 1),
    JS_CFUNC_MAGIC_DEF("getMany", 1, dsw_bitset_many, 2),
    JS_CFUNC_MAGIC_DEF("clearAll", 0, dsw_bitset_misc, 0),
    JS_CFUNC_MAGIC_DEF("shrinkToFit", 0, dsw_bitset_misc, 1),
    JS_CFUNC_MAGIC_DEF("clone", 0, dsw_bitset_misc, 2),
    JS_CFUNC_MAGIC_DEF("equals", 1, dsw_bitset_misc, 3),
    JS_CFUNC_MAGIC_DEF("[Symbol.iterator]", 0, dsw_bitset_cursor, DS_SNAP_VALUES * 2),
    JS_CFUNC_MAGIC_DEF("values", 0, dsw_bitset_cursor, DS_SNAP_VALUES * 2),
    JS_CFUNC_MAGIC_DEF("rvalues", 0, dsw_bitset_cursor, DS_SNAP_VALUES * 2 + 1),
    JS_CFUNC_MAGIC_DEF("keys", 0, dsw_bitset_cursor, DS_SNAP_KEYS * 2),
    JS_CFUNC_MAGIC_DEF("rkeys", 0, dsw_bitset_cursor, DS_SNAP_KEYS * 2 + 1),
    JS_CFUNC_MAGIC_DEF("entries", 0, dsw_bitset_cursor, DS_SNAP_ENTRIES * 2),
    JS_CFUNC_MAGIC_DEF("rentries", 0, dsw_bitset_cursor, DS_SNAP_ENTRIES * 2 + 1),
    JS_CFUNC_DEF("toArray", 0, dsw_bitset_snapshot),
    JS_CFUNC_DEF("copyInto", 1, dsw_bitset_copy_into),
    JS_CGETSET_DEF("count", dsw_bitset_count, NULL),
    JS_CGETSET_DEF("size", dsw_bitset_count, NULL),
    JS_CGETSET_DEF("bytes", dsw_bitset_bytes, NULL),
};

int dsw_bitset_write(JSContext* ctx, dyn_ser_t* w, JSValueConst obj)
{
    dsw_bitset_t* b = JS_GetOpaque(obj, dsw_bitset_class_id);
    dyn_ds_sink sink = ds_sink_of(w);
    (void)ctx;
    if (!b)
        return -1;
    return dyn_bitset_encode(b, &sink);
}

JSValue dsw_bitset_read(JSContext* ctx, dyn_de_t* r, JSValueConst opts)
{
    dyn_ds_source src = ds_source_of(r);
    JSValue obj;
    int rc;
    (void)opts;
    obj = dyn_ds_construct(ctx, dsw_bitset_class_id, 0, NULL);
    if (JS_IsException(obj))
        return obj;
    rc = dyn_bitset_decode((dsw_bitset_t*)JS_GetOpaque(obj, dsw_bitset_class_id), &src, DYN_BITSET_MAX_WORDS);
    if (rc == 0 && dyn_de_ok(r))
        return obj;
    JS_FreeValue(ctx, obj);
    if (rc == -2)
        return JS_ThrowOutOfMemory(ctx);
    return dyn_codec_throw(ctx, DYN_DE_TRUNCATED);
}

#endif
