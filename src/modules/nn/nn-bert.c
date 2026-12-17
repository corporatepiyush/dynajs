#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nn-internal.h"
#include "core/dyn-sat.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_NN)

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

#define NN_MAX_BYTES ((size_t)1 << 32)
#define NN_MAX_BATCH (1u << 20)
#define NN_MAX_TOKENS ((size_t)1 << 26)
#define NN_OFFLOAD_WORK ((double)(1 << 22))

typedef struct {
    tk_st_file_t* f;
    tk_bert_t* b;
    tk_bert_weights_t w;
    tk_bert_layer_t* layers;
    void** owned;
    size_t nowned, capowned, tracked, owned_bytes;
    unsigned hidden, max_pos, vocab, nlayers, heads, labels;
    int running;
} nn_bert_t;

static JSClassID nn_bert_class_id, nn_cross_class_id;

static void nn_bert_dispose(void* p)
{
    nn_bert_t* e = (nn_bert_t*)p;
    size_t i;
    tk_bert_free(e->b);
    for (i = 0; i < e->nowned; i++)
        tk_free_hook(e->owned[i]);
    free(e->owned);
    free(e->layers);
    if (e->tracked)
        dyn_nat_untrack(e->tracked);
    tk_st_file_release(e->f);
    free(e);
}

static const JSClassDef nn_bert_class = {
    "BertEncoder",
    .finalizer = dyn_res_finalizer,
};

static const JSClassDef nn_cross_class = {
    "CrossEncoder",
    .finalizer = dyn_res_finalizer,
};

enum { NN_W_NATIVE = 0 };

typedef struct {
    tk_st_file_t* f;
    tk_bert_cfg_t cfg;
    char prefix[64];
    int has_prefix, wmode, head;
    double num_labels, label_names;
    nn_bert_t* e;
    int rc, kind;
    char msg[384];
    double work;
    nn_stop_t stop;
} nn_bcreate_t;

enum { BK_OK = 0, BK_RANGE, BK_OOM, BK_INTERNAL, BK_STOP };

#define BT_FAIL(j, k, ...) \
    do { \
        if (!(j)->kind) { \
            (j)->kind = (k); \
            snprintf((j)->msg, sizeof (j)->msg, __VA_ARGS__); \
        } \
    } while (0)

static void* bt_own(nn_bcreate_t* j, size_t bytes)
{
    nn_bert_t* e = j->e;
    void* p;
    if (e->nowned == e->capowned) {
        size_t nc = e->capowned ? e->capowned * 2 : 32;
        void** n = (void**)realloc(e->owned, nc * sizeof *n);
        if (!n) {
            BT_FAIL(j, BK_OOM, "out of memory");
            return NULL;
        }
        e->owned = n;
        e->capowned = nc;
    }
    p = tk_alloc_hook(64, (bytes + 63u) & ~(size_t)63u ? (bytes + 63u) & ~(size_t)63u : 64u);
    if (!p) {
        BT_FAIL(j, BK_OOM, "out of memory");
        return NULL;
    }
    e->owned[e->nowned++] = p;
    e->owned_bytes += bytes;
    return p;
}

static const tk_st_tensor_t* bt_find_in(nn_bcreate_t* j, const char* prefix, const char* tail, int must)
{
    char name[512];
    const tk_st_tensor_t* t;
    snprintf(name, sizeof name, "%s%s", prefix, tail);
    t = tk_st_find(tk_st_file_st(j->f), name, strlen(name));
    if (!t && must)
        BT_FAIL(j, BK_RANGE, "tensor '%s' is missing from the file", name);
    return t;
}

static const tk_st_tensor_t* bt_find(nn_bcreate_t* j, const char* tail, int must)
{
    return bt_find_in(j, j->prefix, tail, must);
}

static int bt_float_dt(int sd)
{
    return sd == TK_ST_F32 || sd == TK_ST_F16 || sd == TK_ST_BF16;
}

static const tk_st_tensor_t* bt_shape(nn_bcreate_t* j, const tk_st_tensor_t* t, int ndim, uint64_t d0, uint64_t d1)
{
    if (!t)
        return NULL;
    if (!bt_float_dt(t->dtype)) {
        BT_FAIL(j, BK_RANGE, "tensor '%s' has dtype %s; f32, f16 or bf16 is required", t->name, tk_st_dtype_name(t->dtype));
        return NULL;
    }
    if (t->ndim != ndim || t->shape[0] != d0 || (ndim == 2 && t->shape[1] != d1)) {
        BT_FAIL(j, BK_RANGE, "tensor '%s' has the wrong shape (expected %llu x %llu)", t->name, (unsigned long long)d0, (unsigned long long)(ndim == 2 ? d1 : 1));
        return NULL;
    }
    return t;
}

static int bt_dtype(int sd)
{
    return sd == TK_ST_F32 ? TK_F32 : sd == TK_ST_F16 ? TK_F16 : TK_BF16;
}

static const uint8_t* bt_data(nn_bcreate_t* j, const tk_st_tensor_t* t)
{
    return tk_st_data(tk_st_file_st(j->f), t);
}

static const float* bt_vec_ptr(nn_bcreate_t* j, const tk_st_tensor_t* t, size_t n)
{
    const uint8_t* d = bt_data(j, t);
    float* o;
    if (!t)
        return NULL;
    if (t->dtype == TK_ST_F32 && ((uintptr_t)d & 3u) == 0)
        return (const float*)(const void*)d;
    o = (float*)bt_own(j, n * sizeof(float));
    if (!o)
        return NULL;
    if (t->dtype == TK_ST_F32)
        memcpy(o, d, n * sizeof(float));
    else if (t->dtype == TK_ST_F16)
        tk_f16_to_f32_n(o, (const uint16_t*)(const void*)d, n);
    else
        tk_bf16_to_f32_n(o, (const uint16_t*)(const void*)d, n);
    return o;
}

static const float* bt_ln(nn_bcreate_t* j, const char* base, const char* w1, const char* w2, size_t n)
{
    char a[256];
    const tk_st_tensor_t* t;
    snprintf(a, sizeof a, "%s.%s", base, w1);
    t = bt_find(j, a, 0);
    if (!t) {
        snprintf(a, sizeof a, "%s.%s", base, w2);
        t = bt_find(j, a, 1);
    }
    return bt_vec_ptr(j, bt_shape(j, t, 1, n, 0), n);
}

static int bt_table(nn_bcreate_t* j, const char* tail, uint64_t rows, uint64_t cols, int copy_misaligned, tk_bert_mat_t* m)
{
    const tk_st_tensor_t* t = bt_shape(j, bt_find(j, tail, 1), 2, rows, cols);
    const uint8_t* d;
    if (!t)
        return -1;
    d = bt_data(j, t);
    m->dtype = bt_dtype(t->dtype);
    m->data = d;
    if (copy_misaligned && t->dtype == TK_ST_F32 && ((uintptr_t)d & 3u)) {
        float* o = (float*)bt_own(j, (size_t)(rows * cols) * sizeof(float));
        if (!o)
            return -1;
        memcpy(o, d, (size_t)(rows * cols) * sizeof(float));
        m->data = o;
    }
    return 0;
}

static void bt_to_f32(const tk_st_tensor_t* t, const uint8_t* d, size_t off, size_t c, float* tmp)
{
    if (t->dtype == TK_ST_F32)
        memcpy(tmp, d + off * 4, c * 4);
    else if (t->dtype == TK_ST_F16)
        tk_f16_to_f32_n(tmp, (const uint16_t*)(const void*)(d + off * 2), c);
    else
        tk_bf16_to_f32_n(tmp, (const uint16_t*)(const void*)(d + off * 2), c);
}

static int bt_proj(nn_bcreate_t* j, const char* tail, uint64_t rows, uint64_t cols, tk_bert_mat_t* m)
{
    const tk_st_tensor_t* t = bt_shape(j, bt_find(j, tail, 1), 2, rows, cols);
    const uint8_t* d;
    size_t n = (size_t)(rows * cols), done = 0;
    int target = j->wmode;
    float tmp[4096];
    void* o;
    if (!t)
        return -1;
    d = bt_data(j, t);
    if (target == NN_W_NATIVE || (target == TK_F32 && t->dtype == TK_ST_F32) || (target == TK_F16 && t->dtype == TK_ST_F16)) {
        m->data = d;
        m->dtype = bt_dtype(t->dtype);
        return 0;
    }
    if ((target == TK_Q8_0 || target == TK_Q4_0) && cols % TK_QBLOCK) {
        BT_FAIL(j, BK_RANGE, "weights \"%s\": the input dimension %llu of '%s' is not a multiple of 32", target == TK_Q8_0 ? "q8_0" : "q4_0", (unsigned long long)cols, t->name);
        return -1;
    }
    {
        int rc2 = 0;
        size_t bytes = tk_nbytes(target, n, &rc2);
        if (rc2) {
            BT_FAIL(j, BK_RANGE, "tensor '%s' is too large to convert", t->name);
            return -1;
        }
        o = bt_own(j, bytes);
    }
    if (!o)
        return -1;
    j->work += (double)n;
    while (done < n) {
        size_t c = n - done < 4096 ? n - done : 4096;
        int rc = TK_OK;
        if (nn_stop(&j->stop)) {
            BT_FAIL(j, BK_STOP, "interrupted");
            return -1;
        }
        bt_to_f32(t, d, done, c, tmp);
        if (target == TK_F32)
            memcpy((float*)o + done, tmp, c * 4);
        else if (target == TK_F16)
            tk_f32_to_f16_n((uint16_t*)o + done, tmp, c);
        else if (target == TK_Q8_0)
            rc = tk_quantize_q8_0(tmp, c, (tk_q8_0_t*)o + done / TK_QBLOCK);
        else
            rc = tk_quantize_q4_0(tmp, c, (tk_q4_0_t*)o + done / TK_QBLOCK);
        if (rc != TK_OK) {
            BT_FAIL(j, BK_RANGE, "tensor '%s' has a value that cannot be quantized (NaN, Infinity or beyond the f16 block scale)", t->name);
            return -1;
        }
        done += c;
    }
    m->data = o;
    m->dtype = target;
    return 0;
}

#define NN_ROBERTA_MSG "RoBERTa-family weights are not supported: their positions start at pad_token_id + 1, this encoder numbers them from 0"

static void bt_layer_names(char* dst, size_t cap, unsigned l, const char* tail)
{
    snprintf(dst, cap, "encoder.layer.%u.%s", l, tail);
}

static int bt_build(nn_bcreate_t* j)
{
    static const char* const prefixes[] = { "", "bert.", "model.", "roberta.", "0.auto_model." };
    nn_bert_t* e = j->e;
    tk_bert_cfg_t* c = &j->cfg;
    uint64_t h = c->hidden, in = c->inter;
    unsigned l;
    size_t i;
    char nm[300], nb[300];
    if (!j->has_prefix) {
        for (i = 0; i < countof(prefixes); i++) {
            j->prefix[0] = 0;
            snprintf(j->prefix, sizeof j->prefix, "%s", prefixes[i]);
            if (bt_find(j, "embeddings.word_embeddings.weight", 0))
                break;
        }
        if (i == countof(prefixes)) {
            j->prefix[0] = 0;
            BT_FAIL(j, BK_RANGE, "the file has no 'embeddings.word_embeddings.weight' (tried the prefixes '', 'bert.', 'model.', 'roberta.', '0.auto_model.'); pass opts.prefix");
            return -1;
        }
    }
    if (strstr(j->prefix, "roberta.")) {
        BT_FAIL(j, BK_RANGE, NN_ROBERTA_MSG);
        return -1;
    }
    e->layers = (tk_bert_layer_t*)calloc(c->layers, sizeof *e->layers);
    if (!e->layers) {
        BT_FAIL(j, BK_OOM, "out of memory");
        return -1;
    }
    e->w.cfg = *c;
    e->w.layer = e->layers;
    if (bt_table(j, "embeddings.word_embeddings.weight", c->vocab, h, 0, &e->w.word) || bt_table(j, "embeddings.position_embeddings.weight", c->max_pos, h, 1, &e->w.pos)
        || bt_table(j, "embeddings.token_type_embeddings.weight", c->type_vocab, h, 1, &e->w.type))
        return -1;
    e->w.emb_g = bt_ln(j, "embeddings.LayerNorm", "weight", "gamma", h);
    e->w.emb_b = bt_ln(j, "embeddings.LayerNorm", "bias", "beta", h);
    if (!e->w.emb_g || !e->w.emb_b)
        return -1;
    for (l = 0; l < c->layers; l++) {
        tk_bert_layer_t* y = &e->layers[l];
        const tk_st_tensor_t* t;
        static const struct {
            const char* tail;
            int which;
        } mats[6] = { { "attention.self.query.weight", 0 }, { "attention.self.key.weight", 1 }, { "attention.self.value.weight", 2 }, { "attention.output.dense.weight", 3 },
            { "intermediate.dense.weight", 4 }, { "output.dense.weight", 5 } };
        tk_bert_mat_t* dst[6] = { &y->q, &y->k, &y->v, &y->o, &y->up, &y->down };
        const float** vecs[6] = { &y->bq, &y->bk, &y->bv, &y->bo, &y->bup, &y->bdown };
        static const char* const vt[6] = { "attention.self.query.bias", "attention.self.key.bias", "attention.self.value.bias", "attention.output.dense.bias", "intermediate.dense.bias", "output.dense.bias" };
        size_t k;
        for (k = 0; k < 6; k++) {
            uint64_t r = mats[k].which == 4 ? in : h, cc = mats[k].which == 5 ? in : h;
            bt_layer_names(nm, sizeof nm, l, mats[k].tail);
            if (bt_proj(j, nm, r, cc, dst[k]))
                return -1;
            bt_layer_names(nb, sizeof nb, l, vt[k]);
            t = bt_shape(j, bt_find(j, nb, 1), 1, r, 0);
            *vecs[k] = bt_vec_ptr(j, t, (size_t)r);
            if (!*vecs[k])
                return -1;
        }
        bt_layer_names(nm, sizeof nm, l, "attention.output.LayerNorm");
        y->ln1_g = bt_ln(j, nm, "weight", "gamma", h);
        y->ln1_b = bt_ln(j, nm, "bias", "beta", h);
        bt_layer_names(nm, sizeof nm, l, "output.LayerNorm");
        y->ln2_g = bt_ln(j, nm, "weight", "gamma", h);
        y->ln2_b = bt_ln(j, nm, "bias", "beta", h);
        if (!y->ln1_g || !y->ln1_b || !y->ln2_g || !y->ln2_b)
            return -1;
    }
    return j->kind ? -1 : 0;
}

static int bt_head(nn_bcreate_t* j)
{
    nn_bert_t* e = j->e;
    tk_bert_head_t* d = &e->w.head;
    uint64_t h = j->cfg.hidden, labels;
    const tk_st_tensor_t* t;
    char root[64];
    size_t n = strlen(j->prefix);
    snprintf(root, sizeof root, "%.*s", (int)(n >= 5 && !strcmp(j->prefix + n - 5, "bert.") ? n - 5 : n), j->prefix);
    if (bt_table(j, "pooler.dense.weight", h, h, 0, &d->pooler))
        return -1;
    d->pooler_b = bt_vec_ptr(j, bt_shape(j, bt_find(j, "pooler.dense.bias", 1), 1, h, 0), (size_t)h);
    if (!d->pooler_b)
        return -1;
    t = bt_find_in(j, root, "classifier.weight", 1);
    if (!t)
        return -1;
    if (t->ndim != 2 || t->shape[0] < 1 || t->shape[0] > TK_BERT_MAX_LABELS) {
        BT_FAIL(j, BK_RANGE, "tensor '%s' must be labels x %llu with 1 to %u labels", t->name, (unsigned long long)h, TK_BERT_MAX_LABELS);
        return -1;
    }
    labels = t->shape[0];
    if (!bt_shape(j, t, 2, labels, h))
        return -1;
    if ((j->num_labels >= 0 && j->num_labels != (double)labels) || (j->label_names >= 0 && j->label_names != (double)labels)) {
        BT_FAIL(j, BK_RANGE, "tensor '%s' has %llu labels, the config declares %.0f", t->name, (unsigned long long)labels,
            j->num_labels >= 0 && j->num_labels != (double)labels ? j->num_labels : j->label_names);
        return -1;
    }
    d->classifier.data = bt_data(j, t);
    d->classifier.dtype = bt_dtype(t->dtype);
    d->classifier_b = bt_vec_ptr(j, bt_shape(j, bt_find_in(j, root, "classifier.bias", 1), 1, labels, 0), (size_t)labels);
    if (!d->classifier_b)
        return -1;
    d->labels = (unsigned)labels;
    return 0;
}

static void bt_free(nn_bcreate_t* j)
{
    if (j->e)
        nn_bert_dispose(j->e);
    else
        tk_st_file_release(j->f);
    free(j);
}

static int bt_run(nn_bcreate_t* j)
{
    int rc;
    if (bt_build(j) || (j->head && bt_head(j)))
        return -1;
    rc = tk_bert_new(&j->e->w, &j->e->b);
    if (rc == TK_ENOMEM)
        BT_FAIL(j, BK_OOM, "out of memory");
    else if (rc)
        BT_FAIL(j, BK_RANGE, "the model configuration is not valid (hidden size %u, %u heads)", j->cfg.hidden, j->cfg.heads);
    return rc ? -1 : 0;
}

static const char* nn_create_name(int head)
{
    return head ? "CrossEncoder.create" : "BertEncoder.create";
}

static JSValue nn_bcreate_entry(JSContext* ctx, void* arg)
{
    nn_bcreate_t* j = (nn_bcreate_t*)arg;
    const char* fn = nn_create_name(j->head);
    JSValue r;
    int off = j->work >= NN_OFFLOAD_WORK && dyn_fiber_any();
    j->stop.ctx = ctx;
    j->rc = DYN_OFFLOAD_CPU_IF(off, bt_run(j));
    if (j->rc == 0 && j->e->owned_bytes) {
        if (dyn_nat_track(j->e->owned_bytes)) {
            j->kind = BK_OOM;
            j->rc = -1;
        } else {
            j->e->tracked = j->e->owned_bytes;
        }
    }
    if (j->rc == 0) {
        nn_bert_t* e = j->e;
        e->hidden = j->cfg.hidden;
        e->max_pos = j->cfg.max_pos;
        e->vocab = j->cfg.vocab;
        e->nlayers = j->cfg.layers;
        e->heads = j->cfg.heads;
        e->labels = e->w.head.labels;
        r = dyn_res_wrap(ctx, JS_UNDEFINED, j->head ? nn_cross_class_id : nn_bert_class_id, e, nn_bert_dispose);
        j->e = NULL;
        j->f = NULL;
    } else if (j->kind == BK_STOP) {
        r = nn_stopped(ctx, fn);
    } else if (j->kind == BK_OOM) {
        r = JS_ThrowOutOfMemory(ctx);
    } else if (j->kind == BK_RANGE) {
        r = JS_ThrowRangeError(ctx, "%s: %s", fn, j->msg);
    } else {
        r = JS_ThrowInternalError(ctx, "%s: failed", fn);
    }
    bt_free(j);
    return r;
}

static int nn_choice(JSContext* ctx, JSValueConst v, const char* const* names, int n)
{
    size_t len = 0;
    const char* s = JS_IsString(v) ? JS_ToCStringLen(ctx, &len, v) : NULL;
    int i, found = -1;
    if (!s)
        return -1;
    for (i = 0; i < n && found < 0; i++)
        if (len == strlen(names[i]) && !memcmp(s, names[i], len))
            found = i;
    JS_FreeCString(ctx, s);
    return found;
}

DYN_MUST_USE static int nn_cfg_int(JSContext* ctx, JSValueConst cfg, const char* fn, const char* key, int required, double lo, double hi, double dflt, double* out)
{
    JSValue v = JS_GetPropertyStr(ctx, cfg, key);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v)) {
        JS_FreeValue(ctx, v);
        if (required) {
            JS_ThrowTypeError(ctx, "%s: config.%s is required", fn, key);
            return -1;
        }
        *out = dflt;
        return 0;
    }
    if (nn_int_value(ctx, v, fn, key, lo, hi, out)) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    JS_FreeValue(ctx, v);
    return 0;
}

DYN_MUST_USE static int nn_cfg_parse(JSContext* ctx, JSValueConst cfg, const char* fn, tk_bert_cfg_t* c)
{
    double d;
    JSValue v;
    if (!JS_IsObject(cfg) || JS_IsFunction(ctx, cfg)) {
        JS_ThrowTypeError(ctx, "%s: config must be an object (a parsed Hugging Face config.json)", fn);
        return -1;
    }
    memset(c, 0, sizeof *c);
    if (nn_cfg_int(ctx, cfg, fn, "hidden_size", 1, 1, TK_BERT_MAX_HIDDEN, 0, &d))
        return -1;
    c->hidden = (unsigned)d;
    if (nn_cfg_int(ctx, cfg, fn, "num_hidden_layers", 1, 1, TK_BERT_MAX_LAYERS, 0, &d))
        return -1;
    c->layers = (unsigned)d;
    if (nn_cfg_int(ctx, cfg, fn, "num_attention_heads", 1, 1, TK_BERT_MAX_HIDDEN, 0, &d))
        return -1;
    c->heads = (unsigned)d;
    if (nn_cfg_int(ctx, cfg, fn, "intermediate_size", 1, 1, TK_BERT_MAX_INTER, 0, &d))
        return -1;
    c->inter = (unsigned)d;
    if (nn_cfg_int(ctx, cfg, fn, "vocab_size", 1, 1, 2147483647.0, 0, &d))
        return -1;
    c->vocab = (unsigned)d;
    if (nn_cfg_int(ctx, cfg, fn, "max_position_embeddings", 1, 1, 1048576, 0, &d))
        return -1;
    c->max_pos = (unsigned)d;
    if (nn_cfg_int(ctx, cfg, fn, "type_vocab_size", 0, 1, 65536, 2, &d))
        return -1;
    c->type_vocab = (unsigned)d;
    if (c->hidden % c->heads) {
        JS_ThrowRangeError(ctx, "%s: hidden_size %u is not a multiple of num_attention_heads %u", fn, c->hidden, c->heads);
        return -1;
    }
    c->eps = 1e-12f;
    v = JS_GetPropertyStr(ctx, cfg, "layer_norm_eps");
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v)) {
        if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) || !(d >= 0 && d <= 1)) {
            if (!JS_HasException(ctx))
                JS_ThrowRangeError(ctx, "%s: layer_norm_eps must be a number in [0, 1]", fn);
            JS_FreeValue(ctx, v);
            return -1;
        }
        c->eps = (float)d;
    }
    JS_FreeValue(ctx, v);
    v = JS_GetPropertyStr(ctx, cfg, "hidden_act");
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v)) {
        static const char* const acts[] = { "gelu", "gelu_new", "gelu_pytorch_tanh", "gelu_fast" };
        int act = nn_choice(ctx, v, acts, (int)countof(acts));
        if (act < 0) {
            if (!JS_HasException(ctx)) {
                const char* name = JS_IsString(v) ? JS_ToCString(ctx, v) : NULL;
                if (name) {
                    JS_ThrowRangeError(ctx, "%s: hidden_act \"%s\" is not supported (gelu, gelu_new, gelu_pytorch_tanh, gelu_fast)", fn, name);
                    JS_FreeCString(ctx, name);
                } else if (!JS_HasException(ctx)) {
                    JS_ThrowTypeError(ctx, "%s: hidden_act must be a string", fn);
                }
            }
            JS_FreeValue(ctx, v);
            return -1;
        }
        c->tanh_gelu = act != 0;
    }
    JS_FreeValue(ctx, v);
    v = JS_GetPropertyStr(ctx, cfg, "model_type");
    if (JS_IsException(v))
        return -1;
    {
        static const char* const offset[] = { "roberta", "xlm-roberta", "camembert" };
        int found = nn_choice(ctx, v, offset, (int)countof(offset));
        JS_FreeValue(ctx, v);
        if (found >= 0)
            JS_ThrowRangeError(ctx, "%s: " NN_ROBERTA_MSG, fn);
        if (JS_HasException(ctx))
            return -1;
    }
    v = JS_GetPropertyStr(ctx, cfg, "position_embedding_type");
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
        static const char* const kinds[] = { "absolute" };
        if (nn_choice(ctx, v, kinds, 1) < 0) {
            if (!JS_HasException(ctx))
                JS_ThrowRangeError(ctx, "%s: only position_embedding_type \"absolute\" is supported", fn);
            JS_FreeValue(ctx, v);
            return -1;
        }
    }
    JS_FreeValue(ctx, v);
    return 0;
}

DYN_MUST_USE static int nn_cfg_labels(JSContext* ctx, JSValueConst cfg, const char* fn, double* num_labels, double* label_names)
{
    JSValue v;
    *label_names = -1;
    *num_labels = -1;
    v = JS_GetPropertyStr(ctx, cfg, "num_labels");
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v) && !JS_IsNull(v) && nn_int_value(ctx, v, fn, "num_labels", 1, TK_BERT_MAX_LABELS, num_labels)) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    JS_FreeValue(ctx, v);
    v = JS_GetPropertyStr(ctx, cfg, "id2label");
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
        JSPropertyEnum* tab = NULL;
        uint32_t len = 0;
        if (!JS_IsObject(v)) {
            JS_FreeValue(ctx, v);
            JS_ThrowTypeError(ctx, "%s: config.id2label must be an object", fn);
            return -1;
        }
        if (JS_GetOwnPropertyNames(ctx, &tab, &len, v, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY)) {
            JS_FreeValue(ctx, v);
            return -1;
        }
        JS_FreePropertyEnum(ctx, tab, len);
        *label_names = (double)len;
    }
    JS_FreeValue(ctx, v);
    return 0;
}

static const char* const nn_bopt_keys[] = { "prefix", "weights" };

static JSValue nn_bert_create(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int head)
{
    const char* fn = nn_create_name(head);
    nn_bcreate_t* j;
    DynResource* res;
    tk_st_file_t* f;
    JSValue p;
    (void)this_val;
    if (argc < 2) {
        JS_ThrowTypeError(ctx, "%s(file, config, opts?): a SafeTensors file and a config object are required", fn);
        return nn_rejected(ctx);
    }
    f = nn_st_file_of(ctx, argv[0], &res);
    if (!f) {
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "%s: file must be a SafeTensors object from nn.loadSafetensors", fn);
        return nn_rejected(ctx);
    }
    dyn_res_hold(ctx, res);
    j = (nn_bcreate_t*)calloc(1, sizeof *j);
    if (!j) {
        JS_ThrowOutOfMemory(ctx);
        return nn_rejected(ctx);
    }
    j->head = head;
    if (nn_cfg_parse(ctx, argv[1], fn, &j->cfg) || (head && nn_cfg_labels(ctx, argv[1], fn, &j->num_labels, &j->label_names))
        || dyn_opts_bag(ctx, argc, argv, 2, nn_bopt_keys, (int)countof(nn_bopt_keys), fn)) {
        free(j);
        return nn_rejected(ctx);
    }
    if (argc > 2 && JS_IsObject(argv[2])) {
        JSValue v = JS_GetPropertyStr(ctx, argv[2], "prefix");
        if (JS_IsException(v)) {
            free(j);
            return nn_rejected(ctx);
        }
        if (!JS_IsUndefined(v)) {
            size_t len = 0;
            const char* s = JS_IsString(v) ? JS_ToCStringLen(ctx, &len, v) : NULL;
            if (!s || len >= sizeof j->prefix || memchr(s, 0, len)) {
                if (s)
                    JS_FreeCString(ctx, s);
                if (!JS_HasException(ctx))
                    JS_ThrowTypeError(ctx, "%s: opts.prefix must be a string of at most 63 bytes without NUL", fn);
                JS_FreeValue(ctx, v);
                free(j);
                return nn_rejected(ctx);
            }
            memcpy(j->prefix, s, len);
            j->has_prefix = 1;
            JS_FreeCString(ctx, s);
        }
        JS_FreeValue(ctx, v);
        v = JS_GetPropertyStr(ctx, argv[2], "weights");
        if (JS_IsException(v)) {
            free(j);
            return nn_rejected(ctx);
        }
        if (!JS_IsUndefined(v)) {
            static const char* const formats[] = { "native", "f32", "f16", "q8_0", "q4_0" };
            static const int modes[] = { NN_W_NATIVE, TK_F32, TK_F16, TK_Q8_0, TK_Q4_0 };
            int w = nn_choice(ctx, v, formats, (int)countof(formats));
            if (w < 0) {
                if (!JS_HasException(ctx))
                    JS_ThrowRangeError(ctx, "%s: opts.weights must be \"native\", \"f32\", \"f16\", \"q8_0\" or \"q4_0\"", fn);
                JS_FreeValue(ctx, v);
                free(j);
                return nn_rejected(ctx);
            }
            j->wmode = modes[w];
        }
        JS_FreeValue(ctx, v);
    }
    j->e = (nn_bert_t*)calloc(1, sizeof *j->e);
    if (!j->e) {
        free(j);
        JS_ThrowOutOfMemory(ctx);
        return nn_rejected(ctx);
    }
    j->f = tk_st_file_retain(f);
    j->e->f = j->f;
    j->work = (double)j->cfg.layers * (4.0 * j->cfg.hidden * j->cfg.hidden + 2.0 * j->cfg.hidden * j->cfg.inter) * (j->wmode ? 1.0 : 0.0);
    p = dyn_fiber_start(ctx, nn_bcreate_entry, j);
    if (JS_IsException(p)) {
        bt_free(j);
        return nn_rejected(ctx);
    }
    return p;
}

typedef struct {
    nn_bert_t* e;
    DynResource* re;
    JSValue he;
    uint32_t *ids, *types;
    uint8_t* mask;
    float* out;
    size_t batch, seq;
    int pooling, normalize, rc, cross, activation;
    size_t width;
    unsigned threads;
    double work;
    nn_stop_t stop;
} nn_embed_t;

static void nn_embed_release(JSContext* ctx, nn_embed_t* j)
{
    j->e->running--;
    j->re->async_users--;
    JS_FreeValue(ctx, j->he);
    free(j->ids);
    free(j->types);
    free(j->mask);
    free(j->out);
    free(j);
}

static int nn_embed_run(nn_embed_t* j)
{
    tk_opts_t o;
    tk_runner_t run;
    unsigned nth = 1;
    memset(&o, 0, sizeof o);
    o.stop = nn_stop;
    o.stop_ctx = &j->stop;
    if (j->threads != 1 && nn_runner(&run, j->threads, &nth)) {
        o.runner = &run;
        o.nthreads = nth;
    }
    if (j->cross)
        return tk_bert_score(j->e->b, &o, j->ids, j->types, j->mask, j->batch, j->seq, j->activation, j->out);
    return tk_bert_embed(j->e->b, &o, j->ids, j->types, j->mask, j->batch, j->seq, j->pooling, j->normalize, j->out);
}

static const char* nn_run_name(int cross)
{
    return cross ? "CrossEncoder.score" : "BertEncoder.embed";
}

static JSValue nn_embed_entry(JSContext* ctx, void* arg)
{
    nn_embed_t* j = (nn_embed_t*)arg;
    const char* fn = nn_run_name(j->cross);
    JSValue r;
    int off = j->work >= NN_OFFLOAD_WORK && dyn_fiber_any();
    j->stop.ctx = ctx;
    j->rc = DYN_OFFLOAD_CPU_IF(off, nn_embed_run(j));
    if (j->stop.hit) {
        r = nn_stopped(ctx, fn);
    } else if (j->rc == TK_OK) {
        uint8_t* dst;
        size_t n = j->batch * j->width;
        r = nn_new_typed(ctx, JS_TYPED_ARRAY_FLOAT32, n, &dst);
        if (!JS_IsException(r) && n)
            memcpy(dst, j->out, n * sizeof(float));
    } else if (j->rc == TK_ENOMEM) {
        r = JS_ThrowOutOfMemory(ctx);
    } else if (j->rc == TK_ERANGE) {
        r = JS_ThrowRangeError(ctx, "%s: a token id or token type id is outside the model's vocabulary", fn);
    } else if (j->rc == TK_EINVAL || j->rc == TK_EOVERFLOW) {
        r = JS_ThrowRangeError(ctx, "%s: the sequence length exceeds the model's maximum (%u) or the batch is too large", fn, j->e->max_pos);
    } else if (j->rc == TK_EBUSY) {
        r = JS_ThrowTypeError(ctx, "%s: the encoder is busy; await the previous call", fn);
    } else {
        r = JS_ThrowInternalError(ctx, "%s: kernel failed (%d)", fn, j->rc);
    }
    nn_embed_release(ctx, j);
    return r;
}

DYN_MUST_USE static int nn_read_vec(JSContext* ctx, JSValueConst v, const char* fn, const char* what, size_t max_n, uint32_t** out, size_t* n)
{
    int type = -1;
    const uint8_t* p = NULL;
    size_t bytes = 0, i, len;
    uint32_t* d;
    if (nn_view(ctx, v, fn, what, &type, &p, &bytes))
        return -1;
    if (type >= 0) {
        int es = type == JS_TYPED_ARRAY_INT8 || type == JS_TYPED_ARRAY_UINT8 ? 1 : type == JS_TYPED_ARRAY_INT16 || type == JS_TYPED_ARRAY_UINT16 || type == JS_TYPED_ARRAY_FLOAT16 ? 2 : type == JS_TYPED_ARRAY_FLOAT64 ? 8 : 4;
        len = bytes / (size_t)es;
        if (len > max_n) {
            JS_ThrowRangeError(ctx, "%s: %s has %zu elements (limit %zu)", fn, what, len, max_n);
            return -1;
        }
        d = (uint32_t*)malloc((len ? len : 1) * sizeof *d);
        if (!d) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        for (i = 0; i < len; i++) {
            int ok;
            if (type == JS_TYPED_ARRAY_UINT32 || type == JS_TYPED_ARRAY_INT32) {
                memcpy(&d[i], p + 4 * i, 4);
                ok = type == JS_TYPED_ARRAY_UINT32 || (int32_t)d[i] >= 0;
            } else if (type == JS_TYPED_ARRAY_FLOAT64) {
                double x;
                memcpy(&x, p + 8 * i, 8);
                ok = x >= 0.0 && x < 4294967296.0 && x == floor(x);
                d[i] = ok ? (uint32_t)x : 0;
            } else {
                float x = nn_view_elem(type, p, i);
                ok = x >= 0.0f && x < 4294967296.0f && x == floorf(x);
                d[i] = ok ? (uint32_t)x : 0;
            }
            if (!ok) {
                free(d);
                JS_ThrowRangeError(ctx, "%s: %s[%zu] must be an integer in [0, 2^32)", fn, what, i);
                return -1;
            }
        }
    } else {
        JSValue lv;
        double dl;
        if (!JS_IsObject(v) || JS_IsFunction(ctx, v)) {
            JS_ThrowTypeError(ctx, "%s: %s must be a typed array or an array of integers", fn, what);
            return -1;
        }
        lv = JS_GetPropertyStr(ctx, v, "length");
        if (JS_IsException(lv))
            return -1;
        char wl[64];
        snprintf(wl, sizeof wl, "%s.length", what);
        if (nn_int_value(ctx, lv, fn, wl, 0, (double)max_n, &dl)) {
            JS_FreeValue(ctx, lv);
            return -1;
        }
        JS_FreeValue(ctx, lv);
        len = (size_t)dl;
        d = (uint32_t*)malloc((len ? len : 1) * sizeof *d);
        if (!d) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        for (i = 0; i < len; i++) {
            JSValue e = JS_GetPropertyUint32(ctx, v, (uint32_t)i);
            double x;
            if (JS_IsException(e) || nn_int_value(ctx, e, fn, what, 0, 4294967295.0, &x)) {
                JS_FreeValue(ctx, e);
                free(d);
                return -1;
            }
            JS_FreeValue(ctx, e);
            d[i] = (uint32_t)x;
        }
    }
    *out = d;
    *n = len;
    return 0;
}

static const char* const nn_embed_keys[] = { "batch", "attentionMask", "tokenTypeIds", "pooling", "normalize", "threads" };
static const char* const nn_score_keys[] = { "batch", "attentionMask", "tokenTypeIds", "activation", "threads" };

typedef struct {
    uint32_t* ids;
    size_t n;
} nn_row_t;

static JSValue nn_bert_embed(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int cross)
{
    const char* fn = nn_run_name(cross);
    DynResource* res = dyn_res_get(ctx, this_val, cross ? nn_cross_class_id : nn_bert_class_id);
    nn_bert_t* e;
    nn_embed_t* j = NULL;
    uint32_t *flat = NULL, *tys = NULL, *mk = NULL;
    uint8_t* mask = NULL;
    nn_row_t* rows = NULL;
    size_t* lens = NULL;
    size_t nrows = 0, batch = 1, seq = 0, n = 0, i, k, ntys = 0, nmk = 0, ntok = 0;
    int has_batch = 0;
    int ragged = 0, pooling = 0, normalize = 1, activation = 0, flag, type = -1;
    size_t width;
    unsigned threads = 0;
    JSValue v, p = JS_EXCEPTION, opts = JS_UNDEFINED;
    const uint8_t* vp = NULL;
    size_t vb = 0;
    double d;
    if (!res) {
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "%s: this is not a %s", fn, cross ? "CrossEncoder" : "BertEncoder");
        return nn_rejected(ctx);
    }
    dyn_res_hold(ctx, res);
    e = (nn_bert_t*)res->native;
    if (argc < 1) {
        JS_ThrowTypeError(ctx, "%s(ids, opts?): ids is required", fn);
        return nn_rejected(ctx);
    }
    if (dyn_opts_bag(ctx, argc, argv, 1, cross ? nn_score_keys : nn_embed_keys, (int)(cross ? countof(nn_score_keys) : countof(nn_embed_keys)), fn))
        return nn_rejected(ctx);
    if (e->running) {
        JS_ThrowTypeError(ctx, "%s: the encoder is busy (one call at a time); await the previous call", fn);
        return nn_rejected(ctx);
    }
    if (argc > 1 && JS_IsObject(argv[1]))
        opts = argv[1];
    if (JS_IsObject(opts)) {
        v = JS_GetPropertyStr(ctx, opts, "batch");
        if (JS_IsException(v))
            goto fail;
        if (!JS_IsUndefined(v) && nn_int_value(ctx, v, fn, "batch", 1, NN_MAX_BATCH, &d)) {
            JS_FreeValue(ctx, v);
            goto fail;
        }
        if (!JS_IsUndefined(v)) {
            batch = (size_t)d;
            has_batch = 1;
        }
        JS_FreeValue(ctx, v);
        if (!cross) {
            v = JS_GetPropertyStr(ctx, opts, "pooling");
            if (JS_IsException(v))
                goto fail;
            if (!JS_IsUndefined(v)) {
                static const char* const poolings[] = { "mean", "cls" };
                pooling = nn_choice(ctx, v, poolings, 2);
                if (pooling < 0) {
                    if (!JS_HasException(ctx))
                        JS_ThrowRangeError(ctx, "%s: pooling must be \"mean\" or \"cls\"", fn);
                    JS_FreeValue(ctx, v);
                    goto fail;
                }
            }
            JS_FreeValue(ctx, v);
            flag = normalize;
            if (dyn_opt_bool(ctx, opts, "normalize", fn, &flag))
                goto fail;
            normalize = flag;
        } else {
            v = JS_GetPropertyStr(ctx, opts, "activation");
            if (JS_IsException(v))
                goto fail;
            if (!JS_IsUndefined(v)) {
                static const char* const activations[] = { "none", "sigmoid" };
                activation = nn_choice(ctx, v, activations, 2);
                if (activation < 0) {
                    if (!JS_HasException(ctx))
                        JS_ThrowRangeError(ctx, "%s: activation must be \"none\" or \"sigmoid\"", fn);
                    JS_FreeValue(ctx, v);
                    goto fail;
                }
            }
            JS_FreeValue(ctx, v);
        }
        v = JS_GetPropertyStr(ctx, opts, "threads");
        if (JS_IsException(v))
            goto fail;
        if (!JS_IsUndefined(v)) {
            if (nn_int_value(ctx, v, fn, "threads", 1, NN_MAX_THREADS, &d)) {
                JS_FreeValue(ctx, v);
                goto fail;
            }
            threads = (unsigned)d;
        }
        JS_FreeValue(ctx, v);
    }
    if (nn_view(ctx, argv[0], fn, "ids", &type, &vp, &vb))
        goto fail;
    if (type < 0 && JS_IsObject(argv[0]) && !JS_IsFunction(ctx, argv[0])) {
        JSValue lv = JS_GetPropertyStr(ctx, argv[0], "length"), e0;
        double dl;
        if (JS_IsException(lv))
            goto fail;
        if (nn_int_value(ctx, lv, fn, "ids.length", 0, (double)NN_MAX_TOKENS, &dl)) {
            JS_FreeValue(ctx, lv);
            goto fail;
        }
        JS_FreeValue(ctx, lv);
        nrows = (size_t)lrint(dl);
        if (nrows) {
            e0 = JS_GetPropertyUint32(ctx, argv[0], 0);
            if (JS_IsException(e0))
                goto fail;
            ragged = JS_IsArray(ctx, e0) > 0;
            if (!ragged && JS_IsObject(e0)) {
                int et = -1;
                const uint8_t* ep = NULL;
                size_t eb = 0;
                if (nn_view(ctx, e0, fn, "ids[0]", &et, &ep, &eb)) {
                    JS_FreeValue(ctx, e0);
                    goto fail;
                }
                ragged = et >= 0;
            }
            JS_FreeValue(ctx, e0);
        }
    }
    if (ragged) {
        if (has_batch && batch != nrows) {
            JS_ThrowRangeError(ctx, "%s: opts.batch (%zu) does not match the %zu rows of ids", fn, batch, nrows);
            goto fail;
        }
        batch = nrows;
        rows = (nn_row_t*)calloc(nrows ? nrows : 1, sizeof *rows);
        if (!rows) {
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
        for (i = 0; i < nrows; i++) {
            JSValue ri = JS_GetPropertyUint32(ctx, argv[0], (uint32_t)i);
            int rc;
            if (JS_IsException(ri))
                goto fail;
            rc = nn_read_vec(ctx, ri, fn, "ids[i]", e->max_pos, &rows[i].ids, &rows[i].n);
            JS_FreeValue(ctx, ri);
            if (rc)
                goto fail;
            if (rows[i].n == 0) {
                JS_ThrowRangeError(ctx, "%s: ids[%zu] is empty", fn, i);
                goto fail;
            }
            if (rows[i].n > seq)
                seq = rows[i].n;
            ntok += rows[i].n;
            if (ntok > NN_MAX_TOKENS) {
                JS_ThrowRangeError(ctx, "%s: more than %zu tokens in one call", fn, (size_t)NN_MAX_TOKENS);
                goto fail;
            }
        }
        if (tk_mul_size(batch, seq, &n) || n > NN_MAX_TOKENS) {
            JS_ThrowRangeError(ctx, "%s: batch x sequence length is too large", fn);
            goto fail;
        }
        flat = (uint32_t*)calloc(n ? n : 1, sizeof *flat);
        mask = (uint8_t*)calloc(n ? n : 1, 1);
        if (!flat || !mask) {
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
        for (i = 0; i < batch; i++) {
            memcpy(flat + i * seq, rows[i].ids, rows[i].n * sizeof(uint32_t));
            memset(mask + i * seq, 1, rows[i].n);
        }
        lens = (size_t*)malloc((nrows ? nrows : 1) * sizeof *lens);
        if (!lens) {
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
        for (i = 0; i < nrows; i++) {
            lens[i] = rows[i].n;
            free(rows[i].ids);
            rows[i].ids = NULL;
        }
    } else {
        size_t len;
        if (nn_read_vec(ctx, argv[0], fn, "ids", (size_t)NN_MAX_TOKENS, &flat, &len))
            goto fail;
        n = len;
        if (n == 0 || n % batch) {
            JS_ThrowRangeError(ctx, "%s: ids.length (%zu) must be a positive multiple of opts.batch (%zu)", fn, n, batch);
            goto fail;
        }
        seq = n / batch;
    }
    if (seq > e->max_pos) {
        JS_ThrowRangeError(ctx, "%s: sequence length %zu exceeds the model's maximum %u", fn, seq, e->max_pos);
        goto fail;
    }
    width = cross ? e->labels : e->hidden;
    if (batch * width * sizeof(float) > NN_MAX_BYTES) {
        JS_ThrowRangeError(ctx, "%s: the result would exceed %llu bytes", fn, (unsigned long long)NN_MAX_BYTES);
        goto fail;
    }
    if (JS_IsObject(opts)) {
        static const char* const names[2] = { "attentionMask", "tokenTypeIds" };
        for (k = 0; k < 2; k++) {
            JSValue ov = JS_GetPropertyStr(ctx, opts, names[k]);
            uint32_t* got = NULL;
            size_t gn = 0;
            if (JS_IsException(ov))
                goto fail;
            if (!JS_IsUndefined(ov)) {
                if (ragged) {
                    uint32_t* all = (uint32_t*)calloc(n ? n : 1, sizeof *all);
                    size_t r0;
                    int bad = 0;
                    JSValue lv;
                    double dl;
                    if (!all) {
                        JS_FreeValue(ctx, ov);
                        JS_ThrowOutOfMemory(ctx);
                        goto fail;
                    }
                    lv = JS_IsObject(ov) ? JS_GetPropertyStr(ctx, ov, "length") : JS_UNDEFINED;
                    if (JS_IsException(lv) || nn_int_value(ctx, lv, fn, names[k], (double)batch, (double)batch, &dl)) {
                        JS_FreeValue(ctx, lv);
                        JS_FreeValue(ctx, ov);
                        free(all);
                        goto fail;
                    }
                    JS_FreeValue(ctx, lv);
                    for (r0 = 0; r0 < batch && !bad; r0++) {
                        JSValue ri = JS_GetPropertyUint32(ctx, ov, (uint32_t)r0);
                        uint32_t* rv = NULL;
                        size_t rn = 0;
                        if (JS_IsException(ri) || nn_read_vec(ctx, ri, fn, names[k], seq, &rv, &rn)) {
                            JS_FreeValue(ctx, ri);
                            bad = 1;
                            break;
                        }
                        JS_FreeValue(ctx, ri);
                        if (rn != lens[r0]) {
                            free(rv);
                            JS_ThrowRangeError(ctx, "%s: %s[%zu] has %zu entries, ids[%zu] has %zu", fn, names[k], r0, rn, r0, lens[r0]);
                            bad = 1;
                            break;
                        }
                        memcpy(all + r0 * seq, rv, rn * sizeof(uint32_t));
                        free(rv);
                    }
                    JS_FreeValue(ctx, ov);
                    if (bad) {
                        free(all);
                        goto fail;
                    }
                    got = all;
                    gn = n;
                } else {
                    int rc = nn_read_vec(ctx, ov, fn, names[k], n, &got, &gn);
                    JS_FreeValue(ctx, ov);
                    if (rc)
                        goto fail;
                    if (gn != n) {
                        free(got);
                        JS_ThrowRangeError(ctx, "%s: %s has %zu entries, ids has %zu", fn, names[k], gn, n);
                        goto fail;
                    }
                }
                if (k == 0) {
                    mk = got;
                    nmk = gn;
                } else {
                    tys = got;
                    ntys = gn;
                }
            } else {
                JS_FreeValue(ctx, ov);
            }
        }
    }
    (void)nmk;
    (void)ntys;
    if (mk) {
        free(mask);
        mask = (uint8_t*)malloc(n ? n : 1);
        if (!mask) {
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
        for (i = 0; i < n; i++)
            mask[i] = mk[i] != 0;
        free(mk);
        mk = NULL;
    }
    j = (nn_embed_t*)calloc(1, sizeof *j);
    if (!j) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    j->out = (float*)malloc(dyn_sat_add(dyn_sat_mul3(batch, width, sizeof(float)), 4));
    if (!j->out) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    j->e = e;
    j->re = res;
    j->ids = flat;
    j->types = tys;
    j->mask = mask;
    j->batch = batch;
    j->seq = seq;
    j->pooling = pooling;
    j->normalize = normalize;
    j->threads = threads;
    j->cross = cross;
    j->activation = activation;
    j->width = width;
    j->work = 2.0 * (double)batch * (double)seq * (double)e->nlayers * (4.0 * e->hidden * e->hidden + 2.0 * e->hidden * e->w.cfg.inter);
    if (cross)
        j->work += 2.0 * (double)batch * e->hidden * ((double)e->hidden + e->labels);
    e->running++;
    res->async_users++;
    j->he = JS_DupValue(ctx, this_val);
    free(lens);
    for (i = 0; rows && i < nrows; i++)
        free(rows[i].ids);
    free(rows);
    p = dyn_fiber_start(ctx, nn_embed_entry, j);
    if (JS_IsException(p)) {
        nn_embed_release(ctx, j);
        return nn_rejected(ctx);
    }
    return p;
fail:
    free(lens);
    for (i = 0; rows && i < nrows; i++)
        free(rows[i].ids);
    free(rows);
    free(flat);
    free(tys);
    free(mk);
    free(mask);
    if (j) {
        free(j->out);
        free(j);
    }
    return nn_rejected(ctx);
}

static JSValue nn_bert_prop(JSContext* ctx, JSValueConst this_val, int which)
{
    nn_bert_t* e = (nn_bert_t*)dyn_res_native(ctx, this_val, nn_bert_class_id);
    if (!e)
        return JS_EXCEPTION;
    switch (which) {
    case 0:
        return JS_NewInt64(ctx, e->hidden);
    case 1:
        return JS_NewInt64(ctx, e->max_pos);
    case 2:
        return JS_NewInt64(ctx, e->nlayers);
    case 3:
        return JS_NewInt64(ctx, e->vocab);
    default:
        return JS_NewFloat64(ctx, (double)tk_bert_work_bytes(e->b));
    }
}

static JSValue nn_cross_prop(JSContext* ctx, JSValueConst this_val, int which)
{
    nn_bert_t* e = (nn_bert_t*)dyn_res_native(ctx, this_val, nn_cross_class_id);
    if (!e)
        return JS_EXCEPTION;
    return which == 0 ? JS_NewInt64(ctx, e->labels) : which == 1 ? JS_NewInt64(ctx, e->max_pos) : JS_NewFloat64(ctx, (double)tk_bert_work_bytes(e->b));
}

static JSValue nn_cross_labels(JSContext* ctx, JSValueConst t) { return nn_cross_prop(ctx, t, 0); }
static JSValue nn_cross_maxseq(JSContext* ctx, JSValueConst t) { return nn_cross_prop(ctx, t, 1); }
static JSValue nn_cross_work(JSContext* ctx, JSValueConst t) { return nn_cross_prop(ctx, t, 2); }

static JSValue nn_bert_dim(JSContext* ctx, JSValueConst t) { return nn_bert_prop(ctx, t, 0); }
static JSValue nn_bert_maxseq(JSContext* ctx, JSValueConst t) { return nn_bert_prop(ctx, t, 1); }
static JSValue nn_bert_layers(JSContext* ctx, JSValueConst t) { return nn_bert_prop(ctx, t, 2); }
static JSValue nn_bert_vocab(JSContext* ctx, JSValueConst t) { return nn_bert_prop(ctx, t, 3); }
static JSValue nn_bert_work(JSContext* ctx, JSValueConst t) { return nn_bert_prop(ctx, t, 4); }

static JSValue nn_bert_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    (void)new_target;
    (void)argc;
    (void)argv;
    return JS_ThrowTypeError(ctx, "BertEncoder cannot be constructed: use BertEncoder.create(file, config)");
}

static JSValue nn_cross_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    (void)new_target;
    (void)argc;
    (void)argv;
    return JS_ThrowTypeError(ctx, "CrossEncoder cannot be constructed: use CrossEncoder.create(file, config)");
}

static const JSCFunctionListEntry nn_cross_proto[] = {
    JS_CFUNC_MAGIC_DEF("score", 1, nn_bert_embed, 1),
    JS_CGETSET_DEF("labels", nn_cross_labels, NULL),
    JS_CGETSET_DEF("maxSequence", nn_cross_maxseq, NULL),
    JS_CGETSET_DEF("workBytes", nn_cross_work, NULL),
};

static const JSCFunctionListEntry nn_bert_proto[] = {
    JS_CFUNC_MAGIC_DEF("embed", 1, nn_bert_embed, 0),
    JS_CGETSET_DEF("dim", nn_bert_dim, NULL),
    JS_CGETSET_DEF("maxSequence", nn_bert_maxseq, NULL),
    JS_CGETSET_DEF("layers", nn_bert_layers, NULL),
    JS_CGETSET_DEF("vocabSize", nn_bert_vocab, NULL),
    JS_CGETSET_DEF("workBytes", nn_bert_work, NULL),
};

static int nn_static_create(JSContext* ctx, JSClassID id, int head)
{
    JSValue proto, ctor;
    int rc;
    proto = JS_GetClassProto(ctx, id);
    ctor = JS_GetPropertyStr(ctx, proto, "constructor");
    JS_FreeValue(ctx, proto);
    if (JS_IsException(ctor) || !JS_IsFunction(ctx, ctor)) {
        JS_FreeValue(ctx, ctor);
        return -1;
    }
    rc = JS_DefinePropertyValueStr(ctx, ctor, "create", JS_NewCFunctionMagic(ctx, nn_bert_create, "create", 2, JS_CFUNC_generic_magic, head), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_FreeValue(ctx, ctor);
    return rc < 0 ? -1 : 0;
}

int nn_bert_init(JSContext* ctx, JSModuleDef* m)
{
    if (dyn_register_class(ctx, m, &nn_bert_class_id, &nn_bert_class, nn_bert_proto, (int)countof(nn_bert_proto), nn_bert_ctor, "BertEncoder") < 0
        || dyn_register_class(ctx, m, &nn_cross_class_id, &nn_cross_class, nn_cross_proto, (int)countof(nn_cross_proto), nn_cross_ctor, "CrossEncoder") < 0)
        return -1;
    return nn_static_create(ctx, nn_bert_class_id, 0) || nn_static_create(ctx, nn_cross_class_id, 1) ? -1 : 0;
}

int nn_bert_exports(JSContext* ctx, JSModuleDef* m)
{
    return JS_AddModuleExport(ctx, m, "BertEncoder") || JS_AddModuleExport(ctx, m, "CrossEncoder") ? -1 : 0;
}

#endif
