/* tests/nn/test_tensork_bert.c -- tk_bert_embed against an independent naive fp64 BERT written in this file.
 * ORACLE: embeddings (word + position + token type) -> LayerNorm -> layers of {Q K V projections, full-matrix softmax attention
 * with key masks in double, output projection + residual + LayerNorm, GELU (erf or tanh) feed-forward + residual + LayerNorm}
 * -> masked mean or first-token pooling -> optional L2 normalisation, from the same float weights (f16/bf16 weights are
 * rounded first, q8_0/q4_0 are compared by cosine because activations are quantized too). Also: threads must be bit-identical
 * to the serial run, chunking (more than 1024 tokens), a warm call allocates nothing, forced allocation failure at every
 * allocation, a one-shot cancel, EBUSY from a second caller, invalid ids and configs.
 * Classifier: tk_bert_score (which computes only the first token's row in the last layer) against the same full fp64 encoder
 * followed by tanh(pooler) and the classifier; 1 to 4096 labels, two chunks, embed on the same handle afterwards. */
#include "core/dyn-tensork.h"
#include "../lib/dyn-fuzzkit.h"
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>

typedef struct {
    tk_bert_cfg_t cfg;
    float *word, *pos, *type, *eg, *eb;
    float **lw[6];
    float **lb[6];
    float **lg[4];
    tk_bert_layer_t* ly;
    void** own;
    size_t nown;
} model_t;

static void* amal(size_t n, size_t sz)
{
    size_t t;
    if (__builtin_mul_overflow(n, sz, &t) || t > SIZE_MAX - 64)
        abort();
    return malloc(t + 64);
}

static float rnd(fk_rng_t* r, double lo, double hi)
{
    return (float)(lo + (hi - lo) * ((double)fk_below(r, 2000001) / 2000000.0));
}

static float* rvec(fk_rng_t* r, size_t n, double lo, double hi)
{
    float* p = (float*)amal(n, 4);
    size_t i;
    for (i = 0; i < n; i++)
        p[i] = rnd(r, lo, hi);
    return p;
}

typedef struct {
    float *w, *f;
    void* store;
    int dtype;
} mat_t;

static mat_t mk_mat(fk_rng_t* r, size_t rows, size_t cols, int dt)
{
    mat_t m;
    size_t n = rows * cols, i;
    m.w = rvec(r, n, -0.25, 0.25);
    m.f = (float*)amal(n, 4);
    m.dtype = dt;
    m.store = NULL;
    if (dt == TK_F32) {
        m.store = amal(n, 4);
        memcpy(m.store, m.w, n * 4);
        memcpy(m.f, m.w, n * 4);
    } else if (dt == TK_F16 || dt == TK_BF16) {
        uint16_t* h = (uint16_t*)amal(n, 2);
        for (i = 0; i < n; i++) {
            h[i] = dt == TK_F16 ? tk_f32_to_f16(m.w[i]) : tk_f32_to_bf16(m.w[i]);
            m.f[i] = dt == TK_F16 ? tk_f16_to_f32(h[i]) : tk_bf16_to_f32(h[i]);
        }
        m.store = h;
    } else if (dt == TK_Q8_0) {
        tk_q8_0_t* q = (tk_q8_0_t*)amal(n / 32, sizeof *q);
        (void)tk_quantize_q8_0(m.w, n, q);
        (void)tk_dequantize_q8_0(q, n, m.f);
        m.store = q;
    } else {
        tk_q4_0_t* q = (tk_q4_0_t*)amal(n / 32, sizeof *q);
        (void)tk_quantize_q4_0(m.w, n, q);
        (void)tk_dequantize_q4_0(q, n, m.f);
        m.store = q;
    }
    return m;
}

typedef struct {
    tk_bert_weights_t w;
    tk_bert_layer_t* ly;
    mat_t word, pos, type, mats[16][6];
    float *eg, *eb, *vec[16][10];
    mat_t hp, hc;
    float *hpb, *hcb;
} bm_t;

static void build(bm_t* m, fk_rng_t* r, unsigned layers, unsigned h, unsigned heads, unsigned inter, unsigned vocab, unsigned maxp, unsigned types, int proj_dt, int tanh_form)
{
    unsigned l;
    memset(m, 0, sizeof *m);
    m->w.cfg.layers = layers;
    m->w.cfg.hidden = h;
    m->w.cfg.heads = heads;
    m->w.cfg.inter = inter;
    m->w.cfg.vocab = vocab;
    m->w.cfg.max_pos = maxp;
    m->w.cfg.type_vocab = types;
    m->w.cfg.eps = 1e-12f;
    m->w.cfg.tanh_gelu = tanh_form;
    m->word = mk_mat(r, vocab, h, proj_dt == TK_F16 ? TK_F16 : TK_F32);
    m->pos = mk_mat(r, maxp, h, proj_dt == TK_BF16 ? TK_BF16 : TK_F32);
    m->type = mk_mat(r, types, h, TK_F32);
    m->eg = rvec(r, h, 0.8, 1.2);
    m->eb = rvec(r, h, -0.1, 0.1);
    m->ly = (tk_bert_layer_t*)calloc(layers, sizeof *m->ly);
    if (!m->ly)
        abort();
    for (l = 0; l < layers; l++) {
        tk_bert_layer_t* y = &m->ly[l];
        mat_t* q = m->mats[l];
        q[0] = mk_mat(r, h, h, proj_dt);
        q[1] = mk_mat(r, h, h, proj_dt);
        q[2] = mk_mat(r, h, h, proj_dt);
        q[3] = mk_mat(r, h, h, proj_dt);
        q[4] = mk_mat(r, inter, h, proj_dt);
        q[5] = mk_mat(r, h, inter, proj_dt);
        y->q.data = q[0].store;
        y->q.dtype = q[0].dtype;
        y->k.data = q[1].store;
        y->k.dtype = q[1].dtype;
        y->v.data = q[2].store;
        y->v.dtype = q[2].dtype;
        y->o.data = q[3].store;
        y->o.dtype = q[3].dtype;
        y->up.data = q[4].store;
        y->up.dtype = q[4].dtype;
        y->down.data = q[5].store;
        y->down.dtype = q[5].dtype;
        m->vec[l][0] = rvec(r, h, -0.2, 0.2);
        m->vec[l][1] = rvec(r, h, -0.2, 0.2);
        m->vec[l][2] = rvec(r, h, -0.2, 0.2);
        m->vec[l][3] = rvec(r, h, -0.2, 0.2);
        m->vec[l][4] = rvec(r, inter, -0.2, 0.2);
        m->vec[l][5] = rvec(r, h, -0.2, 0.2);
        m->vec[l][6] = rvec(r, h, 0.8, 1.2);
        m->vec[l][7] = rvec(r, h, -0.1, 0.1);
        m->vec[l][8] = rvec(r, h, 0.8, 1.2);
        m->vec[l][9] = rvec(r, h, -0.1, 0.1);
        y->bq = m->vec[l][0];
        y->bk = m->vec[l][1];
        y->bv = m->vec[l][2];
        y->bo = m->vec[l][3];
        y->bup = m->vec[l][4];
        y->bdown = m->vec[l][5];
        y->ln1_g = m->vec[l][6];
        y->ln1_b = m->vec[l][7];
        y->ln2_g = m->vec[l][8];
        y->ln2_b = m->vec[l][9];
    }
    m->w.word.data = m->word.store;
    m->w.word.dtype = m->word.dtype;
    m->w.pos.data = m->pos.store;
    m->w.pos.dtype = m->pos.dtype;
    m->w.type.data = m->type.store;
    m->w.type.dtype = m->type.dtype;
    m->w.emb_g = m->eg;
    m->w.emb_b = m->eb;
    m->w.layer = m->ly;
}

static void free_mat(mat_t* m)
{
    free(m->w);
    free(m->f);
    free(m->store);
}

static void destroy(bm_t* m)
{
    unsigned l, i;
    free_mat(&m->word);
    free_mat(&m->pos);
    free_mat(&m->type);
    free(m->eg);
    free(m->eb);
    free_mat(&m->hp);
    free_mat(&m->hc);
    free(m->hpb);
    free(m->hcb);
    for (l = 0; l < m->w.cfg.layers; l++) {
        for (i = 0; i < 6; i++)
            free_mat(&m->mats[l][i]);
        for (i = 0; i < 10; i++)
            free(m->vec[l][i]);
    }
    free(m->ly);
}

static void ref_ln(double* v, size_t n, const float* g, const float* b, double eps)
{
    double mean = 0, var = 0;
    size_t i;
    for (i = 0; i < n; i++)
        mean += v[i];
    mean /= (double)n;
    for (i = 0; i < n; i++)
        var += (v[i] - mean) * (v[i] - mean);
    var /= (double)n;
    for (i = 0; i < n; i++)
        v[i] = (v[i] - mean) / sqrt(var + eps) * (double)g[i] + (double)b[i];
}

static void ref_lin(const double* x, size_t m, size_t k, const float* w, size_t n, const float* bias, double* y)
{
    size_t i, j, p;
    for (i = 0; i < m; i++)
        for (j = 0; j < n; j++) {
            double s = bias ? (double)bias[j] : 0.0;
            for (p = 0; p < k; p++)
                s += x[i * k + p] * (double)w[j * k + p];
            y[i * n + j] = s;
        }
}

static void reference(const bm_t* m, const uint32_t* ids, const uint32_t* types, const uint8_t* mask, size_t batch, size_t seq, int pooling, int normalize, double* out)
{
    const tk_bert_cfg_t* c = &m->w.cfg;
    size_t h = c->hidden, in = c->inter, dh = h / c->heads, b, t, i, j, l, hd, d;
    for (b = 0; b < batch; b++) {
        double *x = (double*)amal(seq * h, 8), *q = (double*)amal(seq * h, 8), *k = (double*)amal(seq * h, 8), *v = (double*)amal(seq * h, 8);
        double *ctx = (double*)amal(seq * h, 8), *tmp = (double*)amal(seq * h, 8), *ffn = (double*)amal(seq * in, 8);
        for (t = 0; t < seq; t++) {
            size_t id = ids[b * seq + t], ty = types ? types[b * seq + t] : 0;
            for (d = 0; d < h; d++)
                x[t * h + d] = (double)m->word.f[id * h + d] + (double)m->pos.f[t * h + d] + (double)m->type.f[ty * h + d];
            ref_ln(x + t * h, h, m->eg, m->eb, (double)c->eps);
        }
        for (l = 0; l < c->layers; l++) {
            const tk_bert_layer_t* y = &m->ly[l];
            const mat_t* w = m->mats[l];
            ref_lin(x, seq, h, w[0].f, h, y->bq, q);
            ref_lin(x, seq, h, w[1].f, h, y->bk, k);
            ref_lin(x, seq, h, w[2].f, h, y->bv, v);
            for (hd = 0; hd < c->heads; hd++)
                for (i = 0; i < seq; i++) {
                    double mx = -INFINITY, den = 0, sc[512];
                    for (j = 0; j < seq; j++) {
                        double s = 0;
                        for (d = 0; d < dh; d++)
                            s += q[i * h + hd * dh + d] * k[j * h + hd * dh + d];
                        sc[j] = (!mask || mask[b * seq + j]) ? s / sqrt((double)dh) : -INFINITY;
                        mx = fmax(mx, sc[j]);
                    }
                    for (j = 0; j < seq; j++)
                        den += mx == -INFINITY ? 0.0 : exp(sc[j] - mx);
                    for (d = 0; d < dh; d++) {
                        double a = 0;
                        for (j = 0; j < seq; j++)
                            a += (mx == -INFINITY ? 0.0 : exp(sc[j] - mx)) * v[j * h + hd * dh + d];
                        ctx[i * h + hd * dh + d] = den > 0 ? a / den : 0.0;
                    }
                }
            ref_lin(ctx, seq, h, w[3].f, h, y->bo, tmp);
            for (i = 0; i < seq * h; i++)
                x[i] += tmp[i];
            for (t = 0; t < seq; t++)
                ref_ln(x + t * h, h, y->ln1_g, y->ln1_b, (double)c->eps);
            ref_lin(x, seq, h, w[4].f, in, y->bup, ffn);
            for (i = 0; i < seq * in; i++) {
                double u = ffn[i];
                ffn[i] = c->tanh_gelu ? 0.5 * u * (1.0 + tanh(sqrt(2.0 / M_PI) * (u + 0.044715 * u * u * u))) : 0.5 * u * (1.0 + erf(u / sqrt(2.0)));
            }
            ref_lin(ffn, seq, in, w[5].f, h, y->bdown, tmp);
            for (i = 0; i < seq * h; i++)
                x[i] += tmp[i];
            for (t = 0; t < seq; t++)
                ref_ln(x + t * h, h, y->ln2_g, y->ln2_b, (double)c->eps);
        }
        for (d = 0; d < h; d++) {
            double s = 0, cnt = 0;
            if (pooling == 1) {
                s = x[d];
                cnt = 1;
            } else {
                for (t = 0; t < seq; t++)
                    if (!mask || mask[b * seq + t]) {
                        s += x[t * h + d];
                        cnt += 1;
                    }
            }
            out[b * h + d] = cnt > 0 ? s / cnt : 0.0;
        }
        if (normalize) {
            double nn = 0;
            for (d = 0; d < h; d++)
                nn += out[b * h + d] * out[b * h + d];
            nn = fmax(sqrt(nn), 1e-12);
            for (d = 0; d < h; d++)
                out[b * h + d] /= nn;
        }
        free(x);
        free(q);
        free(k);
        free(v);
        free(ctx);
        free(tmp);
        free(ffn);
    }
}

static double cosine(const float* a, const double* b, size_t n)
{
    double ab = 0, aa = 0, bb = 0;
    size_t i;
    for (i = 0; i < n; i++) {
        ab += (double)a[i] * b[i];
        aa += (double)a[i] * (double)a[i];
        bb += b[i] * b[i];
    }
    return aa > 0 && bb > 0 ? ab / sqrt(aa * bb) : (aa == 0 && bb == 0 ? 1.0 : 0.0);
}

static void run_case(fk_rng_t* r, unsigned layers, unsigned h, unsigned heads, unsigned inter, int dt, int tanh_form, size_t batch, size_t seq, int pooling, int normalize, int use_mask, int use_types, tk_team_t* team, const char* why)
{
    bm_t m;
    tk_bert_t* bert = NULL;
    uint32_t *ids = (uint32_t*)amal(batch * seq, 4), *ty = (uint32_t*)amal(batch * seq, 4);
    uint8_t* mask = (uint8_t*)amal(batch, seq);
    float *out = (float*)amal(batch * h, 4), *out2 = (float*)amal(batch * h, 4);
    double* ref = (double*)amal(batch * h, 8);
    size_t i, s, vocab = 40;
    int rc;
    build(&m, r, layers, h, heads, inter, (unsigned)vocab, 64, 2, dt, tanh_form);
    for (i = 0; i < batch * seq; i++) {
        ids[i] = fk_below(r, (uint32_t)vocab);
        ty[i] = fk_below(r, 2);
    }
    for (s = 0; s < batch; s++) {
        size_t len = 1 + fk_below(r, (uint32_t)seq);
        for (i = 0; i < seq; i++)
            mask[s * seq + i] = use_mask == 1 ? (i < len) : use_mask == 2 ? (uint8_t)fk_chance(r, 60) : use_mask == 3 ? 0 : 1;
    }
    rc = tk_bert_new(&m.w, &bert);
    FK_CHECK(rc == TK_OK && bert, "%s: tk_bert_new rc %d", why, rc);
    if (rc == TK_OK) {
        tk_opts_t o;
        tk_runner_t run;
        memset(&o, 0, sizeof o);
        rc = tk_bert_embed(bert, &o, ids, use_types ? ty : NULL, use_mask ? mask : NULL, batch, seq, pooling, normalize, out);
        FK_CHECK(rc == TK_OK, "%s: embed rc %d", why, rc);
        reference(&m, ids, use_types ? ty : NULL, use_mask ? mask : NULL, batch, seq, pooling, normalize, ref);
        for (s = 0; s < batch && rc == TK_OK; s++) {
            double cs = cosine(out + s * h, ref + s * h, h), md = 0;
            for (i = 0; i < h; i++)
                md = fmax(md, fabs((double)out[s * h + i] - ref[s * h + i]));
            if (dt == TK_Q8_0 || dt == TK_Q4_0) {
                FK_CHECK(cs >= (dt == TK_Q8_0 ? 0.995 : 0.95), "%s: seq %zu cosine %.5f vs fp64 (quantized weights)", why, s, cs);
            } else {
                FK_CHECK(md <= 2e-5 * (normalize ? 1.0 : 5.0) && cs >= 0.9999999, "%s: seq %zu max diff %.3g cosine %.8f", why, s, md, cs);
            }
        }
        if (team) {
            run = tk_team_runner(team);
            o.runner = &run;
            o.nthreads = 3;
            rc = tk_bert_embed(bert, &o, ids, use_types ? ty : NULL, use_mask ? mask : NULL, batch, seq, pooling, normalize, out2);
            FK_CHECK(rc == TK_OK && memcmp(out, out2, batch * h * 4) == 0, "%s: threaded result is not bit-identical (rc %d)", why, rc);
        }
        tk_bert_free(bert);
    }
    destroy(&m);
    free(ids);
    free(ty);
    free(mask);
    free(out);
    free(out2);
    free(ref);
}

static void test_values(void)
{
    fk_rng_t r = fk_stream("values");
    tk_team_t* team = tk_team_new(3);
    int dts[5] = { TK_F32, TK_F16, TK_BF16, TK_Q8_0, TK_Q4_0 }, d, mode;
    for (d = 0; d < 5; d++)
        for (mode = 0; mode < 4; mode++) {
            run_case(&r, 2, 32, 4, 64, dts[d], mode & 1, 1 + (size_t)fk_below(&r, 4), 1 + (size_t)fk_below(&r, 12), (mode >> 1) & 1, mode != 1, 1 + (int)(mode % 3), mode & 1, team, "small");
        }
    run_case(&r, 3, 24, 3, 40, TK_F32, 0, 5, 17, 0, 1, 2, 1, team, "odd dims, arbitrary masks");
    run_case(&r, 1, 64, 4, 128, TK_F32, 1, 3, 40, 1, 0, 1, 0, team, "cls pooling, unnormalised");
    run_case(&r, 2, 32, 2, 48, TK_F32, 0, 4, 9, 0, 1, 3, 0, team, "everything masked");
    run_case(&r, 1, 32, 4, 64, TK_F32, 0, 70, 16, 0, 1, 1, 1, team, "two chunks (1120 tokens)");
    run_case(&r, 2, 32, 4, 64, TK_F32, 0, 1, 64, 0, 1, 0, 0, team, "max_pos sequence");
    run_case(&r, 2, 16, 1, 32, TK_F32, 0, 2, 5, 0, 1, 1, 0, team, "one head");
    tk_team_free(team);
}

static void test_everything_masked(void)
{
    fk_rng_t r = fk_stream("masked");
    bm_t m;
    tk_bert_t* bert = NULL;
    uint32_t ids[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    uint8_t zero[8] = { 0 };
    float out[64];
    size_t i;
    build(&m, &r, 1, 32, 4, 64, 40, 64, 2, TK_F32, 0);
    FK_CHECK(tk_bert_new(&m.w, &bert) == TK_OK, "new");
    FK_CHECK(tk_bert_embed(bert, NULL, ids, NULL, zero, 2, 4, 0, 1, out) == TK_OK, "all masked, mean");
    for (i = 0; i < 64; i++)
        FK_CHECK(out[i] == 0.0f, "an all-masked mean pool is zeros (%g)", out[i]);
    FK_CHECK(tk_bert_embed(bert, NULL, ids, NULL, zero, 2, 4, 1, 1, out) == TK_OK, "all masked, cls");
    {
        double nn = 0;
        for (i = 0; i < 32; i++)
            nn += (double)out[i] * (double)out[i];
        FK_CHECK(fabs(nn - 1.0) < 1e-4, "cls pooling ignores the mask and normalises (norm^2 %g)", nn);
    }
    tk_bert_free(bert);
    destroy(&m);
}

static int hook_count, hook_fail;
static void* (*real_alloc)(size_t, size_t);

static void* counting_alloc(size_t a, size_t n)
{
    hook_count++;
    if (hook_fail && hook_count == hook_fail)
        return NULL;
    return real_alloc(a, n);
}

static void test_alloc(void)
{
    fk_rng_t r = fk_stream("alloc");
    bm_t m;
    tk_bert_t* bert = NULL;
    uint32_t ids[64];
    float out[8 * 32], out2[8 * 32];
    size_t i, total;
    int rc;
    build(&m, &r, 2, 32, 4, 64, 40, 64, 2, TK_F32, 0);
    for (i = 0; i < 64; i++)
        ids[i] = fk_below(&r, 40);
    FK_CHECK(tk_bert_new(&m.w, &bert) == TK_OK, "new");
    rc = tk_bert_embed(bert, NULL, ids, NULL, NULL, 8, 8, 0, 1, out);
    FK_CHECK(rc == TK_OK, "warmup embed");
    real_alloc = tk_alloc_hook;
    tk_alloc_hook = counting_alloc;
    hook_count = 0;
    hook_fail = 0;
    rc = tk_bert_embed(bert, NULL, ids, NULL, NULL, 8, 8, 0, 1, out2);
    FK_CHECK(rc == TK_OK && hook_count == 0, "a warm call with the same shape allocates nothing (%d allocations)", hook_count);
    rc = tk_bert_embed(bert, NULL, ids, NULL, NULL, 3, 5, 0, 1, out2);
    FK_CHECK(rc == TK_OK && hook_count == 0, "a warm call with a smaller shape allocates nothing (%d)", hook_count);
    FK_CHECK(memcmp(out, out2, 0) == 0 && tk_bert_work_bytes(bert) > 0, "work bytes reported");
    tk_alloc_hook = real_alloc;
    tk_bert_free(bert);
    bert = NULL;
    tk_alloc_hook = counting_alloc;
    hook_count = 0;
    hook_fail = 0;
    FK_CHECK(tk_bert_new(&m.w, &bert) == TK_OK, "new, counted");
    rc = tk_bert_embed(bert, NULL, ids, NULL, NULL, 8, 8, 0, 1, out);
    total = (size_t)hook_count;
    tk_alloc_hook = real_alloc;
    tk_bert_free(bert);
    FK_CHECK(rc == TK_OK && total >= 3, "cold new + embed allocate (%zu)", total);
    for (i = 1; i <= total; i++) {
        tk_bert_t* b2 = NULL;
        tk_alloc_hook = counting_alloc;
        hook_count = 0;
        hook_fail = (int)i;
        rc = tk_bert_new(&m.w, &b2);
        if (rc == TK_OK)
            rc = tk_bert_embed(b2, NULL, ids, NULL, NULL, 8, 8, 0, 1, out2);
        tk_alloc_hook = real_alloc;
        hook_fail = 0;
        FK_CHECK(rc == TK_ENOMEM, "allocation %zu of %zu refused gives TK_ENOMEM (rc %d)", i, total, rc);
        if (b2) {
            rc = tk_bert_embed(b2, NULL, ids, NULL, NULL, 8, 8, 0, 1, out2);
            FK_CHECK(rc == TK_OK && memcmp(out, out2, sizeof out) == 0, "the encoder recovers after a refused allocation (rc %d)", rc);
        }
        tk_bert_free(b2);
    }
    tk_alloc_hook = real_alloc;
    destroy(&m);
}

typedef struct {
    tk_bert_t* b;
    uint32_t* ids;
    atomic_int started, done, bad;
} busy_t;

static void* busy_thread(void* a)
{
    busy_t* t = (busy_t*)a;
    float out[16 * 32];
    int k;
    atomic_store(&t->started, 1);
    for (k = 0; k < 40; k++) {
        int rc;
        do {
            rc = tk_bert_embed(t->b, NULL, t->ids, NULL, NULL, 16, 32, 0, 1, out);
        } while (rc == TK_EBUSY);
        if (rc != TK_OK)
            atomic_store(&t->bad, rc);
    }
    atomic_store(&t->done, 1);
    return NULL;
}

static void test_errors(void)
{
    fk_rng_t r = fk_stream("errors");
    bm_t m;
    tk_bert_t* bert = NULL;
    uint32_t ids[16 * 32];
    uint32_t types[4] = { 0, 1, 2, 0 };
    float out[16 * 32];
    volatile int cancel = 1;
    tk_opts_t o;
    size_t i;
    pthread_t th;
    busy_t bt;
    int busy_seen = 0, rc;
    long ncalls = 0;
    tk_bert_weights_t bad;
    build(&m, &r, 2, 32, 4, 64, 40, 64, 2, TK_F32, 0);
    for (i = 0; i < 16 * 32; i++)
        ids[i] = fk_below(&r, 40);
    FK_CHECK(tk_bert_new(&m.w, &bert) == TK_OK, "new");
    FK_CHECK(tk_bert_embed(NULL, NULL, ids, NULL, NULL, 1, 4, 0, 0, out) == TK_EINVAL, "NULL encoder");
    FK_CHECK(tk_bert_embed(bert, NULL, ids, NULL, NULL, 1, 4, 0, 0, NULL) == TK_EINVAL, "NULL out");
    FK_CHECK(tk_bert_embed(bert, NULL, NULL, NULL, NULL, 1, 4, 0, 0, out) == TK_EINVAL, "NULL ids");
    FK_CHECK(tk_bert_embed(bert, NULL, ids, NULL, NULL, 0, 4, 0, 0, out) == TK_OK, "batch 0 is a no-op");
    FK_CHECK(tk_bert_embed(bert, NULL, ids, NULL, NULL, 1, 0, 0, 0, out) == TK_EINVAL, "seq 0");
    FK_CHECK(tk_bert_embed(bert, NULL, ids, NULL, NULL, 1, 65, 0, 0, out) == TK_EINVAL, "seq above max_pos");
    FK_CHECK(tk_bert_embed(bert, NULL, ids, NULL, NULL, 1, 64, 0, 0, out) == TK_OK, "seq == max_pos");
    FK_CHECK(tk_bert_embed(bert, NULL, ids, NULL, NULL, 1, 4, 2, 0, out) == TK_EINVAL, "bad pooling");
    FK_CHECK(tk_bert_embed(bert, NULL, ids, NULL, NULL, SIZE_MAX / 2, 4, 0, 0, out) == TK_EOVERFLOW, "batch * seq overflows");
    ids[3] = 40;
    FK_CHECK(tk_bert_embed(bert, NULL, ids, NULL, NULL, 1, 4, 0, 0, out) == TK_ERANGE, "id == vocab");
    ids[3] = 39;
    FK_CHECK(tk_bert_embed(bert, NULL, ids, NULL, NULL, 1, 4, 0, 0, out) == TK_OK, "id == vocab - 1");
    FK_CHECK(tk_bert_embed(bert, NULL, ids, types, NULL, 1, 4, 0, 0, out) == TK_ERANGE, "type id == type_vocab");
    memset(&o, 0, sizeof o);
    o.cancel = &cancel;
    FK_CHECK(tk_bert_embed(bert, &o, ids, NULL, NULL, 1, 4, 0, 0, out) == TK_ECANCEL, "cancel flag");
    o.cancel = NULL;
    FK_CHECK(tk_bert_embed(bert, &o, ids, NULL, NULL, 1, 4, 0, 0, out) == TK_OK, "the flag cleared, the encoder is usable again");
    bt.b = bert;
    bt.ids = ids;
    atomic_init(&bt.started, 0);
    atomic_init(&bt.done, 0);
    atomic_init(&bt.bad, 0);
    FK_CHECK(pthread_create(&th, NULL, busy_thread, &bt) == 0, "thread");
    while (!atomic_load(&bt.started)) { }
    while (!atomic_load(&bt.done)) {
        rc = tk_bert_embed(bert, NULL, ids, NULL, NULL, 1, 4, 0, 0, out);
        ncalls++;
        if (rc == TK_EBUSY)
            busy_seen++;
        else
            FK_CHECK(rc == TK_OK, "a concurrent call is EBUSY or OK, got %d", rc);
    }
    pthread_join(th, NULL);
    FK_CHECK(atomic_load(&bt.bad) == 0, "the background call failed with %d", atomic_load(&bt.bad));
    FK_CHECK(busy_seen > 0, "a second caller sees TK_EBUSY while one call runs (%d of %ld calls)", busy_seen, ncalls);
    FK_CHECK(tk_bert_embed(bert, NULL, ids, NULL, NULL, 1, 4, 0, 0, out) == TK_OK, "free again after the thread ends");
    tk_bert_free(bert);
    tk_bert_free(NULL);
    bad = m.w;
    bad.cfg.heads = 5;
    FK_CHECK(tk_bert_new(&bad, &bert) == TK_EINVAL && !bert, "hidden not divisible by heads");
    bad = m.w;
    bad.cfg.layers = 0;
    FK_CHECK(tk_bert_new(&bad, &bert) == TK_EINVAL, "0 layers");
    bad = m.w;
    bad.cfg.layers = TK_BERT_MAX_LAYERS + 1;
    FK_CHECK(tk_bert_new(&bad, &bert) == TK_EINVAL, "too many layers");
    bad = m.w;
    bad.cfg.hidden = 0;
    FK_CHECK(tk_bert_new(&bad, &bert) == TK_EINVAL, "0 hidden");
    bad = m.w;
    bad.cfg.hidden = TK_BERT_MAX_HIDDEN + 32;
    bad.cfg.heads = 1;
    FK_CHECK(tk_bert_new(&bad, &bert) == TK_EINVAL, "hidden above the limit");
    bad = m.w;
    bad.cfg.eps = NAN;
    FK_CHECK(tk_bert_new(&bad, &bert) == TK_EINVAL, "NaN eps");
    bad = m.w;
    bad.cfg.eps = -1.0f;
    FK_CHECK(tk_bert_new(&bad, &bert) == TK_EINVAL, "negative eps");
    bad = m.w;
    bad.word.dtype = TK_Q8_0;
    FK_CHECK(tk_bert_new(&bad, &bert) == TK_EINVAL, "quantized embedding table");
    bad = m.w;
    bad.emb_g = NULL;
    FK_CHECK(tk_bert_new(&bad, &bert) == TK_EINVAL, "NULL gamma");
    bad = m.w;
    bad.layer = NULL;
    FK_CHECK(tk_bert_new(&bad, &bert) == TK_EINVAL, "NULL layers");
    FK_CHECK(tk_bert_new(NULL, &bert) == TK_EINVAL && tk_bert_new(&m.w, NULL) == TK_EINVAL, "NULL args");
    {
        tk_bert_layer_t* ly = (tk_bert_layer_t*)amal(2, sizeof *ly);
        memcpy(ly, m.ly, 2 * sizeof *ly);
        ly[1].bq = NULL;
        bad = m.w;
        bad.layer = ly;
        FK_CHECK(tk_bert_new(&bad, &bert) == TK_EINVAL, "NULL bias in the second layer");
        ly[1] = m.ly[1];
        ly[0].up.dtype = TK_Q8_0;
        bad.cfg.hidden = 30;
        bad.cfg.heads = 3;
        FK_CHECK(tk_bert_new(&bad, &bert) == TK_EINVAL, "quantized weight with cols not a multiple of 32");
        ly[0] = m.ly[0];
        ly[0].down.dtype = (int)99;
        bad.cfg = m.w.cfg;
        FK_CHECK(tk_bert_new(&bad, &bert) == TK_EINVAL, "unknown weight dtype");
        free(ly);
    }
    destroy(&m);
}

typedef struct {
    pthread_t owner;
    long calls, off_thread, fire_at;
} bstop_t;

static int bstop(void* c)
{
    bstop_t* p = (bstop_t*)c;
    if (!pthread_equal(pthread_self(), p->owner))
        p->off_thread++;
    return ++p->calls == p->fire_at;
}

static void test_stop(void)
{
    enum { BATCH = 70, SEQ = 16, H = 32 };
    fk_rng_t r = fk_stream("stop");
    bm_t m;
    tk_bert_t* bert = NULL;
    tk_team_t* team = tk_team_new(4);
    tk_runner_t run;
    uint32_t ids[BATCH * SEQ];
    float *base = (float*)amal(BATCH * H, 4), *out = (float*)amal(BATCH * H, 4);
    bstop_t p;
    tk_opts_t o;
    size_t i, work;
    long k, total;
    int t;
    build(&m, &r, 2, H, 4, 64, 40, 64, 2, TK_F32, 0);
    for (i = 0; i < BATCH * SEQ; i++)
        ids[i] = fk_below(&r, 40);
    FK_CHECK(team != NULL && tk_bert_new(&m.w, &bert) == TK_OK, "new");
    run = tk_team_runner(team);
    p.owner = pthread_self();
    p.off_thread = 0;
    for (t = 0; t < 2; t++) {
        memset(&o, 0, sizeof o);
        o.stop = bstop;
        o.stop_ctx = &p;
        if (t) {
            o.runner = &run;
            o.nthreads = 4;
        }
        p.calls = 0;
        p.fire_at = 0;
        FK_CHECK(tk_bert_embed(bert, &o, ids, NULL, NULL, BATCH, SEQ, 0, 1, base) == TK_OK, "t%d: probe never fires", t);
        total = p.calls;
        work = tk_bert_work_bytes(bert);
        FK_CHECK(total >= 4, "t%d: two chunks of two layers poll at least 4 times (%ld)", t, total);
        for (k = 1; k <= (t ? 1 : total); k++) {
            p.calls = 0;
            p.fire_at = k;
            FK_CHECK(tk_bert_embed(bert, &o, ids, NULL, NULL, BATCH, SEQ, 0, 1, out) == TK_ECANCEL, "t%d: one-shot stop at poll %ld of %ld", t, k, total);
        }
        p.calls = 0;
        p.fire_at = 0;
        memset(out, 0, BATCH * H * 4);
        FK_CHECK(tk_bert_embed(bert, &o, ids, NULL, NULL, BATCH, SEQ, 0, 1, out) == TK_OK && memcmp(out, base, BATCH * H * 4) == 0, "t%d: same result after stopped calls", t);
        FK_CHECK(tk_bert_work_bytes(bert) == work, "t%d: work memory unchanged by stopped calls", t);
    }
    FK_CHECK(p.off_thread == 0, "stop polled off the calling thread %ld times", p.off_thread);
    tk_bert_free(bert);
    tk_team_free(team);
    free(base);
    free(out);
    destroy(&m);
}

static void add_head(bm_t* m, fk_rng_t* r, unsigned labels, int dt)
{
    unsigned h = m->w.cfg.hidden;
    m->hp = mk_mat(r, h, h, dt);
    m->hc = mk_mat(r, labels, h, dt);
    m->hpb = rvec(r, h, -0.3, 0.3);
    m->hcb = rvec(r, labels, -0.6, 0.6);
    m->w.head.pooler.data = m->hp.store;
    m->w.head.pooler.dtype = m->hp.dtype;
    m->w.head.classifier.data = m->hc.store;
    m->w.head.classifier.dtype = m->hc.dtype;
    m->w.head.pooler_b = m->hpb;
    m->w.head.classifier_b = m->hcb;
    m->w.head.labels = labels;
}

static void ref_score(const bm_t* m, const uint32_t* ids, const uint32_t* types, const uint8_t* mask, size_t batch, size_t seq, int sigmoid, double* out)
{
    size_t h = m->w.cfg.hidden, n = m->w.head.labels, b, i;
    double* first = (double*)amal(batch * h, 8);
    double* pooled = (double*)amal(batch * h, 8);
    reference(m, ids, types, mask, batch, seq, 1, 0, first);
    ref_lin(first, batch, h, m->hp.f, h, m->hpb, pooled);
    for (i = 0; i < batch * h; i++)
        pooled[i] = tanh(pooled[i]);
    ref_lin(pooled, batch, h, m->hc.f, n, m->hcb, out);
    if (sigmoid)
        for (b = 0; b < batch * n; b++)
            out[b] = 1.0 / (1.0 + exp(-out[b]));
    free(first);
    free(pooled);
}

static void score_case(fk_rng_t* r, unsigned layers, unsigned h, unsigned heads, unsigned labels, int dt, int head_dt, size_t batch, size_t seq, int sigmoid, int use_mask, tk_team_t* team, const char* why)
{
    bm_t m;
    tk_bert_t* bert = NULL;
    uint32_t *ids = (uint32_t*)amal(batch * seq, 4), *ty = (uint32_t*)amal(batch * seq, 4);
    uint8_t* mask = (uint8_t*)amal(batch, seq);
    float *out = (float*)amal(batch * labels + 1, 4), *out2 = (float*)amal(batch * labels, 4), *emb = (float*)amal(batch * h, 4);
    double *ref = (double*)amal(batch * labels, 8), *eref = (double*)amal(batch * h, 8), tol = dt == TK_Q8_0 ? 0.08 : 5e-5, md = 0;
    size_t i, s, vocab = 40;
    int rc;
    build(&m, r, layers, h, heads, 2 * h, (unsigned)vocab, 64, 2, dt, 0);
    add_head(&m, r, labels, head_dt);
    for (i = 0; i < batch * seq; i++) {
        ids[i] = fk_below(r, (uint32_t)vocab);
        ty[i] = fk_below(r, 2);
    }
    for (s = 0; s < batch; s++)
        for (i = 0; i < seq; i++)
            mask[s * seq + i] = use_mask == 1 ? (i < 1 + s % seq) : use_mask == 2 ? (i != 0 && fk_chance(r, 70)) : 1;
    rc = tk_bert_new(&m.w, &bert);
    FK_CHECK(rc == TK_OK && bert, "%s: tk_bert_new rc %d", why, rc);
    if (rc == TK_OK) {
        tk_opts_t o;
        tk_runner_t run;
        memset(&o, 0, sizeof o);
        out[batch * labels] = 1234.5f;
        rc = tk_bert_score(bert, &o, ids, ty, use_mask ? mask : NULL, batch, seq, sigmoid, out);
        FK_CHECK(rc == TK_OK, "%s: score rc %d", why, rc);
        FK_CHECK(out[batch * labels] == 1234.5f, "%s: wrote past batch x labels", why);
        ref_score(&m, ids, ty, use_mask ? mask : NULL, batch, seq, sigmoid, ref);
        for (i = 0; i < batch * labels; i++) {
            double df = fabs((double)out[i] - ref[i]);
            if (!(df <= md))
                md = df;
        }
        FK_CHECK(md <= tol, "%s: max difference %.3g vs the fp64 reference", why, md);
        if (team) {
            run = tk_team_runner(team);
            o.runner = &run;
            o.nthreads = 3;
            rc = tk_bert_score(bert, &o, ids, ty, use_mask ? mask : NULL, batch, seq, sigmoid, out2);
            FK_CHECK(rc == TK_OK && memcmp(out, out2, batch * labels * 4) == 0, "%s: threaded score is not bit-identical (rc %d)", why, rc);
        }
        if (dt == TK_F32) {
            double emd = 0;
            rc = tk_bert_embed(bert, NULL, ids, ty, use_mask ? mask : NULL, batch, seq, 0, 1, emb);
            reference(&m, ids, ty, use_mask ? mask : NULL, batch, seq, 0, 1, eref);
            for (i = 0; i < batch * h; i++) {
                double df = fabs((double)emb[i] - eref[i]);
                if (!(df <= emd))
                    emd = df;
            }
            FK_CHECK(rc == TK_OK && emd <= 2e-5, "%s: embed on a classifier after score (rc %d, diff %.3g)", why, rc, emd);
        }
        tk_bert_free(bert);
    }
    destroy(&m);
    free(ids);
    free(ty);
    free(mask);
    free(out);
    free(out2);
    free(emb);
    free(ref);
    free(eref);
}

static void test_score_values(void)
{
    fk_rng_t r = fk_stream("score");
    tk_team_t* team = tk_team_new(3);
    int dts[3] = { TK_F32, TK_F16, TK_BF16 }, d, it;
    for (d = 0; d < 3; d++) {
        score_case(&r, 2, 32, 4, 1, dts[d], TK_F32, 3, 9, 0, 0, team, "one label");
        score_case(&r, 2, 32, 4, 5, TK_F32, dts[d], 4, 7, 1, 1, team, "half-precision head, sigmoid, padded");
    }
    score_case(&r, 1, 32, 4, 3, TK_F32, TK_F32, 5, 11, 0, 1, team, "one layer");
    score_case(&r, 3, 24, 3, 7, TK_F32, TK_F32, 6, 17, 0, 2, team, "odd dims, first key masked");
    score_case(&r, 2, 32, 4, 3, TK_F32, TK_F32, 70, 16, 0, 0, team, "two chunks, labels != hidden");
    score_case(&r, 2, 16, 1, 2, TK_F32, TK_F32, 9, 1, 0, 0, team, "seq 1");
    score_case(&r, 2, 32, 4, 2, TK_F32, TK_F32, 1, 64, 0, 0, team, "max_pos sequence");
    score_case(&r, 1, 32, 4, TK_BERT_MAX_LABELS, TK_F32, TK_F32, 3, 4, 0, 0, team, "4096 labels");
    score_case(&r, 1, 384, 12, 1, TK_F32, TK_F32, 4, 12, 0, 1, team, "MiniLM width");
    score_case(&r, 2, 32, 4, 2, TK_Q8_0, TK_F32, 4, 9, 0, 0, team, "q8_0 encoder, f32 head");
    for (it = 0; it < (int)fk_iters(12); it++) {
        unsigned heads = 1 + fk_below(&r, 4), h = heads * (1 + fk_below(&r, 12));
        score_case(&r, 1 + fk_below(&r, 3), h, heads, 1 + fk_below(&r, 9), TK_F32, TK_F32, 1 + fk_below(&r, 6), 1 + fk_below(&r, 14), (int)fk_below(&r, 2), (int)fk_below(&r, 3), it & 1 ? team : NULL, "random");
    }
    tk_team_free(team);
}

static void test_score_errors_alloc_stop(void)
{
    enum { BATCH = 70, SEQ = 16, H = 32, L = 3 };
    fk_rng_t r = fk_stream("score-err");
    bm_t m;
    tk_bert_t* bert = NULL;
    tk_bert_weights_t bad;
    uint32_t ids[BATCH * SEQ];
    float *base = (float*)amal(BATCH * L, 4), *out = (float*)amal(BATCH * H, 4);
    bstop_t p;
    tk_opts_t o;
    size_t i, work, total;
    long k, polls;
    int rc;
    build(&m, &r, 2, H, 4, 64, 40, 64, 2, TK_F32, 0);
    for (i = 0; i < BATCH * SEQ; i++)
        ids[i] = fk_below(&r, 40);
    FK_CHECK(tk_bert_new(&m.w, &bert) == TK_OK, "new without a head");
    FK_CHECK(tk_bert_score(bert, NULL, ids, NULL, NULL, 1, 4, 0, out) == TK_EINVAL, "score without a head");
    tk_bert_free(bert);
    bert = NULL;
    add_head(&m, &r, L, TK_F32);
    bad = m.w;
    bad.head.labels = TK_BERT_MAX_LABELS + 1;
    FK_CHECK(tk_bert_new(&bad, &bert) == TK_EINVAL && !bert, "labels above the limit");
    bad = m.w;
    bad.head.pooler.data = NULL;
    FK_CHECK(tk_bert_new(&bad, &bert) == TK_EINVAL, "NULL pooler");
    bad = m.w;
    bad.head.classifier.data = NULL;
    FK_CHECK(tk_bert_new(&bad, &bert) == TK_EINVAL, "NULL classifier");
    bad = m.w;
    bad.head.pooler_b = NULL;
    FK_CHECK(tk_bert_new(&bad, &bert) == TK_EINVAL, "NULL pooler bias");
    bad = m.w;
    bad.head.classifier_b = NULL;
    FK_CHECK(tk_bert_new(&bad, &bert) == TK_EINVAL, "NULL classifier bias");
    bad = m.w;
    bad.head.pooler.dtype = TK_Q8_0;
    FK_CHECK(tk_bert_new(&bad, &bert) == TK_EINVAL, "quantized pooler");
    bad = m.w;
    bad.head.classifier.dtype = TK_Q4_0;
    FK_CHECK(tk_bert_new(&bad, &bert) == TK_EINVAL, "quantized classifier");
    FK_CHECK(tk_bert_new(&m.w, &bert) == TK_OK, "new with a head");
    FK_CHECK(tk_bert_score(NULL, NULL, ids, NULL, NULL, 1, 4, 0, out) == TK_EINVAL, "NULL encoder");
    FK_CHECK(tk_bert_score(bert, NULL, ids, NULL, NULL, 1, 4, 0, NULL) == TK_EINVAL, "NULL out");
    FK_CHECK(tk_bert_score(bert, NULL, NULL, NULL, NULL, 1, 4, 0, out) == TK_EINVAL, "NULL ids");
    FK_CHECK(tk_bert_score(bert, NULL, ids, NULL, NULL, 1, 4, 2, out) == TK_EINVAL && tk_bert_score(bert, NULL, ids, NULL, NULL, 1, 4, -1, out) == TK_EINVAL, "unknown activation");
    FK_CHECK(tk_bert_embed(bert, NULL, ids, NULL, NULL, 1, 4, -1, 0, out) == TK_EINVAL, "embed cannot reach the head");
    FK_CHECK(tk_bert_score(bert, NULL, ids, NULL, NULL, 0, 4, 0, out) == TK_OK, "batch 0");
    FK_CHECK(tk_bert_score(bert, NULL, ids, NULL, NULL, 1, 0, 0, out) == TK_EINVAL, "seq 0");
    FK_CHECK(tk_bert_score(bert, NULL, ids, NULL, NULL, 1, 65, 0, out) == TK_EINVAL, "seq above max_pos");
    ids[2] = 40;
    FK_CHECK(tk_bert_score(bert, NULL, ids, NULL, NULL, 1, 4, 0, out) == TK_ERANGE, "id == vocab");
    ids[2] = 1;
    rc = tk_bert_score(bert, NULL, ids, NULL, NULL, BATCH, SEQ, 0, base);
    FK_CHECK(rc == TK_OK, "warm-up score");
    work = tk_bert_work_bytes(bert);
    real_alloc = tk_alloc_hook;
    tk_alloc_hook = counting_alloc;
    hook_count = 0;
    hook_fail = 0;
    rc = tk_bert_score(bert, NULL, ids, NULL, NULL, BATCH, SEQ, 0, out);
    FK_CHECK(rc == TK_OK && hook_count == 0 && memcmp(out, base, BATCH * L * 4) == 0, "a warm score allocates nothing and repeats (%d allocations)", hook_count);
    tk_alloc_hook = real_alloc;
    memset(&o, 0, sizeof o);
    o.stop = bstop;
    o.stop_ctx = &p;
    p.owner = pthread_self();
    p.off_thread = 0;
    p.calls = 0;
    p.fire_at = 0;
    FK_CHECK(tk_bert_score(bert, &o, ids, NULL, NULL, BATCH, SEQ, 0, out) == TK_OK, "probe never fires");
    polls = p.calls;
    FK_CHECK(polls >= 8, "two chunks of two layers and a head poll (%ld)", polls);
    for (k = 1; k <= polls; k++) {
        p.calls = 0;
        p.fire_at = k;
        FK_CHECK(tk_bert_score(bert, &o, ids, NULL, NULL, BATCH, SEQ, 0, out) == TK_ECANCEL, "one-shot stop at poll %ld of %ld", k, polls);
    }
    p.fire_at = 0;
    memset(out, 0, BATCH * L * 4);
    FK_CHECK(tk_bert_score(bert, &o, ids, NULL, NULL, BATCH, SEQ, 0, out) == TK_OK && memcmp(out, base, BATCH * L * 4) == 0 && tk_bert_work_bytes(bert) == work, "same result and work memory after stopped calls");
    tk_bert_free(bert);
    bert = NULL;
    tk_alloc_hook = counting_alloc;
    hook_count = 0;
    FK_CHECK(tk_bert_new(&m.w, &bert) == TK_OK && tk_bert_score(bert, NULL, ids, NULL, NULL, BATCH, SEQ, 0, out) == TK_OK, "cold, counted");
    total = (size_t)hook_count;
    tk_alloc_hook = real_alloc;
    tk_bert_free(bert);
    for (i = 1; i <= total; i++) {
        tk_bert_t* b2 = NULL;
        tk_alloc_hook = counting_alloc;
        hook_count = 0;
        hook_fail = (int)i;
        rc = tk_bert_new(&m.w, &b2);
        if (rc == TK_OK)
            rc = tk_bert_score(b2, NULL, ids, NULL, NULL, BATCH, SEQ, 0, out);
        tk_alloc_hook = real_alloc;
        hook_fail = 0;
        FK_CHECK(rc == TK_ENOMEM, "allocation %zu of %zu refused gives TK_ENOMEM (rc %d)", i, total, rc);
        if (b2) {
            rc = tk_bert_score(b2, NULL, ids, NULL, NULL, BATCH, SEQ, 0, out);
            FK_CHECK(rc == TK_OK && memcmp(out, base, BATCH * L * 4) == 0, "the classifier recovers after a refused allocation (rc %d)", rc);
        }
        tk_bert_free(b2);
    }
    free(base);
    free(out);
    destroy(&m);
}

int main(void)
{
    fk_init("test_tensork_bert");
    printf("tier: %s\n", tk_kern_best()->name);
    test_values();
    test_everything_masked();
    test_alloc();
    test_errors();
    test_stop();
    test_score_values();
    test_score_errors_alloc_stop();
    return fk_done("test_tensork_bert");
}
