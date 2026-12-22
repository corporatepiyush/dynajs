#ifdef CONFIG_NATIVE_MODULE_TRANSFORMER

#include "transformer-internal.h"
#include "dyna-arg.h"
#include "cutils.h"
#include "core/dyn-harden.h"
#include "core/dyn-errstr.h"
#include "core/tensork/tensork-nn.h"
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

JSClassID g_trf_cid = 0;
JSClassID g_kv_cid = 0;

typedef struct {
    const char* name;
    int value;
} EnumEntry;

static int parse_enum_str(JSContext* ctx, JSValueConst o, const char* key, const char* fn,
                          const EnumEntry* table, size_t n, int def, int* out)
{
    JSValue v = JS_GetPropertyStr(ctx, o, key);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v)) {
        *out = def;
        return 0;
    }
    const char* s = dyn_arg_cstr_nonul(ctx, v, fn, key);
    JS_FreeValue(ctx, v);
    if (!s)
        return -1;
    for (size_t i = 0; i < n; i++) {
        if (strcmp(s, table[i].name) == 0) {
            *out = table[i].value;
            JS_FreeCString(ctx, s);
            return 0;
        }
    }
    JS_ThrowTypeError(ctx, "%s: invalid %s '%s'", fn, key, s);
    JS_FreeCString(ctx, s);
    return -1;
}

static int opt_int_range(JSContext* ctx, JSValueConst o, const char* k, const char* fn,
                         int64_t lo, int64_t hi, int64_t def, int64_t* out)
{
    JSValue v = JS_GetPropertyStr(ctx, o, k);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v)) {
        *out = def;
        return 0;
    }
    int rc = dyn_arg_int(ctx, v, fn, k, lo, hi, out);
    JS_FreeValue(ctx, v);
    return rc;
}

static int opt_u32(JSContext* ctx, JSValueConst o, const char* k, const char* fn, uint32_t def, uint32_t* out)
{
    int64_t val = 0;
    if (opt_int_range(ctx, o, k, fn, 0, UINT32_MAX, (int64_t)def, &val) < 0)
        return -1;
    *out = (uint32_t)val;
    return 0;
}

static int opt_i32(JSContext* ctx, JSValueConst o, const char* k, const char* fn, int32_t def, int32_t* out)
{
    int64_t val = 0;
    if (opt_int_range(ctx, o, k, fn, INT32_MIN, INT32_MAX, (int64_t)def, &val) < 0)
        return -1;
    *out = (int32_t)val;
    return 0;
}

static int opt_u64_safe(JSContext* ctx, JSValueConst o, const char* k, const char* fn, uint64_t def, uint64_t* out)
{
    int64_t val = 0;
    if (opt_int_range(ctx, o, k, fn, 0, DYN_ARG_SAFE_MAX, (int64_t)def, &val) < 0)
        return -1;
    *out = (uint64_t)val;
    return 0;
}

static int opt_f32(JSContext* ctx, JSValueConst o, const char* k, const char* fn, float def, float* out)
{
    JSValue v = JS_GetPropertyStr(ctx, o, k);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v)) {
        *out = def;
        return 0;
    }
    double d = 0.0;
    int rc = dyn_arg_num(ctx, v, fn, k, &d);
    JS_FreeValue(ctx, v);
    if (rc < 0)
        return -1;
    if (fabs(d) > (double)FLT_MAX) {
        JS_ThrowRangeError(ctx, "%s: %s out of float32 range", fn, k);
        return -1;
    }
    *out = (float)d;
    return 0;
}

static int set_prop(JSContext* ctx, JSValue obj, const char* name, JSValue val)
{
    if (JS_IsException(val))
        return -1;
    return JS_SetPropertyStr(ctx, obj, name, val) < 0 ? -1 : 0;
}

static int read_tokens(JSContext* ctx, JSValueConst val, const char* fn, uint32_t** out_toks, size_t* out_len)
{
    *out_toks = NULL;
    *out_len = 0u;
    if (JS_GetBufferKind(val) == JS_BUFFER_KIND_VIEW) {
        DynTaView dv;
        if (dyn_ta_view(ctx, val, DYN_TA_U32 | DYN_TA_NO_SAB, fn, "tokens", &dv) < 0)
            return -1;
        if (dv.n == 0u || dv.n > TRFK_MAX_SEQ) {
            JS_ThrowRangeError(ctx, "%s: token sequence length out of range", fn);
            return -1;
        }
        uint32_t* copy = (uint32_t*)malloc(dv.bytes);
        if (!copy) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        memcpy(copy, dv.base, dv.bytes);
        *out_toks = copy;
        *out_len = dv.n;
        return 0;
    }
    if (!JS_IsArray(ctx, val)) {
        JS_ThrowTypeError(ctx, "%s: tokens must be a Uint32Array or number[]", fn);
        return -1;
    }
    JSValue lv = JS_GetPropertyStr(ctx, val, "length");
    if (JS_IsException(lv))
        return -1;
    int64_t len = 0;
    int rc = dyn_arg_int(ctx, lv, fn, "tokens.length", 1, TRFK_MAX_SEQ, &len);
    JS_FreeValue(ctx, lv);
    if (rc < 0)
        return -1;
    size_t n = (size_t)len;
    uint32_t* toks = (uint32_t*)malloc(n * sizeof(uint32_t));
    if (!toks) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    for (size_t i = 0; i < n; i++) {
        JSValue el = JS_GetPropertyUint32(ctx, val, (uint32_t)i);
        if (JS_IsException(el)) {
            free(toks);
            return -1;
        }
        int64_t tv = 0;
        int trc = dyn_arg_int(ctx, el, fn, "token", 0, UINT32_MAX, &tv);
        JS_FreeValue(ctx, el);
        if (trc < 0) {
            free(toks);
            return -1;
        }
        toks[i] = (uint32_t)tv;
    }
    *out_toks = toks;
    *out_len = n;
    return 0;
}

static JSValue make_typed_copy(JSContext* ctx, const void* data, size_t n, size_t bpe, JSTypedArrayEnum ta_type)
{
    size_t bytes = 0;
    if (DYN_CKD_MUL(&bytes, n, bpe))
        return JS_ThrowOutOfMemory(ctx);
    JSValue ab = JS_NewArrayBufferCopy(ctx, (const uint8_t*)data, bytes);
    if (JS_IsException(ab))
        return JS_EXCEPTION;
    JSValueConst args[3] = { ab, JS_UNDEFINED, JS_UNDEFINED };
    JSValue res = JS_NewTypedArray(ctx, 3, args, ta_type);
    JS_FreeValue(ctx, ab);
    return res;
}

static JSValue throw_trfk_rc(JSContext* ctx, const char* fn, int rc)
{
    if (rc == TRFK_ERR_NOMEM)
        return JS_ThrowOutOfMemory(ctx);
    if (rc == TRFK_ERR_IO)
        return JS_ThrowTypeError(ctx, "%s: I/O error", fn);
    if (rc == TRFK_ERR_FORMAT)
        return JS_ThrowTypeError(ctx, "%s: invalid format or weights", fn);
    return JS_ThrowRangeError(ctx, "%s: invalid argument or limit exceeded", fn);
}

static int parse_trf_config(JSContext* ctx, JSValueConst cfg_val, const char* fn, trfk_config_t* cfg)
{
    static const char* const allowed[] = {
        "vocabSize", "dim", "hiddenDim", "nLayers", "nHeads", "nKvHeads", "maxSeqLen",
        "ropeTheta", "normEps", "tieEmbeddings", "looped", "defaultSteps", "maxSteps",
        "hasPrelude", "hasCoda", "inputInject", "stepEmbed", "haltMode", "haltThreshold",
        "ponderWeight", "kvMode", "windowSize", "seed"
    };
    static const EnumEntry inject_tbl[] = {
        { "none", TRFK_INJECT_NONE }, { "add", TRFK_INJECT_ADD }, { "gated", TRFK_INJECT_GATED }
    };
    static const EnumEntry halt_tbl[] = {
        { "none", TRFK_HALT_NONE }, { "convergence", TRFK_HALT_CONVERGENCE }, { "act", TRFK_HALT_ACT }
    };
    static const EnumEntry kv_tbl[] = {
        { "per-step", TRFK_KV_PER_STEP }, { "shared", TRFK_KV_SHARED }, { "window", TRFK_KV_WINDOW }
    };

    if (!JS_IsObject(cfg_val) || JS_IsFunction(ctx, cfg_val) || JS_IsArray(ctx, cfg_val)) {
        JS_ThrowTypeError(ctx, "%s: config must be an object", fn);
        return -1;
    }
    if (dyn_opts_bag(ctx, 1, &cfg_val, 0, allowed, (int)countof(allowed), fn) < 0)
        return -1;

    memset(cfg, 0, sizeof(*cfg));
    cfg->tie_embeddings = 1;
    cfg->rope_theta = 10000.0f;
    cfg->norm_eps = 1e-5f;
    cfg->ponder_weight = 0.01f;
    if (opt_u32(ctx, cfg_val, "vocabSize", fn, 256u, &cfg->vocab_size) < 0
        || opt_u32(ctx, cfg_val, "dim", fn, 64u, &cfg->dim) < 0)
        return -1;
    uint32_t def_hidden = cfg->dim <= UINT32_MAX / 4u ? cfg->dim * 4u : UINT32_MAX;
    int inject = TRFK_INJECT_NONE, halt = TRFK_HALT_NONE, kv_mode = TRFK_KV_PER_STEP;
    if (opt_u32(ctx, cfg_val, "hiddenDim", fn, def_hidden, &cfg->hidden_dim) < 0
        || opt_u32(ctx, cfg_val, "nLayers", fn, 2u, &cfg->n_layers) < 0
        || opt_u32(ctx, cfg_val, "nHeads", fn, 4u, &cfg->n_heads) < 0
        || opt_u32(ctx, cfg_val, "nKvHeads", fn, cfg->n_heads, &cfg->n_kv_heads) < 0
        || opt_u32(ctx, cfg_val, "maxSeqLen", fn, 256u, &cfg->max_seq_len) < 0
        || opt_f32(ctx, cfg_val, "ropeTheta", fn, 10000.0f, &cfg->rope_theta) < 0
        || opt_f32(ctx, cfg_val, "normEps", fn, 1e-5f, &cfg->norm_eps) < 0
        || dyn_opt_bool(ctx, cfg_val, "tieEmbeddings", fn, &cfg->tie_embeddings) < 0
        || dyn_opt_bool(ctx, cfg_val, "looped", fn, &cfg->looped) < 0
        || opt_u32(ctx, cfg_val, "defaultSteps", fn, 4u, &cfg->default_steps) < 0
        || opt_u32(ctx, cfg_val, "maxSteps", fn, cfg->default_steps, &cfg->max_steps) < 0
        || dyn_opt_bool(ctx, cfg_val, "hasPrelude", fn, &cfg->has_prelude) < 0
        || dyn_opt_bool(ctx, cfg_val, "hasCoda", fn, &cfg->has_coda) < 0
        || dyn_opt_bool(ctx, cfg_val, "stepEmbed", fn, &cfg->step_embed) < 0
        || opt_f32(ctx, cfg_val, "haltThreshold", fn, 0.0f, &cfg->halt_threshold) < 0
        || opt_f32(ctx, cfg_val, "ponderWeight", fn, 0.01f, &cfg->ponder_weight) < 0
        || opt_u32(ctx, cfg_val, "windowSize", fn, 0u, &cfg->window_size) < 0
        || opt_u64_safe(ctx, cfg_val, "seed", fn, 42u, &cfg->seed) < 0
        || parse_enum_str(ctx, cfg_val, "inputInject", fn, inject_tbl, countof(inject_tbl), TRFK_INJECT_NONE, &inject) < 0
        || parse_enum_str(ctx, cfg_val, "haltMode", fn, halt_tbl, countof(halt_tbl), TRFK_HALT_NONE, &halt) < 0
        || parse_enum_str(ctx, cfg_val, "kvMode", fn, kv_tbl, countof(kv_tbl), TRFK_KV_PER_STEP, &kv_mode) < 0)
        return -1;
    cfg->input_inject = (trfk_inject_t)inject;
    cfg->halt_mode = (trfk_halt_t)halt;
    cfg->kv_mode = (trfk_kv_mode_t)kv_mode;
    return 0;
}

static int parse_st_flags(JSContext* ctx, int argc, JSValueConst* argv, int idx, const char* fn, unsigned* out)
{
    static const char* const allowed[] = { "strict", "rejectExtra", "rejectNonFinite" };
    int strict = 1, reject_extra = 1, reject_nonfinite = 1;
    if (dyn_opts_bag(ctx, argc, argv, idx, allowed, (int)countof(allowed), fn) < 0)
        return -1;
    if (argc > idx && JS_IsObject(argv[idx])) {
        if (dyn_opt_bool(ctx, argv[idx], "strict", fn, &strict) < 0
            || dyn_opt_bool(ctx, argv[idx], "rejectExtra", fn, &reject_extra) < 0
            || dyn_opt_bool(ctx, argv[idx], "rejectNonFinite", fn, &reject_nonfinite) < 0)
            return -1;
    }
    *out = (strict ? TRFK_ST_STRICT : 0u)
        | (reject_extra ? TRFK_ST_REJECT_EXTRA : 0u)
        | (reject_nonfinite ? TRFK_ST_REJECT_NONFINITE : 0u);
    return 0;
}

static int load_st_into_model(JSContext* ctx, trfk_model_t* m, JSValueConst src, unsigned flags,
                              const char* fn, size_t* loaded)
{
    if (JS_IsString(src)) {
        const char* path = dyn_arg_cstr_nonul(ctx, src, fn, "source");
        if (!path)
            return -1;
        tk_st_file_t* sf = NULL;
        int err = 0;
        int orc = tk_st_file_open(path, 1, &sf, &err);
        JS_FreeCString(ctx, path);
        if (orc != 0) {
            if (orc == TK_ENOMEM)
                JS_ThrowOutOfMemory(ctx);
            else if (orc == TK_EINVAL)
                JS_ThrowTypeError(ctx, "%s: %s", fn, dyn_errstr(err));
            else
                JS_ThrowTypeError(ctx, "%s: %s", fn, tk_st_strerror(orc));
            return -1;
        }
        size_t len = 0;
        const uint8_t* bytes = tk_st_file_bytes(sf, &len);
        int rc = trfk_load_safetensors_ex(m, bytes, len, flags, loaded);
        tk_st_file_release(sf);
        if (rc != TRFK_OK) {
            throw_trfk_rc(ctx, fn, rc);
            return -1;
        }
        return 0;
    }
    const uint8_t* bytes = NULL;
    size_t len = 0;
    const char* owned = NULL;
    if (dyn_arg_bytes(ctx, src, DYN_ARG_BYTEVIEW, fn, "source", &bytes, &len, &owned) < 0)
        return -1;
    int rc = trfk_load_safetensors_ex(m, bytes, len, flags, loaded);
    if (owned)
        JS_FreeCString(ctx, owned);
    if (rc != TRFK_OK) {
        throw_trfk_rc(ctx, fn, rc);
        return -1;
    }
    return 0;
}

static int get_opt_kv(JSContext* ctx, JSValueConst opts, const char* fn, JSValue* kvv, DynResource** rkv)
{
    *kvv = JS_GetPropertyStr(ctx, opts, "kv");
    if (JS_IsException(*kvv))
        return -1;
    if (JS_IsUndefined(*kvv) || JS_IsNull(*kvv)) {
        *rkv = NULL;
        return 0;
    }
    *rkv = dyn_res_get(ctx, *kvv, g_kv_cid);
    if (!*rkv) {
        JS_FreeValue(ctx, *kvv);
        *kvv = JS_UNDEFINED;
        return -1;
    }
    dyn_res_hold(ctx, *rkv);
    return 0;
}

int trf_read_tokens(JSContext* ctx, JSValueConst val, const char* fn, uint32_t** out_toks, size_t* out_len)
{
    return read_tokens(ctx, val, fn, out_toks, out_len);
}

JSValue trf_throw_rc(JSContext* ctx, const char* fn, int rc)
{
    return throw_trfk_rc(ctx, fn, rc);
}

int trf_parse_gen_opts(JSContext* ctx, int argc, JSValueConst* argv, int opt_idx, const char* fn,
                       int allow_signal, trfk_gen_opts_t* gopt, JSValue* kvv, DynResource** rkv, JSValue* sigv)
{
    if (sigv)
        *sigv = JS_UNDEFINED;
    if (argc <= opt_idx || JS_IsUndefined(argv[opt_idx]) || JS_IsNull(argv[opt_idx]))
        return 0;
    static const char* const allowed_gen[] = {
        "temperature", "topK", "topP", "minP", "repeatPenalty", "maxTokens", "eosToken", "steps", "seed", "kv"
    };
    static const char* const allowed_stream[] = {
        "temperature", "topK", "topP", "minP", "repeatPenalty", "maxTokens", "eosToken", "steps", "seed", "kv", "signal"
    };
    const char* const* allowed = allow_signal ? allowed_stream : allowed_gen;
    int n_allowed = allow_signal ? (int)countof(allowed_stream) : (int)countof(allowed_gen);
    if (dyn_opts_bag(ctx, argc, argv, opt_idx, allowed, n_allowed, fn) < 0
        || opt_f32(ctx, argv[opt_idx], "temperature", fn, 1.0f, &gopt->temperature) < 0
        || opt_u32(ctx, argv[opt_idx], "topK", fn, 0u, &gopt->top_k) < 0
        || opt_f32(ctx, argv[opt_idx], "topP", fn, 1.0f, &gopt->top_p) < 0
        || opt_f32(ctx, argv[opt_idx], "minP", fn, 0.0f, &gopt->min_p) < 0
        || opt_f32(ctx, argv[opt_idx], "repeatPenalty", fn, 1.0f, &gopt->repeat_penalty) < 0
        || opt_u32(ctx, argv[opt_idx], "maxTokens", fn, 16u, &gopt->max_tokens) < 0
        || opt_i32(ctx, argv[opt_idx], "eosToken", fn, -1, &gopt->eos_token) < 0
        || opt_u32(ctx, argv[opt_idx], "steps", fn, 0u, &gopt->steps) < 0
        || opt_u64_safe(ctx, argv[opt_idx], "seed", fn, 42u, &gopt->seed) < 0
        || get_opt_kv(ctx, argv[opt_idx], fn, kvv, rkv) < 0)
        return -1;
    if (allow_signal && sigv) {
        JSValue sv = JS_GetPropertyStr(ctx, argv[opt_idx], "signal");
        if (JS_IsException(sv))
            return -1;
        if (!JS_IsUndefined(sv) && !JS_IsNull(sv)) {
            if (!JS_IsObject(sv)) {
                JS_FreeValue(ctx, sv);
                JS_ThrowTypeError(ctx, "%s: signal must be an AbortSignal", fn);
                return -1;
            }
            JSValue ab = JS_GetPropertyStr(ctx, sv, "aborted");
            if (JS_IsException(ab)) {
                JS_FreeValue(ctx, sv);
                return -1;
            }
            int is_bool = JS_IsBool(ab);
            JS_FreeValue(ctx, ab);
            if (!is_bool) {
                JS_FreeValue(ctx, sv);
                JS_ThrowTypeError(ctx, "%s: signal must be an AbortSignal", fn);
                return -1;
            }
            *sigv = sv;
        } else {
            JS_FreeValue(ctx, sv);
        }
    }
    return 0;
}

static JSClassDef kv_cls = { "KVCache", .finalizer = dyn_res_finalizer };

static JSValue kv_get_prop(JSContext* ctx, JSValueConst this_val, int magic)
{
    DynResource* r = (DynResource*)JS_GetOpaque2(ctx, this_val, g_kv_cid);
    if (!r)
        return JS_EXCEPTION;
    trfk_kv_t* kv = r->closed ? NULL : (trfk_kv_t*)r->native;
    if (magic == 0)
        return JS_NewUint32(ctx, kv ? trfk_kv_length(kv) : 0u);
    return JS_NewUint32(ctx, kv ? trfk_kv_max_seq(kv) : 0u);
}

static JSValue kv_truncate(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynResource* r = dyn_res_get(ctx, this_val, g_kv_cid);
    if (!r)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "KVCache.truncate requires newLen");
    int64_t nl = 0;
    dyn_res_hold(ctx, r);
    if (dyn_arg_int(ctx, argv[0], "KVCache.truncate", "newLen", 0, UINT32_MAX, &nl) < 0)
        return JS_EXCEPTION;
    if (r->closed || !r->native)
        return JS_ThrowTypeError(ctx, "KVCache is closed");
    if (r->async_users != 0)
        return JS_ThrowTypeError(ctx, "KVCache.truncate: KVCache is busy in generateStream");
    if (trfk_kv_truncate((trfk_kv_t*)r->native, (uint32_t)nl) != TRFK_OK)
        return JS_ThrowRangeError(ctx, "KVCache.truncate: length out of range");
    return JS_UNDEFINED;
}

static JSValue kv_reset(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc; (void)argv;
    DynResource* r = dyn_res_get(ctx, this_val, g_kv_cid);
    if (!r)
        return JS_EXCEPTION;
    if (r->async_users != 0)
        return JS_ThrowTypeError(ctx, "KVCache.reset: KVCache is busy in generateStream");
    trfk_kv_reset((trfk_kv_t*)r->native);
    return JS_UNDEFINED;
}

static const JSCFunctionListEntry kv_proto[] = {
    JS_CGETSET_MAGIC_DEF("length", kv_get_prop, NULL, 0),
    JS_CGETSET_MAGIC_DEF("maxSeqLen", kv_get_prop, NULL, 1),
    JS_CFUNC_DEF("truncate", 1, kv_truncate),
    JS_CFUNC_DEF("reset", 0, kv_reset),
};

static JSClassDef trf_cls = { "Transformer", .finalizer = dyn_res_finalizer };

static void trf_model_dispose(void* p)
{
    trfk_model_release((trfk_model_t*)p);
}

static void trf_kv_dispose(void* p)
{
    trfk_kv_free((trfk_kv_t*)p);
}

static JSValue trf_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    if (JS_IsUndefined(new_target))
        return JS_ThrowTypeError(ctx, "Transformer requires 'new'");
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Transformer requires a config object");
    trfk_config_t cfg;
    if (parse_trf_config(ctx, argv[0], "Transformer", &cfg) < 0)
        return JS_EXCEPTION;
    trfk_model_t* m = NULL;
    int rc = trfk_model_create(&cfg, &m);
    if (rc != TRFK_OK)
        return throw_trfk_rc(ctx, "Transformer", rc);
    return dyn_res_wrap(ctx, new_target, g_trf_cid, m, trf_model_dispose);
}

static JSValue trf_create_kv(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynResource* r = dyn_res_get(ctx, this_val, g_trf_cid);
    if (!r)
        return JS_EXCEPTION;
    int64_t msl = 0;
    dyn_res_hold(ctx, r);
    if (argc > 0 && !JS_IsUndefined(argv[0]) && dyn_arg_int(ctx, argv[0], "createKVCache", "maxSeqLen", 0, TRFK_MAX_SEQ, &msl) < 0)
        return JS_EXCEPTION;
    if (r->closed || !r->native)
        return JS_ThrowTypeError(ctx, "Transformer is closed");
    trfk_kv_t* kv = NULL;
    int rc = trfk_kv_create((const trfk_model_t*)r->native, (uint32_t)msl, &kv);
    if (rc != TRFK_OK)
        return throw_trfk_rc(ctx, "createKVCache", rc);
    return dyn_res_wrap(ctx, JS_UNDEFINED, g_kv_cid, kv, trf_kv_dispose);
}

static JSValue trf_forward_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynResource* r = dyn_res_get(ctx, this_val, g_trf_cid);
    if (!r)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "forward requires tokens");
    dyn_res_hold(ctx, r);
    uint32_t* toks = NULL;
    size_t slen = 0;
    if (read_tokens(ctx, argv[0], "forward", &toks, &slen) < 0)
        return JS_EXCEPTION;

    JSValue kvv = JS_UNDEFINED;
    DynResource* rkv = NULL;
    uint32_t steps = 0;
    int full = 0;
    if (argc > 1 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        static const char* const allowed[] = { "kv", "steps", "fullLogits" };
        if (dyn_opts_bag(ctx, argc, argv, 1, allowed, (int)countof(allowed), "forward") < 0
            || get_opt_kv(ctx, argv[1], "forward", &kvv, &rkv) < 0
            || opt_u32(ctx, argv[1], "steps", "forward", 0u, &steps) < 0
            || dyn_opt_bool(ctx, argv[1], "fullLogits", "forward", &full) < 0) {
            JS_FreeValue(ctx, kvv);
            free(toks);
            return JS_EXCEPTION;
        }
    }
    if (r->closed || !r->native) {
        JS_FreeValue(ctx, kvv);
        free(toks);
        return JS_ThrowTypeError(ctx, "Transformer is closed");
    }
    if (r->async_users != 0) {
        JS_FreeValue(ctx, kvv);
        free(toks);
        return JS_ThrowTypeError(ctx, "forward: Transformer is busy in generateStream");
    }
    if (rkv && (rkv->closed || !rkv->native || rkv->async_users != 0)) {
        JS_FreeValue(ctx, kvv);
        free(toks);
        return JS_ThrowTypeError(ctx, "forward: invalid or busy KVCache");
    }
    trfk_model_t* m = (trfk_model_t*)r->native;
    trfk_kv_t* kv = rkv ? (trfk_kv_t*)rkv->native : NULL;
    uint32_t V = trfk_model_config(m)->vocab_size;
    size_t nout = (size_t)V, lbytes = 0;
    if ((full && DYN_CKD_MUL(&nout, slen, (size_t)V))
        || DYN_CKD_MUL(&lbytes, nout, sizeof(float))) {
        JS_FreeValue(ctx, kvv);
        free(toks);
        return JS_ThrowOutOfMemory(ctx);
    }
    float* logits = (float*)malloc(lbytes);
    if (!logits) {
        JS_FreeValue(ctx, kvv);
        free(toks);
        return JS_ThrowOutOfMemory(ctx);
    }

    trfk_fwd_stats_t st = { 0 };
    int rc = trfk_forward(m, toks, slen, kv, steps, full, logits, &st);
    JS_FreeValue(ctx, kvv);
    free(toks);
    if (rc != TRFK_OK) {
        free(logits);
        return throw_trfk_rc(ctx, "forward", rc);
    }

    JSValue out = JS_NewObject(ctx);
    if (JS_IsException(out)
        || set_prop(ctx, out, "logits", make_typed_copy(ctx, logits, nout, sizeof(float), JS_TYPED_ARRAY_FLOAT32)) < 0
        || set_prop(ctx, out, "meanSteps", JS_NewFloat64(ctx, (double)st.mean_steps)) < 0
        || set_prop(ctx, out, "ponderLoss", JS_NewFloat64(ctx, (double)st.ponder_loss)) < 0) {
        free(logits);
        JS_FreeValue(ctx, out);
        return JS_EXCEPTION;
    }
    free(logits);
    return out;
}

static JSValue trf_step_into_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynResource* r = dyn_res_get(ctx, this_val, g_trf_cid);
    if (!r)
        return JS_EXCEPTION;
    if (argc < 3)
        return JS_ThrowTypeError(ctx, "stepInto requires token, kv, outLogits");
    dyn_res_hold(ctx, r);
    int64_t tok = 0, steps = 0;
    if (dyn_arg_int(ctx, argv[0], "stepInto", "token", 0, UINT32_MAX, &tok) < 0)
        return JS_EXCEPTION;
    DynResource* rkv = dyn_res_get(ctx, argv[1], g_kv_cid);
    if (!rkv)
        return JS_EXCEPTION;
    dyn_res_hold(ctx, rkv);
    if (argc > 3 && !JS_IsUndefined(argv[3]) && dyn_arg_int(ctx, argv[3], "stepInto", "steps", 0, TRFK_MAX_STEPS, &steps) < 0)
        return JS_EXCEPTION;
    DynTaView dv;
    if (dyn_ta_view(ctx, argv[2], DYN_TA_F32 | DYN_TA_WRITE, "stepInto", "outLogits", &dv) < 0)
        return JS_EXCEPTION;
    if (r->closed || !r->native)
        return JS_ThrowTypeError(ctx, "Transformer is closed");
    if (r->async_users != 0)
        return JS_ThrowTypeError(ctx, "stepInto: Transformer is busy in generateStream");
    if (rkv->closed || !rkv->native || rkv->async_users != 0)
        return JS_ThrowTypeError(ctx, "stepInto: invalid or busy KVCache");
    trfk_model_t* m = (trfk_model_t*)r->native;
    uint32_t V = trfk_model_config(m)->vocab_size;
    if (dv.n < (size_t)V)
        return JS_ThrowRangeError(ctx, "stepInto: outLogits Float32Array too small");

    trfk_fwd_stats_t st = { 0 };
    int rc = trfk_step_into(m, (uint32_t)tok, (trfk_kv_t*)rkv->native, (uint32_t)steps, (float*)dv.ptr, &st);
    if (rc != TRFK_OK)
        return throw_trfk_rc(ctx, "stepInto", rc);
    JSValue res = JS_NewObject(ctx);
    if (JS_IsException(res)
        || set_prop(ctx, res, "meanSteps", JS_NewFloat64(ctx, (double)st.mean_steps)) < 0
        || set_prop(ctx, res, "ponderLoss", JS_NewFloat64(ctx, (double)st.ponder_loss)) < 0) {
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    return res;
}

static JSValue trf_generate_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynResource* r = dyn_res_get(ctx, this_val, g_trf_cid);
    if (!r)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "generate requires prompt tokens");
    dyn_res_hold(ctx, r);
    uint32_t* prompt = NULL;
    size_t plen = 0;
    if (read_tokens(ctx, argv[0], "generate", &prompt, &plen) < 0)
        return JS_EXCEPTION;

    trfk_gen_opts_t gopt = { 1.0f, 0u, 1.0f, 0.0f, 1.0f, 16u, -1, 0u, 42u };
    JSValue kvv = JS_UNDEFINED;
    DynResource* rkv = NULL;
    if (trf_parse_gen_opts(ctx, argc, argv, 1, "generate", 0, &gopt, &kvv, &rkv, NULL) < 0) {
        JS_FreeValue(ctx, kvv);
        free(prompt);
        return JS_EXCEPTION;
    }
    if (r->closed || !r->native) {
        JS_FreeValue(ctx, kvv);
        free(prompt);
        return JS_ThrowTypeError(ctx, "Transformer is closed");
    }
    if (r->async_users != 0) {
        JS_FreeValue(ctx, kvv);
        free(prompt);
        return JS_ThrowTypeError(ctx, "generate: Transformer is busy in generateStream");
    }
    if (rkv && (rkv->closed || !rkv->native || rkv->async_users != 0)) {
        JS_FreeValue(ctx, kvv);
        free(prompt);
        return JS_ThrowTypeError(ctx, "generate: invalid or busy KVCache");
    }
    if (gopt.max_tokens == 0u || gopt.max_tokens > TRFK_MAX_SEQ) {
        JS_FreeValue(ctx, kvv);
        free(prompt);
        return JS_ThrowRangeError(ctx, "generate: maxTokens out of range");
    }
    uint32_t* out_toks = (uint32_t*)malloc((size_t)gopt.max_tokens * sizeof(uint32_t));
    if (!out_toks) {
        JS_FreeValue(ctx, kvv);
        free(prompt);
        return JS_ThrowOutOfMemory(ctx);
    }
    size_t got = 0;
    trfk_fwd_stats_t st = { 0 };
    int rc = trfk_generate((trfk_model_t*)r->native, prompt, plen, rkv ? (trfk_kv_t*)rkv->native : NULL,
        &gopt, out_toks, &got, &st);
    JS_FreeValue(ctx, kvv);
    free(prompt);
    if (rc != TRFK_OK) {
        free(out_toks);
        return throw_trfk_rc(ctx, "generate", rc);
    }
    JSValue res = JS_NewObject(ctx);
    if (JS_IsException(res)
        || set_prop(ctx, res, "tokens", make_typed_copy(ctx, out_toks, got, sizeof(uint32_t), JS_TYPED_ARRAY_UINT32)) < 0
        || set_prop(ctx, res, "meanSteps", JS_NewFloat64(ctx, (double)st.mean_steps)) < 0) {
        free(out_toks);
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    free(out_toks);
    return res;
}

static JSValue trf_train_step_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const EnumEntry opt_tbl[] = { { "adamw", TRFK_OPT_ADAMW }, { "muon", TRFK_OPT_MUON } };
    DynResource* r = dyn_res_get(ctx, this_val, g_trf_cid);
    if (!r)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "trainStep requires inputTokens and targetTokens");
    dyn_res_hold(ctx, r);
    uint32_t *inp = NULL, *tgt = NULL;
    size_t ilen = 0, tlen = 0;
    if (read_tokens(ctx, argv[0], "trainStep", &inp, &ilen) < 0)
        return JS_EXCEPTION;
    if (read_tokens(ctx, argv[1], "trainStep", &tgt, &tlen) < 0) {
        free(inp);
        return JS_EXCEPTION;
    }
    if (ilen != tlen) {
        free(inp);
        free(tgt);
        return JS_ThrowRangeError(ctx, "trainStep: input/target length mismatch");
    }

    trfk_train_opts_t topt = { 1e-3f, 0.01f, 0.9f, 0.999f, 1e-8f, 1.0f, 0u, 0u, TRFK_OPT_ADAMW };
    if (argc > 2 && !JS_IsUndefined(argv[2]) && !JS_IsNull(argv[2])) {
        static const char* const allowed[] = { "lr", "weightDecay", "beta1", "beta2", "eps", "gradClip", "steps", "bpttSteps", "optimizer" };
        int opt_kind = TRFK_OPT_ADAMW;
        if (dyn_opts_bag(ctx, argc, argv, 2, allowed, (int)countof(allowed), "trainStep") < 0
            || opt_f32(ctx, argv[2], "lr", "trainStep", 1e-3f, &topt.lr) < 0
            || opt_f32(ctx, argv[2], "weightDecay", "trainStep", 0.01f, &topt.weight_decay) < 0
            || opt_f32(ctx, argv[2], "beta1", "trainStep", 0.9f, &topt.beta1) < 0
            || opt_f32(ctx, argv[2], "beta2", "trainStep", 0.999f, &topt.beta2) < 0
            || opt_f32(ctx, argv[2], "eps", "trainStep", 1e-8f, &topt.eps) < 0
            || opt_f32(ctx, argv[2], "gradClip", "trainStep", 1.0f, &topt.grad_clip) < 0
            || opt_u32(ctx, argv[2], "steps", "trainStep", 0u, &topt.steps) < 0
            || opt_u32(ctx, argv[2], "bpttSteps", "trainStep", 0u, &topt.bptt_steps) < 0
            || parse_enum_str(ctx, argv[2], "optimizer", "trainStep", opt_tbl, countof(opt_tbl), TRFK_OPT_ADAMW, &opt_kind) < 0) {
            free(inp);
            free(tgt);
            return JS_EXCEPTION;
        }
        topt.optimizer = (trfk_opt_t)opt_kind;
    }

    if (r->closed || !r->native) {
        free(inp);
        free(tgt);
        return JS_ThrowTypeError(ctx, "Transformer is closed");
    }
    if (r->async_users != 0) {
        free(inp);
        free(tgt);
        return JS_ThrowTypeError(ctx, "trainStep: Transformer is busy in generateStream");
    }
    trfk_train_res_t tres = { 0 };
    int rc = trfk_train_step((trfk_model_t*)r->native, inp, tgt, ilen, &topt, &tres);
    free(inp);
    free(tgt);
    if (rc != TRFK_OK)
        return throw_trfk_rc(ctx, "trainStep", rc);
    JSValue out = JS_NewObject(ctx);
    if (JS_IsException(out)
        || set_prop(ctx, out, "loss", JS_NewFloat64(ctx, (double)tres.loss)) < 0
        || set_prop(ctx, out, "ponderLoss", JS_NewFloat64(ctx, (double)tres.ponder_loss)) < 0
        || set_prop(ctx, out, "gradNorm", JS_NewFloat64(ctx, (double)tres.grad_norm)) < 0
        || set_prop(ctx, out, "meanSteps", JS_NewFloat64(ctx, (double)tres.mean_steps)) < 0) {
        JS_FreeValue(ctx, out);
        return JS_EXCEPTION;
    }
    return out;
}

static JSValue trf_tensor_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynResource* r = dyn_res_get(ctx, this_val, g_trf_cid);
    if (!r)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "tensor requires name");
    const char* name = dyn_arg_cstr_nonul(ctx, argv[0], "tensor", "name");
    if (!name)
        return JS_EXCEPTION;
    float* ptr = NULL;
    size_t n = 0;
    int rc = trfk_get_tensor((const trfk_model_t*)r->native, name, &ptr, &n);
    JS_FreeCString(ctx, name);
    if (rc != TRFK_OK)
        return JS_NULL;
    return make_typed_copy(ctx, ptr, n, sizeof(float), JS_TYPED_ARRAY_FLOAT32);
}

static void trf_ab_release(JSRuntime* rt, void* opaque, void* ptr)
{
    (void)rt;
    (void)ptr;
    trfk_model_release((trfk_model_t*)opaque);
}

static JSValue trf_tensor_view_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynResource* r = dyn_res_get(ctx, this_val, g_trf_cid);
    if (!r)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "tensorView requires name");
    dyn_res_hold(ctx, r);
    const char* name = dyn_arg_cstr_nonul(ctx, argv[0], "tensorView", "name");
    if (!name)
        return JS_EXCEPTION;
    if (r->closed || !r->native) {
        JS_FreeCString(ctx, name);
        return JS_ThrowTypeError(ctx, "Transformer is closed");
    }
    float* ptr = NULL;
    size_t n = 0;
    trfk_model_t* m = (trfk_model_t*)r->native;
    int rc = trfk_get_tensor(m, name, &ptr, &n);
    JS_FreeCString(ctx, name);
    if (rc != TRFK_OK)
        return JS_NULL;
    if (n == 0u) {
        JSValue len = JS_NewInt32(ctx, 0);
        return JS_NewTypedArray(ctx, 1, &len, JS_TYPED_ARRAY_FLOAT32);
    }
    if (n > (size_t)INT32_MAX / sizeof(float))
        return JS_ThrowRangeError(ctx, "tensorView: tensor too large");
    trfk_model_retain(m);
    JSValue ab = JS_NewArrayBuffer(ctx, (uint8_t*)ptr, n * sizeof(float), trf_ab_release, m, 0);
    if (JS_IsException(ab)) {
        trfk_model_release(m);
        return JS_EXCEPTION;
    }
    JSValue ta_args[3] = { ab, JS_UNDEFINED, JS_UNDEFINED };
    JSValue ta = JS_NewTypedArray(ctx, 3, ta_args, JS_TYPED_ARRAY_FLOAT32);
    JS_FreeValue(ctx, ab);
    return ta;
}

static JSValue trf_save_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynResource* r = dyn_res_get(ctx, this_val, g_trf_cid);
    if (!r)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "save requires path");
    const char* path = dyn_arg_cstr_nonul(ctx, argv[0], "save", "path");
    if (!path)
        return JS_EXCEPTION;
    int rc = trfk_save((const trfk_model_t*)r->native, path);
    JS_FreeCString(ctx, path);
    if (rc != TRFK_OK)
        return throw_trfk_rc(ctx, "save", rc);
    return JS_UNDEFINED;
}

static JSValue trf_load_st_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynResource* r = dyn_res_get(ctx, this_val, g_trf_cid);
    if (!r)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "loadSafetensors requires source");
    dyn_res_hold(ctx, r);
    unsigned flags = 0;
    if (parse_st_flags(ctx, argc, argv, 1, "loadSafetensors", &flags) < 0)
        return JS_EXCEPTION;
    if (r->closed || !r->native)
        return JS_ThrowTypeError(ctx, "Transformer is closed");
    if (r->async_users != 0)
        return JS_ThrowTypeError(ctx, "loadSafetensors: Transformer is busy in generateStream");
    size_t loaded = 0;
    if (load_st_into_model(ctx, (trfk_model_t*)r->native, argv[0], flags, "loadSafetensors", &loaded) < 0)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, (int64_t)loaded);
}

static JSValue trf_load_static(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Transformer.load requires path");
    const char* path = dyn_arg_cstr_nonul(ctx, argv[0], "Transformer.load", "path");
    if (!path)
        return JS_EXCEPTION;
    trfk_model_t* m = NULL;
    int rc = trfk_load(path, &m);
    JS_FreeCString(ctx, path);
    if (rc != TRFK_OK)
        return throw_trfk_rc(ctx, "Transformer.load", rc);
    return dyn_res_wrap(ctx, JS_UNDEFINED, g_trf_cid, m, trf_model_dispose);
}

static JSValue trf_from_st_static(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "Transformer.fromSafetensors requires config and source");
    trfk_config_t cfg;
    if (parse_trf_config(ctx, argv[0], "Transformer.fromSafetensors", &cfg) < 0)
        return JS_EXCEPTION;
    unsigned flags = 0;
    if (parse_st_flags(ctx, argc, argv, 2, "Transformer.fromSafetensors", &flags) < 0)
        return JS_EXCEPTION;
    trfk_model_t* m = NULL;
    int rc = trfk_model_create(&cfg, &m);
    if (rc != TRFK_OK)
        return throw_trfk_rc(ctx, "Transformer.fromSafetensors", rc);
    size_t loaded = 0;
    if (load_st_into_model(ctx, m, argv[1], flags, "Transformer.fromSafetensors", &loaded) < 0) {
        trfk_model_free(m);
        return JS_EXCEPTION;
    }
    return dyn_res_wrap(ctx, JS_UNDEFINED, g_trf_cid, m, trf_model_dispose);
}

static JSValue trf_get_param_count(JSContext* ctx, JSValueConst this_val)
{
    DynResource* r = (DynResource*)JS_GetOpaque2(ctx, this_val, g_trf_cid);
    if (!r)
        return JS_EXCEPTION;
    trfk_model_t* m = r->closed ? NULL : (trfk_model_t*)r->native;
    return JS_NewInt64(ctx, m ? (int64_t)trfk_model_param_count(m) : 0);
}

static const JSCFunctionListEntry trf_proto[] = {
    JS_CGETSET_DEF("paramCount", trf_get_param_count, NULL),
    JS_CFUNC_DEF("createKVCache", 0, trf_create_kv),
    JS_CFUNC_DEF("forward", 1, trf_forward_js),
    JS_CFUNC_DEF("stepInto", 3, trf_step_into_js),
    JS_CFUNC_DEF("generate", 1, trf_generate_js),
    JS_CFUNC_DEF("generateStream", 1, trf_generate_stream_js),
    JS_CFUNC_DEF("trainStep", 2, trf_train_step_js),
    JS_CFUNC_DEF("tensor", 1, trf_tensor_js),
    JS_CFUNC_DEF("tensorView", 1, trf_tensor_view_js),
    JS_CFUNC_DEF("save", 1, trf_save_js),
    JS_CFUNC_DEF("loadSafetensors", 1, trf_load_st_js),
};

static const JSCFunctionListEntry trf_statics[] = {
    JS_CFUNC_DEF("load", 1, trf_load_static),
    JS_CFUNC_DEF("fromSafetensors", 2, trf_from_st_static),
};

static JSValue kv_illegal_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    (void)new_target; (void)argc; (void)argv;
    return JS_ThrowTypeError(ctx, "KVCache: use transformer.createKVCache()");
}

static int trf_mod_init(JSContext* ctx, JSModuleDef* m)
{
    if (dyn_register_class(ctx, m, &g_kv_cid, &kv_cls, kv_proto, (int)countof(kv_proto),
            kv_illegal_ctor, "KVCache") < 0)
        return -1;
    if (trf_stream_init_class(ctx, m) < 0)
        return -1;
    return dyn_register_class_static(ctx, m, &g_trf_cid, &trf_cls, trf_proto, (int)countof(trf_proto),
        trf_statics, (int)countof(trf_statics), trf_ctor, "Transformer");
}

int js_nat_init_transformer(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:transformer", trf_mod_init);
    if (!m)
        return -1;
    if (JS_AddModuleExport(ctx, m, "Transformer") < 0 || JS_AddModuleExport(ctx, m, "KVCache") < 0)
        return -1;
    return 0;
}

#endif
