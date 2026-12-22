#include "mmapds-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

#include "core/mmapds/mds-roaring.h"
#include "core/mmapds/mds-interner.h"

MDS_DEFINE_STORE_OPS(mds_roar_ops, roar, mds_roar_compact(s));
MDS_DEFINE_STORE_OPS(mds_intn_ops, intn, mds_intern_compact(s));
static int mds_roar_val_open(void* st) { return mds_roar_validate_open((roar_store_t*)st); }
static int mds_intn_val_open(void* st) { return mds_intern_validate_open((intn_store_t*)st); }

#include <math.h>
#include <stdlib.h>

static JSClassID mds_roar_cid;
static JSClassID mds_int_cid;

// ============================================================================
// RoaringBitmap
// ============================================================================

static int mds_roar_u32_arg(JSContext* ctx, JSValueConst v, uint32_t* out, const char* who)
{
    double d = 0.0;
    if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) < 0 || !isfinite(d) || d != floor(d)
        || d < 0.0 || d > (double)UINT32_MAX) {
        JS_ThrowRangeError(ctx, "%s: value must be uint32", who);
        return -1;
    }
    *out = (uint32_t)d;
    return 0;
}

static int mds_roar_u64_bound(JSContext* ctx, JSValueConst v, uint64_t* out, const char* who)
{
    double d = 0.0;
    if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) < 0 || !isfinite(d) || d != floor(d)
        || d < 0.0 || d > 4294967296.0) {
        JS_ThrowRangeError(ctx, "%s: bound must be integer in 0..2^32", who);
        return -1;
    }
    *out = (uint64_t)d;
    return 0;
}

static JSValue mds_roar_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "RoaringBitmap: expected a single options object");
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc > 0 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        if (mds_js_is_plain_opts(ctx, argv[0]) <= 0)
            return JS_HasException(ctx) ? JS_EXCEPTION
                                        : JS_ThrowTypeError(ctx, "RoaringBitmap: options must be a plain object");
        if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "RoaringBitmap") < 0)
            return JS_EXCEPTION;
    } else {
        memset(&opts, 0, sizeof(opts));
    }
    roar_store_t* st = NULL;
    int rc = mds_roar_ops_create_st(MDS_KIND_ROARING, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "RoaringBitmap");
    rc = mds_roar_init(st);
    if (rc != MDS_OK) {
        (void)roar_store_close(st);
        return mds_js_throw(ctx, rc, "RoaringBitmap");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)roar_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_roar_ops;
    obj->kind = MDS_KIND_ROARING;
    return dyn_res_wrap(ctx, new_target, mds_roar_cid, obj, mds_js_common_dispose);
}

static JSValue mds_roar_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_ROARING, mds_roar_cid, &mds_roar_ops, mds_roar_ops_open_st, mds_roar_val_open, "RoaringBitmap.open");
}

static JSValue mds_roar_single(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    const char* who = magic == 0 ? "RoaringBitmap.add" : magic == 1 ? "RoaringBitmap.tryAdd"
        : magic == 2 ? "RoaringBitmap.delete" : "RoaringBitmap.has";
    int w = (magic != 3);
    MDS_GET_OBJ(o, ctx, tv, mds_roar_cid, w, who);
    if (!o)
        return JS_EXCEPTION;
    uint32_t x = 0u;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "%s: value required", who);
    if (mds_roar_u32_arg(ctx, argv[0], &x, who) < 0)
        return JS_EXCEPTION;
    int flag = 0;
    int rc = MDS_OK;
    if (magic == 0 || magic == 1)
        rc = mds_roar_add(o->st, x, &flag);
    else if (magic == 2)
        rc = mds_roar_remove(o->st, x, &flag);
    else
        rc = mds_roar_has(o->st, x, &flag);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, who);
    if (magic == 0)
        return JS_DupValue(ctx, tv);
    return JS_NewBool(ctx, flag);
}

static JSValue mds_roar_range_op(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    const char* who = magic == 0 ? "RoaringBitmap.addRange" : magic == 1 ? "RoaringBitmap.removeRange"
                                                                         : "RoaringBitmap.rangeCardinality";
    MDS_GET_OBJ(o, ctx, tv, mds_roar_cid, magic != 2, who);
    if (!o)
        return JS_EXCEPTION;
    uint64_t lo = 0u, hi = 0u;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "%s: start and end required", who);
    if (mds_roar_u64_bound(ctx, argv[0], &lo, who) < 0 || mds_roar_u64_bound(ctx, argv[1], &hi, who) < 0)
        return JS_EXCEPTION;
    if (magic == 2) {
        uint64_t card = 0u;
        int rc = mds_roar_range_card(o->st, lo, hi, &card);
        if (rc != MDS_OK)
            return mds_js_throw(ctx, rc, who);
        return JS_NewInt64(ctx, (int64_t)card);
    }
    int rc = (magic == 0) ? mds_roar_add_range(o->st, lo, hi) : mds_roar_remove_range(o->st, lo, hi);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, who);
    return JS_DupValue(ctx, tv);
}

static JSValue mds_roar_rank_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_roar_cid, 0, "RoaringBitmap.rank");
    if (!o)
        return JS_EXCEPTION;
    uint32_t x = 0u;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "RoaringBitmap.rank: value required");
    if (mds_roar_u32_arg(ctx, argv[0], &x, "RoaringBitmap.rank") < 0)
        return JS_EXCEPTION;
    uint64_t r = 0u;
    int rc = mds_roar_rank(o->st, x, &r);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "RoaringBitmap.rank");
    return JS_NewInt64(ctx, (int64_t)r);
}

static JSValue mds_roar_select_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_roar_cid, 0, "RoaringBitmap.select");
    if (!o)
        return JS_EXCEPTION;
    uint64_t idx = 0u;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "RoaringBitmap.select: index required");
    if (mds_roar_u64_bound(ctx, argv[0], &idx, "RoaringBitmap.select") < 0)
        return JS_EXCEPTION;
    uint32_t val = 0u;
    int found = 0;
    int rc = mds_roar_select(o->st, idx, &val, &found);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "RoaringBitmap.select");
    return found ? JS_NewUint32(ctx, val) : JS_UNDEFINED;
}

static JSValue mds_roar_minmax(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_roar_cid, 0, magic ? "RoaringBitmap.max" : "RoaringBitmap.min");
    if (!o)
        return JS_EXCEPTION;
    uint32_t val = 0u;
    int found = 0;
    int rc = magic ? mds_roar_max(o->st, &val, &found) : mds_roar_min(o->st, &val, &found);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, magic ? "RoaringBitmap.max" : "RoaringBitmap.min");
    return found ? JS_NewUint32(ctx, val) : JS_UNDEFINED;
}

static JSValue mds_roar_clear_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_roar_cid, 1, "RoaringBitmap.clear");
    if (!o)
        return JS_EXCEPTION;
    int rc = mds_roar_clear(o->st);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "RoaringBitmap.clear");
    return JS_UNDEFINED;
}

static JSValue mds_roar_is_empty(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_roar_cid, 0, "RoaringBitmap.isEmpty");
    if (!o)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, ((const mds_roar_smeta_t*)roar_store_smeta_const(o->st))->total_card == 0u);
}

static JSValue mds_roar_size(JSContext* ctx, JSValueConst tv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_roar_cid, 0, "RoaringBitmap.size");
    if (!o)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, (int64_t)((const mds_roar_smeta_t*)roar_store_smeta_const(o->st))->total_card);
}

static JSValue mds_roar_binop_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    static const char* const names[] = {
        "RoaringBitmap.and", "RoaringBitmap.or", "RoaringBitmap.xor", "RoaringBitmap.andNot",
        "RoaringBitmap.andCardinality", "RoaringBitmap.orCardinality", "RoaringBitmap.xorCardinality",
        "RoaringBitmap.andNotCardinality", "RoaringBitmap.intersects", "RoaringBitmap.isSubsetOf",
        "RoaringBitmap.jaccard"
    };
    const char* who = names[magic];
    int mut = (magic < 4);
    MDS_GET_OBJ(a, ctx, tv, mds_roar_cid, mut, who);
    if (!a)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "%s: other RoaringBitmap required", who);
    MDS_GET_OBJ(b, ctx, argv[0], mds_roar_cid, 0, who);
    if (!b)
        return JS_EXCEPTION;
    if (mut) {
        int rc = mds_roar_binop(a->st, b->st, (mds_roar_op_t)magic);
        if (rc != MDS_OK)
            return mds_js_throw(ctx, rc, who);
        return JS_DupValue(ctx, tv);
    }
    if (magic < 8) {
        uint64_t card = 0u;
        int rc = mds_roar_binop_card(a->st, b->st, (mds_roar_op_t)(magic - 4), &card);
        if (rc != MDS_OK)
            return mds_js_throw(ctx, rc, who);
        return JS_NewInt64(ctx, (int64_t)card);
    }
    if (magic == 8 || magic == 9) {
        int yes = 0;
        int rc = (magic == 8) ? mds_roar_intersects(a->st, b->st, &yes) : mds_roar_is_subset(a->st, b->st, &yes);
        if (rc != MDS_OK)
            return mds_js_throw(ctx, rc, who);
        return JS_NewBool(ctx, yes);
    }
    uint64_t ca = 0u;
    int rc = mds_roar_binop_card(a->st, b->st, MDS_ROAR_OP_AND, &ca);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, who);
    uint64_t ta = ((const mds_roar_smeta_t*)roar_store_smeta_const(a->st))->total_card;
    uint64_t tb = ((const mds_roar_smeta_t*)roar_store_smeta_const(b->st))->total_card;
    uint64_t co = (ta + tb >= ca) ? (ta + tb - ca) : 0u;
    return JS_NewFloat64(ctx, co == 0u ? 1.0 : ((double)ca / (double)co));
}

typedef struct {
    uint32_t* vals;
    size_t n;
    uint8_t* hits;
    uint32_t* arr;
    size_t arr_n;
    int mode;
    uint32_t removed;
} mds_roar_many_ud_t;

static void mds_roar_many_work(mds_async_job_t* j)
{
    mds_roar_many_ud_t* u = (mds_roar_many_ud_t*)j->udata;
    roar_store_t* st = j->obj->st;
    const uint32_t* vals = u->vals;
    size_t n = u->n;
    if (u->mode == 0) {
        for (size_t i = 0; i < n; i++) {
            int rc = mds_roar_add(st, vals[i], NULL);
            if (__builtin_expect(rc != MDS_OK, 0)) {
                j->err = rc;
                return;
            }
        }
    } else if (u->mode == 1) {
        uint32_t removed = 0u;
        for (size_t i = 0; i < n; i++) {
            int rem = 0;
            int rc = mds_roar_remove(st, vals[i], &rem);
            if (__builtin_expect(rc != MDS_OK, 0)) {
                u->removed = removed;
                j->err = rc;
                return;
            }
            if (rem)
                removed++;
        }
        u->removed = removed;
    } else if (u->mode == 2) {
        uint8_t* hits = (uint8_t*)malloc(n ? n : 1u);
        if (!hits) {
            j->err = MDS_ERR_OOM;
            return;
        }
        u->hits = hits;
        for (size_t i = 0; i < n; i++) {
            int has = 0;
            int rc = mds_roar_has(st, vals[i], &has);
            if (__builtin_expect(rc != MDS_OK, 0)) {
                j->err = rc;
                return;
            }
            hits[i] = (uint8_t)has;
        }
    } else {
        j->err = mds_roar_to_array(j->obj->st, &u->arr, &u->arr_n);
    }
}

static JSValue mds_roar_many_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_roar_many_ud_t* u = (mds_roar_many_ud_t*)j->udata;
    if (u->mode == 0)
        return JS_UNDEFINED;
    if (u->mode == 1)
        return JS_NewUint32(ctx, u->removed);
    if (u->mode == 2) {
        uint8_t* h = u->hits;
        u->hits = NULL;
        return mds_js_take_ta(ctx, h, u->n, "Uint8Array");
    }
    uint32_t* a = u->arr;
    u->arr = NULL;
    return mds_js_take_ta(ctx, a, u->arr_n * sizeof(uint32_t), "Uint32Array");
}

static void mds_roar_many_free(mds_async_job_t* j)
{
    mds_roar_many_ud_t* u = (mds_roar_many_ud_t*)j->udata;
    free(u->vals);
    free(u->hits);
    free(u->arr);
    free(u);
}

static JSValue mds_roar_many_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    const char* who = magic == 0 ? "RoaringBitmap.addMany" : magic == 1 ? "RoaringBitmap.removeMany"
        : magic == 2 ? "RoaringBitmap.hasMany" : "RoaringBitmap.toArray";
    mds_roar_many_ud_t* u = (mds_roar_many_ud_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->mode = magic;
    if (magic < 3) {
        if (argc < 1) {
            free(u);
            return JS_ThrowTypeError(ctx, "%s: values array required", who);
        }
        if (mds_js_extract_u32_array(ctx, argv[0], &u->vals, &u->n, 0x100000000ull, who) < 0) {
            free(u);
            return JS_EXCEPTION;
        }
    }
    return mds_js_submit_job(ctx, tv, mds_roar_cid, magic < 2, mds_roar_many_work, mds_roar_many_finish,
        mds_roar_many_free, u, who);
}

typedef struct {
    uint32_t* out;
    size_t limit;
    size_t n;
    uint32_t lo;
    uint32_t hi;
    uint32_t after;
    uint32_t next;
    int has_after;
    int has_more;
} mds_roar_scan_ud_t;

static void mds_roar_scan_work(mds_async_job_t* j)
{
    mds_roar_scan_ud_t* u = (mds_roar_scan_ud_t*)j->udata;
    u->out = (uint32_t*)malloc(u->limit * sizeof(uint32_t));
    if (!u->out) {
        j->err = MDS_ERR_OOM;
        return;
    }
    j->err = mds_roar_scan(j->obj->st, u->lo, u->hi, u->has_after, u->after, u->limit,
        u->out, &u->n, &u->has_more, &u->next);
}

static JSValue mds_roar_scan_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_roar_scan_ud_t* u = (mds_roar_scan_ud_t*)j->udata;
    uint32_t* p = u->out;
    u->out = NULL;
    JSValue items = mds_js_take_ta(ctx, p, u->n * sizeof(uint32_t), "Uint32Array");
    if (JS_IsException(items))
        return items;
    JSValue res = JS_NewObject(ctx);
    if (JS_IsException(res)) {
        JS_FreeValue(ctx, items);
        return res;
    }
    JS_DefinePropertyValueStr(ctx, res, "items", items, JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, res, "nextCursor", u->has_more ? JS_NewUint32(ctx, u->next) : JS_UNDEFINED,
        JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, res, "done", JS_NewBool(ctx, !u->has_more), JS_PROP_C_W_E);
    return res;
}

static void mds_roar_scan_free(mds_async_job_t* j)
{
    mds_roar_scan_ud_t* u = (mds_roar_scan_ud_t*)j->udata;
    free(u->out);
    free(u);
}

static JSValue mds_roar_scan_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    uint32_t lo = 0u, hi = UINT32_MAX, after = 0u;
    int has_after = 0;
    size_t limit = 1024u;
    if (argc > 0 && !JS_IsUndefined(argv[0]) && mds_roar_u32_arg(ctx, argv[0], &lo, "RoaringBitmap.scan") < 0)
        return JS_EXCEPTION;
    if (argc > 1 && !JS_IsUndefined(argv[1]) && mds_roar_u32_arg(ctx, argv[1], &hi, "RoaringBitmap.scan") < 0)
        return JS_EXCEPTION;
    if (argc > 2 && !JS_IsUndefined(argv[2])) {
        static const char* const scan_keys[] = { "after", "limit" };
        if (mds_js_is_plain_opts(ctx, argv[2]) <= 0)
            return JS_HasException(ctx) ? JS_EXCEPTION
                                        : JS_ThrowTypeError(ctx, "RoaringBitmap.scan: options must be a plain object");
        if (dyn_opts_strict(ctx, argv[2], scan_keys, 2) < 0)
            return JS_EXCEPTION;
        JSValue av = mds_js_get_own_prop(ctx, argv[2], "after");
        if (JS_IsException(av))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(av)) {
            if (mds_roar_u32_arg(ctx, av, &after, "RoaringBitmap.scan") < 0) {
                JS_FreeValue(ctx, av);
                return JS_EXCEPTION;
            }
            has_after = 1;
        }
        JS_FreeValue(ctx, av);
        JSValue lv = mds_js_get_own_prop(ctx, argv[2], "limit");
        if (JS_IsException(lv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(lv)) {
            double dl = 0.0;
            if (!JS_IsNumber(lv) || JS_ToFloat64(ctx, &dl, lv) < 0 || !isfinite(dl) || dl != floor(dl)
                || dl < 1.0 || dl > 1000000.0) {
                JS_FreeValue(ctx, lv);
                return JS_ThrowRangeError(ctx, "RoaringBitmap.scan: limit must be 1..1000000");
            }
            limit = (size_t)dl;
        }
        JS_FreeValue(ctx, lv);
    }
    mds_roar_scan_ud_t* u = (mds_roar_scan_ud_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->lo = lo;
    u->hi = hi;
    u->has_after = has_after;
    u->after = after;
    u->limit = limit;
    return mds_js_submit_job(ctx, tv, mds_roar_cid, 0, mds_roar_scan_work, mds_roar_scan_finish,
        mds_roar_scan_free, u, "RoaringBitmap.scan");
}

static JSValue mds_roar_persist(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_roar_cid, "RoaringBitmap.persist");
}
static JSValue mds_roar_verify(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_roar_cid, "RoaringBitmap.verify");
}
static JSValue mds_roar_evict(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_roar_cid, "RoaringBitmap.evictCold");
}
static JSValue mds_roar_compact_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_roar_cid, "RoaringBitmap.compact");
}
static JSValue mds_roar_stats(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_roar_cid, "RoaringBitmap.mmapStats");
}

static const JSCFunctionListEntry mds_roar_proto[] = {
    JS_CGETSET_DEF("size", mds_roar_size, NULL),
    JS_CFUNC_MAGIC_DEF("add", 1, mds_roar_single, 0),
    JS_CFUNC_MAGIC_DEF("tryAdd", 1, mds_roar_single, 1),
    JS_CFUNC_MAGIC_DEF("delete", 1, mds_roar_single, 2),
    JS_CFUNC_MAGIC_DEF("has", 1, mds_roar_single, 3),
    JS_CFUNC_MAGIC_DEF("addRange", 2, mds_roar_range_op, 0),
    JS_CFUNC_MAGIC_DEF("removeRange", 2, mds_roar_range_op, 1),
    JS_CFUNC_MAGIC_DEF("rangeCardinality", 2, mds_roar_range_op, 2),
    JS_CFUNC_DEF("rank", 1, mds_roar_rank_js),
    JS_CFUNC_DEF("select", 1, mds_roar_select_js),
    JS_CFUNC_MAGIC_DEF("min", 0, mds_roar_minmax, 0),
    JS_CFUNC_MAGIC_DEF("max", 0, mds_roar_minmax, 1),
    JS_CFUNC_DEF("clear", 0, mds_roar_clear_js),
    JS_CFUNC_DEF("isEmpty", 0, mds_roar_is_empty),
    JS_CFUNC_MAGIC_DEF("and", 1, mds_roar_binop_js, 0),
    JS_CFUNC_MAGIC_DEF("or", 1, mds_roar_binop_js, 1),
    JS_CFUNC_MAGIC_DEF("xor", 1, mds_roar_binop_js, 2),
    JS_CFUNC_MAGIC_DEF("andNot", 1, mds_roar_binop_js, 3),
    JS_CFUNC_MAGIC_DEF("andCardinality", 1, mds_roar_binop_js, 4),
    JS_CFUNC_MAGIC_DEF("orCardinality", 1, mds_roar_binop_js, 5),
    JS_CFUNC_MAGIC_DEF("xorCardinality", 1, mds_roar_binop_js, 6),
    JS_CFUNC_MAGIC_DEF("andNotCardinality", 1, mds_roar_binop_js, 7),
    JS_CFUNC_MAGIC_DEF("intersects", 1, mds_roar_binop_js, 8),
    JS_CFUNC_MAGIC_DEF("isSubsetOf", 1, mds_roar_binop_js, 9),
    JS_CFUNC_MAGIC_DEF("jaccard", 1, mds_roar_binop_js, 10),
    JS_CFUNC_MAGIC_DEF("addMany", 1, mds_roar_many_js, 0),
    JS_CFUNC_MAGIC_DEF("removeMany", 1, mds_roar_many_js, 1),
    JS_CFUNC_MAGIC_DEF("hasMany", 1, mds_roar_many_js, 2),
    JS_CFUNC_MAGIC_DEF("toArray", 0, mds_roar_many_js, 3),
    JS_CFUNC_DEF("scan", 3, mds_roar_scan_js),
    JS_CFUNC_DEF("persist", 1, mds_roar_persist),
    JS_CFUNC_DEF("verify", 0, mds_roar_verify),
    JS_CFUNC_DEF("evictCold", 0, mds_roar_evict),
    JS_CFUNC_DEF("compact", 0, mds_roar_compact_fn),
    JS_CFUNC_DEF("mmapStats", 0, mds_roar_stats),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "MmapRoaringBitmap", JS_PROP_CONFIGURABLE),
};

static const JSCFunctionListEntry mds_roar_static[] = { JS_CFUNC_DEF("open", 1, mds_roar_open) };
static JSClassDef mds_roar_class = { "RoaringBitmap", .finalizer = dyn_res_finalizer };

// ============================================================================
// Interner
// ============================================================================

static JSValue mds_int_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "Interner: expected a single options object");
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc > 0) {
        if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "Interner") < 0)
            return JS_EXCEPTION;
    } else {
        memset(&opts, 0, sizeof(opts));
    }
    intn_store_t* st = NULL;
    int rc = mds_intn_ops_create_st(MDS_KIND_INTERNER, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Interner");
    rc = mds_intern_init(st);
    if (rc != MDS_OK) {
        (void)intn_store_close(st);
        return mds_js_throw(ctx, rc, "Interner");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)intn_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_intn_ops;
    obj->kind = MDS_KIND_INTERNER;
    return dyn_res_wrap(ctx, new_target, mds_int_cid, obj, mds_js_common_dispose);
}

static JSValue mds_int_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_INTERNER, mds_int_cid, &mds_intn_ops, mds_intn_ops_open_st, mds_intn_val_open, "Interner.open");
}

static JSValue mds_int_str_op(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    const char* who = magic == 0 ? "Interner.intern" : magic == 1 ? "Interner.lookup" : "Interner.has";
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "%s: string required", who);
    MDS_GET_OBJ(o, ctx, tv, mds_int_cid, magic == 0, who);
    if (!o)
        return JS_EXCEPTION;
    size_t len = 0;
    const char* s = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!s)
        return JS_EXCEPTION;
    uint32_t id = 0u;
    int found = 0;
    int rc = (magic == 0) ? mds_intern_intern(o->st, s, len, &id) : mds_intern_lookup(o->st, s, len, &id, &found);
    JS_FreeCString(ctx, s);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, who);
    if (magic == 0)
        return JS_NewUint32(ctx, id);
    if (magic == 1)
        return found ? JS_NewUint32(ctx, id) : JS_UNDEFINED;
    return JS_NewBool(ctx, found);
}

static JSValue mds_int_get_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_int_cid, 0, "Interner.get");
    if (!o)
        return JS_EXCEPTION;
    double d = 0.0;
    if (argc < 1 || !JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &d, argv[0]) < 0 || !isfinite(d)
        || d != floor(d) || d < 0.0 || d > (double)UINT32_MAX)
        return JS_UNDEFINED;
    char* s = NULL;
    size_t len = 0;
    int found = 0;
    int rc = mds_intern_get(o->st, (uint32_t)d, &s, &len, &found);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Interner.get");
    if (!found)
        return JS_UNDEFINED;
    JSValue res = JS_NewStringLenWtf8(ctx, s, len);
    free(s);
    return res;
}

typedef struct {
    mds_key_batch_t batch;
    uint32_t* ids_in;
    size_t id_n;
    uint32_t* ids_out;
    int32_t* lkp_out;
    char** strs_out;
    size_t* lens_out;
    int mode;
    int pad0;
} mds_int_many_ud_t;

static void mds_int_many_work(mds_async_job_t* j)
{
    mds_int_many_ud_t* u = (mds_int_many_ud_t*)j->udata;
    if (u->mode == 0) {
        u->ids_out = (uint32_t*)malloc((u->batch.n ? u->batch.n : 1u) * sizeof(uint32_t));
        if (!u->ids_out) {
            j->err = MDS_ERR_OOM;
            return;
        }
        for (size_t i = 0; i < u->batch.n; i++) {
            int rc = mds_intern_intern(j->obj->st, (const char*)(u->batch.data + u->batch.offs[i]),
                u->batch.lens[i], &u->ids_out[i]);
            if (rc != MDS_OK) {
                j->err = rc;
                return;
            }
        }
    } else if (u->mode == 1) {
        u->lkp_out = (int32_t*)malloc((u->batch.n ? u->batch.n : 1u) * sizeof(int32_t));
        if (!u->lkp_out) {
            j->err = MDS_ERR_OOM;
            return;
        }
        for (size_t i = 0; i < u->batch.n; i++) {
            uint32_t id = 0u;
            int found = 0;
            int rc = mds_intern_lookup(j->obj->st, (const char*)(u->batch.data + u->batch.offs[i]),
                u->batch.lens[i], &id, &found);
            if (rc != MDS_OK) {
                j->err = rc;
                return;
            }
            u->lkp_out[i] = found ? (int32_t)id : -1;
        }
    } else {
        u->strs_out = (char**)calloc(u->id_n ? u->id_n : 1u, sizeof(char*));
        u->lens_out = (size_t*)calloc(u->id_n ? u->id_n : 1u, sizeof(size_t));
        if (!u->strs_out || !u->lens_out) {
            j->err = MDS_ERR_OOM;
            return;
        }
        for (size_t i = 0; i < u->id_n; i++) {
            int found = 0;
            int rc = mds_intern_get(j->obj->st, u->ids_in[i], &u->strs_out[i], &u->lens_out[i], &found);
            if (rc != MDS_OK) {
                j->err = rc;
                return;
            }
        }
    }
}

static JSValue mds_int_many_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_int_many_ud_t* u = (mds_int_many_ud_t*)j->udata;
    if (u->mode == 0) {
        uint32_t* p = u->ids_out;
        u->ids_out = NULL;
        return mds_js_take_ta(ctx, p, u->batch.n * sizeof(uint32_t), "Uint32Array");
    }
    if (u->mode == 1) {
        int32_t* p = u->lkp_out;
        u->lkp_out = NULL;
        return mds_js_take_ta(ctx, p, u->batch.n * sizeof(int32_t), "Int32Array");
    }
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return arr;
    for (size_t i = 0; i < u->id_n; i++) {
        JSValue v = u->strs_out[i] ? JS_NewStringLenWtf8(ctx, u->strs_out[i], u->lens_out[i]) : JS_UNDEFINED;
        if (JS_IsException(v)) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, v, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static void mds_int_many_free(mds_async_job_t* j)
{
    mds_int_many_ud_t* u = (mds_int_many_ud_t*)j->udata;
    mds_key_batch_free(&u->batch);
    free(u->ids_in);
    free(u->ids_out);
    free(u->lkp_out);
    if (u->strs_out) {
        for (size_t i = 0; i < u->id_n; i++)
            free(u->strs_out[i]);
        free(u->strs_out);
    }
    free(u->lens_out);
    free(u);
}

static JSValue mds_int_many_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    const char* who = magic == 0 ? "Interner.internMany" : magic == 1 ? "Interner.lookupMany" : "Interner.getMany";
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "%s: input required", who);
    mds_int_many_ud_t* u = (mds_int_many_ud_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->mode = magic;
    if (magic < 2) {
        if (mds_js_extract_keys(ctx, argv[0], &u->batch, who) < 0) {
            free(u);
            return JS_EXCEPTION;
        }
    } else {
        if (mds_js_extract_u32_array(ctx, argv[0], &u->ids_in, &u->id_n, 0x100000000ull, who) < 0) {
            free(u);
            return JS_EXCEPTION;
        }
    }
    return mds_js_submit_job(ctx, tv, mds_int_cid, magic == 0, mds_int_many_work, mds_int_many_finish,
        mds_int_many_free, u, who);
}

static JSValue mds_int_clear_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_int_cid, 1, "Interner.clear");
    if (!o)
        return JS_EXCEPTION;
    int rc = mds_intern_clear(o->st);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Interner.clear");
    return JS_UNDEFINED;
}

static JSValue mds_int_size(JSContext* ctx, JSValueConst tv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_int_cid, 0, "Interner.size");
    if (!o)
        return JS_EXCEPTION;
    return JS_NewUint32(ctx, ((const mds_intern_smeta_t*)intn_store_smeta_const(o->st))->size);
}

static JSValue mds_int_persist(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_int_cid, "Interner.persist");
}
static JSValue mds_int_verify(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_int_cid, "Interner.verify");
}
static JSValue mds_int_evict(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_int_cid, "Interner.evictCold");
}
static JSValue mds_int_compact(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_int_cid, "Interner.compact");
}
static JSValue mds_int_stats(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_int_cid, "Interner.mmapStats");
}

static const JSCFunctionListEntry mds_int_proto[] = {
    JS_CGETSET_DEF("size", mds_int_size, NULL),
    JS_CFUNC_MAGIC_DEF("intern", 1, mds_int_str_op, 0),
    JS_CFUNC_MAGIC_DEF("lookup", 1, mds_int_str_op, 1),
    JS_CFUNC_MAGIC_DEF("has", 1, mds_int_str_op, 2),
    JS_CFUNC_DEF("get", 1, mds_int_get_js),
    JS_CFUNC_MAGIC_DEF("internMany", 1, mds_int_many_js, 0),
    JS_CFUNC_MAGIC_DEF("lookupMany", 1, mds_int_many_js, 1),
    JS_CFUNC_MAGIC_DEF("getMany", 1, mds_int_many_js, 2),
    JS_CFUNC_DEF("clear", 0, mds_int_clear_js),
    JS_CFUNC_DEF("persist", 1, mds_int_persist),
    JS_CFUNC_DEF("verify", 0, mds_int_verify),
    JS_CFUNC_DEF("evictCold", 0, mds_int_evict),
    JS_CFUNC_DEF("compact", 0, mds_int_compact),
    JS_CFUNC_DEF("mmapStats", 0, mds_int_stats),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "MmapInterner", JS_PROP_CONFIGURABLE),
};

static const JSCFunctionListEntry mds_int_static[] = { JS_CFUNC_DEF("open", 1, mds_int_open) };
static JSClassDef mds_int_class = { "Interner", .finalizer = dyn_res_finalizer };

int mds_roar_extract_u64_ids(JSContext* ctx, JSValueConst fv, uint64_t** out_ids, size_t* out_n)
{
    if (!mds_roar_cid || !JS_IsObject(fv) || JS_GetClassID(fv) != mds_roar_cid)
        return 0;
    DynResource* r = dyn_res_get(ctx, fv, mds_roar_cid);
    if (!r)
        return -1;
    if (dyn_res_check_read(ctx, r, "VectorIndex.search") < 0)
        return -1;
    mds_js_obj_t* obj = (mds_js_obj_t*)r->native;
    if (!obj || !obj->st) {
        (void)mds_js_throw(ctx, MDS_ERR_CLOSED, "VectorIndex.search");
        return -1;
    }
    MDS_GUARD(g);
    mds_js_guard_lock_obj(obj, 0, &g);
    uint32_t* arr32 = NULL;
    size_t n = 0;
    int rc = mds_roar_to_array(obj->st, &arr32, &n);
    if (rc != MDS_OK) {
        (void)mds_js_throw(ctx, rc, "VectorIndex.search");
        return -1;
    }
    size_t alloc_n = n ? n : 1u;
    if (alloc_n > SIZE_MAX / sizeof(uint64_t)) {
        free(arr32);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    uint64_t* ids = (uint64_t*)malloc(alloc_n * sizeof(uint64_t));
    if (!ids) {
        free(arr32);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    for (size_t i = 0; i < n; i++)
        ids[i] = (uint64_t)arr32[i];
    free(arr32);
    *out_ids = ids;
    *out_n = n;
    return 1;
}

int mds_roaring_register(JSContext* ctx, JSModuleDef* m)
{
    if (dyn_register_class_static(ctx, m, &mds_roar_cid, &mds_roar_class,
            mds_roar_proto, countof(mds_roar_proto), mds_roar_static, countof(mds_roar_static),
            mds_roar_ctor, "RoaringBitmap") < 0)
        return -1;
    return dyn_register_class_static(ctx, m, &mds_int_cid, &mds_int_class,
        mds_int_proto, countof(mds_int_proto), mds_int_static, countof(mds_int_static),
        mds_int_ctor, "Interner");
}

#endif
