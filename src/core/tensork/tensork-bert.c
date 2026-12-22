#include "tensork-int.h"
#include "tensork-nn.h"

#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define BERT_POOL_HEAD (-1)

struct tk_bert {
    tk_bert_weights_t w;
    unsigned dh;
    atomic_int busy;
    atomic_size_t work;
    tk_arena_t act, gem;
    size_t act_need, gem_need;
};

static int bert_float_dt(int dt)
{
    return dt == TK_F32 || dt == TK_F16 || dt == TK_BF16;
}

static int bert_proj_dt(int dt)
{
    return bert_float_dt(dt) || dt == TK_Q8_0 || dt == TK_Q4_0;
}

int tk_bert_new(const tk_bert_weights_t* w, tk_bert_t** out)
{
    const tk_bert_cfg_t* c;
    tk_bert_t* b;
    unsigned l;
    if (!w || !out)
        return TK_EINVAL;
    *out = NULL;
    c = &w->cfg;
    if (c->layers == 0 || c->layers > TK_BERT_MAX_LAYERS || c->hidden == 0 || c->hidden > TK_BERT_MAX_HIDDEN || c->heads == 0 || c->hidden % c->heads
        || c->inter == 0 || c->inter > TK_BERT_MAX_INTER || c->vocab == 0 || c->max_pos == 0 || c->type_vocab == 0 || !(c->eps >= 0.0f) || !isfinite(c->eps))
        return TK_EINVAL;
    if (!w->layer || !w->emb_g || !w->emb_b || !w->word.data || !w->pos.data || !w->type.data)
        return TK_EINVAL;
    if (!bert_float_dt(w->word.dtype) || !bert_float_dt(w->pos.dtype) || !bert_float_dt(w->type.dtype))
        return TK_EINVAL;
    for (l = 0; l < c->layers; l++) {
        const tk_bert_layer_t* y = &w->layer[l];
        const tk_bert_mat_t* m[6];
        unsigned i;
        m[0] = &y->q;
        m[1] = &y->k;
        m[2] = &y->v;
        m[3] = &y->o;
        m[4] = &y->up;
        m[5] = &y->down;
        for (i = 0; i < 6; i++) {
            unsigned cols = i == 5 ? c->inter : c->hidden;
            if (!m[i]->data || !bert_proj_dt(m[i]->dtype) || ((m[i]->dtype == TK_Q8_0 || m[i]->dtype == TK_Q4_0) && cols % TK_QBLOCK))
                return TK_EINVAL;
        }
        if (!y->bq || !y->bk || !y->bv || !y->bo || !y->bup || !y->bdown || !y->ln1_g || !y->ln1_b || !y->ln2_g || !y->ln2_b)
            return TK_EINVAL;
    }
    if (w->head.labels) {
        const tk_bert_head_t* d = &w->head;
        if (d->labels > TK_BERT_MAX_LABELS || !d->pooler.data || !d->classifier.data || !d->pooler_b || !d->classifier_b || !bert_float_dt(d->pooler.dtype)
            || !bert_float_dt(d->classifier.dtype))
            return TK_EINVAL;
    }
    b = (tk_bert_t*)tk_alloc_hook(64, 64u * ((sizeof *b + 63u) / 64u));
    if (!b)
        return TK_ENOMEM;
    memset(b, 0, sizeof *b);
    b->w = *w;
    b->dh = c->hidden / c->heads;
    atomic_init(&b->busy, 0);
    atomic_init(&b->work, 0);
    *out = b;
    return TK_OK;
}

void tk_bert_free(tk_bert_t* b)
{
    if (!b)
        return;
    tk_arena_destroy(&b->act);
    tk_arena_destroy(&b->gem);
    tk_free_hook(b);
}

size_t tk_bert_work_bytes(const tk_bert_t* b)
{
    return b ? atomic_load_explicit(&b->work, memory_order_relaxed) : 0;
}

typedef struct {
    void (*body)(void*, size_t);
    void* arg;
    size_t n;
    atomic_size_t next;
} bert_par_t;

static void bert_worker(void* a, unsigned w, unsigned nw)
{
    bert_par_t* p = (bert_par_t*)a;
    (void)w;
    (void)nw;
    for (;;) {
        size_t t = atomic_fetch_add(&p->next, 1);
        if (t >= p->n)
            break;
        p->body(p->arg, t);
    }
}

static void bert_par(const tk_opts_t* o, size_t n, void (*body)(void*, size_t), void* arg)
{
    bert_par_t p;
    unsigned nw;
    size_t i;
    p.body = body;
    p.arg = arg;
    p.n = n;
    atomic_init(&p.next, 0);
    nw = o && o->runner && o->runner->run ? (o->nthreads ? o->nthreads : o->runner->max_workers) : 1;
    if (o && o->runner && o->runner->max_workers && nw > o->runner->max_workers)
        nw = o->runner->max_workers;
    if (nw <= 1 || n < 2) {
        for (i = 0; i < n; i++)
            body(arg, i);
        return;
    }
    if ((size_t)nw > n)
        nw = (unsigned)n;
    (void)o->runner->run(o->runner->ctx, nw, bert_worker, &p);
}

typedef struct {
    const tk_kern_t* kern;
    const tk_ops_t* ops;
    const float *q, *k, *v;
    float* ctx;
    const uint8_t* mask;
    size_t seq, nq, hidden, heads, dh;
    float scale;
    atomic_int rc;
} bert_attn_t;

static void bert_attn_task(void* arg, size_t t)
{
    bert_attn_t* a = (bert_attn_t*)arg;
    size_t sq = t / a->heads, h = t % a->heads, base = sq * a->seq * a->hidden + h * a->dh, qbase = sq * a->nq * a->hidden + h * a->dh;
    tk_attn_t at;
    int rc;
    memset(&at, 0, sizeof at);
    at.q = a->q + qbase;
    at.k = a->k + base;
    at.v = a->v + base;
    at.o = a->ctx + qbase;
    at.ldq = at.ldk = at.ldv = at.ldo = a->hidden;
    at.nq = a->nq;
    at.nk = a->seq;
    at.dh = a->dh;
    at.scale = a->scale;
    at.keep = a->mask ? a->mask + sq * a->seq : NULL;
    rc = tk_attention(a->kern, a->ops, &at);
    if (rc != TK_OK)
        atomic_store(&a->rc, rc);
}

static void bert_acc(float* dst, const tk_bert_mat_t* t, size_t row, size_t n, const tk_kern_t* kern, int first)
{
    float tmp[512];
    size_t i = 0;
    if (t->dtype == TK_F32) {
        const uint8_t* p = (const uint8_t*)t->data + row * n * sizeof(float);
        if (first)
            memcpy(dst, p, n * sizeof(float));
        else
            kern->axpy_f32(dst, 1.0f, (const float*)(const void*)p, n);
        return;
    }
    while (i < n) {
        size_t c = n - i < 512 ? n - i : 512;
        const uint16_t* p = (const uint16_t*)(const void*)((const uint8_t*)t->data + (row * n + i) * 2);
        if (t->dtype == TK_F16)
            tk_f16_to_f32_n(tmp, p, c);
        else
            tk_bf16_to_f32_n(tmp, p, c);
        if (first)
            memcpy(dst + i, tmp, c * sizeof(float));
        else
            kern->axpy_f32(dst + i, 1.0f, tmp, c);
        i += c;
    }
}

enum { BR_BIAS, BR_LN, BR_GELU, BR_EMBED };

#define BERT_ROWS 32u

typedef struct {
    int kind;
    const tk_kern_t* kern;
    const tk_ops_t* ops;
    float *x, *y;
    const float *res, *bias, *gamma, *beta;
    size_t rows, n;
    float eps;
    int tanh_form;
    const tk_bert_weights_t* w;
    const uint32_t *ids, *types;
    size_t seq;
} bert_rows_t;

static void bert_rows_task(void* arg, size_t t)
{
    bert_rows_t* r = (bert_rows_t*)arg;
    size_t r0 = t * BERT_ROWS, cnt = r->rows - r0 < BERT_ROWS ? r->rows - r0 : BERT_ROWS;
    size_t n = r->n;
    if (r->kind == BR_BIAS) {
        r->ops->add_bias(r->x + r0 * n, r->bias, cnt, n);
    } else if (r->kind == BR_LN) {
        r->ops->layernorm(r->y + r0 * n, r->x + r0 * n, r->res ? r->res + r0 * n : NULL, r->bias, r->gamma, r->beta, cnt, n, r->eps);
    } else if (r->kind == BR_GELU) {
        r->ops->bias_gelu(r->x + r0 * n, r->bias, cnt, n, r->tanh_form);
    } else {
        size_t i;
        for (i = r0; i < r0 + cnt; i++) {
            float* xr = r->x + i * n;
            bert_acc(xr, &r->w->word, r->ids[i], n, r->kern, 1);
            bert_acc(xr, &r->w->pos, i % r->seq, n, r->kern, 0);
            bert_acc(xr, &r->w->type, r->types ? r->types[i] : 0, n, r->kern, 0);
        }
        r->ops->layernorm(r->x + r0 * n, r->x + r0 * n, NULL, NULL, r->gamma, r->beta, cnt, n, r->eps);
    }
}

static void bert_rows(const tk_opts_t* o, bert_rows_t* r)
{
    bert_par(o, (r->rows + BERT_ROWS - 1) / BERT_ROWS, bert_rows_task, r);
}

static int bert_project(const tk_opts_t* o, const float* x, size_t m, size_t kdim, size_t ndim, const tk_bert_mat_t* w, float* y)
{
    if (w->dtype == TK_Q8_0 || w->dtype == TK_Q4_0)
        return tk_gemm_q(o, m, ndim, kdim, 1.0f, x, kdim, w->data, w->dtype, 0.0f, y, ndim);
    return tk_gemm(o, 0, 1, m, ndim, kdim, 1.0f, x, TK_F32, kdim, w->data, w->dtype, kdim, 0.0f, y, ndim);
}

static size_t bert_round(size_t n)
{
    return (n + 63u) & ~(size_t)63u;
}

static int bert_prepare(tk_bert_t* b, const tk_opts_t* o, const tk_kern_t* kern, size_t tok, size_t* act_need)
{
    const tk_bert_cfg_t* c = &b->w.cfg;
    size_t h = c->hidden, in = c->inter, need, gneed = 0, a1, nth, s, labels = b->w.head.labels;
    int rc = 0, i;
    nth = o && o->nthreads ? o->nthreads : o && o->runner && o->runner->max_workers ? o->runner->max_workers : 1;
    rc |= tk_mul_size(tok, h, &a1);
    rc |= tk_mul_size(a1, 6 * sizeof(float), &need);
    rc |= tk_mul_size(tok, in * sizeof(float), &s);
    if (rc || need > SIZE_MAX - s - 4096)
        return TK_EOVERFLOW;
    need += bert_round(s) + 7 * 64 + 256;
    {
        size_t shapes[4][2] = { { h, h }, { in, h }, { h, in }, { labels, h } };
        for (i = 0; i < (labels ? 4 : 3); i++) {
            size_t g = tk_gemm_scratch(kern, (unsigned)nth, tok, shapes[i][0], shapes[i][1]);
            size_t gq = tk_gemm_q_scratch(tok, shapes[i][1]);
            if (g > gneed)
                gneed = g;
            if (gq > gneed)
                gneed = gq;
        }
    }
    *act_need = need;
    if (b->act.cap < need) {
        tk_arena_destroy(&b->act);
        if (tk_arena_create(&b->act, need))
            return TK_ENOMEM;
    }
    if (b->gem.cap < gneed + 256) {
        tk_arena_destroy(&b->gem);
        if (tk_arena_create(&b->gem, gneed + 256))
            return TK_ENOMEM;
    }
    atomic_store_explicit(&b->work, b->act.cap + b->gem.cap, memory_order_relaxed);
    return TK_OK;
}

static int bert_head(const tk_bert_t* b, const tk_opts_t* o, const tk_ops_t* ops, const float* first, float* pooled, size_t nseq, int activation, float* out)
{
    const tk_bert_head_t* d = &b->w.head;
    size_t h = b->w.cfg.hidden, n = d->labels, i;
    int rc = bert_project(o, first, nseq, h, h, &d->pooler, pooled);
    if (rc)
        return rc;
    ops->add_bias(pooled, d->pooler_b, nseq, h);
    for (i = 0; i < nseq * h; i++)
        pooled[i] = tanhf(pooled[i]);
    rc = bert_project(o, pooled, nseq, h, n, &d->classifier, out);
    if (rc)
        return rc;
    ops->add_bias(out, d->classifier_b, nseq, n);
    if (activation)
        for (i = 0; i < nseq * n; i++)
            out[i] = 1.0f / (1.0f + expf(-out[i]));
    return TK_OK;
}

static int bert_chunk(tk_bert_t* b, const tk_opts_t* o, const tk_kern_t* kern, const tk_ops_t* ops, const uint32_t* ids, const uint32_t* types, const uint8_t* mask, size_t nseq, size_t seq, int pooling, int post, float* out)
{
    const tk_bert_cfg_t* c = &b->w.cfg;
    size_t h = c->hidden, in = c->inter, tok = nseq * seq, l, s, mark;
    float *x, *q, *k, *v, *ctx, *tmp, *ffn;
    tk_opts_t go;
    bert_rows_t rr;
    int rc = TK_OK;
    mark = tk_arena_mark(&b->act);
    x = (float*)tk_arena_alloc(&b->act, tok * h * 4);
    q = (float*)tk_arena_alloc(&b->act, tok * h * 4);
    k = (float*)tk_arena_alloc(&b->act, tok * h * 4);
    v = (float*)tk_arena_alloc(&b->act, tok * h * 4);
    ctx = (float*)tk_arena_alloc(&b->act, tok * h * 4);
    tmp = (float*)tk_arena_alloc(&b->act, tok * h * 4);
    ffn = (float*)tk_arena_alloc(&b->act, tok * in * 4);
    if (!x || !q || !k || !v || !ctx || !tmp || !ffn) {
        tk_arena_release(&b->act, mark);
        return TK_ENOMEM;
    }
    go = *o;
    go.kern = kern;
    go.scratch = &b->gem;
    memset(&rr, 0, sizeof rr);
    rr.kern = kern;
    rr.ops = ops;
    rr.rows = tok;
    rr.n = h;
    rr.eps = c->eps;
    rr.w = &b->w;
    rr.ids = ids;
    rr.types = types;
    rr.seq = seq;
    rr.kind = BR_EMBED;
    rr.x = x;
    rr.gamma = b->w.emb_g;
    rr.beta = b->w.emb_b;
    bert_rows(o, &rr);
    for (l = 0; l < c->layers && rc == TK_OK; l++) {
        const tk_bert_layer_t* y = &b->w.layer[l];
        bert_attn_t at;
        int first_only = pooling == BERT_POOL_HEAD && l + 1 == c->layers;
        size_t rows = first_only ? nseq : tok;
        if (o->cancel && *o->cancel) {
            rc = TK_ECANCEL;
            break;
        }
        rc = bert_project(&go, x, tok, h, h, &y->k, k);
        if (!rc)
            rc = bert_project(&go, x, tok, h, h, &y->v, v);
        if (rc)
            break;
        if (first_only)
            for (s = 1; s < nseq; s++)
                memmove(x + s * h, x + s * seq * h, h * sizeof(float));
        rc = bert_project(&go, x, rows, h, h, &y->q, q);
        if (rc)
            break;
        rr.kind = BR_BIAS;
        rr.rows = tok;
        rr.n = h;
        rr.x = k;
        rr.bias = y->bk;
        bert_rows(o, &rr);
        rr.x = v;
        rr.bias = y->bv;
        bert_rows(o, &rr);
        rr.rows = rows;
        rr.x = q;
        rr.bias = y->bq;
        bert_rows(o, &rr);
        memset(&at, 0, sizeof at);
        at.kern = kern;
        at.ops = ops;
        at.q = q;
        at.k = k;
        at.v = v;
        at.ctx = ctx;
        at.mask = mask;
        at.seq = seq;
        at.nq = first_only ? 1 : seq;
        at.hidden = h;
        at.heads = c->heads;
        at.dh = b->dh;
        at.scale = 1.0f / sqrtf((float)b->dh);
        atomic_init(&at.rc, TK_OK);
        bert_par(o, nseq * c->heads, bert_attn_task, &at);
        rc = atomic_load(&at.rc);
        if (rc)
            break;
        rc = bert_project(&go, ctx, rows, h, h, &y->o, tmp);
        if (rc)
            break;
        rr.kind = BR_LN;
        rr.x = tmp;
        rr.y = x;
        rr.res = x;
        rr.bias = y->bo;
        rr.gamma = y->ln1_g;
        rr.beta = y->ln1_b;
        bert_rows(o, &rr);
        rc = bert_project(&go, x, rows, h, in, &y->up, ffn);
        if (rc)
            break;
        rr.kind = BR_GELU;
        rr.n = in;
        rr.x = ffn;
        rr.bias = y->bup;
        rr.tanh_form = c->tanh_gelu;
        bert_rows(o, &rr);
        rc = bert_project(&go, ffn, rows, in, h, &y->down, tmp);
        if (rc)
            break;
        rr.kind = BR_LN;
        rr.n = h;
        rr.x = tmp;
        rr.y = x;
        rr.res = x;
        rr.bias = y->bdown;
        rr.gamma = y->ln2_g;
        rr.beta = y->ln2_b;
        bert_rows(o, &rr);
    }
    if (!rc && pooling == BERT_POOL_HEAD) {
        rc = bert_head(b, &go, ops, x, q, nseq, post, out);
    } else if (!rc) {
        for (s = 0; s < nseq; s++) {
            float* dst = out + s * h;
            if (pooling == 1)
                memcpy(dst, x + s * seq * h, h * sizeof(float));
            else
                tk_pool_mean(kern, dst, x + s * seq * h, h, seq, h, mask ? mask + s * seq : NULL);
            if (post)
                ops->l2norm(dst, 1, h, 1e-12f);
        }
    }
    tk_arena_release(&b->act, mark);
    return rc;
}

static int bert_run_batch(tk_bert_t* b, const tk_opts_t* o, const uint32_t* ids, const uint32_t* types, const uint8_t* mask, size_t batch, size_t seq, int pooling, int post, float* out)
{
    const tk_bert_cfg_t* c;
    tk_opts_t none;
    const tk_kern_t* kern;
    const tk_ops_t* ops;
    size_t per, done = 0, i, total, width;
    int rc = TK_OK, expected = 0;
    c = &b->w.cfg;
    width = pooling == BERT_POOL_HEAD ? b->w.head.labels : c->hidden;
    if (batch == 0 || seq == 0)
        return batch == 0 ? TK_OK : TK_EINVAL;
    if (!ids || seq > c->max_pos)
        return TK_EINVAL;
    if (tk_mul_size(batch, seq, &total) || total > UINT32_MAX)
        return TK_EOVERFLOW;
    if (!atomic_compare_exchange_strong(&b->busy, &expected, 1))
        return TK_EBUSY;
    memset(&none, 0, sizeof none);
    if (!o)
        o = &none;
    kern = o->kern ? o->kern : tk_kern_best();
    ops = tk_ops_tier(kern->tier);
    if (!ops)
        ops = tk_ops_best();
    for (i = 0; i < total; i++)
        if (ids[i] >= c->vocab || (types && types[i] >= c->type_vocab)) {
            rc = TK_ERANGE;
            break;
        }
    per = TK_BERT_CHUNK_TOKENS / seq;
    if (per == 0)
        per = 1;
    while (!rc && done < batch) {
        size_t n = batch - done < per ? batch - done : per, need;
        rc = bert_prepare(b, o, kern, n * seq, &need);
        if (!rc)
            rc = bert_chunk(b, o, kern, ops, ids + done * seq, types ? types + done * seq : NULL, mask ? mask + done * seq : NULL, n, seq, pooling, post, out + done * width);
        done += n;
    }
    atomic_store(&b->busy, 0);
    return rc;
}

int tk_bert_embed(tk_bert_t* b, const tk_opts_t* o, const uint32_t* ids, const uint32_t* types, const uint8_t* mask, size_t batch, size_t seq, int pooling, int normalize, float* out)
{
    if (!b || !out || (batch && (pooling != 0 && pooling != 1)))
        return TK_EINVAL;
    return bert_run_batch(b, o, ids, types, mask, batch, seq, pooling, normalize, out);
}

int tk_bert_score(tk_bert_t* b, const tk_opts_t* o, const uint32_t* ids, const uint32_t* types, const uint8_t* mask, size_t batch, size_t seq, int activation, float* out)
{
    if (!b || !out || !b->w.head.labels || (activation != 0 && activation != 1))
        return TK_EINVAL;
    return bert_run_batch(b, o, ids, types, mask, batch, seq, BERT_POOL_HEAD, activation, out);
}
