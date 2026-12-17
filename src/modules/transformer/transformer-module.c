#ifdef CONFIG_NATIVE_MODULE_TRANSFORMER

#include "dyna-nat.h"
#include "cutils.h"
#include "core/dyn-trfk.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static JSClassID g_trf_cid = 0;
static JSClassID g_kv_cid = 0;

typedef struct {
    trfk_model_t* m;
    int closed;
} TrfObj;

typedef struct {
    trfk_kv_t* kv;
    int closed;
} KvObj;

static int check_allowed_opts(JSContext* ctx, JSValueConst opts, const char* const* allowed, size_t nallowed, const char* fn)
{
    if (JS_IsUndefined(opts) || JS_IsNull(opts)) return 0;
    if (!JS_IsObject(opts)) {
        JS_ThrowTypeError(ctx, "%s: options must be an object", fn);
        return -1;
    }
    JSPropertyEnum* ptab = NULL;
    uint32_t plen = 0;
    if (JS_GetOwnPropertyNames(ctx, &ptab, &plen, opts, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0)
        return -1;
    for (uint32_t i = 0; i < plen; i++) {
        const char* k = JS_AtomToCString(ctx, ptab[i].atom);
        if (!k) { JS_FreePropertyEnum(ctx, ptab, plen); return -1; }
        int ok = 0;
        for (size_t j = 0; j < nallowed; j++) {
            if (strcmp(k, allowed[j]) == 0) { ok = 1; break; }
        }
        if (!ok) {
            JS_ThrowTypeError(ctx, "%s: unknown option '%s'", fn, k);
            JS_FreeCString(ctx, k);
            JS_FreePropertyEnum(ctx, ptab, plen);
            return -1;
        }
        JS_FreeCString(ctx, k);
    }
    JS_FreePropertyEnum(ctx, ptab, plen);
    return 0;
}

static int opt_u32(JSContext* ctx, JSValueConst o, const char* k, uint32_t def, uint32_t* out)
{
    JSValue v = JS_GetPropertyStr(ctx, o, k);
    if (JS_IsException(v)) return -1;
    if (JS_IsUndefined(v)) { *out = def; return 0; }
    int rc = JS_ToUint32(ctx, out, v);
    JS_FreeValue(ctx, v);
    return rc;
}

static int opt_f32(JSContext* ctx, JSValueConst o, const char* k, float def, float* out)
{
    JSValue v = JS_GetPropertyStr(ctx, o, k);
    if (JS_IsException(v)) return -1;
    if (JS_IsUndefined(v)) { *out = def; return 0; }
    double d = 0;
    int rc = JS_ToFloat64(ctx, &d, v);
    JS_FreeValue(ctx, v);
    if (rc < 0) return -1;
    *out = (float)d;
    return 0;
}

static int opt_bool(JSContext* ctx, JSValueConst o, const char* k, int def, int* out)
{
    JSValue v = JS_GetPropertyStr(ctx, o, k);
    if (JS_IsException(v)) return -1;
    if (JS_IsUndefined(v)) { *out = def; return 0; }
    int b = JS_ToBool(ctx, v);
    JS_FreeValue(ctx, v);
    if (b < 0) return -1;
    *out = b;
    return 0;
}

static int read_tokens(JSContext* ctx, JSValueConst val, uint32_t** out_toks, size_t* out_len)
{
    *out_toks = NULL;
    *out_len = 0u;
    size_t boff = 0, blen = 0, bpe = 0;
    JSValue ab = JS_GetTypedArrayBuffer(ctx, val, &boff, &blen, &bpe);
    if (!JS_IsException(ab)) {
        size_t alen = 0;
        uint8_t* raw = JS_GetArrayBuffer(ctx, &alen, ab);
        if (!raw || bpe != 4u) { JS_FreeValue(ctx, ab); JS_ThrowTypeError(ctx, "expected Uint32Array/Int32Array or number[]"); return -1; }
        size_t n = blen / 4u;
        if (n == 0u || n > TRFK_MAX_SEQ) { JS_FreeValue(ctx, ab); JS_ThrowRangeError(ctx, "token sequence length out of range"); return -1; }
        uint32_t* copy = (uint32_t*)malloc(n * sizeof(uint32_t));
        if (!copy) { JS_FreeValue(ctx, ab); JS_ThrowOutOfMemory(ctx); return -1; }
        memcpy(copy, raw + boff, n * sizeof(uint32_t));
        JS_FreeValue(ctx, ab);
        *out_toks = copy;
        *out_len = n;
        return 0;
    }
    if (JS_HasUncatchableException(ctx)) return -1;
    JS_FreeValue(ctx, JS_GetException(ctx));

    if (!JS_IsArray(ctx, val)) {
        JS_ThrowTypeError(ctx, "tokens must be an array or Uint32Array");
        return -1;
    }
    JSValue lv = JS_GetPropertyStr(ctx, val, "length");
    if (JS_IsException(lv)) return -1;
    int64_t len = 0;
    int rc = JS_ToInt64(ctx, &len, lv);
    JS_FreeValue(ctx, lv);
    if (rc < 0 || len <= 0 || len > (int64_t)TRFK_MAX_SEQ) {
        JS_ThrowRangeError(ctx, "token sequence length out of range");
        return -1;
    }
    size_t n = (size_t)len;
    uint32_t* toks = (uint32_t*)malloc(n * sizeof(uint32_t));
    if (!toks) { JS_ThrowOutOfMemory(ctx); return -1; }
    for (size_t i = 0; i < n; i++) {
        JSValue el = JS_GetPropertyUint32(ctx, val, (uint32_t)i);
        if (JS_IsException(el)) { free(toks); return -1; }
        uint32_t t = 0;
        int trc = JS_ToUint32(ctx, &t, el);
        JS_FreeValue(ctx, el);
        if (trc < 0) { free(toks); return -1; }
        toks[i] = t;
    }
    *out_toks = toks;
    *out_len = n;
    return 0;
}

static JSValue make_f32_copy(JSContext* ctx, const float* data, size_t n)
{
    if (n > SIZE_MAX / sizeof(float)) return JS_ThrowOutOfMemory(ctx);
    JSValue ab = JS_NewArrayBufferCopy(ctx, (const uint8_t*)data, n * sizeof(float));
    if (JS_IsException(ab)) return JS_EXCEPTION;
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue ctor = JS_GetPropertyStr(ctx, global, "Float32Array");
    JS_FreeValue(ctx, global);
    if (JS_IsException(ctor)) { JS_FreeValue(ctx, ab); return JS_EXCEPTION; }
    JSValue res = JS_CallConstructor(ctx, ctor, 1, &ab);
    JS_FreeValue(ctx, ab);
    JS_FreeValue(ctx, ctor);
    return res;
}

static JSValue make_u32_copy(JSContext* ctx, const uint32_t* data, size_t n)
{
    if (n > SIZE_MAX / sizeof(uint32_t)) return JS_ThrowOutOfMemory(ctx);
    JSValue ab = JS_NewArrayBufferCopy(ctx, (const uint8_t*)data, n * sizeof(uint32_t));
    if (JS_IsException(ab)) return JS_EXCEPTION;
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue ctor = JS_GetPropertyStr(ctx, global, "Uint32Array");
    JS_FreeValue(ctx, global);
    if (JS_IsException(ctor)) { JS_FreeValue(ctx, ab); return JS_EXCEPTION; }
    JSValue res = JS_CallConstructor(ctx, ctor, 1, &ab);
    JS_FreeValue(ctx, ab);
    JS_FreeValue(ctx, ctor);
    return res;
}

static void kv_fin(JSRuntime* rt, JSValue val)
{
    KvObj* k = (KvObj*)JS_GetOpaque(val, g_kv_cid);
    if (k) { trfk_kv_free(k->kv); js_free_rt(rt, k); }
}
static JSClassDef kv_cls = { "KVCache", .finalizer = kv_fin };

static JSValue kv_get_prop(JSContext* ctx, JSValueConst this_val, int magic)
{
    KvObj* k = (KvObj*)JS_GetOpaque2(ctx, this_val, g_kv_cid);
    if (!k) return JS_EXCEPTION;
    if (magic == 0) return JS_NewUint32(ctx, k->closed ? 0u : trfk_kv_length(k->kv));
    if (magic == 1) return JS_NewUint32(ctx, k->closed ? 0u : trfk_kv_max_seq(k->kv));
    return JS_NewBool(ctx, k->closed);
}

static JSValue kv_truncate(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    KvObj* k = (KvObj*)JS_GetOpaque2(ctx, this_val, g_kv_cid);
    if (!k) return JS_EXCEPTION;
    if (k->closed || !k->kv) return JS_ThrowTypeError(ctx, "KVCache is closed");
    if (argc < 1) return JS_ThrowTypeError(ctx, "KVCache.truncate requires newLen");
    uint32_t nl = 0;
    if (JS_ToUint32(ctx, &nl, argv[0]) < 0) return JS_EXCEPTION;
    if (k->closed || !k->kv) return JS_ThrowTypeError(ctx, "KVCache is closed");
    if (trfk_kv_truncate(k->kv, nl) != TRFK_OK) return JS_ThrowRangeError(ctx, "KVCache.truncate: length out of range");
    return JS_UNDEFINED;
}

static JSValue kv_reset(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc; (void)argv;
    KvObj* k = (KvObj*)JS_GetOpaque2(ctx, this_val, g_kv_cid);
    if (!k || k->closed) return JS_ThrowTypeError(ctx, "KVCache is closed");
    trfk_kv_reset(k->kv);
    return JS_UNDEFINED;
}

static JSValue kv_close(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc; (void)argv;
    KvObj* k = (KvObj*)JS_GetOpaque2(ctx, this_val, g_kv_cid);
    if (!k) return JS_EXCEPTION;
    if (!k->closed) { trfk_kv_free(k->kv); k->kv = NULL; k->closed = 1; }
    return JS_UNDEFINED;
}

static const JSCFunctionListEntry kv_proto[] = {
    JS_CGETSET_MAGIC_DEF("length", kv_get_prop, NULL, 0),
    JS_CGETSET_MAGIC_DEF("maxSeqLen", kv_get_prop, NULL, 1),
    JS_CGETSET_MAGIC_DEF("closed", kv_get_prop, NULL, 2),
    JS_CFUNC_DEF("truncate", 1, kv_truncate),
    JS_CFUNC_DEF("reset", 0, kv_reset),
    JS_CFUNC_DEF("close", 0, kv_close),
    JS_CFUNC_DEF("dispose", 0, kv_close),
};

static void trf_fin(JSRuntime* rt, JSValue val)
{
    TrfObj* t = (TrfObj*)JS_GetOpaque(val, g_trf_cid);
    if (t) { trfk_model_free(t->m); js_free_rt(rt, t); }
}
static JSClassDef trf_cls = { "Transformer", .finalizer = trf_fin };

static JSValue wrap_trf(JSContext* ctx, trfk_model_t* m)
{
    JSValue obj = JS_NewObjectClass(ctx, (int)g_trf_cid);
    if (JS_IsException(obj)) { trfk_model_free(m); return JS_EXCEPTION; }
    TrfObj* t = (TrfObj*)js_mallocz(ctx, sizeof(*t));
    if (!t) { trfk_model_free(m); JS_FreeValue(ctx, obj); return JS_EXCEPTION; }
    t->m = m;
    JS_SetOpaque(obj, t);
    return obj;
}

static JSValue trf_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (JS_IsUndefined(new_target)) return JS_ThrowTypeError(ctx, "Transformer requires 'new'");
    if (argc < 1 || !JS_IsObject(argv[0])) return JS_ThrowTypeError(ctx, "Transformer requires a config object");
    static const char* const allowed[] = {
        "vocabSize", "dim", "hiddenDim", "nLayers", "nHeads", "nKvHeads", "maxSeqLen",
        "ropeTheta", "normEps", "tieEmbeddings", "looped", "defaultSteps", "maxSteps",
        "hasPrelude", "hasCoda", "inputInject", "stepEmbed", "haltMode", "haltThreshold",
        "ponderWeight", "kvMode", "windowSize", "seed"
    };
    if (check_allowed_opts(ctx, argv[0], allowed, countof(allowed), "Transformer") < 0) return JS_EXCEPTION;

    trfk_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    if (opt_u32(ctx, argv[0], "vocabSize", 256u, &cfg.vocab_size) < 0) return JS_EXCEPTION;
    if (opt_u32(ctx, argv[0], "dim", 64u, &cfg.dim) < 0) return JS_EXCEPTION;
    if (opt_u32(ctx, argv[0], "hiddenDim", cfg.dim * 4u, &cfg.hidden_dim) < 0) return JS_EXCEPTION;
    if (opt_u32(ctx, argv[0], "nLayers", 2u, &cfg.n_layers) < 0) return JS_EXCEPTION;
    if (opt_u32(ctx, argv[0], "nHeads", 4u, &cfg.n_heads) < 0) return JS_EXCEPTION;
    if (opt_u32(ctx, argv[0], "nKvHeads", cfg.n_heads, &cfg.n_kv_heads) < 0) return JS_EXCEPTION;
    if (opt_u32(ctx, argv[0], "maxSeqLen", 256u, &cfg.max_seq_len) < 0) return JS_EXCEPTION;
    if (opt_f32(ctx, argv[0], "ropeTheta", 10000.0f, &cfg.rope_theta) < 0) return JS_EXCEPTION;
    if (opt_f32(ctx, argv[0], "normEps", 1e-5f, &cfg.norm_eps) < 0) return JS_EXCEPTION;
    if (opt_bool(ctx, argv[0], "tieEmbeddings", 1, &cfg.tie_embeddings) < 0) return JS_EXCEPTION;
    if (opt_bool(ctx, argv[0], "looped", 0, &cfg.looped) < 0) return JS_EXCEPTION;
    if (opt_u32(ctx, argv[0], "defaultSteps", 4u, &cfg.default_steps) < 0) return JS_EXCEPTION;
    if (opt_u32(ctx, argv[0], "maxSteps", cfg.default_steps, &cfg.max_steps) < 0) return JS_EXCEPTION;
    if (opt_bool(ctx, argv[0], "hasPrelude", 0, &cfg.has_prelude) < 0) return JS_EXCEPTION;
    if (opt_bool(ctx, argv[0], "hasCoda", 0, &cfg.has_coda) < 0) return JS_EXCEPTION;
    if (opt_bool(ctx, argv[0], "stepEmbed", 0, &cfg.step_embed) < 0) return JS_EXCEPTION;
    if (opt_f32(ctx, argv[0], "haltThreshold", 0.0f, &cfg.halt_threshold) < 0) return JS_EXCEPTION;
    if (opt_f32(ctx, argv[0], "ponderWeight", 0.01f, &cfg.ponder_weight) < 0) return JS_EXCEPTION;
    if (opt_u32(ctx, argv[0], "windowSize", 0u, &cfg.window_size) < 0) return JS_EXCEPTION;
    uint32_t seed32 = 0;
    if (opt_u32(ctx, argv[0], "seed", 42u, &seed32) < 0) return JS_EXCEPTION;
    cfg.seed = seed32;

    JSValue iv = JS_GetPropertyStr(ctx, argv[0], "inputInject");
    if (JS_IsException(iv)) return JS_EXCEPTION;
    if (!JS_IsUndefined(iv)) {
        const char* s = JS_ToCString(ctx, iv); JS_FreeValue(ctx, iv);
        if (!s) return JS_EXCEPTION;
        if (strcmp(s, "add") == 0) cfg.input_inject = TRFK_INJECT_ADD;
        else if (strcmp(s, "gated") == 0) cfg.input_inject = TRFK_INJECT_GATED;
        else if (strcmp(s, "none") == 0) cfg.input_inject = TRFK_INJECT_NONE;
        else { JS_FreeCString(ctx, s); return JS_ThrowTypeError(ctx, "invalid inputInject"); }
        JS_FreeCString(ctx, s);
    }

    JSValue hv = JS_GetPropertyStr(ctx, argv[0], "haltMode");
    if (JS_IsException(hv)) return JS_EXCEPTION;
    if (!JS_IsUndefined(hv)) {
        const char* s = JS_ToCString(ctx, hv); JS_FreeValue(ctx, hv);
        if (!s) return JS_EXCEPTION;
        if (strcmp(s, "convergence") == 0) cfg.halt_mode = TRFK_HALT_CONVERGENCE;
        else if (strcmp(s, "act") == 0) cfg.halt_mode = TRFK_HALT_ACT;
        else if (strcmp(s, "none") == 0) cfg.halt_mode = TRFK_HALT_NONE;
        else { JS_FreeCString(ctx, s); return JS_ThrowTypeError(ctx, "invalid haltMode"); }
        JS_FreeCString(ctx, s);
    }

    JSValue kv = JS_GetPropertyStr(ctx, argv[0], "kvMode");
    if (JS_IsException(kv)) return JS_EXCEPTION;
    if (!JS_IsUndefined(kv)) {
        const char* s = JS_ToCString(ctx, kv); JS_FreeValue(ctx, kv);
        if (!s) return JS_EXCEPTION;
        if (strcmp(s, "shared") == 0) cfg.kv_mode = TRFK_KV_SHARED;
        else if (strcmp(s, "window") == 0) cfg.kv_mode = TRFK_KV_WINDOW;
        else if (strcmp(s, "per-step") == 0) cfg.kv_mode = TRFK_KV_PER_STEP;
        else { JS_FreeCString(ctx, s); return JS_ThrowTypeError(ctx, "invalid kvMode"); }
        JS_FreeCString(ctx, s);
    }

    trfk_model_t* m = NULL;
    int rc = trfk_model_create(&cfg, &m);
    if (rc != TRFK_OK) return JS_ThrowRangeError(ctx, "Transformer: invalid config or out of memory");
    return wrap_trf(ctx, m);
}

static TrfObj* get_trf(JSContext* ctx, JSValueConst this_val)
{
    TrfObj* t = (TrfObj*)JS_GetOpaque2(ctx, this_val, g_trf_cid);
    if (!t) return NULL;
    if (t->closed || !t->m) { JS_ThrowTypeError(ctx, "Transformer is closed"); return NULL; }
    return t;
}

static JSValue trf_create_kv(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    TrfObj* t = get_trf(ctx, this_val);
    if (!t) return JS_EXCEPTION;
    uint32_t msl = 0;
    if (argc > 0 && !JS_IsUndefined(argv[0])) {
        if (JS_ToUint32(ctx, &msl, argv[0]) < 0) return JS_EXCEPTION;
    }
    if (t->closed || !t->m) return JS_ThrowTypeError(ctx, "Transformer is closed");
    trfk_kv_t* kv = NULL;
    if (trfk_kv_create(t->m, msl, &kv) != TRFK_OK)
        return JS_ThrowRangeError(ctx, "createKVCache: invalid maxSeqLen or out of memory");
    JSValue obj = JS_NewObjectClass(ctx, (int)g_kv_cid);
    if (JS_IsException(obj)) { trfk_kv_free(kv); return JS_EXCEPTION; }
    KvObj* ko = (KvObj*)js_mallocz(ctx, sizeof(*ko));
    if (!ko) { trfk_kv_free(kv); JS_FreeValue(ctx, obj); return JS_EXCEPTION; }
    ko->kv = kv;
    JS_SetOpaque(obj, ko);
    return obj;
}

static JSValue trf_forward_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    TrfObj* t = get_trf(ctx, this_val);
    if (!t) return JS_EXCEPTION;
    if (argc < 1) return JS_ThrowTypeError(ctx, "forward requires tokens");
    uint32_t* toks = NULL;
    size_t slen = 0;
    if (read_tokens(ctx, argv[0], &toks, &slen) < 0) return JS_EXCEPTION;

    JSValue kvv = JS_UNDEFINED;
    KvObj* ko = NULL;
    uint32_t steps = 0;
    int full = 0;
    if (argc > 1 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        static const char* const allowed[] = { "kv", "steps", "fullLogits" };
        if (check_allowed_opts(ctx, argv[1], allowed, 3, "forward") < 0) { free(toks); return JS_EXCEPTION; }
        kvv = JS_GetPropertyStr(ctx, argv[1], "kv");
        if (JS_IsException(kvv)) { free(toks); return JS_EXCEPTION; }
        if (!JS_IsUndefined(kvv) && !JS_IsNull(kvv)) {
            ko = (KvObj*)JS_GetOpaque2(ctx, kvv, g_kv_cid);
            if (!ko || ko->closed) { JS_FreeValue(ctx, kvv); free(toks); return JS_ThrowTypeError(ctx, "forward: invalid KVCache"); }
        }
        if (opt_u32(ctx, argv[1], "steps", 0u, &steps) < 0 || opt_bool(ctx, argv[1], "fullLogits", 0, &full) < 0) {
            JS_FreeValue(ctx, kvv); free(toks); return JS_EXCEPTION;
        }
    }
    if (t->closed || !t->m) { JS_FreeValue(ctx, kvv); free(toks); return JS_ThrowTypeError(ctx, "Transformer is closed"); }
    if (ko && (ko->closed || !ko->kv)) { JS_FreeValue(ctx, kvv); free(toks); return JS_ThrowTypeError(ctx, "forward: invalid KVCache"); }
    trfk_kv_t* kv = ko ? ko->kv : NULL;

    uint32_t V = trfk_model_config(t->m)->vocab_size;
    size_t nout = full ? (slen * V) : (size_t)V;
    if (nout > SIZE_MAX / sizeof(float)) { JS_FreeValue(ctx, kvv); free(toks); return JS_ThrowOutOfMemory(ctx); }
    float* logits = (float*)malloc(nout * sizeof(float));
    if (!logits) { JS_FreeValue(ctx, kvv); free(toks); return JS_ThrowOutOfMemory(ctx); }

    trfk_fwd_stats_t st = { 0 };
    int rc = trfk_forward(t->m, toks, slen, kv, steps, full, logits, &st);
    JS_FreeValue(ctx, kvv);
    free(toks);
    if (rc != TRFK_OK) { free(logits); return JS_ThrowRangeError(ctx, "forward failed"); }

    JSValue out = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, out, "logits", make_f32_copy(ctx, logits, nout));
    JS_SetPropertyStr(ctx, out, "meanSteps", JS_NewFloat64(ctx, (double)st.mean_steps));
    JS_SetPropertyStr(ctx, out, "ponderLoss", JS_NewFloat64(ctx, (double)st.ponder_loss));
    free(logits);
    return out;
}

static JSValue trf_step_into_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    TrfObj* t = get_trf(ctx, this_val);
    if (!t) return JS_EXCEPTION;
    if (argc < 3) return JS_ThrowTypeError(ctx, "stepInto requires token, kv, outLogits");
    uint32_t tok = 0;
    if (JS_ToUint32(ctx, &tok, argv[0]) < 0) return JS_EXCEPTION;
    KvObj* ko = (KvObj*)JS_GetOpaque2(ctx, argv[1], g_kv_cid);
    if (!ko || ko->closed) return JS_ThrowTypeError(ctx, "stepInto: invalid KVCache");
    size_t boff = 0, blen = 0, bpe = 0;
    JSValue ab = JS_GetTypedArrayBuffer(ctx, argv[2], &boff, &blen, &bpe);
    if (JS_IsException(ab)) return JS_EXCEPTION;
    size_t alen = 0;
    uint8_t* raw = JS_GetArrayBuffer(ctx, &alen, ab);
    uint32_t V = trfk_model_config(t->m)->vocab_size;
    if (!raw || bpe != 4u || (boff % 4u) != 0u || blen < (size_t)V * 4u) {
        JS_FreeValue(ctx, ab);
        return JS_ThrowRangeError(ctx, "stepInto: outLogits Float32Array too small");
    }
    uint32_t steps = 0;
    if (argc > 3 && !JS_IsUndefined(argv[3])) {
        if (JS_ToUint32(ctx, &steps, argv[3]) < 0) { JS_FreeValue(ctx, ab); return JS_EXCEPTION; }
    }
    if (t->closed || !t->m) { JS_FreeValue(ctx, ab); return JS_ThrowTypeError(ctx, "Transformer is closed"); }
    if (ko->closed || !ko->kv) { JS_FreeValue(ctx, ab); return JS_ThrowTypeError(ctx, "stepInto: invalid KVCache"); }
    raw = JS_GetArrayBuffer(ctx, &alen, ab);
    if (!raw || boff + (size_t)V * 4u > alen) { JS_FreeValue(ctx, ab); return JS_ThrowTypeError(ctx, "stepInto: detached outLogits buffer"); }
    trfk_fwd_stats_t st = { 0 };
    int rc = trfk_step_into(t->m, tok, ko->kv, steps, (float*)(void*)(raw + boff), &st);
    JS_FreeValue(ctx, ab);
    if (rc != TRFK_OK) return JS_ThrowRangeError(ctx, "stepInto failed");
    JSValue r = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, r, "meanSteps", JS_NewFloat64(ctx, (double)st.mean_steps));
    JS_SetPropertyStr(ctx, r, "ponderLoss", JS_NewFloat64(ctx, (double)st.ponder_loss));
    return r;
}

static JSValue trf_generate_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    TrfObj* t = get_trf(ctx, this_val);
    if (!t) return JS_EXCEPTION;
    if (argc < 1) return JS_ThrowTypeError(ctx, "generate requires prompt tokens");
    uint32_t* prompt = NULL;
    size_t plen = 0;
    if (read_tokens(ctx, argv[0], &prompt, &plen) < 0) return JS_EXCEPTION;

    trfk_gen_opts_t gopt = { 1.0f, 0u, 1.0f, 0.0f, 1.0f, 16u, -1, 0u, 42u };
    JSValue kvv = JS_UNDEFINED;
    KvObj* ko = NULL;
    if (argc > 1 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        static const char* const allowed[] = {
            "temperature", "topK", "topP", "minP", "repeatPenalty", "maxTokens", "eosToken", "steps", "seed", "kv"
        };
        if (check_allowed_opts(ctx, argv[1], allowed, countof(allowed), "generate") < 0) { free(prompt); return JS_EXCEPTION; }
        if (opt_f32(ctx, argv[1], "temperature", 1.0f, &gopt.temperature) < 0
            || opt_u32(ctx, argv[1], "topK", 0u, &gopt.top_k) < 0
            || opt_f32(ctx, argv[1], "topP", 1.0f, &gopt.top_p) < 0
            || opt_f32(ctx, argv[1], "minP", 0.0f, &gopt.min_p) < 0
            || opt_f32(ctx, argv[1], "repeatPenalty", 1.0f, &gopt.repeat_penalty) < 0
            || opt_u32(ctx, argv[1], "maxTokens", 16u, &gopt.max_tokens) < 0
            || opt_u32(ctx, argv[1], "steps", 0u, &gopt.steps) < 0) { free(prompt); return JS_EXCEPTION; }
        uint32_t sd = 42u;
        if (opt_u32(ctx, argv[1], "seed", 42u, &sd) < 0) { free(prompt); return JS_EXCEPTION; }
        gopt.seed = sd;
        JSValue ev = JS_GetPropertyStr(ctx, argv[1], "eosToken");
        if (JS_IsException(ev)) { free(prompt); return JS_EXCEPTION; }
        if (!JS_IsUndefined(ev)) { int32_t e = -1; int rc = JS_ToInt32(ctx, &e, ev); JS_FreeValue(ctx, ev); if (rc < 0) { free(prompt); return JS_EXCEPTION; } gopt.eos_token = e; }
        kvv = JS_GetPropertyStr(ctx, argv[1], "kv");
        if (JS_IsException(kvv)) { free(prompt); return JS_EXCEPTION; }
        if (!JS_IsUndefined(kvv) && !JS_IsNull(kvv)) {
            ko = (KvObj*)JS_GetOpaque2(ctx, kvv, g_kv_cid);
            if (!ko || ko->closed) { JS_FreeValue(ctx, kvv); free(prompt); return JS_ThrowTypeError(ctx, "generate: invalid KVCache"); }
        }
    }
    if (t->closed || !t->m) { JS_FreeValue(ctx, kvv); free(prompt); return JS_ThrowTypeError(ctx, "Transformer is closed"); }
    if (ko && (ko->closed || !ko->kv)) { JS_FreeValue(ctx, kvv); free(prompt); return JS_ThrowTypeError(ctx, "generate: invalid KVCache"); }
    trfk_kv_t* kv = ko ? ko->kv : NULL;
    if (gopt.max_tokens == 0u || gopt.max_tokens > TRFK_MAX_SEQ) {
        JS_FreeValue(ctx, kvv); free(prompt); return JS_ThrowRangeError(ctx, "generate: maxTokens out of range");
    }
    uint32_t* out_toks = (uint32_t*)malloc((size_t)gopt.max_tokens * sizeof(uint32_t));
    if (!out_toks) { JS_FreeValue(ctx, kvv); free(prompt); return JS_ThrowOutOfMemory(ctx); }
    size_t got = 0;
    trfk_fwd_stats_t st = { 0 };
    int rc = trfk_generate(t->m, prompt, plen, kv, &gopt, out_toks, &got, &st);
    JS_FreeValue(ctx, kvv);
    free(prompt);
    if (rc != TRFK_OK) { free(out_toks); return JS_ThrowRangeError(ctx, "generate failed"); }
    JSValue res = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, res, "tokens", make_u32_copy(ctx, out_toks, got));
    JS_SetPropertyStr(ctx, res, "meanSteps", JS_NewFloat64(ctx, (double)st.mean_steps));
    free(out_toks);
    return res;
}

static JSValue trf_train_step_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    TrfObj* t = get_trf(ctx, this_val);
    if (!t) return JS_EXCEPTION;
    if (argc < 2) return JS_ThrowTypeError(ctx, "trainStep requires inputTokens and targetTokens");
    uint32_t *inp = NULL, *tgt = NULL;
    size_t ilen = 0, tlen = 0;
    if (read_tokens(ctx, argv[0], &inp, &ilen) < 0) return JS_EXCEPTION;
    if (read_tokens(ctx, argv[1], &tgt, &tlen) < 0) { free(inp); return JS_EXCEPTION; }
    if (ilen != tlen) { free(inp); free(tgt); return JS_ThrowRangeError(ctx, "trainStep: input/target length mismatch"); }

    trfk_train_opts_t topt = { 1e-3f, 0.01f, 0.9f, 0.999f, 1e-8f, 1.0f, 0u, 0u, TRFK_OPT_ADAMW };
    if (argc > 2 && !JS_IsUndefined(argv[2]) && !JS_IsNull(argv[2])) {
        static const char* const allowed[] = { "lr", "weightDecay", "beta1", "beta2", "eps", "gradClip", "steps", "bpttSteps", "optimizer" };
        if (check_allowed_opts(ctx, argv[2], allowed, countof(allowed), "trainStep") < 0) { free(inp); free(tgt); return JS_EXCEPTION; }
        if (opt_f32(ctx, argv[2], "lr", 1e-3f, &topt.lr) < 0
            || opt_f32(ctx, argv[2], "weightDecay", 0.01f, &topt.weight_decay) < 0
            || opt_f32(ctx, argv[2], "beta1", 0.9f, &topt.beta1) < 0
            || opt_f32(ctx, argv[2], "beta2", 0.999f, &topt.beta2) < 0
            || opt_f32(ctx, argv[2], "eps", 1e-8f, &topt.eps) < 0
            || opt_f32(ctx, argv[2], "gradClip", 1.0f, &topt.grad_clip) < 0
            || opt_u32(ctx, argv[2], "steps", 0u, &topt.steps) < 0
            || opt_u32(ctx, argv[2], "bpttSteps", 0u, &topt.bptt_steps) < 0) { free(inp); free(tgt); return JS_EXCEPTION; }
        JSValue ov = JS_GetPropertyStr(ctx, argv[2], "optimizer");
        if (JS_IsException(ov)) { free(inp); free(tgt); return JS_EXCEPTION; }
        if (!JS_IsUndefined(ov)) {
            const char* s = JS_ToCString(ctx, ov); JS_FreeValue(ctx, ov);
            if (!s) { free(inp); free(tgt); return JS_EXCEPTION; }
            if (strcmp(s, "muon") == 0) topt.optimizer = TRFK_OPT_MUON;
            else if (strcmp(s, "adamw") == 0) topt.optimizer = TRFK_OPT_ADAMW;
            else { JS_FreeCString(ctx, s); free(inp); free(tgt); return JS_ThrowTypeError(ctx, "invalid optimizer"); }
            JS_FreeCString(ctx, s);
        }
    }

    if (t->closed || !t->m) { free(inp); free(tgt); return JS_ThrowTypeError(ctx, "Transformer is closed"); }
    trfk_train_res_t tres = { 0 };
    int rc = trfk_train_step(t->m, inp, tgt, ilen, &topt, &tres);
    free(inp); free(tgt);
    if (rc != TRFK_OK) return JS_ThrowRangeError(ctx, "trainStep failed");
    JSValue out = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, out, "loss", JS_NewFloat64(ctx, (double)tres.loss));
    JS_SetPropertyStr(ctx, out, "ponderLoss", JS_NewFloat64(ctx, (double)tres.ponder_loss));
    JS_SetPropertyStr(ctx, out, "gradNorm", JS_NewFloat64(ctx, (double)tres.grad_norm));
    JS_SetPropertyStr(ctx, out, "meanSteps", JS_NewFloat64(ctx, (double)tres.mean_steps));
    return out;
}

static JSValue trf_tensor_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    TrfObj* t = get_trf(ctx, this_val);
    if (!t) return JS_EXCEPTION;
    if (argc < 1) return JS_ThrowTypeError(ctx, "tensor requires name");
    const char* name = JS_ToCString(ctx, argv[0]);
    if (!name) return JS_EXCEPTION;
    if (t->closed || !t->m) { JS_FreeCString(ctx, name); return JS_ThrowTypeError(ctx, "Transformer is closed"); }
    float* ptr = NULL;
    size_t n = 0;
    int rc = trfk_get_tensor(t->m, name, &ptr, &n);
    JS_FreeCString(ctx, name);
    if (rc != TRFK_OK) return JS_NULL;
    return make_f32_copy(ctx, ptr, n);
}

static JSValue trf_save_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    TrfObj* t = get_trf(ctx, this_val);
    if (!t) return JS_EXCEPTION;
    if (argc < 1) return JS_ThrowTypeError(ctx, "save requires path");
    const char* path = JS_ToCString(ctx, argv[0]);
    if (!path) return JS_EXCEPTION;
    if (t->closed || !t->m) { JS_FreeCString(ctx, path); return JS_ThrowTypeError(ctx, "Transformer is closed"); }
    int rc = trfk_save(t->m, path);
    JS_FreeCString(ctx, path);
    if (rc != TRFK_OK) return JS_ThrowTypeError(ctx, "save: IO error");
    return JS_UNDEFINED;
}

static JSValue trf_load_static(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 1) return JS_ThrowTypeError(ctx, "Transformer.load requires path");
    const char* path = JS_ToCString(ctx, argv[0]);
    if (!path) return JS_EXCEPTION;
    trfk_model_t* m = NULL;
    int rc = trfk_load(path, &m);
    JS_FreeCString(ctx, path);
    if (rc != TRFK_OK) return JS_ThrowTypeError(ctx, "Transformer.load: invalid or unreadable checkpoint");
    return wrap_trf(ctx, m);
}

static JSValue trf_close(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc; (void)argv;
    TrfObj* t = (TrfObj*)JS_GetOpaque2(ctx, this_val, g_trf_cid);
    if (!t) return JS_EXCEPTION;
    if (!t->closed) { trfk_model_free(t->m); t->m = NULL; t->closed = 1; }
    return JS_UNDEFINED;
}

static JSValue trf_get_prop(JSContext* ctx, JSValueConst this_val, int magic)
{
    TrfObj* t = (TrfObj*)JS_GetOpaque2(ctx, this_val, g_trf_cid);
    if (!t) return JS_EXCEPTION;
    if (magic == 0) return JS_NewBool(ctx, t->closed);
    if (magic == 1) return JS_NewInt64(ctx, t->closed ? 0 : (int64_t)trfk_model_param_count(t->m));
    return JS_UNDEFINED;
}

static const JSCFunctionListEntry trf_proto[] = {
    JS_CGETSET_MAGIC_DEF("closed", trf_get_prop, NULL, 0),
    JS_CGETSET_MAGIC_DEF("paramCount", trf_get_prop, NULL, 1),
    JS_CFUNC_DEF("createKVCache", 0, trf_create_kv),
    JS_CFUNC_DEF("forward", 1, trf_forward_js),
    JS_CFUNC_DEF("stepInto", 3, trf_step_into_js),
    JS_CFUNC_DEF("generate", 1, trf_generate_js),
    JS_CFUNC_DEF("trainStep", 2, trf_train_step_js),
    JS_CFUNC_DEF("tensor", 1, trf_tensor_js),
    JS_CFUNC_DEF("save", 1, trf_save_js),
    JS_CFUNC_DEF("close", 0, trf_close),
    JS_CFUNC_DEF("dispose", 0, trf_close),
};

static JSValue kv_illegal_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    (void)new_target; (void)argc; (void)argv;
    return JS_ThrowTypeError(ctx, "KVCache: use transformer.createKVCache()");
}

static int trf_mod_init(JSContext* ctx, JSModuleDef* m)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JS_NewClassID(&g_trf_cid);
    JS_NewClassID(&g_kv_cid);
    if (!JS_IsRegisteredClass(rt, g_trf_cid)) JS_NewClass(rt, g_trf_cid, &trf_cls);
    if (!JS_IsRegisteredClass(rt, g_kv_cid)) JS_NewClass(rt, g_kv_cid, &kv_cls);

    JSValue kp = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, kp, kv_proto, countof(kv_proto));
    JS_SetClassProto(ctx, g_kv_cid, kp);
    JSValue kc = JS_NewCFunction2(ctx, kv_illegal_ctor, "KVCache", 0, JS_CFUNC_constructor, 0);
    JS_SetConstructor(ctx, kc, kp);

    JSValue tp = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, tp, trf_proto, countof(trf_proto));
    JS_SetClassProto(ctx, g_trf_cid, tp);
    JSValue tc = JS_NewCFunction2(ctx, trf_ctor, "Transformer", 1, JS_CFUNC_constructor, 0);
    JS_SetConstructor(ctx, tc, tp);
    JS_SetPropertyStr(ctx, tc, "load", JS_NewCFunction(ctx, trf_load_static, "load", 1));

    JS_SetModuleExport(ctx, m, "Transformer", tc);
    JS_SetModuleExport(ctx, m, "KVCache", kc);
    return 0;
}

int js_nat_init_transformer(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:transformer", trf_mod_init);
    if (!m) return -1;
    JS_AddModuleExport(ctx, m, "Transformer");
    JS_AddModuleExport(ctx, m, "KVCache");
    return 0;
}

#endif
