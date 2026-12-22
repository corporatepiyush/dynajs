#include "mmapds-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

#include "core/mmapds/mds-suffix.h"

MDS_DEFINE_STORE_OPS_NOCOMPACT(mds_sa_ops, sa);
static int mds_sa_ops_val_open(void* st) { return mds_sa_validate_open((sa_store_t*)st); }

#include <stdlib.h>

static JSClassID mds_sa_cid;

static int mds_sa_extract_bytes(JSContext* ctx, JSValueConst val, uint8_t** out_buf, size_t* out_len,
    int* out_is_string, const char* who)
{
    *out_buf = NULL;
    *out_len = 0u;
    if (JS_IsString(val)) {
        size_t slen = 0;
        const char* s = JS_ToCStringLen(ctx, &slen, val);
        if (!s)
            return -1;
        uint8_t* copy = (uint8_t*)malloc(slen ? slen : 1u);
        if (!copy) {
            JS_FreeCString(ctx, s);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        if (slen > 0u)
            memcpy(copy, s, slen);
        JS_FreeCString(ctx, s);
        *out_buf = copy;
        *out_len = slen;
        if (out_is_string)
            *out_is_string = 1;
        return 0;
    }
    DynTaView tv;
    if (dyn_ta_view(ctx, val, DYN_TA_U8 | DYN_TA_NO_SAB, who, "input", &tv) < 0)
        return -1;
    uint8_t* copy = (uint8_t*)malloc(tv.bytes ? tv.bytes : 1u);
    if (!copy) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    if (tv.bytes > 0u)
        memcpy(copy, tv.base, tv.bytes);
    *out_buf = copy;
    *out_len = tv.bytes;
    if (out_is_string)
        *out_is_string = 0;
    return 0;
}

static JSValue mds_sa_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc != 1 || !JS_IsObject(argv[0]) || JS_IsNull(argv[0]) || JS_IsArray(ctx, argv[0]) || JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "SuffixArray: options object with text is required");
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    int build_bucket = 1;
    if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "SuffixArray") < 0)
        return JS_EXCEPTION;
    JSValue cv = mds_js_get_own_prop(ctx, argv[0], "cache");
    if (JS_IsException(cv)) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }
    if (!JS_IsUndefined(cv)) {
        if (!JS_IsBool(cv)) {
            JS_FreeValue(ctx, cv);
            mds_js_release_opts(ctx, ph, pv);
            return JS_ThrowTypeError(ctx, "SuffixArray: cache must be a boolean");
        }
        build_bucket = JS_ToBool(ctx, cv) ? 1 : 0;
    }
    JS_FreeValue(ctx, cv);

    JSValue tv = mds_js_get_own_prop(ctx, argv[0], "text");
    if (JS_IsException(tv)) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }
    if (JS_IsUndefined(tv)) {
        JS_FreeValue(ctx, tv);
        mds_js_release_opts(ctx, ph, pv);
        return JS_ThrowTypeError(ctx, "SuffixArray: options.text is required");
    }
    uint8_t* text = NULL;
    size_t len = 0;
    int is_str = 0;
    int erc = mds_sa_extract_bytes(ctx, tv, &text, &len, &is_str, "SuffixArray");
    JS_FreeValue(ctx, tv);
    if (erc < 0) {
        mds_js_release_opts(ctx, ph, pv);
        return JS_EXCEPTION;
    }

    sa_store_t* st = NULL;
    int rc = mds_sa_ops_create_st(MDS_KIND_SUFFIXARRAY, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK) {
        free(text);
        return mds_js_throw(ctx, rc, "SuffixArray");
    }
    rc = mds_sa_init(st, text, len, is_str, build_bucket);
    free(text);
    if (rc != MDS_OK) {
        (void)sa_store_close(st);
        return mds_js_throw(ctx, rc, "SuffixArray");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)sa_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_sa_ops;
    obj->kind = MDS_KIND_SUFFIXARRAY;
    return dyn_res_wrap(ctx, new_target, mds_sa_cid, obj, mds_js_common_dispose);
}

static JSValue mds_sa_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_SUFFIXARRAY, mds_sa_cid, &mds_sa_ops, mds_sa_ops_open_st, mds_sa_ops_val_open, "SuffixArray.open");
}

static JSValue mds_sa_count_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_sa_cid, 0, "SuffixArray.count");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "SuffixArray.count: pattern required");
    uint32_t cnt = 0;
    int rc;
    if (JS_IsString(argv[0])) {
        size_t slen = 0u;
        const char* s = JS_ToCStringLen(ctx, &slen, argv[0]);
        if (!s)
            return JS_EXCEPTION;
        rc = mds_sa_count(o->st, (const uint8_t*)s, slen, &cnt, NULL);
        JS_FreeCString(ctx, s);
    } else {
        DynTaView pv;
        if (dyn_ta_view(ctx, argv[0], DYN_TA_U8 | DYN_TA_NO_SAB, "SuffixArray.count", "input", &pv) < 0)
            return JS_EXCEPTION;
        rc = mds_sa_count(o->st, pv.base, pv.bytes, &cnt, NULL);
    }
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "SuffixArray.count");
    return JS_NewUint32(ctx, cnt);
}

typedef struct {
    uint32_t* arr;
    uint32_t len;
    int want_lcp;
} mds_sa_arr_ud_t;

static void mds_sa_arr_work(mds_async_job_t* j)
{
    mds_sa_arr_ud_t* u = (mds_sa_arr_ud_t*)j->udata;
    j->err = mds_sa_array(j->obj->st, u->want_lcp, &u->arr, &u->len);
}

static JSValue mds_sa_arr_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_sa_arr_ud_t* u = (mds_sa_arr_ud_t*)j->udata;
    uint32_t* a = u->arr;
    u->arr = NULL;
    return mds_js_take_ta(ctx, a, (size_t)u->len * sizeof(uint32_t), "Uint32Array");
}

static void mds_sa_arr_free(mds_async_job_t* j)
{
    mds_sa_arr_ud_t* u = (mds_sa_arr_ud_t*)j->udata;
    free(u->arr);
    free(u);
}

static JSValue mds_sa_arr_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    (void)argc;
    (void)argv;
    mds_sa_arr_ud_t* u = (mds_sa_arr_ud_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->want_lcp = magic;
    return mds_js_submit_job(ctx, tv, mds_sa_cid, 0, mds_sa_arr_work, mds_sa_arr_finish,
        mds_sa_arr_free, u, magic ? "SuffixArray.lcp" : "SuffixArray.array");
}

typedef struct {
    uint8_t* pat;
    size_t m;
    uint32_t* pos;
    uint32_t cnt;
    uint32_t pad0;
} mds_sa_find_ud_t;

static void mds_sa_find_work(mds_async_job_t* j)
{
    mds_sa_find_ud_t* u = (mds_sa_find_ud_t*)j->udata;
    j->err = mds_sa_find(j->obj->st, u->pat, u->m, &u->pos, &u->cnt);
}

static JSValue mds_sa_find_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_sa_find_ud_t* u = (mds_sa_find_ud_t*)j->udata;
    uint32_t* p = u->pos;
    u->pos = NULL;
    return mds_js_take_ta(ctx, p, (size_t)u->cnt * sizeof(uint32_t), "Uint32Array");
}

static void mds_sa_find_free(mds_async_job_t* j)
{
    mds_sa_find_ud_t* u = (mds_sa_find_ud_t*)j->udata;
    free(u->pat);
    free(u->pos);
    free(u);
}

static JSValue mds_sa_find_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "SuffixArray.find: pattern required");
    uint8_t* pat = NULL;
    size_t m = 0;
    if (mds_sa_extract_bytes(ctx, argv[0], &pat, &m, NULL, "SuffixArray.find") < 0)
        return JS_EXCEPTION;
    mds_sa_find_ud_t* u = (mds_sa_find_ud_t*)calloc(1, sizeof(*u));
    if (!u) {
        free(pat);
        return JS_ThrowOutOfMemory(ctx);
    }
    u->pat = pat;
    u->m = m;
    return mds_js_submit_job(ctx, tv, mds_sa_cid, 0, mds_sa_find_work, mds_sa_find_finish,
        mds_sa_find_free, u, "SuffixArray.find");
}

typedef struct {
    mds_key_batch_t batch;
    uint32_t* counts;
} mds_sa_cm_ud_t;

static void mds_sa_cm_work(mds_async_job_t* j)
{
    mds_sa_cm_ud_t* u = (mds_sa_cm_ud_t*)j->udata;
    u->counts = (uint32_t*)malloc((u->batch.n ? u->batch.n : 1u) * sizeof(uint32_t));
    if (!u->counts) {
        j->err = MDS_ERR_OOM;
        return;
    }
    j->err = mds_sa_count_many(j->obj->st, u->batch.data, u->batch.offs, u->batch.lens, u->batch.n, u->counts);
}

static JSValue mds_sa_cm_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_sa_cm_ud_t* u = (mds_sa_cm_ud_t*)j->udata;
    uint32_t* c = u->counts;
    u->counts = NULL;
    return mds_js_take_ta(ctx, c, u->batch.n * sizeof(uint32_t), "Uint32Array");
}

static void mds_sa_cm_free(mds_async_job_t* j)
{
    mds_sa_cm_ud_t* u = (mds_sa_cm_ud_t*)j->udata;
    mds_key_batch_free(&u->batch);
    free(u->counts);
    free(u);
}

static int mds_sa_extract_patterns(JSContext* ctx, JSValueConst arr, mds_key_batch_t* out, const char* who)
{
    memset(out, 0, sizeof(*out));
    if (!JS_IsArray(ctx, arr)) {
        JS_ThrowTypeError(ctx, "%s: patterns must be an array", who);
        return -1;
    }
    JSValue lv = JS_GetPropertyStr(ctx, arr, "length");
    uint32_t n32 = 0u;
    int lrc = JS_IsException(lv) ? -1 : JS_ToUint32(ctx, &n32, lv);
    JS_FreeValue(ctx, lv);
    if (lrc < 0)
        return -1;
    size_t n = (size_t)n32;
    if (n == 0u)
        return 0;
    if (n > (SIZE_MAX - 64u) / 16u || n > SIZE_MAX / sizeof(size_t)) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    out->offs = (size_t*)malloc(n * sizeof(size_t));
    out->lens = (uint32_t*)malloc(n * sizeof(uint32_t));
    if (!out->offs || !out->lens) {
        mds_key_batch_free(out);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    size_t cap = n * 16u + 64u;
    size_t used = 0u;
    out->data = (uint8_t*)malloc(cap);
    if (!out->data) {
        mds_key_batch_free(out);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    for (size_t i = 0; i < n; i++) {
        JSValue ev = JS_GetPropertyUint32(ctx, arr, (uint32_t)i);
        if (JS_IsException(ev)) {
            mds_key_batch_free(out);
            return -1;
        }
        const uint8_t* src_ptr = NULL;
        const char* cstr = NULL;
        size_t plen = 0u;
        if (JS_IsString(ev)) {
            cstr = JS_ToCStringLen(ctx, &plen, ev);
            if (!cstr) {
                JS_FreeValue(ctx, ev);
                mds_key_batch_free(out);
                return -1;
            }
            src_ptr = (const uint8_t*)cstr;
        } else {
            DynTaView pv;
            if (dyn_ta_view(ctx, ev, DYN_TA_U8 | DYN_TA_NO_SAB, who, "input", &pv) < 0) {
                JS_FreeValue(ctx, ev);
                mds_key_batch_free(out);
                return -1;
            }
            src_ptr = pv.base;
            plen = pv.bytes;
        }
        if (plen > UINT32_MAX || used + plen > cap) {
            if (plen > UINT32_MAX) {
                if (cstr)
                    JS_FreeCString(ctx, cstr);
                JS_FreeValue(ctx, ev);
                mds_key_batch_free(out);
                JS_ThrowRangeError(ctx, "%s: pattern too long", who);
                return -1;
            }
            size_t nc = cap ? cap : 64u;
            while (nc < used + plen) {
                if (nc > SIZE_MAX / 2u) {
                    if (cstr)
                        JS_FreeCString(ctx, cstr);
                    JS_FreeValue(ctx, ev);
                    mds_key_batch_free(out);
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                nc <<= 1;
            }
            uint8_t* nd = (uint8_t*)realloc(out->data, nc);
            if (!nd) {
                if (cstr)
                    JS_FreeCString(ctx, cstr);
                JS_FreeValue(ctx, ev);
                mds_key_batch_free(out);
                JS_ThrowOutOfMemory(ctx);
                return -1;
            }
            out->data = nd;
            cap = nc;
        }
        out->offs[i] = used;
        out->lens[i] = (uint32_t)plen;
        if (plen > 0u)
            memcpy(out->data + used, src_ptr, plen);
        if (cstr)
            JS_FreeCString(ctx, cstr);
        JS_FreeValue(ctx, ev);
        used += plen;
    }
    out->n = n;
    return 0;
}

static JSValue mds_sa_cm_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "SuffixArray.countMany: patterns required");
    mds_sa_cm_ud_t* u = (mds_sa_cm_ud_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    if (mds_sa_extract_patterns(ctx, argv[0], &u->batch, "SuffixArray.countMany") < 0) {
        free(u);
        return JS_EXCEPTION;
    }
    return mds_js_submit_job(ctx, tv, mds_sa_cid, 0, mds_sa_cm_work, mds_sa_cm_finish,
        mds_sa_cm_free, u, "SuffixArray.countMany");
}

static JSValue mds_sa_lr_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    MDS_GET_OBJ(o, ctx, tv, mds_sa_cid, 0, "SuffixArray.longestRepeat");
    if (!o)
        return JS_EXCEPTION;
    uint32_t st = 0, len = 0;
    int found = 0;
    int rc = mds_sa_longest_repeat(o->st, &st, &len, &found);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "SuffixArray.longestRepeat");
    if (!found)
        return JS_UNDEFINED;
    JSValue obj = JS_NewObject(ctx);
    if (JS_IsException(obj))
        return obj;
    if (JS_DefinePropertyValueStr(ctx, obj, "start", JS_NewUint32(ctx, st), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "length", JS_NewUint32(ctx, len), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

static JSValue mds_sa_len(JSContext* ctx, JSValueConst tv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_sa_cid, 0, "SuffixArray.length");
    if (!o)
        return JS_EXCEPTION;
    return JS_NewUint32(ctx, ((const mds_sa_smeta_t*)sa_store_smeta_const(o->st))->text_units);
}

static JSValue mds_sa_persist(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_sa_cid, "SuffixArray.persist");
}

static JSValue mds_sa_verify(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_sa_cid, "SuffixArray.verify");
}

static JSValue mds_sa_evict(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_sa_cid, "SuffixArray.evictCold");
}

static JSValue mds_sa_stats(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_sa_cid, "SuffixArray.mmapStats");
}

static const JSCFunctionListEntry mds_sa_proto[] = {
    JS_CGETSET_DEF("length", mds_sa_len, NULL),
    JS_CFUNC_DEF("count", 1, mds_sa_count_js),
    JS_CFUNC_DEF("countMany", 1, mds_sa_cm_js),
    JS_CFUNC_DEF("find", 1, mds_sa_find_js),
    JS_CFUNC_MAGIC_DEF("array", 0, mds_sa_arr_js, 0),
    JS_CFUNC_MAGIC_DEF("lcp", 0, mds_sa_arr_js, 1),
    JS_CFUNC_DEF("longestRepeat", 0, mds_sa_lr_js),
    JS_CFUNC_DEF("persist", 1, mds_sa_persist),
    JS_CFUNC_DEF("verify", 0, mds_sa_verify),
    JS_CFUNC_DEF("evictCold", 0, mds_sa_evict),
    JS_CFUNC_DEF("mmapStats", 0, mds_sa_stats),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "MmapSuffixArray", JS_PROP_CONFIGURABLE),
};

static const JSCFunctionListEntry mds_sa_static[] = {
    JS_CFUNC_DEF("open", 1, mds_sa_open),
};

static JSClassDef mds_sa_class = { "SuffixArray", .finalizer = dyn_res_finalizer };

int mds_suffix_register(JSContext* ctx, JSModuleDef* m)
{
    return dyn_register_class_static(ctx, m, &mds_sa_cid, &mds_sa_class,
        mds_sa_proto, countof(mds_sa_proto), mds_sa_static, countof(mds_sa_static),
        mds_sa_ctor, "SuffixArray");
}

#endif
