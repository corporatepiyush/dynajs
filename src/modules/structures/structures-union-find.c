#include "structures-internal.h"
#include "core/ds/ds-union-find.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_STRUCTURES)

#define DYN_DECODE_UF_MAX (1u << 23)

typedef dyn_uf_t dsw_uf_t;

static void dsw_uf_free(void* native)
{
    dsw_uf_t* u = (dsw_uf_t*)native;
    if (!u)
        return;
    dyn_uf_free(u);
    dyn_ds_free(u);
}

JSClassID dsw_uf_class_id;

DYN_FINALIZER(dsw_uf)

const JSClassDef dsw_uf_class = {
    "UnionFind",
    .finalizer = dsw_uf_finalizer,
};

static dsw_uf_t* dsw_uf_this(JSContext* ctx, JSValueConst this_val)
{
    return (dsw_uf_t*)dyn_plain_get(ctx, this_val, dsw_uf_class_id);
}

static JSValue dsw_uf_make(JSContext* ctx, JSValueConst new_target, uint32_t n)
{
    dsw_uf_t* u = (dsw_uf_t*)dyn_ds_malloc(sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    if (dyn_uf_init(u, n) < 0) {
        dyn_ds_free(u);
        return JS_ThrowOutOfMemory(ctx);
    }
    return dyn_plain_wrap(ctx, new_target, dsw_uf_class_id, u, dsw_uf_free);
}

JSValue dsw_uf_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    uint32_t n = 0;

    if (argc >= 1 && !JS_IsUndefined(argv[0]) && dyn_size_arg(ctx, argv[0], DYN_UF_MAX_N, &n))
        return JS_EXCEPTION;
    return dsw_uf_make(ctx, new_target, n);
}

JSValue dsw_uf_from(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    uint32_t* labels;
    uint32_t n;
    JSValue obj = JS_EXCEPTION;
    (void)this_val;
    if (ds_u32_source(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "UnionFind.from", &labels, &n) < 0)
        return JS_EXCEPTION;
    if (n > DYN_UF_MAX_N)
        JS_ThrowRangeError(ctx, "UnionFind.from: more than %u elements", (unsigned)DYN_UF_MAX_N);
    else if (ds_idx_check(ctx, labels, n, n, "UnionFind.from") == 0)
        obj = dsw_uf_make(ctx, JS_UNDEFINED, n);
    if (!JS_IsException(obj))
        dyn_uf_union_labels((dsw_uf_t*)JS_GetOpaque(obj, dsw_uf_class_id), labels);
    dyn_ds_free(labels);
    return obj;
}

static JSValue dsw_uf_find_m(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_uf_t* u;
    uint32_t x;
    (void)argc;
    if (dyn_idx_arg(ctx, argv[0], &x))
        return JS_EXCEPTION;
    u = (dsw_uf_t*)dyn_plain_get(ctx, this_val, dsw_uf_class_id);
    if (!u)
        return JS_EXCEPTION;
    if (x >= u->n)
        return JS_ThrowRangeError(ctx, "element out of range");
    return JS_NewInt64(ctx, (int64_t)dyn_uf_find(u, x));
}

static JSValue dsw_uf_union(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_uf_t* u;
    uint32_t x, y;
    (void)argc;
    if (dyn_idx_arg(ctx, argv[0], &x))
        return JS_EXCEPTION;
    if (dyn_idx_arg(ctx, argv[1], &y))
        return JS_EXCEPTION;
    u = (dsw_uf_t*)dyn_plain_get(ctx, this_val, dsw_uf_class_id);
    if (!u)
        return JS_EXCEPTION;
    if (x >= u->n || y >= u->n)
        return JS_ThrowRangeError(ctx, "element out of range");
    return JS_NewBool(ctx, dyn_uf_union(u, x, y));
}

static JSValue dsw_uf_connected(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_uf_t* u;
    uint32_t x, y;
    (void)argc;
    if (dyn_idx_arg(ctx, argv[0], &x))
        return JS_EXCEPTION;
    if (dyn_idx_arg(ctx, argv[1], &y))
        return JS_EXCEPTION;
    u = (dsw_uf_t*)dyn_plain_get(ctx, this_val, dsw_uf_class_id);
    if (!u)
        return JS_EXCEPTION;
    if (x >= u->n || y >= u->n)
        return JS_ThrowRangeError(ctx, "element out of range");
    return JS_NewBool(ctx, dyn_uf_find(u, x) == dyn_uf_find(u, y));
}

static JSValue dsw_uf_count(JSContext* ctx, JSValueConst this_val)
{
    dsw_uf_t* u = (dsw_uf_t*)dyn_plain_get(ctx, this_val, dsw_uf_class_id);
    if (!u)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, (int64_t)u->sets);
}

static JSValue dsw_uf_size(JSContext* ctx, JSValueConst this_val)
{
    dsw_uf_t* u = (dsw_uf_t*)dyn_plain_get(ctx, this_val, dsw_uf_class_id);
    if (!u)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, (int64_t)u->n);
}

static JSValue dsw_uf_union_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    const char* what = magic ? "connectedMany" : "unionMany";
    dsw_uf_t* u;
    uint32_t *xs, *ys, k;
    uint8_t* bits = NULL;
    JSValue out = JS_EXCEPTION;
    (void)argc;
    if (ds_u32_pair(ctx, argv[0], argv[1], what, &xs, &ys, &k) < 0)
        return JS_EXCEPTION;
    u = dsw_uf_this(ctx, this_val);
    if (!u || ds_idx_check(ctx, xs, k, u->n, what) < 0 || ds_idx_check(ctx, ys, k, u->n, what) < 0)
        goto done;
    if (!magic) {
        out = JS_NewInt64(ctx, dyn_uf_union_many(u, xs, ys, k));
        goto done;
    }
    bits = (uint8_t*)dyn_ds_malloc((size_t)k + 1);
    if (!bits) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }
    dyn_uf_connected_many(u, xs, ys, k, bits);
    out = sdb_typed_out(ctx, bits, k, JS_TYPED_ARRAY_UINT8);
done:
    dyn_ds_free(bits);
    dyn_ds_free(xs);
    dyn_ds_free(ys);
    return out;
}

static JSValue dsw_uf_find_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_uf_t* u;
    uint32_t *xs, k;
    JSValue out = JS_EXCEPTION;
    (void)argc;
    if (ds_u32_source(ctx, argv[0], "findMany", &xs, &k) < 0)
        return JS_EXCEPTION;
    u = dsw_uf_this(ctx, this_val);
    if (u && ds_idx_check(ctx, xs, k, u->n, "findMany") == 0) {
        dyn_uf_find_many(u, xs, k, xs);
        out = sdb_typed_out(ctx, xs, k, JS_TYPED_ARRAY_UINT32);
    }
    dyn_ds_free(xs);
    return out;
}

static JSValue dsw_uf_set_size(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_uf_t* u;
    uint32_t x, size;
    (void)argc;
    if (dyn_idx_arg(ctx, argv[0], &x))
        return JS_EXCEPTION;
    u = dsw_uf_this(ctx, this_val);
    if (!u)
        return JS_EXCEPTION;
    if (x >= u->n)
        return JS_ThrowRangeError(ctx, "element out of range");
    size = dyn_uf_set_size(u, x);
    if (!size)
        return JS_ThrowOutOfMemory(ctx);
    return JS_NewInt64(ctx, size);
}

static JSValue dsw_uf_group_list(JSContext* ctx, const uint32_t* order, const uint32_t* off, uint32_t sets)
{
    JSValue* vals = ds_vals_alloc(ctx, sets);
    uint32_t g;
    if (!vals)
        return JS_EXCEPTION;
    for (g = 0; g < sets; g++) {
        vals[g] = sdb_typed_out(ctx, order + off[g], off[g + 1] - off[g], JS_TYPED_ARRAY_UINT32);
        if (JS_IsException(vals[g])) {
            ds_vals_free(ctx, vals, g);
            return JS_EXCEPTION;
        }
    }
    return ds_arr_take(ctx, vals, sets);
}

static JSValue dsw_uf_components(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_uf_t* u = dsw_uf_this(ctx, this_val);
    uint32_t *order, *off, sets;
    JSValue out = JS_EXCEPTION;
    (void)argc;
    (void)argv;
    if (!u)
        return JS_EXCEPTION;
    sets = u->sets;
    order = (uint32_t*)dyn_ds_malloc(sizeof(uint32_t) * ((size_t)u->n + 1));
    off = (uint32_t*)dyn_ds_malloc(sizeof(uint32_t) * ((size_t)sets + 1));
    if (!order || !off || dyn_uf_components(u, order, off) < 0)
        JS_ThrowOutOfMemory(ctx);
    else
        out = dsw_uf_group_list(ctx, order, off, sets);
    dyn_ds_free(order);
    dyn_ds_free(off);
    return out;
}

static double dsw_uf_at(void* native, uint32_t i)
{
    return (double)dyn_uf_find((dsw_uf_t*)native, i);
}

static JSValue dsw_uf_snapshot(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    dsw_uf_t* u = dsw_uf_this(ctx, this_val);
    (void)argc;
    (void)argv;
    if (!u)
        return JS_EXCEPTION;
    return ds_num_snapshot(ctx, dsw_uf_at, u, u->n, magic);
}

static JSValue dsw_uf_copy_into(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_uf_t* u;
    dyn_tview_t d;
    uint32_t start;
    if (ds_copy_args(ctx, argc, argv, &start, &d) < 0)
        return JS_EXCEPTION;
    u = dsw_uf_this(ctx, this_val);
    if (!u)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, dyn_uf_copy_into(u, start, &d));
}

static JSValue dsw_uf_misc(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    dsw_uf_t* u = dsw_uf_this(ctx, this_val);
    (void)argc;
    (void)argv;
    if (!u)
        return JS_EXCEPTION;
    if (magic == 0) {
        dyn_uf_clear(u);
        return JS_UNDEFINED;
    }
    dyn_uf_shrink(u);
    return JS_DupValue(ctx, this_val);
}

static JSValue dsw_uf_clone(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_uf_t *u = dsw_uf_this(ctx, this_val), *c;
    (void)argc;
    (void)argv;
    if (!u)
        return JS_EXCEPTION;
    c = (dsw_uf_t*)dyn_ds_malloc(sizeof(*c));
    if (!c)
        return JS_ThrowOutOfMemory(ctx);
    if (dyn_uf_clone(c, u) < 0) {
        dyn_ds_free(c);
        return JS_ThrowOutOfMemory(ctx);
    }
    return dyn_plain_wrap(ctx, JS_UNDEFINED, dsw_uf_class_id, c, dsw_uf_free);
}

static JSValue dsw_uf_equals(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_uf_t *u = dsw_uf_this(ctx, this_val), *o;
    (void)argc;
    if (!u)
        return JS_EXCEPTION;
    if (!ds_same_class(ctx, argv[0], dsw_uf_class_id, (void**)&o))
        return JS_FALSE;
    return JS_NewBool(ctx, dyn_uf_equal(u, o));
}

static JSValue dsw_uf_bytes(JSContext* ctx, JSValueConst this_val)
{
    dsw_uf_t* u = dsw_uf_this(ctx, this_val);
    if (!u)
        return JS_EXCEPTION;
    return ds_bytes_js(ctx, sizeof(*u) + dyn_uf_bytes(u));
}

const JSCFunctionListEntry dsw_uf_proto[] = {
    JS_CFUNC_DEF("find", 1, dsw_uf_find_m),
    JS_CFUNC_DEF("union", 2, dsw_uf_union),
    JS_CFUNC_DEF("connected", 2, dsw_uf_connected),
    JS_CGETSET_DEF("count", dsw_uf_count, NULL),
    JS_CGETSET_DEF("size", dsw_uf_size, NULL),
    JS_CFUNC_MAGIC_DEF("unionMany", 2, dsw_uf_union_many, 0),
    JS_CFUNC_MAGIC_DEF("connectedMany", 2, dsw_uf_union_many, 1),
    JS_CFUNC_DEF("findMany", 1, dsw_uf_find_many),
    JS_CFUNC_DEF("setSize", 1, dsw_uf_set_size),
    JS_CFUNC_DEF("components", 0, dsw_uf_components),
    JS_CFUNC_MAGIC_DEF("[Symbol.iterator]", 0, dsw_uf_snapshot, DS_SNAP_VALUES * 2),
    JS_CFUNC_MAGIC_DEF("values", 0, dsw_uf_snapshot, DS_SNAP_VALUES * 2),
    JS_CFUNC_MAGIC_DEF("rvalues", 0, dsw_uf_snapshot, DS_SNAP_VALUES * 2 + 1),
    JS_CFUNC_MAGIC_DEF("keys", 0, dsw_uf_snapshot, DS_SNAP_KEYS * 2),
    JS_CFUNC_MAGIC_DEF("rkeys", 0, dsw_uf_snapshot, DS_SNAP_KEYS * 2 + 1),
    JS_CFUNC_MAGIC_DEF("entries", 0, dsw_uf_snapshot, DS_SNAP_ENTRIES * 2),
    JS_CFUNC_MAGIC_DEF("rentries", 0, dsw_uf_snapshot, DS_SNAP_ENTRIES * 2 + 1),
    JS_CFUNC_MAGIC_DEF("toArray", 0, dsw_uf_snapshot, DS_SNAP_ARRAY * 2),
    JS_CFUNC_DEF("copyInto", 1, dsw_uf_copy_into),
    JS_CFUNC_MAGIC_DEF("clear", 0, dsw_uf_misc, 0),
    JS_CFUNC_MAGIC_DEF("shrinkToFit", 0, dsw_uf_misc, 1),
    JS_CFUNC_DEF("clone", 0, dsw_uf_clone),
    JS_CFUNC_DEF("equals", 1, dsw_uf_equals),
    JS_CGETSET_DEF("bytes", dsw_uf_bytes, NULL),
};

static int dsw_uf_put_u8(void* ud, uint8_t v)
{
    return dyn_ser_u8((dyn_ser_t*)ud, v);
}

static int dsw_uf_put_uvarint(void* ud, uint64_t v)
{
    return dyn_sk_uvarint((dyn_ser_t*)ud, v);
}

static int dsw_uf_get_u8(void* ud, uint8_t* out)
{
    *out = dyn_de_u8((dyn_de_t*)ud);
    return dyn_de_ok((dyn_de_t*)ud) ? 0 : -1;
}

static int dsw_uf_get_u32(void* ud, uint32_t* out)
{
    *out = dyn_de_u32((dyn_de_t*)ud);
    return dyn_de_ok((dyn_de_t*)ud) ? 0 : -1;
}

static int dsw_uf_get_uvarint(void* ud, uint64_t* out)
{
    return dyn_sk_read_uvarint((dyn_de_t*)ud, out);
}

int dsw_uf_write(JSContext* ctx, dyn_ser_t* w, JSValueConst obj)
{
    dsw_uf_t* u = JS_GetOpaque(obj, dsw_uf_class_id);
    dyn_uf_sink sink = { w, dsw_uf_put_u8, dsw_uf_put_uvarint };
    dyn_uf_rec_kind kind;
    if (!u)
        return -1;
    if (u->n > DS_NUM_MAX) {
        JS_ThrowRangeError(ctx, "UnionFind: more than %u elements cannot be serialized", (unsigned)DS_NUM_MAX);
        return -1;
    }
    kind = dyn_uf_record_kind(u, DYN_DECODE_UF_MAX);
    if (dyn_ser_u32(w, DS_NUM_EXT) < 0 || dyn_ser_u32(w, u->n) < 0 || dyn_ser_u32(w, u->sets) < 0 || dyn_ser_u8(w, (uint8_t)kind) < 0)
        return -1;
    return dyn_uf_encode(u, kind, &sink);
}

JSValue dsw_uf_read(JSContext* ctx, dyn_de_t* r, JSValueConst opts)
{
    dyn_uf_source src = { r, dsw_uf_get_u8, dsw_uf_get_u32, dsw_uf_get_uvarint };
    uint32_t first, n, sets;
    uint8_t kind;
    JSValue obj, arg;
    int rc;
    (void)opts;

    first = dyn_de_u32(r);
    if (!dyn_de_ok(r))
        return dyn_codec_throw(ctx, DYN_DE_TRUNCATED);
    if (first == DS_NUM_EXT) {
        n = dyn_de_u32(r);
        sets = dyn_de_u32(r);
        kind = dyn_de_u8(r);
        if (!dyn_de_ok(r) || kind > DYN_UF_REC_DELTA || n > DS_NUM_MAX || (kind == DYN_UF_REC_IDENTITY && n > DYN_DECODE_UF_MAX) || (kind == DYN_UF_REC_DELTA && (uint64_t)n > (uint64_t)dyn_de_left(r)))
            return dyn_codec_throw(ctx, DYN_DE_TRUNCATED);
    } else {
        n = first;
        sets = dyn_de_u32(r);
        kind = DYN_UF_REC_RAW;
        if (!dyn_de_ok(r) || (uint64_t)n * 5 > (uint64_t)dyn_de_left(r))
            return dyn_codec_throw(ctx, DYN_DE_TRUNCATED);
    }
    if (dyn_de_charge(r, (uint64_t)n * 5) < 0)
        return dyn_codec_throw(ctx, DYN_DE_TRUNCATED);
    arg = JS_NewInt64(ctx, (int64_t)n);
    obj = dyn_ds_construct(ctx, dsw_uf_class_id, 1, (JSValueConst*)&arg);
    JS_FreeValue(ctx, arg);
    if (JS_IsException(obj))
        return obj;
    rc = dyn_uf_decode((dsw_uf_t*)JS_GetOpaque(obj, dsw_uf_class_id), (dyn_uf_rec_kind)kind, sets, &src);
    if (rc == 0 && dyn_de_ok(r))
        return obj;
    JS_FreeValue(ctx, obj);
    if (rc == -2)
        return JS_ThrowOutOfMemory(ctx);
    return dyn_codec_throw(ctx, DYN_DE_TRUNCATED);
}

#endif
