#include "mmapds-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

#include "core/mmapds/mds-lru.h"
#include "core/mmapds/mds-hashds.h"

MDS_DEFINE_VAL_STORE_OPS(mds_lru_ops, lru, mds_lru_compact(s));
MDS_DEFINE_VAL_STORE_OPS(mds_mset_ops, hd, mds_mset_compact(s));
MDS_DEFINE_VAL_STORE_OPS(mds_mmap_ops, hd, mds_mmap_compact(s));
MDS_DEFINE_VAL_STORE_OPS(mds_bmap_ops, hd, mds_bmap_compact(s));
MDS_DEFINE_VAL_STORE_OPS(mds_tbl_ops, hd, mds_tbl_compact(s));
static int mds_lru_val_open(void* st) { return mds_lru_validate_open((lru_store_t*)st); }
static int mds_mset_val_open(void* st) { return mds_mset_validate_open((hd_store_t*)st); }
static int mds_mmap_val_open(void* st) { return mds_mmap_validate_open((hd_store_t*)st); }
static int mds_bmap_val_open(void* st) { return mds_bmap_validate_open((hd_store_t*)st); }
static int mds_tbl_val_open(void* st) { return mds_tbl_validate_open((hd_store_t*)st); }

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

static inline void lru_store_val_unpin(lru_store_t* st, uint64_t epoch)
{
    lru_store_val_unpin_only(st, epoch);
    if (lru_store_val_has_retired(st))
        lru_store_val_sweep(st, 0);
}

static inline void hd_store_val_unpin(hd_store_t* st, uint64_t epoch)
{
    hd_store_val_unpin_only(st, epoch);
    if (hd_store_val_has_retired(st))
        hd_store_val_sweep(st, 0);
}

// =========================================================================
// LRU
// =========================================================================

static JSValue mds_lru_key_to_js(JSContext* ctx, lru_store_t* st, lru_dval_t dv)
{
    if (lru_dval_tag(dv) == (uint8_t)MDS_VAL_BYTES_REF) {
        uint8_t* buf = NULL;
        size_t len = 0u;
        int rc = lru_dval_read_payload(st, dv, &buf, &len);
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
    return mds_lru_ops_dval_to_js(ctx, st, dv);
}

static JSValue mds_lru_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc != 1 || !JS_IsObject(argv[0]) || JS_IsNull(argv[0]) || JS_IsArray(ctx, argv[0]) || JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "LRU: options object with capacity is required");
    uint64_t ttl_ms = 0u;
    uint64_t max_size = 0u;
    uint32_t flags = 0u;
    mds_opts_t opts;
    const char* path_hold = NULL;
    JSValue path_val = JS_UNDEFINED;
    if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &path_hold, &path_val, "LRU") < 0)
        return JS_EXCEPTION;

    JSValue cv = mds_js_get_own_prop(ctx, argv[0], "capacity");
    if (JS_IsException(cv)) {
        mds_js_release_opts(ctx, path_hold, path_val);
        return JS_EXCEPTION;
    }
    double cap_d = 0.0;
    if (!JS_IsNumber(cv) || JS_ToFloat64(ctx, &cap_d, cv) < 0 || !isfinite(cap_d)
        || cap_d != floor(cap_d) || cap_d < 1.0 || cap_d > 16777216.0) {
        JS_FreeValue(ctx, cv);
        mds_js_release_opts(ctx, path_hold, path_val);
        return JS_ThrowRangeError(ctx, "LRU: capacity must be an integer in 1..16777216");
    }
    JS_FreeValue(ctx, cv);
    uint32_t cap = (uint32_t)cap_d;

    JSValue tv = mds_js_get_own_prop(ctx, argv[0], "ttlMs");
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

    JSValue mv = mds_js_get_own_prop(ctx, argv[0], "maxSize");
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

    JSValue sv = mds_js_get_own_prop(ctx, argv[0], "allowStale");
    if (JS_IsException(sv)) {
        mds_js_release_opts(ctx, path_hold, path_val);
        return JS_EXCEPTION;
    }
    if (!JS_IsUndefined(sv)) {
        if (!JS_IsBool(sv)) {
            JS_FreeValue(ctx, sv);
            mds_js_release_opts(ctx, path_hold, path_val);
            return JS_ThrowTypeError(ctx, "LRU: allowStale must be a boolean");
        }
        if (JS_ToBool(ctx, sv) > 0)
            flags |= MDS_LRU_FLAG_ALLOW_STALE;
    }
    JS_FreeValue(ctx, sv);

    JSValue uv = mds_js_get_own_prop(ctx, argv[0], "updateAgeOnGet");
    if (JS_IsException(uv)) {
        mds_js_release_opts(ctx, path_hold, path_val);
        return JS_EXCEPTION;
    }
    if (!JS_IsUndefined(uv)) {
        if (!JS_IsBool(uv)) {
            JS_FreeValue(ctx, uv);
            mds_js_release_opts(ctx, path_hold, path_val);
            return JS_ThrowTypeError(ctx, "LRU: updateAgeOnGet must be a boolean");
        }
        if (JS_ToBool(ctx, uv) > 0)
            flags |= MDS_LRU_FLAG_UPDATE_AGE;
    }
    JS_FreeValue(ctx, uv);

    lru_store_t* st = NULL;
    int rc = mds_lru_ops_create_st(MDS_KIND_LRU, &opts, &st);
    mds_js_release_opts(ctx, path_hold, path_val);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "LRU");
    rc = mds_lru_init(st, cap, ttl_ms, max_size, flags);
    if (rc != MDS_OK) {
        (void)lru_store_close(st);
        return mds_js_throw(ctx, rc, "LRU");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)lru_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_lru_ops;
    obj->kind = MDS_KIND_LRU;
    return dyn_res_wrap(ctx, new_target, mds_lru_cid, obj, mds_js_common_dispose);
}

static JSValue mds_lru_open_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_LRU, mds_lru_cid, &mds_lru_ops, mds_lru_ops_open_st, mds_lru_val_open, "LRU.open");
}

typedef struct {
    mds_lru_key_t k;
    const char* cstr;
    uint8_t big_buf[9];
    uint8_t pad0[7];
} mds_lru_lkey_hold_t;

_Static_assert(sizeof(mds_lru_lkey_hold_t) == 64, "mds_lru_lkey_hold_t 64 bytes");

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
        h->k.num_dv = lru_dval_f64(d);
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
    lru_dval_t val = lru_dval_undef();
    int found = 0;
    int release_val = 0;
    int rc = mds_lru_get(o->st, &kh.k, mds_now_ms(), 1, &val, &found, &release_val);
    mds_lru_key_unborrow(ctx, &kh);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "LRU.get");
    if (!found)
        return JS_UNDEFINED;
    JSValue res = mds_lru_ops_dval_to_js(ctx, o->st, val);
    if (release_val && lru_dval_is_ref(val))
        mds_lru_release_val(o->st, val);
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
    lru_dval_t val = lru_dval_undef();
    int found = 0;
    int rc = mds_lru_get(o->st, &kh.k, mds_now_ms(), 0, &val, &found, NULL);
    mds_lru_key_unborrow(ctx, &kh);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "LRU.peek");
    return found ? mds_lru_ops_dval_to_js(ctx, o->st, val) : JS_UNDEFINED;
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
    lru_dval_t val = lru_dval_undef();
    if (mds_lru_ops_js_to_dval(ctx, o->st, mds_lru_blob_part_ptr(o->st), vv, &val) < 0) {
        mds_lru_key_unborrow(ctx, &kh);
        return JS_EXCEPTION;
    }
    lru_dval_t key = lru_dval_undef();
    int krc = MDS_OK;
    if (kh.k.kind == (uint8_t)MDS_VAL_F64)
        key = kh.k.num_dv;
    else if (kh.k.kind == (uint8_t)MDS_VAL_BYTES_REF)
        krc = lru_dval_make_bytes(o->st, mds_lru_blob_part_ptr(o->st), kh.k.raw, kh.k.len, &key);
    else
        krc = lru_dval_make_str(o->st, mds_lru_blob_part_ptr(o->st), (const char*)kh.k.raw, kh.k.len, &key);
    mds_lru_key_unborrow(ctx, &kh);
    if (krc != MDS_OK) {
        mds_lru_release_val(o->st, val);
        return mds_js_throw(ctx, krc, who);
    }
    // mds_lru_put takes full ownership of key & val on all return paths (no double-free!)
    int rc = mds_lru_put(o->st, key, val, mds_now_ms(), has_ttl, ttl_ms, entry_size, NULL, NULL);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, who);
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
        static const char* const set_keys[] = { "ttl", "size" };
        if (!JS_IsObject(argv[2]) || JS_IsArray(ctx, argv[2]) || JS_IsFunction(ctx, argv[2]))
            return JS_ThrowTypeError(ctx, "LRU.set: options must be an object");
        if (dyn_opts_strict(ctx, argv[2], set_keys, (int)countof(set_keys)) < 0)
            return JS_EXCEPTION;
        JSValue tv0 = mds_js_get_own_prop(ctx, argv[2], "ttl");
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
        JSValue sv0 = mds_js_get_own_prop(ctx, argv[2], "size");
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
    uint64_t pin = lru_store_val_pin(o->st);
    if (pin == 0u) {
        free(items);
        return JS_ThrowOutOfMemory(ctx);
    }
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) {
        lru_store_val_unpin(o->st, pin);
        free(items);
        return JS_EXCEPTION;
    }
    for (size_t i = 0u; i < n; i++) {
        JSValue elem;
        if (mode == 0) {
            JSValue k = mds_lru_key_to_js(ctx, o->st, items[i].key);
            if (JS_IsException(k)) {
                elem = JS_EXCEPTION;
            } else {
                JSValue v = mds_lru_ops_dval_to_js(ctx, o->st, items[i].val);
                if (JS_IsException(v)) {
                    JS_FreeValue(ctx, k);
                    elem = JS_EXCEPTION;
                } else {
                    elem = JS_NewArray(ctx);
                    if (JS_IsException(elem)) {
                        JS_FreeValue(ctx, k);
                        JS_FreeValue(ctx, v);
                    } else if (JS_DefinePropertyValueUint32(ctx, elem, 0, k, JS_PROP_C_W_E) < 0) {
                        JS_FreeValue(ctx, v);
                        JS_FreeValue(ctx, elem);
                        elem = JS_EXCEPTION;
                    } else if (JS_DefinePropertyValueUint32(ctx, elem, 1, v, JS_PROP_C_W_E) < 0) {
                        JS_FreeValue(ctx, elem);
                        elem = JS_EXCEPTION;
                    }
                }
            }
        } else if (mode == 1) {
            elem = mds_lru_key_to_js(ctx, o->st, items[i].key);
        } else {
            elem = mds_lru_ops_dval_to_js(ctx, o->st, items[i].val);
        }
        if (JS_IsException(elem) || JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, elem, JS_PROP_C_W_E) < 0) {
            lru_store_val_unpin(o->st, pin);
            free(items);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    lru_store_val_unpin(o->st, pin);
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
    const mds_lru_smeta_t* sm = (const mds_lru_smeta_t*)lru_store_smeta_const(o->st);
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
    if (JS_DefinePropertyValueStr(ctx, st, "hits", JS_NewFloat64(ctx, (double)sm->hits), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, st, "misses", JS_NewFloat64(ctx, (double)sm->misses), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, st, "evictions", JS_NewFloat64(ctx, (double)sm->evictions), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, st, "expired", JS_NewFloat64(ctx, (double)sm->expired), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, st, "size", JS_NewUint32(ctx, sm->size), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, st, "capacity", JS_NewUint32(ctx, sm->capacity), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, st);
        return JS_EXCEPTION;
    }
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
    JS_CFUNC_DEF("open", 1, mds_lru_open_fn),
};

// =========================================================================
// Multiset
// =========================================================================

static JSValue mds_mset_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "Multiset: expected a single options object");
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc >= 1 && mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "Multiset") < 0)
        return JS_EXCEPTION;
    if (argc < 1)
        memset(&opts, 0, sizeof(opts));
    hd_store_t* st = NULL;
    int rc = mds_mset_ops_create_st(MDS_KIND_MULTISET, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Multiset");
    rc = mds_mset_init(st);
    if (rc != MDS_OK) {
        (void)hd_store_close(st);
        return mds_js_throw(ctx, rc, "Multiset");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)hd_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_mset_ops;
    obj->kind = MDS_KIND_MULTISET;
    return dyn_res_wrap(ctx, new_target, mds_mset_cid, obj, mds_js_common_dispose);
}

static JSValue mds_mset_open_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_MULTISET, mds_mset_cid, &mds_mset_ops, mds_mset_ops_open_st, mds_mset_val_open, "Multiset.open");
}

static int mds_parse_u64_count(JSContext* ctx, JSValueConst v, uint64_t def_val, int has_arg, uint64_t* out, const char* who)
{
    if (!has_arg || JS_IsUndefined(v)) {
        *out = def_val;
        return 0;
    }
    double d = 0.0;
    if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) < 0 || !isfinite(d) || d < 0.0
        || d != floor(d) || d > 9007199254740991.0) {
        JS_ThrowRangeError(ctx, "%s: count must be a non-negative safe integer", who);
        return -1;
    }
    *out = (uint64_t)d;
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

// Snapshot-safe raw ehash collector (copies bucket-local keys/vals before JS allocation)
typedef struct {
    size_t koff;
    size_t voff;
    uint32_t klen;
    uint32_t vlen;
    uint8_t ktag;
    uint8_t vtag;
    uint8_t has_vlocal;
    uint8_t pad0;
    uint32_t pad1;
    hd_dval_t val;
} mds_eh_snap_item_t;

_Static_assert(sizeof(mds_eh_snap_item_t) == 48, "mds_eh_snap_item_t 48 bytes");

typedef struct {
    mds_eh_snap_item_t* items;
    size_t n;
    size_t cap;
    uint8_t* buf;
    size_t bused;
    size_t bcap;
    int filter_ktag_str;
    int tbl_mode;
    const char* tbl_filter;
    size_t tbl_flen;
} mds_eh_snap_t;

static void mds_eh_snap_free(mds_eh_snap_t* s)
{
    free(s->items);
    free(s->buf);
    memset(s, 0, sizeof(*s));
}

static int mds_eh_snap_append_bytes(mds_eh_snap_t* s, const uint8_t* p, size_t len, size_t* out_off)
{
    *out_off = s->bused;
    if (len == 0u)
        return MDS_OK;
    if (s->bused > SIZE_MAX - len)
        return MDS_ERR_OOM;
    if (s->bused + len > s->bcap) {
        size_t nc = s->bcap ? s->bcap : 256u;
        while (nc < s->bused + len) {
            if (nc > (SIZE_MAX >> 1))
                return MDS_ERR_OOM;
            nc <<= 1;
        }
        uint8_t* nb = s->buf ? (uint8_t*)realloc(s->buf, nc) : (uint8_t*)malloc(nc);
        if (!nb)
            return MDS_ERR_OOM;
        s->buf = nb;
        s->bcap = nc;
    }
    memcpy(s->buf + s->bused, p, len);
    s->bused += len;
    return MDS_OK;
}

static int mds_eh_snap_visit(hd_store_t* st, uint8_t ktag, const uint8_t* kdata, size_t klen,
    hd_dval_t val, const uint8_t* vlocal, size_t vlen, uint8_t vtag, void* udata)
{
    (void)st;
    mds_eh_snap_t* s = (mds_eh_snap_t*)udata;
    if (s->filter_ktag_str && ktag != (uint8_t)MDS_VAL_STR_INLINE && ktag != (uint8_t)MDS_VAL_STR_REF)
        return 0;
    if (s->tbl_mode > 0) {
        const char* rs = NULL;
        const char* cs = NULL;
        size_t rl = 0u, cl = 0u;
        int rc = mds_tbl_decode_key(kdata, klen, &rs, &rl, &cs, &cl);
        if (rc != MDS_OK)
            return rc;
        if (s->tbl_mode == 1 && (rl != s->tbl_flen || (rl > 0u && memcmp(rs, s->tbl_filter, rl) != 0)))
            return 0;
        if (s->tbl_mode == 2 && (cl != s->tbl_flen || (cl > 0u && memcmp(cs, s->tbl_filter, cl) != 0)))
            return 0;
    }
    if (klen > UINT32_MAX || (vlocal && vlen > UINT32_MAX))
        return MDS_ERR_CORRUPT;
    if (s->n == s->cap) {
        size_t nc = s->cap ? (s->cap << 1) : 64u;
        if (nc > SIZE_MAX / sizeof(mds_eh_snap_item_t))
            return MDS_ERR_OOM;
        mds_eh_snap_item_t* ni = s->items ? (mds_eh_snap_item_t*)realloc(s->items, nc * sizeof(mds_eh_snap_item_t))
                                          : (mds_eh_snap_item_t*)malloc(nc * sizeof(mds_eh_snap_item_t));
        if (!ni)
            return MDS_ERR_OOM;
        s->items = ni;
        s->cap = nc;
    }
    size_t koff = 0u;
    int rc = mds_eh_snap_append_bytes(s, kdata, klen, &koff);
    if (rc != MDS_OK)
        return rc;
    size_t voff = 0u;
    if (vlocal) {
        rc = mds_eh_snap_append_bytes(s, vlocal, vlen, &voff);
        if (rc != MDS_OK)
            return rc;
    }
    mds_eh_snap_item_t* it = &s->items[s->n++];
    it->koff = koff;
    it->voff = voff;
    it->klen = (uint32_t)klen;
    it->vlen = vlocal ? (uint32_t)vlen : 0u;
    it->ktag = ktag;
    it->vtag = vtag;
    it->has_vlocal = vlocal ? 1u : 0u;
    it->pad0 = 0u;
    it->pad1 = 0u;
    it->val = val;
    return 0;
}

static JSValue mds_eh_snap_val_to_js(JSContext* ctx, hd_store_t* st, const mds_eh_snap_t* s, const mds_eh_snap_item_t* it)
{
    if (it->has_vlocal) {
        const uint8_t* vp = it->vlen ? (s->buf + it->voff) : (const uint8_t*)"";
        if (it->vtag == (uint8_t)MDS_VAL_BYTES_REF)
            return dyn_nat_u8_copy(ctx, vp, it->vlen);
        return JS_NewStringLen(ctx, (const char*)vp, it->vlen);
    }
    return mds_mset_ops_dval_to_js(ctx, st, it->val);
}

static JSValue mds_mset_list_impl(JSContext* ctx, JSValueConst tv, int with_val, const char* who)
{
    MDS_GET_OBJ(o, ctx, tv, mds_mset_cid, 0, who);
    if (!o)
        return JS_EXCEPTION;
    mds_eh_snap_t snap;
    memset(&snap, 0, sizeof(snap));
    int rc = mds_ehash_foreach_raw(o->st, mds_eh_snap_visit, &snap);
    if (rc != MDS_OK) {
        mds_eh_snap_free(&snap);
        return mds_js_throw(ctx, rc, who);
    }
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) {
        mds_eh_snap_free(&snap);
        return JS_EXCEPTION;
    }
    for (size_t i = 0u; i < snap.n; i++) {
        const mds_eh_snap_item_t* it = &snap.items[i];
        JSValue ks = JS_NewStringLen(ctx, it->klen ? (const char*)(snap.buf + it->koff) : "", it->klen);
        if (JS_IsException(ks)) {
            mds_eh_snap_free(&snap);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        JSValue elem = ks;
        if (with_val) {
            JSValue pair = JS_NewArray(ctx);
            if (JS_IsException(pair)) {
                JS_FreeValue(ctx, ks);
                mds_eh_snap_free(&snap);
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
            if (JS_DefinePropertyValueUint32(ctx, pair, 0, ks, JS_PROP_C_W_E) < 0
                || JS_DefinePropertyValueUint32(ctx, pair, 1, JS_NewFloat64(ctx, (double)it->val.hi), JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, pair);
                mds_eh_snap_free(&snap);
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
            elem = pair;
        }
        if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, elem, JS_PROP_C_W_E) < 0) {
            mds_eh_snap_free(&snap);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    mds_eh_snap_free(&snap);
    return arr;
}

static JSValue mds_mset_elements_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_mset_list_impl(ctx, tv, 0, "Multiset.elementSet");
}

static JSValue mds_mset_entries_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_mset_list_impl(ctx, tv, 1, "Multiset.entrySet");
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
    JS_CFUNC_DEF("open", 1, mds_mset_open_fn),
};

// =========================================================================
// Multimap
// =========================================================================

static JSValue mds_mmap_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "Multimap: expected a single options object");
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc >= 1 && mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "Multimap") < 0)
        return JS_EXCEPTION;
    if (argc < 1)
        memset(&opts, 0, sizeof(opts));
    hd_store_t* st = NULL;
    int rc = mds_mset_ops_create_st(MDS_KIND_MULTIMAP, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Multimap");
    rc = mds_mmap_init(st);
    if (rc != MDS_OK) {
        (void)hd_store_close(st);
        return mds_js_throw(ctx, rc, "Multimap");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)hd_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_mmap_ops;
    obj->kind = MDS_KIND_MULTIMAP;
    return dyn_res_wrap(ctx, new_target, mds_mmap_cid, obj, mds_js_common_dispose);
}

static JSValue mds_mmap_open_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_MULTIMAP, mds_mmap_cid, &mds_mmap_ops, mds_mmap_ops_open_st, mds_mmap_val_open, "Multimap.open");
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
    hd_dval_t dv = hd_dval_undef();
    if (mds_mset_ops_js_to_dval(ctx, o->st, mds_ehash_blob_part_ptr(o->st), argv[1], &dv) < 0) {
        JS_FreeCString(ctx, ks);
        return JS_EXCEPTION;
    }
    int rc = mds_mmap_put(o->st, ks, kl, dv);
    JS_FreeCString(ctx, ks);
    if (rc != MDS_OK) {
        mds_ehash_release_ext_val(o->st, dv);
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
    hd_dval_t* vals = NULL;
    size_t n = 0u;
    int rc = mds_mmap_get(o->st, ks, kl, &vals, &n);
    JS_FreeCString(ctx, ks);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Multimap.get");
    uint64_t pin = hd_store_val_pin(o->st);
    if (pin == 0u) {
        free(vals);
        return JS_ThrowOutOfMemory(ctx);
    }
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) {
        hd_store_val_unpin(o->st, pin);
        free(vals);
        return JS_EXCEPTION;
    }
    for (size_t i = 0u; i < n; i++) {
        JSValue v = mds_mset_ops_dval_to_js(ctx, o->st, vals[i]);
        if (JS_IsException(v) || JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, v, JS_PROP_C_W_E) < 0) {
            hd_store_val_unpin(o->st, pin);
            free(vals);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    hd_store_val_unpin(o->st, pin);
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
    hd_dval_t dv = hd_dval_undef();
    int found = 0;
    int rc = mds_mmap_remove_at(o->st, ks, kl, (uint32_t)idx, &dv, &found);
    JS_FreeCString(ctx, ks);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Multimap.removeAt");
    if (!found)
        return JS_UNDEFINED;
    JSValue res = mds_mset_ops_dval_to_js(ctx, o->st, dv);
    mds_ehash_release_ext_val(o->st, dv);
    return res;
}

static JSValue mds_mmap_keys_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_mmap_cid, 0, "Multimap.keys");
    if (!o)
        return JS_EXCEPTION;
    mds_eh_snap_t snap;
    memset(&snap, 0, sizeof(snap));
    int rc = mds_ehash_foreach_raw(o->st, mds_eh_snap_visit, &snap);
    if (rc != MDS_OK) {
        mds_eh_snap_free(&snap);
        return mds_js_throw(ctx, rc, "Multimap.keys");
    }
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) {
        mds_eh_snap_free(&snap);
        return JS_EXCEPTION;
    }
    for (size_t i = 0u; i < snap.n; i++) {
        const mds_eh_snap_item_t* it = &snap.items[i];
        JSValue ks = JS_NewStringLen(ctx, it->klen ? (const char*)(snap.buf + it->koff) : "", it->klen);
        if (JS_IsException(ks) || JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, ks, JS_PROP_C_W_E) < 0) {
            mds_eh_snap_free(&snap);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    mds_eh_snap_free(&snap);
    return arr;
}

static JSValue mds_mmap_entries_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_mmap_cid, 0, "Multimap.entries");
    if (!o)
        return JS_EXCEPTION;
    mds_eh_snap_t snap;
    memset(&snap, 0, sizeof(snap));
    int rc = mds_ehash_foreach_raw(o->st, mds_eh_snap_visit, &snap);
    if (rc != MDS_OK) {
        mds_eh_snap_free(&snap);
        return mds_js_throw(ctx, rc, "Multimap.entries");
    }
    if (snap.n == 0u) {
        mds_eh_snap_free(&snap);
        return JS_NewArray(ctx);
    }
    // Materialize ALL chains into a flat snapshot BEFORE any JS allocation (blocks re-entrant mutation!)
    hd_dval_t* all_vals = NULL;
    size_t* offs = (size_t*)malloc(snap.n * sizeof(size_t));
    size_t* cnts = (size_t*)malloc(snap.n * sizeof(size_t));
    if (!offs || !cnts) {
        free(offs);
        free(cnts);
        mds_eh_snap_free(&snap);
        return JS_ThrowOutOfMemory(ctx);
    }
    size_t tot_vals = 0u, val_cap = 0u;
    for (size_t i = 0u; i < snap.n; i++) {
        hd_dval_t* chain = NULL;
        size_t n = 0u;
        rc = mds_mmap_read_chain(o->st, snap.items[i].val, &chain, &n);
        if (rc != MDS_OK) {
            free(chain);
            free(all_vals);
            free(offs);
            free(cnts);
            mds_eh_snap_free(&snap);
            return mds_js_throw(ctx, rc, "Multimap.entries");
        }
        offs[i] = tot_vals;
        cnts[i] = n;
        if (n > 0u) {
            if (tot_vals > SIZE_MAX - n || (tot_vals + n) > SIZE_MAX / sizeof(hd_dval_t)) {
                free(chain);
                free(all_vals);
                free(offs);
                free(cnts);
                mds_eh_snap_free(&snap);
                return JS_ThrowOutOfMemory(ctx);
            }
            if (tot_vals + n > val_cap) {
                size_t nc = val_cap ? val_cap : 64u;
                while (nc < tot_vals + n) {
                    if (nc > (SIZE_MAX >> 1) / sizeof(hd_dval_t)) {
                        free(chain);
                        free(all_vals);
                        free(offs);
                        free(cnts);
                        mds_eh_snap_free(&snap);
                        return JS_ThrowOutOfMemory(ctx);
                    }
                    nc <<= 1;
                }
                hd_dval_t* nv = all_vals ? (hd_dval_t*)realloc(all_vals, nc * sizeof(hd_dval_t))
                                      : (hd_dval_t*)malloc(nc * sizeof(hd_dval_t));
                if (!nv) {
                    free(chain);
                    free(all_vals);
                    free(offs);
                    free(cnts);
                    mds_eh_snap_free(&snap);
                    return JS_ThrowOutOfMemory(ctx);
                }
                all_vals = nv;
                val_cap = nc;
            }
            memcpy(all_vals + tot_vals, chain, n * sizeof(hd_dval_t));
            tot_vals += n;
        }
        free(chain);
    }

    uint64_t pin = hd_store_val_pin(o->st);
    if (pin == 0u) {
        free(all_vals);
        free(offs);
        free(cnts);
        mds_eh_snap_free(&snap);
        return JS_ThrowOutOfMemory(ctx);
    }
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) {
        hd_store_val_unpin(o->st, pin);
        free(all_vals);
        free(offs);
        free(cnts);
        mds_eh_snap_free(&snap);
        return JS_EXCEPTION;
    }
    uint32_t out_idx = 0u;
    for (size_t i = 0u; i < snap.n; i++) {
        const mds_eh_snap_item_t* it = &snap.items[i];
        JSValue ks = JS_NewStringLen(ctx, it->klen ? (const char*)(snap.buf + it->koff) : "", it->klen);
        if (JS_IsException(ks)) {
            hd_store_val_unpin(o->st, pin);
            free(all_vals);
            free(offs);
            free(cnts);
            mds_eh_snap_free(&snap);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        size_t base = offs[i];
        size_t n = cnts[i];
        for (size_t j = 0u; j < n; j++) {
            JSValue vv = mds_mset_ops_dval_to_js(ctx, o->st, all_vals[base + j]);
            if (JS_IsException(vv)) {
                JS_FreeValue(ctx, ks);
                hd_store_val_unpin(o->st, pin);
                free(all_vals);
                free(offs);
                free(cnts);
                mds_eh_snap_free(&snap);
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
            JSValue pair = JS_NewArray(ctx);
            if (JS_IsException(pair)) {
                JS_FreeValue(ctx, vv);
                JS_FreeValue(ctx, ks);
                hd_store_val_unpin(o->st, pin);
                free(all_vals);
                free(offs);
                free(cnts);
                mds_eh_snap_free(&snap);
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
            if (JS_DefinePropertyValueUint32(ctx, pair, 0, JS_DupValue(ctx, ks), JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, vv);
                JS_FreeValue(ctx, pair);
                JS_FreeValue(ctx, ks);
                hd_store_val_unpin(o->st, pin);
                free(all_vals);
                free(offs);
                free(cnts);
                mds_eh_snap_free(&snap);
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
            if (JS_DefinePropertyValueUint32(ctx, pair, 1, vv, JS_PROP_C_W_E) < 0
                || JS_DefinePropertyValueUint32(ctx, arr, out_idx++, pair, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, ks);
                hd_store_val_unpin(o->st, pin);
                free(all_vals);
                free(offs);
                free(cnts);
                mds_eh_snap_free(&snap);
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
        }
        JS_FreeValue(ctx, ks);
    }
    hd_store_val_unpin(o->st, pin);
    free(all_vals);
    free(offs);
    free(cnts);
    mds_eh_snap_free(&snap);
    return arr;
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
    JS_CFUNC_DEF("open", 1, mds_mmap_open_fn),
};

// =========================================================================
// BiMap
// =========================================================================

static JSValue mds_bmap_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "BiMap: expected a single options object");
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc >= 1 && mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "BiMap") < 0)
        return JS_EXCEPTION;
    if (argc < 1)
        memset(&opts, 0, sizeof(opts));
    hd_store_t* st = NULL;
    int rc = mds_mset_ops_create_st(MDS_KIND_BIMAP, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "BiMap");
    rc = mds_bmap_init(st);
    if (rc != MDS_OK) {
        (void)hd_store_close(st);
        return mds_js_throw(ctx, rc, "BiMap");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)hd_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_bmap_ops;
    obj->kind = MDS_KIND_BIMAP;
    return dyn_res_wrap(ctx, new_target, mds_bmap_cid, obj, mds_js_common_dispose);
}

static JSValue mds_bmap_open_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_BIMAP, mds_bmap_cid, &mds_bmap_ops, mds_bmap_ops_open_st, mds_bmap_val_open, "BiMap.open");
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
    char stk[MDS_EH_LOCAL_MAX];
    const char* vp = NULL;
    size_t vl = 0u;
    char* owned = NULL;
    int found = 0;
    int rc = mds_bmap_get_str(o->st, ks, kl, stk, &vp, &vl, &owned, &found);
    JS_FreeCString(ctx, ks);
    if (rc != MDS_OK) {
        free(owned);
        return mds_js_throw(ctx, rc, "BiMap.get");
    }
    if (!found) {
        free(owned);
        return JS_UNDEFINED;
    }
    JSValue res = JS_NewStringLen(ctx, vp ? vp : "", vl);
    free(owned);
    return res;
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
    char stk[MDS_EH_LOCAL_MAX];
    const char* kp = NULL;
    size_t kl = 0u;
    char* owned = NULL;
    int found = 0;
    int rc = mds_bmap_key_of_str(o->st, vs, vl, stk, &kp, &kl, &owned, &found);
    JS_FreeCString(ctx, vs);
    if (rc != MDS_OK) {
        free(owned);
        return mds_js_throw(ctx, rc, "BiMap.keyOf");
    }
    if (!found) {
        free(owned);
        return JS_UNDEFINED;
    }
    JSValue res = JS_NewStringLen(ctx, kp ? kp : "", kl);
    free(owned);
    return res;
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

static JSValue mds_bmap_entries_impl(JSContext* ctx, JSValueConst tv, int inverse, const char* who)
{
    MDS_GET_OBJ(o, ctx, tv, mds_bmap_cid, 0, who);
    if (!o)
        return JS_EXCEPTION;
    mds_eh_snap_t snap;
    memset(&snap, 0, sizeof(snap));
    snap.filter_ktag_str = 1;
    int rc = mds_ehash_foreach_raw(o->st, mds_eh_snap_visit, &snap);
    if (rc != MDS_OK) {
        mds_eh_snap_free(&snap);
        return mds_js_throw(ctx, rc, who);
    }
    uint64_t pin = hd_store_val_pin(o->st);
    if (pin == 0u) {
        mds_eh_snap_free(&snap);
        return JS_ThrowOutOfMemory(ctx);
    }
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) {
        hd_store_val_unpin(o->st, pin);
        mds_eh_snap_free(&snap);
        return JS_EXCEPTION;
    }
    for (size_t i = 0u; i < snap.n; i++) {
        const mds_eh_snap_item_t* it = &snap.items[i];
        JSValue ks = JS_NewStringLen(ctx, it->klen ? (const char*)(snap.buf + it->koff) : "", it->klen);
        if (JS_IsException(ks)) {
            hd_store_val_unpin(o->st, pin);
            mds_eh_snap_free(&snap);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        JSValue vs = mds_eh_snap_val_to_js(ctx, o->st, &snap, it);
        if (JS_IsException(vs)) {
            JS_FreeValue(ctx, ks);
            hd_store_val_unpin(o->st, pin);
            mds_eh_snap_free(&snap);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        JSValue pair = JS_NewArray(ctx);
        if (JS_IsException(pair)) {
            JS_FreeValue(ctx, ks);
            JS_FreeValue(ctx, vs);
            hd_store_val_unpin(o->st, pin);
            mds_eh_snap_free(&snap);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        JSValue p0 = inverse ? vs : ks;
        JSValue p1 = inverse ? ks : vs;
        if (JS_DefinePropertyValueUint32(ctx, pair, 0, p0, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, p1);
            JS_FreeValue(ctx, pair);
            hd_store_val_unpin(o->st, pin);
            mds_eh_snap_free(&snap);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, pair, 1, p1, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, pair);
            hd_store_val_unpin(o->st, pin);
            mds_eh_snap_free(&snap);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, pair, JS_PROP_C_W_E) < 0) {
            hd_store_val_unpin(o->st, pin);
            mds_eh_snap_free(&snap);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    hd_store_val_unpin(o->st, pin);
    mds_eh_snap_free(&snap);
    return arr;
}

static JSValue mds_bmap_entries_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_bmap_entries_impl(ctx, tv, 0, "BiMap.entries");
}

static JSValue mds_bmap_inv_entries_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_bmap_entries_impl(ctx, tv, 1, "BiMap.inverseEntries");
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
    JS_CFUNC_DEF("open", 1, mds_bmap_open_fn),
};

// =========================================================================
// Table
// =========================================================================

static JSValue mds_tbl_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "Table: expected a single options object");
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc >= 1 && mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "Table") < 0)
        return JS_EXCEPTION;
    if (argc < 1)
        memset(&opts, 0, sizeof(opts));
    hd_store_t* st = NULL;
    int rc = mds_mset_ops_create_st(MDS_KIND_TABLE, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Table");
    rc = mds_tbl_init(st);
    if (rc != MDS_OK) {
        (void)hd_store_close(st);
        return mds_js_throw(ctx, rc, "Table");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)hd_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_tbl_ops;
    obj->kind = MDS_KIND_TABLE;
    return dyn_res_wrap(ctx, new_target, mds_tbl_cid, obj, mds_js_common_dispose);
}

static JSValue mds_tbl_open_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_TABLE, mds_tbl_cid, &mds_tbl_ops, mds_tbl_ops_open_st, mds_tbl_val_open, "Table.open");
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
    // Fast inline bucket-arena path for string values (0 global blob allocs for <=128B!)
    if (JS_IsString(argv[2])) {
        size_t vl = 0u;
        const char* vs = JS_ToCStringLen(ctx, &vl, argv[2]);
        if (!vs) {
            JS_FreeCString(ctx, rs);
            JS_FreeCString(ctx, cs);
            return JS_EXCEPTION;
        }
        int rc = mds_tbl_put_str(o->st, rs, rl, cs, cl, vs, vl);
        JS_FreeCString(ctx, vs);
        JS_FreeCString(ctx, rs);
        JS_FreeCString(ctx, cs);
        return rc == MDS_OK ? JS_DupValue(ctx, tv) : mds_js_throw(ctx, rc, "Table.put");
    }
    hd_dval_t dv = hd_dval_undef();
    if (mds_mset_ops_js_to_dval(ctx, o->st, mds_ehash_blob_part_ptr(o->st), argv[2], &dv) < 0) {
        JS_FreeCString(ctx, rs);
        JS_FreeCString(ctx, cs);
        return JS_EXCEPTION;
    }
    int rc = mds_tbl_put(o->st, rs, rl, cs, cl, dv);
    JS_FreeCString(ctx, rs);
    JS_FreeCString(ctx, cs);
    if (rc != MDS_OK) {
        if (hd_dval_is_ref(dv))
            hd_dval_release(o->st, dv);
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
    hd_dval_t dv = hd_dval_undef();
    uint8_t lbuf[MDS_EH_LOCAL_MAX];
    size_t llen = 0u;
    uint8_t ltag = 0u;
    int found = 0;
    int rc = mds_tbl_get_val(o->st, rs, rl, cs, cl, &dv, lbuf, sizeof(lbuf), &llen, &ltag, &found);
    JS_FreeCString(ctx, rs);
    JS_FreeCString(ctx, cs);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Table.get");
    if (!found)
        return JS_UNDEFINED;
    if (ltag != 0u) {
        if (ltag == (uint8_t)MDS_VAL_BYTES_REF)
            return dyn_nat_u8_copy(ctx, lbuf, llen);
        return JS_NewStringLen(ctx, (const char*)lbuf, llen);
    }
    return mds_mset_ops_dval_to_js(ctx, o->st, dv);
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

static JSValue mds_tbl_list_impl(JSContext* ctx, JSValueConst tv, int mode, const char* filter, size_t flen, const char* who)
{
    MDS_GET_OBJ(o, ctx, tv, mds_tbl_cid, 0, who);
    if (!o)
        return JS_EXCEPTION;
    mds_eh_snap_t snap;
    memset(&snap, 0, sizeof(snap));
    snap.tbl_mode = mode;
    snap.tbl_filter = filter;
    snap.tbl_flen = flen;
    int rc = mds_ehash_foreach_raw(o->st, mds_eh_snap_visit, &snap);
    if (rc != MDS_OK) {
        mds_eh_snap_free(&snap);
        return mds_js_throw(ctx, rc, who);
    }
    uint64_t pin = hd_store_val_pin(o->st);
    if (pin == 0u) {
        mds_eh_snap_free(&snap);
        return JS_ThrowOutOfMemory(ctx);
    }
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) {
        hd_store_val_unpin(o->st, pin);
        mds_eh_snap_free(&snap);
        return JS_EXCEPTION;
    }
    for (size_t i = 0u; i < snap.n; i++) {
        const mds_eh_snap_item_t* it = &snap.items[i];
        const char* rs = NULL;
        const char* cs = NULL;
        size_t rl = 0u, cl = 0u;
        rc = mds_tbl_decode_key(it->klen ? (snap.buf + it->koff) : NULL, it->klen, &rs, &rl, &cs, &cl);
        if (rc != MDS_OK) {
            hd_store_val_unpin(o->st, pin);
            mds_eh_snap_free(&snap);
            JS_FreeValue(ctx, arr);
            return mds_js_throw(ctx, rc, who);
        }
        JSValue vv = mds_eh_snap_val_to_js(ctx, o->st, &snap, it);
        if (JS_IsException(vv)) {
            hd_store_val_unpin(o->st, pin);
            mds_eh_snap_free(&snap);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        JSValue tup = JS_NewArray(ctx);
        if (JS_IsException(tup)) {
            JS_FreeValue(ctx, vv);
            hd_store_val_unpin(o->st, pin);
            mds_eh_snap_free(&snap);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        int err = 0;
        if (mode == 0) {
            JSValue rjs = JS_NewStringLen(ctx, rs, rl);
            JSValue cjs = JS_NewStringLen(ctx, cs, cl);
            if (JS_IsException(rjs) || JS_IsException(cjs)) {
                JS_FreeValue(ctx, rjs);
                JS_FreeValue(ctx, cjs);
                JS_FreeValue(ctx, vv);
                JS_FreeValue(ctx, tup);
                err = 1;
            } else if (JS_DefinePropertyValueUint32(ctx, tup, 0, rjs, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, cjs);
                JS_FreeValue(ctx, vv);
                JS_FreeValue(ctx, tup);
                err = 1;
            } else if (JS_DefinePropertyValueUint32(ctx, tup, 1, cjs, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, vv);
                JS_FreeValue(ctx, tup);
                err = 1;
            } else if (JS_DefinePropertyValueUint32(ctx, tup, 2, vv, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, tup);
                err = 1;
            } else if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, tup, JS_PROP_C_W_E) < 0) {
                err = 1;
            }
        } else {
            JSValue sjs = JS_NewStringLen(ctx, mode == 1 ? cs : rs, mode == 1 ? cl : rl);
            if (JS_IsException(sjs)) {
                JS_FreeValue(ctx, vv);
                JS_FreeValue(ctx, tup);
                err = 1;
            } else if (JS_DefinePropertyValueUint32(ctx, tup, 0, sjs, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, vv);
                JS_FreeValue(ctx, tup);
                err = 1;
            } else if (JS_DefinePropertyValueUint32(ctx, tup, 1, vv, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, tup);
                err = 1;
            } else if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, tup, JS_PROP_C_W_E) < 0) {
                err = 1;
            }
        }
        if (err) {
            hd_store_val_unpin(o->st, pin);
            mds_eh_snap_free(&snap);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    hd_store_val_unpin(o->st, pin);
    mds_eh_snap_free(&snap);
    return arr;
}

static JSValue mds_tbl_row_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Table.row: row required");
    size_t fl = 0u;
    const char* fs = JS_ToCStringLen(ctx, &fl, argv[0]);
    if (!fs)
        return JS_EXCEPTION;
    JSValue res = mds_tbl_list_impl(ctx, tv, 1, fs, fl, "Table.row");
    JS_FreeCString(ctx, fs);
    return res;
}

static JSValue mds_tbl_col_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Table.column: col required");
    size_t fl = 0u;
    const char* fs = JS_ToCStringLen(ctx, &fl, argv[0]);
    if (!fs)
        return JS_EXCEPTION;
    JSValue res = mds_tbl_list_impl(ctx, tv, 2, fs, fl, "Table.column");
    JS_FreeCString(ctx, fs);
    return res;
}

static JSValue mds_tbl_cells_fn(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_tbl_list_impl(ctx, tv, 0, NULL, 0u, "Table.cells");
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
    JS_CFUNC_DEF("open", 1, mds_tbl_open_fn),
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
