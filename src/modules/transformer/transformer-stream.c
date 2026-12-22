#ifdef CONFIG_NATIVE_MODULE_TRANSFORMER

#include "transformer-internal.h"
#include "core/dyn-harden.h"
#include <stdlib.h>
#include <string.h>

static JSClassID g_trf_stream_cid = 0;

typedef struct TrfRetWait {
    JSValue promise;
    JSValue value;
    int is_throw;
    struct TrfRetWait* next;
} TrfRetWait;

typedef struct {
    JSValue trf_obj;
    JSValue kv_obj;
    JSValue signal;
    JSValue self_ref;
    TrfRetWait* ret_head;
    TrfRetWait* ret_tail;
    trfk_model_t* model;
    trfk_kv_t* kv;
    trfk_kv_t* owned_kv;
    uint32_t* prompt;
    size_t prompt_len;
    uint32_t* history;
    size_t generated;
    uint32_t orig_kv_len;
    uint32_t last_tok;
    uint32_t sampled_tok;
    float* logits;
    trfk_gen_opts_t gopt;
    uint64_t rng;
    int prefilled;
    int inflight;
    int done;
    int cancel;
    int stop_after;
    int step_rc;
    int held_trf;
    int held_kv;
} TrfStream;

static void trf_stream_release_native(TrfStream* st)
{
    if (st->held_trf) {
        DynResource* r = (DynResource*)JS_GetOpaque(st->trf_obj, g_trf_cid);
        if (r && r->async_users > 0)
            r->async_users--;
        st->held_trf = 0;
    }
    if (st->held_kv) {
        DynResource* r = (DynResource*)JS_GetOpaque(st->kv_obj, g_kv_cid);
        if (r && r->async_users > 0)
            r->async_users--;
        st->held_kv = 0;
    }
    if (st->model) {
        trfk_model_release(st->model);
        st->model = NULL;
    }
    if (st->owned_kv) {
        trfk_kv_free(st->owned_kv);
        st->owned_kv = NULL;
    }
    st->kv = NULL;
    free(st->logits);
    st->logits = NULL;
    free(st->prompt);
    st->prompt = NULL;
    free(st->history);
    st->history = NULL;
}

static void trf_stream_cleanup(JSContext* ctx, TrfStream* st)
{
    st->done = 1;
    trf_stream_release_native(st);
    JS_FreeValue(ctx, st->trf_obj);
    st->trf_obj = JS_UNDEFINED;
    JS_FreeValue(ctx, st->kv_obj);
    st->kv_obj = JS_UNDEFINED;
    JS_FreeValue(ctx, st->signal);
    st->signal = JS_UNDEFINED;
}

static void trf_stream_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    TrfStream* st = (TrfStream*)JS_GetOpaque(val, g_trf_stream_cid);
    if (!st)
        return;
    JS_MarkValue(rt, st->trf_obj, mark_func);
    JS_MarkValue(rt, st->kv_obj, mark_func);
    JS_MarkValue(rt, st->signal, mark_func);
    JS_MarkValue(rt, st->self_ref, mark_func);
    for (TrfRetWait* w = st->ret_head; w; w = w->next) {
        JS_MarkValue(rt, w->promise, mark_func);
        JS_MarkValue(rt, w->value, mark_func);
    }
}

static void trf_stream_finalizer(JSRuntime* rt, JSValue val)
{
    TrfStream* st = (TrfStream*)JS_GetOpaque(val, g_trf_stream_cid);
    if (!st)
        return;
    trf_stream_release_native(st);
    TrfRetWait* w = st->ret_head;
    while (w) {
        TrfRetWait* next = w->next;
        JS_FreeValueRT(rt, w->promise);
        JS_FreeValueRT(rt, w->value);
        js_free_rt(rt, w);
        w = next;
    }
    st->ret_head = st->ret_tail = NULL;
    JS_FreeValueRT(rt, st->trf_obj);
    JS_FreeValueRT(rt, st->kv_obj);
    JS_FreeValueRT(rt, st->signal);
    JS_FreeValueRT(rt, st->self_ref);
    js_free_rt(rt, st);
}

static JSClassDef trf_stream_cls = {
    "TransformerTokenStream",
    .finalizer = trf_stream_finalizer,
    .gc_mark = trf_stream_gc_mark,
};

static JSValue trf_iter_result(JSContext* ctx, JSValue value, int done)
{
    JSValue res = JS_NewObject(ctx);
    if (JS_IsException(res)) {
        JS_FreeValue(ctx, value);
        return JS_EXCEPTION;
    }
    if (JS_SetPropertyStr(ctx, res, "value", value) < 0
        || JS_SetPropertyStr(ctx, res, "done", JS_NewBool(ctx, done)) < 0) {
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    return res;
}

static JSValue trf_resolve_val(JSContext* ctx, JSValue val)
{
    if (JS_IsException(val))
        return JS_EXCEPTION;
    JSValue p = JS_NewPromisePending(ctx);
    if (JS_IsException(p)) {
        JS_FreeValue(ctx, val);
        return JS_EXCEPTION;
    }
    if (dyn_settle(ctx, p, val, 0) < 0) {
        JS_FreeValue(ctx, val);
        JS_FreeValue(ctx, p);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, val);
    return p;
}

static JSValue trf_reject_err(JSContext* ctx, JSValue err)
{
    if (JS_IsException(err))
        return JS_EXCEPTION;
    JSValue p = JS_NewPromisePending(ctx);
    if (JS_IsException(p)) {
        JS_FreeValue(ctx, err);
        return JS_EXCEPTION;
    }
    if (dyn_settle(ctx, p, err, 1) < 0) {
        JS_FreeValue(ctx, err);
        JS_FreeValue(ctx, p);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, err);
    return p;
}

static JSValue trf_reject_pending(JSContext* ctx)
{
    if (JS_HasUncatchableException(ctx))
        return JS_EXCEPTION;
    return trf_reject_err(ctx, JS_GetException(ctx));
}

static JSValue trf_abort_error(JSContext* ctx)
{
    JSValue err = JS_NewError(ctx);
    if (JS_IsException(err))
        return JS_EXCEPTION;
    if (JS_SetPropertyStr(ctx, err, "name", JS_NewString(ctx, "AbortError")) < 0
        || JS_SetPropertyStr(ctx, err, "message", JS_NewString(ctx, "generateStream aborted")) < 0) {
        JS_FreeValue(ctx, err);
        return JS_EXCEPTION;
    }
    return err;
}

static int trf_signal_aborted(JSContext* ctx, JSValueConst sig, int* out_aborted)
{
    *out_aborted = 0;
    if (JS_IsUndefined(sig))
        return 0;
    JSValue ab = JS_GetPropertyStr(ctx, sig, "aborted");
    if (JS_IsException(ab))
        return -1;
    int b = JS_ToBool(ctx, ab);
    JS_FreeValue(ctx, ab);
    if (b < 0)
        return -1;
    *out_aborted = b;
    return 0;
}

static void trf_stream_settle_ret_waiters(JSContext* ctx, TrfStream* st)
{
    TrfRetWait* w = st->ret_head;
    st->ret_head = st->ret_tail = NULL;
    while (w) {
        TrfRetWait* next = w->next;
        if (!JS_HasUncatchableException(ctx)) {
            if (w->is_throw) {
                (void)dyn_settle(ctx, w->promise, w->value, 1);
            } else {
                JSValue ir = trf_iter_result(ctx, JS_DupValue(ctx, w->value), 1);
                if (!JS_IsException(ir)) {
                    (void)dyn_settle(ctx, w->promise, ir, 0);
                    JS_FreeValue(ctx, ir);
                } else if (!JS_HasUncatchableException(ctx)) {
                    JSValue ex = JS_GetException(ctx);
                    (void)dyn_settle(ctx, w->promise, ex, 1);
                    JS_FreeValue(ctx, ex);
                }
            }
        }
        JS_FreeValue(ctx, w->promise);
        JS_FreeValue(ctx, w->value);
        js_free(ctx, w);
        w = next;
    }
}

static int trf_stream_step_work(TrfStream* st)
{
    trfk_fwd_stats_t stats = { 0 };
    if (!st->prefilled) {
        st->step_rc = trfk_forward(st->model, st->prompt, st->prompt_len, st->kv, st->gopt.steps, 0, st->logits, &stats);
        st->prefilled = 1;
    } else {
        st->step_rc = trfk_step_into(st->model, st->last_tok, st->kv, st->gopt.steps, st->logits, &stats);
    }
    if (st->step_rc != TRFK_OK)
        return st->step_rc;
    uint32_t vocab = trfk_model_config(st->model)->vocab_size;
    uint32_t next = trfk_sample_token(st->logits, vocab, st->history, st->generated, &st->gopt, &st->rng);
    st->history[st->generated++] = next;
    st->last_tok = next;
    st->sampled_tok = next;
    if ((st->gopt.eos_token >= 0 && (int32_t)next == st->gopt.eos_token)
        || trfk_kv_length(st->kv) >= trfk_kv_max_seq(st->kv)
        || st->generated >= st->gopt.max_tokens) {
        st->stop_after = 1;
    }
    return TRFK_OK;
}

static JSValue trf_stream_step_entry(JSContext* ctx, void* arg)
{
    TrfStream* st = (TrfStream*)arg;
    JSValue res = JS_EXCEPTION;
    (void)DYN_OFFLOAD_CPU_IF(dyn_fiber_any(), trf_stream_step_work(st));
    JSValue self_ref = st->self_ref;
    st->self_ref = JS_UNDEFINED;
    st->inflight = 0;
    if (JS_HasUncatchableException(ctx)) {
        trf_stream_cleanup(ctx, st);
        trf_stream_settle_ret_waiters(ctx, st);
        JS_FreeValue(ctx, self_ref);
        return JS_EXCEPTION;
    }
    if (st->step_rc != TRFK_OK && !st->owned_kv && st->kv)
        (void)trfk_kv_truncate(st->kv, st->orig_kv_len);
    if (st->cancel || st->done) {
        trf_stream_cleanup(ctx, st);
        res = trf_iter_result(ctx, JS_UNDEFINED, 1);
    } else if (st->step_rc != TRFK_OK) {
        int rc = st->step_rc;
        trf_stream_cleanup(ctx, st);
        res = trf_throw_rc(ctx, "generateStream", rc);
    } else {
        uint32_t tok = st->sampled_tok;
        if (st->stop_after)
            trf_stream_cleanup(ctx, st);
        res = trf_iter_result(ctx, JS_NewUint32(ctx, tok), 0);
        if (JS_IsException(res) && !st->done)
            trf_stream_cleanup(ctx, st);
    }
    trf_stream_settle_ret_waiters(ctx, st);
    JS_FreeValue(ctx, self_ref);
    return res;
}

static JSValue trf_stream_next(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    TrfStream* st = (TrfStream*)JS_GetOpaque2(ctx, this_val, g_trf_stream_cid);
    if (!st)
        return trf_reject_pending(ctx);
    if (st->done || st->cancel)
        return trf_resolve_val(ctx, trf_iter_result(ctx, JS_UNDEFINED, 1));
    if (st->inflight) {
        JS_ThrowTypeError(ctx, "generateStream: concurrent next() is not allowed");
        return trf_reject_pending(ctx);
    }
    int aborted = 0;
    if (trf_signal_aborted(ctx, st->signal, &aborted) < 0) {
        if (!st->inflight && !st->done)
            trf_stream_cleanup(ctx, st);
        return trf_reject_pending(ctx);
    }
    if (st->done || st->cancel)
        return trf_resolve_val(ctx, trf_iter_result(ctx, JS_UNDEFINED, 1));
    if (st->inflight) {
        JS_ThrowTypeError(ctx, "generateStream: concurrent next() is not allowed");
        return trf_reject_pending(ctx);
    }
    if (aborted) {
        trf_stream_cleanup(ctx, st);
        return trf_reject_err(ctx, trf_abort_error(ctx));
    }
    st->inflight = 1;
    st->self_ref = JS_DupValue(ctx, this_val);
    JSValue p = dyn_fiber_start(ctx, trf_stream_step_entry, st);
    if (JS_IsException(p)) {
        st->inflight = 0;
        JS_FreeValue(ctx, st->self_ref);
        st->self_ref = JS_UNDEFINED;
        trf_stream_cleanup(ctx, st);
        trf_stream_settle_ret_waiters(ctx, st);
        return trf_reject_pending(ctx);
    }
    return p;
}

static JSValue trf_stream_close_common(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int is_throw)
{
    TrfStream* st = (TrfStream*)JS_GetOpaque2(ctx, this_val, g_trf_stream_cid);
    if (!st)
        return trf_reject_pending(ctx);
    st->cancel = 1;
    JSValue val = (argc > 0) ? JS_DupValue(ctx, argv[0]) : JS_UNDEFINED;
    if (st->inflight) {
        JSValue p = JS_NewPromisePending(ctx);
        if (JS_IsException(p)) {
            JS_FreeValue(ctx, val);
            return JS_EXCEPTION;
        }
        TrfRetWait* w = (TrfRetWait*)js_malloc(ctx, sizeof(*w));
        if (!w) {
            JS_FreeValue(ctx, val);
            JS_FreeValue(ctx, p);
            return JS_EXCEPTION;
        }
        w->promise = JS_DupValue(ctx, p);
        w->value = val;
        w->is_throw = is_throw;
        w->next = NULL;
        if (st->ret_tail)
            st->ret_tail->next = w;
        else
            st->ret_head = w;
        st->ret_tail = w;
        return p;
    }
    if (!st->done)
        trf_stream_cleanup(ctx, st);
    return is_throw ? trf_reject_err(ctx, val) : trf_resolve_val(ctx, trf_iter_result(ctx, val, 1));
}

static JSValue trf_stream_return(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return trf_stream_close_common(ctx, this_val, argc, argv, 0);
}

static JSValue trf_stream_throw(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return trf_stream_close_common(ctx, this_val, argc, argv, 1);
}

static JSValue trf_stream_self(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return JS_DupValue(ctx, this_val);
}

static const JSCFunctionListEntry trf_stream_proto[] = {
    JS_CFUNC_DEF("next", 0, trf_stream_next),
    JS_CFUNC_DEF("return", 0, trf_stream_return),
    JS_CFUNC_DEF("throw", 0, trf_stream_throw),
    JS_CFUNC_DEF("[Symbol.asyncIterator]", 0, trf_stream_self),
};

int trf_stream_init_class(JSContext* ctx, JSModuleDef* m)
{
    (void)m;
    if (g_trf_stream_cid == 0 && JS_NewClassID(&g_trf_stream_cid) == 0)
        return -1;
    if (!JS_IsRegisteredClass(JS_GetRuntime(ctx), g_trf_stream_cid)
        && JS_NewClass(JS_GetRuntime(ctx), g_trf_stream_cid, &trf_stream_cls) < 0)
        return -1;
    JSValue proto = JS_NewObject(ctx);
    if (JS_IsException(proto))
        return -1;
    if (JS_SetPropertyFunctionList(ctx, proto, trf_stream_proto, (int)(sizeof(trf_stream_proto) / sizeof(trf_stream_proto[0]))) < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    JS_SetClassProto(ctx, g_trf_stream_cid, proto);
    return 0;
}

JSValue trf_generate_stream_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynResource* r = dyn_res_get(ctx, this_val, g_trf_cid);
    if (!r)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "generateStream requires prompt tokens");
    if (r->async_users != 0)
        return JS_ThrowTypeError(ctx, "generateStream: Transformer is busy in generateStream");
    dyn_res_hold(ctx, r);
    uint32_t* prompt = NULL;
    size_t plen = 0;
    if (trf_read_tokens(ctx, argv[0], "generateStream", &prompt, &plen) < 0)
        return JS_EXCEPTION;

    trfk_gen_opts_t gopt = { 1.0f, 0u, 1.0f, 0.0f, 1.0f, 16u, -1, 0u, 42u };
    JSValue kvv = JS_UNDEFINED, sigv = JS_UNDEFINED;
    DynResource* rkv = NULL;
    if (trf_parse_gen_opts(ctx, argc, argv, 1, "generateStream", 1, &gopt, &kvv, &rkv, &sigv) < 0) {
        JS_FreeValue(ctx, kvv);
        JS_FreeValue(ctx, sigv);
        free(prompt);
        return JS_EXCEPTION;
    }
    if (r->closed || !r->native || r->async_users != 0) {
        JS_FreeValue(ctx, kvv);
        JS_FreeValue(ctx, sigv);
        free(prompt);
        return JS_ThrowTypeError(ctx, r->async_users != 0 ? "generateStream: Transformer is busy in generateStream" : "Transformer is closed");
    }
    if (rkv && (rkv->closed || !rkv->native || rkv->async_users != 0)) {
        JS_FreeValue(ctx, kvv);
        JS_FreeValue(ctx, sigv);
        free(prompt);
        return JS_ThrowTypeError(ctx, "generateStream: invalid or busy KVCache");
    }
    if (gopt.max_tokens == 0u || gopt.max_tokens > TRFK_MAX_SEQ) {
        JS_FreeValue(ctx, kvv);
        JS_FreeValue(ctx, sigv);
        free(prompt);
        return JS_ThrowRangeError(ctx, "generateStream: maxTokens out of range");
    }

    trfk_model_t* m = (trfk_model_t*)r->native;
    const trfk_config_t* cfg = trfk_model_config(m);
    size_t vsz = (size_t)cfg->vocab_size;
    size_t lbytes = 0, hbytes = 0;
    if (DYN_CKD_MUL(&lbytes, vsz, sizeof(float)) || DYN_CKD_MUL(&hbytes, (size_t)gopt.max_tokens, sizeof(uint32_t))) {
        JS_FreeValue(ctx, kvv);
        JS_FreeValue(ctx, sigv);
        free(prompt);
        return JS_ThrowOutOfMemory(ctx);
    }

    TrfStream* st = (TrfStream*)js_mallocz(ctx, sizeof(*st));
    if (!st) {
        JS_FreeValue(ctx, kvv);
        JS_FreeValue(ctx, sigv);
        free(prompt);
        return JS_EXCEPTION;
    }
    st->trf_obj = JS_UNDEFINED;
    st->kv_obj = JS_UNDEFINED;
    st->signal = JS_UNDEFINED;
    st->self_ref = JS_UNDEFINED;
    st->logits = (float*)malloc(lbytes);
    st->history = (uint32_t*)malloc(hbytes);
    if (!st->logits || !st->history) {
        free(st->logits);
        free(st->history);
        js_free(ctx, st);
        JS_FreeValue(ctx, kvv);
        JS_FreeValue(ctx, sigv);
        free(prompt);
        return JS_ThrowOutOfMemory(ctx);
    }

    if (!rkv) {
        uint32_t need = (plen >= cfg->max_seq_len || gopt.max_tokens > cfg->max_seq_len - plen)
            ? cfg->max_seq_len
            : (uint32_t)(plen + gopt.max_tokens);
        int rc = trfk_kv_create(m, need, &st->owned_kv);
        if (rc != TRFK_OK) {
            free(st->logits);
            free(st->history);
            js_free(ctx, st);
            JS_FreeValue(ctx, kvv);
            JS_FreeValue(ctx, sigv);
            free(prompt);
            return trf_throw_rc(ctx, "generateStream", rc);
        }
        st->kv = st->owned_kv;
    } else {
        st->kv = (trfk_kv_t*)rkv->native;
        st->orig_kv_len = trfk_kv_length(st->kv);
    }

    JSValue obj = JS_NewObjectClass(ctx, (int)g_trf_stream_cid);
    if (JS_IsException(obj)) {
        trfk_kv_free(st->owned_kv);
        free(st->logits);
        free(st->history);
        js_free(ctx, st);
        JS_FreeValue(ctx, kvv);
        JS_FreeValue(ctx, sigv);
        free(prompt);
        return JS_EXCEPTION;
    }

    st->trf_obj = JS_DupValue(ctx, this_val);
    r->async_users++;
    st->held_trf = 1;
    if (rkv) {
        st->kv_obj = kvv;
        rkv->async_users++;
        st->held_kv = 1;
    } else {
        JS_FreeValue(ctx, kvv);
    }
    st->signal = sigv;
    st->model = m;
    trfk_model_retain(m);
    st->prompt = prompt;
    st->prompt_len = plen;
    st->gopt = gopt;
    st->rng = gopt.seed ? gopt.seed : 0x123456789abcdef0ull;
    JS_SetOpaque(obj, st);
    return obj;
}

#endif
