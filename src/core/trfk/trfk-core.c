#include "../dyn-trfk.h"
#include "../dyn-harden.h"
#include "../tensork/tensork.h"
#include "../tensork/tensork-nn.h"
#include "../dyn-hash.h"
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    float* norm1;
    float* wq;
    float* wk;
    float* wv;
    float* wo;
    float* norm2;
    float* w1;
    float* w2;
    float* w3;
} TrfBlock;

typedef struct {
    float* p;
    size_t n;
    int is_2d;
    uint32_t rows;
    uint32_t cols;
    char name[48];
} ParamDesc;

struct trfk_model {
    _Atomic size_t refs;
    trfk_config_t cfg;
    uint32_t head_dim;
    uint32_t kv_dim;
    uint32_t n_blocks;
    uint32_t cache_depth;
    tk_arena_t weight_arena;
    tk_arena_t act_arena;
    const tk_kern_t* kern;
    const tk_ops_t* ops;

    float* tok_emb;
    float* norm_f;
    float* lm_head;
    float* step_emb;
    float* inject_gate;
    float* halt_w;
    float* halt_b;
    TrfBlock* blocks;
    int prelude_idx;
    int loop_idx;
    int coda_idx;

    ParamDesc* params;
    size_t nparams;
    size_t total_params;

    float* grads;
    float* opt_m;
    float* opt_v;
    uint64_t opt_step;
};

struct trfk_kv {
    uint32_t depth;
    uint32_t n_kv_heads;
    uint32_t max_seq;
    uint32_t head_dim;
    _Atomic uint32_t len;
    trfk_kv_mode_t mode;
    uint32_t window_size;
    float* k;
    float* v;
};

static uint64_t splitmix64(uint64_t* s)
{
    uint64_t z = (*s += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

static float rand_uniform(uint64_t* s)
{
    return (float)((splitmix64(s) >> 11) * (1.0 / 9007199254740992.0));
}

static void init_weights(float* p, size_t n, float scale, uint64_t* rng)
{
    for (size_t i = 0; i < n; i++)
        p[i] = (rand_uniform(rng) * 2.0f - 1.0f) * scale;
}

static void init_ones(float* p, size_t n)
{
    for (size_t i = 0; i < n; i++) p[i] = 1.0f;
}

static int add_param(trfk_model_t* m, const char* name, float** slot, size_t n,
                     int is_2d, uint32_t rows, uint32_t cols, size_t* pcap)
{
    if (n > SIZE_MAX / sizeof(float)) return TRFK_ERR_NOMEM;
    size_t bytes = n * sizeof(float);
    float* ptr = (float*)tk_arena_alloc(&m->weight_arena, bytes);
    if (!ptr) return TRFK_ERR_NOMEM;
    memset(ptr, 0, bytes);
    *slot = ptr;
    if (m->nparams >= *pcap) {
        size_t nc = (*pcap == 0u) ? 32u : (*pcap * 2u);
        if (nc > SIZE_MAX / sizeof(ParamDesc)) return TRFK_ERR_NOMEM;
        size_t pbytes = nc * sizeof(ParamDesc);
        ParamDesc* np = (ParamDesc*)realloc(m->params, pbytes);
        if (!np) return TRFK_ERR_NOMEM;
        m->params = np;
        *pcap = nc;
    }
    ParamDesc* d = &m->params[m->nparams++];
    d->p = ptr;
    d->n = n;
    d->is_2d = is_2d;
    d->rows = rows;
    d->cols = cols;
    snprintf(d->name, sizeof(d->name), "%s", name);
    if (DYN_CKD_ADD(&m->total_params, m->total_params, n)) return TRFK_ERR_NOMEM;
    return TRFK_OK;
}

static int validate_cfg(const trfk_config_t* cfg)
{
    if (!cfg) return TRFK_ERR_INVAL;
    if (cfg->vocab_size < 2u || cfg->vocab_size > TRFK_MAX_VOCAB) return TRFK_ERR_LIMIT;
    if (cfg->dim < 4u || cfg->dim > TRFK_MAX_DIM) return TRFK_ERR_LIMIT;
    if (cfg->hidden_dim < 4u || cfg->hidden_dim > TRFK_MAX_DIM * 8u) return TRFK_ERR_LIMIT;
    if (cfg->n_heads == 0u || cfg->dim % cfg->n_heads != 0u) return TRFK_ERR_INVAL;
    uint32_t nkv = cfg->n_kv_heads ? cfg->n_kv_heads : cfg->n_heads;
    if (nkv == 0u || cfg->n_heads % nkv != 0u) return TRFK_ERR_INVAL;
    if ((cfg->dim / cfg->n_heads) % 2u != 0u) return TRFK_ERR_INVAL;
    if (cfg->max_seq_len == 0u || cfg->max_seq_len > TRFK_MAX_SEQ) return TRFK_ERR_LIMIT;
    if (cfg->kv_mode != TRFK_KV_PER_STEP && cfg->kv_mode != TRFK_KV_SHARED && cfg->kv_mode != TRFK_KV_WINDOW)
        return TRFK_ERR_INVAL;
    if (cfg->input_inject != TRFK_INJECT_NONE && cfg->input_inject != TRFK_INJECT_ADD && cfg->input_inject != TRFK_INJECT_GATED)
        return TRFK_ERR_INVAL;
    if (cfg->halt_mode != TRFK_HALT_NONE && cfg->halt_mode != TRFK_HALT_CONVERGENCE && cfg->halt_mode != TRFK_HALT_ACT)
        return TRFK_ERR_INVAL;
    if (!isfinite(cfg->rope_theta) || cfg->rope_theta < 0.0f) return TRFK_ERR_INVAL;
    if (cfg->rope_theta > 0.0f && cfg->rope_theta < 1.0f) return TRFK_ERR_INVAL;
    if (!isfinite(cfg->norm_eps) || cfg->norm_eps < 0.0f) return TRFK_ERR_INVAL;
    if (!isfinite(cfg->halt_threshold) || cfg->halt_threshold < 0.0f) return TRFK_ERR_INVAL;
    if (!isfinite(cfg->ponder_weight) || cfg->ponder_weight < 0.0f) return TRFK_ERR_INVAL;
    if (cfg->window_size > cfg->max_seq_len) return TRFK_ERR_LIMIT;
    if (!cfg->looped && (cfg->n_layers == 0u || cfg->n_layers > TRFK_MAX_LAYERS)) return TRFK_ERR_LIMIT;
    if (cfg->looped) {
        uint32_t ds = cfg->default_steps ? cfg->default_steps : 4u;
        uint32_t ms = cfg->max_steps ? cfg->max_steps : ds;
        if (ds == 0u || ds > TRFK_MAX_STEPS || ms == 0u || ms > TRFK_MAX_STEPS || ds > ms)
            return TRFK_ERR_LIMIT;
    }
    return TRFK_OK;
}

static int ckd_est_add_mul(size_t* acc, size_t a, size_t b)
{
    size_t prod = 0;
    if (DYN_CKD_MUL(&prod, a, b) || DYN_CKD_ADD(acc, *acc, prod))
        return -1;
    return 0;
}

int trfk_model_create(const trfk_config_t* cfg, trfk_model_t** out)
{
    if (!out) return TRFK_ERR_INVAL;
    *out = NULL;
    int rc = validate_cfg(cfg);
    if (rc != TRFK_OK) return rc;

    trfk_model_t* m = (trfk_model_t*)calloc(1, sizeof(*m));
    if (!m) return TRFK_ERR_NOMEM;
    atomic_init(&m->refs, (size_t)1u);
    m->cfg = *cfg;
    if (m->cfg.n_kv_heads == 0u) m->cfg.n_kv_heads = m->cfg.n_heads;
    if (m->cfg.rope_theta <= 0.0f) m->cfg.rope_theta = 10000.0f;
    if (m->cfg.norm_eps <= 0.0f) m->cfg.norm_eps = 1e-5f;
    if (m->cfg.looped) {
        if (m->cfg.default_steps == 0u) m->cfg.default_steps = 4u;
        if (m->cfg.max_steps < m->cfg.default_steps) m->cfg.max_steps = m->cfg.default_steps;
        if (m->cfg.halt_threshold <= 0.0f)
            m->cfg.halt_threshold = (m->cfg.halt_mode == TRFK_HALT_ACT) ? 0.99f : 1e-3f;
    } else {
        m->cfg.default_steps = 1u;
        m->cfg.max_steps = 1u;
    }

    m->head_dim = m->cfg.dim / m->cfg.n_heads;
    m->kv_dim = m->cfg.n_kv_heads * m->head_dim;
    m->kern = tk_kern_best();
    m->ops = tk_ops_best();
    m->prelude_idx = -1;
    m->loop_idx = -1;
    m->coda_idx = -1;

    if (m->cfg.looped) {
        uint32_t nb = 0;
        if (m->cfg.has_prelude) m->prelude_idx = (int)(nb++);
        m->loop_idx = (int)(nb++);
        if (m->cfg.has_coda) m->coda_idx = (int)(nb++);
        m->n_blocks = nb;
        uint32_t extra = (uint32_t)(m->cfg.has_prelude ? 1 : 0) + (uint32_t)(m->cfg.has_coda ? 1 : 0);
        m->cache_depth = (m->cfg.kv_mode == TRFK_KV_SHARED) ? (1u + extra) : (m->cfg.max_steps + extra);
    } else {
        m->n_blocks = m->cfg.n_layers;
        m->cache_depth = m->cfg.n_layers;
    }

    size_t D = m->cfg.dim, H = m->cfg.hidden_dim, V = m->cfg.vocab_size, KV = m->kv_dim;
    size_t per_blk = D + D;
    size_t est_params = 0, w_bytes = 0, w_pad = 0;
    if (ckd_est_add_mul(&per_blk, D, D)
        || ckd_est_add_mul(&per_blk, KV, D)
        || ckd_est_add_mul(&per_blk, KV, D)
        || ckd_est_add_mul(&per_blk, D, D)
        || ckd_est_add_mul(&per_blk, H, D)
        || ckd_est_add_mul(&per_blk, D, H)
        || ckd_est_add_mul(&per_blk, H, D)
        || ckd_est_add_mul(&est_params, V, D)
        || DYN_CKD_ADD(&est_params, est_params, D)
        || (!m->cfg.tie_embeddings && ckd_est_add_mul(&est_params, V, D))
        || ckd_est_add_mul(&est_params, (size_t)m->n_blocks, per_blk)
        || (m->cfg.step_embed && ckd_est_add_mul(&est_params, (size_t)m->cfg.max_steps, D))
        || ((m->cfg.input_inject == TRFK_INJECT_GATED) && DYN_CKD_ADD(&est_params, est_params, D))
        || ((m->cfg.halt_mode == TRFK_HALT_ACT) && DYN_CKD_ADD(&est_params, est_params, D + 1u))
        || DYN_CKD_MUL(&w_bytes, est_params, sizeof(float))
        || DYN_CKD_MUL(&w_pad, (size_t)m->n_blocks * 12u + 16u, 64u)
        || DYN_CKD_ADD(&w_bytes, w_bytes, w_pad)) {
        trfk_model_free(m);
        return TRFK_ERR_NOMEM;
    }
    if (tk_arena_create(&m->weight_arena, w_bytes) != TK_OK) {
        trfk_model_free(m);
        return TRFK_ERR_NOMEM;
    }

    size_t max_t = m->cfg.max_seq_len;
    size_t per_tok = 0, act_floats = 0, act_bytes = 0;
    if (ckd_est_add_mul(&per_tok, D, 10u)
        || ckd_est_add_mul(&per_tok, H, 3u)
        || ckd_est_add_mul(&per_tok, KV, 4u)
        || ckd_est_add_mul(&act_floats, max_t, per_tok)
        || ckd_est_add_mul(&act_floats, V, 2u)
        || DYN_CKD_ADD(&act_floats, act_floats, 4096u)
        || DYN_CKD_MUL(&act_bytes, act_floats, sizeof(float))
        || DYN_CKD_ADD(&act_bytes, act_bytes, 65536u)) {
        trfk_model_free(m);
        return TRFK_ERR_NOMEM;
    }
    if (tk_arena_create(&m->act_arena, act_bytes) != TK_OK) {
        trfk_model_free(m);
        return TRFK_ERR_NOMEM;
    }

    m->blocks = (TrfBlock*)calloc(m->n_blocks, sizeof(TrfBlock));
    if (!m->blocks) { trfk_model_free(m); return TRFK_ERR_NOMEM; }

    size_t pcap = 0;
    uint64_t rng = m->cfg.seed ? m->cfg.seed : 0x5452464b32303236ull;
    float sc_d = 1.0f / sqrtf((float)D);
    float sc_h = 1.0f / sqrtf((float)H);

    if (add_param(m, "tok_emb", &m->tok_emb, V * D, 1, (uint32_t)V, (uint32_t)D, &pcap) != TRFK_OK) goto nomem;
    init_weights(m->tok_emb, V * D, sc_d, &rng);
    if (add_param(m, "norm_f", &m->norm_f, D, 0, 1, (uint32_t)D, &pcap) != TRFK_OK) goto nomem;
    init_ones(m->norm_f, D);
    if (m->cfg.tie_embeddings) {
        m->lm_head = m->tok_emb;
    } else {
        if (add_param(m, "lm_head", &m->lm_head, V * D, 1, (uint32_t)V, (uint32_t)D, &pcap) != TRFK_OK) goto nomem;
        init_weights(m->lm_head, V * D, sc_d, &rng);
    }
    if (m->cfg.looped && m->cfg.step_embed) {
        if (add_param(m, "step_emb", &m->step_emb, (size_t)m->cfg.max_steps * D, 1, m->cfg.max_steps, (uint32_t)D, &pcap) != TRFK_OK) goto nomem;
        init_weights(m->step_emb, (size_t)m->cfg.max_steps * D, sc_d * 0.25f, &rng);
    }
    if (m->cfg.looped && m->cfg.input_inject == TRFK_INJECT_GATED) {
        if (add_param(m, "inject_gate", &m->inject_gate, D, 0, 1, (uint32_t)D, &pcap) != TRFK_OK) goto nomem;
        for (size_t i = 0; i < D; i++) m->inject_gate[i] = 0.25f;
    }
    if (m->cfg.looped && m->cfg.halt_mode == TRFK_HALT_ACT) {
        if (add_param(m, "halt_w", &m->halt_w, D, 0, 1, (uint32_t)D, &pcap) != TRFK_OK) goto nomem;
        if (add_param(m, "halt_b", &m->halt_b, 1u, 0, 1, 1, &pcap) != TRFK_OK) goto nomem;
        init_weights(m->halt_w, D, sc_d, &rng);
        m->halt_b[0] = -1.0f;
    }

    for (uint32_t b = 0; b < m->n_blocks; b++) {
        char pfx[32];
        if (m->cfg.looped) {
            if ((int)b == m->prelude_idx) snprintf(pfx, sizeof(pfx), "prelude");
            else if ((int)b == m->loop_idx) snprintf(pfx, sizeof(pfx), "loop");
            else snprintf(pfx, sizeof(pfx), "coda");
        } else {
            snprintf(pfx, sizeof(pfx), "layers.%u", b);
        }
        char nm[48];
        TrfBlock* blk = &m->blocks[b];
        snprintf(nm, sizeof(nm), "%s.norm1", pfx);
        if (add_param(m, nm, &blk->norm1, D, 0, 1, (uint32_t)D, &pcap) != TRFK_OK) goto nomem;
        init_ones(blk->norm1, D);
        snprintf(nm, sizeof(nm), "%s.wq", pfx);
        if (add_param(m, nm, &blk->wq, D * D, 1, (uint32_t)D, (uint32_t)D, &pcap) != TRFK_OK) goto nomem;
        init_weights(blk->wq, D * D, sc_d, &rng);
        snprintf(nm, sizeof(nm), "%s.wk", pfx);
        if (add_param(m, nm, &blk->wk, KV * D, 1, (uint32_t)KV, (uint32_t)D, &pcap) != TRFK_OK) goto nomem;
        init_weights(blk->wk, KV * D, sc_d, &rng);
        snprintf(nm, sizeof(nm), "%s.wv", pfx);
        if (add_param(m, nm, &blk->wv, KV * D, 1, (uint32_t)KV, (uint32_t)D, &pcap) != TRFK_OK) goto nomem;
        init_weights(blk->wv, KV * D, sc_d, &rng);
        snprintf(nm, sizeof(nm), "%s.wo", pfx);
        if (add_param(m, nm, &blk->wo, D * D, 1, (uint32_t)D, (uint32_t)D, &pcap) != TRFK_OK) goto nomem;
        init_weights(blk->wo, D * D, sc_d, &rng);
        snprintf(nm, sizeof(nm), "%s.norm2", pfx);
        if (add_param(m, nm, &blk->norm2, D, 0, 1, (uint32_t)D, &pcap) != TRFK_OK) goto nomem;
        init_ones(blk->norm2, D);
        snprintf(nm, sizeof(nm), "%s.w1", pfx);
        if (add_param(m, nm, &blk->w1, H * D, 1, (uint32_t)H, (uint32_t)D, &pcap) != TRFK_OK) goto nomem;
        init_weights(blk->w1, H * D, sc_d, &rng);
        snprintf(nm, sizeof(nm), "%s.w3", pfx);
        if (add_param(m, nm, &blk->w3, H * D, 1, (uint32_t)H, (uint32_t)D, &pcap) != TRFK_OK) goto nomem;
        init_weights(blk->w3, H * D, sc_d, &rng);
        snprintf(nm, sizeof(nm), "%s.w2", pfx);
        if (add_param(m, nm, &blk->w2, D * H, 1, (uint32_t)D, (uint32_t)H, &pcap) != TRFK_OK) goto nomem;
        init_weights(blk->w2, D * H, sc_h, &rng);
    }

    *out = m;
    return TRFK_OK;
nomem:
    trfk_model_free(m);
    return TRFK_ERR_NOMEM;
}

void trfk_model_retain(trfk_model_t* m)
{
    if (m)
        atomic_fetch_add_explicit(&m->refs, (size_t)1u, memory_order_relaxed);
}

void trfk_model_release(trfk_model_t* m)
{
    if (!m) return;
    if (atomic_fetch_sub_explicit(&m->refs, (size_t)1u, memory_order_acq_rel) != 1u)
        return;
    free(m->grads);
    free(m->opt_m);
    free(m->opt_v);
    free(m->params);
    free(m->blocks);
    tk_arena_destroy(&m->act_arena);
    tk_arena_destroy(&m->weight_arena);
    free(m);
}

void trfk_model_free(trfk_model_t* m)
{
    trfk_model_release(m);
}

const trfk_config_t* trfk_model_config(const trfk_model_t* m) { return m ? &m->cfg : NULL; }
size_t trfk_model_param_count(const trfk_model_t* m) { return m ? m->total_params : 0u; }

int trfk_kv_create(const trfk_model_t* m, uint32_t max_seq_len, trfk_kv_t** out)
{
    if (!m || !out) return TRFK_ERR_INVAL;
    *out = NULL;
    uint32_t cap = max_seq_len ? max_seq_len : m->cfg.max_seq_len;
    if (cap == 0u || cap > m->cfg.max_seq_len) return TRFK_ERR_LIMIT;
    trfk_kv_t* kv = (trfk_kv_t*)calloc(1, sizeof(*kv));
    if (!kv) return TRFK_ERR_NOMEM;
    kv->depth = m->cache_depth;
    kv->n_kv_heads = m->cfg.n_kv_heads;
    kv->max_seq = cap;
    kv->head_dim = m->head_dim;
    kv->mode = m->cfg.kv_mode;
    kv->window_size = m->cfg.window_size ? m->cfg.window_size : cap;
    size_t elems = 0, bytes = 0;
    if (DYN_CKD_MUL(&elems, (size_t)kv->depth, (size_t)kv->n_kv_heads)
        || DYN_CKD_MUL(&elems, elems, (size_t)kv->max_seq)
        || DYN_CKD_MUL(&elems, elems, (size_t)kv->head_dim)
        || DYN_CKD_MUL(&bytes, elems, sizeof(float))) {
        free(kv);
        return TRFK_ERR_NOMEM;
    }
    kv->k = (float*)calloc(1u, bytes);
    kv->v = (float*)calloc(1u, bytes);
    if (!kv->k || !kv->v) { trfk_kv_free(kv); return TRFK_ERR_NOMEM; }
    *out = kv;
    return TRFK_OK;
}

void trfk_kv_free(trfk_kv_t* kv)
{
    if (!kv) return;
    free(kv->k);
    free(kv->v);
    free(kv);
}

uint32_t trfk_kv_length(const trfk_kv_t* kv) { return kv ? atomic_load_explicit(&kv->len, memory_order_acquire) : 0u; }
uint32_t trfk_kv_max_seq(const trfk_kv_t* kv) { return kv ? kv->max_seq : 0u; }

int trfk_kv_truncate(trfk_kv_t* kv, uint32_t new_len)
{
    if (!kv || new_len > atomic_load_explicit(&kv->len, memory_order_acquire)) return TRFK_ERR_INVAL;
    atomic_store_explicit(&kv->len, new_len, memory_order_release);
    return TRFK_OK;
}

void trfk_kv_reset(trfk_kv_t* kv)
{
    if (kv) atomic_store_explicit(&kv->len, 0u, memory_order_release);
}

static void apply_rope_row(float* vec, uint32_t n_heads, uint32_t hd, uint32_t pos, float theta)
{
    uint32_t half = hd / 2u;
    for (uint32_t i = 0; i < half; i++) {
        float freq = 1.0f / powf(theta, (float)(2u * i) / (float)hd);
        float ang = (float)pos * freq;
        float cs = cosf(ang), sn = sinf(ang);
        for (uint32_t h = 0; h < n_heads; h++) {
            float* hp = vec + (size_t)h * hd;
            float x0 = hp[2u * i], x1 = hp[2u * i + 1u];
            hp[2u * i] = x0 * cs - x1 * sn;
            hp[2u * i + 1u] = x0 * sn + x1 * cs;
        }
    }
}

static int linear_proj(const trfk_model_t* m, const float* x, size_t T,
                       const float* w, size_t out_dim, size_t in_dim, float* y)
{
    tk_opts_t o;
    memset(&o, 0, sizeof(o));
    o.kern = m->kern;
    int rc;
    if (T == 1u) {
        rc = tk_gemv(&o, out_dim, in_dim, w, x, 0.0f, y);
    } else {
        rc = tk_gemm(&o, 0, 1, T, out_dim, in_dim, 1.0f, x, TK_F32, in_dim, w, TK_F32, in_dim, 0.0f, y, out_dim);
    }
    return rc == TK_OK ? TRFK_OK : (rc == TK_ENOMEM ? TRFK_ERR_NOMEM : TRFK_ERR_INVAL);
}

static int run_block(trfk_model_t* m, const TrfBlock* blk, uint32_t kv_layer,
                     float* x, size_t T, uint32_t pos_offset, trfk_kv_t* kv)
{
    size_t D = m->cfg.dim, H = m->cfg.hidden_dim, KV = m->kv_dim;
    uint32_t nh = m->cfg.n_heads, nkv = m->cfg.n_kv_heads, hd = m->head_dim;
    size_t mark = tk_arena_mark(&m->act_arena);

    float* xn = (float*)tk_arena_alloc(&m->act_arena, T * D * sizeof(float));
    float* q  = (float*)tk_arena_alloc(&m->act_arena, T * D * sizeof(float));
    float* k  = (float*)tk_arena_alloc(&m->act_arena, T * KV * sizeof(float));
    float* v  = (float*)tk_arena_alloc(&m->act_arena, T * KV * sizeof(float));
    float* ao = (float*)tk_arena_alloc(&m->act_arena, T * D * sizeof(float));
    float* h1 = (float*)tk_arena_alloc(&m->act_arena, T * H * sizeof(float));
    float* h3 = (float*)tk_arena_alloc(&m->act_arena, T * H * sizeof(float));
    if (!xn || !q || !k || !v || !ao || !h1 || !h3) {
        tk_arena_release(&m->act_arena, mark);
        return TRFK_ERR_NOMEM;
    }

    int rc;
    m->ops->rmsnorm(xn, x, blk->norm1, T, D, m->cfg.norm_eps);
    if ((rc = linear_proj(m, xn, T, blk->wq, D, D, q)) != TRFK_OK
        || (rc = linear_proj(m, xn, T, blk->wk, KV, D, k)) != TRFK_OK
        || (rc = linear_proj(m, xn, T, blk->wv, KV, D, v)) != TRFK_OK) {
        tk_arena_release(&m->act_arena, mark);
        return rc;
    }

    for (size_t t = 0; t < T; t++) {
        apply_rope_row(q + t * D, nh, hd, pos_offset + (uint32_t)t, m->cfg.rope_theta);
        apply_rope_row(k + t * KV, nkv, hd, pos_offset + (uint32_t)t, m->cfg.rope_theta);
    }

    uint32_t total_k = pos_offset + (uint32_t)T;
    float* k_src = NULL;
    float* v_src = NULL;
    uint32_t kv_stride_h = 0;
    if (kv) {
        kv_stride_h = kv->max_seq * hd;
        size_t l_off = (size_t)kv_layer * nkv * kv_stride_h;
        for (size_t t = 0; t < T; t++) {
            uint32_t dst_pos = pos_offset + (uint32_t)t;
            for (uint32_t kh = 0; kh < nkv; kh++) {
                memcpy(kv->k + l_off + (size_t)kh * kv_stride_h + (size_t)dst_pos * hd,
                       k + t * KV + (size_t)kh * hd, hd * sizeof(float));
                memcpy(kv->v + l_off + (size_t)kh * kv_stride_h + (size_t)dst_pos * hd,
                       v + t * KV + (size_t)kh * hd, hd * sizeof(float));
            }
        }
        k_src = kv->k + l_off;
        v_src = kv->v + l_off;
    } else {
        k_src = (float*)tk_arena_alloc(&m->act_arena, (size_t)nkv * T * hd * sizeof(float));
        v_src = (float*)tk_arena_alloc(&m->act_arena, (size_t)nkv * T * hd * sizeof(float));
        if (!k_src || !v_src) { tk_arena_release(&m->act_arena, mark); return TRFK_ERR_NOMEM; }
        kv_stride_h = (uint32_t)T * hd;
        for (size_t t = 0; t < T; t++) {
            for (uint32_t kh = 0; kh < nkv; kh++) {
                memcpy(k_src + (size_t)kh * kv_stride_h + t * hd, k + t * KV + (size_t)kh * hd, hd * sizeof(float));
                memcpy(v_src + (size_t)kh * kv_stride_h + t * hd, v + t * KV + (size_t)kh * hd, hd * sizeof(float));
            }
        }
    }

    if (nkv == 0u || hd == 0u || nh < nkv) {
        tk_arena_release(&m->act_arena, mark);
        return TRFK_ERR_INVAL;
    }
    uint32_t group = nh / nkv;
    float scale = 1.0f / sqrtf((float)hd);
    uint8_t* keep = (uint8_t*)tk_arena_alloc(&m->act_arena, total_k);
    if (!keep) { tk_arena_release(&m->act_arena, mark); return TRFK_ERR_NOMEM; }
    uint32_t win = (kv && kv->mode == TRFK_KV_WINDOW && kv->window_size > 0u) ? kv->window_size : total_k;

    for (size_t t = 0; t < T; t++) {
        uint32_t qpos = pos_offset + (uint32_t)t;
        uint32_t kstart = (qpos + 1u > win) ? (qpos + 1u - win) : 0u;
        memset(keep, 0, total_k);
        for (uint32_t kp = kstart; kp <= qpos && kp < total_k; kp++) keep[kp] = 1;
        for (uint32_t h = 0; h < nh; h++) {
            uint32_t kh = h / group;
            tk_attn_t att;
            att.q = q + t * D + (size_t)h * hd;
            att.k = k_src + (size_t)kh * kv_stride_h;
            att.v = v_src + (size_t)kh * kv_stride_h;
            att.o = ao + t * D + (size_t)h * hd;
            att.ldq = D; att.ldk = hd; att.ldv = hd; att.ldo = D;
            att.nq = 1u; att.nk = total_k; att.dh = hd;
            att.scale = scale;
            att.keep = keep;
            if (tk_attention(m->kern, m->ops, &att) != TK_OK) {
                tk_arena_release(&m->act_arena, mark);
                return TRFK_ERR_INVAL;
            }
        }
    }

    if ((rc = linear_proj(m, ao, T, blk->wo, D, D, xn)) != TRFK_OK) {
        tk_arena_release(&m->act_arena, mark);
        return rc;
    }
    for (size_t i = 0; i < T * D; i++) x[i] += xn[i];

    m->ops->rmsnorm(xn, x, blk->norm2, T, D, m->cfg.norm_eps);
    if ((rc = linear_proj(m, xn, T, blk->w1, H, D, h1)) != TRFK_OK
        || (rc = linear_proj(m, xn, T, blk->w3, H, D, h3)) != TRFK_OK) {
        tk_arena_release(&m->act_arena, mark);
        return rc;
    }
    for (size_t i = 0; i < T * H; i++) {
        float s = h1[i];
        h1[i] = (s / (1.0f + expf(-s))) * h3[i];
    }
    if ((rc = linear_proj(m, h1, T, blk->w2, D, H, xn)) != TRFK_OK) {
        tk_arena_release(&m->act_arena, mark);
        return rc;
    }
    for (size_t i = 0; i < T * D; i++) x[i] += xn[i];

    tk_arena_release(&m->act_arena, mark);
    return TRFK_OK;
}

static int trfk_forward_ex(trfk_model_t* m, const uint32_t* tokens, size_t seq_len,
                           trfk_kv_t* kv, uint32_t steps, int full_logits,
                           float* out_logits, float* out_norm_hidden, trfk_fwd_stats_t* stats)
{
    if (!m || !tokens || !out_logits || seq_len == 0u) return TRFK_ERR_INVAL;
    if (kv && (kv->depth != m->cache_depth || kv->n_kv_heads != m->cfg.n_kv_heads
            || kv->head_dim != m->head_dim || kv->mode != m->cfg.kv_mode
            || kv->max_seq > m->cfg.max_seq_len
            || (m->cfg.kv_mode == TRFK_KV_WINDOW && m->cfg.window_size != 0u && kv->window_size != m->cfg.window_size)))
        return TRFK_ERR_INVAL;
    uint32_t pos_offset = kv ? atomic_load_explicit(&kv->len, memory_order_acquire) : 0u;
    if (seq_len > m->cfg.max_seq_len || pos_offset > m->cfg.max_seq_len - (uint32_t)seq_len)
        return TRFK_ERR_LIMIT;
    if (kv && (seq_len > kv->max_seq || pos_offset > kv->max_seq - (uint32_t)seq_len))
        return TRFK_ERR_LIMIT;

    for (size_t t = 0; t < seq_len; t++) {
        if (tokens[t] >= m->cfg.vocab_size) return TRFK_ERR_INVAL;
    }

    tk_arena_reset(&m->act_arena);
    size_t D = m->cfg.dim;
    float* x = (float*)tk_arena_alloc(&m->act_arena, seq_len * D * sizeof(float));
    float* x0 = (float*)tk_arena_alloc(&m->act_arena, seq_len * D * sizeof(float));
    float* xn = (float*)tk_arena_alloc(&m->act_arena, seq_len * D * sizeof(float));
    if (!x || !x0 || !xn) return TRFK_ERR_NOMEM;

    for (size_t t = 0; t < seq_len; t++)
        memcpy(x + t * D, m->tok_emb + (size_t)tokens[t] * D, D * sizeof(float));

    float mean_steps = (float)m->cfg.n_layers;
    float ponder_loss = 0.0f;
    uint32_t active_rem = (uint32_t)seq_len;

    if (!m->cfg.looped) {
        for (uint32_t l = 0; l < m->cfg.n_layers; l++) {
            int rc = run_block(m, &m->blocks[l], l, x, seq_len, pos_offset, kv);
            if (rc != TRFK_OK) return rc;
        }
    } else {
        uint32_t nsteps = steps ? steps : m->cfg.default_steps;
        if (nsteps > m->cfg.max_steps) nsteps = m->cfg.max_steps;
        uint32_t kv_cursor = 0u;
        if (m->prelude_idx >= 0) {
            int rc = run_block(m, &m->blocks[m->prelude_idx], kv_cursor, x, seq_len, pos_offset, kv);
            if (rc != TRFK_OK) return rc;
            kv_cursor++;
        }
        memcpy(x0, x, seq_len * D * sizeof(float));

        float* prev_x = (m->cfg.halt_mode == TRFK_HALT_CONVERGENCE)
            ? (float*)tk_arena_alloc(&m->act_arena, seq_len * D * sizeof(float)) : NULL;
        float* cum_halt = (m->cfg.halt_mode == TRFK_HALT_ACT)
            ? (float*)tk_arena_alloc(&m->act_arena, seq_len * sizeof(float)) : NULL;
        float* acc_x = (m->cfg.halt_mode == TRFK_HALT_ACT)
            ? (float*)tk_arena_alloc(&m->act_arena, seq_len * D * sizeof(float)) : NULL;
        uint8_t* halted = (m->cfg.halt_mode != TRFK_HALT_NONE)
            ? (uint8_t*)tk_arena_alloc(&m->act_arena, seq_len) : NULL;
        if ((m->cfg.halt_mode == TRFK_HALT_CONVERGENCE && !prev_x)
            || (m->cfg.halt_mode == TRFK_HALT_ACT && (!cum_halt || !acc_x))
            || (m->cfg.halt_mode != TRFK_HALT_NONE && !halted))
            return TRFK_ERR_NOMEM;
        if (cum_halt) memset(cum_halt, 0, seq_len * sizeof(float));
        if (acc_x) memset(acc_x, 0, seq_len * D * sizeof(float));
        if (halted) memset(halted, 0, seq_len);

        uint32_t steps_sum = 0;
        for (uint32_t s = 0; s < nsteps; s++) {
            if (prev_x) memcpy(prev_x, x, seq_len * D * sizeof(float));
            if (m->cfg.input_inject == TRFK_INJECT_ADD) {
                for (size_t i = 0; i < seq_len * D; i++) x[i] += x0[i];
            } else if (m->cfg.input_inject == TRFK_INJECT_GATED && m->inject_gate) {
                for (size_t t = 0; t < seq_len; t++) {
                    float* xt = x + t * D;
                    const float* x0t = x0 + t * D;
                    for (size_t j = 0; j < D; j++) xt[j] += m->inject_gate[j] * x0t[j];
                }
            }
            if (m->cfg.step_embed && m->step_emb) {
                const float* se = m->step_emb + (size_t)s * D;
                for (size_t t = 0; t < seq_len; t++) {
                    float* xt = x + t * D;
                    for (size_t j = 0; j < D; j++) xt[j] += se[j];
                }
            }
            uint32_t kvl = (m->cfg.kv_mode == TRFK_KV_SHARED) ? kv_cursor : (kv_cursor + s);
            int rc = run_block(m, &m->blocks[m->loop_idx], kvl, x, seq_len, pos_offset, kv);
            if (rc != TRFK_OK) return rc;

            steps_sum += active_rem;
            if (m->cfg.halt_mode == TRFK_HALT_CONVERGENCE && prev_x && halted) {
                uint32_t still = 0;
                for (size_t t = 0; t < seq_len; t++) {
                    if (halted[t]) continue;
                    const float* xrow = x + t * D;
                    const float* prow = prev_x + t * D;
                    double diff2 = 0.0, norm2 = 1e-12;
                    for (size_t j = 0; j < D; j++) {
                        double d = (double)xrow[j] - (double)prow[j];
                        double v = (double)xrow[j];
                        diff2 += d * d; norm2 += v * v;
                    }
                    if (sqrt(diff2 / norm2) < (double)m->cfg.halt_threshold) halted[t] = 1;
                    else still++;
                }
                active_rem = still;
                if (still == 0u) break;
            } else if (m->cfg.halt_mode == TRFK_HALT_ACT && cum_halt && acc_x && halted && m->halt_w && m->halt_b) {
                uint32_t still = 0;
                for (size_t t = 0; t < seq_len; t++) {
                    if (halted[t]) continue;
                    const float* xrow = x + t * D;
                    float* arow = acc_x + t * D;
                    float logit = m->halt_b[0] + m->kern->dot_f32(m->halt_w, xrow, D);
                    float hp = 1.0f / (1.0f + expf(-logit));
                    float rem = 1.0f - cum_halt[t];
                    if (s + 1u == nsteps || cum_halt[t] + hp >= m->cfg.halt_threshold) {
                        for (size_t j = 0; j < D; j++) arow[j] += rem * xrow[j];
                        ponder_loss += (1.0f + rem);
                        halted[t] = 1;
                    } else {
                        for (size_t j = 0; j < D; j++) arow[j] += hp * xrow[j];
                        cum_halt[t] += hp;
                        ponder_loss += 1.0f;
                        still++;
                    }
                }
                active_rem = still;
                if (still == 0u) break;
            }
        }
        if (m->cfg.halt_mode == TRFK_HALT_ACT && acc_x) {
            memcpy(x, acc_x, seq_len * D * sizeof(float));
            ponder_loss /= (float)seq_len;
        }
        mean_steps = (float)steps_sum / (float)seq_len;
        if (m->coda_idx >= 0) {
            uint32_t coda_kv = (m->cfg.kv_mode == TRFK_KV_SHARED) ? (kv_cursor + 1u) : (kv_cursor + m->cfg.max_steps);
            int rc = run_block(m, &m->blocks[m->coda_idx], coda_kv, x, seq_len, pos_offset, kv);
            if (rc != TRFK_OK) return rc;
        }
    }

    if (kv) atomic_store_explicit(&kv->len, pos_offset + (uint32_t)seq_len, memory_order_release);

    if (full_logits) {
        m->ops->rmsnorm(xn, x, m->norm_f, seq_len, D, m->cfg.norm_eps);
        if (out_norm_hidden) memcpy(out_norm_hidden, xn, seq_len * D * sizeof(float));
        int lrc = linear_proj(m, xn, seq_len, m->lm_head, m->cfg.vocab_size, D, out_logits);
        if (lrc != TRFK_OK) return lrc;
    } else {
        m->ops->rmsnorm(xn, x + (seq_len - 1u) * D, m->norm_f, 1u, D, m->cfg.norm_eps);
        if (out_norm_hidden) memcpy(out_norm_hidden, xn, D * sizeof(float));
        int lrc = linear_proj(m, xn, 1u, m->lm_head, m->cfg.vocab_size, D, out_logits);
        if (lrc != TRFK_OK) return lrc;
    }

    if (stats) {
        stats->mean_steps = mean_steps;
        stats->ponder_loss = ponder_loss;
        stats->active_remaining = active_rem;
    }
    return TRFK_OK;
}

int trfk_forward(trfk_model_t* m, const uint32_t* tokens, size_t seq_len,
                 trfk_kv_t* kv, uint32_t steps, int full_logits,
                 float* out_logits, trfk_fwd_stats_t* stats)
{
    return trfk_forward_ex(m, tokens, seq_len, kv, steps, full_logits, out_logits, NULL, stats);
}

int trfk_step_into(trfk_model_t* m, uint32_t token, trfk_kv_t* kv, uint32_t steps,
                   float* out_logits, trfk_fwd_stats_t* stats)
{
    return trfk_forward(m, &token, 1u, kv, steps, 0, out_logits, stats);
}

typedef struct {
    float p;
    uint32_t id;
} ProbIdx;

static int cmp_prob_desc(const void* a, const void* b)
{
    float pa = ((const ProbIdx*)a)->p, pb = ((const ProbIdx*)b)->p;
    int na = isnan(pa), nb = isnan(pb);
    if (na != nb) return na ? 1 : -1;
    if (na) return 0;
    return (pb > pa) - (pb < pa);
}

uint32_t trfk_sample_token(const float* logits, uint32_t vocab_size,
                           const uint32_t* history, size_t hist_len,
                           const trfk_gen_opts_t* opts, uint64_t* rng_state)
{
    if (!logits || vocab_size == 0u) return 0u;
    float temp = (opts && isfinite(opts->temperature) && opts->temperature >= 0.0f) ? opts->temperature : 1.0f;
    float rpen = (opts && isfinite(opts->repeat_penalty) && opts->repeat_penalty > 0.0f) ? opts->repeat_penalty : 1.0f;

    if (temp <= 1e-6f && rpen == 1.0f) {
        uint32_t best = 0u;
        float bv = isfinite(logits[0]) ? logits[0] : -INFINITY;
        for (uint32_t i = 1u; i < vocab_size; i++) {
            float v = logits[i];
            if (!isnan(v) && v > bv) { bv = v; best = i; }
        }
        return best;
    }

    size_t vsz = (size_t)vocab_size;
    if (vsz > SIZE_MAX / sizeof(ProbIdx)) return 0u;
    size_t arr_bytes = vsz * sizeof(ProbIdx);
    ProbIdx* arr = (ProbIdx*)malloc(arr_bytes);
    if (!arr) return 0u;
    for (uint32_t i = 0; i < vocab_size; i++) {
        arr[i].p = isfinite(logits[i]) ? logits[i] : -INFINITY;
        arr[i].id = i;
    }
    if (rpen != 1.0f && history && hist_len > 0u) {
        uint8_t* seen = (uint8_t*)calloc(vsz, 1u);
        for (size_t i = 0; i < hist_len; i++) {
            uint32_t tok = history[i];
            if (tok >= vocab_size) continue;
            if (seen) {
                if (seen[tok]) continue;
                seen[tok] = 1;
            } else {
                int dup = 0;
                for (size_t j = 0; j < i; j++) {
                    if (history[j] == tok) { dup = 1; break; }
                }
                if (dup) continue;
            }
            if (isfinite(arr[tok].p))
                arr[tok].p = (arr[tok].p > 0.0f) ? (arr[tok].p / rpen) : (arr[tok].p * rpen);
        }
        free(seen);
    }
    if (temp <= 1e-6f) {
        uint32_t best = 0u;
        float bv = arr[0].p;
        for (uint32_t i = 1u; i < vocab_size; i++) {
            if (arr[i].p > bv) { bv = arr[i].p; best = i; }
        }
        free(arr);
        return best;
    }

    float mx = arr[0].p;
    for (uint32_t i = 1u; i < vocab_size; i++) if (arr[i].p > mx) mx = arr[i].p;
    if (!isfinite(mx)) {
        free(arr);
        return 0u;
    }
    float inv_temp = 1.0f / temp;
    float s0 = 0.0f, s1 = 0.0f, s2 = 0.0f, s3 = 0.0f;
    uint32_t si = 0u;
    for (; si + 4u <= vocab_size; si += 4u) {
        float p0 = expf((arr[si].p - mx) * inv_temp);
        float p1 = expf((arr[si + 1u].p - mx) * inv_temp);
        float p2 = expf((arr[si + 2u].p - mx) * inv_temp);
        float p3 = expf((arr[si + 3u].p - mx) * inv_temp);
        arr[si].p = p0;
        arr[si + 1u].p = p1;
        arr[si + 2u].p = p2;
        arr[si + 3u].p = p3;
        s0 += p0;
        s1 += p1;
        s2 += p2;
        s3 += p3;
    }
    float sum = (s0 + s1) + (s2 + s3);
    for (; si < vocab_size; si++) {
        arr[si].p = expf((arr[si].p - mx) * inv_temp);
        sum += arr[si].p;
    }
    float inv_sum = (sum > 0.0f) ? (1.0f / sum) : 1.0f;
    for (uint32_t i = 0; i < vocab_size; i++) arr[i].p *= inv_sum;

    qsort(arr, vocab_size, sizeof(ProbIdx), cmp_prob_desc);
    uint32_t keep = vocab_size;
    if (opts && opts->top_k > 0u && opts->top_k < keep) keep = opts->top_k;
    if (opts && opts->min_p > 0.0f && keep > 0u) {
        float thresh = arr[0].p * opts->min_p;
        uint32_t nk = 1u;
        while (nk < keep && arr[nk].p >= thresh) nk++;
        keep = nk;
    }
    if (opts && opts->top_p > 0.0f && opts->top_p < 1.0f && keep > 1u) {
        float cum = 0.0f;
        uint32_t nk = 0u;
        while (nk < keep) {
            cum += arr[nk].p;
            nk++;
            if (cum >= opts->top_p) break;
        }
        keep = nk;
    }
    float k0 = 0.0f, k1 = 0.0f, k2 = 0.0f, k3 = 0.0f;
    uint32_t ki = 0u;
    for (; ki + 4u <= keep; ki += 4u) {
        k0 += arr[ki].p;
        k1 += arr[ki + 1u].p;
        k2 += arr[ki + 2u].p;
        k3 += arr[ki + 3u].p;
    }
    float ksum = (k0 + k1) + (k2 + k3);
    for (; ki < keep; ki++) ksum += arr[ki].p;
    float r = rand_uniform(rng_state) * ksum;
    float c = 0.0f;
    uint32_t pick = arr[keep - 1u].id;
    for (uint32_t i = 0; i < keep; i++) {
        c += arr[i].p;
        if (r <= c) { pick = arr[i].id; break; }
    }
    free(arr);
    return pick;
}

int trfk_generate(trfk_model_t* m, const uint32_t* prompt, size_t prompt_len,
                  trfk_kv_t* kv, const trfk_gen_opts_t* opts,
                  uint32_t* out_tokens, size_t* out_count, trfk_fwd_stats_t* stats)
{
    if (!m || !prompt || prompt_len == 0u || !out_tokens || !out_count) return TRFK_ERR_INVAL;
    *out_count = 0u;
    uint32_t max_tok = (opts && opts->max_tokens > 0u) ? opts->max_tokens : 16u;
    uint32_t steps = opts ? opts->steps : 0u;
    int32_t eos = opts ? opts->eos_token : -1;
    uint64_t rng = (opts && opts->seed) ? opts->seed : 0x123456789abcdef0ull;

    trfk_kv_t* owned_kv = NULL;
    if (!kv) {
        uint32_t need = (prompt_len >= m->cfg.max_seq_len || max_tok > m->cfg.max_seq_len - prompt_len)
            ? m->cfg.max_seq_len
            : (uint32_t)(prompt_len + max_tok);
        int rc = trfk_kv_create(m, need, &owned_kv);
        if (rc != TRFK_OK) return rc;
        kv = owned_kv;
    }

    size_t vsz = (size_t)m->cfg.vocab_size;
    if (vsz > SIZE_MAX / sizeof(float)) { trfk_kv_free(owned_kv); return TRFK_ERR_NOMEM; }
    size_t lbytes = vsz * sizeof(float);
    float* logits = (float*)malloc(lbytes);
    if (!logits) { trfk_kv_free(owned_kv); return TRFK_ERR_NOMEM; }

    uint32_t orig_kv_len = atomic_load_explicit(&kv->len, memory_order_acquire);
    trfk_fwd_stats_t st = { 0 };
    int rc = trfk_forward(m, prompt, prompt_len, kv, steps, 0, logits, &st);
    if (rc != TRFK_OK) { free(logits); trfk_kv_free(owned_kv); return rc; }

    size_t generated = 0u;
    for (uint32_t i = 0; i < max_tok; i++) {
        uint32_t next = trfk_sample_token(logits, m->cfg.vocab_size, out_tokens, generated, opts, &rng);
        out_tokens[generated++] = next;
        if (eos >= 0 && (int32_t)next == eos) break;
        if (atomic_load_explicit(&kv->len, memory_order_acquire) >= kv->max_seq || i + 1u >= max_tok) break;
        rc = trfk_step_into(m, next, kv, steps, logits, &st);
        if (rc != TRFK_OK) {
            if (!owned_kv) (void)trfk_kv_truncate(kv, orig_kv_len);
            generated = 0u;
            break;
        }
    }
    *out_count = generated;
    if (stats) *stats = st;
    free(logits);
    trfk_kv_free(owned_kv);
    return rc;
}

static void muon_orthogonalize(float* g, uint32_t rows, uint32_t cols)
{
    size_t n = (size_t)rows * cols;
    double n0 = 0.0, n1 = 0.0, n2 = 0.0, n3 = 0.0;
    size_t i = 0;
    for (; i + 4u <= n; i += 4u) {
        n0 += (double)g[i] * (double)g[i];
        n1 += (double)g[i + 1u] * (double)g[i + 1u];
        n2 += (double)g[i + 2u] * (double)g[i + 2u];
        n3 += (double)g[i + 3u] * (double)g[i + 3u];
    }
    double norm2 = (n0 + n1) + (n2 + n3);
    for (; i < n; i++) norm2 += (double)g[i] * (double)g[i];
    if (norm2 < 1e-18) return;
    float inv = (float)(1.0 / sqrt(norm2));
    for (i = 0; i < n; i++) g[i] *= inv;
}

static int ensure_train_buffers(trfk_model_t* m)
{
    if (m->grads) return TRFK_OK;
    if (m->total_params > SIZE_MAX / sizeof(float)) return TRFK_ERR_NOMEM;
    size_t bytes = m->total_params * sizeof(float);
    m->grads = (float*)calloc(1u, bytes);
    m->opt_m = (float*)calloc(1u, bytes);
    m->opt_v = (float*)calloc(1u, bytes);
    if (!m->grads || !m->opt_m || !m->opt_v) {
        free(m->grads); free(m->opt_m); free(m->opt_v);
        m->grads = m->opt_m = m->opt_v = NULL;
        return TRFK_ERR_NOMEM;
    }
    return TRFK_OK;
}

static float compute_ce_loss_and_dlogits(const float* logits, const uint32_t* targets,
                                         size_t T, uint32_t V, float* dlogits)
{
    float total_loss = 0.0f;
    float inv_t = 1.0f / (float)T;
    for (size_t t = 0; t < T; t++) {
        const float* row = logits + t * V;
        float* drow = dlogits + t * V;
        float mx = row[0];
        for (uint32_t j = 1u; j < V; j++) if (row[j] > mx) mx = row[j];
        float sum = 0.0f;
        for (uint32_t j = 0; j < V; j++) {
            float e = expf(row[j] - mx);
            drow[j] = e;
            sum += e;
        }
        float inv_s = 1.0f / sum;
        for (uint32_t j = 0; j < V; j++) drow[j] = drow[j] * inv_s * inv_t;
        uint32_t tgt = targets[t] < V ? targets[t] : 0u;
        float p_tgt = expf(row[tgt] - mx) * inv_s;
        total_loss -= logf(p_tgt > 1e-12f ? p_tgt : 1e-12f);
        drow[tgt] -= inv_t;
    }
    return total_loss * inv_t;
}

int trfk_train_step(trfk_model_t* m, const uint32_t* input_tokens, const uint32_t* target_tokens,
                    size_t seq_len, const trfk_train_opts_t* opts, trfk_train_res_t* res)
{
    if (!m || !input_tokens || !target_tokens || seq_len == 0u || seq_len > m->cfg.max_seq_len)
        return TRFK_ERR_INVAL;
    float lr = 1e-3f, wd = 0.01f, b1 = 0.9f, b2 = 0.999f, eps = 1e-8f, clip = 1.0f;
    trfk_opt_t opt_kind = TRFK_OPT_ADAMW;
    if (opts) {
        if (!isfinite(opts->lr) || !isfinite(opts->weight_decay)
            || !isfinite(opts->beta1) || !isfinite(opts->beta2)
            || !isfinite(opts->eps) || !isfinite(opts->grad_clip))
            return TRFK_ERR_INVAL;
        if (opts->optimizer != TRFK_OPT_ADAMW && opts->optimizer != TRFK_OPT_MUON)
            return TRFK_ERR_INVAL;
        if (opts->lr < 0.0f || opts->weight_decay < 0.0f || opts->eps < 0.0f || opts->grad_clip < 0.0f)
            return TRFK_ERR_INVAL;
        if (opts->beta1 < 0.0f || opts->beta1 >= 1.0f || opts->beta2 < 0.0f || opts->beta2 >= 1.0f)
            return TRFK_ERR_INVAL;
        lr = opts->lr > 0.0f ? opts->lr : 1e-3f;
        wd = opts->weight_decay;
        b1 = opts->beta1 > 0.0f ? opts->beta1 : 0.9f;
        b2 = opts->beta2 > 0.0f ? opts->beta2 : 0.999f;
        eps = opts->eps > 0.0f ? opts->eps : 1e-8f;
        clip = opts->grad_clip > 0.0f ? opts->grad_clip : 1.0f;
        opt_kind = opts->optimizer;
    }
    size_t V = m->cfg.vocab_size, D = m->cfg.dim;
    for (size_t t = 0; t < seq_len; t++) {
        if (input_tokens[t] >= V || target_tokens[t] >= V)
            return TRFK_ERR_INVAL;
    }
    if (ensure_train_buffers(m) != TRFK_OK) return TRFK_ERR_NOMEM;
    if (seq_len > SIZE_MAX / V / sizeof(float) || seq_len > SIZE_MAX / D / sizeof(float))
        return TRFK_ERR_NOMEM;
    size_t lv_bytes = seq_len * V * sizeof(float);
    size_t ld_bytes = seq_len * D * sizeof(float);
    float* logits = (float*)malloc(lv_bytes);
    float* dlogits = (float*)malloc(lv_bytes);
    float* x_last = (float*)malloc(ld_bytes);
    if (!logits || !dlogits || !x_last) {
        free(logits); free(dlogits); free(x_last);
        return TRFK_ERR_NOMEM;
    }

    uint32_t steps = (opts && opts->steps > 0u) ? opts->steps : m->cfg.default_steps;
    trfk_fwd_stats_t fst = { 0 };
    int rc = trfk_forward_ex(m, input_tokens, seq_len, NULL, steps, 1, logits, x_last, &fst);
    if (rc != TRFK_OK) { free(logits); free(dlogits); free(x_last); return rc; }

    float loss = compute_ce_loss_and_dlogits(logits, target_tokens, seq_len, (uint32_t)V, dlogits);
    float total_loss = loss + m->cfg.ponder_weight * fst.ponder_loss;

    memset(m->grads, 0, m->total_params * sizeof(float));

    size_t grad_off = 0;
    float* g_tok = m->grads;
    size_t lm_off = 0;
    for (size_t pi = 0; pi < m->nparams; pi++) {
        if (strcmp(m->params[pi].name, "lm_head") == 0) { lm_off = grad_off; break; }
        grad_off += m->params[pi].n;
    }
    float* g_lm = m->cfg.tie_embeddings ? g_tok : (m->grads + lm_off);

    float* dx = (float*)calloc(1u, ld_bytes);
    if (!dx) { free(logits); free(dlogits); free(x_last); return TRFK_ERR_NOMEM; }

    for (size_t t = 0; t < seq_len; t++) {
        const float* dl = dlogits + t * V;
        const float* xt = x_last + t * D;
        float* dxt = dx + t * D;
        for (size_t v = 0; v < V; v++) {
            float g = dl[v];
            if (fabsf(g) < 1e-12f) continue;
            const float* wv = m->lm_head + v * D;
            float* gwv = g_lm + v * D;
            for (size_t j = 0; j < D; j++) {
                gwv[j] += g * xt[j];
                dxt[j] += g * wv[j];
            }
        }
        float* gemb = g_tok + (size_t)input_tokens[t] * D;
        for (size_t j = 0; j < D; j++) gemb[j] += dxt[j];
    }
    free(dx);
    free(x_last);
    free(dlogits);
    free(logits);

    double gn0 = 0.0, gn1 = 0.0, gn2 = 0.0, gn3 = 0.0;
    size_t gi = 0;
    for (; gi + 4u <= m->total_params; gi += 4u) {
        gn0 += (double)m->grads[gi] * (double)m->grads[gi];
        gn1 += (double)m->grads[gi + 1u] * (double)m->grads[gi + 1u];
        gn2 += (double)m->grads[gi + 2u] * (double)m->grads[gi + 2u];
        gn3 += (double)m->grads[gi + 3u] * (double)m->grads[gi + 3u];
    }
    double gnorm2 = (gn0 + gn1) + (gn2 + gn3);
    for (; gi < m->total_params; gi++)
        gnorm2 += (double)m->grads[gi] * (double)m->grads[gi];
    float gnorm = (float)sqrt(gnorm2);
    if (!isfinite(gnorm))
        return TRFK_ERR_FORMAT;
    if (gnorm > clip && gnorm > 0.0f) {
        float sc = clip / gnorm;
        for (size_t i = 0; i < m->total_params; i++) m->grads[i] *= sc;
    }

    m->opt_step++;
    float bc1 = 1.0f - powf(b1, (float)m->opt_step);
    float bc2 = 1.0f - powf(b2, (float)m->opt_step);

    size_t off = 0;
    for (size_t pi = 0; pi < m->nparams; pi++) {
        ParamDesc* pd = &m->params[pi];
        float* w = pd->p;
        float* g = m->grads + off;
        float* mv = m->opt_m + off;
        float* vv = m->opt_v + off;
        if (opt_kind == TRFK_OPT_MUON && pd->is_2d && strcmp(pd->name, "tok_emb") != 0 && strcmp(pd->name, "lm_head") != 0) {
            for (size_t i = 0; i < pd->n; i++) mv[i] = b1 * mv[i] + g[i];
            muon_orthogonalize(mv, pd->rows, pd->cols);
            for (size_t i = 0; i < pd->n; i++) w[i] -= lr * (mv[i] + wd * w[i]);
        } else {
            for (size_t i = 0; i < pd->n; i++) {
                mv[i] = b1 * mv[i] + (1.0f - b1) * g[i];
                vv[i] = b2 * vv[i] + (1.0f - b2) * g[i] * g[i];
                float mh = mv[i] / bc1;
                float vh = vv[i] / bc2;
                w[i] -= lr * (mh / (sqrtf(vh) + eps) + wd * w[i]);
            }
        }
        off += pd->n;
    }

    if (res) {
        res->loss = total_loss;
        res->ponder_loss = fst.ponder_loss;
        res->grad_norm = gnorm;
        res->mean_steps = fst.mean_steps;
    }
    return TRFK_OK;
}

int trfk_get_tensor(const trfk_model_t* m, const char* name, float** out_ptr, size_t* out_len)
{
    if (!m || !name || !out_ptr || !out_len) return TRFK_ERR_INVAL;
    for (size_t i = 0; i < m->nparams; i++) {
        if (strcmp(m->params[i].name, name) == 0) {
            *out_ptr = m->params[i].p;
            *out_len = m->params[i].n;
            return TRFK_OK;
        }
    }
    return TRFK_ERR_INVAL;
}

typedef struct {
    uint32_t magic;
    uint32_t version;
    trfk_config_t cfg;
    uint64_t total_params;
    uint32_t crc32;
} TrfCkptHdr;

static uint32_t ckpt_hdr_crc(const TrfCkptHdr* hdr)
{
    uint32_t crc = 0;
    crc = dyn_crc32_update(crc, (const uint8_t*)&hdr->magic, sizeof(hdr->magic));
    crc = dyn_crc32_update(crc, (const uint8_t*)&hdr->version, sizeof(hdr->version));
    crc = dyn_crc32_update(crc, (const uint8_t*)&hdr->cfg, sizeof(hdr->cfg));
    crc = dyn_crc32_update(crc, (const uint8_t*)&hdr->total_params, sizeof(hdr->total_params));
    return crc;
}

static int raw_has_nonfinite(const uint8_t* raw, int dtype, size_t n)
{
    if (dtype == TK_ST_F32) {
        for (size_t i = 0; i < n; i++) {
            uint32_t u = 0;
            memcpy(&u, raw + i * 4u, 4u);
            if ((u & 0x7f800000u) == 0x7f800000u) return 1;
        }
        return 0;
    }
    if (dtype == TK_ST_F16) {
        for (size_t i = 0; i < n; i++) {
            uint16_t h = 0;
            memcpy(&h, raw + i * 2u, 2u);
            if ((h & 0x7c00u) == 0x7c00u) return 1;
        }
        return 0;
    }
    if (dtype == TK_ST_BF16) {
        for (size_t i = 0; i < n; i++) {
            uint16_t h = 0;
            memcpy(&h, raw + i * 2u, 2u);
            if ((h & 0x7f80u) == 0x7f80u) return 1;
        }
        return 0;
    }
    return 1;
}

int trfk_save(const trfk_model_t* m, const char* path)
{
    if (!m || !path || !path[0]) return TRFK_ERR_INVAL;
    for (size_t i = 0; i < m->nparams; i++) {
        if (raw_has_nonfinite((const uint8_t*)m->params[i].p, TK_ST_F32, m->params[i].n))
            return TRFK_ERR_FORMAT;
    }
    static _Atomic uint64_t tmp_seq = 0;
    size_t plen = strlen(path), tcap = 0;
    if (DYN_CKD_ADD(&tcap, plen, 64u)) return TRFK_ERR_NOMEM;
    char* tmp = (char*)malloc(tcap);
    if (!tmp) return TRFK_ERR_NOMEM;
    uint64_t seq = atomic_fetch_add_explicit(&tmp_seq, 1u, memory_order_relaxed) + 1u;
    snprintf(tmp, tcap, "%s.tmp.%ld.%llu", path, (long)getpid(), (unsigned long long)seq);

    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) { free(tmp); return TRFK_ERR_IO; }
    FILE* f = fdopen(fd, "wb");
    if (!f) { close(fd); remove(tmp); free(tmp); return TRFK_ERR_IO; }
    TrfCkptHdr hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = 0x54524631u;
    hdr.version = 2u;
    hdr.cfg = m->cfg;
    hdr.total_params = m->total_params;
    uint32_t crc = ckpt_hdr_crc(&hdr);
    for (size_t i = 0; i < m->nparams; i++)
        crc = dyn_crc32_update(crc, (const uint8_t*)m->params[i].p, m->params[i].n * sizeof(float));
    hdr.crc32 = crc;
    int ok = (fwrite(&hdr, sizeof(hdr), 1, f) == 1);
    for (size_t i = 0; i < m->nparams && ok; i++)
        ok = (fwrite(m->params[i].p, sizeof(float), m->params[i].n, f) == m->params[i].n);
    if (ok && fflush(f) != 0) ok = 0;
    if (ok && fsync(fileno(f)) != 0) ok = 0;
    if (fclose(f) != 0) ok = 0;
    if (!ok || rename(tmp, path) != 0) {
        remove(tmp);
        free(tmp);
        return TRFK_ERR_IO;
    }
    free(tmp);
    return TRFK_OK;
}

int trfk_load(const char* path, trfk_model_t** out)
{
    if (!path || !path[0] || !out) return TRFK_ERR_INVAL;
    *out = NULL;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return TRFK_ERR_IO;
    struct stat sb;
    if (fstat(fd, &sb) != 0 || !S_ISREG(sb.st_mode)) {
        close(fd);
        return TRFK_ERR_IO;
    }
    if (sb.st_size < (off_t)sizeof(TrfCkptHdr)) {
        close(fd);
        return TRFK_ERR_FORMAT;
    }
    FILE* f = fdopen(fd, "rb");
    if (!f) { close(fd); return TRFK_ERR_IO; }
    TrfCkptHdr hdr;
    if (fread(&hdr, sizeof(hdr), 1, f) != 1) {
        int ioerr = ferror(f);
        fclose(f);
        return ioerr ? TRFK_ERR_IO : TRFK_ERR_FORMAT;
    }
    if (hdr.magic != 0x54524631u || hdr.version != 2u) {
        fclose(f);
        return TRFK_ERR_FORMAT;
    }
    size_t expected_w = 0, expected_sz = 0;
    if (DYN_CKD_MUL(&expected_w, (size_t)hdr.total_params, sizeof(float))
        || DYN_CKD_ADD(&expected_sz, sizeof(hdr), expected_w)) {
        fclose(f);
        return TRFK_ERR_FORMAT;
    }
    if ((uint64_t)sb.st_size != (uint64_t)expected_sz) {
        fclose(f);
        return TRFK_ERR_FORMAT;
    }
    trfk_model_t* m = NULL;
    int rc = trfk_model_create(&hdr.cfg, &m);
    if (rc != TRFK_OK) { fclose(f); return rc; }
    if (m->total_params != hdr.total_params) {
        trfk_model_free(m); fclose(f); return TRFK_ERR_FORMAT;
    }
    uint32_t crc = ckpt_hdr_crc(&hdr);
    for (size_t i = 0; i < m->nparams; i++) {
        if (fread(m->params[i].p, sizeof(float), m->params[i].n, f) != m->params[i].n) {
            int ioerr = ferror(f);
            trfk_model_free(m); fclose(f);
            return ioerr ? TRFK_ERR_IO : TRFK_ERR_FORMAT;
        }
        if (raw_has_nonfinite((const uint8_t*)m->params[i].p, TK_ST_F32, m->params[i].n)) {
            trfk_model_free(m); fclose(f); return TRFK_ERR_FORMAT;
        }
        crc = dyn_crc32_update(crc, (const uint8_t*)m->params[i].p, m->params[i].n * sizeof(float));
    }
    int extra = fgetc(f);
    int ioerr = ferror(f);
    fclose(f);
    if (ioerr) { trfk_model_free(m); return TRFK_ERR_IO; }
    if (extra != EOF || crc != hdr.crc32) {
        trfk_model_free(m);
        return TRFK_ERR_FORMAT;
    }
    *out = m;
    return TRFK_OK;
}

int trfk_load_safetensors_ex(trfk_model_t* m, const uint8_t* buf, size_t len,
                             unsigned flags, size_t* loaded_count)
{
    if (!m || !buf) return TRFK_ERR_INVAL;
    if (flags & ~(TRFK_ST_STRICT | TRFK_ST_REJECT_EXTRA | TRFK_ST_REJECT_NONFINITE))
        return TRFK_ERR_INVAL;
    if (loaded_count) *loaded_count = 0;
    tk_st_t* st = NULL;
    int prc = tk_st_parse(buf, len, &st);
    if (prc != 0) {
        if (prc == TK_ENOMEM) return TRFK_ERR_NOMEM;
        if (prc == TK_EINVAL) return TRFK_ERR_INVAL;
        return TRFK_ERR_FORMAT;
    }

    const tk_st_tensor_t** found = (const tk_st_tensor_t**)calloc(m->nparams, sizeof(*found));
    if (!found) { tk_st_free(st); return TRFK_ERR_NOMEM; }

    size_t matched = 0;
    for (size_t i = 0; i < m->nparams; i++) {
        const ParamDesc* pd = &m->params[i];
        const tk_st_tensor_t* t = tk_st_find(st, pd->name, strlen(pd->name));
        if (!t) {
            if (flags & TRFK_ST_STRICT) {
                free(found);
                tk_st_free(st);
                return TRFK_ERR_FORMAT;
            }
            continue;
        }
        if (t->dtype != TK_ST_F32 && t->dtype != TK_ST_F16 && t->dtype != TK_ST_BF16) {
            free(found);
            tk_st_free(st);
            return TRFK_ERR_FORMAT;
        }
        int shape_ok = pd->is_2d
            ? (t->ndim == 2 && t->shape[0] == (uint64_t)pd->rows && t->shape[1] == (uint64_t)pd->cols)
            : (t->ndim == 1 && t->shape[0] == (uint64_t)pd->n);
        if (!shape_ok) {
            free(found);
            tk_st_free(st);
            return TRFK_ERR_FORMAT;
        }
        size_t esz = (t->dtype == TK_ST_F32) ? sizeof(float) : sizeof(uint16_t);
        size_t expected = 0;
        if (DYN_CKD_MUL(&expected, pd->n, esz) || (size_t)(t->end - t->begin) != expected) {
            free(found);
            tk_st_free(st);
            return TRFK_ERR_FORMAT;
        }
        if ((flags & TRFK_ST_REJECT_NONFINITE)
            && raw_has_nonfinite(tk_st_data(st, t), t->dtype, pd->n)) {
            free(found);
            tk_st_free(st);
            return TRFK_ERR_FORMAT;
        }
        found[i] = t;
        matched++;
    }
    if ((flags & TRFK_ST_REJECT_EXTRA) && tk_st_count(st) != matched) {
        free(found);
        tk_st_free(st);
        return TRFK_ERR_FORMAT;
    }

    size_t loaded = 0;
    for (size_t i = 0; i < m->nparams; i++) {
        const tk_st_tensor_t* t = found[i];
        if (!t) continue;
        ParamDesc* pd = &m->params[i];
        const uint8_t* raw = tk_st_data(st, t);
        if (t->dtype == TK_ST_F32) {
            memcpy(pd->p, raw, pd->n * sizeof(float));
        } else if (t->dtype == TK_ST_F16) {
            if (((uintptr_t)raw & 1u) == 0u) {
                tk_f16_to_f32_n(pd->p, (const uint16_t*)(const void*)raw, pd->n);
            } else {
                for (size_t k = 0; k < pd->n; k++) {
                    uint16_t h = 0;
                    memcpy(&h, raw + k * 2u, 2u);
                    pd->p[k] = tk_f16_to_f32(h);
                }
            }
        } else {
            if (((uintptr_t)raw & 1u) == 0u) {
                tk_bf16_to_f32_n(pd->p, (const uint16_t*)(const void*)raw, pd->n);
            } else {
                for (size_t k = 0; k < pd->n; k++) {
                    uint16_t h = 0;
                    memcpy(&h, raw + k * 2u, 2u);
                    pd->p[k] = tk_bf16_to_f32(h);
                }
            }
        }
        loaded++;
    }
    if (loaded > 0 && m->opt_m && m->opt_v) {
        memset(m->opt_m, 0, m->total_params * sizeof(float));
        memset(m->opt_v, 0, m->total_params * sizeof(float));
        m->opt_step = 0u;
    }
    free(found);
    tk_st_free(st);
    if (loaded_count) *loaded_count = loaded;
    return TRFK_OK;
}

int trfk_load_safetensors(trfk_model_t* m, const uint8_t* buf, size_t len, size_t* loaded_count)
{
    return trfk_load_safetensors_ex(m, buf, len,
        TRFK_ST_STRICT | TRFK_ST_REJECT_EXTRA | TRFK_ST_REJECT_NONFINITE, loaded_count);
}
