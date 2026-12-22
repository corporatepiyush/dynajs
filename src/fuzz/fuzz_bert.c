#include "core/dyn-tensork.h"
#include "bert_model.h"

#define FB_BATCH 1100

typedef struct {
    const uint8_t* p;
    size_t n, i;
    uint64_t s;
} fb_rd;

static unsigned fb_u8(fb_rd* r)
{
    unsigned v = r->n ? r->p[r->i % r->n] : 0;
    r->i++;
    return v;
}

static float fb_val(fb_rd* r, float scale)
{
    uint64_t z = (r->s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    z ^= z >> 31;
    return ((float)(z % 2001u) / 1000.0f - 1.0f) * scale;
}

static void fb_fill(fb_rd* r, float* p, size_t n, float scale, float base)
{
    size_t i;
    for (i = 0; i < n; i++)
        p[i] = base + fb_val(r, scale);
}

static tk_bert_mat_t fb_mat(float* w, size_t n, int dtype, uint16_t* half)
{
    tk_bert_mat_t m;
    size_t i;
    m.data = w;
    m.dtype = TK_F32;
    if (dtype == 0)
        return m;
    for (i = 0; i < n; i++) {
        half[i] = dtype == 1 ? tk_f32_to_f16(w[i]) : tk_f32_to_bf16(w[i]);
        w[i] = dtype == 1 ? tk_f16_to_f32(half[i]) : tk_bf16_to_f32(half[i]);
    }
    m.data = half;
    m.dtype = dtype == 1 ? TK_F16 : TK_BF16;
    return m;
}

static unsigned fb_reverse(void* ctx, unsigned nw, tk_task_fn fn, void* arg)
{
    unsigned i;
    (void)ctx;
    for (i = 0; i < nw; i++)
        fn(arg, nw - 1 - i, nw);
    return nw;
}

typedef struct {
    unsigned left;
    int fired;
} fb_stop_t;

static int fb_stop(void* p)
{
    fb_stop_t* s = (fb_stop_t*)p;
    if (s->left == 0 || --s->left)
        return 0;
    s->fired = 1;
    return 1;
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    static bm_model m;
    static uint16_t hq[BM_LAYERS][BM_H * BM_H], hk[BM_LAYERS][BM_H * BM_H], hv[BM_LAYERS][BM_H * BM_H], ho[BM_LAYERS][BM_H * BM_H];
    static uint16_t hup[BM_LAYERS][BM_I * BM_H], hdown[BM_LAYERS][BM_H * BM_I], hp[BM_H * BM_H], hc[BM_LABELS * BM_H];
    static uint32_t ids[FB_BATCH * BM_POS], types[FB_BATCH * BM_POS];
    static uint8_t mask[FB_BATCH * BM_POS];
    static float out[FB_BATCH * BM_LABELS + 1], again[FB_BATCH * BM_LABELS + 1];
    static double ref[BM_LABELS];
    tk_bert_weights_t w;
    tk_bert_layer_t layers[BM_LAYERS];
    tk_bert_t* b = NULL;
    tk_opts_t o;
    tk_runner_t run;
    fb_stop_t st;
    fb_rd r;
    unsigned flags, dts, heads, dh, l, big;
    size_t batch, seq, total, i, s, labels;
    float scale;
    int rc, sigmoid, use_types, use_mask;
    if (size < 12 || size > 4096)
        return 0;
    r.p = data;
    r.n = size;
    r.i = 0;
    memset(&m, 0, sizeof m);
    m.layers = 1 + fb_u8(&r) % BM_LAYERS;
    heads = 1 + fb_u8(&r) % 4;
    dh = 1 + fb_u8(&r) % 8;
    m.heads = heads;
    m.h = heads * dh;
    m.inter = 1 + fb_u8(&r) % BM_I;
    m.vocab = 2 + fb_u8(&r) % (BM_VOCAB - 1);
    seq = 1 + fb_u8(&r) % BM_POS;
    m.max_pos = (unsigned)(seq + fb_u8(&r) % (BM_POS + 1 - seq));
    i = fb_u8(&r);
    m.labels = i == 255 ? BM_LABELS : 1 + (unsigned)i % 8;
    batch = 1 + fb_u8(&r) % 6;
    flags = fb_u8(&r);
    dts = fb_u8(&r);
    r.s = fb_u8(&r) | (uint64_t)fb_u8(&r) << 8 | (uint64_t)fb_u8(&r) << 16;
    scale = 0.1f + (float)(fb_u8(&r) % 16) / 16.0f;
    sigmoid = flags & 1;
    m.tanh_gelu = (flags >> 1) & 1;
    use_types = (flags >> 2) & 1;
    use_mask = (flags >> 3) & 1;
    big = (flags >> 7) & (dts >> 7) & 1;
    if (big && m.h <= 8 && m.layers == 1 && m.labels <= 8) {
        batch = TK_BERT_CHUNK_TOKENS / seq + 1 + batch;
        if (batch > FB_BATCH)
            batch = FB_BATCH;
    }
    m.eps = 1e-12;
    labels = m.labels;
    total = batch * seq;
    fb_fill(&r, m.word, (size_t)m.vocab * m.h, scale, 0);
    fb_fill(&r, m.pos, (size_t)m.max_pos * m.h, scale, 0);
    fb_fill(&r, m.type, 2 * (size_t)m.h, scale, 0);
    fb_fill(&r, m.eg, m.h, 0.2f, 1);
    fb_fill(&r, m.eb, m.h, 0.1f, 0);
    memset(&w, 0, sizeof w);
    memset(layers, 0, sizeof layers);
    for (l = 0; l < m.layers; l++) {
        tk_bert_layer_t* y = &layers[l];
        size_t hh = (size_t)m.h * m.h, hi = (size_t)m.h * m.inter;
        int dt = (int)(dts % 3u);
        fb_fill(&r, m.q[l], hh, scale * 0.5f, 0);
        fb_fill(&r, m.k[l], hh, scale * 0.5f, 0);
        fb_fill(&r, m.v[l], hh, scale * 0.5f, 0);
        fb_fill(&r, m.o[l], hh, scale * 0.5f, 0);
        fb_fill(&r, m.up[l], hi, scale * 0.5f, 0);
        fb_fill(&r, m.down[l], hi, scale * 0.5f, 0);
        y->q = fb_mat(m.q[l], hh, dt, hq[l]);
        y->k = fb_mat(m.k[l], hh, dt, hk[l]);
        y->v = fb_mat(m.v[l], hh, dt, hv[l]);
        y->o = fb_mat(m.o[l], hh, dt, ho[l]);
        y->up = fb_mat(m.up[l], hi, dt, hup[l]);
        y->down = fb_mat(m.down[l], hi, dt, hdown[l]);
        fb_fill(&r, m.bq[l], m.h, 0.2f, 0);
        fb_fill(&r, m.bk[l], m.h, 0.2f, 0);
        fb_fill(&r, m.bv[l], m.h, 0.2f, 0);
        fb_fill(&r, m.bo[l], m.h, 0.2f, 0);
        fb_fill(&r, m.bup[l], m.inter, 0.2f, 0);
        fb_fill(&r, m.bdown[l], m.h, 0.2f, 0);
        fb_fill(&r, m.g1[l], m.h, 0.2f, 1);
        fb_fill(&r, m.b1[l], m.h, 0.1f, 0);
        fb_fill(&r, m.g2[l], m.h, 0.2f, 1);
        fb_fill(&r, m.b2[l], m.h, 0.1f, 0);
        y->bq = m.bq[l];
        y->bk = m.bk[l];
        y->bv = m.bv[l];
        y->bo = m.bo[l];
        y->bup = m.bup[l];
        y->bdown = m.bdown[l];
        y->ln1_g = m.g1[l];
        y->ln1_b = m.b1[l];
        y->ln2_g = m.g2[l];
        y->ln2_b = m.b2[l];
    }
    fb_fill(&r, m.pw, (size_t)m.h * m.h, scale * 0.5f, 0);
    fb_fill(&r, m.pb, m.h, 0.3f, 0);
    fb_fill(&r, m.cw, labels * m.h, scale * 0.5f, 0);
    fb_fill(&r, m.cb, labels, 0.6f, 0);
    w.cfg.layers = m.layers;
    w.cfg.hidden = m.h;
    w.cfg.heads = m.heads;
    w.cfg.inter = m.inter;
    w.cfg.vocab = m.vocab;
    w.cfg.max_pos = m.max_pos;
    w.cfg.type_vocab = 2;
    w.cfg.eps = 1e-12f;
    w.cfg.tanh_gelu = m.tanh_gelu;
    w.word.data = m.word;
    w.word.dtype = TK_F32;
    w.pos.data = m.pos;
    w.pos.dtype = TK_F32;
    w.type.data = m.type;
    w.type.dtype = TK_F32;
    w.emb_g = m.eg;
    w.emb_b = m.eb;
    w.layer = layers;
    w.head.pooler = fb_mat(m.pw, (size_t)m.h * m.h, (int)(dts / 3u % 3u), hp);
    w.head.classifier = fb_mat(m.cw, labels * m.h, (int)(dts / 9u % 3u), hc);
    w.head.pooler_b = m.pb;
    w.head.classifier_b = m.cb;
    w.head.labels = (unsigned)labels;
    for (i = 0; i < total; i++) {
        ids[i] = (fb_u8(&r) + (unsigned)(i / 7)) % m.vocab;
        types[i] = (fb_u8(&r) >> 3) & 1;
        mask[i] = (fb_u8(&r) & 7) != 0;
    }
    if (tk_bert_new(&w, &b) != TK_OK)
        abort();
    memset(&o, 0, sizeof o);
    out[batch * labels] = 4321.5f;
    if (flags & 16) {
        size_t at = (size_t)(dts * 131u) % total;
        float before = out[0] = -77.0f;
        uint32_t keep = ids[at];
        ids[at] = m.vocab;
        if (tk_bert_score(b, &o, ids, use_types ? types : NULL, use_mask ? mask : NULL, batch, seq, sigmoid, out) != TK_ERANGE || out[0] != before)
            abort();
        ids[at] = keep;
    }
    rc = tk_bert_score(b, &o, ids, use_types ? types : NULL, use_mask ? mask : NULL, batch, seq, sigmoid, out);
    if (rc != TK_OK || out[batch * labels] != 4321.5f)
        abort();
    for (s = 0; s < batch; s++) {
        if (s > 3 && s + 2 < batch && s % 197 != 0)
            continue;
        m.shaky = 0;
        bm_score(&m, ids + s * seq, use_types ? types + s * seq : NULL, use_mask ? mask + s * seq : NULL, seq, sigmoid, ref);
        if (m.shaky)
            continue;
        for (i = 0; i < labels; i++)
            if (!(fabs((double)out[s * labels + i] - ref[i]) <= 5e-4 * (1.0 + fabs(ref[i]))))
                abort();
    }
    if (flags & 32) {
        run.run = fb_reverse;
        run.ctx = NULL;
        run.max_workers = 1 + (dts & 3);
        o.runner = &run;
        o.nthreads = run.max_workers;
        if (tk_bert_score(b, &o, ids, use_types ? types : NULL, use_mask ? mask : NULL, batch, seq, sigmoid, again) != TK_OK || memcmp(again, out, batch * labels * sizeof(float)) != 0)
            abort();
    }
    if (flags & 64) {
        st.left = 1u + ((dts >> 2) & 31u);
        st.fired = 0;
        o.stop = fb_stop;
        o.stop_ctx = &st;
        rc = tk_bert_score(b, &o, ids, use_types ? types : NULL, use_mask ? mask : NULL, batch, seq, sigmoid, again);
        if (st.fired ? rc != TK_ECANCEL : rc != TK_OK || memcmp(again, out, batch * labels * sizeof(float)) != 0)
            abort();
    }
    tk_bert_free(b);
    return 0;
}
