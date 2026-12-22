#include "nlp-internal.h"
#include "core/dyn-par.h"

#include <stdatomic.h>

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_NLP)

#define NLP_MAX_SLOTS ((size_t)1 << 28)
#define NLP_PAR_MIN_BYTES ((size_t)8 << 10)
#define NLP_BLOCK_MIN ((size_t)4 << 10)
#define NLP_BLOCK_MAX ((size_t)256 << 10)
#define NLP_POLL_ROWS 256
#define NLP_OFF_ROWS 64u
#define NLP_STR 1u
#define NLP_HELD 4u

static int nlp_batch_put(JSContext* ctx, JSValueConst obj, const char* name, void* data, size_t bytes, JSTypedArrayEnum type)
{
    JSValue v = nlp_typed(ctx, data, bytes, type);
    if (JS_IsException(v))
        return -1;
    return JS_DefinePropertyValueStr(ctx, obj, name, v, JS_PROP_C_W_E) < 0 ? -1 : 0;
}

static JSValue nlp_batch_result(JSContext* ctx, dyn_tk_hfbatch_t* b, int offsets)
{
    size_t slots = b->rows * b->length;
    JSValue o = JS_NewObject(ctx);
    int rc;
    if (JS_IsException(o))
        return o;
    rc = JS_DefinePropertyValueStr(ctx, o, "rows", JS_NewInt64(ctx, (int64_t)b->rows), JS_PROP_C_W_E) < 0 ||
        JS_DefinePropertyValueStr(ctx, o, "length", JS_NewInt64(ctx, (int64_t)b->length), JS_PROP_C_W_E) < 0;
    if (!rc) {
        rc = nlp_batch_put(ctx, o, "ids", b->ids, slots * 4, JS_TYPED_ARRAY_UINT32);
        b->ids = NULL;
    }
    if (!rc) {
        rc = nlp_batch_put(ctx, o, "attentionMask", b->att, slots, JS_TYPED_ARRAY_UINT8);
        b->att = NULL;
    }
    if (!rc) {
        rc = nlp_batch_put(ctx, o, "typeIds", b->typ, slots, JS_TYPED_ARRAY_UINT8);
        b->typ = NULL;
    }
    if (!rc) {
        rc = nlp_batch_put(ctx, o, "lengths", b->lengths, b->rows * 4, JS_TYPED_ARRAY_UINT32);
        b->lengths = NULL;
    }
    if (!rc && offsets) {
        rc = nlp_batch_put(ctx, o, "offsets", b->off, slots * 8, JS_TYPED_ARRAY_UINT32);
        b->off = NULL;
    }
    if (!rc && offsets) {
        rc = nlp_batch_put(ctx, o, "specialMask", b->spec, slots, JS_TYPED_ARRAY_UINT8);
        b->spec = NULL;
    }
    if (rc) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

typedef struct NlpBlock {
    struct NlpBlock* next;
    size_t used, cap;
    uint8_t data[];
} NlpBlock;

typedef struct {
    JSContext* ctx;
    NlpHf* hf;
    dyn_tk_hfrow_t* rows;
    uint8_t* flags;
    NlpBlock* blocks;
    size_t n, bytes, bad, bad_byte;
    dyn_tk_hfopt_t o;
    dyn_tk_hfbatch_t b;
    const char* who;
    int offsets, defer_utf8, rc, stopped;
} NlpBatch;

static uint8_t* nlp_batch_room(NlpBatch* j, size_t n)
{
    NlpBlock* k = j->blocks;
    uint8_t* p;
    if (!k || n > k->cap - k->used) {
        size_t cap = !k ? NLP_BLOCK_MIN : k->cap < NLP_BLOCK_MAX / 2 ? k->cap * 2 : NLP_BLOCK_MAX;
        int own = n > cap / 4;
        NlpBlock* nk = (NlpBlock*)malloc(sizeof *nk + (own ? n : cap));
        if (!nk)
            return NULL;
        nk->cap = own ? n : cap;
        nk->used = 0;
        if (own && k) {
            nk->next = k->next;
            k->next = nk;
        } else {
            nk->next = k;
            j->blocks = nk;
        }
        k = nk;
    }
    p = k->data + k->used;
    k->used += n;
    return p;
}

static int nlp_batch_wide(const uint8_t* p, size_t n)
{
    uint8_t any = 0;
    size_t i;
    for (i = 0; i < n; i++)
        any |= p[i];
    return any >> 7;
}

static int nlp_batch_text(JSContext* ctx, NlpBatch* j, JSValueConst v, size_t i, int side)
{
    NlpText t;
    const uint8_t* p;
    if (nlp_text_get(ctx, v, &t, j->who, !j->defer_utf8) < 0)
        return -1;
    if (t.is_string)
        j->flags[i] |= (uint8_t)(NLP_STR << side);
    if (t.is_string && !nlp_batch_wide(t.p, t.n)) {
        p = t.p;
        j->flags[i] |= (uint8_t)(NLP_HELD << side);
    } else {
        uint8_t* d = nlp_batch_room(j, t.n);
        if (!d) {
            nlp_text_free(ctx, &t);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        if (t.n)
            memcpy(d, t.p, t.n);
        p = d;
        nlp_text_free(ctx, &t);
    }
    if (side) {
        j->rows[i].b = p;
        j->rows[i].bn = t.n;
    } else {
        j->rows[i].a = p;
        j->rows[i].an = t.n;
    }
    j->bytes += t.n;
    return 0;
}

static int nlp_batch_element(JSContext* ctx, NlpBatch* j, JSValueConst inputs, size_t i)
{
    JSValue el = JS_GetPropertyUint32(ctx, inputs, (uint32_t)i), va, vb;
    int is_pair, rc = -1;
    int64_t pl = 0;
    if (JS_IsException(el))
        return -1;
    is_pair = JS_IsArray(ctx, el);
    if (is_pair <= 0) {
        if (is_pair == 0)
            rc = nlp_batch_text(ctx, j, el, i, 0);
        JS_FreeValue(ctx, el);
        return rc;
    }
    if (dyn_js_len(ctx, el, &pl) < 0) {
        JS_FreeValue(ctx, el);
        return -1;
    }
    if (pl != 2) {
        JS_FreeValue(ctx, el);
        JS_ThrowTypeError(ctx, "%s: input %zu: a pair is an array of exactly two texts", j->who, i);
        return -1;
    }
    j->rows[i].pair = 1;
    va = JS_GetPropertyUint32(ctx, el, 0);
    vb = JS_IsException(va) ? JS_UNDEFINED : JS_GetPropertyUint32(ctx, el, 1);
    JS_FreeValue(ctx, el);
    if (!JS_IsException(va) && !JS_IsException(vb) && nlp_batch_text(ctx, j, va, i, 0) == 0)
        rc = nlp_batch_text(ctx, j, vb, i, 1);
    JS_FreeValue(ctx, va);
    JS_FreeValue(ctx, vb);
    return rc;
}

static void nlp_batch_release(JSContext* ctx, NlpBatch* j)
{
    size_t i;
    NlpBlock* k;
    if (!j)
        return;
    for (i = 0; j->flags && i < j->n; i++) {
        if (j->flags[i] & NLP_HELD)
            JS_FreeCString(ctx, (const char*)j->rows[i].a);
        if (j->flags[i] & (NLP_HELD << 1))
            JS_FreeCString(ctx, (const char*)j->rows[i].b);
    }
    while ((k = j->blocks) != NULL) {
        j->blocks = k->next;
        free(k);
    }
    dyn_tk_hfbatch_free(&j->b);
    nlp_hf_unref(j->hf);
    free(j->rows);
    free(j->flags);
    free(j);
}

static NlpBatch* nlp_batch_collect(JSContext* ctx, NlpTok* tok, int argc, JSValueConst* argv, const char* who, int defer_utf8)
{
    NlpHfOpts so;
    NlpBatch* j;
    int64_t len;
    size_t i;
    if (nlp_hf_opts(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, who, 5, &so) < 0)
        return NULL;
    if (argc < 1 || !JS_IsObject(argv[0])) {
        JS_ThrowTypeError(ctx, "%s: inputs must be an array of texts or [text, text] pairs", who);
        return NULL;
    }
    if (dyn_js_len(ctx, argv[0], &len) < 0)
        return NULL;
    if (len < 0 || len > (1 << 24)) {
        JS_ThrowRangeError(ctx, "%s: at most 2^24 inputs per call", who);
        return NULL;
    }
    j = (NlpBatch*)calloc(1, sizeof *j);
    if (j) {
        j->rows = (dyn_tk_hfrow_t*)calloc((size_t)len + 1, sizeof *j->rows);
        j->flags = (uint8_t*)calloc((size_t)len + 1, 1);
    }
    if (!j || !j->rows || !j->flags) {
        nlp_batch_release(ctx, j);
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    j->ctx = ctx;
    j->who = who;
    j->defer_utf8 = defer_utf8;
    j->n = (size_t)len;
    for (i = 0; i < j->n; i++) {
        if (i % NLP_POLL_ROWS == 0 && JS_CheckInterrupt(ctx))
            goto fail;
        if (nlp_batch_element(ctx, j, argv[0], i) < 0)
            goto fail;
    }
    j->hf = nlp_hf_ref(tok->hf);
    nlp_hf_apply(&so, &j->o);
    j->o.no_pad = so.pad_longest;
    j->o.want_off = so.want_offsets;
    j->offsets = so.want_offsets;
    return j;
fail:
    nlp_batch_release(ctx, j);
    return NULL;
}

static int nlp_batch_stop(void* p)
{
    NlpBatch* j = (NlpBatch*)p;
    if (!j->stopped) {
        int st = dyn_fiber_cancel_state();
        j->stopped = st > 0 || (st < 0 && JS_CheckInterrupt(j->ctx) != 0);
    }
    return j->stopped;
}

typedef struct {
    void (*fn)(void*, unsigned);
    void* arg;
} NlpPar;

static void nlp_par_entry(void* arg, unsigned worker, unsigned nworkers, dyn_par_t* par)
{
    NlpPar* p = (NlpPar*)arg;
    (void)nworkers;
    (void)par;
    p->fn(p->arg, worker);
}

static void nlp_par_run(void* ctx, unsigned workers, void (*fn)(void*, unsigned), void* arg)
{
    NlpPar p;
    (void)ctx;
    p.fn = fn;
    p.arg = arg;
    (void)dyn_par_run(workers, nlp_par_entry, &p);
}

typedef struct {
    NlpBatch* j;
    _Atomic size_t next;
} NlpOffJob;

static void nlp_off_worker(void* arg, unsigned worker)
{
    NlpOffJob* o = (NlpOffJob*)arg;
    NlpBatch* j = o->j;
    size_t at, i;
    (void)worker;
    while ((at = atomic_fetch_add(&o->next, NLP_OFF_ROWS)) < j->n) {
        for (i = at; i < j->n && i < at + NLP_OFF_ROWS; i++) {
            const dyn_tk_hfrow_t* r = &j->rows[i];
            size_t base = i * j->b.length;
            NlpText ta, tb;
            if (!(j->flags[i] & (NLP_STR | (NLP_STR << 1))))
                continue;
            ta.p = r->a;
            ta.n = r->an;
            ta.is_string = j->flags[i] & NLP_STR;
            tb.p = r->b;
            tb.n = r->bn;
            tb.is_string = j->flags[i] & (NLP_STR << 1);
            nlp_hf_off16_pair(&ta, r->pair ? &tb : NULL, j->b.seq + base, j->b.off + 2 * base, j->b.length);
        }
    }
}

static int nlp_batch_utf8(NlpBatch* j)
{
    size_t i, since = 0;
    int side;
    for (i = 0; i < j->n; i++) {
        for (side = 0; side <= j->rows[i].pair; side++) {
            const uint8_t* p = side ? j->rows[i].b : j->rows[i].a;
            size_t n = side ? j->rows[i].bn : j->rows[i].an;
            if (j->flags[i] & (NLP_STR << side))
                continue;
            since += n + 1;
            if (!dyn_tk_utf8_valid(p, n, &j->bad_byte)) {
                j->bad = i;
                return DYN_TK_E_UTF8;
            }
        }
        if (since >= NLP_BLOCK_MAX) {
            since = 0;
            if (nlp_batch_stop(j))
                return DYN_TK_E_CANCEL;
        }
    }
    return 0;
}

static int nlp_batch_work(NlpBatch* j)
{
    dyn_tk_hfrun_t run;
    memset(&run, 0, sizeof run);
    run.run = nlp_par_run;
    run.workers = dyn_par_plan(j->bytes, NLP_PAR_MIN_BYTES, 0);
    run.stop = nlp_batch_stop;
    run.stop_ctx = j;
    if (j->defer_utf8 && (j->rc = nlp_batch_utf8(j)) != 0)
        return 0;
    j->rc = dyn_tk_hf_encode_batch_run(j->hf->h, j->rows, j->n, &j->o, NLP_MAX_SLOTS, &run, &j->b, &j->bad);
    if (!j->rc && j->offsets) {
        NlpOffJob o;
        o.j = j;
        atomic_init(&o.next, 0);
        nlp_par_run(NULL, run.workers, nlp_off_worker, &o);
    }
    return 0;
}

static JSValue nlp_batch_finish(JSContext* ctx, NlpBatch* j)
{
    char at[96];
    if (j->stopped) {
        if (JS_HasUncatchableException(ctx))
            return JS_EXCEPTION;
        return JS_ThrowInternalError(ctx, "%s: interrupted", j->who);
    }
    if (!j->rc)
        return nlp_batch_result(ctx, &j->b, j->offsets);
    if (j->rc == DYN_TK_E_UTF8 && j->defer_utf8)
        return JS_ThrowRangeError(ctx, "%s: input is not valid UTF-8 (bad byte at offset %zu)", j->who, j->bad_byte);
    if (j->rc == DYN_TK_E_LIMIT && j->bad == SIZE_MAX)
        return JS_ThrowRangeError(ctx, "%s: rows x length passes 2^28 slots", j->who);
    if (j->bad == SIZE_MAX)
        return nlp_hf_rc(ctx, j->who, j->rc);
    snprintf(at, sizeof at, "%s: input %zu", j->who, j->bad);
    return nlp_hf_rc(ctx, at, j->rc);
}

JSValue nlp_hf_encode_batch_full(JSContext* ctx, NlpTok* tok, int argc, JSValueConst* argv)
{
    NlpBatch* j = nlp_batch_collect(ctx, tok, argc, argv, "Tokenizer.encodeBatchFull", 0);
    JSValue res;
    if (!j)
        return JS_EXCEPTION;
    (void)nlp_batch_work(j);
    res = nlp_batch_finish(ctx, j);
    nlp_batch_release(ctx, j);
    return res;
}

static JSValue nlp_batch_entry(JSContext* ctx, void* arg)
{
    NlpBatch* j = (NlpBatch*)arg;
    JSValue res;
    (void)DYN_OFFLOAD_CPU(nlp_batch_work(j));
    res = nlp_batch_finish(ctx, j);
    nlp_batch_release(ctx, j);
    return res;
}

JSValue nlp_hf_encode_batch_full_offload(JSContext* ctx, NlpTok* tok, int argc, JSValueConst* argv)
{
    NlpBatch* j = nlp_batch_collect(ctx, tok, argc, argv, "Tokenizer.encodeBatchFullOffload", 1);
    JSValue p;
    if (!j)
        return nlp_reject(ctx);
    p = dyn_fiber_start(ctx, nlp_batch_entry, j);
    if (JS_IsException(p)) {
        nlp_batch_release(ctx, j);
        return nlp_reject(ctx);
    }
    return p;
}

#endif
