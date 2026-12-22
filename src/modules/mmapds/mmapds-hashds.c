#include "mmapds-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

#include <math.h>
#include <stdlib.h>
#include <time.h>

static JSClassID mds_lru_cid;
static JSClassID mds_mset_cid;
static JSClassID mds_mmap_cid;
static JSClassID mds_bmap_cid;
static JSClassID mds_tbl_cid;

static uint64_t mds_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)(ts.tv_nsec / 1000000L);
}

// =========================================================================
// LRU
// =========================================================================

static JSValue mds_lru_key_to_js(JSContext* ctx, mds_store_t* st, dval_t dv)
{
    if (dval_tag(dv) == (uint8_t)MDS_VAL_BYTES_REF) {
        uint8_t* buf = NULL;
        size_t len = 0u;
        int rc = dval_read_payload(st, dv, &buf, &len);
        if (rc != MDS_OK)
            return mds_js_throw(ctx, rc, "LRU");
        if (len != 9u) {
            free(buf);
            return JS_ThrowInternalError(ctx, "LRU: corrupt BigInt key");
        }
        JSValue res;
        if (buf[0] == 0u) {
            int64_t s = 0;
            memcpy(&s, buf + 1u, 8u);
            res = JS_NewBigInt64(ctx, s);
        } else {
            uint64_t u = 0u;
            memcpy(&u, buf + 1u, 8u);
            res = JS_NewBigUint64(ctx, u);
        }
        free(buf);
        return res;
    }
    return mds_dval_to_js(ctx, st, dv);
}

static JSValue mds_lru_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "LRU: capacity is required");
    double cap_d = 0.0;
    if (!JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &cap_d, argv[0]) < 0 || !isfinite(cap_d)
        || cap_d != floor(cap_d) || cap_d < 1.0 || cap_d > 16777216.0)
        return JS_ThrowRangeError(ctx, "LRU: capacity must be an integer in 1..16777216");
    uint32_t cap = (uint32_t)cap_d;
    uint64_t ttl_ms = 0u;
    uint64_t max_size = 0u;
    uint32_t flags = 0u;

    mds_opts_t opts;
    const char* path_hold = NULL;
    JSValue path_val = JS_UNDEFINED;
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        if (mds_js_parse_opts(ctx, argv[1], NULL, &opts, &path_hold, &path_val, "LRU") < 0)
            return JS_EXCEPTION;
        JSValue tv = JS_GetPropertyStr(ctx, argv[1], "ttlMs");
        if (JS_IsException(tv)) {
            mds_js_release_opts(ctx, path_hold, path_val);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(tv)) {
            double d = 0.0;
            if (!JS_IsNumber(tv) || JS_ToFloat64(ctx, &d, tv) < 0
                || !isfinite(d) || d < 1.0 || d > 9007199254740991.0) {
                JS_FreeValue(ctx, tv);
                mds_js_release_opts(ctx, path_hold, path_val);
                return JS_ThrowRangeError(ctx, "LRU: ttlMs must be in [1, 2^53-1]");
            }
            ttl_ms = (uint64_t)d;
        }
        JS_FreeValue(ctx, tv);

        JSValue mv = JS_GetPropertyStr(ctx, argv[1], "maxSize");
        if (JS_IsException(mv)) {
            mds_js_release_opts(ctx, path_hold, path_val);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(mv)) {
            double d = 0.0;
            if (!JS_IsNumber(mv) || JS_ToFloat64(ctx, &d, mv) < 0
                || !isfinite(d) || d < 0.0 || d != floor(d) || d > 9007199254740991.0) {
                JS_FreeValue(ctx, mv);
                mds_js_release_opts(ctx, path_hold, path_val);
                return JS_ThrowRangeError(ctx, "LRU: maxSize must be an integer in [0, 2^53-1]");
            }
            max_size = (uint64_t)d;
        }
        JS_FreeValue(ctx, mv);

        JSValue sv = JS_GetPropertyStr(ctx, argv[1], "allowStale");
        if (JS_IsException(sv)) {
            mds_js_release_opts(ctx, path_hold, path_val);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(sv) && JS_ToBool(ctx, sv) > 0)
            flags |= MDS_LRU_FLAG_ALLOW_STALE;
        JS_FreeValue(ctx, sv);

        JSValue uv = JS_GetPropertyStr(ctx, argv[1], "updateAgeOnGet");
        if (JS_IsException(uv)) {
            mds_js_release_opts(ctx, path_hold, path_val);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(uv) && JS_ToBool(ctx, uv) > 0)
            flags |= MDS_LRU_FLAG_UPDATE_AGE;
        JS_FreeValue(ctx, uv);
    } else {
        memset(&opts, 0, sizeof(opts));
    }

    mds_store_t* st = NULL;
    int rc = mds_store_create(MDS_KIND_LRU, &opts, &st);
    mds_js_release_opts(ctx, path_hold, path_val);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "LRU");
    rc = mds_lru_init(st, cap, ttl_ms, max_size, flags);
    if (rc != MDS_OK) {
        (void)mds_store_close(st);
        return mds_js_throw(ctx, rc, "LRU");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)mds_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->kind = MDS_KIND_LRU;
    return dyn_res_wrap(ctx, new_target, mds_lru_cid, obj, mds_js_common_dispose);
}

static JSValue mds_lru_open_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_LRU, mds_lru_cid, "LRU.open");
}

typedef struct {
    mds_lru_key_t k;
    uint8_t big_buf[9];
    const char* cstr;
} mds_lru_lkey_hold_t;

static int mds_lru_key_borrow(JSContext* ctx, JSValueConst v, mds_lru_lkey_hold_t* h, const char* who)
{
    memset(h, 0, sizeof(*h));
    if (JS_IsNumber(v)) {
        double d = 0.0;
        if (JS_ToFloat64(ctx, &d, v) < 0)
            return -1;
        if (d == 0.0)
            d = 0.0;
        h->k.kind = (uint8_t)MDS_VAL_F64;
        h->k.num_dv = dval_f64(d);
        return 0;
    }
    if (JS_IsBigInt(ctx, v)) {
        int64_t s = 0;
        if (JS_ToBigInt64(ctx, &s, v) < 0)
            return -1;
        JSValue back_s = JS_NewBigInt64(ctx, s);
        if (JS_IsException(back_s))
            return -1;
        int is_s = JS_StrictEq(ctx, back_s, v);
        JS_FreeValue(ctx, back_s);
        if (is_s) {
            h->big_buf[0] = 0u;
            memcpy(h->big_buf + 1u, &s, 8u);
        } else {
            uint64_t u = (uint64_t)s;
            JSValue back_u = JS_NewBigUint64(ctx, u);
            if (JS_IsException(back_u))
                return -1;
            int is_u = JS_StrictEq(ctx, back_u, v);
            JS_FreeValue(ctx, back_u);
            if (!is_u) {
                JS_ThrowRangeError(ctx, "%s: BigInt key out of int64/uint64 range", who);
                return -1;
            }
            h->big_buf[0] = 1u;
            memcpy(h->big_buf + 1u, &u, 8u);
        }
        h->k.kind = (uint8_t)MDS_VAL_BYTES_REF;
        h->k.raw = h->big_buf;
        h->k.len = 9u;
        return 0;
    }
    size_t len = 0u;
    const char* s = JS_ToCStringLen(ctx, &len, v);
    if (!s)
        return -1;
    h->cstr = s;
    h->k.kind = (uint8_t)MDS_VAL_STR_REF;
    h->k.raw = (const uint8_t*)s;
    h->k.len = len;
    return 0;
}

static void mds_lru_key_unborrow(JSContext* ctx, mds_lru_lkey_hold_t* h)
{
    if (h->cstr) {
        JS_FreeCString(ctx, h->cstr);
        h->cstr = NULL;
    }
}

static JSValue mds_lru_get_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_lru_cid, 1, "LRU.get");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "LRU.get: key required");
    mds_lru_lkey_hold_t kh;
    if (mds_lru_key_borrow(ctx, argv[0], &kh, "LRU.get") < 0)
        return JS_EXCEPTION;
    dval_t val = dval_undef();
    int found = 0;
    int release_val = 0;
    int rc = mds_lru_get(o->st, &kh.k, mds_now_ms(), 1, &val, &found, &release_val);
    mds_lru_key_unborrow(ctx, &kh);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "LRU.get");
    if (!found)
        return JS_UNDEFINED;
    JSValue res = mds_dval_to_js(ctx, o->st, val);
    if (release_val && dval_is_ref(val))
        dval_release(o->st, val);
    return res;
}

static JSValue mds_lru_peek_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_lru_cid, 0, "LRU.peek");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "LRU.peek: key required");
    mds_lru_lkey_hold_t kh;
    if (mds_lru_key_borrow(ctx, argv[0], &kh, "LRU.peek") < 0)
        return JS_EXCEPTION;
    dval_t val = dval_undef();
    int found = 0;
    int rc = mds_lru_get(o->st, &kh.k, mds_now_ms(), 0, &val, &found, NULL);
    mds_lru_key_unborrow(ctx, &kh);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "LRU.peek");
    return found ? mds_dval_to_js(ctx, o->st, val) : JS_UNDEFINED;
}

static JSValue mds_lru_put_impl(JSContext* ctx, JSValueConst tv, JSValueConst kv, JSValueConst vv,
    int has_ttl, uint64_t ttl_ms, uint32_t entry_size, const char* who)
{
    MDS_GET_OBJ(o, ctx, tv, mds_lru_cid, 1, who);
    if (!o)
        return JS_EXCEPTION;
    // Borrow key without allocating blobs first so re-entrant clear() in value getters cannot dangle key blobs
    mds_lru_lkey_hold_t kh;
    if (mds_lru_key_borrow(ctx, kv, &kh, who) < 0)
        return JS_EXCEPTION;
    dval_t val = dval_undef();
    if (mds_js_to_dval(ctx, o->st, mds_lru_blob_part_ptr(o->st), vv, &val) < 0) {
        mds_lru_key_unborrow(ctx, &kh);
        return JS_EXCEPTION;
    }
    dval_t key = dval_undef();
    int krc = MDS_OK;
    if (kh.k.kind == (uint8_t)MDS_VAL_F64)
        key = kh.k.num_dv;
    else if (kh.k.kind == (uint8_t)MDS_VAL_BYTES_REF)
        krc = dval_make_bytes(o->st, mds_lru_blob_part_ptr(o->st), kh.k.raw, kh.k.len, &key);
    else
        krc = dval_make_str(o->st, mds_lru_blob_part_ptr(o->st), (const char*)kh.k.raw, kh.k.len, &key);
    mds_lru_key_unborrow(ctx, &kh);
    if (krc != MDS_OK) {
        if (dval_is_ref(val))
            dval_release(o->st, val);
        return mds_js_throw(ctx, krc, who);
    }
    int rc = mds_lru_put(o->st, key, val, mds_now_ms(), has_ttl, ttl_ms, entry_size, NULL, NULL);
    if (rc != MDS_OK) {
        if (dval_is_ref(key))
            dval_release(o->st, key);
        if (dval_is_ref(val))
            dval_release(o->st, val);
        return mds_js_throw(ctx, rc, who);
    }
    return JS_DupValue(ctx, tv);
}

static JSValue mds_lru_put_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "LRU.put: key and value required");
    return mds_lru_put_impl(ctx, tv, argv[0], argv[1], 0, 0u, 0u, "LRU.put");
}

static JSValue mds_lru_set_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "LRU.set: key and value required");
    int has_ttl = 0;
    uint64_t ttl_ms = 0u;
    uint32_t esz = 0u;
    if (argc >= 3 && !JS_IsUndefined(argv[2]) && !JS_IsNull(argv[2])) {
        if (!JS_IsObject(argv[2]))
            return JS_ThrowTypeError(ctx, "LRU.set: options must be an object");
        JSValue tv0 = JS_GetPropertyStr(ctx, argv[2], "ttl");
        if (JS_IsException(tv0))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(tv0)) {
            double d = 0.0;
            if (!JS_IsNumber(tv0) || JS_ToFloat64(ctx, &d, tv0) < 0
                || !isfinite(d) || d < 0.0 || (d > 0.0 && d < 1.0) || d > 9007199254740991.0) {
                JS_FreeValue(ctx, tv0);
                return JS_ThrowRangeError(ctx, "LRU.set: ttl must be 0 or in [1, 2^53-1]");
            }
            has_ttl = 1;
            ttl_ms = (uint64_t)d;
        }
        JS_FreeValue(ctx, tv0);
        JSValue sv0 = JS_GetPropertyStr(ctx, argv[2], "size");
        if (JS_IsException(sv0))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(sv0)) {
            double d = 0.0;
            if (!JS_IsNumber(sv0) || JS_ToFloat64(ctx, &d, sv0) < 0
                || !isfinite(d) || d < 0.0 || d != floor(d) || d > (double)UINT32_MAX) {
                JS_FreeValue(ctx, sv0);
                return JS_ThrowRangeError(ctx, "LRU.set: invalid size");
            }
            esz = (uint32_t)d;
        }
        JS_FreeValue(ctx, sv0);
    }
    return mds_lru_put_impl(ctx, tv, argv[0], argv[1], has_ttl, ttl_ms, esz, "LRU.set");
}

static JSValue mds_lru_set_ttl_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    if (argc < 3)
        return JS_ThrowTypeError(ctx, "LRU.setWithTTL: key, value, ms required");
    double d = 0.0;
    if (!JS_IsNumber(argv[2]) || JS_ToFloat64(ctx, &d, argv[2]) < 0
        || !isfinite(d) || d < 1.0 || d > 9007199254740991.0)
        return JS_ThrowRangeError(ctx, "LRU.setWithTTL: ms must be in [1, 2^53-1]");
    return mds_lru_put_impl(ctx, tv, argv[0], argv[1], 1, (uint64_t)d, 0u, "LRU.setWithTTL");
}

static JSValue mds_lru_has_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_lru_cid, 0, "LRU.has");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "LRU.has: key required");
    mds_lru_lkey_hold_t kh;
    if (mds_lru_key_borrow(ctx, argv[0], &kh, "LRU.has") < 0)
        return JS_EXCEPTION;
    int has = 0;
    int rc = mds_lru_has(o->st, &kh.k, mds_now_ms(), &has);
    mds_lru_key_unborrow(ctx, &kh);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "LRU.has");
    return JS_NewBool(ctx, has);
}

static JSValue mds_lru_del_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_lru_cid, 1, "LRU.delete");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "LRU.delete: key required");
    mds_lru_lkey_hold_t kh;
    if (mds_lru_key_borrow(ctx, argv[0], &kh, "LRU.delete") < 0)
        return JS_EXCEPTION;
    int ex = 0;
    int rc = mds_lru_del(o->st, &kh.k, &ex);
    mds_lru_key_unborrow(ctx, &kh);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "LRU.delete");
    return JS_NewBool(ctx, ex);
}

static JSValue mds_lru_rem_ttl_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_lru_cid, 0, "LRU.getRemainingTTL");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "LRU.getRemainingTTL: key required");
    mds_lru_lkey_hold_t kh;
    if (mds_lru_key_borrow(ctx, argv[0], &kh, "LRU.getRemainingTTL") < 0)
        return JS_EXCEPTION;
    int found = 0, inf = 0;
    uint64_t ms = 0u;
    int rc = mds_lru_rem_ttl(o->st, &kh.k, mds_now_ms(), &found, &inf, &ms);
    mds_lru_key_unborrow(ctx, &kh);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "LRU.getRemainingTTL");
    if (!found)
        return JS_NewInt32(ctx, 0);
    if (inf)
        return JS_NewFloat64(ctx, (double)INFINITY);
    return JS_NewFloat64(ctx, (double)ms);
}

static JSValue mds_lru_purge_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_lru_cid, 1, "LRU.purgeExpired");
    if (!o)
        return JS_EXCEPTION;
    uint32_t rem = 0u;
    int rc = mds_lru_purge_expired(o->st, mds_now_ms(), &rem);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "LRU.purgeExpired");
    return JS_NewUint32(ctx, rem);
}

static JSValue mds_lru_clear_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_lru_cid, 1, "LRU.clear");
    if (!o)
        return JS_EXCEPTION;
    int rc = mds_lru_clear(o->st);
    return rc == MDS_OK ? JS_UNDEFINED : mds_js_throw(ctx, rc, "LRU.clear");
}

static JSValue mds_lru_entries_impl(JSContext* ctx, JSValueConst tv, int reverse, int mode, const char* who)
{
    MDS_GET_OBJ(o, ctx, tv, mds_lru_cid, 0, who);
    if (!o)
        return JS_EXCEPTION;
    mds_lru_kv_t* items = NULL;
    size_t n = 0u;
    int rc = mds_lru_entries(o->st, mds_now_ms(), reverse, &items, &n);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, who);
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) {
        free(items);
        return JS_EXCEPTION;
    }
    for (size_t i = 0; i < n; i++) {
        JSValue elem;
        if (mode == 0) {
            JSValue k = mds_lru_key_to_js(ctx, o->st, items[i].key);
            if (JS_IsException(k)) {
                elem = JS_EXCEPTION;
            } else {
                JSValue v = mds_dval_to_js(ctx, o->st, items[i].val);
                if (JS_IsException(v)) {
                    JS_FreeValue(ctx, k);
                    elem = JS_EXCEPTION;
                } else {
                    elem = JS_NewArray(ctx);
                    if (JS_IsException(elem)) {
                        JS_FreeValue(ctx, k);
                        JS_FreeValue(ctx, v);
                    } else {
                        JS_SetPropertyUint32(ctx, elem, 0, k);
                        JS_SetPropertyUint32(ctx, elem, 1, v);
                    }
                }
            }
        } else if (mode == 1) {
            elem = mds_lru_key_to_js(ctx, o->st, items[i].key);
        } else {
            elem = mds_dval_to_js(ctx, o->st, items[i].val);
        }
        if (JS_IsException(elem)) {
            free(items);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        JS_SetPropertyUint32(ctx, arr, (uint32_t)i, elem);
    }
    free(items);
    return arr;
}

static JSValue mds_lru_entries_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_lru_entries_impl(ctx, tv, 0, 0, "LRU.entries");
}

static JSValue mds_lru_rentries_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_lru_entries_impl(ctx, tv, 1, 0, "LRU.rentries");
}

static JSValue mds_lru_keys_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_lru_entries_impl(ctx, tv, 0, 1, "LRU.keys");
}

static JSValue mds_lru_values_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_lru_entries_impl(ctx, tv, 0, 2, "LRU.values");
}

static JSValue mds_lru_prop(JSContext* ctx, JSValueConst tv, int magic)
{
    MDS_GET_OBJ(o, ctx, tv, mds_lru_cid, 0, "LRU");
    if (!o)
        return JS_EXCEPTION;
    const mds_lru_smeta_t* sm = (const mds_lru_smeta_t*)mds_store_smeta_const(o->st);
    if (magic == 0)
        return JS_NewUint32(ctx, sm->size);
    if (magic == 1)
        return JS_NewUint32(ctx, sm->capacity);
    if (magic == 2)
        return JS_NewFloat64(ctx, (double)sm->calc_size);
    if (magic == 3)
        return JS_NewFloat64(ctx, (double)sm->max_size);
    JSValue st = JS_NewObject(ctx);
    if (JS_IsException(st))
        return JS_EXCEPTION;
    JS_SetPropertyStr(ctx, st, "hits", JS_NewFloat64(ctx, (double)sm->hits));
    JS_SetPropertyStr(ctx, st, "misses", JS_NewFloat64(ctx, (double)sm->misses));
    JS_SetPropertyStr(ctx, st, "evictions", JS_NewFloat64(ctx, (double)sm->evictions));
    JS_SetPropertyStr(ctx, st, "expired", JS_NewFloat64(ctx, (double)sm->expired));
    JS_SetPropertyStr(ctx, st, "size", JS_NewUint32(ctx, sm->size));
    JS_SetPropertyStr(ctx, st, "capacity", JS_NewUint32(ctx, sm->capacity));
    return st;
}

static JSValue mds_lru_persist_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_lru_cid, "LRU.persist");
}
static JSValue mds_lru_verify_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_lru_cid, "LRU.verify");
}
static JSValue mds_lru_evict_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_lru_cid, "LRU.evictCold");
}
static JSValue mds_lru_compact_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_lru_cid, "LRU.compact");
}
static JSValue mds_lru_store_stats_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_lru_cid, "LRU.storeStats");
}

static const JSCFunctionListEntry mds_lru_proto[] = {
    JS_CFUNC_DEF("get", 1, mds_lru_get_fn),
    JS_CFUNC_DEF("peek", 1, mds_lru_peek_fn),
    JS_CFUNC_DEF("put", 2, mds_lru_put_fn),
    JS_CFUNC_DEF("set", 3, mds_lru_set_fn),
    JS_CFUNC_DEF("setWithTTL", 3, mds_lru_set_ttl_fn),
    JS_CFUNC_DEF("getRemainingTTL", 1, mds_lru_rem_ttl_fn),
    JS_CFUNC_DEF("has", 1, mds_lru_has_fn),
    JS_CFUNC_DEF("delete", 1, mds_lru_del_fn),
    JS_CFUNC_DEF("purgeExpired", 0, mds_lru_purge_fn),
    JS_CFUNC_DEF("clear", 0, mds_lru_clear_fn),
    JS_CFUNC_DEF("entries", 0, mds_lru_entries_fn),
    JS_CFUNC_DEF("rentries", 0, mds_lru_rentries_fn),
    JS_CFUNC_DEF("keys", 0, mds_lru_keys_fn),
    JS_CFUNC_DEF("values", 0, mds_lru_values_fn),
    JS_CFUNC_DEF("persist", 1, mds_lru_persist_fn),
    JS_CFUNC_DEF("verify", 0, mds_lru_verify_fn),
    JS_CFUNC_DEF("evictCold", 0, mds_lru_evict_fn),
    JS_CFUNC_DEF("compact", 0, mds_lru_compact_fn),
    JS_CFUNC_DEF("storeStats", 0, mds_lru_store_stats_fn),
    JS_CGETSET_MAGIC_DEF("size", mds_lru_prop, NULL, 0),
    JS_CGETSET_MAGIC_DEF("capacity", mds_lru_prop, NULL, 1),
    JS_CGETSET_MAGIC_DEF("calculatedSize", mds_lru_prop, NULL, 2),
    JS_CGETSET_MAGIC_DEF("maxSize", mds_lru_prop, NULL, 3),
    JS_CGETSET_MAGIC_DEF("cacheStats", mds_lru_prop, NULL, 4),
};

static const JSCFunctionListEntry mds_lru_static[] = {
    JS_CFUNC_DEF("open", 2, mds_lru_open_fn),
};

// =========================================================================
// Multiset
// =========================================================================

static JSValue mds_mset_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc >= 1 && mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "Multiset") < 0)
        return JS_EXCEPTION;
    if (argc < 1)
        memset(&opts, 0, sizeof(opts));
    mds_store_t* st = NULL;
    int rc = mds_store_create(MDS_KIND_MULTISET, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Multiset");
    rc = mds_mset_init(st);
    if (rc != MDS_OK) {
        (void)mds_store_close(st);
        return mds_js_throw(ctx, rc, "Multiset");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)mds_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->kind = MDS_KIND_MULTISET;
    return dyn_res_wrap(ctx, new_target, mds_mset_cid, obj, mds_js_common_dispose);
}

static JSValue mds_mset_open_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_MULTISET, mds_mset_cid, "Multiset.open");
}

static int mds_parse_u64_count(JSContext* ctx, JSValueConst v, uint64_t def_val, int has_arg, uint64_t* out, const char* who)
{
    if (!has_arg || JS_IsUndefined(v)) {
        *out = def_val;
        return 0;
    }
    double d = 0.0;
    if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) < 0 || !isfinite(d) || d < 0.0 || d != floor(d)) {
        JS_ThrowRangeError(ctx, "%s: count must be a non-negative integer", who);
        return -1;
    }
    *out = (d >= 18446744073709551615.0) ? UINT64_MAX : (uint64_t)d;
    return 0;
}

static JSValue mds_mset_add_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_mset_cid, 1, "Multiset.add");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Multiset.add: key required");
    size_t kl = 0u;
    const char* ks = JS_ToCStringLen(ctx, &kl, argv[0]);
    if (!ks)
        return JS_EXCEPTION;
    uint64_t n = 1u;
    if (mds_parse_u64_count(ctx, argc >= 2 ? argv[1] : JS_UNDEFINED, 1u, argc >= 2, &n, "Multiset.add") < 0) {
        JS_FreeCString(ctx, ks);
        return JS_EXCEPTION;
    }
    uint64_t out = 0u;
    int rc = mds_mset_add(o->st, ks, kl, n, &out);
    JS_FreeCString(ctx, ks);
    return rc == MDS_OK ? JS_NewFloat64(ctx, (double)out) : mds_js_throw(ctx, rc, "Multiset.add");
}

static JSValue mds_mset_rem_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_mset_cid, 1, "Multiset.remove");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Multiset.remove: key required");
    size_t kl = 0u;
    const char* ks = JS_ToCStringLen(ctx, &kl, argv[0]);
    if (!ks)
        return JS_EXCEPTION;
    uint64_t n = 1u;
    if (mds_parse_u64_count(ctx, argc >= 2 ? argv[1] : JS_UNDEFINED, 1u, argc >= 2, &n, "Multiset.remove") < 0) {
        JS_FreeCString(ctx, ks);
        return JS_EXCEPTION;
    }
    uint64_t out = 0u;
    int rc = mds_mset_remove(o->st, ks, kl, n, &out);
    JS_FreeCString(ctx, ks);
    return rc == MDS_OK ? JS_NewFloat64(ctx, (double)out) : mds_js_throw(ctx, rc, "Multiset.remove");
}

static JSValue mds_mset_count_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_mset_cid, 0, "Multiset.count");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Multiset.count: key required");
    size_t kl = 0u;
    const char* ks = JS_ToCStringLen(ctx, &kl, argv[0]);
    if (!ks)
        return JS_EXCEPTION;
    uint64_t out = 0u;
    int rc = mds_mset_count(o->st, ks, kl, &out);
    JS_FreeCString(ctx, ks);
    return rc == MDS_OK ? JS_NewFloat64(ctx, (double)out) : mds_js_throw(ctx, rc, "Multiset.count");
}

static JSValue mds_mset_has_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_mset_cid, 0, "Multiset.has");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Multiset.has: key required");
    size_t kl = 0u;
    const char* ks = JS_ToCStringLen(ctx, &kl, argv[0]);
    if (!ks)
        return JS_EXCEPTION;
    uint64_t out = 0u;
    int rc = mds_mset_count(o->st, ks, kl, &out);
    JS_FreeCString(ctx, ks);
    return rc == MDS_OK ? JS_NewBool(ctx, out > 0u) : mds_js_throw(ctx, rc, "Multiset.has");
}

static JSValue mds_mset_set_cnt_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_mset_cid, 1, "Multiset.setCount");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "Multiset.setCount: key and count required");
    size_t kl = 0u;
    const char* ks = JS_ToCStringLen(ctx, &kl, argv[0]);
    if (!ks)
        return JS_EXCEPTION;
    uint64_t cnt = 0u;
    if (mds_parse_u64_count(ctx, argv[1], 0u, 1, &cnt, "Multiset.setCount") < 0) {
        JS_FreeCString(ctx, ks);
        return JS_EXCEPTION;
    }
    int rc = mds_mset_set_count(o->st, ks, kl, cnt);
    JS_FreeCString(ctx, ks);
    return rc == MDS_OK ? JS_DupValue(ctx, tv) : mds_js_throw(ctx, rc, "Multiset.setCount");
}

static JSValue mds_mset_del_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_mset_cid, 1, "Multiset.delete");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Multiset.delete: key required");
    size_t kl = 0u;
    const char* ks = JS_ToCStringLen(ctx, &kl, argv[0]);
    if (!ks)
        return JS_EXCEPTION;
    int ex = 0;
    int rc = mds_mset_del(o->st, ks, kl, &ex);
    JS_FreeCString(ctx, ks);
    return rc == MDS_OK ? JS_NewBool(ctx, ex) : mds_js_throw(ctx, rc, "Multiset.delete");
}

static JSValue mds_mset_clear_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_mset_cid, 1, "Multiset.clear");
    if (!o)
        return JS_EXCEPTION;
    int rc = mds_mset_clear(o->st);
    return rc == MDS_OK ? JS_UNDEFINED : mds_js_throw(ctx, rc, "Multiset.clear");
}

typedef struct {
    JSContext* ctx;
    JSValue arr;
    uint32_t idx;
    int with_val;
} mds_eh_collect_t;

static int mds_mset_visit(mds_store_t* st, dval_t k, dval_t v, void* udata)
{
    mds_eh_collect_t* c = (mds_eh_collect_t*)udata;
    JSValue ks = mds_dval_to_js(c->ctx, st, k);
    if (JS_IsException(ks))
        return MDS_ERR_OOM;
    if (c->with_val) {
        JSValue pair = JS_NewArray(c->ctx);
        if (JS_IsException(pair)) {
            JS_FreeValue(c->ctx, ks);
            return MDS_ERR_OOM;
        }
        JS_SetPropertyUint32(c->ctx, pair, 0, ks);
        JS_SetPropertyUint32(c->ctx, pair, 1, JS_NewFloat64(c->ctx, (double)v.hi));
        JS_SetPropertyUint32(c->ctx, c->arr, c->idx++, pair);
    } else {
        JS_SetPropertyUint32(c->ctx, c->arr, c->idx++, ks);
    }
    return 0;
}

static JSValue mds_mset_elements_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_mset_cid, 0, "Multiset.elementSet");
    if (!o)
        return JS_EXCEPTION;
    mds_eh_collect_t col = { ctx, JS_NewArray(ctx), 0u, 0 };
    if (JS_IsException(col.arr))
        return JS_EXCEPTION;
    int rc = mds_ehash_foreach(o->st, mds_mset_visit, &col);
    if (rc != MDS_OK) {
        JS_FreeValue(ctx, col.arr);
        return JS_HasException(ctx) ? JS_EXCEPTION : mds_js_throw(ctx, rc, "Multiset.elementSet");
    }
    return col.arr;
}

static JSValue mds_mset_entries_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_mset_cid, 0, "Multiset.entrySet");
    if (!o)
        return JS_EXCEPTION;
    mds_eh_collect_t col = { ctx, JS_NewArray(ctx), 0u, 1 };
    if (JS_IsException(col.arr))
        return JS_EXCEPTION;
    int rc = mds_ehash_foreach(o->st, mds_mset_visit, &col);
    if (rc != MDS_OK) {
        JS_FreeValue(ctx, col.arr);
        return JS_HasException(ctx) ? JS_EXCEPTION : mds_js_throw(ctx, rc, "Multiset.entrySet");
    }
    return col.arr;
}

static JSValue mds_mset_prop(JSContext* ctx, JSValueConst tv, int magic)
{
    MDS_GET_OBJ(o, ctx, tv, mds_mset_cid, 0, "Multiset");
    if (!o)
        return JS_EXCEPTION;
    return JS_NewFloat64(ctx, (double)(magic == 0 ? mds_mset_size(o->st) : mds_mset_total(o->st)));
}

static JSValue mds_mset_persist_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_mset_cid, "Multiset.persist");
}
static JSValue mds_mset_verify_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_mset_cid, "Multiset.verify");
}
static JSValue mds_mset_evict_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_mset_cid, "Multiset.evictCold");
}
static JSValue mds_mset_compact_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_mset_cid, "Multiset.compact");
}
static JSValue mds_mset_stats_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_mset_cid, "Multiset.stats");
}

static const JSCFunctionListEntry mds_mset_proto[] = {
    JS_CFUNC_DEF("add", 2, mds_mset_add_fn),
    JS_CFUNC_DEF("remove", 2, mds_mset_rem_fn),
    JS_CFUNC_DEF("count", 1, mds_mset_count_fn),
    JS_CFUNC_DEF("has", 1, mds_mset_has_fn),
    JS_CFUNC_DEF("setCount", 2, mds_mset_set_cnt_fn),
    JS_CFUNC_DEF("delete", 1, mds_mset_del_fn),
    JS_CFUNC_DEF("clear", 0, mds_mset_clear_fn),
    JS_CFUNC_DEF("elementSet", 0, mds_mset_elements_fn),
    JS_CFUNC_DEF("entrySet", 0, mds_mset_entries_fn),
    JS_CFUNC_DEF("persist", 1, mds_mset_persist_fn),
    JS_CFUNC_DEF("verify", 0, mds_mset_verify_fn),
    JS_CFUNC_DEF("evictCold", 0, mds_mset_evict_fn),
    JS_CFUNC_DEF("compact", 0, mds_mset_compact_fn),
    JS_CFUNC_DEF("stats", 0, mds_mset_stats_fn),
    JS_CGETSET_MAGIC_DEF("size", mds_mset_prop, NULL, 0),
    JS_CGETSET_MAGIC_DEF("totalSize", mds_mset_prop, NULL, 1),
};

static const JSCFunctionListEntry mds_mset_static[] = {
    JS_CFUNC_DEF("open", 2, mds_mset_open_fn),
};

// =========================================================================
// Multimap
// =========================================================================

static JSValue mds_mmap_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc >= 1 && mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "Multimap") < 0)
        return JS_EXCEPTION;
    if (argc < 1)
        memset(&opts, 0, sizeof(opts));
    mds_store_t* st = NULL;
    int rc = mds_store_create(MDS_KIND_MULTIMAP, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Multimap");
    rc = mds_mmap_init(st);
    if (rc != MDS_OK) {
        (void)mds_store_close(st);
        return mds_js_throw(ctx, rc, "Multimap");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)mds_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->kind = MDS_KIND_MULTIMAP;
    return dyn_res_wrap(ctx, new_target, mds_mmap_cid, obj, mds_js_common_dispose);
}

static JSValue mds_mmap_open_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_MULTIMAP, mds_mmap_cid, "Multimap.open");
}

static JSValue mds_mmap_put_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_mmap_cid, 1, "Multimap.put");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "Multimap.put: key and value required");
    size_t kl = 0u;
    const char* ks = JS_ToCStringLen(ctx, &kl, argv[0]);
    if (!ks)
        return JS_EXCEPTION;
    dval_t dv = dval_undef();
    if (mds_js_to_dval(ctx, o->st, mds_ehash_blob_part_ptr(o->st), argv[1], &dv) < 0) {
        JS_FreeCString(ctx, ks);
        return JS_EXCEPTION;
    }
    int rc = mds_mmap_put(o->st, ks, kl, dv);
    JS_FreeCString(ctx, ks);
    if (rc != MDS_OK) {
        if (dval_is_ref(dv))
            dval_release(o->st, dv);
        return mds_js_throw(ctx, rc, "Multimap.put");
    }
    return JS_DupValue(ctx, tv);
}

static JSValue mds_mmap_get_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_mmap_cid, 0, "Multimap.get");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Multimap.get: key required");
    size_t kl = 0u;
    const char* ks = JS_ToCStringLen(ctx, &kl, argv[0]);
    if (!ks)
        return JS_EXCEPTION;
    dval_t* vals = NULL;
    size_t n = 0u;
    int rc = mds_mmap_get(o->st, ks, kl, &vals, &n);
    JS_FreeCString(ctx, ks);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Multimap.get");
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) {
        free(vals);
        return JS_EXCEPTION;
    }
    for (size_t i = 0; i < n; i++) {
        JSValue v = mds_dval_to_js(ctx, o->st, vals[i]);
        if (JS_IsException(v)) {
            free(vals);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        JS_SetPropertyUint32(ctx, arr, (uint32_t)i, v);
    }
    free(vals);
    return arr;
}

static JSValue mds_mmap_count_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_mmap_cid, 0, "Multimap.count");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Multimap.count: key required");
    size_t kl = 0u;
    const char* ks = JS_ToCStringLen(ctx, &kl, argv[0]);
    if (!ks)
        return JS_EXCEPTION;
    uint32_t cnt = 0u;
    int rc = mds_mmap_count(o->st, ks, kl, &cnt);
    JS_FreeCString(ctx, ks);
    return rc == MDS_OK ? JS_NewUint32(ctx, cnt) : mds_js_throw(ctx, rc, "Multimap.count");
}

static JSValue mds_mmap_del_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_mmap_cid, 1, "Multimap.delete");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Multimap.delete: key required");
    size_t kl = 0u;
    const char* ks = JS_ToCStringLen(ctx, &kl, argv[0]);
    if (!ks)
        return JS_EXCEPTION;
    uint32_t rem = 0u;
    int rc = mds_mmap_del(o->st, ks, kl, &rem);
    JS_FreeCString(ctx, ks);
    return rc == MDS_OK ? JS_NewUint32(ctx, rem) : mds_js_throw(ctx, rc, "Multimap.delete");
}

static JSValue mds_mmap_rem_at_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_mmap_cid, 1, "Multimap.removeAt");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "Multimap.removeAt: key and index required");
    size_t kl = 0u;
    const char* ks = JS_ToCStringLen(ctx, &kl, argv[0]);
    if (!ks)
        return JS_EXCEPTION;
    double di = 0.0;
    if (!JS_IsNumber(argv[1])) {
        JS_FreeCString(ctx, ks);
        return JS_UNDEFINED;
    }
    if (JS_ToFloat64(ctx, &di, argv[1]) < 0) {
        JS_FreeCString(ctx, ks);
        return JS_EXCEPTION;
    }
    if (!isfinite(di) || di < 0.0 || di != floor(di) || di > (double)UINT32_MAX) {
        JS_FreeCString(ctx, ks);
        return JS_UNDEFINED;
    }
    uint32_t idx = (uint32_t)di;
    dval_t dv = dval_undef();
    int found = 0;
    int rc = mds_mmap_remove_at(o->st, ks, kl, (uint32_t)idx, &dv, &found);
    JS_FreeCString(ctx, ks);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Multimap.removeAt");
    if (!found)
        return JS_UNDEFINED;
    JSValue res = mds_dval_to_js(ctx, o->st, dv);
    if (dval_is_ref(dv))
        dval_release(o->st, dv);
    return res;
}

static int mds_mmap_visit_keys(mds_store_t* st, dval_t k, dval_t v, void* udata)
{
    (void)v;
    mds_eh_collect_t* c = (mds_eh_collect_t*)udata;
    JSValue ks = mds_dval_to_js(c->ctx, st, k);
    if (JS_IsException(ks))
        return MDS_ERR_OOM;
    JS_SetPropertyUint32(c->ctx, c->arr, c->idx++, ks);
    return 0;
}

static int mds_mmap_visit_entries(mds_store_t* st, dval_t k, dval_t hdr, void* udata)
{
    mds_eh_collect_t* c = (mds_eh_collect_t*)udata;
    dval_t* vals = NULL;
    size_t n = 0u;
    int rc = mds_mmap_read_chain(st, hdr, &vals, &n);
    if (rc != MDS_OK)
        return rc;
    JSValue ks = mds_dval_to_js(c->ctx, st, k);
    if (JS_IsException(ks)) {
        free(vals);
        return MDS_ERR_OOM;
    }
    for (size_t i = 0; i < n; i++) {
        JSValue pair = JS_NewArray(c->ctx);
        JSValue vv = mds_dval_to_js(c->ctx, st, vals[i]);
        if (JS_IsException(pair) || JS_IsException(vv)) {
            JS_FreeValue(c->ctx, pair);
            JS_FreeValue(c->ctx, vv);
            JS_FreeValue(c->ctx, ks);
            free(vals);
            return MDS_ERR_OOM;
        }
        JS_SetPropertyUint32(c->ctx, pair, 0, JS_DupValue(c->ctx, ks));
        JS_SetPropertyUint32(c->ctx, pair, 1, vv);
        JS_SetPropertyUint32(c->ctx, c->arr, c->idx++, pair);
    }
    JS_FreeValue(c->ctx, ks);
    free(vals);
    return 0;
}

static JSValue mds_mmap_keys_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_mmap_cid, 0, "Multimap.keys");
    if (!o)
        return JS_EXCEPTION;
    mds_eh_collect_t col = { ctx, JS_NewArray(ctx), 0u, 0 };
    if (JS_IsException(col.arr))
        return JS_EXCEPTION;
    int rc = mds_ehash_foreach(o->st, mds_mmap_visit_keys, &col);
    if (rc != MDS_OK) {
        JS_FreeValue(ctx, col.arr);
        return JS_HasException(ctx) ? JS_EXCEPTION : mds_js_throw(ctx, rc, "Multimap.keys");
    }
    return col.arr;
}

static JSValue mds_mmap_entries_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_mmap_cid, 0, "Multimap.entries");
    if (!o)
        return JS_EXCEPTION;
    mds_eh_collect_t col = { ctx, JS_NewArray(ctx), 0u, 1 };
    if (JS_IsException(col.arr))
        return JS_EXCEPTION;
    int rc = mds_ehash_foreach(o->st, mds_mmap_visit_entries, &col);
    if (rc != MDS_OK) {
        JS_FreeValue(ctx, col.arr);
        return JS_HasException(ctx) ? JS_EXCEPTION : mds_js_throw(ctx, rc, "Multimap.entries");
    }
    return col.arr;
}

static JSValue mds_mmap_prop(JSContext* ctx, JSValueConst tv, int magic)
{
    MDS_GET_OBJ(o, ctx, tv, mds_mmap_cid, 0, "Multimap");
    if (!o)
        return JS_EXCEPTION;
    return JS_NewFloat64(ctx, (double)(magic == 0 ? mds_mmap_size(o->st) : mds_mmap_key_count(o->st)));
}

static JSValue mds_mmap_persist_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_mmap_cid, "Multimap.persist");
}
static JSValue mds_mmap_verify_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_mmap_cid, "Multimap.verify");
}
static JSValue mds_mmap_evict_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_mmap_cid, "Multimap.evictCold");
}
static JSValue mds_mmap_compact_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_mmap_cid, "Multimap.compact");
}
static JSValue mds_mmap_stats_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_mmap_cid, "Multimap.stats");
}

static const JSCFunctionListEntry mds_mmap_proto[] = {
    JS_CFUNC_DEF("put", 2, mds_mmap_put_fn),
    JS_CFUNC_DEF("get", 1, mds_mmap_get_fn),
    JS_CFUNC_DEF("count", 1, mds_mmap_count_fn),
    JS_CFUNC_DEF("delete", 1, mds_mmap_del_fn),
    JS_CFUNC_DEF("removeAt", 2, mds_mmap_rem_at_fn),
    JS_CFUNC_DEF("keys", 0, mds_mmap_keys_fn),
    JS_CFUNC_DEF("entries", 0, mds_mmap_entries_fn),
    JS_CFUNC_DEF("persist", 1, mds_mmap_persist_fn),
    JS_CFUNC_DEF("verify", 0, mds_mmap_verify_fn),
    JS_CFUNC_DEF("evictCold", 0, mds_mmap_evict_fn),
    JS_CFUNC_DEF("compact", 0, mds_mmap_compact_fn),
    JS_CFUNC_DEF("stats", 0, mds_mmap_stats_fn),
    JS_CGETSET_MAGIC_DEF("size", mds_mmap_prop, NULL, 0),
    JS_CGETSET_MAGIC_DEF("keyCount", mds_mmap_prop, NULL, 1),
};

static const JSCFunctionListEntry mds_mmap_static[] = {
    JS_CFUNC_DEF("open", 2, mds_mmap_open_fn),
};

// =========================================================================
// BiMap
// =========================================================================

static JSValue mds_bmap_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc >= 1 && mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "BiMap") < 0)
        return JS_EXCEPTION;
    if (argc < 1)
        memset(&opts, 0, sizeof(opts));
    mds_store_t* st = NULL;
    int rc = mds_store_create(MDS_KIND_BIMAP, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "BiMap");
    rc = mds_bmap_init(st);
    if (rc != MDS_OK) {
        (void)mds_store_close(st);
        return mds_js_throw(ctx, rc, "BiMap");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)mds_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->kind = MDS_KIND_BIMAP;
    return dyn_res_wrap(ctx, new_target, mds_bmap_cid, obj, mds_js_common_dispose);
}

static JSValue mds_bmap_open_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_BIMAP, mds_bmap_cid, "BiMap.open");
}

static JSValue mds_bmap_set_impl(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int force, const char* who)
{
    MDS_GET_OBJ(o, ctx, tv, mds_bmap_cid, 1, who);
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "%s: key and value required", who);
    size_t kl = 0u, vl = 0u;
    const char* ks = JS_ToCStringLen(ctx, &kl, argv[0]);
    if (!ks)
        return JS_EXCEPTION;
    const char* vs = JS_ToCStringLen(ctx, &vl, argv[1]);
    if (!vs) {
        JS_FreeCString(ctx, ks);
        return JS_EXCEPTION;
    }
    int rc = mds_bmap_set(o->st, ks, kl, vs, vl, force);
    JS_FreeCString(ctx, ks);
    JS_FreeCString(ctx, vs);
    if (rc == MDS_ERR_TYPE)
        return JS_ThrowTypeError(ctx, "BiMap.set: value is already bound to another key");
    return rc == MDS_OK ? JS_DupValue(ctx, tv) : mds_js_throw(ctx, rc, who);
}

static JSValue mds_bmap_set_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_bmap_set_impl(ctx, tv, argc, argv, 0, "BiMap.set");
}

static JSValue mds_bmap_fset_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_bmap_set_impl(ctx, tv, argc, argv, 1, "BiMap.forceSet");
}

static JSValue mds_bmap_get_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_bmap_cid, 0, "BiMap.get");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "BiMap.get: key required");
    size_t kl = 0u;
    const char* ks = JS_ToCStringLen(ctx, &kl, argv[0]);
    if (!ks)
        return JS_EXCEPTION;
    dval_t dv = dval_undef();
    int found = 0;
    int rc = mds_bmap_get(o->st, ks, kl, &dv, &found);
    JS_FreeCString(ctx, ks);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "BiMap.get");
    return found ? mds_dval_to_js(ctx, o->st, dv) : JS_UNDEFINED;
}

static JSValue mds_bmap_key_of_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_bmap_cid, 0, "BiMap.keyOf");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "BiMap.keyOf: value required");
    size_t vl = 0u;
    const char* vs = JS_ToCStringLen(ctx, &vl, argv[0]);
    if (!vs)
        return JS_EXCEPTION;
    dval_t dv = dval_undef();
    int found = 0;
    int rc = mds_bmap_key_of(o->st, vs, vl, &dv, &found);
    JS_FreeCString(ctx, vs);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "BiMap.keyOf");
    return found ? mds_dval_to_js(ctx, o->st, dv) : JS_UNDEFINED;
}

static JSValue mds_bmap_has_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_bmap_cid, 0, "BiMap.has");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "BiMap.has: key required");
    size_t kl = 0u;
    const char* ks = JS_ToCStringLen(ctx, &kl, argv[0]);
    if (!ks)
        return JS_EXCEPTION;
    int found = 0;
    int rc = mds_bmap_get(o->st, ks, kl, NULL, &found);
    JS_FreeCString(ctx, ks);
    return rc == MDS_OK ? JS_NewBool(ctx, found) : mds_js_throw(ctx, rc, "BiMap.has");
}

static JSValue mds_bmap_has_val_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_bmap_cid, 0, "BiMap.hasValue");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "BiMap.hasValue: value required");
    size_t vl = 0u;
    const char* vs = JS_ToCStringLen(ctx, &vl, argv[0]);
    if (!vs)
        return JS_EXCEPTION;
    int found = 0;
    int rc = mds_bmap_key_of(o->st, vs, vl, NULL, &found);
    JS_FreeCString(ctx, vs);
    return rc == MDS_OK ? JS_NewBool(ctx, found) : mds_js_throw(ctx, rc, "BiMap.hasValue");
}

static JSValue mds_bmap_del_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_bmap_cid, 1, "BiMap.delete");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "BiMap.delete: key required");
    size_t kl = 0u;
    const char* ks = JS_ToCStringLen(ctx, &kl, argv[0]);
    if (!ks)
        return JS_EXCEPTION;
    int ex = 0;
    int rc = mds_bmap_del(o->st, ks, kl, &ex);
    JS_FreeCString(ctx, ks);
    return rc == MDS_OK ? JS_NewBool(ctx, ex) : mds_js_throw(ctx, rc, "BiMap.delete");
}

static JSValue mds_bmap_del_val_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_bmap_cid, 1, "BiMap.deleteValue");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "BiMap.deleteValue: value required");
    size_t vl = 0u;
    const char* vs = JS_ToCStringLen(ctx, &vl, argv[0]);
    if (!vs)
        return JS_EXCEPTION;
    int ex = 0;
    int rc = mds_bmap_del_val(o->st, vs, vl, &ex);
    JS_FreeCString(ctx, vs);
    return rc == MDS_OK ? JS_NewBool(ctx, ex) : mds_js_throw(ctx, rc, "BiMap.deleteValue");
}

static int mds_bmap_visit(mds_store_t* st, dval_t k, dval_t v, void* udata)
{
    mds_eh_collect_t* c = (mds_eh_collect_t*)udata;
    uint8_t t = dval_tag(k);
    if (t != (uint8_t)MDS_VAL_STR_INLINE && t != (uint8_t)MDS_VAL_STR_REF)
        return 0;
    JSValue ks = mds_dval_to_js(c->ctx, st, k);
    if (JS_IsException(ks))
        return MDS_ERR_OOM;
    JSValue vs = mds_dval_to_js(c->ctx, st, v);
    if (JS_IsException(vs)) {
        JS_FreeValue(c->ctx, ks);
        return MDS_ERR_OOM;
    }
    JSValue pair = JS_NewArray(c->ctx);
    if (JS_IsException(pair)) {
        JS_FreeValue(c->ctx, ks);
        JS_FreeValue(c->ctx, vs);
        return MDS_ERR_OOM;
    }
    JS_SetPropertyUint32(c->ctx, pair, 0, c->with_val ? vs : ks);
    JS_SetPropertyUint32(c->ctx, pair, 1, c->with_val ? ks : vs);
    JS_SetPropertyUint32(c->ctx, c->arr, c->idx++, pair);
    return 0;
}

static JSValue mds_bmap_entries_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_bmap_cid, 0, "BiMap.entries");
    if (!o)
        return JS_EXCEPTION;
    mds_eh_collect_t col = { ctx, JS_NewArray(ctx), 0u, 0 };
    if (JS_IsException(col.arr))
        return JS_EXCEPTION;
    int rc = mds_ehash_foreach(o->st, mds_bmap_visit, &col);
    if (rc != MDS_OK) {
        JS_FreeValue(ctx, col.arr);
        return JS_HasException(ctx) ? JS_EXCEPTION : mds_js_throw(ctx, rc, "BiMap.entries");
    }
    return col.arr;
}

static JSValue mds_bmap_inv_entries_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_bmap_cid, 0, "BiMap.inverseEntries");
    if (!o)
        return JS_EXCEPTION;
    mds_eh_collect_t col = { ctx, JS_NewArray(ctx), 0u, 1 };
    if (JS_IsException(col.arr))
        return JS_EXCEPTION;
    int rc = mds_ehash_foreach(o->st, mds_bmap_visit, &col);
    if (rc != MDS_OK) {
        JS_FreeValue(ctx, col.arr);
        return JS_HasException(ctx) ? JS_EXCEPTION : mds_js_throw(ctx, rc, "BiMap.inverseEntries");
    }
    return col.arr;
}

static JSValue mds_bmap_clear_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_bmap_cid, 1, "BiMap.clear");
    if (!o)
        return JS_EXCEPTION;
    int rc = mds_bmap_clear(o->st);
    return rc == MDS_OK ? JS_UNDEFINED : mds_js_throw(ctx, rc, "BiMap.clear");
}

static JSValue mds_bmap_size_get(JSContext* ctx, JSValueConst tv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_bmap_cid, 0, "BiMap");
    if (!o)
        return JS_EXCEPTION;
    return JS_NewFloat64(ctx, (double)mds_bmap_size(o->st));
}

static JSValue mds_bmap_persist_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_bmap_cid, "BiMap.persist");
}
static JSValue mds_bmap_verify_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_bmap_cid, "BiMap.verify");
}
static JSValue mds_bmap_evict_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_bmap_cid, "BiMap.evictCold");
}
static JSValue mds_bmap_compact_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_bmap_cid, "BiMap.compact");
}
static JSValue mds_bmap_stats_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_bmap_cid, "BiMap.stats");
}

static const JSCFunctionListEntry mds_bmap_proto[] = {
    JS_CFUNC_DEF("set", 2, mds_bmap_set_fn),
    JS_CFUNC_DEF("forceSet", 2, mds_bmap_fset_fn),
    JS_CFUNC_DEF("get", 1, mds_bmap_get_fn),
    JS_CFUNC_DEF("keyOf", 1, mds_bmap_key_of_fn),
    JS_CFUNC_DEF("has", 1, mds_bmap_has_fn),
    JS_CFUNC_DEF("hasValue", 1, mds_bmap_has_val_fn),
    JS_CFUNC_DEF("delete", 1, mds_bmap_del_fn),
    JS_CFUNC_DEF("deleteValue", 1, mds_bmap_del_val_fn),
    JS_CFUNC_DEF("entries", 0, mds_bmap_entries_fn),
    JS_CFUNC_DEF("inverseEntries", 0, mds_bmap_inv_entries_fn),
    JS_CFUNC_DEF("clear", 0, mds_bmap_clear_fn),
    JS_CFUNC_DEF("persist", 1, mds_bmap_persist_fn),
    JS_CFUNC_DEF("verify", 0, mds_bmap_verify_fn),
    JS_CFUNC_DEF("evictCold", 0, mds_bmap_evict_fn),
    JS_CFUNC_DEF("compact", 0, mds_bmap_compact_fn),
    JS_CFUNC_DEF("stats", 0, mds_bmap_stats_fn),
    JS_CGETSET_DEF("size", mds_bmap_size_get, NULL),
};

static const JSCFunctionListEntry mds_bmap_static[] = {
    JS_CFUNC_DEF("open", 2, mds_bmap_open_fn),
};

// =========================================================================
// Table
// =========================================================================

static JSValue mds_tbl_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc >= 1 && mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "Table") < 0)
        return JS_EXCEPTION;
    if (argc < 1)
        memset(&opts, 0, sizeof(opts));
    mds_store_t* st = NULL;
    int rc = mds_store_create(MDS_KIND_TABLE, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Table");
    rc = mds_tbl_init(st);
    if (rc != MDS_OK) {
        (void)mds_store_close(st);
        return mds_js_throw(ctx, rc, "Table");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)mds_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->kind = MDS_KIND_TABLE;
    return dyn_res_wrap(ctx, new_target, mds_tbl_cid, obj, mds_js_common_dispose);
}

static JSValue mds_tbl_open_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_TABLE, mds_tbl_cid, "Table.open");
}

static JSValue mds_tbl_put_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_tbl_cid, 1, "Table.put");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 3)
        return JS_ThrowTypeError(ctx, "Table.put: row, col, value required");
    size_t rl = 0u, cl = 0u;
    const char* rs = JS_ToCStringLen(ctx, &rl, argv[0]);
    if (!rs)
        return JS_EXCEPTION;
    const char* cs = JS_ToCStringLen(ctx, &cl, argv[1]);
    if (!cs) {
        JS_FreeCString(ctx, rs);
        return JS_EXCEPTION;
    }
    dval_t dv = dval_undef();
    if (mds_js_to_dval(ctx, o->st, mds_ehash_blob_part_ptr(o->st), argv[2], &dv) < 0) {
        JS_FreeCString(ctx, rs);
        JS_FreeCString(ctx, cs);
        return JS_EXCEPTION;
    }
    int rc = mds_tbl_put(o->st, rs, rl, cs, cl, dv);
    JS_FreeCString(ctx, rs);
    JS_FreeCString(ctx, cs);
    if (rc != MDS_OK) {
        if (dval_is_ref(dv))
            dval_release(o->st, dv);
        return mds_js_throw(ctx, rc, "Table.put");
    }
    return JS_DupValue(ctx, tv);
}

static JSValue mds_tbl_get_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_tbl_cid, 0, "Table.get");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "Table.get: row and col required");
    size_t rl = 0u, cl = 0u;
    const char* rs = JS_ToCStringLen(ctx, &rl, argv[0]);
    if (!rs)
        return JS_EXCEPTION;
    const char* cs = JS_ToCStringLen(ctx, &cl, argv[1]);
    if (!cs) {
        JS_FreeCString(ctx, rs);
        return JS_EXCEPTION;
    }
    dval_t dv = dval_undef();
    int found = 0;
    int rc = mds_tbl_get(o->st, rs, rl, cs, cl, &dv, &found);
    JS_FreeCString(ctx, rs);
    JS_FreeCString(ctx, cs);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Table.get");
    return found ? mds_dval_to_js(ctx, o->st, dv) : JS_UNDEFINED;
}

static JSValue mds_tbl_has_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_tbl_cid, 0, "Table.has");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "Table.has: row and col required");
    size_t rl = 0u, cl = 0u;
    const char* rs = JS_ToCStringLen(ctx, &rl, argv[0]);
    if (!rs)
        return JS_EXCEPTION;
    const char* cs = JS_ToCStringLen(ctx, &cl, argv[1]);
    if (!cs) {
        JS_FreeCString(ctx, rs);
        return JS_EXCEPTION;
    }
    int found = 0;
    int rc = mds_tbl_get(o->st, rs, rl, cs, cl, NULL, &found);
    JS_FreeCString(ctx, rs);
    JS_FreeCString(ctx, cs);
    return rc == MDS_OK ? JS_NewBool(ctx, found) : mds_js_throw(ctx, rc, "Table.has");
}

static JSValue mds_tbl_del_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_tbl_cid, 1, "Table.delete");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "Table.delete: row and col required");
    size_t rl = 0u, cl = 0u;
    const char* rs = JS_ToCStringLen(ctx, &rl, argv[0]);
    if (!rs)
        return JS_EXCEPTION;
    const char* cs = JS_ToCStringLen(ctx, &cl, argv[1]);
    if (!cs) {
        JS_FreeCString(ctx, rs);
        return JS_EXCEPTION;
    }
    int ex = 0;
    int rc = mds_tbl_del(o->st, rs, rl, cs, cl, &ex);
    JS_FreeCString(ctx, rs);
    JS_FreeCString(ctx, cs);
    return rc == MDS_OK ? JS_NewBool(ctx, ex) : mds_js_throw(ctx, rc, "Table.delete");
}

typedef struct {
    JSContext* ctx;
    JSValue arr;
    uint32_t idx;
    int mode;
    const char* filter;
    size_t flen;
} mds_tbl_col_t;

static int mds_tbl_visit(mds_store_t* st, dval_t k, dval_t v, void* udata)
{
    mds_tbl_col_t* c = (mds_tbl_col_t*)udata;
    uint8_t* raw = NULL;
    size_t raw_len = 0u;
    int rc = dval_read_payload(st, k, &raw, &raw_len);
    if (rc != MDS_OK)
        return rc;
    const char* rs = NULL;
    const char* cs = NULL;
    size_t rl = 0u, cl = 0u;
    rc = mds_tbl_decode_key(raw, raw_len, &rs, &rl, &cs, &cl);
    if (rc != MDS_OK) {
        free(raw);
        return rc;
    }
    if (c->mode == 1 && (rl != c->flen || (rl > 0u && memcmp(rs, c->filter, rl) != 0))) {
        free(raw);
        return 0;
    }
    if (c->mode == 2 && (cl != c->flen || (cl > 0u && memcmp(cs, c->filter, cl) != 0))) {
        free(raw);
        return 0;
    }
    JSValue vv = mds_dval_to_js(c->ctx, st, v);
    if (JS_IsException(vv)) {
        free(raw);
        return MDS_ERR_OOM;
    }
    JSValue tup = JS_NewArray(c->ctx);
    if (JS_IsException(tup)) {
        JS_FreeValue(c->ctx, vv);
        free(raw);
        return MDS_ERR_OOM;
    }
    if (c->mode == 0) {
        JS_SetPropertyUint32(c->ctx, tup, 0, JS_NewStringLen(c->ctx, rs, rl));
        JS_SetPropertyUint32(c->ctx, tup, 1, JS_NewStringLen(c->ctx, cs, cl));
        JS_SetPropertyUint32(c->ctx, tup, 2, vv);
    } else if (c->mode == 1) {
        JS_SetPropertyUint32(c->ctx, tup, 0, JS_NewStringLen(c->ctx, cs, cl));
        JS_SetPropertyUint32(c->ctx, tup, 1, vv);
    } else {
        JS_SetPropertyUint32(c->ctx, tup, 0, JS_NewStringLen(c->ctx, rs, rl));
        JS_SetPropertyUint32(c->ctx, tup, 1, vv);
    }
    free(raw);
    JS_SetPropertyUint32(c->ctx, c->arr, c->idx++, tup);
    return 0;
}

static JSValue mds_tbl_row_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_tbl_cid, 0, "Table.row");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Table.row: row required");
    size_t fl = 0u;
    const char* fs = JS_ToCStringLen(ctx, &fl, argv[0]);
    if (!fs)
        return JS_EXCEPTION;
    mds_tbl_col_t col = { ctx, JS_NewArray(ctx), 0u, 1, fs, fl };
    if (JS_IsException(col.arr)) {
        JS_FreeCString(ctx, fs);
        return JS_EXCEPTION;
    }
    int rc = mds_ehash_foreach(o->st, mds_tbl_visit, &col);
    JS_FreeCString(ctx, fs);
    if (rc != MDS_OK) {
        JS_FreeValue(ctx, col.arr);
        return JS_HasException(ctx) ? JS_EXCEPTION : mds_js_throw(ctx, rc, "Table.row");
    }
    return col.arr;
}

static JSValue mds_tbl_col_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_tbl_cid, 0, "Table.column");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Table.column: col required");
    size_t fl = 0u;
    const char* fs = JS_ToCStringLen(ctx, &fl, argv[0]);
    if (!fs)
        return JS_EXCEPTION;
    mds_tbl_col_t col = { ctx, JS_NewArray(ctx), 0u, 2, fs, fl };
    if (JS_IsException(col.arr)) {
        JS_FreeCString(ctx, fs);
        return JS_EXCEPTION;
    }
    int rc = mds_ehash_foreach(o->st, mds_tbl_visit, &col);
    JS_FreeCString(ctx, fs);
    if (rc != MDS_OK) {
        JS_FreeValue(ctx, col.arr);
        return JS_HasException(ctx) ? JS_EXCEPTION : mds_js_throw(ctx, rc, "Table.column");
    }
    return col.arr;
}

static JSValue mds_tbl_cells_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_tbl_cid, 0, "Table.cells");
    if (!o)
        return JS_EXCEPTION;
    mds_tbl_col_t col = { ctx, JS_NewArray(ctx), 0u, 0, NULL, 0u };
    if (JS_IsException(col.arr))
        return JS_EXCEPTION;
    int rc = mds_ehash_foreach(o->st, mds_tbl_visit, &col);
    if (rc != MDS_OK) {
        JS_FreeValue(ctx, col.arr);
        return JS_HasException(ctx) ? JS_EXCEPTION : mds_js_throw(ctx, rc, "Table.cells");
    }
    return col.arr;
}

static JSValue mds_tbl_clear_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_tbl_cid, 1, "Table.clear");
    if (!o)
        return JS_EXCEPTION;
    int rc = mds_tbl_clear(o->st);
    return rc == MDS_OK ? JS_UNDEFINED : mds_js_throw(ctx, rc, "Table.clear");
}

static JSValue mds_tbl_size_get(JSContext* ctx, JSValueConst tv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_tbl_cid, 0, "Table");
    if (!o)
        return JS_EXCEPTION;
    return JS_NewFloat64(ctx, (double)mds_tbl_size(o->st));
}

static JSValue mds_tbl_persist_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_tbl_cid, "Table.persist");
}
static JSValue mds_tbl_verify_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_tbl_cid, "Table.verify");
}
static JSValue mds_tbl_evict_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_tbl_cid, "Table.evictCold");
}
static JSValue mds_tbl_compact_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_tbl_cid, "Table.compact");
}
static JSValue mds_tbl_stats_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_tbl_cid, "Table.stats");
}

static const JSCFunctionListEntry mds_tbl_proto[] = {
    JS_CFUNC_DEF("put", 3, mds_tbl_put_fn),
    JS_CFUNC_DEF("get", 2, mds_tbl_get_fn),
    JS_CFUNC_DEF("has", 2, mds_tbl_has_fn),
    JS_CFUNC_DEF("delete", 2, mds_tbl_del_fn),
    JS_CFUNC_DEF("row", 1, mds_tbl_row_fn),
    JS_CFUNC_DEF("column", 1, mds_tbl_col_fn),
    JS_CFUNC_DEF("cells", 0, mds_tbl_cells_fn),
    JS_CFUNC_DEF("clear", 0, mds_tbl_clear_fn),
    JS_CFUNC_DEF("persist", 1, mds_tbl_persist_fn),
    JS_CFUNC_DEF("verify", 0, mds_tbl_verify_fn),
    JS_CFUNC_DEF("evictCold", 0, mds_tbl_evict_fn),
    JS_CFUNC_DEF("compact", 0, mds_tbl_compact_fn),
    JS_CFUNC_DEF("stats", 0, mds_tbl_stats_fn),
    JS_CGETSET_DEF("size", mds_tbl_size_get, NULL),
};

static const JSCFunctionListEntry mds_tbl_static[] = {
    JS_CFUNC_DEF("open", 2, mds_tbl_open_fn),
};

static JSClassDef mds_lru_cls = { "LRU", .finalizer = dyn_res_finalizer };
static JSClassDef mds_mset_cls = { "Multiset", .finalizer = dyn_res_finalizer };
static JSClassDef mds_mmap_cls = { "Multimap", .finalizer = dyn_res_finalizer };
static JSClassDef mds_bmap_cls = { "BiMap", .finalizer = dyn_res_finalizer };
static JSClassDef mds_tbl_cls = { "Table", .finalizer = dyn_res_finalizer };

int mds_hashds_register(JSContext* ctx, JSModuleDef* m)
{
    if (dyn_register_class_static(ctx, m, &mds_lru_cid, &mds_lru_cls,
            mds_lru_proto, countof(mds_lru_proto), mds_lru_static, countof(mds_lru_static),
            mds_lru_ctor, "LRU") < 0)
        return -1;
    if (dyn_register_class_static(ctx, m, &mds_mset_cid, &mds_mset_cls,
            mds_mset_proto, countof(mds_mset_proto), mds_mset_static, countof(mds_mset_static),
            mds_mset_ctor, "Multiset") < 0)
        return -1;
    if (dyn_register_class_static(ctx, m, &mds_mmap_cid, &mds_mmap_cls,
            mds_mmap_proto, countof(mds_mmap_proto), mds_mmap_static, countof(mds_mmap_static),
            mds_mmap_ctor, "Multimap") < 0)
        return -1;
    if (dyn_register_class_static(ctx, m, &mds_bmap_cid, &mds_bmap_cls,
            mds_bmap_proto, countof(mds_bmap_proto), mds_bmap_static, countof(mds_bmap_static),
            mds_bmap_ctor, "BiMap") < 0)
        return -1;
    if (dyn_register_class_static(ctx, m, &mds_tbl_cid, &mds_tbl_cls,
            mds_tbl_proto, countof(mds_tbl_proto), mds_tbl_static, countof(mds_tbl_static),
            mds_tbl_ctor, "Table") < 0)
        return -1;
    return 0;
}

#endif
