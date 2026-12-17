#include "structures-internal.h"
#include "core/ds/ds-bloom-filter.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_STRUCTURES)

typedef struct {
    dyn_bloom_t b;
    dyn_ds_pstate ps;
    uint64_t* own;
} dsw_bloom_t;

static void dsw_bloom_free(void* native)
{
    dsw_bloom_t* b = (dsw_bloom_t*)native;
    if (!b)
        return;
    if (b->ps.map)
        b->b.words = b->own;
    dyn_ds_pstate_free(&b->ps);
    dyn_bloom_free(&b->b);
    dyn_ds_free(b);
}

JSClassID dsw_bloom_class_id;

DYN_FINALIZER(dsw_bloom)

const JSClassDef dsw_bloom_class = {
    "BloomFilter",
    .finalizer = dsw_bloom_finalizer,
};

static JSValue dsw_bloom_new(JSContext* ctx, JSValueConst new_target, uint32_t bits, uint32_t k, uint32_t hash,
    uint64_t seed)
{
    dsw_bloom_t* b = (dsw_bloom_t*)dyn_ds_calloc(1, sizeof(*b));
    if (!b)
        return JS_ThrowOutOfMemory(ctx);
    if (dyn_bloom_init(&b->b, bits, k, hash, seed) < 0) {
        dyn_ds_free(b);
        return JS_ThrowOutOfMemory(ctx);
    }
    return dyn_plain_wrap(ctx, new_target, dsw_bloom_class_id, b, dsw_bloom_free);
}

JSValue dsw_bloom_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    uint32_t bits, k = 3;
    uint64_t seed;
    if (argc < 1 || dyn_size_arg(ctx, argv[0], DYN_BLOOM_MAX_BITS, &bits))
        return argc < 1 ? JS_ThrowTypeError(ctx, "bits required") : JS_EXCEPTION;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        int64_t v;
        if (ds_int_arg(ctx, argv[1], &v))
            return JS_EXCEPTION;
        k = v < 1 ? 1 : v > DYN_BLOOM_MAX_HASHES ? DYN_BLOOM_MAX_HASHES : (uint32_t)v;
    }
    if (ds_sketch_seed(ctx, argc >= 3 ? argv[2] : JS_UNDEFINED, "BloomFilter", &seed) < 0)
        return JS_EXCEPTION;
    if (bits == 0)
        return JS_ThrowRangeError(ctx, "bits must be > 0");
    return dsw_bloom_new(ctx, new_target, bits, k, DYN_BLOOM_HASH_XXH, seed);
}

static JSValue dsw_bloom_key_op(JSContext* ctx, JSValueConst this_val, JSValueConst key, int magic)
{
    dsw_bloom_t* b;
    ds2_str k;
    int r = 0;
    if (ds2_str_get(ctx, &k, key))
        return JS_EXCEPTION;
    b = (dsw_bloom_t*)dyn_plain_get(ctx, this_val, dsw_bloom_class_id);
    if (!b) {
        ds2_str_release(ctx, &k);
        return JS_EXCEPTION;
    }
    if (magic)
        r = dyn_bloom_may_contain(&b->b, k.p, k.n);
    else
        dyn_bloom_add(&b->b, k.p, k.n);
    ds2_str_release(ctx, &k);
    return magic ? JS_NewBool(ctx, r) : JS_DupValue(ctx, this_val);
}

static JSValue dsw_bloom_add(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    return dsw_bloom_key_op(ctx, this_val, argv[0], 0);
}

static JSValue dsw_bloom_may_contain(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    return dsw_bloom_key_op(ctx, this_val, argv[0], 1);
}

static int dsw_bloom_many_run(JSContext* ctx, JSValueConst this_val, int magic, const dyn_ds_keybuf* kb, uint8_t** out)
{
    dsw_bloom_t* b = (dsw_bloom_t*)dyn_plain_get(ctx, this_val, dsw_bloom_class_id);
    *out = NULL;
    if (!b)
        return -1;
    if (!magic) {
        dyn_bloom_add_many(&b->b, kb->buf, kb->off, kb->n);
        return 0;
    }
    *out = (uint8_t*)dyn_ds_malloc((size_t)kb->n + 1);
    if (!*out)
        return -2;
    dyn_bloom_has_many(&b->b, kb->buf, kb->off, kb->n, *out);
    return 0;
}

static JSValue dsw_bloom_many(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    dyn_ds_keybuf kb;
    uint8_t* out;
    JSValue r;
    int rc;
    (void)argc;
    if (ds_keys_collect(ctx, argv[0], magic ? "mayContainMany" : "addMany", &kb) < 0)
        return JS_EXCEPTION;
    rc = dsw_bloom_many_run(ctx, this_val, magic, &kb, &out);
    if (rc < 0 || !magic) {
        dyn_ds_keybuf_free(&kb);
        return rc == -1 ? JS_EXCEPTION : rc == -2 ? JS_ThrowOutOfMemory(ctx) : JS_DupValue(ctx, this_val);
    }
    r = sdb_typed_out(ctx, out, kb.n, JS_TYPED_ARRAY_UINT8);
    dyn_ds_free(out);
    dyn_ds_keybuf_free(&kb);
    return r;
}

static JSValue dsw_bloom_merge(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dsw_bloom_t *b, *o;
    int rc;
    (void)argc;
    o = (dsw_bloom_t*)JS_GetOpaque2(ctx, argv[0], dsw_bloom_class_id);
    if (!o)
        return JS_EXCEPTION;
    b = (dsw_bloom_t*)dyn_plain_get(ctx, this_val, dsw_bloom_class_id);
    if (!b)
        return JS_EXCEPTION;
    rc = dyn_bloom_merge(&b->b, &o->b);
    if (rc == -1)
        return JS_ThrowTypeError(ctx, "merge requires equal bits and hashes");
    if (rc == -2)
        return JS_ThrowTypeError(ctx, "merge requires the same hash seed (pass { seed } to both filters)");
    return JS_DupValue(ctx, this_val);
}

static JSValue dsw_bloom_clear(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dsw_bloom_t* b = (dsw_bloom_t*)dyn_plain_get(ctx, this_val, dsw_bloom_class_id);
    (void)argc;
    (void)argv;
    if (!b)
        return JS_EXCEPTION;
    dyn_bloom_clear(&b->b);
    return JS_DupValue(ctx, this_val);
}

static int dsw_bloom_clone_of(JSContext* ctx, JSValueConst this_val, dsw_bloom_t** out)
{
    dsw_bloom_t *b = (dsw_bloom_t*)dyn_plain_get(ctx, this_val, dsw_bloom_class_id), *c;
    *out = NULL;
    if (!b)
        return -1;
    c = (dsw_bloom_t*)dyn_ds_calloc(1, sizeof(*c));
    if (!c || dyn_bloom_clone(&c->b, &b->b) < 0) {
        dyn_ds_free(c);
        return -2;
    }
    *out = c;
    return 0;
}

static JSValue dsw_bloom_clone(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dsw_bloom_t* c;
    int rc = dsw_bloom_clone_of(ctx, this_val, &c);
    (void)argc;
    (void)argv;
    if (rc < 0)
        return rc == -1 ? JS_EXCEPTION : JS_ThrowOutOfMemory(ctx);
    return dyn_plain_wrap(ctx, JS_UNDEFINED, dsw_bloom_class_id, c, dsw_bloom_free);
}

static JSValue dsw_bloom_equals(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dsw_bloom_t *b = (dsw_bloom_t*)dyn_plain_get(ctx, this_val, dsw_bloom_class_id), *o;
    (void)argc;
    if (!b)
        return JS_EXCEPTION;
    if (!ds_same_class(ctx, argv[0], dsw_bloom_class_id, (void**)&o))
        return JS_FALSE;
    return JS_NewBool(ctx, dyn_bloom_equals(&b->b, &o->b));
}

static uint32_t dsw_bloom_copy(const void* native, uint64_t start, const dyn_tview_t* t)
{
    return dyn_bloom_copy_into(&((const dsw_bloom_t*)native)->b, start, t);
}

static JSValue dsw_bloom_copy_into(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return ds_sketch_copy_into(ctx, argc, argv, this_val, dsw_bloom_class_id, dsw_bloom_copy);
}

static JSValue dsw_bloom_getter(JSContext* ctx, JSValueConst this_val, int magic)
{
    dsw_bloom_t* b = (dsw_bloom_t*)dyn_plain_get(ctx, this_val, dsw_bloom_class_id);
    if (!b)
        return JS_EXCEPTION;
    switch (magic) {
    case 0:
        return JS_NewInt64(ctx, (int64_t)b->b.nbits);
    case 1:
        return JS_NewInt64(ctx, (int64_t)b->b.k);
    case 2:
        return JS_NewBigUint64(ctx, b->b.seed);
    case 3:
        return JS_NewInt64(ctx, (int64_t)dyn_bloom_bytes(&b->b));
    default:
        return JS_NewInt64(ctx, (int64_t)dyn_bloom_popcount(&b->b));
    }
}

const JSCFunctionListEntry dsw_bloom_proto[] = {
    JS_CFUNC_DEF("add", 1, dsw_bloom_add),
    JS_CFUNC_DEF("mayContain", 1, dsw_bloom_may_contain),
    JS_CFUNC_MAGIC_DEF("addMany", 1, dsw_bloom_many, 0),
    JS_CFUNC_MAGIC_DEF("mayContainMany", 1, dsw_bloom_many, 1),
    JS_CFUNC_DEF("merge", 1, dsw_bloom_merge),
    JS_CFUNC_DEF("clear", 0, dsw_bloom_clear),
    JS_CFUNC_DEF("clone", 0, dsw_bloom_clone),
    JS_CFUNC_DEF("equals", 1, dsw_bloom_equals),
    JS_CFUNC_DEF("copyInto", 1, dsw_bloom_copy_into),
    JS_CGETSET_MAGIC_DEF("bits", dsw_bloom_getter, NULL, 0),
    JS_CGETSET_MAGIC_DEF("hashes", dsw_bloom_getter, NULL, 1),
    JS_CGETSET_MAGIC_DEF("seed", dsw_bloom_getter, NULL, 2),
    JS_CGETSET_MAGIC_DEF("bytes", dsw_bloom_getter, NULL, 3),
    JS_CGETSET_MAGIC_DEF("setBits", dsw_bloom_getter, NULL, 4),
};

int dsw_bloom_write(JSContext* ctx, dyn_ser_t* w, JSValueConst obj)
{
    dsw_bloom_t* b = JS_GetOpaque(obj, dsw_bloom_class_id);
    dyn_ds_sink sink = ds_sink_of(w);
    (void)ctx;
    if (!b)
        return -1;
    return dyn_bloom_encode(&b->b, &sink);
}

JSValue dsw_bloom_read(JSContext* ctx, dyn_de_t* r, JSValueConst opts)
{
    dyn_ds_source src = ds_source_of(r);
    dsw_bloom_t* b;
    int rc;
    (void)opts;
    b = (dsw_bloom_t*)dyn_ds_calloc(1, sizeof(*b));
    if (!b)
        return JS_ThrowOutOfMemory(ctx);
    rc = dyn_bloom_decode(&b->b, &src);
    if (rc == 0 && dyn_de_ok(r))
        return dyn_plain_wrap(ctx, JS_UNDEFINED, dsw_bloom_class_id, b, dsw_bloom_free);
    dsw_bloom_free(b);
    if (rc == -2)
        return JS_ThrowOutOfMemory(ctx);
    return dyn_codec_throw(ctx, DYN_DE_TRUNCATED);
}

static dyn_ds_pstate* dsw_bloom_pstate(JSValueConst obj)
{
    dsw_bloom_t* b = (dsw_bloom_t*)JS_GetOpaque(obj, dsw_bloom_class_id);
    return b ? &b->ps : NULL;
}

static int dsw_bloom_sections(JSContext* ctx, JSValueConst obj, dyn_persist_w* pw)
{
    dsw_bloom_t* b = (dsw_bloom_t*)JS_GetOpaque(obj, dsw_bloom_class_id);
    uint64_t len;
    (void)ctx;
    if (!b)
        return -1;
    len = (uint64_t)b->b.nwords * 8u;
    if (dyn_ds_pstate_track(&b->ps, b->b.words, len) < 0)
        return -1;
    pw->count = b->b.nbits;
    dyn_persist_w_param(pw, 0, b->b.nbits);
    dyn_persist_w_param(pw, 1, b->b.k);
    dyn_persist_w_param(pw, 2, b->b.seed);
    dyn_persist_w_param(pw, 3, b->b.hash);
    return dyn_persist_w_ref_dirty(pw, DYN_PKIND_WORDS, 0, 8, DYN_PERSIST_S_PAGE,
        b->b.words, len, b->ps.dirty, 14);
}

static JSValue dsw_bloom_load(JSContext* ctx, dyn_persist_r* r, int borrow)
{
    const dyn_persist_rsect* s = dyn_persist_find(r, DYN_PKIND_WORDS, 0);
    uint64_t nbits = r->params[0], k = r->params[1], seed = r->params[2], hash = r->params[3];
    JSValue obj;
    dsw_bloom_t* b;
    if (!s || nbits == 0 || nbits > DYN_BLOOM_MAX_BITS || k == 0 || k > DYN_BLOOM_MAX_HASHES
        || hash > DYN_BLOOM_HASH_XXH || (hash == DYN_BLOOM_HASH_LEGACY && seed)
        || s->len != ((nbits + 63) >> 6) * 8 || s->elem != 8)
        return dyn_ds_persist_bad(ctx, "BloomFilter layout");
    obj = dsw_bloom_new(ctx, JS_UNDEFINED, (uint32_t)nbits, (uint32_t)k, (uint32_t)hash, seed);
    if (JS_IsException(obj))
        return obj;
    b = (dsw_bloom_t*)JS_GetOpaque(obj, dsw_bloom_class_id);
    if (borrow && (s->flags & DYN_PERSIST_S_PAGE)) {
        b->own = b->b.words;
        b->b.words = (uint64_t*)DYN_UNCONST(s->p);
        dyn_persist_retain(r);
        b->ps.map = r;
    } else {
        memcpy(b->b.words, s->p, (size_t)s->len);
    }
    return obj;
}

static void dsw_bloom_committed(JSValueConst obj, int ok)
{
    dyn_ds_pstate_committed(dsw_bloom_pstate(obj), ok);
}

const dyn_codec_persist_t dsw_bloom_persist = {
    dsw_bloom_sections,
    dsw_bloom_pstate,
    dsw_bloom_load,
    dsw_bloom_committed,
};

#endif
