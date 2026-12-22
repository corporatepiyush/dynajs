#include "mmapds-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

#include "core/mmapds/mds-bitset.h"

MDS_DEFINE_STORE_OPS(mds_bs_ops, bs, mds_bitset_compact(s));
static int mds_bs_ops_val_open(void* st) { return mds_bitset_validate_open((bs_store_t*)st); }

#include <math.h>
#include <stdlib.h>

static JSClassID mds_bs_cid;

#define MDS_BS_GET(var, ctx, tv, w, who) MDS_GET_OBJ(var, ctx, tv, mds_bs_cid, w, who)

static int mds_bs_idx_arg(JSContext* ctx, JSValueConst v, uint64_t max_excl, uint64_t* out, const char* who)
{
    double d = 0.0;
    if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) < 0 || !isfinite(d) || d != floor(d)
        || d < 0.0 || d >= (double)max_excl) {
        JS_ThrowRangeError(ctx, "%s: bit index out of range", who);
        return -1;
    }
    *out = (uint64_t)d;
    return 0;
}

static JSValue mds_bs_ctor(JSContext* ctx, JSValueConst nt, int argc, JSValueConst* argv)
{
    if (JS_IsUndefined(nt))
        return JS_ThrowTypeError(ctx, "BitSet requires 'new'");
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "BitSet: expected a single options object");
    uint64_t hint = 0u;
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc == 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        if (mds_js_is_plain_opts(ctx, argv[0]) <= 0)
            return JS_HasException(ctx) ? JS_EXCEPTION
                                        : JS_ThrowTypeError(ctx, "BitSet: options must be a plain object");
        if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "BitSet") < 0)
            return JS_EXCEPTION;
        JSValue sv = mds_js_get_own_prop(ctx, argv[0], "size");
        if (JS_IsException(sv)) {
            mds_js_release_opts(ctx, ph, pv);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(sv)) {
            double d = 0.0;
            if (!JS_IsNumber(sv) || JS_ToFloat64(ctx, &d, sv) < 0 || !isfinite(d) || d != floor(d)
                || d < 0.0 || d > (double)MDS_BITSET_MAX_BITS) {
                JS_FreeValue(ctx, sv);
                mds_js_release_opts(ctx, ph, pv);
                return JS_ThrowRangeError(ctx, "BitSet: size must be an integer in [0, 2^30]");
            }
            hint = (uint64_t)d;
        }
        JS_FreeValue(ctx, sv);
    } else {
        memset(&opts, 0, sizeof(opts));
    }

    bs_store_t* st = NULL;
    int rc = mds_bs_ops_create_st(MDS_KIND_BITSET, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "BitSet");
    rc = mds_bitset_init(st, hint);
    if (rc != MDS_OK) {
        (void)bs_store_close(st);
        return mds_js_throw(ctx, rc, "BitSet");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)bs_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_bs_ops;
    obj->kind = MDS_KIND_BITSET;
    return dyn_res_wrap(ctx, nt, mds_bs_cid, obj, mds_js_common_dispose);
}

static JSValue mds_bs_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_BITSET, mds_bs_cid, &mds_bs_ops, mds_bs_ops_open_st, mds_bs_ops_val_open, "BitSet.open");
}

static JSValue mds_bs_count_js(JSContext* ctx, JSValueConst tv)
{
    MDS_BS_GET(obj, ctx, tv, 0, "BitSet.count");
    if (!obj)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, (int64_t)mds_bitset_count(obj->st));
}

static JSValue mds_bs_set_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_BS_GET(obj, ctx, tv, 1, "BitSet.set");
    if (!obj)
        return JS_EXCEPTION;
    uint64_t bit = 0;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "BitSet.set: bit index required");
    if (mds_bs_idx_arg(ctx, argv[0], MDS_BITSET_MAX_BITS, &bit, "BitSet.set") < 0)
        return JS_EXCEPTION;
    int rc = mds_bitset_set(obj->st, bit);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "BitSet.set");
    return JS_DupValue(ctx, tv);
}

static JSValue mds_bs_clear_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_BS_GET(obj, ctx, tv, 1, "BitSet.clear");
    if (!obj)
        return JS_EXCEPTION;
    uint64_t bit = 0;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "BitSet.clear: bit index required");
    if (mds_bs_idx_arg(ctx, argv[0], 1ull << 32, &bit, "BitSet.clear") < 0)
        return JS_EXCEPTION;
    int rc = mds_bitset_clear_bit(obj->st, bit);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "BitSet.clear");
    return JS_DupValue(ctx, tv);
}

static JSValue mds_bs_flip_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_BS_GET(obj, ctx, tv, 1, "BitSet.flip");
    if (!obj)
        return JS_EXCEPTION;
    uint64_t bit = 0;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "BitSet.flip: bit index required");
    if (mds_bs_idx_arg(ctx, argv[0], MDS_BITSET_MAX_BITS, &bit, "BitSet.flip") < 0)
        return JS_EXCEPTION;
    int rc = mds_bitset_flip(obj->st, bit);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "BitSet.flip");
    return JS_DupValue(ctx, tv);
}

static JSValue mds_bs_get_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_BS_GET(obj, ctx, tv, 0, "BitSet.get");
    if (!obj)
        return JS_EXCEPTION;
    uint64_t bit = 0;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "BitSet.get: bit index required");
    if (mds_bs_idx_arg(ctx, argv[0], 1ull << 32, &bit, "BitSet.get") < 0)
        return JS_EXCEPTION;
    int v = 0;
    int rc = mds_bitset_get(obj->st, bit, &v);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "BitSet.get");
    return v ? JS_TRUE : JS_FALSE;
}

static JSValue mds_bs_next_set_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_BS_GET(obj, ctx, tv, 0, "BitSet.nextSet");
    if (!obj)
        return JS_EXCEPTION;
    uint64_t from = 0;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "BitSet.nextSet: bit index required");
    if (mds_bs_idx_arg(ctx, argv[0], 1ull << 32, &from, "BitSet.nextSet") < 0)
        return JS_EXCEPTION;
    int64_t nxt = -1;
    int rc = mds_bitset_next_set(obj->st, from, &nxt);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "BitSet.nextSet");
    return JS_NewInt64(ctx, nxt);
}

static JSValue mds_bs_clear_all_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_BS_GET(obj, ctx, tv, 1, "BitSet.clearAll");
    if (!obj)
        return JS_EXCEPTION;
    int rc = mds_bitset_clear_all(obj->st);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "BitSet.clearAll");
    return JS_UNDEFINED;
}

static JSValue mds_bs_to_array_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_BS_GET(obj, ctx, tv, 0, "BitSet.toArray");
    if (!obj)
        return JS_EXCEPTION;
    uint64_t cnt = mds_bitset_count(obj->st);
    if (cnt > (1ull << 24))
        return JS_ThrowRangeError(ctx, "BitSet.toArray: too many set bits; use scan()");
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return arr;
    uint32_t idx = 0u;
    int64_t pos = 0;
    for (;;) {
        int rc = mds_bitset_next_set(obj->st, (uint64_t)pos, &pos);
        if (rc != MDS_OK) {
            JS_FreeValue(ctx, arr);
            return mds_js_throw(ctx, rc, "BitSet.toArray");
        }
        if (pos < 0)
            break;
        if (JS_DefinePropertyValueUint32(ctx, arr, idx++, JS_NewInt64(ctx, pos), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        pos++;
    }
    return arr;
}

typedef struct {
    uint32_t* indices;
    uint8_t* out_u8;
    size_t n;
    int mode;
    int pad0;
} mds_bs_many_job_t;

static void mds_bs_many_work(mds_async_job_t* j)
{
    mds_bs_many_job_t* a = (mds_bs_many_job_t*)j->udata;
    bs_store_t* st = j->obj->st;
    const uint32_t* idx = a->indices;
    size_t n = a->n;
    if (a->mode == 0) {
        for (size_t i = 0; i < n; i++) {
            int rc = mds_bitset_set(st, idx[i]);
            if (__builtin_expect(rc != MDS_OK, 0)) {
                j->err = rc;
                return;
            }
        }
    } else if (a->mode == 1) {
        for (size_t i = 0; i < n; i++) {
            int rc = mds_bitset_clear_bit(st, idx[i]);
            if (__builtin_expect(rc != MDS_OK, 0)) {
                j->err = rc;
                return;
            }
        }
    } else {
        uint8_t* out = a->out_u8;
        for (size_t i = 0; i < n; i++) {
            int v = 0;
            int rc = mds_bitset_get(st, idx[i], &v);
            if (__builtin_expect(rc != MDS_OK, 0)) {
                j->err = rc;
                return;
            }
            out[i] = (uint8_t)v;
        }
    }
    j->err = MDS_OK;
}

static JSValue mds_bs_many_finish_u8(JSContext* ctx, mds_async_job_t* j)
{
    mds_bs_many_job_t* a = (mds_bs_many_job_t*)j->udata;
    return dyn_nat_u8_copy(ctx, a->out_u8, a->n);
}

static void mds_bs_many_cleanup(mds_async_job_t* j)
{
    mds_bs_many_job_t* a = (mds_bs_many_job_t*)j->udata;
    if (!a)
        return;
    free(a->indices);
    free(a->out_u8);
    free(a);
    j->udata = NULL;
}

static JSValue mds_bs_many_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    const char* who = (magic == 0) ? "BitSet.setMany" : ((magic == 1) ? "BitSet.clearMany" : "BitSet.getMany");
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "%s: indices required", who);
    mds_bs_many_job_t* a = (mds_bs_many_job_t*)calloc(1, sizeof(*a));
    if (!a)
        return JS_ThrowOutOfMemory(ctx);
    a->mode = magic;
    uint64_t lim = (magic == 0) ? MDS_BITSET_MAX_BITS : (1ull << 32);
    if (mds_js_extract_u32_array(ctx, argv[0], &a->indices, &a->n, lim, who) < 0) {
        free(a);
        return JS_EXCEPTION;
    }
    if (magic == 2 && a->n > 0) {
        a->out_u8 = (uint8_t*)calloc(a->n, 1u);
        if (!a->out_u8) {
            free(a->indices);
            free(a);
            return JS_ThrowOutOfMemory(ctx);
        }
    }
    return mds_js_submit_job(ctx, tv, mds_bs_cid, magic != 2,
        mds_bs_many_work, (magic == 2) ? mds_bs_many_finish_u8 : NULL, mds_bs_many_cleanup, a, who);
}

typedef struct {
    bs_store_t* src;
    DynResLock src_lock;
    int has_src_lock;
    int op;
} mds_bs_bitop_job_t;

static void mds_bs_bitop_work(mds_async_job_t* j)
{
    mds_bs_bitop_job_t* a = (mds_bs_bitop_job_t*)j->udata;
    j->err = mds_bitset_bitop(j->obj->st, a->src, a->op);
}

static JSValue mds_bs_bitop_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_bs_bitop_job_t* a = (mds_bs_bitop_job_t*)j->udata;
    if (a && a->has_src_lock) {
        dyn_res_unlock(ctx, &a->src_lock);
        a->has_src_lock = 0;
    }
    return JS_UNDEFINED;
}

static void mds_bs_bitop_cleanup(mds_async_job_t* j)
{
    mds_bs_bitop_job_t* a = (mds_bs_bitop_job_t*)j->udata;
    if (!a)
        return;
    if (a->has_src_lock) {
        if (j->ctx)
            dyn_res_unlock(j->ctx, &a->src_lock);
        else if (j->rt)
            dyn_res_unlock_rt(j->rt, &a->src_lock);
        a->has_src_lock = 0;
    }
    free(a);
    j->udata = NULL;
}

static int mds_bs_lock_src(JSContext* ctx, JSValueConst src_val, DynResLock* out_lock)
{
    return dyn_res_lock(ctx, src_val, mds_bs_cid, 0, out_lock);
}

static JSValue mds_bs_bitop_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    const char* who = (magic == 0) ? "BitSet.and" : ((magic == 1) ? "BitSet.or" : "BitSet.xor");
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "%s: other BitSet required", who);
    DynResource* sr = dyn_res_get(ctx, argv[0], mds_bs_cid);
    if (!sr)
        return JS_EXCEPTION;
    mds_js_obj_t* sobj = (mds_js_obj_t*)sr->native;
    if (!sobj || !sobj->st)
        return mds_js_throw(ctx, MDS_ERR_CLOSED, who);
    mds_bs_bitop_job_t* a = (mds_bs_bitop_job_t*)calloc(1, sizeof(*a));
    if (!a)
        return JS_ThrowOutOfMemory(ctx);
    a->src = sobj->st;
    a->op = magic;
    mds_js_obj_t* src_obj = NULL;
    if (!JS_SameValue(ctx, tv, argv[0])) {
        if (mds_bs_lock_src(ctx, argv[0], &a->src_lock) < 0) {
            free(a);
            return JS_EXCEPTION;
        }
        a->has_src_lock = 1;
        src_obj = sobj;
    }
    return mds_js_submit_job2(ctx, tv, mds_bs_cid, 1, src_obj,
        mds_bs_bitop_work, mds_bs_bitop_finish, mds_bs_bitop_cleanup, a, who);
}

typedef struct {
    uint64_t lo;
    uint64_t hi;
    uint64_t after_bit;
    size_t limit;
    uint64_t* bits;
    size_t n;
    uint64_t next;
    int has_after;
    int has_more;
} mds_bs_scan_job_t;

static void mds_bs_scan_work(mds_async_job_t* j)
{
    mds_bs_scan_job_t* a = (mds_bs_scan_job_t*)j->udata;
    j->err = mds_bitset_scan(j->obj->st, a->lo, a->hi, a->has_after, a->after_bit, a->limit,
        a->bits, &a->n, &a->has_more, &a->next);
}

static JSValue mds_bs_scan_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_bs_scan_job_t* a = (mds_bs_scan_job_t*)j->udata;
    JSValue res = JS_NewObject(ctx);
    JSValue items = JS_NewArray(ctx);
    if (JS_IsException(res) || JS_IsException(items)) {
        JS_FreeValue(ctx, res);
        JS_FreeValue(ctx, items);
        return JS_EXCEPTION;
    }
    for (size_t i = 0; i < a->n; i++)
        JS_DefinePropertyValueUint32(ctx, items, (uint32_t)i, JS_NewInt64(ctx, (int64_t)a->bits[i]), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, res, "items", items, JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, res, "nextCursor",
        a->has_more ? JS_NewInt64(ctx, (int64_t)a->next) : JS_UNDEFINED, JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, res, "done", a->has_more ? JS_FALSE : JS_TRUE, JS_PROP_C_W_E);
    return res;
}

static void mds_bs_scan_cleanup(mds_async_job_t* j)
{
    mds_bs_scan_job_t* a = (mds_bs_scan_job_t*)j->udata;
    if (!a)
        return;
    free(a->bits);
    free(a);
    j->udata = NULL;
}

static JSValue mds_bs_scan_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    uint64_t lo = 0u, hi = MDS_BITSET_MAX_BITS - 1u;
    int has_after = 0;
    uint64_t after_bit = 0u;
    size_t limit = 1024u;
    if (argc > 0 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        if (mds_bs_idx_arg(ctx, argv[0], 1ull << 32, &lo, "BitSet.scan") < 0)
            return JS_EXCEPTION;
    }
    if (argc > 1 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        if (mds_bs_idx_arg(ctx, argv[1], 1ull << 32, &hi, "BitSet.scan") < 0)
            return JS_EXCEPTION;
    }
    if (argc > 2 && !JS_IsUndefined(argv[2]) && !JS_IsNull(argv[2])) {
        static const char* const scan_keys[] = { "after", "limit" };
        if (mds_js_is_plain_opts(ctx, argv[2]) <= 0)
            return JS_HasException(ctx) ? JS_EXCEPTION
                                        : JS_ThrowTypeError(ctx, "BitSet.scan: options must be a plain object");
        if (dyn_opts_strict(ctx, argv[2], scan_keys, 2) < 0)
            return JS_EXCEPTION;
        JSValue av = mds_js_get_own_prop(ctx, argv[2], "after");
        if (JS_IsException(av))
            return av;
        if (!JS_IsUndefined(av)) {
            if (mds_bs_idx_arg(ctx, av, 1ull << 32, &after_bit, "BitSet.scan") < 0) {
                JS_FreeValue(ctx, av);
                return JS_EXCEPTION;
            }
            has_after = 1;
        }
        JS_FreeValue(ctx, av);
        JSValue lv = mds_js_get_own_prop(ctx, argv[2], "limit");
        if (JS_IsException(lv))
            return lv;
        if (!JS_IsUndefined(lv)) {
            double dl = 0.0;
            if (!JS_IsNumber(lv) || JS_ToFloat64(ctx, &dl, lv) < 0
                || !isfinite(dl) || dl != floor(dl) || dl < 1.0 || dl > 1048576.0) {
                JS_FreeValue(ctx, lv);
                return JS_ThrowRangeError(ctx, "BitSet.scan: limit must be an integer in [1, 1048576]");
            }
            limit = (size_t)dl;
        }
        JS_FreeValue(ctx, lv);
    }

    mds_bs_scan_job_t* a = (mds_bs_scan_job_t*)calloc(1, sizeof(*a));
    if (!a)
        return JS_ThrowOutOfMemory(ctx);
    a->lo = lo;
    a->hi = hi;
    a->has_after = has_after;
    a->after_bit = after_bit;
    a->limit = limit;
    a->bits = (uint64_t*)malloc(limit * sizeof(uint64_t));
    if (!a->bits) {
        free(a);
        return JS_ThrowOutOfMemory(ctx);
    }
    return mds_js_submit_job(ctx, tv, mds_bs_cid, 0,
        mds_bs_scan_work, mds_bs_scan_finish, mds_bs_scan_cleanup, a, "BitSet.scan");
}

static JSValue mds_bs_persist(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_bs_cid, "BitSet.persist");
}
static JSValue mds_bs_verify(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_bs_cid, "BitSet.verify");
}
static JSValue mds_bs_evict(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_bs_cid, "BitSet.evictCold");
}
static JSValue mds_bs_compact(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_bs_cid, "BitSet.compact");
}
static JSValue mds_bs_stats(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_bs_cid, "BitSet.mmapStats");
}

static const JSCFunctionListEntry mds_bs_proto[] = {
    JS_CGETSET_DEF("count", mds_bs_count_js, NULL),
    JS_CGETSET_DEF("size", mds_bs_count_js, NULL),
    JS_CFUNC_DEF("set", 1, mds_bs_set_js),
    JS_CFUNC_DEF("clear", 1, mds_bs_clear_js),
    JS_CFUNC_DEF("clearAll", 0, mds_bs_clear_all_js),
    JS_CFUNC_DEF("flip", 1, mds_bs_flip_js),
    JS_CFUNC_DEF("get", 1, mds_bs_get_js),
    JS_CFUNC_DEF("nextSet", 1, mds_bs_next_set_js),
    JS_CFUNC_DEF("toArray", 0, mds_bs_to_array_js),
    JS_CFUNC_MAGIC_DEF("setMany", 1, mds_bs_many_js, 0),
    JS_CFUNC_MAGIC_DEF("clearMany", 1, mds_bs_many_js, 1),
    JS_CFUNC_MAGIC_DEF("getMany", 1, mds_bs_many_js, 2),
    JS_CFUNC_MAGIC_DEF("and", 1, mds_bs_bitop_js, 0),
    JS_CFUNC_MAGIC_DEF("or", 1, mds_bs_bitop_js, 1),
    JS_CFUNC_MAGIC_DEF("xor", 1, mds_bs_bitop_js, 2),
    JS_CFUNC_DEF("scan", 3, mds_bs_scan_js),
    JS_CFUNC_DEF("persist", 1, mds_bs_persist),
    JS_CFUNC_DEF("verify", 0, mds_bs_verify),
    JS_CFUNC_DEF("evictCold", 0, mds_bs_evict),
    JS_CFUNC_DEF("compact", 0, mds_bs_compact),
    JS_CFUNC_DEF("mmapStats", 0, mds_bs_stats),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "MmapBitSet", JS_PROP_CONFIGURABLE),
};
static const JSCFunctionListEntry mds_bs_static[] = { JS_CFUNC_DEF("open", 1, mds_bs_open) };
static JSClassDef mds_bs_class = { "BitSet", .finalizer = dyn_res_finalizer };

int mds_bitset_extract_u64_ids(JSContext* ctx, JSValueConst fv, uint64_t** out_ids, size_t* out_n)
{
    if (!mds_bs_cid || !JS_IsObject(fv) || JS_GetClassID(fv) != mds_bs_cid)
        return 0;
    DynResource* r = dyn_res_get(ctx, fv, mds_bs_cid);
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
    uint64_t total = mds_bitset_count(obj->st);
    size_t alloc_n = total ? (size_t)total : 1u;
    if (total > (uint64_t)MDS_BITSET_MAX_BITS || alloc_n > SIZE_MAX / sizeof(uint64_t)) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    uint64_t* ids = (uint64_t*)malloc(alloc_n * sizeof(uint64_t));
    if (!ids) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    size_t n = 0;
    int more = 0;
    if (total > 0u) {
        int rc = mds_bitset_scan(obj->st, 0u, MDS_BITSET_MAX_BITS - 1u, 0, 0u, (size_t)total, ids, &n, &more, NULL);
        if (rc != MDS_OK) {
            free(ids);
            (void)mds_js_throw(ctx, rc, "VectorIndex.search");
            return -1;
        }
    }
    *out_ids = ids;
    *out_n = n;
    return 1;
}

int mds_bitset_register(JSContext* ctx, JSModuleDef* m)
{
    return dyn_register_class_static(ctx, m, &mds_bs_cid, &mds_bs_class,
        mds_bs_proto, countof(mds_bs_proto), mds_bs_static, countof(mds_bs_static),
        mds_bs_ctor, "BitSet");
}

#endif
