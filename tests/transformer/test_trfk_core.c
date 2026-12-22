#include "core/dyn-trfk.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void test_standard_kv_rollback(void)
{
    trfk_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.vocab_size = 32;
    cfg.dim = 16;
    cfg.hidden_dim = 32;
    cfg.n_layers = 2;
    cfg.n_heads = 4;
    cfg.n_kv_heads = 2;
    cfg.max_seq_len = 32;
    cfg.tie_embeddings = 1;
    cfg.seed = 12345;

    trfk_model_t* m = NULL;
    assert(trfk_model_create(&cfg, &m) == TRFK_OK);
    assert(trfk_model_param_count(m) > 0);

    trfk_kv_t* kv = NULL;
    assert(trfk_kv_create(m, 32, &kv) == TRFK_OK);

    uint32_t seq[4] = { 1, 5, 9, 3 };
    float logits_full[32];
    assert(trfk_forward(m, seq, 4, NULL, 1, 0, logits_full, NULL) == TRFK_OK);

    float logits_step[32];
    assert(trfk_forward(m, seq, 2, kv, 1, 0, logits_step, NULL) == TRFK_OK);
    assert(trfk_kv_length(kv) == 2);
    assert(trfk_step_into(m, seq[2], kv, 1, logits_step, NULL) == TRFK_OK);
    assert(trfk_step_into(m, seq[3], kv, 1, logits_step, NULL) == TRFK_OK);
    assert(trfk_kv_length(kv) == 4);

    for (uint32_t i = 0; i < 32; i++)
        assert(fabsf(logits_full[i] - logits_step[i]) < 1e-4f);

    assert(trfk_kv_truncate(kv, 2) == TRFK_OK);
    assert(trfk_kv_length(kv) == 2);
    float logits_rb[32];
    assert(trfk_step_into(m, seq[2], kv, 1, logits_rb, NULL) == TRFK_OK);
    assert(trfk_step_into(m, seq[3], kv, 1, logits_rb, NULL) == TRFK_OK);
    for (uint32_t i = 0; i < 32; i++)
        assert(fabsf(logits_full[i] - logits_rb[i]) < 1e-4f);

    trfk_kv_free(kv);
    trfk_model_free(m);
}

static void test_looped_act_and_train(void)
{
    trfk_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.vocab_size = 16;
    cfg.dim = 16;
    cfg.hidden_dim = 32;
    cfg.n_heads = 4;
    cfg.n_kv_heads = 4;
    cfg.max_seq_len = 16;
    cfg.tie_embeddings = 0;
    cfg.looped = 1;
    cfg.default_steps = 4;
    cfg.max_steps = 6;
    cfg.has_prelude = 1;
    cfg.has_coda = 1;
    cfg.input_inject = TRFK_INJECT_GATED;
    cfg.step_embed = 1;
    cfg.halt_mode = TRFK_HALT_ACT;
    cfg.halt_threshold = 0.99f;
    cfg.ponder_weight = 0.01f;
    cfg.kv_mode = TRFK_KV_PER_STEP;
    cfg.seed = 77;

    trfk_model_t* m = NULL;
    assert(trfk_model_create(&cfg, &m) == TRFK_OK);

    uint32_t inp[4] = { 1, 2, 3, 4 };
    uint32_t tgt[4] = { 2, 3, 4, 5 };
    trfk_train_opts_t topt = { 5e-2f, 0.0f, 0.9f, 0.999f, 1e-8f, 5.0f, 4u, 2u, TRFK_OPT_ADAMW };
    trfk_train_res_t r0 = { 0 }, r1 = { 0 };
    assert(trfk_train_step(m, inp, tgt, 4, &topt, &r0) == TRFK_OK);
    for (int s = 0; s < 15; s++)
        assert(trfk_train_step(m, inp, tgt, 4, &topt, &r1) == TRFK_OK);
    assert(r1.loss < r0.loss);

    trfk_gen_opts_t gopt = { 0.8f, 4, 0.9f, 0.05f, 1.1f, 5, -1, 4, 999 };
    uint32_t gen1[5], gen2[5];
    size_t n1 = 0, n2 = 0;
    assert(trfk_generate(m, inp, 2, NULL, &gopt, gen1, &n1, NULL) == TRFK_OK);
    assert(trfk_generate(m, inp, 2, NULL, &gopt, gen2, &n2, NULL) == TRFK_OK);
    assert(n1 == 5 && n2 == 5);
    assert(memcmp(gen1, gen2, sizeof(gen1)) == 0);

    trfk_model_free(m);
}

int main(void)
{
    test_standard_kv_rollback();
    test_looped_act_and_train();
    printf("test_trfk_core: OK\n");
    return 0;
}
