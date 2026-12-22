#include "mmapds-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

#include "core/mmapds/mds-invidx.h"

MDS_DEFINE_STORE_OPS(mds_inv_ops, inv, mds_inv_compact(s));
static int mds_inv_ops_val_open(void* st) { return mds_inv_validate_open((inv_store_t*)st); }

#include <math.h>
#include <stdlib.h>

static JSClassID mds_inv_cid;

static JSValue mds_inv_tokenize_static(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "InvertedIndex.tokenize: text string required");
    size_t len = 0;
    const char* s = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!s)
        return JS_EXCEPTION;
    char** toks = NULL;
    uint32_t* lens = NULL;
    size_t n = 0u;
    int rc = mds_inv_tokenize(s, len, &toks, &lens, &n);
    JS_FreeCString(ctx, s);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "InvertedIndex.tokenize");
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) {
        mds_inv_tokens_free(toks, lens, n);
        return arr;
    }
    for (size_t i = 0; i < n; i++) {
        if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, JS_NewStringLen(ctx, toks[i], lens[i]), JS_PROP_C_W_E) < 0) {
            mds_inv_tokens_free(toks, lens, n);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    mds_inv_tokens_free(toks, lens, n);
    return arr;
}

static JSValue mds_inv_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "InvertedIndex: expected a single options object");
    double k1 = 1.2, b = 0.75;
    mds_key_batch_t stops;
    memset(&stops, 0, sizeof(stops));
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;

    if (argc > 0 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "InvertedIndex") < 0)
            return JS_EXCEPTION;
        JSValue v = mds_js_get_own_prop(ctx, argv[0], "k1");
        if (JS_IsException(v))
            goto fail;
        if (!JS_IsUndefined(v)) {
            if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &k1, v) < 0 || !(k1 >= 0.0) || !isfinite(k1)) {
                JS_FreeValue(ctx, v);
                JS_ThrowRangeError(ctx, "InvertedIndex: k1 must be >= 0");
                goto fail;
            }
        }
        JS_FreeValue(ctx, v);

        v = mds_js_get_own_prop(ctx, argv[0], "b");
        if (JS_IsException(v))
            goto fail;
        if (!JS_IsUndefined(v)) {
            if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &b, v) < 0 || !(b >= 0.0 && b <= 1.0)) {
                JS_FreeValue(ctx, v);
                JS_ThrowRangeError(ctx, "InvertedIndex: b must be in [0, 1]");
                goto fail;
            }
        }
        JS_FreeValue(ctx, v);

        v = mds_js_get_own_prop(ctx, argv[0], "stopWords");
        if (JS_IsException(v))
            goto fail;
        if (!JS_IsUndefined(v)) {
            if (mds_js_extract_keys(ctx, v, &stops, "InvertedIndex.stopWords") < 0) {
                JS_FreeValue(ctx, v);
                goto fail;
            }
        }
        JS_FreeValue(ctx, v);
    } else {
        memset(&opts, 0, sizeof(opts));
    }

    const char** sptrs = NULL;
    if (stops.n > 0u) {
        sptrs = (const char**)malloc(stops.n * sizeof(char*));
        if (!sptrs) {
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
        for (size_t i = 0; i < stops.n; i++)
            sptrs[i] = (const char*)(stops.data + stops.offs[i]);
    }

    inv_store_t* st = NULL;
    int rc = mds_inv_ops_create_st(MDS_KIND_INVERTEDINDEX, &opts, &st);
    mds_js_release_opts(ctx, ph, pv);
    ph = NULL;
    pv = JS_UNDEFINED;
    if (rc != MDS_OK) {
        free(sptrs);
        mds_key_batch_free(&stops);
        return mds_js_throw(ctx, rc, "InvertedIndex");
    }
    rc = mds_inv_init(st, k1, b, sptrs, stops.lens, stops.n);
    free(sptrs);
    mds_key_batch_free(&stops);
    if (rc != MDS_OK) {
        (void)inv_store_close(st);
        return mds_js_throw(ctx, rc, "InvertedIndex");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)inv_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_inv_ops;
    obj->kind = MDS_KIND_INVERTEDINDEX;
    return dyn_res_wrap(ctx, new_target, mds_inv_cid, obj, mds_js_common_dispose);

fail:
    mds_key_batch_free(&stops);
    mds_js_release_opts(ctx, ph, pv);
    return JS_EXCEPTION;
}

static JSValue mds_inv_open(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_INVERTEDINDEX, mds_inv_cid, &mds_inv_ops, mds_inv_ops_open_st, mds_inv_ops_val_open, "InvertedIndex.open");
}

static int mds_inv_u32_id(JSContext* ctx, JSValueConst v, uint32_t* out, const char* who)
{
    double d = 0.0;
    if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) < 0 || !isfinite(d) || d != floor(d)
        || d < 0.0 || d > (double)UINT32_MAX) {
        JS_ThrowRangeError(ctx, "%s: doc id must be uint32", who);
        return -1;
    }
    *out = (uint32_t)d;
    return 0;
}

static JSValue mds_inv_add_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    if (argc < 2 || !JS_IsString(argv[1]))
        return JS_ThrowTypeError(ctx, "InvertedIndex.add: docId and text string required");
    uint32_t id = 0u;
    if (mds_inv_u32_id(ctx, argv[0], &id, "InvertedIndex.add") < 0)
        return JS_EXCEPTION;
    MDS_GET_OBJ(o, ctx, tv, mds_inv_cid, 1, "InvertedIndex.add");
    if (!o)
        return JS_EXCEPTION;
    size_t len = 0;
    const char* s = JS_ToCStringLen(ctx, &len, argv[1]);
    if (!s)
        return JS_EXCEPTION;
    int rc = mds_inv_add(o->st, id, s, len);
    JS_FreeCString(ctx, s);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "InvertedIndex.add");
    return JS_DupValue(ctx, tv);
}

static JSValue mds_inv_doc_op(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    const char* who = magic == 0 ? "InvertedIndex.remove" : magic == 1 ? "InvertedIndex.has" : "InvertedIndex.docLength";
    MDS_GET_OBJ(o, ctx, tv, mds_inv_cid, magic == 0, who);
    if (!o)
        return JS_EXCEPTION;
    uint32_t id = 0u;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "%s: docId required", who);
    if (mds_inv_u32_id(ctx, argv[0], &id, who) < 0)
        return JS_EXCEPTION;
    int flag = 0;
    uint32_t dlen = 0u;
    int rc = (magic == 0) ? mds_inv_remove(o->st, id, &flag) : mds_inv_has(o->st, id, &flag, &dlen);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, who);
    if (magic == 2)
        return flag ? JS_NewUint32(ctx, dlen) : JS_UNDEFINED;
    return JS_NewBool(ctx, flag);
}

static JSValue mds_inv_df_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "InvertedIndex.docFreq: term string required");
    MDS_GET_OBJ(o, ctx, tv, mds_inv_cid, 0, "InvertedIndex.docFreq");
    if (!o)
        return JS_EXCEPTION;
    size_t len = 0;
    const char* s = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!s)
        return JS_EXCEPTION;
    uint32_t df = 0u;
    int rc = mds_inv_doc_freq(o->st, s, len, &df);
    JS_FreeCString(ctx, s);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "InvertedIndex.docFreq");
    return JS_NewUint32(ctx, df);
}

typedef struct {
    char* text;
    size_t len;
    size_t limit;
    mds_inv_hit_t* hits;
    mds_inv_sug_t* sugs;
    size_t n;
    int is_sug;
    int mode_and;
    int prefix;
    uint32_t pad0;
} mds_inv_q_ud_t;

static void mds_inv_q_work(mds_async_job_t* j)
{
    mds_inv_q_ud_t* u = (mds_inv_q_ud_t*)j->udata;
    if (u->is_sug)
        j->err = mds_inv_suggest(j->obj->st, u->text, u->len, u->limit, &u->sugs, &u->n);
    else
        j->err = mds_inv_search(j->obj->st, u->text, u->len, u->mode_and, u->prefix, u->limit, &u->hits, &u->n);
}

static JSValue mds_inv_q_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_inv_q_ud_t* u = (mds_inv_q_ud_t*)j->udata;
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return arr;
    for (size_t i = 0; i < u->n; i++) {
        JSValue pair = JS_NewArray(ctx);
        if (JS_IsException(pair)) {
            JS_FreeValue(ctx, arr);
            return pair;
        }
        if (u->is_sug) {
            if (JS_DefinePropertyValueUint32(ctx, pair, 0, JS_NewStringLen(ctx, u->sugs[i].term, u->sugs[i].len), JS_PROP_C_W_E) < 0
                || JS_DefinePropertyValueUint32(ctx, pair, 1, JS_NewUint32(ctx, u->sugs[i].df), JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, pair);
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
        } else {
            if (JS_DefinePropertyValueUint32(ctx, pair, 0, JS_NewUint32(ctx, u->hits[i].doc_id), JS_PROP_C_W_E) < 0
                || JS_DefinePropertyValueUint32(ctx, pair, 1, JS_NewFloat64(ctx, u->hits[i].score), JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, pair);
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
        }
        if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, pair, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static void mds_inv_q_free(mds_async_job_t* j)
{
    mds_inv_q_ud_t* u = (mds_inv_q_ud_t*)j->udata;
    free(u->text);
    free(u->hits);
    mds_inv_sugs_free(u->sugs, u->n);
    free(u);
}

static JSValue mds_inv_search_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "InvertedIndex.search: query string required");
    int mode_and = 0, prefix = 0;
    size_t limit = 10u;
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        static const char* const search_keys[] = { "mode", "prefix", "limit" };
        if (!JS_IsObject(argv[1]) || JS_IsNull(argv[1]) || JS_IsArray(ctx, argv[1]) || JS_IsFunction(ctx, argv[1]))
            return JS_ThrowTypeError(ctx, "InvertedIndex.search: options must be an object");
        if (dyn_opts_strict(ctx, argv[1], search_keys, (int)countof(search_keys)) < 0)
            return JS_EXCEPTION;
        JSValue v = mds_js_get_own_prop(ctx, argv[1], "mode");
        if (JS_IsException(v))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(v)) {
            const char* ms = dyn_arg_cstr_nonul(ctx, v, "InvertedIndex.search", "mode");
            JS_FreeValue(ctx, v);
            if (!ms)
                return JS_EXCEPTION;
            if (strcmp(ms, "and") == 0)
                mode_and = 1;
            else if (strcmp(ms, "or") != 0) {
                JS_FreeCString(ctx, ms);
                return JS_ThrowTypeError(ctx, "InvertedIndex.search: mode must be 'and' or 'or'");
            }
            JS_FreeCString(ctx, ms);
        } else {
            JS_FreeValue(ctx, v);
        }
        v = mds_js_get_own_prop(ctx, argv[1], "prefix");
        if (JS_IsException(v))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(v)) {
            if (!JS_IsBool(v)) {
                JS_FreeValue(ctx, v);
                return JS_ThrowTypeError(ctx, "InvertedIndex.search: prefix must be a boolean");
            }
            prefix = JS_ToBool(ctx, v) ? 1 : 0;
        }
        JS_FreeValue(ctx, v);
        v = mds_js_get_own_prop(ctx, argv[1], "limit");
        if (JS_IsException(v))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(v)) {
            double dl = 0.0;
            if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &dl, v) < 0 || !isfinite(dl) || dl != floor(dl)
                || dl < 0.0 || dl > 1000000.0) {
                JS_FreeValue(ctx, v);
                return JS_ThrowRangeError(ctx, "InvertedIndex.search: invalid limit");
            }
            limit = (size_t)dl;
        }
        JS_FreeValue(ctx, v);
    }
    size_t len = 0;
    const char* s = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!s)
        return JS_EXCEPTION;
    char* copy = (char*)malloc(len + 1u);
    if (!copy) {
        JS_FreeCString(ctx, s);
        return JS_ThrowOutOfMemory(ctx);
    }
    memcpy(copy, s, len + 1u);
    JS_FreeCString(ctx, s);

    mds_inv_q_ud_t* u = (mds_inv_q_ud_t*)calloc(1, sizeof(*u));
    if (!u) {
        free(copy);
        return JS_ThrowOutOfMemory(ctx);
    }
    u->text = copy;
    u->len = len;
    u->mode_and = mode_and;
    u->prefix = prefix;
    u->limit = limit;
    return mds_js_submit_job(ctx, tv, mds_inv_cid, 0, mds_inv_q_work, mds_inv_q_finish,
        mds_inv_q_free, u, "InvertedIndex.search");
}

static JSValue mds_inv_suggest_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "InvertedIndex.suggest: prefix string required");
    size_t limit = 10u;
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        double dl = 0.0;
        if (!JS_IsNumber(argv[1]) || JS_ToFloat64(ctx, &dl, argv[1]) < 0 || !isfinite(dl)
            || dl != floor(dl) || dl < 0.0 || dl > 1000000.0)
            return JS_ThrowRangeError(ctx, "InvertedIndex.suggest: invalid limit");
        limit = (size_t)dl;
    }
    size_t len = 0;
    const char* s = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!s)
        return JS_EXCEPTION;
    char* copy = (char*)malloc(len + 1u);
    if (!copy) {
        JS_FreeCString(ctx, s);
        return JS_ThrowOutOfMemory(ctx);
    }
    memcpy(copy, s, len + 1u);
    JS_FreeCString(ctx, s);

    mds_inv_q_ud_t* u = (mds_inv_q_ud_t*)calloc(1, sizeof(*u));
    if (!u) {
        free(copy);
        return JS_ThrowOutOfMemory(ctx);
    }
    u->is_sug = 1;
    u->text = copy;
    u->len = len;
    u->limit = limit;
    return mds_js_submit_job(ctx, tv, mds_inv_cid, 0, mds_inv_q_work, mds_inv_q_finish,
        mds_inv_q_free, u, "InvertedIndex.suggest");
}

static JSValue mds_inv_getter(JSContext* ctx, JSValueConst tv, int magic)
{
    MDS_GET_OBJ(o, ctx, tv, mds_inv_cid, 0, "InvertedIndex");
    if (!o)
        return JS_EXCEPTION;
    const mds_inv_smeta_t* sm = (const mds_inv_smeta_t*)inv_store_smeta_const(o->st);
    if (magic == 0)
        return JS_NewUint32(ctx, sm->doc_count);
    if (magic == 1)
        return JS_NewUint32(ctx, sm->live_terms);
    return JS_NewFloat64(ctx, sm->doc_count > 0u ? ((double)sm->total_tokens / (double)sm->doc_count) : 0.0);
}

static JSValue mds_inv_persist(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_inv_cid, "InvertedIndex.persist");
}
static JSValue mds_inv_verify(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_inv_cid, "InvertedIndex.verify");
}
static JSValue mds_inv_evict(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_inv_cid, "InvertedIndex.evictCold");
}
static JSValue mds_inv_compact_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_inv_cid, "InvertedIndex.compact");
}
static JSValue mds_inv_stats(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_inv_cid, "InvertedIndex.mmapStats");
}

static const JSCFunctionListEntry mds_inv_proto[] = {
    JS_CGETSET_MAGIC_DEF("size", mds_inv_getter, NULL, 0),
    JS_CGETSET_MAGIC_DEF("termCount", mds_inv_getter, NULL, 1),
    JS_CGETSET_MAGIC_DEF("avgLength", mds_inv_getter, NULL, 2),
    JS_CFUNC_DEF("add", 2, mds_inv_add_js),
    JS_CFUNC_MAGIC_DEF("remove", 1, mds_inv_doc_op, 0),
    JS_CFUNC_MAGIC_DEF("has", 1, mds_inv_doc_op, 1),
    JS_CFUNC_MAGIC_DEF("docLength", 1, mds_inv_doc_op, 2),
    JS_CFUNC_DEF("docFreq", 1, mds_inv_df_js),
    JS_CFUNC_DEF("search", 2, mds_inv_search_js),
    JS_CFUNC_DEF("suggest", 2, mds_inv_suggest_js),
    JS_CFUNC_DEF("persist", 1, mds_inv_persist),
    JS_CFUNC_DEF("verify", 0, mds_inv_verify),
    JS_CFUNC_DEF("evictCold", 0, mds_inv_evict),
    JS_CFUNC_DEF("compact", 0, mds_inv_compact_js),
    JS_CFUNC_DEF("mmapStats", 0, mds_inv_stats),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "MmapInvertedIndex", JS_PROP_CONFIGURABLE),
};

static const JSCFunctionListEntry mds_inv_static[] = {
    JS_CFUNC_DEF("open", 1, mds_inv_open),
    JS_CFUNC_DEF("tokenize", 1, mds_inv_tokenize_static),
};
static JSClassDef mds_inv_class = { "InvertedIndex", .finalizer = dyn_res_finalizer };

int mds_invidx_register(JSContext* ctx, JSModuleDef* m)
{
    return dyn_register_class_static(ctx, m, &mds_inv_cid, &mds_inv_class,
        mds_inv_proto, countof(mds_inv_proto), mds_inv_static, countof(mds_inv_static),
        mds_inv_ctor, "InvertedIndex");
}

#endif
