#include "nlp-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_NLP)

typedef struct {
    uint8_t* data;
    size_t n;
    int validate;
    dyn_tk_out_t out;
    int rc;
    size_t bad;
    size_t hit_idx;
    size_t hit_off;
} NlpItem;

typedef struct {
    dyn_tk_vocab_t* v;
    uint8_t* mode;
    NlpItem* items;
    size_t nitems;
    int batch;
    const char* who;
    NlpStop stop;
} NlpJob;

JSValue nlp_reject(JSContext* ctx)
{
    JSValue funcs[2], e, p, r;
    if (JS_HasUncatchableException(ctx))
        return JS_EXCEPTION;
    e = JS_GetException(ctx);
    p = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(p)) {
        JS_FreeValue(ctx, e);
        return p;
    }
    r = JS_Call(ctx, funcs[1], JS_UNDEFINED, 1, (JSValueConst*)&e);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, e);
    JS_FreeValue(ctx, funcs[0]);
    JS_FreeValue(ctx, funcs[1]);
    return p;
}

static void nlp_job_free(NlpJob* j)
{
    size_t i;
    if (!j)
        return;
    for (i = 0; i < j->nitems; i++) {
        free(j->items[i].data);
        free(j->items[i].out.ids);
    }
    free(j->items);
    free(j->mode);
    dyn_tk_vocab_unref(j->v);
    free(j);
}

static int nlp_job_work(NlpJob* j)
{
    size_t i, total = 0, slots = 256;
    dyn_tk_enc_t* e;
    for (i = 0; i < j->nitems; i++)
        total += j->items[i].n;
    while (slots < NLP_CACHE_SLOTS && slots < total / 16)
        slots *= 2;
    e = dyn_tk_enc_new(j->v, slots);
    for (i = 0; i < j->nitems; i++) {
        NlpItem* it = &j->items[i];
        size_t rd = 0, bad = 0;
        it->out.grow = 1;
        if (nlp_stop(&j->stop, it->n))
            break;
        if (!e) {
            it->rc = DYN_TK_E_NOMEM;
            continue;
        }
        if (it->validate && !dyn_tk_utf8_valid(it->data, it->n, &bad)) {
            it->rc = DYN_TK_E_UTF8;
            it->bad = bad;
            continue;
        }
        it->rc = dyn_tk_encode(e, it->data, it->n, j->mode, &it->out, &rd);
        it->hit_idx = dyn_tk_enc_hit_index(e);
        it->hit_off = dyn_tk_enc_hit_offset(e);
    }
    dyn_tk_enc_free(e);
    return 0;
}

static JSValue nlp_job_entry(JSContext* ctx, void* arg)
{
    NlpJob* j = (NlpJob*)arg;
    JSValue res = JS_UNDEFINED;
    size_t i;
    j->stop.ctx = ctx;
    (void)DYN_OFFLOAD_CPU(nlp_job_work(j));
    if (j->stop.stopped) {
        res = nlp_stop_throw(ctx, j->who);
        nlp_job_free(j);
        return res;
    }
    for (i = 0; i < j->nitems; i++) {
        NlpItem* it = &j->items[i];
        if (it->rc != 0) {
            res = nlp_throw_encode(ctx, j->v, it->rc, it->hit_idx, it->hit_off, it->bad, j->who);
            nlp_job_free(j);
            return res;
        }
    }
    if (!j->batch) {
        res = nlp_result(ctx, &j->items[0].out);
        j->items[0].out.ids = NULL;
    } else {
        res = JS_NewArray(ctx);
        for (i = 0; !JS_IsException(res) && i < j->nitems; i++) {
            JSValue ta = nlp_result(ctx, &j->items[i].out);
            j->items[i].out.ids = NULL;
            if (JS_IsException(ta) || JS_SetPropertyUint32(ctx, res, (uint32_t)i, ta) < 0) {
                JS_FreeValue(ctx, res);
                res = JS_EXCEPTION;
            }
        }
    }
    nlp_job_free(j);
    return res;
}

static int nlp_item_copy(JSContext* ctx, JSValueConst v, NlpItem* it, const char* who)
{
    NlpText t;
    if (nlp_text_get(ctx, v, &t, who, 0) < 0)
        return -1;
    it->data = (uint8_t*)malloc(t.n ? t.n : 1);
    if (!it->data) {
        nlp_text_free(ctx, &t);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    memcpy(it->data, t.p, t.n);
    it->n = t.n;
    it->validate = !t.is_string;
    nlp_text_free(ctx, &t);
    return 0;
}

static JSValue nlp_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    static const char* const who[] = { "Tokenizer.encodeOffload", "Tokenizer.encodeBatchOffload" };
    NlpTok* tok = nlp_tok_of(ctx, this_val);
    NlpJob* j = NULL;
    JSValue* vals = NULL;
    int64_t len = 1, i, got = 0;
    JSValue p;
    if (!tok)
        goto fail;
    if (magic == 2) {
        if (tok->hf)
            return nlp_hf_encode_batch_full_offload(ctx, tok, argc, argv);
        JS_ThrowTypeError(ctx, "Tokenizer.encodeBatchFullOffload: only tokenizers made by Tokenizer.fromJSON have padding and masks");
        goto fail;
    }
    if (tok->hf)
        return nlp_hf_offload(ctx, tok, argc, argv, magic);
    j = (NlpJob*)calloc(1, sizeof *j);
    if (!j) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    j->who = who[magic];
    j->batch = magic;
    if (nlp_modes(ctx, tok, argc > 1 ? argv[1] : JS_UNDEFINED, who[magic], &j->mode) < 0)
        goto fail;
    if (magic == 1) {
        if (argc < 1 || !JS_IsObject(argv[0])) {
            JS_ThrowTypeError(ctx, "%s: texts must be an array of strings or Uint8Arrays", who[magic]);
            goto fail;
        }
        if (dyn_js_len(ctx, argv[0], &len) < 0)
            goto fail;
        if (len < 0 || len > (1 << 24)) {
            JS_ThrowRangeError(ctx, "%s: at most 2^24 texts per call", who[magic]);
            goto fail;
        }
    }
    vals = (JSValue*)calloc((size_t)len + 1, sizeof *vals);
    j->items = (NlpItem*)calloc((size_t)len + 1, sizeof *j->items);
    if (!vals || !j->items) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    if (magic == 1) {
        for (i = 0; i < len; i++) {
            vals[i] = JS_GetPropertyUint32(ctx, argv[0], (uint32_t)i);
            got++;
            if (JS_IsException(vals[i]))
                goto fail;
        }
    } else {
        vals[0] = JS_DupValue(ctx, argc > 0 ? argv[0] : JS_UNDEFINED);
        got = 1;
    }
    j->nitems = (size_t)len;
    for (i = 0; i < len; i++)
        if (nlp_item_copy(ctx, vals[i], &j->items[i], who[magic]) < 0)
            goto fail;
    for (i = 0; i < got; i++)
        JS_FreeValue(ctx, vals[i]);
    free(vals);
    vals = NULL;
    j->v = dyn_tk_vocab_ref(tok->v);
    p = dyn_fiber_start(ctx, nlp_job_entry, j);
    if (JS_IsException(p))
        nlp_job_free(j);
    return p;
fail:
    for (i = 0; i < got; i++)
        JS_FreeValue(ctx, vals[i]);
    free(vals);
    nlp_job_free(j);
    return nlp_reject(ctx);
}

static const JSCFunctionListEntry nlp_async_proto[] = {
    JS_CFUNC_MAGIC_DEF("encodeOffload", 1, nlp_async, 0),
    JS_CFUNC_MAGIC_DEF("encodeBatchOffload", 1, nlp_async, 1),
    JS_CFUNC_MAGIC_DEF("encodeBatchFullOffload", 1, nlp_async, 2),
};

int nlp_async_register(JSContext* ctx, JSValueConst proto)
{
    return JS_SetPropertyFunctionList(ctx, proto, nlp_async_proto, (int)countof(nlp_async_proto));
}

#endif
