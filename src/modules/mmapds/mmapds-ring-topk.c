#include "mmapds-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

#include "core/mmapds/mds-ring-topk.h"

MDS_DEFINE_VAL_STORE_OPS(mds_ch_ops, rtk, mds_ch_compact(s));
MDS_DEFINE_VAL_STORE_OPS(mds_tk_ops, rtk, mds_topk_compact(s));
static int mds_ch_val_open(void* st) { return mds_ch_validate_open((rtk_store_t*)st); }
static int mds_tk_val_open(void* st) { return mds_topk_validate_open((rtk_store_t*)st); }

#include <math.h>
#include <stdlib.h>

static JSClassID mds_ch_cid;
static JSClassID mds_tk_cid;

static inline void rtk_store_val_unpin(rtk_store_t* st, uint64_t epoch)
{
    rtk_store_val_unpin_only(st, epoch);
    if (rtk_store_val_has_retired(st))
        rtk_store_val_sweep(st, 0);
}

// =========================================================================
// ConsistentHash
// =========================================================================

static JSValue mds_ch_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "ConsistentHash: expected a single options object");
    uint32_t replicas = 160u;
    uint64_t seed = 0u;
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc >= 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        if (JS_IsFunction(ctx, argv[0]))
            return JS_ThrowTypeError(ctx, "ConsistentHash: options must be an object");
        if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "ConsistentHash") < 0)
            return JS_EXCEPTION;
        JSValue rv = mds_js_get_own_prop(ctx, argv[0], "replicas");
        if (JS_IsException(rv)) {
            mds_js_release_opts(ctx, ph, pv);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(rv)) {
            double d = 0.0;
            if (!JS_IsNumber(rv) || JS_ToFloat64(ctx, &d, rv) < 0 || !isfinite(d) || d != floor(d)
                || d < 1.0 || d > 1000.0) {
                JS_FreeValue(ctx, rv);
                mds_js_release_opts(ctx, ph, pv);
                return JS_ThrowRangeError(ctx, "ConsistentHash: replicas must be an integer in 1..1000");
            }
            replicas = (uint32_t)d;
        }
        JS_FreeValue(ctx, rv);

        JSAtom seed_atom = JS_NewAtom(ctx, "seed");
        if (seed_atom == JS_ATOM_NULL) {
            mds_js_release_opts(ctx, ph, pv);
            return JS_EXCEPTION;
        }
        int has_seed = JS_GetOwnProperty(ctx, NULL, argv[0], seed_atom);
        JS_FreeAtom(ctx, seed_atom);
        if (has_seed < 0) {
            mds_js_release_opts(ctx, ph, pv);
            return JS_EXCEPTION;
        }
        if (has_seed > 0) {
            if (mds_js_parse_seed(ctx, argv[0], &seed, "ConsistentHash") < 0) {
                mds_js_release_opts(ctx, ph, pv);
                return JS_EXCEPTION;
            }
        }
    } else {
        memset(&opts, 0, sizeof(opts));
    }

    rtk_store_t* st = NULL;
    int rc = mds_ch_ops_create_st(MDS_KIND_CONSISTENTHASH, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "ConsistentHash");
    rc = mds_ch_init(st, replicas, seed);
    if (rc != MDS_OK) {
        (void)rtk_store_close(st);
        return mds_js_throw(ctx, rc, "ConsistentHash");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)rtk_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_ch_ops;
    obj->kind = MDS_KIND_CONSISTENTHASH;
    return dyn_res_wrap(ctx, new_target, mds_ch_cid, obj, mds_js_common_dispose);
}

static JSValue mds_ch_open_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_CONSISTENTHASH, mds_ch_cid, &mds_ch_ops, mds_ch_ops_open_st, mds_ch_val_open, "ConsistentHash.open");
}

static JSValue mds_ch_jump_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "ConsistentHash.jump: key and buckets required");
    size_t kl = 0u;
    const char* ks = JS_ToCStringLen(ctx, &kl, argv[0]);
    if (!ks)
        return JS_EXCEPTION;
    double b = 0.0;
    if (!JS_IsNumber(argv[1]) || JS_ToFloat64(ctx, &b, argv[1]) < 0 || !isfinite(b) || b != floor(b)
        || b < 1.0 || b > 2147483647.0) {
        JS_FreeCString(ctx, ks);
        return JS_ThrowRangeError(ctx, "ConsistentHash.jump: buckets must be an integer >= 1");
    }
    uint32_t res = mds_chash_jump((const uint8_t*)ks, kl, (uint32_t)b);
    JS_FreeCString(ctx, ks);
    return JS_NewUint32(ctx, res);
}

static JSValue mds_ch_add_node_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ch_cid, 1, "ConsistentHash.addNode");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "ConsistentHash.addNode: name required");
    size_t nl = 0u;
    const char* ns = JS_ToCStringLen(ctx, &nl, argv[0]);
    if (!ns)
        return JS_EXCEPTION;
    uint32_t weight = 1u;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        double w = 0.0;
        if (!JS_IsNumber(argv[1]) || JS_ToFloat64(ctx, &w, argv[1]) < 0 || !isfinite(w) || w != floor(w)
            || w < 1.0 || w > 1000.0) {
            JS_FreeCString(ctx, ns);
            return JS_ThrowRangeError(ctx, "ConsistentHash.addNode: weight must be in 1..1000");
        }
        weight = (uint32_t)w;
    }
    int rc = mds_ch_add_node(o->st, ns, nl, weight);
    JS_FreeCString(ctx, ns);
    return rc == MDS_OK ? JS_DupValue(ctx, tv) : mds_js_throw(ctx, rc, "ConsistentHash.addNode");
}

static JSValue mds_ch_rem_node_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ch_cid, 1, "ConsistentHash.removeNode");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "ConsistentHash.removeNode: name required");
    size_t nl = 0u;
    const char* ns = JS_ToCStringLen(ctx, &nl, argv[0]);
    if (!ns)
        return JS_EXCEPTION;
    int rem = 0;
    int rc = mds_ch_remove_node(o->st, ns, nl, &rem);
    JS_FreeCString(ctx, ns);
    return rc == MDS_OK ? JS_NewBool(ctx, rem) : mds_js_throw(ctx, rc, "ConsistentHash.removeNode");
}

static JSValue mds_ch_has_node_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ch_cid, 0, "ConsistentHash.hasNode");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "ConsistentHash.hasNode: name required");
    size_t nl = 0u;
    const char* ns = JS_ToCStringLen(ctx, &nl, argv[0]);
    if (!ns)
        return JS_EXCEPTION;
    int has = 0;
    int rc = mds_ch_has_node(o->st, ns, nl, &has);
    JS_FreeCString(ctx, ns);
    return rc == MDS_OK ? JS_NewBool(ctx, has) : mds_js_throw(ctx, rc, "ConsistentHash.hasNode");
}

static JSValue mds_ch_get_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ch_cid, 0, "ConsistentHash.get");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "ConsistentHash.get: key required");
    size_t kl = 0u;
    const char* ks = JS_ToCStringLen(ctx, &kl, argv[0]);
    if (!ks)
        return JS_EXCEPTION;
    uint32_t idx = 0u;
    int found = 0;
    int rc = mds_ch_get(o->st, (const uint8_t*)ks, kl, &idx, &found);
    JS_FreeCString(ctx, ks);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "ConsistentHash.get");
    if (!found)
        return JS_UNDEFINED;
    rtk_dval_t nv = rtk_dval_undef();
    rc = mds_ch_node_info(o->st, idx, &nv, NULL);
    return rc == MDS_OK ? mds_ch_ops_dval_to_js(ctx, o->st, nv) : mds_js_throw(ctx, rc, "ConsistentHash.get");
}

static JSValue mds_ch_get_n_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ch_cid, 0, "ConsistentHash.getN");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "ConsistentHash.getN: key and n required");
    size_t kl = 0u;
    const char* ks = JS_ToCStringLen(ctx, &kl, argv[0]);
    if (!ks)
        return JS_EXCEPTION;
    double dn = 0.0;
    if (!JS_IsNumber(argv[1]) || JS_ToFloat64(ctx, &dn, argv[1]) < 0
        || isnan(dn) || dn < 0.0 || (isfinite(dn) && dn != floor(dn))) {
        JS_FreeCString(ctx, ks);
        return JS_ThrowRangeError(ctx, "ConsistentHash.getN: n must be a non-negative integer");
    }
    if (dn == 0.0) {
        JS_FreeCString(ctx, ks);
        return JS_NewArray(ctx);
    }
    const mds_ch_smeta_t* sm = (const mds_ch_smeta_t*)rtk_store_smeta_const(o->st);
    uint32_t cap = (dn < (double)sm->node_count) ? (uint32_t)dn : sm->node_count;
    if (cap == 0u) {
        JS_FreeCString(ctx, ks);
        return JS_NewArray(ctx);
    }
    uint32_t* idxs = (uint32_t*)malloc((size_t)cap * sizeof(uint32_t));
    if (!idxs) {
        JS_FreeCString(ctx, ks);
        return JS_ThrowOutOfMemory(ctx);
    }
    uint32_t cnt = 0u;
    int rc = mds_ch_get_n(o->st, (const uint8_t*)ks, kl, cap, idxs, &cnt);
    JS_FreeCString(ctx, ks);
    if (rc != MDS_OK) {
        free(idxs);
        return mds_js_throw(ctx, rc, "ConsistentHash.getN");
    }
    if (cnt > cap)
        cnt = cap;
    uint64_t pin = rtk_store_val_pin(o->st);
    if (pin == 0u) {
        free(idxs);
        return JS_ThrowOutOfMemory(ctx);
    }
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) {
        rtk_store_val_unpin(o->st, pin);
        free(idxs);
        return JS_EXCEPTION;
    }
    for (uint32_t i = 0u; i < cnt; i++) {
        rtk_dval_t nv = rtk_dval_undef();
        rc = mds_ch_node_info(o->st, idxs[i], &nv, NULL);
        if (rc != MDS_OK) {
            rtk_store_val_unpin(o->st, pin);
            free(idxs);
            JS_FreeValue(ctx, arr);
            return mds_js_throw(ctx, rc, "ConsistentHash.getN");
        }
        JSValue s = mds_ch_ops_dval_to_js(ctx, o->st, nv);
        if (JS_IsException(s) || JS_DefinePropertyValueUint32(ctx, arr, i, s, JS_PROP_C_W_E) < 0) {
            rtk_store_val_unpin(o->st, pin);
            free(idxs);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    rtk_store_val_unpin(o->st, pin);
    free(idxs);
    return arr;
}

typedef struct {
    mds_key_batch_t keys;
    uint32_t* out;
} mds_ch_many_t;

static void mds_ch_many_work(mds_async_job_t* job)
{
    mds_ch_many_t* u = (mds_ch_many_t*)job->udata;
    job->err = mds_ch_get_many(job->obj->st, u->keys.data, u->keys.offs, u->keys.lens, u->keys.n, u->out);
}

static JSValue mds_ch_many_finish(JSContext* ctx, mds_async_job_t* job)
{
    mds_ch_many_t* u = (mds_ch_many_t*)job->udata;
    uint32_t* p = u->out;
    u->out = NULL;
    return mds_js_take_ta(ctx, p, u->keys.n * sizeof(uint32_t), "Uint32Array");
}

static void mds_ch_many_free(mds_async_job_t* job)
{
    mds_ch_many_t* u = (mds_ch_many_t*)job->udata;
    if (u) {
        mds_key_batch_free(&u->keys);
        free(u->out);
        free(u);
    }
}

static JSValue mds_ch_get_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "ConsistentHash.getMany: keys required");
    mds_ch_many_t* u = (mds_ch_many_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    if (mds_js_extract_keys(ctx, argv[0], &u->keys, "ConsistentHash.getMany") < 0) {
        free(u);
        return JS_EXCEPTION;
    }
    u->out = u->keys.n ? (uint32_t*)malloc(u->keys.n * sizeof(uint32_t)) : NULL;
    if (u->keys.n && !u->out) {
        mds_key_batch_free(&u->keys);
        free(u);
        return JS_ThrowOutOfMemory(ctx);
    }
    return mds_js_submit_job(ctx, tv, mds_ch_cid, 0, mds_ch_many_work, mds_ch_many_finish,
        mds_ch_many_free, u, "ConsistentHash.getMany");
}

static JSValue mds_ch_nodes_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_ch_cid, 0, "ConsistentHash.nodes");
    if (!o)
        return JS_EXCEPTION;
    const mds_ch_smeta_t* sm = (const mds_ch_smeta_t*)rtk_store_smeta_const(o->st);
    uint64_t pin = rtk_store_val_pin(o->st);
    if (pin == 0u)
        return JS_ThrowOutOfMemory(ctx);
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) {
        rtk_store_val_unpin(o->st, pin);
        return JS_EXCEPTION;
    }
    for (uint32_t i = 0u; i < sm->node_count; i++) {
        rtk_dval_t nv = rtk_dval_undef();
        int rc = mds_ch_node_info(o->st, i, &nv, NULL);
        if (rc != MDS_OK) {
            rtk_store_val_unpin(o->st, pin);
            JS_FreeValue(ctx, arr);
            return mds_js_throw(ctx, rc, "ConsistentHash.nodes");
        }
        JSValue s = mds_ch_ops_dval_to_js(ctx, o->st, nv);
        if (JS_IsException(s) || JS_DefinePropertyValueUint32(ctx, arr, i, s, JS_PROP_C_W_E) < 0) {
            rtk_store_val_unpin(o->st, pin);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    rtk_store_val_unpin(o->st, pin);
    return arr;
}

static JSValue mds_ch_entries_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_ch_cid, 0, "ConsistentHash.entries");
    if (!o)
        return JS_EXCEPTION;
    const mds_ch_smeta_t* sm = (const mds_ch_smeta_t*)rtk_store_smeta_const(o->st);
    uint64_t pin = rtk_store_val_pin(o->st);
    if (pin == 0u)
        return JS_ThrowOutOfMemory(ctx);
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) {
        rtk_store_val_unpin(o->st, pin);
        return JS_EXCEPTION;
    }
    for (uint32_t i = 0u; i < sm->node_count; i++) {
        rtk_dval_t nv = rtk_dval_undef();
        uint32_t w = 0u;
        int rc = mds_ch_node_info(o->st, i, &nv, &w);
        if (rc != MDS_OK) {
            rtk_store_val_unpin(o->st, pin);
            JS_FreeValue(ctx, arr);
            return mds_js_throw(ctx, rc, "ConsistentHash.entries");
        }
        JSValue pair = JS_NewArray(ctx);
        JSValue s = mds_ch_ops_dval_to_js(ctx, o->st, nv);
        if (JS_IsException(pair) || JS_IsException(s)) {
            JS_FreeValue(ctx, pair);
            JS_FreeValue(ctx, s);
            rtk_store_val_unpin(o->st, pin);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, pair, 0, s, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, pair);
            rtk_store_val_unpin(o->st, pin);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, pair, 1, JS_NewUint32(ctx, w), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, pair);
            rtk_store_val_unpin(o->st, pin);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, arr, i, pair, JS_PROP_C_W_E) < 0) {
            rtk_store_val_unpin(o->st, pin);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    rtk_store_val_unpin(o->st, pin);
    return arr;
}

static JSValue mds_ch_clear_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_ch_cid, 1, "ConsistentHash.clear");
    if (!o)
        return JS_EXCEPTION;
    int rc = mds_ch_clear(o->st);
    return rc == MDS_OK ? JS_UNDEFINED : mds_js_throw(ctx, rc, "ConsistentHash.clear");
}

static JSValue mds_ch_prop(JSContext* ctx, JSValueConst tv, int magic)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ch_cid, 0, "ConsistentHash");
    if (!o)
        return JS_EXCEPTION;
    const mds_ch_smeta_t* sm = (const mds_ch_smeta_t*)rtk_store_smeta_const(o->st);
    if (magic == 0)
        return JS_NewUint32(ctx, sm->node_count);
    if (magic == 1)
        return JS_NewUint32(ctx, sm->replicas);
    return JS_NewUint32(ctx, sm->point_count);
}

static JSValue mds_ch_persist_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_ch_cid, "ConsistentHash.persist");
}
static JSValue mds_ch_verify_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_ch_cid, "ConsistentHash.verify");
}
static JSValue mds_ch_evict_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_ch_cid, "ConsistentHash.evictCold");
}
static JSValue mds_ch_compact_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_ch_cid, "ConsistentHash.compact");
}
static JSValue mds_ch_stats_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_ch_cid, "ConsistentHash.stats");
}

static const JSCFunctionListEntry mds_ch_proto[] = {
    JS_CFUNC_DEF("addNode", 2, mds_ch_add_node_fn),
    JS_CFUNC_DEF("removeNode", 1, mds_ch_rem_node_fn),
    JS_CFUNC_DEF("hasNode", 1, mds_ch_has_node_fn),
    JS_CFUNC_DEF("get", 1, mds_ch_get_fn),
    JS_CFUNC_DEF("getN", 2, mds_ch_get_n_fn),
    JS_CFUNC_DEF("getMany", 1, mds_ch_get_many_fn),
    JS_CFUNC_DEF("nodes", 0, mds_ch_nodes_fn),
    JS_CFUNC_DEF("entries", 0, mds_ch_entries_fn),
    JS_CFUNC_DEF("clear", 0, mds_ch_clear_fn),
    JS_CFUNC_DEF("persist", 1, mds_ch_persist_fn),
    JS_CFUNC_DEF("verify", 0, mds_ch_verify_fn),
    JS_CFUNC_DEF("evictCold", 0, mds_ch_evict_fn),
    JS_CFUNC_DEF("compact", 0, mds_ch_compact_fn),
    JS_CFUNC_DEF("stats", 0, mds_ch_stats_fn),
    JS_CGETSET_MAGIC_DEF("size", mds_ch_prop, NULL, 0),
    JS_CGETSET_MAGIC_DEF("replicas", mds_ch_prop, NULL, 1),
    JS_CGETSET_MAGIC_DEF("points", mds_ch_prop, NULL, 2),
};

static const JSCFunctionListEntry mds_ch_static[] = {
    JS_CFUNC_DEF("open", 1, mds_ch_open_fn),
    JS_CFUNC_DEF("jump", 2, mds_ch_jump_fn),
};

// =========================================================================
// TopK
// =========================================================================

static JSValue mds_tk_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc != 1)
        return JS_ThrowTypeError(ctx, "TopK: options object with k is required");
    int plain = mds_js_is_plain_opts(ctx, argv[0]);
    if (plain < 0)
        return JS_EXCEPTION;
    if (!plain)
        return JS_ThrowTypeError(ctx, "TopK: options object with k is required");
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "TopK") < 0)
        return JS_EXCEPTION;
    JSValue kv = mds_js_get_own_prop(ctx, argv[0], "k");
    if (JS_IsException(kv)) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }
    double kd = 0.0;
    if (!JS_IsNumber(kv) || JS_ToFloat64(ctx, &kd, kv) < 0 || !isfinite(kd) || kd != floor(kd)
        || kd < 1.0 || kd > (double)MDS_TOPK_MAX_K) {
        JS_FreeValue(ctx, kv);
        mds_js_release_opts(ctx, ph, pv);
        return JS_ThrowRangeError(ctx, "TopK: k must be an integer in 1..1048576");
    }
    JS_FreeValue(ctx, kv);
    rtk_store_t* st = NULL;
    int rc = mds_ch_ops_create_st(MDS_KIND_TOPK, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "TopK");
    rc = mds_topk_init(st, (uint32_t)kd);
    if (rc != MDS_OK) {
        (void)rtk_store_close(st);
        return mds_js_throw(ctx, rc, "TopK");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)rtk_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_tk_ops;
    obj->kind = MDS_KIND_TOPK;
    return dyn_res_wrap(ctx, new_target, mds_tk_cid, obj, mds_js_common_dispose);
}

static JSValue mds_tk_open_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_TOPK, mds_tk_cid, &mds_tk_ops, mds_tk_ops_open_st, mds_tk_val_open, "TopK.open");
}

static JSValue mds_tk_add_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_tk_cid, 1, "TopK.add");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "TopK.add: key required");
    size_t kl = 0u;
    const char* ks = JS_ToCStringLen(ctx, &kl, argv[0]);
    if (!ks)
        return JS_EXCEPTION;
    uint64_t n = 1u;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        double d = 0.0;
        if (!JS_IsNumber(argv[1]) || JS_ToFloat64(ctx, &d, argv[1]) < 0
            || !isfinite(d) || d < 1.0 || d != floor(d) || d > 9007199254740991.0) {
            JS_FreeCString(ctx, ks);
            return JS_ThrowRangeError(ctx, "TopK.add: n must be a safe positive integer");
        }
        n = (uint64_t)d;
    }
    int ev = 0;
    char* evk = NULL;
    size_t evl = 0u;
    int rc = mds_topk_add(o->st, ks, kl, n, &ev, &evk, &evl);
    JS_FreeCString(ctx, ks);
    if (rc != MDS_OK) {
        free(evk);
        return mds_js_throw(ctx, rc, "TopK.add");
    }
    if (!ev) {
        free(evk);
        return JS_UNDEFINED;
    }
    JSValue s = JS_NewStringLenWtf8(ctx, evk ? evk : "", evl);
    free(evk);
    return s;
}

typedef struct {
    mds_key_batch_t keys;
    uint64_t* counts;
} mds_tk_addm_t;

static void mds_tk_addm_work(mds_async_job_t* job)
{
    mds_tk_addm_t* u = (mds_tk_addm_t*)job->udata;
    job->err = mds_topk_add_many(job->obj->st, u->keys.data, u->keys.offs, u->keys.lens, u->counts, u->keys.n);
}

static JSValue mds_tk_addm_finish(JSContext* ctx, mds_async_job_t* job)
{
    (void)ctx;
    (void)job;
    return JS_UNDEFINED;
}

static void mds_tk_addm_free(mds_async_job_t* job)
{
    mds_tk_addm_t* u = (mds_tk_addm_t*)job->udata;
    if (u) {
        mds_key_batch_free(&u->keys);
        free(u->counts);
        free(u);
    }
}

static JSValue mds_tk_add_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "TopK.addMany: keys required");
    mds_tk_addm_t* u = (mds_tk_addm_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    if (mds_js_extract_keys(ctx, argv[0], &u->keys, "TopK.addMany") < 0) {
        free(u);
        return JS_EXCEPTION;
    }
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        double* df = NULL;
        size_t dn = 0u;
        if (mds_js_extract_f64_array(ctx, argv[1], &df, &dn, "TopK.addMany") < 0) {
            mds_key_batch_free(&u->keys);
            free(u);
            return JS_EXCEPTION;
        }
        if (dn != u->keys.n) {
            free(df);
            mds_key_batch_free(&u->keys);
            free(u);
            return JS_ThrowRangeError(ctx, "TopK.addMany: counts length must match keys length");
        }
        u->counts = dn ? (uint64_t*)malloc(dn * sizeof(uint64_t)) : NULL;
        if (dn && !u->counts) {
            free(df);
            mds_key_batch_free(&u->keys);
            free(u);
            return JS_ThrowOutOfMemory(ctx);
        }
        for (size_t i = 0; i < dn; i++) {
            if (!isfinite(df[i]) || df[i] < 1.0 || df[i] != floor(df[i]) || df[i] > 9007199254740991.0) {
                free(df);
                free(u->counts);
                mds_key_batch_free(&u->keys);
                free(u);
                return JS_ThrowRangeError(ctx, "TopK.addMany: counts must be safe positive integers");
            }
            u->counts[i] = (uint64_t)df[i];
        }
        free(df);
    }
    return mds_js_submit_job(ctx, tv, mds_tk_cid, 1, mds_tk_addm_work, mds_tk_addm_finish,
        mds_tk_addm_free, u, "TopK.addMany");
}

static JSValue mds_tk_count_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_tk_cid, 0, "TopK.count");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "TopK.count: key required");
    size_t kl = 0u;
    const char* ks = JS_ToCStringLen(ctx, &kl, argv[0]);
    if (!ks)
        return JS_EXCEPTION;
    int found = 0;
    uint64_t cnt = 0u;
    int rc = mds_topk_query(o->st, ks, kl, &found, &cnt, NULL);
    JS_FreeCString(ctx, ks);
    return rc == MDS_OK ? JS_NewFloat64(ctx, found ? (double)cnt : 0.0) : mds_js_throw(ctx, rc, "TopK.count");
}

static JSValue mds_tk_has_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_tk_cid, 0, "TopK.has");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "TopK.has: key required");
    size_t kl = 0u;
    const char* ks = JS_ToCStringLen(ctx, &kl, argv[0]);
    if (!ks)
        return JS_EXCEPTION;
    int found = 0;
    int rc = mds_topk_query(o->st, ks, kl, &found, NULL, NULL);
    JS_FreeCString(ctx, ks);
    return rc == MDS_OK ? JS_NewBool(ctx, found) : mds_js_throw(ctx, rc, "TopK.has");
}

static JSValue mds_tk_err_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_tk_cid, 0, "TopK.error");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "TopK.error: key required");
    size_t kl = 0u;
    const char* ks = JS_ToCStringLen(ctx, &kl, argv[0]);
    if (!ks)
        return JS_EXCEPTION;
    int found = 0;
    uint64_t err = 0u;
    int rc = mds_topk_query(o->st, ks, kl, &found, NULL, &err);
    JS_FreeCString(ctx, ks);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "TopK.error");
    return found ? JS_NewFloat64(ctx, (double)err) : JS_UNDEFINED;
}

typedef struct {
    mds_key_batch_t keys;
    double* counts;
    uint8_t* has;
    int is_has;
    int pad0;
} mds_tk_qm_t;

static void mds_tk_qm_work(mds_async_job_t* job)
{
    mds_tk_qm_t* u = (mds_tk_qm_t*)job->udata;
    job->err = mds_topk_query_many(job->obj->st, u->keys.data, u->keys.offs, u->keys.lens,
        u->keys.n, u->counts, u->has);
}

static JSValue mds_tk_qm_finish(JSContext* ctx, mds_async_job_t* job)
{
    mds_tk_qm_t* u = (mds_tk_qm_t*)job->udata;
    if (u->is_has) {
        uint8_t* p = u->has;
        u->has = NULL;
        return mds_js_take_ta(ctx, p, u->keys.n, "Uint8Array");
    }
    double* p = u->counts;
    u->counts = NULL;
    return mds_js_take_ta(ctx, p, u->keys.n * sizeof(double), "Float64Array");
}

static void mds_tk_qm_free(mds_async_job_t* job)
{
    mds_tk_qm_t* u = (mds_tk_qm_t*)job->udata;
    if (u) {
        mds_key_batch_free(&u->keys);
        free(u->counts);
        free(u->has);
        free(u);
    }
}

static JSValue mds_tk_qm_impl(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int is_has, const char* who)
{
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "%s: keys required", who);
    mds_tk_qm_t* u = (mds_tk_qm_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->is_has = is_has;
    if (mds_js_extract_keys(ctx, argv[0], &u->keys, who) < 0) {
        free(u);
        return JS_EXCEPTION;
    }
    if (is_has)
        u->has = u->keys.n ? (uint8_t*)malloc(u->keys.n) : NULL;
    else
        u->counts = u->keys.n ? (double*)malloc(u->keys.n * sizeof(double)) : NULL;
    if (u->keys.n && !u->has && !u->counts) {
        mds_key_batch_free(&u->keys);
        free(u);
        return JS_ThrowOutOfMemory(ctx);
    }
    return mds_js_submit_job(ctx, tv, mds_tk_cid, 0, mds_tk_qm_work, mds_tk_qm_finish, mds_tk_qm_free, u, who);
}

static JSValue mds_tk_count_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_tk_qm_impl(ctx, tv, argc, argv, 0, "TopK.countMany");
}

static JSValue mds_tk_has_many_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_tk_qm_impl(ctx, tv, argc, argv, 1, "TopK.hasMany");
}

static JSValue mds_tk_list_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_tk_cid, 0, "TopK.list");
    if (!o)
        return JS_EXCEPTION;
    mds_topk_item_t* items = NULL;
    size_t n = 0u;
    int rc = mds_topk_list(o->st, &items, &n);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "TopK.list");
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) {
        free(items);
        return JS_EXCEPTION;
    }
    for (size_t i = 0; i < n; i++) {
        JSValue tup = JS_NewArray(ctx);
        JSValue ks = mds_ch_ops_dval_to_js(ctx, o->st, items[i].key);
        if (JS_IsException(tup) || JS_IsException(ks)) {
            JS_FreeValue(ctx, tup);
            JS_FreeValue(ctx, ks);
            JS_FreeValue(ctx, arr);
            free(items);
            return JS_EXCEPTION;
        }
        JS_DefinePropertyValueUint32(ctx, tup, 0, ks, JS_PROP_C_W_E);
        JS_DefinePropertyValueUint32(ctx, tup, 1, JS_NewFloat64(ctx, (double)items[i].count), JS_PROP_C_W_E);
        JS_DefinePropertyValueUint32(ctx, tup, 2, JS_NewFloat64(ctx, (double)items[i].error), JS_PROP_C_W_E);
        JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, tup, JS_PROP_C_W_E);
    }
    free(items);
    return arr;
}

static JSValue mds_tk_merge_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(dst, ctx, tv, mds_tk_cid, 1, "TopK.merge");
    if (!dst)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "TopK.merge: other TopK required");
    MDS_GET_OBJ(src, ctx, argv[0], mds_tk_cid, 0, "TopK.merge");
    if (!src)
        return JS_EXCEPTION;
    if (dst->st == src->st)
        return JS_ThrowTypeError(ctx, "TopK.merge: cannot merge TopK with itself");
    const mds_topk_smeta_t* dsm = (const mds_topk_smeta_t*)rtk_store_smeta_const(dst->st);
    const mds_topk_smeta_t* ssm = (const mds_topk_smeta_t*)rtk_store_smeta_const(src->st);
    if (dsm->k != ssm->k)
        return JS_ThrowTypeError(ctx, "TopK.merge: mismatched k (%u vs %u)", dsm->k, ssm->k);
    int rc = mds_topk_merge(dst->st, src->st);
    return rc == MDS_OK ? JS_DupValue(ctx, tv) : mds_js_throw(ctx, rc, "TopK.merge");
}

static JSValue mds_tk_clear_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_tk_cid, 1, "TopK.clear");
    if (!o)
        return JS_EXCEPTION;
    int rc = mds_topk_clear(o->st);
    return rc == MDS_OK ? JS_DupValue(ctx, tv) : mds_js_throw(ctx, rc, "TopK.clear");
}

static JSValue mds_tk_prop(JSContext* ctx, JSValueConst tv, int magic)
{
    MDS_GET_OBJ(o, ctx, tv, mds_tk_cid, 0, "TopK");
    if (!o)
        return JS_EXCEPTION;
    const mds_topk_smeta_t* sm = (const mds_topk_smeta_t*)rtk_store_smeta_const(o->st);
    if (magic == 0)
        return JS_NewUint32(ctx, sm->k);
    if (magic == 1)
        return JS_NewUint32(ctx, sm->size);
    return JS_NewFloat64(ctx, (double)sm->total);
}

static JSValue mds_tk_persist_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_tk_cid, "TopK.persist");
}
static JSValue mds_tk_verify_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_tk_cid, "TopK.verify");
}
static JSValue mds_tk_evict_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_tk_cid, "TopK.evictCold");
}
static JSValue mds_tk_compact_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_tk_cid, "TopK.compact");
}
static JSValue mds_tk_stats_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_tk_cid, "TopK.stats");
}

static const JSCFunctionListEntry mds_tk_proto[] = {
    JS_CFUNC_DEF("add", 2, mds_tk_add_fn),
    JS_CFUNC_DEF("addMany", 2, mds_tk_add_many_fn),
    JS_CFUNC_DEF("count", 1, mds_tk_count_fn),
    JS_CFUNC_DEF("countMany", 1, mds_tk_count_many_fn),
    JS_CFUNC_DEF("has", 1, mds_tk_has_fn),
    JS_CFUNC_DEF("hasMany", 1, mds_tk_has_many_fn),
    JS_CFUNC_DEF("error", 1, mds_tk_err_fn),
    JS_CFUNC_DEF("list", 0, mds_tk_list_fn),
    JS_CFUNC_DEF("merge", 1, mds_tk_merge_fn),
    JS_CFUNC_DEF("clear", 0, mds_tk_clear_fn),
    JS_CFUNC_DEF("persist", 1, mds_tk_persist_fn),
    JS_CFUNC_DEF("verify", 0, mds_tk_verify_fn),
    JS_CFUNC_DEF("evictCold", 0, mds_tk_evict_fn),
    JS_CFUNC_DEF("compact", 0, mds_tk_compact_fn),
    JS_CFUNC_DEF("stats", 0, mds_tk_stats_fn),
    JS_CGETSET_MAGIC_DEF("k", mds_tk_prop, NULL, 0),
    JS_CGETSET_MAGIC_DEF("size", mds_tk_prop, NULL, 1),
    JS_CGETSET_MAGIC_DEF("total", mds_tk_prop, NULL, 2),
};

static const JSCFunctionListEntry mds_tk_static[] = {
    JS_CFUNC_DEF("open", 1, mds_tk_open_fn),
};

static JSClassDef mds_ch_cls = { "ConsistentHash", .finalizer = dyn_res_finalizer };
static JSClassDef mds_tk_cls = { "TopK", .finalizer = dyn_res_finalizer };

int mds_ring_topk_register(JSContext* ctx, JSModuleDef* m)
{
    if (dyn_register_class_static(ctx, m, &mds_ch_cid, &mds_ch_cls,
            mds_ch_proto, countof(mds_ch_proto), mds_ch_static, countof(mds_ch_static),
            mds_ch_ctor, "ConsistentHash") < 0)
        return -1;
    if (dyn_register_class_static(ctx, m, &mds_tk_cid, &mds_tk_cls,
            mds_tk_proto, countof(mds_tk_proto), mds_tk_static, countof(mds_tk_static),
            mds_tk_ctor, "TopK") < 0)
        return -1;
    return 0;
}

#endif
