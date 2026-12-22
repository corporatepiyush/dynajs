#include "mmapds-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

#include "core/mmapds/mds-sketch.h"

MDS_DEFINE_STORE_OPS_NOCOMPACT(mds_sk_ops, sk);
static int mds_bloom_val_open(void* st) { return mds_bloom_validate_open((sk_store_t*)st); }
static int mds_cms_val_open(void* st) { return mds_cms_validate_open((sk_store_t*)st); }
static int mds_hll_val_open(void* st) { return mds_hll_validate_open((sk_store_t*)st); }
static int mds_cuckoo_val_open(void* st) { return mds_cuckoo_validate_open((sk_store_t*)st); }

#include <math.h>
#include <stdlib.h>

static JSClassID mds_bloom_cid;
static JSClassID mds_cms_cid;
static JSClassID mds_hll_cid;
static JSClassID mds_cuckoo_cid;

#define MDS_SK_GET(var, ctx, tv, cid, w, who) MDS_GET_OBJ(var, ctx, tv, cid, w, who)

static JSValue mds_sk_open_common(JSContext* ctx, int argc, JSValueConst* argv,
    mds_kind_t kind, JSClassID cid, mds_validate_store_fn val_fn, const char* who)
{
    return mds_js_open_common(ctx, argc, argv, kind, cid, &mds_sk_ops, mds_sk_ops_open_st, val_fn, who);
}

// Generic offloaded key-batch job shared by BloomFilter, CountMinSketch, HyperLogLog, CuckooFilter
typedef struct {
    mds_key_batch_t keys;
    double* counts;
    uint8_t* out_u8;
    double* out_f64;
    uint64_t out_num;
    int mode;
    int pad0;
} mds_sk_batch_job_t;

static void mds_sk_batch_cleanup(mds_async_job_t* j)
{
    mds_sk_batch_job_t* a = (mds_sk_batch_job_t*)j->udata;
    if (!a)
        return;
    mds_key_batch_free(&a->keys);
    free(a->counts);
    free(a->out_u8);
    free(a->out_f64);
    free(a);
    j->udata = NULL;
}

static JSValue mds_sk_finish_u8(JSContext* ctx, mds_async_job_t* j)
{
    mds_sk_batch_job_t* a = (mds_sk_batch_job_t*)j->udata;
    return dyn_nat_u8_copy(ctx, a->out_u8, a->keys.n);
}

static JSValue mds_sk_finish_f64(JSContext* ctx, mds_async_job_t* j)
{
    mds_sk_batch_job_t* a = (mds_sk_batch_job_t*)j->udata;
    double* buf = a->out_f64;
    a->out_f64 = NULL;
    return mds_js_take_ta(ctx, buf, a->keys.n * sizeof(double), "Float64Array");
}

static JSValue mds_sk_finish_num(JSContext* ctx, mds_async_job_t* j)
{
    mds_sk_batch_job_t* a = (mds_sk_batch_job_t*)j->udata;
    return JS_NewInt64(ctx, (int64_t)a->out_num);
}

// Generic offloaded merge job (locks source read-only on JS thread before submit)
typedef struct {
    sk_store_t* src;
    DynResLock src_lock;
    int has_src_lock;
    int kind;
} mds_sk_merge_job_t;

static void mds_sk_merge_work(mds_async_job_t* j)
{
    mds_sk_merge_job_t* a = (mds_sk_merge_job_t*)j->udata;
    if (a->kind == (int)MDS_KIND_BLOOM)
        j->err = mds_bloom_merge(j->obj->st, a->src);
    else if (a->kind == (int)MDS_KIND_CMS)
        j->err = mds_cms_merge(j->obj->st, a->src);
    else
        j->err = mds_hll_merge(j->obj->st, a->src);
}

static JSValue mds_sk_merge_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_sk_merge_job_t* a = (mds_sk_merge_job_t*)j->udata;
    if (a && a->has_src_lock) {
        dyn_res_unlock(ctx, &a->src_lock);
        a->has_src_lock = 0;
    }
    return JS_UNDEFINED;
}

static void mds_sk_merge_cleanup(mds_async_job_t* j)
{
    mds_sk_merge_job_t* a = (mds_sk_merge_job_t*)j->udata;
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

static int mds_sk_lock_src(JSContext* ctx, JSValueConst src_val, JSClassID cid, DynResLock* out_lock)
{
    return dyn_res_lock(ctx, src_val, cid, 0, out_lock);
}

static JSValue mds_sk_submit_merge(JSContext* ctx, JSValueConst this_val, JSValueConst src_val,
    JSClassID cid, mds_kind_t kind, const char* who)
{
    DynResource* sr = dyn_res_get(ctx, src_val, cid);
    if (!sr)
        return JS_EXCEPTION;
    mds_js_obj_t* sobj = (mds_js_obj_t*)sr->native;
    if (!sobj || !sobj->st)
        return mds_js_throw(ctx, MDS_ERR_CLOSED, who);

    mds_sk_merge_job_t* a = (mds_sk_merge_job_t*)calloc(1, sizeof(*a));
    if (!a)
        return JS_ThrowOutOfMemory(ctx);
    a->src = sobj->st;
    a->kind = (int)kind;
    mds_js_obj_t* src_obj = NULL;
    if (!JS_SameValue(ctx, this_val, src_val)) {
        if (mds_sk_lock_src(ctx, src_val, cid, &a->src_lock) < 0) {
            free(a);
            return JS_EXCEPTION;
        }
        a->has_src_lock = 1;
        src_obj = sobj;
    }
    JSValue p = mds_js_submit_job2(ctx, this_val, cid, 1, src_obj,
        mds_sk_merge_work, mds_sk_merge_finish, mds_sk_merge_cleanup, a, who);
    if (JS_IsException(p)) {
        // cleanup callback already ran and freed a (including unlocking src_lock if ctx was set)
    }
    return p;
}

// ==================== BloomFilter ====================

static JSValue mds_bloom_ctor(JSContext* ctx, JSValueConst nt, int argc, JSValueConst* argv)
{
    if (JS_IsUndefined(nt))
        return JS_ThrowTypeError(ctx, "BloomFilter requires 'new'");
    if (argc != 1 || mds_js_is_plain_opts(ctx, argv[0]) <= 0)
        return JS_HasException(ctx) ? JS_EXCEPTION
                                    : JS_ThrowTypeError(ctx, "BloomFilter: options object with bits is required");
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    uint64_t seed = 0;
    if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "BloomFilter") < 0)
        return JS_EXCEPTION;
    if (mds_js_parse_seed(ctx, argv[0], &seed, "BloomFilter") < 0) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }
    JSValue bv = mds_js_get_own_prop(ctx, argv[0], "bits");
    if (JS_IsException(bv)) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }
    double dbits = 0.0;
    if (!JS_IsNumber(bv) || JS_ToFloat64(ctx, &dbits, bv) < 0 || !isfinite(dbits) || dbits != floor(dbits)
        || dbits < 1.0 || dbits > (double)(1ull << 30)) {
        JS_FreeValue(ctx, bv);
        mds_js_release_opts(ctx, ph, pv);
        return JS_ThrowRangeError(ctx, "BloomFilter: bits must be an integer in [1, 2^30]");
    }
    JS_FreeValue(ctx, bv);
    uint32_t hashes = 3u;
    JSValue hv = mds_js_get_own_prop(ctx, argv[0], "hashes");
    if (JS_IsException(hv)) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }
    if (!JS_IsUndefined(hv)) {
        double dh = 0.0;
        if (!JS_IsNumber(hv) || JS_ToFloat64(ctx, &dh, hv) < 0 || !isfinite(dh) || dh != floor(dh)
            || dh < 1.0 || dh > 32.0) {
            JS_FreeValue(ctx, hv);
            mds_js_release_opts(ctx, ph, pv);
            return JS_ThrowRangeError(ctx, "BloomFilter: hashes must be an integer in [1, 32]");
        }
        hashes = (uint32_t)dh;
    }
    JS_FreeValue(ctx, hv);

    sk_store_t* st = NULL;
    int rc = mds_sk_ops_create_st(MDS_KIND_BLOOM, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "BloomFilter");
    rc = mds_bloom_init(st, (uint64_t)dbits, hashes, seed);
    if (rc != MDS_OK) {
        (void)sk_store_close(st);
        return mds_js_throw(ctx, rc, "BloomFilter");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)sk_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_sk_ops;
    obj->kind = MDS_KIND_BLOOM;
    return dyn_res_wrap(ctx, nt, mds_bloom_cid, obj, mds_js_common_dispose);
}

static JSValue mds_bloom_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_sk_open_common(ctx, argc, argv, MDS_KIND_BLOOM, mds_bloom_cid, mds_bloom_val_open, "BloomFilter.open");
}

static JSValue mds_bloom_add_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_SK_GET(obj, ctx, tv, mds_bloom_cid, 1, "BloomFilter.add");
    if (!obj)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "BloomFilter.add: key required");
    size_t len = 0;
    const char* s = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!s)
        return JS_EXCEPTION;
    int rc = mds_bloom_add(obj->st, (const uint8_t*)s, len);
    JS_FreeCString(ctx, s);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "BloomFilter.add");
    return JS_DupValue(ctx, tv);
}

static JSValue mds_bloom_has_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_SK_GET(obj, ctx, tv, mds_bloom_cid, 0, "BloomFilter.mayContain");
    if (!obj)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "BloomFilter.mayContain: key required");
    size_t len = 0;
    const char* s = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!s)
        return JS_EXCEPTION;
    int found = 0;
    int rc = mds_bloom_may_contain(obj->st, (const uint8_t*)s, len, &found);
    JS_FreeCString(ctx, s);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "BloomFilter.mayContain");
    return found ? JS_TRUE : JS_FALSE;
}

static void mds_bloom_batch_work(mds_async_job_t* j)
{
    mds_sk_batch_job_t* a = (mds_sk_batch_job_t*)j->udata;
    sk_store_t* st = j->obj->st;
    const uint8_t* data = a->keys.data;
    const size_t* offs = a->keys.offs;
    const uint32_t* lens = a->keys.lens;
    size_t n = a->keys.n;
    if (a->mode == 0) {
        for (size_t i = 0; i < n; i++) {
            int rc = mds_bloom_add(st, data + offs[i], lens[i]);
            if (__builtin_expect(rc != MDS_OK, 0)) {
                j->err = rc;
                return;
            }
        }
    } else {
        uint8_t* out = a->out_u8;
        for (size_t i = 0; i < n; i++) {
            int f = 0;
            int rc = mds_bloom_may_contain(st, data + offs[i], lens[i], &f);
            if (__builtin_expect(rc != MDS_OK, 0)) {
                j->err = rc;
                return;
            }
            out[i] = (uint8_t)f;
        }
    }
    j->err = MDS_OK;
}

static JSValue mds_bloom_add_many_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "BloomFilter.addMany: keys required");
    mds_sk_batch_job_t* a = (mds_sk_batch_job_t*)calloc(1, sizeof(*a));
    if (!a)
        return JS_ThrowOutOfMemory(ctx);
    a->mode = 0;
    if (mds_js_extract_keys(ctx, argv[0], &a->keys, "BloomFilter.addMany") < 0) {
        free(a);
        return JS_EXCEPTION;
    }
    return mds_js_submit_job(ctx, tv, mds_bloom_cid, 1,
        mds_bloom_batch_work, NULL, mds_sk_batch_cleanup, a, "BloomFilter.addMany");
}

static JSValue mds_bloom_has_many_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "BloomFilter.mayContainMany: keys required");
    mds_sk_batch_job_t* a = (mds_sk_batch_job_t*)calloc(1, sizeof(*a));
    if (!a)
        return JS_ThrowOutOfMemory(ctx);
    a->mode = 1;
    if (mds_js_extract_keys(ctx, argv[0], &a->keys, "BloomFilter.mayContainMany") < 0) {
        free(a);
        return JS_EXCEPTION;
    }
    if (a->keys.n > 0) {
        a->out_u8 = (uint8_t*)calloc(a->keys.n, 1u);
        if (!a->out_u8) {
            mds_key_batch_free(&a->keys);
            free(a);
            return JS_ThrowOutOfMemory(ctx);
        }
    }
    return mds_js_submit_job(ctx, tv, mds_bloom_cid, 0,
        mds_bloom_batch_work, mds_sk_finish_u8, mds_sk_batch_cleanup, a, "BloomFilter.mayContainMany");
}

static JSValue mds_bloom_merge_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "BloomFilter.merge: other required");
    return mds_sk_submit_merge(ctx, tv, argv[0], mds_bloom_cid, MDS_KIND_BLOOM, "BloomFilter.merge");
}

static JSValue mds_bloom_clear_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_SK_GET(obj, ctx, tv, mds_bloom_cid, 1, "BloomFilter.clear");
    if (!obj)
        return JS_EXCEPTION;
    int rc = mds_bloom_clear(obj->st);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "BloomFilter.clear");
    return JS_DupValue(ctx, tv);
}

static JSValue mds_bloom_prop(JSContext* ctx, JSValueConst tv, int magic)
{
    MDS_SK_GET(obj, ctx, tv, mds_bloom_cid, 0, "BloomFilter");
    if (!obj)
        return JS_EXCEPTION;
    const mds_bloom_smeta_t* sm = (const mds_bloom_smeta_t*)sk_store_smeta_const(obj->st);
    if (magic == 0)
        return JS_NewInt64(ctx, (int64_t)sm->bits);
    if (magic == 1)
        return JS_NewInt32(ctx, (int32_t)sm->hashes);
    if (magic == 2)
        return JS_NewInt64(ctx, (int64_t)sm->set_bits);
    return JS_NewBigUint64(ctx, sm->seed);
}

static JSValue mds_bloom_persist(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_bloom_cid, "BloomFilter.persist");
}
static JSValue mds_bloom_verify(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_bloom_cid, "BloomFilter.verify");
}
static JSValue mds_bloom_evict(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_bloom_cid, "BloomFilter.evictCold");
}
static JSValue mds_bloom_stats(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_bloom_cid, "BloomFilter.mmapStats");
}

static const JSCFunctionListEntry mds_bloom_proto[] = {
    JS_CGETSET_MAGIC_DEF("bits", mds_bloom_prop, NULL, 0),
    JS_CGETSET_MAGIC_DEF("hashes", mds_bloom_prop, NULL, 1),
    JS_CGETSET_MAGIC_DEF("setBits", mds_bloom_prop, NULL, 2),
    JS_CGETSET_MAGIC_DEF("seed", mds_bloom_prop, NULL, 3),
    JS_CFUNC_DEF("add", 1, mds_bloom_add_js),
    JS_CFUNC_DEF("mayContain", 1, mds_bloom_has_js),
    JS_CFUNC_DEF("addMany", 1, mds_bloom_add_many_js),
    JS_CFUNC_DEF("mayContainMany", 1, mds_bloom_has_many_js),
    JS_CFUNC_DEF("merge", 1, mds_bloom_merge_js),
    JS_CFUNC_DEF("clear", 0, mds_bloom_clear_js),
    JS_CFUNC_DEF("persist", 1, mds_bloom_persist),
    JS_CFUNC_DEF("verify", 0, mds_bloom_verify),
    JS_CFUNC_DEF("evictCold", 0, mds_bloom_evict),
    JS_CFUNC_DEF("mmapStats", 0, mds_bloom_stats),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "MmapBloomFilter", JS_PROP_CONFIGURABLE),
};
static const JSCFunctionListEntry mds_bloom_static[] = { JS_CFUNC_DEF("open", 1, mds_bloom_open) };
static JSClassDef mds_bloom_class = { "BloomFilter", .finalizer = dyn_res_finalizer };

// ==================== CountMinSketch ====================

static JSValue mds_cms_ctor(JSContext* ctx, JSValueConst nt, int argc, JSValueConst* argv)
{
    if (JS_IsUndefined(nt))
        return JS_ThrowTypeError(ctx, "CountMinSketch requires 'new'");
    if (argc != 1 || mds_js_is_plain_opts(ctx, argv[0]) <= 0)
        return JS_HasException(ctx) ? JS_EXCEPTION
                                    : JS_ThrowTypeError(ctx, "CountMinSketch: options object with width is required");
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    uint64_t seed = 0;
    if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "CountMinSketch") < 0)
        return JS_EXCEPTION;
    if (mds_js_parse_seed(ctx, argv[0], &seed, "CountMinSketch") < 0) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }
    JSValue wv = mds_js_get_own_prop(ctx, argv[0], "width");
    if (JS_IsException(wv)) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }
    double dw = 0.0;
    if (!JS_IsNumber(wv) || JS_ToFloat64(ctx, &dw, wv) < 0 || !isfinite(dw) || dw != floor(dw)
        || dw < 1.0 || dw > (double)(1u << 24)) {
        JS_FreeValue(ctx, wv);
        mds_js_release_opts(ctx, ph, pv);
        return JS_ThrowRangeError(ctx, "CountMinSketch: width must be an integer in [1, 2^24]");
    }
    JS_FreeValue(ctx, wv);
    uint32_t depth = 5u;
    JSValue dv = mds_js_get_own_prop(ctx, argv[0], "depth");
    if (JS_IsException(dv)) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }
    if (!JS_IsUndefined(dv)) {
        double dd = 0.0;
        if (!JS_IsNumber(dv) || JS_ToFloat64(ctx, &dd, dv) < 0 || !isfinite(dd) || dd != floor(dd)
            || dd < 1.0 || dd > 64.0) {
            JS_FreeValue(ctx, dv);
            mds_js_release_opts(ctx, ph, pv);
            return JS_ThrowRangeError(ctx, "CountMinSketch: depth must be an integer in [1, 64]");
        }
        depth = (uint32_t)dd;
    }
    JS_FreeValue(ctx, dv);
    if ((uint64_t)dw * depth > (1ull << 24)) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_ThrowRangeError(ctx, "CountMinSketch: width * depth exceeds 2^24");
    }

    sk_store_t* st = NULL;
    int rc = mds_sk_ops_create_st(MDS_KIND_CMS, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "CountMinSketch");
    rc = mds_cms_init(st, (uint32_t)dw, depth, seed);
    if (rc != MDS_OK) {
        (void)sk_store_close(st);
        return mds_js_throw(ctx, rc, "CountMinSketch");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)sk_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_sk_ops;
    obj->kind = MDS_KIND_CMS;
    return dyn_res_wrap(ctx, nt, mds_cms_cid, obj, mds_js_common_dispose);
}

static JSValue mds_cms_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_sk_open_common(ctx, argc, argv, MDS_KIND_CMS, mds_cms_cid, mds_cms_val_open, "CountMinSketch.open");
}

static JSValue mds_cms_add_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_SK_GET(obj, ctx, tv, mds_cms_cid, 1, "CountMinSketch.add");
    if (!obj)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "CountMinSketch.add: key required");
    uint64_t delta = 1u;
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        double dn = 0.0;
        if (!JS_IsNumber(argv[1]) || JS_ToFloat64(ctx, &dn, argv[1]) < 0
            || !isfinite(dn) || dn != floor(dn) || dn < 0.0 || dn > 9007199254740991.0)
            return JS_ThrowRangeError(ctx, "CountMinSketch.add: n must be a safe non-negative integer");
        delta = (uint64_t)dn;
    }
    size_t len = 0;
    const char* s = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!s)
        return JS_EXCEPTION;
    int rc = mds_cms_add(obj->st, (const uint8_t*)s, len, delta);
    JS_FreeCString(ctx, s);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "CountMinSketch.add");
    return JS_DupValue(ctx, tv);
}

static JSValue mds_cms_count_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_SK_GET(obj, ctx, tv, mds_cms_cid, 0, "CountMinSketch.count");
    if (!obj)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "CountMinSketch.count: key required");
    size_t len = 0;
    const char* s = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!s)
        return JS_EXCEPTION;
    uint64_t c = 0;
    int rc = mds_cms_count(obj->st, (const uint8_t*)s, len, &c);
    JS_FreeCString(ctx, s);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "CountMinSketch.count");
    return JS_NewFloat64(ctx, (double)c);
}

static void mds_cms_batch_work(mds_async_job_t* j)
{
    mds_sk_batch_job_t* a = (mds_sk_batch_job_t*)j->udata;
    sk_store_t* st = j->obj->st;
    const uint8_t* data = a->keys.data;
    const size_t* offs = a->keys.offs;
    const uint32_t* lens = a->keys.lens;
    size_t n = a->keys.n;
    if (a->mode == 0) {
        const double* counts = a->counts;
        if (counts) {
            for (size_t i = 0; i < n; i++) {
                int rc = mds_cms_add(st, data + offs[i], lens[i], (uint64_t)counts[i]);
                if (__builtin_expect(rc != MDS_OK, 0)) {
                    j->err = rc;
                    return;
                }
            }
        } else {
            for (size_t i = 0; i < n; i++) {
                int rc = mds_cms_add(st, data + offs[i], lens[i], 1u);
                if (__builtin_expect(rc != MDS_OK, 0)) {
                    j->err = rc;
                    return;
                }
            }
        }
    } else {
        double* out = a->out_f64;
        for (size_t i = 0; i < n; i++) {
            uint64_t c = 0;
            int rc = mds_cms_count(st, data + offs[i], lens[i], &c);
            if (__builtin_expect(rc != MDS_OK, 0)) {
                j->err = rc;
                return;
            }
            out[i] = (double)c;
        }
    }
    j->err = MDS_OK;
}

static JSValue mds_cms_add_many_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "CountMinSketch.addMany: keys required");
    mds_sk_batch_job_t* a = (mds_sk_batch_job_t*)calloc(1, sizeof(*a));
    if (!a)
        return JS_ThrowOutOfMemory(ctx);
    a->mode = 0;
    if (mds_js_extract_keys(ctx, argv[0], &a->keys, "CountMinSketch.addMany") < 0) {
        free(a);
        return JS_EXCEPTION;
    }
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        size_t cn = 0;
        if (mds_js_extract_f64_array(ctx, argv[1], &a->counts, &cn, "CountMinSketch.addMany") < 0) {
            mds_key_batch_free(&a->keys);
            free(a);
            return JS_EXCEPTION;
        }
        if (cn != a->keys.n) {
            free(a->counts);
            mds_key_batch_free(&a->keys);
            free(a);
            return JS_ThrowRangeError(ctx, "CountMinSketch.addMany: counts length mismatch");
        }
        for (size_t i = 0; i < cn; i++) {
            if (!isfinite(a->counts[i]) || a->counts[i] != floor(a->counts[i])
                || a->counts[i] < 0.0 || a->counts[i] > 9007199254740991.0) {
                free(a->counts);
                mds_key_batch_free(&a->keys);
                free(a);
                return JS_ThrowRangeError(ctx, "CountMinSketch.addMany: counts must be safe non-negative integers");
            }
        }
    }
    return mds_js_submit_job(ctx, tv, mds_cms_cid, 1,
        mds_cms_batch_work, NULL, mds_sk_batch_cleanup, a, "CountMinSketch.addMany");
}

static JSValue mds_cms_count_many_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "CountMinSketch.countMany: keys required");
    mds_sk_batch_job_t* a = (mds_sk_batch_job_t*)calloc(1, sizeof(*a));
    if (!a)
        return JS_ThrowOutOfMemory(ctx);
    a->mode = 1;
    if (mds_js_extract_keys(ctx, argv[0], &a->keys, "CountMinSketch.countMany") < 0) {
        free(a);
        return JS_EXCEPTION;
    }
    if (a->keys.n > 0) {
        a->out_f64 = (double*)calloc(a->keys.n, sizeof(double));
        if (!a->out_f64) {
            mds_key_batch_free(&a->keys);
            free(a);
            return JS_ThrowOutOfMemory(ctx);
        }
    }
    return mds_js_submit_job(ctx, tv, mds_cms_cid, 0,
        mds_cms_batch_work, mds_sk_finish_f64, mds_sk_batch_cleanup, a, "CountMinSketch.countMany");
}

static JSValue mds_cms_merge_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "CountMinSketch.merge: other required");
    return mds_sk_submit_merge(ctx, tv, argv[0], mds_cms_cid, MDS_KIND_CMS, "CountMinSketch.merge");
}

static JSValue mds_cms_clear_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_SK_GET(obj, ctx, tv, mds_cms_cid, 1, "CountMinSketch.clear");
    if (!obj)
        return JS_EXCEPTION;
    int rc = mds_cms_clear(obj->st);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "CountMinSketch.clear");
    return JS_DupValue(ctx, tv);
}

static JSValue mds_cms_prop(JSContext* ctx, JSValueConst tv, int magic)
{
    MDS_SK_GET(obj, ctx, tv, mds_cms_cid, 0, "CountMinSketch");
    if (!obj)
        return JS_EXCEPTION;
    const mds_cms_smeta_t* sm = (const mds_cms_smeta_t*)sk_store_smeta_const(obj->st);
    if (magic == 0)
        return JS_NewInt32(ctx, (int32_t)sm->width);
    if (magic == 1)
        return JS_NewInt32(ctx, (int32_t)sm->depth);
    if (magic == 2)
        return JS_NewFloat64(ctx, (double)sm->total_count);
    return JS_NewBigUint64(ctx, sm->seed);
}

static JSValue mds_cms_persist(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_cms_cid, "CountMinSketch.persist");
}
static JSValue mds_cms_verify(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_cms_cid, "CountMinSketch.verify");
}
static JSValue mds_cms_evict(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_cms_cid, "CountMinSketch.evictCold");
}
static JSValue mds_cms_stats(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_cms_cid, "CountMinSketch.mmapStats");
}

static const JSCFunctionListEntry mds_cms_proto[] = {
    JS_CGETSET_MAGIC_DEF("width", mds_cms_prop, NULL, 0),
    JS_CGETSET_MAGIC_DEF("depth", mds_cms_prop, NULL, 1),
    JS_CGETSET_MAGIC_DEF("totalCount", mds_cms_prop, NULL, 2),
    JS_CGETSET_MAGIC_DEF("seed", mds_cms_prop, NULL, 3),
    JS_CFUNC_DEF("add", 2, mds_cms_add_js),
    JS_CFUNC_DEF("count", 1, mds_cms_count_js),
    JS_CFUNC_DEF("addMany", 2, mds_cms_add_many_js),
    JS_CFUNC_DEF("countMany", 1, mds_cms_count_many_js),
    JS_CFUNC_DEF("merge", 1, mds_cms_merge_js),
    JS_CFUNC_DEF("clear", 0, mds_cms_clear_js),
    JS_CFUNC_DEF("persist", 1, mds_cms_persist),
    JS_CFUNC_DEF("verify", 0, mds_cms_verify),
    JS_CFUNC_DEF("evictCold", 0, mds_cms_evict),
    JS_CFUNC_DEF("mmapStats", 0, mds_cms_stats),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "MmapCountMinSketch", JS_PROP_CONFIGURABLE),
};
static const JSCFunctionListEntry mds_cms_static[] = { JS_CFUNC_DEF("open", 1, mds_cms_open) };
static JSClassDef mds_cms_class = { "CountMinSketch", .finalizer = dyn_res_finalizer };

// ==================== HyperLogLog ====================

static JSValue mds_hll_ctor(JSContext* ctx, JSValueConst nt, int argc, JSValueConst* argv)
{
    if (JS_IsUndefined(nt))
        return JS_ThrowTypeError(ctx, "HyperLogLog requires 'new'");
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "HyperLogLog: expected a single options object");
    uint32_t prec = 14u;
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    uint64_t seed = 0;
    if (argc == 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        if (mds_js_is_plain_opts(ctx, argv[0]) <= 0)
            return JS_HasException(ctx) ? JS_EXCEPTION
                                        : JS_ThrowTypeError(ctx, "HyperLogLog: options must be a plain object");
        if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "HyperLogLog") < 0)
            return JS_EXCEPTION;
        if (mds_js_parse_seed(ctx, argv[0], &seed, "HyperLogLog") < 0) {
            mds_js_release_opts(ctx, ph, pv);
            return JS_EXCEPTION;
        }
        JSValue prv = mds_js_get_own_prop(ctx, argv[0], "precision");
        if (JS_IsException(prv)) {
            mds_js_release_opts(ctx, ph, pv);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(prv)) {
            double dp = 0.0;
            if (!JS_IsNumber(prv) || JS_ToFloat64(ctx, &dp, prv) < 0 || !isfinite(dp) || dp != floor(dp)
                || dp < 4.0 || dp > 18.0) {
                JS_FreeValue(ctx, prv);
                mds_js_release_opts(ctx, ph, pv);
                return JS_ThrowRangeError(ctx, "HyperLogLog: precision must be an integer in [4, 18]");
            }
            prec = (uint32_t)dp;
        }
        JS_FreeValue(ctx, prv);
    } else {
        memset(&opts, 0, sizeof(opts));
        seed = mds_sketch_random_seed();
    }

    sk_store_t* st = NULL;
    int rc = mds_sk_ops_create_st(MDS_KIND_HLL, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "HyperLogLog");
    rc = mds_hll_init(st, prec, seed);
    if (rc != MDS_OK) {
        (void)sk_store_close(st);
        return mds_js_throw(ctx, rc, "HyperLogLog");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)sk_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_sk_ops;
    obj->kind = MDS_KIND_HLL;
    return dyn_res_wrap(ctx, nt, mds_hll_cid, obj, mds_js_common_dispose);
}

static JSValue mds_hll_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_sk_open_common(ctx, argc, argv, MDS_KIND_HLL, mds_hll_cid, mds_hll_val_open, "HyperLogLog.open");
}

static JSValue mds_hll_add_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_SK_GET(obj, ctx, tv, mds_hll_cid, 1, "HyperLogLog.add");
    if (!obj)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "HyperLogLog.add: key required");
    size_t len = 0;
    const char* s = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!s)
        return JS_EXCEPTION;
    int rc = mds_hll_add(obj->st, (const uint8_t*)s, len);
    JS_FreeCString(ctx, s);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "HyperLogLog.add");
    return JS_DupValue(ctx, tv);
}

static void mds_hll_batch_work(mds_async_job_t* j)
{
    mds_sk_batch_job_t* a = (mds_sk_batch_job_t*)j->udata;
    for (size_t i = 0; i < a->keys.n; i++) {
        int rc = mds_hll_add(j->obj->st, a->keys.data + a->keys.offs[i], a->keys.lens[i]);
        if (rc != MDS_OK) {
            j->err = rc;
            return;
        }
    }
    j->err = MDS_OK;
}

static JSValue mds_hll_add_many_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "HyperLogLog.addMany: keys required");
    mds_sk_batch_job_t* a = (mds_sk_batch_job_t*)calloc(1, sizeof(*a));
    if (!a)
        return JS_ThrowOutOfMemory(ctx);
    if (mds_js_extract_keys(ctx, argv[0], &a->keys, "HyperLogLog.addMany") < 0) {
        free(a);
        return JS_EXCEPTION;
    }
    return mds_js_submit_job(ctx, tv, mds_hll_cid, 1,
        mds_hll_batch_work, NULL, mds_sk_batch_cleanup, a, "HyperLogLog.addMany");
}

static JSValue mds_hll_count_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_SK_GET(obj, ctx, tv, mds_hll_cid, 0, "HyperLogLog.count");
    if (!obj)
        return JS_EXCEPTION;
    return JS_NewFloat64(ctx, mds_hll_count(obj->st));
}

static JSValue mds_hll_merge_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "HyperLogLog.merge: other required");
    return mds_sk_submit_merge(ctx, tv, argv[0], mds_hll_cid, MDS_KIND_HLL, "HyperLogLog.merge");
}

static JSValue mds_hll_clear_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_SK_GET(obj, ctx, tv, mds_hll_cid, 1, "HyperLogLog.clear");
    if (!obj)
        return JS_EXCEPTION;
    int rc = mds_hll_clear(obj->st);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "HyperLogLog.clear");
    return JS_DupValue(ctx, tv);
}

static JSValue mds_hll_prop(JSContext* ctx, JSValueConst tv, int magic)
{
    MDS_SK_GET(obj, ctx, tv, mds_hll_cid, 0, "HyperLogLog");
    if (!obj)
        return JS_EXCEPTION;
    const mds_hll_smeta_t* sm = (const mds_hll_smeta_t*)sk_store_smeta_const(obj->st);
    if (magic == 0)
        return JS_NewInt32(ctx, (int32_t)sm->precision);
    if (magic == 1)
        return JS_NewInt32(ctx, (int32_t)sm->num_regs);
    return JS_NewBigUint64(ctx, sm->seed);
}

static JSValue mds_hll_persist(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_hll_cid, "HyperLogLog.persist");
}
static JSValue mds_hll_verify(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_hll_cid, "HyperLogLog.verify");
}
static JSValue mds_hll_evict(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_hll_cid, "HyperLogLog.evictCold");
}
static JSValue mds_hll_stats(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_hll_cid, "HyperLogLog.mmapStats");
}

static const JSCFunctionListEntry mds_hll_proto[] = {
    JS_CGETSET_MAGIC_DEF("precision", mds_hll_prop, NULL, 0),
    JS_CGETSET_MAGIC_DEF("registers", mds_hll_prop, NULL, 1),
    JS_CGETSET_MAGIC_DEF("seed", mds_hll_prop, NULL, 2),
    JS_CFUNC_DEF("add", 1, mds_hll_add_js),
    JS_CFUNC_DEF("addMany", 1, mds_hll_add_many_js),
    JS_CFUNC_DEF("count", 0, mds_hll_count_js),
    JS_CFUNC_DEF("merge", 1, mds_hll_merge_js),
    JS_CFUNC_DEF("clear", 0, mds_hll_clear_js),
    JS_CFUNC_DEF("persist", 1, mds_hll_persist),
    JS_CFUNC_DEF("verify", 0, mds_hll_verify),
    JS_CFUNC_DEF("evictCold", 0, mds_hll_evict),
    JS_CFUNC_DEF("mmapStats", 0, mds_hll_stats),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "MmapHyperLogLog", JS_PROP_CONFIGURABLE),
};
static const JSCFunctionListEntry mds_hll_static[] = { JS_CFUNC_DEF("open", 1, mds_hll_open) };
static JSClassDef mds_hll_class = { "HyperLogLog", .finalizer = dyn_res_finalizer };

// ==================== CuckooFilter ====================

static JSValue mds_cuckoo_ctor(JSContext* ctx, JSValueConst nt, int argc, JSValueConst* argv)
{
    if (JS_IsUndefined(nt))
        return JS_ThrowTypeError(ctx, "CuckooFilter requires 'new'");
    if (argc != 1 || mds_js_is_plain_opts(ctx, argv[0]) <= 0)
        return JS_HasException(ctx) ? JS_EXCEPTION
                                    : JS_ThrowTypeError(ctx, "CuckooFilter: options object with capacity is required");
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    uint64_t seed = 0;
    if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "CuckooFilter") < 0)
        return JS_EXCEPTION;
    if (mds_js_parse_seed(ctx, argv[0], &seed, "CuckooFilter") < 0) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }
    JSValue cv = mds_js_get_own_prop(ctx, argv[0], "capacity");
    if (JS_IsException(cv)) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }
    double dcap = 0.0;
    if (!JS_IsNumber(cv) || JS_ToFloat64(ctx, &dcap, cv) < 0 || !isfinite(dcap) || dcap != floor(dcap)
        || dcap < 1.0 || dcap > (double)(1ull << 26)) {
        JS_FreeValue(ctx, cv);
        mds_js_release_opts(ctx, ph, pv);
        return JS_ThrowRangeError(ctx, "CuckooFilter: capacity must be an integer in [1, 2^26]");
    }
    JS_FreeValue(ctx, cv);

    sk_store_t* st = NULL;
    int rc = mds_sk_ops_create_st(MDS_KIND_CUCKOO, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "CuckooFilter");
    rc = mds_cuckoo_init(st, (uint64_t)dcap, seed);
    if (rc != MDS_OK) {
        (void)sk_store_close(st);
        return mds_js_throw(ctx, rc, "CuckooFilter");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)sk_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_sk_ops;
    obj->kind = MDS_KIND_CUCKOO;
    return dyn_res_wrap(ctx, nt, mds_cuckoo_cid, obj, mds_js_common_dispose);
}

static JSValue mds_cuckoo_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_sk_open_common(ctx, argc, argv, MDS_KIND_CUCKOO, mds_cuckoo_cid, mds_cuckoo_val_open, "CuckooFilter.open");
}

static JSValue mds_cuckoo_add_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_SK_GET(obj, ctx, tv, mds_cuckoo_cid, 1, "CuckooFilter.add");
    if (!obj)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "CuckooFilter.add: key required");
    size_t len = 0;
    const char* s = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!s)
        return JS_EXCEPTION;
    int ok = 0;
    int rc = mds_cuckoo_add(obj->st, (const uint8_t*)s, len, &ok);
    JS_FreeCString(ctx, s);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "CuckooFilter.add");
    return ok ? JS_TRUE : JS_FALSE;
}

static JSValue mds_cuckoo_has_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_SK_GET(obj, ctx, tv, mds_cuckoo_cid, 0, "CuckooFilter.mayContain");
    if (!obj)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "CuckooFilter.mayContain: key required");
    size_t len = 0;
    const char* s = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!s)
        return JS_EXCEPTION;
    int ok = 0;
    int rc = mds_cuckoo_may_contain(obj->st, (const uint8_t*)s, len, &ok);
    JS_FreeCString(ctx, s);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "CuckooFilter.mayContain");
    return ok ? JS_TRUE : JS_FALSE;
}

static JSValue mds_cuckoo_del_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_SK_GET(obj, ctx, tv, mds_cuckoo_cid, 1, "CuckooFilter.delete");
    if (!obj)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "CuckooFilter.delete: key required");
    size_t len = 0;
    const char* s = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!s)
        return JS_EXCEPTION;
    int ok = 0;
    int rc = mds_cuckoo_delete(obj->st, (const uint8_t*)s, len, &ok);
    JS_FreeCString(ctx, s);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "CuckooFilter.delete");
    return ok ? JS_TRUE : JS_FALSE;
}

static void mds_cuckoo_batch_work(mds_async_job_t* j)
{
    mds_sk_batch_job_t* a = (mds_sk_batch_job_t*)j->udata;
    sk_store_t* st = j->obj->st;
    const uint8_t* data = a->keys.data;
    const size_t* offs = a->keys.offs;
    const uint32_t* lens = a->keys.lens;
    size_t n = a->keys.n;
    uint64_t cnt = 0;
    if (a->mode == 0) {
        for (size_t i = 0; i < n; i++) {
            int ok = 0;
            int rc = mds_cuckoo_add(st, data + offs[i], lens[i], &ok);
            if (__builtin_expect(rc != MDS_OK, 0)) {
                j->err = rc;
                return;
            }
            if (!ok)
                break;
            cnt++;
        }
    } else if (a->mode == 1) {
        uint8_t* out = a->out_u8;
        for (size_t i = 0; i < n; i++) {
            int ok = 0;
            int rc = mds_cuckoo_may_contain(st, data + offs[i], lens[i], &ok);
            if (__builtin_expect(rc != MDS_OK, 0)) {
                j->err = rc;
                return;
            }
            out[i] = (uint8_t)ok;
        }
    } else {
        for (size_t i = 0; i < n; i++) {
            int ok = 0;
            int rc = mds_cuckoo_delete(st, data + offs[i], lens[i], &ok);
            if (__builtin_expect(rc != MDS_OK, 0)) {
                j->err = rc;
                return;
            }
            if (ok)
                cnt++;
        }
    }
    a->out_num = cnt;
    j->err = MDS_OK;
}

static JSValue mds_cuckoo_many_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    const char* who = (magic == 0) ? "CuckooFilter.addMany"
        : ((magic == 1) ? "CuckooFilter.mayContainMany" : "CuckooFilter.deleteMany");
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "%s: keys required", who);
    mds_sk_batch_job_t* a = (mds_sk_batch_job_t*)calloc(1, sizeof(*a));
    if (!a)
        return JS_ThrowOutOfMemory(ctx);
    a->mode = magic;
    if (mds_js_extract_keys(ctx, argv[0], &a->keys, who) < 0) {
        free(a);
        return JS_EXCEPTION;
    }
    if (magic == 1 && a->keys.n > 0) {
        a->out_u8 = (uint8_t*)calloc(a->keys.n, 1u);
        if (!a->out_u8) {
            mds_key_batch_free(&a->keys);
            free(a);
            return JS_ThrowOutOfMemory(ctx);
        }
    }
    return mds_js_submit_job(ctx, tv, mds_cuckoo_cid, magic != 1,
        mds_cuckoo_batch_work, (magic == 1) ? mds_sk_finish_u8 : mds_sk_finish_num,
        mds_sk_batch_cleanup, a, who);
}

static JSValue mds_cuckoo_clear_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_SK_GET(obj, ctx, tv, mds_cuckoo_cid, 1, "CuckooFilter.clear");
    if (!obj)
        return JS_EXCEPTION;
    int rc = mds_cuckoo_clear(obj->st);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "CuckooFilter.clear");
    return JS_DupValue(ctx, tv);
}

static JSValue mds_cuckoo_prop(JSContext* ctx, JSValueConst tv, int magic)
{
    MDS_SK_GET(obj, ctx, tv, mds_cuckoo_cid, 0, "CuckooFilter");
    if (!obj)
        return JS_EXCEPTION;
    const mds_cuckoo_smeta_t* sm = (const mds_cuckoo_smeta_t*)sk_store_smeta_const(obj->st);
    if (magic == 0)
        return JS_NewInt64(ctx, (int64_t)sm->size);
    if (magic == 1)
        return JS_NewInt64(ctx, (int64_t)sm->capacity);
    if (magic == 2)
        return JS_NewFloat64(ctx, sm->capacity ? ((double)sm->size / (double)sm->capacity) : 0.0);
    return JS_NewBigUint64(ctx, sm->seed);
}

static JSValue mds_cuckoo_persist(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_cuckoo_cid, "CuckooFilter.persist");
}
static JSValue mds_cuckoo_verify(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_cuckoo_cid, "CuckooFilter.verify");
}
static JSValue mds_cuckoo_evict(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_cuckoo_cid, "CuckooFilter.evictCold");
}
static JSValue mds_cuckoo_stats(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_cuckoo_cid, "CuckooFilter.mmapStats");
}

static const JSCFunctionListEntry mds_cuckoo_proto[] = {
    JS_CGETSET_MAGIC_DEF("size", mds_cuckoo_prop, NULL, 0),
    JS_CGETSET_MAGIC_DEF("capacity", mds_cuckoo_prop, NULL, 1),
    JS_CGETSET_MAGIC_DEF("loadFactor", mds_cuckoo_prop, NULL, 2),
    JS_CGETSET_MAGIC_DEF("seed", mds_cuckoo_prop, NULL, 3),
    JS_CFUNC_DEF("add", 1, mds_cuckoo_add_js),
    JS_CFUNC_DEF("mayContain", 1, mds_cuckoo_has_js),
    JS_CFUNC_DEF("delete", 1, mds_cuckoo_del_js),
    JS_CFUNC_MAGIC_DEF("addMany", 1, mds_cuckoo_many_js, 0),
    JS_CFUNC_MAGIC_DEF("mayContainMany", 1, mds_cuckoo_many_js, 1),
    JS_CFUNC_MAGIC_DEF("deleteMany", 1, mds_cuckoo_many_js, 2),
    JS_CFUNC_DEF("clear", 0, mds_cuckoo_clear_js),
    JS_CFUNC_DEF("persist", 1, mds_cuckoo_persist),
    JS_CFUNC_DEF("verify", 0, mds_cuckoo_verify),
    JS_CFUNC_DEF("evictCold", 0, mds_cuckoo_evict),
    JS_CFUNC_DEF("mmapStats", 0, mds_cuckoo_stats),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "MmapCuckooFilter", JS_PROP_CONFIGURABLE),
};
static const JSCFunctionListEntry mds_cuckoo_static[] = { JS_CFUNC_DEF("open", 1, mds_cuckoo_open) };
static JSClassDef mds_cuckoo_class = { "CuckooFilter", .finalizer = dyn_res_finalizer };

int mds_sketch_register(JSContext* ctx, JSModuleDef* m)
{
    if (dyn_register_class_static(ctx, m, &mds_bloom_cid, &mds_bloom_class,
            mds_bloom_proto, countof(mds_bloom_proto), mds_bloom_static, countof(mds_bloom_static),
            mds_bloom_ctor, "BloomFilter") < 0)
        return -1;
    if (dyn_register_class_static(ctx, m, &mds_cms_cid, &mds_cms_class,
            mds_cms_proto, countof(mds_cms_proto), mds_cms_static, countof(mds_cms_static),
            mds_cms_ctor, "CountMinSketch") < 0)
        return -1;
    if (dyn_register_class_static(ctx, m, &mds_hll_cid, &mds_hll_class,
            mds_hll_proto, countof(mds_hll_proto), mds_hll_static, countof(mds_hll_static),
            mds_hll_ctor, "HyperLogLog") < 0)
        return -1;
    if (dyn_register_class_static(ctx, m, &mds_cuckoo_cid, &mds_cuckoo_class,
            mds_cuckoo_proto, countof(mds_cuckoo_proto), mds_cuckoo_static, countof(mds_cuckoo_static),
            mds_cuckoo_ctor, "CuckooFilter") < 0)
        return -1;
    return 0;
}

#endif
