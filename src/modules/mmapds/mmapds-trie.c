#include "mmapds-internal.h"
#include "core/dyn-netipk.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

#include "core/mmapds/mds-trie.h"

MDS_DEFINE_VAL_STORE_OPS(mds_tr_ops, tr, mds_trie_compact(s));
static int mds_tr_ops_val_open(void* st) { return mds_trie_validate_open((tr_store_t*)st); }

#include <stdlib.h>

static JSClassID mds_trie_cid;
static JSClassID mds_pat_cid;

static int mds_tr_key_bytes(JSContext* ctx, JSValueConst val, int bytes_mode, uint8_t** out_buf, size_t* out_len,
    const char* who)
{
    *out_buf = NULL;
    *out_len = 0u;
    if (bytes_mode) {
        DynTaView tv;
        if (dyn_ta_view(ctx, val, DYN_TA_U8 | DYN_TA_NO_SAB, who, "key", &tv) < 0)
            return -1;
        uint8_t* c = (uint8_t*)malloc(tv.bytes ? tv.bytes : 1u);
        if (!c) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        if (tv.bytes > 0u)
            memcpy(c, tv.base, tv.bytes);
        *out_buf = c;
        *out_len = tv.bytes;
        return 0;
    }
    if (!JS_IsString(val)) {
        JS_ThrowTypeError(ctx, "%s: expected string key", who);
        return -1;
    }
    size_t slen = 0;
    const char* s = JS_ToCStringLen(ctx, &slen, val);
    if (!s)
        return -1;
    uint8_t* c = (uint8_t*)malloc(slen ? slen : 1u);
    if (!c) {
        JS_FreeCString(ctx, s);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    if (slen > 0u)
        memcpy(c, s, slen);
    JS_FreeCString(ctx, s);
    *out_buf = c;
    *out_len = slen;
    return 0;
}

static size_t mds_encode_cidr_bits(const NetAddr* a, int bits, uint8_t out[129])
{
    out[0] = a->is4 ? 4u : 6u;
    for (int i = 0; i < bits; i++)
        out[1 + i] = (uint8_t)((a->b[i >> 3] >> (7 - (i & 7))) & 1u);
    return (size_t)(1 + bits);
}

// ============================================================================
// Trie (UTF-8 string set)
// ============================================================================

static JSValue mds_trie_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "Trie: expected a single options object");
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc > 0) {
        if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "Trie") < 0)
            return JS_EXCEPTION;
    } else {
        memset(&opts, 0, sizeof(opts));
    }
    tr_store_t* st = NULL;
    int rc = mds_tr_ops_create_st(MDS_KIND_TRIE, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Trie");
    rc = mds_trie_init(st, 0u);
    if (rc != MDS_OK) {
        (void)tr_store_close(st);
        return mds_js_throw(ctx, rc, "Trie");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)tr_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_tr_ops;
    obj->kind = MDS_KIND_TRIE;
    return dyn_res_wrap(ctx, new_target, mds_trie_cid, obj, mds_js_common_dispose);
}

static JSValue mds_trie_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_TRIE, mds_trie_cid, &mds_tr_ops, mds_tr_ops_open_st, mds_tr_ops_val_open, "Trie.open");
}

static JSValue mds_trie_str_op(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    const char* who = magic == 0 ? "Trie.insert" : magic == 1 ? "Trie.has"
        : magic == 2 ? "Trie.delete" : magic == 3 ? "Trie.hasPrefix" : "Trie.longestPrefix";
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "%s: string required", who);
    MDS_GET_OBJ(o, ctx, tv, mds_trie_cid, magic == 0 || magic == 2, who);
    if (!o)
        return JS_EXCEPTION;
    size_t len = 0;
    const char* s = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!s)
        return JS_EXCEPTION;
    int rc = MDS_OK;
    if (magic == 0) {
        rc = mds_trie_set(o->st, 0, (const uint8_t*)s, len, tr_dval_bool(1));
        JS_FreeCString(ctx, s);
        if (rc != MDS_OK)
            return mds_js_throw(ctx, rc, who);
        return JS_DupValue(ctx, tv);
    }
    if (magic == 4) {
        size_t mlen = 0;
        int found = 0;
        rc = mds_trie_longest_prefix(o->st, 0, (const uint8_t*)s, len, &mlen, NULL, &found);
        JSValue res = (rc == MDS_OK) ? JS_NewStringLenWtf8(ctx, s, found ? mlen : 0u) : JS_UNDEFINED;
        JS_FreeCString(ctx, s);
        if (rc != MDS_OK)
            return mds_js_throw(ctx, rc, who);
        return res;
    }
    int flag = 0;
    if (magic == 1)
        rc = mds_trie_get(o->st, 0, (const uint8_t*)s, len, NULL, &flag);
    else if (magic == 2)
        rc = mds_trie_delete(o->st, 0, (const uint8_t*)s, len, &flag);
    else
        rc = mds_trie_has_prefix(o->st, (const uint8_t*)s, len, &flag);
    JS_FreeCString(ctx, s);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, who);
    return JS_NewBool(ctx, flag);
}

typedef struct {
    int is_patricia;
    int bytes_mode;
    uint8_t* pfx;
    size_t plen;
    mds_trie_entry_t* entries;
    size_t n;
} mds_tr_pfx_ud_t;

static void mds_tr_pfx_work(mds_async_job_t* j)
{
    mds_tr_pfx_ud_t* u = (mds_tr_pfx_ud_t*)j->udata;
    j->err = mds_trie_with_prefix(j->obj->st, u->pfx, u->plen, &u->entries, &u->n);
}

static JSValue mds_tr_pfx_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_tr_pfx_ud_t* u = (mds_tr_pfx_ud_t*)j->udata;
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return arr;
    for (size_t i = 0; i < u->n; i++) {
        JSValue k = u->bytes_mode
            ? mds_js_copy_ta(ctx, u->entries[i].key, u->entries[i].key_len, "Uint8Array")
            : JS_NewStringLenWtf8(ctx, (const char*)u->entries[i].key, u->entries[i].key_len);
        if (JS_IsException(k)) {
            JS_FreeValue(ctx, arr);
            return k;
        }
        if (!u->is_patricia) {
            if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, k, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
        } else {
            JSValue pv = mds_tr_ops_dval_to_js(ctx, j->obj->st, u->entries[i].val);
            if (JS_IsException(pv)) {
                JS_FreeValue(ctx, k);
                JS_FreeValue(ctx, arr);
                return pv;
            }
            JSValue pair = JS_NewArray(ctx);
            if (JS_IsException(pair)) {
                JS_FreeValue(ctx, k);
                JS_FreeValue(ctx, pv);
                JS_FreeValue(ctx, arr);
                return pair;
            }
            if (JS_DefinePropertyValueUint32(ctx, pair, 0, k, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, pv);
                JS_FreeValue(ctx, pair);
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
            if (JS_DefinePropertyValueUint32(ctx, pair, 1, pv, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, pair);
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
            if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, pair, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
        }
    }
    return arr;
}

static void mds_tr_pfx_free(mds_async_job_t* j)
{
    mds_tr_pfx_ud_t* u = (mds_tr_pfx_ud_t*)j->udata;
    free(u->pfx);
    mds_trie_entries_free(u->entries, u->n);
    free(u);
}

static JSValue mds_trie_kwp_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    uint8_t* pfx = NULL;
    size_t plen = 0u;
    if (argc > 0 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        if (mds_tr_key_bytes(ctx, argv[0], 0, &pfx, &plen, "Trie.keysWithPrefix") < 0)
            return JS_EXCEPTION;
    }
    mds_tr_pfx_ud_t* u = (mds_tr_pfx_ud_t*)calloc(1, sizeof(*u));
    if (!u) {
        free(pfx);
        return JS_ThrowOutOfMemory(ctx);
    }
    u->pfx = pfx;
    u->plen = plen;
    return mds_js_submit_job(ctx, tv, mds_trie_cid, 0, mds_tr_pfx_work, mds_tr_pfx_finish,
        mds_tr_pfx_free, u, "Trie.keysWithPrefix");
}

static JSValue mds_trie_clear_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_trie_cid, 1, "Trie.clear");
    if (!o)
        return JS_EXCEPTION;
    int rc = mds_trie_clear(o->st);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "Trie.clear");
    return JS_UNDEFINED;
}

static JSValue mds_trie_size_js(JSContext* ctx, JSValueConst tv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_trie_cid, 0, "Trie.size");
    if (!o)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, (int64_t)mds_trie_size(o->st));
}

static JSValue mds_trie_persist(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_trie_cid, "Trie.persist");
}
static JSValue mds_trie_verify(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_trie_cid, "Trie.verify");
}
static JSValue mds_trie_evict(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_trie_cid, "Trie.evictCold");
}
static JSValue mds_trie_compact_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_trie_cid, "Trie.compact");
}
static JSValue mds_trie_stats(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_trie_cid, "Trie.mmapStats");
}

static const JSCFunctionListEntry mds_trie_proto[] = {
    JS_CGETSET_DEF("size", mds_trie_size_js, NULL),
    JS_CFUNC_MAGIC_DEF("insert", 1, mds_trie_str_op, 0),
    JS_CFUNC_MAGIC_DEF("has", 1, mds_trie_str_op, 1),
    JS_CFUNC_MAGIC_DEF("delete", 1, mds_trie_str_op, 2),
    JS_CFUNC_MAGIC_DEF("hasPrefix", 1, mds_trie_str_op, 3),
    JS_CFUNC_MAGIC_DEF("longestPrefix", 1, mds_trie_str_op, 4),
    JS_CFUNC_DEF("keysWithPrefix", 1, mds_trie_kwp_js),
    JS_CFUNC_DEF("clear", 0, mds_trie_clear_js),
    JS_CFUNC_DEF("persist", 1, mds_trie_persist),
    JS_CFUNC_DEF("verify", 0, mds_trie_verify),
    JS_CFUNC_DEF("evictCold", 0, mds_trie_evict),
    JS_CFUNC_DEF("compact", 0, mds_trie_compact_js),
    JS_CFUNC_DEF("mmapStats", 0, mds_trie_stats),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "MmapTrie", JS_PROP_CONFIGURABLE),
};

static const JSCFunctionListEntry mds_trie_static[] = { JS_CFUNC_DEF("open", 1, mds_trie_open) };
static JSClassDef mds_trie_class = { "Trie", .finalizer = dyn_res_finalizer };

// ============================================================================
// PatriciaTrie (string / bytes / CIDR KV)
// ============================================================================

static JSValue mds_pat_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "PatriciaTrie: expected a single options object");
    uint32_t key_mode = 0u;
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc > 0 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "PatriciaTrie") < 0)
            return JS_EXCEPTION;
        JSValue kv = mds_js_get_own_prop(ctx, argv[0], "keys");
        if (JS_IsException(kv)) {
            mds_js_release_opts(ctx, ph, pv);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(kv)) {
            const char* ks = dyn_arg_cstr_nonul(ctx, kv, "PatriciaTrie", "keys");
            JS_FreeValue(ctx, kv);
            if (!ks) {
                mds_js_release_opts(ctx, ph, pv);
                return JS_EXCEPTION;
            }
            if (strcmp(ks, "bytes") == 0)
                key_mode = 1u;
            else if (strcmp(ks, "string") != 0) {
                JS_FreeCString(ctx, ks);
                mds_js_release_opts(ctx, ph, pv);
                return JS_ThrowTypeError(ctx, "PatriciaTrie: keys must be 'string' or 'bytes'");
            }
            JS_FreeCString(ctx, ks);
        } else {
            JS_FreeValue(ctx, kv);
        }
    } else {
        memset(&opts, 0, sizeof(opts));
    }

    tr_store_t* st = NULL;
    int rc = mds_tr_ops_create_st(MDS_KIND_PATRICIA, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "PatriciaTrie");
    rc = mds_trie_init(st, key_mode);
    if (rc != MDS_OK) {
        (void)tr_store_close(st);
        return mds_js_throw(ctx, rc, "PatriciaTrie");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)tr_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_tr_ops;
    obj->kind = MDS_KIND_PATRICIA;
    return dyn_res_wrap(ctx, new_target, mds_pat_cid, obj, mds_js_common_dispose);
}

static JSValue mds_pat_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_PATRICIA, mds_pat_cid, &mds_tr_ops, mds_tr_ops_open_st, mds_tr_ops_val_open, "PatriciaTrie.open");
}

static JSValue mds_pat_set_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_pat_cid, 1, "PatriciaTrie.set");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "PatriciaTrie.set: key and value required");
    int bm = ((const mds_trie_smeta_t*)tr_store_smeta_const(o->st))->key_mode == 1u;
    uint8_t* k = NULL;
    size_t klen = 0u;
    if (mds_tr_key_bytes(ctx, argv[0], bm, &k, &klen, "PatriciaTrie.set") < 0)
        return JS_EXCEPTION;
    tr_dval_t v = tr_dval_undef();
    if (mds_tr_ops_js_to_dval(ctx, o->st, mds_trie_blob_part_ptr(o->st), argv[1], &v) < 0) {
        free(k);
        return JS_EXCEPTION;
    }
    int rc = mds_trie_set(o->st, 0, k, klen, v);
    free(k);
    if (rc != MDS_OK) {
        if (tr_dval_is_ref(v))
            tr_dval_release(o->st, v);
        return mds_js_throw(ctx, rc, "PatriciaTrie.set");
    }
    return JS_DupValue(ctx, tv);
}

static JSValue mds_pat_get_has_del(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    const char* who = magic == 0 ? "PatriciaTrie.get" : magic == 1 ? "PatriciaTrie.has"
        : magic == 2 ? "PatriciaTrie.delete" : "PatriciaTrie.longestPrefix";
    MDS_GET_OBJ(o, ctx, tv, mds_pat_cid, magic == 2, who);
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "%s: key required", who);
    int bm = ((const mds_trie_smeta_t*)tr_store_smeta_const(o->st))->key_mode == 1u;
    uint8_t* k = NULL;
    size_t klen = 0u;
    if (mds_tr_key_bytes(ctx, argv[0], bm, &k, &klen, who) < 0)
        return JS_EXCEPTION;

    if (magic == 3) {
        size_t mlen = 0u;
        tr_dval_t v = tr_dval_undef();
        int found = 0;
        int rc = mds_trie_longest_prefix(o->st, 0, k, klen, &mlen, &v, &found);
        if (rc != MDS_OK) {
            free(k);
            return mds_js_throw(ctx, rc, who);
        }
        if (!found) {
            free(k);
            return JS_UNDEFINED;
        }
        JSValue pk = bm ? mds_js_copy_ta(ctx, k, mlen, "Uint8Array") : JS_NewStringLenWtf8(ctx, (const char*)k, mlen);
        free(k);
        if (JS_IsException(pk))
            return pk;
        JSValue pv = mds_tr_ops_dval_to_js(ctx, o->st, v);
        if (JS_IsException(pv)) {
            JS_FreeValue(ctx, pk);
            return pv;
        }
        JSValue pair = JS_NewArray(ctx);
        if (JS_IsException(pair)) {
            JS_FreeValue(ctx, pk);
            JS_FreeValue(ctx, pv);
            return pair;
        }
        if (JS_DefinePropertyValueUint32(ctx, pair, 0, pk, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, pv);
            JS_FreeValue(ctx, pair);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, pair, 1, pv, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, pair);
            return JS_EXCEPTION;
        }
        return pair;
    }

    int flag = 0;
    tr_dval_t v = tr_dval_undef();
    int rc = (magic == 2) ? mds_trie_delete(o->st, 0, k, klen, &flag)
                          : mds_trie_get(o->st, 0, k, klen, magic == 0 ? &v : NULL, &flag);
    free(k);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, who);
    if (magic == 0)
        return flag ? mds_tr_ops_dval_to_js(ctx, o->st, v) : JS_UNDEFINED;
    return JS_NewBool(ctx, flag);
}

static JSValue mds_pat_with_pfx_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_pat_cid, 0, "PatriciaTrie.withPrefix");
    if (!o)
        return JS_EXCEPTION;
    int bm = ((const mds_trie_smeta_t*)tr_store_smeta_const(o->st))->key_mode == 1u;
    uint8_t* pfx = NULL;
    size_t plen = 0u;
    if (argc > 0 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        if (mds_tr_key_bytes(ctx, argv[0], bm, &pfx, &plen, "PatriciaTrie.withPrefix") < 0)
            return JS_EXCEPTION;
    }
    mds_tr_pfx_ud_t* u = (mds_tr_pfx_ud_t*)calloc(1, sizeof(*u));
    if (!u) {
        free(pfx);
        return JS_ThrowOutOfMemory(ctx);
    }
    u->is_patricia = 1;
    u->bytes_mode = bm;
    u->pfx = pfx;
    u->plen = plen;
    return mds_js_submit_job(ctx, tv, mds_pat_cid, 0, mds_tr_pfx_work, mds_tr_pfx_finish,
        mds_tr_pfx_free, u, "PatriciaTrie.withPrefix");
}

static int mds_pat_parse_cidr(JSContext* ctx, JSValueConst v, uint8_t out[129], size_t* out_len, const char* who)
{
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "%s: CIDR string required", who);
        return -1;
    }
    size_t len = 0;
    const char* s = JS_ToCStringLen(ctx, &len, v);
    if (!s)
        return -1;
    NetAddr a;
    int bits = 0;
    int bad = 0;
    if (memchr(s, '/', len)) {
        bad = netipk_parse_prefix(s, len, &a, &bits);
    } else {
        bad = netipk_parse_addr(s, len, &a);
        bits = a.is4 ? 32 : 128;
    }
    JS_FreeCString(ctx, s);
    if (bad) {
        JS_ThrowRangeError(ctx, "%s: malformed CIDR or IP address", who);
        return -1;
    }
    *out_len = mds_encode_cidr_bits(&a, bits, out);
    return 0;
}

static JSValue mds_pat_cidr_op(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    const char* who = magic == 0 ? "PatriciaTrie.addCIDR" : magic == 1 ? "PatriciaTrie.matchIP"
                                                                       : "PatriciaTrie.deleteCIDR";
    MDS_GET_OBJ(o, ctx, tv, mds_pat_cid, magic != 1, who);
    if (!o)
        return JS_EXCEPTION;
    if (argc < (magic == 0 ? 2 : 1))
        return JS_ThrowTypeError(ctx, "%s: missing argument", who);

    uint8_t bits_buf[129];
    size_t blen = 0u;
    if (magic == 1) {
        if (!JS_IsString(argv[0]))
            return JS_ThrowTypeError(ctx, "%s: IP string required", who);
        size_t slen = 0;
        const char* s = JS_ToCStringLen(ctx, &slen, argv[0]);
        if (!s)
            return JS_EXCEPTION;
        NetAddr a;
        int bad = netipk_parse_addr(s, slen, &a);
        JS_FreeCString(ctx, s);
        if (bad)
            return JS_ThrowRangeError(ctx, "%s: malformed IP address", who);
        blen = mds_encode_cidr_bits(&a, a.is4 ? 32 : 128, bits_buf);
        tr_dval_t v = tr_dval_undef();
        int found = 0;
        int rc = mds_trie_longest_prefix(o->st, 1, bits_buf, blen, NULL, &v, &found);
        if (rc != MDS_OK)
            return mds_js_throw(ctx, rc, who);
        return found ? mds_tr_ops_dval_to_js(ctx, o->st, v) : JS_UNDEFINED;
    }
    if (mds_pat_parse_cidr(ctx, argv[0], bits_buf, &blen, who) < 0)
        return JS_EXCEPTION;
    if (magic == 0) {
        tr_dval_t v = tr_dval_undef();
        if (mds_tr_ops_js_to_dval(ctx, o->st, mds_trie_blob_part_ptr(o->st), argv[1], &v) < 0)
            return JS_EXCEPTION;
        int rc = mds_trie_set(o->st, 1, bits_buf, blen, v);
        if (rc != MDS_OK) {
            if (tr_dval_is_ref(v))
                tr_dval_release(o->st, v);
            return mds_js_throw(ctx, rc, who);
        }
        return JS_DupValue(ctx, tv);
    }
    int ex = 0;
    int rc = mds_trie_delete(o->st, 1, bits_buf, blen, &ex);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, who);
    return JS_NewBool(ctx, ex);
}

static JSValue mds_pat_size_js(JSContext* ctx, JSValueConst tv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_pat_cid, 0, "PatriciaTrie.size");
    if (!o)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, (int64_t)mds_trie_size(o->st));
}

static JSValue mds_pat_persist(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_pat_cid, "PatriciaTrie.persist");
}
static JSValue mds_pat_verify(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_pat_cid, "PatriciaTrie.verify");
}
static JSValue mds_pat_evict(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_pat_cid, "PatriciaTrie.evictCold");
}
static JSValue mds_pat_compact(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_pat_cid, "PatriciaTrie.compact");
}
static JSValue mds_pat_stats(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_pat_cid, "PatriciaTrie.mmapStats");
}

static const JSCFunctionListEntry mds_pat_proto[] = {
    JS_CGETSET_DEF("size", mds_pat_size_js, NULL),
    JS_CFUNC_DEF("set", 2, mds_pat_set_js),
    JS_CFUNC_MAGIC_DEF("get", 1, mds_pat_get_has_del, 0),
    JS_CFUNC_MAGIC_DEF("has", 1, mds_pat_get_has_del, 1),
    JS_CFUNC_MAGIC_DEF("delete", 1, mds_pat_get_has_del, 2),
    JS_CFUNC_MAGIC_DEF("longestPrefix", 1, mds_pat_get_has_del, 3),
    JS_CFUNC_DEF("withPrefix", 1, mds_pat_with_pfx_js),
    JS_CFUNC_MAGIC_DEF("addCIDR", 2, mds_pat_cidr_op, 0),
    JS_CFUNC_MAGIC_DEF("matchIP", 1, mds_pat_cidr_op, 1),
    JS_CFUNC_MAGIC_DEF("deleteCIDR", 1, mds_pat_cidr_op, 2),
    JS_CFUNC_DEF("persist", 1, mds_pat_persist),
    JS_CFUNC_DEF("verify", 0, mds_pat_verify),
    JS_CFUNC_DEF("evictCold", 0, mds_pat_evict),
    JS_CFUNC_DEF("compact", 0, mds_pat_compact),
    JS_CFUNC_DEF("mmapStats", 0, mds_pat_stats),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "MmapPatriciaTrie", JS_PROP_CONFIGURABLE),
};

static const JSCFunctionListEntry mds_pat_static[] = { JS_CFUNC_DEF("open", 1, mds_pat_open) };
static JSClassDef mds_pat_class = { "PatriciaTrie", .finalizer = dyn_res_finalizer };

int mds_trie_register(JSContext* ctx, JSModuleDef* m)
{
    if (dyn_register_class_static(ctx, m, &mds_trie_cid, &mds_trie_class,
            mds_trie_proto, countof(mds_trie_proto), mds_trie_static, countof(mds_trie_static),
            mds_trie_ctor, "Trie") < 0)
        return -1;
    return dyn_register_class_static(ctx, m, &mds_pat_cid, &mds_pat_class,
        mds_pat_proto, countof(mds_pat_proto), mds_pat_static, countof(mds_pat_static),
        mds_pat_ctor, "PatriciaTrie");
}

#endif
