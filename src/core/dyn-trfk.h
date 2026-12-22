#ifndef DYN_TRFK_H
#define DYN_TRFK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TRFK_MAX_VOCAB   262144u
#define TRFK_MAX_DIM     8192u
#define TRFK_MAX_LAYERS  128u
#define TRFK_MAX_STEPS   64u
#define TRFK_MAX_SEQ     32768u

typedef enum {
    TRFK_OK = 0,
    TRFK_ERR_INVAL = -1,
    TRFK_ERR_NOMEM = -2,
    TRFK_ERR_LIMIT = -3,
    TRFK_ERR_FORMAT = -4,
    TRFK_ERR_IO = -5
} trfk_rc_t;

typedef enum {
    TRFK_KV_PER_STEP = 0,
    TRFK_KV_SHARED = 1,
    TRFK_KV_WINDOW = 2
} trfk_kv_mode_t;

typedef enum {
    TRFK_INJECT_NONE = 0,
    TRFK_INJECT_ADD = 1,
    TRFK_INJECT_GATED = 2
} trfk_inject_t;

typedef enum {
    TRFK_HALT_NONE = 0,
    TRFK_HALT_CONVERGENCE = 1,
    TRFK_HALT_ACT = 2
} trfk_halt_t;

typedef enum {
    TRFK_OPT_ADAMW = 0,
    TRFK_OPT_MUON = 1
} trfk_opt_t;

typedef struct {
    uint32_t vocab_size;
    uint32_t dim;
    uint32_t hidden_dim;
    uint32_t n_layers;
    uint32_t n_heads;
    uint32_t n_kv_heads;
    uint32_t max_seq_len;
    float rope_theta;
    float norm_eps;
    int tie_embeddings;
    int looped;
    uint32_t default_steps;
    uint32_t max_steps;
    int has_prelude;
    int has_coda;
    trfk_inject_t input_inject;
    int step_embed;
    trfk_halt_t halt_mode;
    float halt_threshold;
    float ponder_weight;
    trfk_kv_mode_t kv_mode;
    uint32_t window_size;
    uint64_t seed;
} trfk_config_t;

typedef struct {
    float temperature;
    uint32_t top_k;
    float top_p;
    float min_p;
    float repeat_penalty;
    uint32_t max_tokens;
    int32_t eos_token;
    uint32_t steps;
    uint64_t seed;
} trfk_gen_opts_t;

typedef struct {
    float lr;
    float weight_decay;
    float beta1;
    float beta2;
    float eps;
    float grad_clip;
    uint32_t steps;
    uint32_t bptt_steps;
    trfk_opt_t optimizer;
} trfk_train_opts_t;

typedef struct {
    float loss;
    float ponder_loss;
    float grad_norm;
    float mean_steps;
} trfk_train_res_t;

typedef struct {
    float mean_steps;
    float ponder_loss;
    uint32_t active_remaining;
} trfk_fwd_stats_t;

typedef struct trfk_model trfk_model_t;
typedef struct trfk_kv trfk_kv_t;

/* Validate config and allocate a model with 64-byte aligned weight and activation arenas. */
int trfk_model_create(const trfk_config_t* cfg, trfk_model_t** out);
void trfk_model_retain(trfk_model_t* m);
void trfk_model_release(trfk_model_t* m);
void trfk_model_free(trfk_model_t* m);
const trfk_config_t* trfk_model_config(const trfk_model_t* m);
size_t trfk_model_param_count(const trfk_model_t* m);

/* Allocate, truncate (O(1) rollback), reset, or free a KV cache for model m. */
int trfk_kv_create(const trfk_model_t* m, uint32_t max_seq_len, trfk_kv_t** out);
void trfk_kv_free(trfk_kv_t* kv);
uint32_t trfk_kv_length(const trfk_kv_t* kv);
uint32_t trfk_kv_max_seq(const trfk_kv_t* kv);
int trfk_kv_truncate(trfk_kv_t* kv, uint32_t new_len);
void trfk_kv_reset(trfk_kv_t* kv);

/* Run forward pass over tokens[0..seq_len-1]; writes last-token or full logits [seq_len, vocab] into out_logits.
 * If full_logits is 0, out_logits has length vocab_size (last token only). Zero heap allocations per call. */
int trfk_forward(trfk_model_t* m, const uint32_t* tokens, size_t seq_len,
                 trfk_kv_t* kv, uint32_t steps, int full_logits,
                 float* out_logits, trfk_fwd_stats_t* stats);

/* Single-token decode step writing vocab_size logits into out_logits with zero heap allocations. */
int trfk_step_into(trfk_model_t* m, uint32_t token, trfk_kv_t* kv, uint32_t steps,
                   float* out_logits, trfk_fwd_stats_t* stats);

/* Sample one token from logits[vocab_size] using temperature, top-k, top-p, min-p, and repeat penalty. */
uint32_t trfk_sample_token(const float* logits, uint32_t vocab_size,
                           const uint32_t* history, size_t hist_len,
                           const trfk_gen_opts_t* opts, uint64_t* rng_state);

/* Autoregressive generation from prompt[0..prompt_len-1] into out_tokens[0..max_tokens-1]. */
int trfk_generate(trfk_model_t* m, const uint32_t* prompt, size_t prompt_len,
                  trfk_kv_t* kv, const trfk_gen_opts_t* opts,
                  uint32_t* out_tokens, size_t* out_count, trfk_fwd_stats_t* stats);

/* Run one training step updating lm_head and straight-through tok_emb with AdamW or Frobenius-normalized Muon. */
int trfk_train_step(trfk_model_t* m, const uint32_t* input_tokens, const uint32_t* target_tokens,
                    size_t seq_len, const trfk_train_opts_t* opts, trfk_train_res_t* res);

/* Look up a named parameter tensor (e.g. "tok_emb", "lm_head", "norm_f", "loop.wq", "layers.0.wq"). */
int trfk_get_tensor(const trfk_model_t* m, const char* name, float** out_ptr, size_t* out_len);

/* Save/load binary checkpoint with CRC32 verification. */
int trfk_save(const trfk_model_t* m, const char* path);
int trfk_load(const char* path, trfk_model_t** out);

#define TRFK_ST_STRICT           1u
#define TRFK_ST_REJECT_EXTRA     2u
#define TRFK_ST_REJECT_NONFINITE 4u

/* Load matching f32/f16/bf16 tensors from a safetensors buffer with strict validation before writing. */
int trfk_load_safetensors_ex(trfk_model_t* m, const uint8_t* buf, size_t len,
                             unsigned flags, size_t* loaded_count);
int trfk_load_safetensors(trfk_model_t* m, const uint8_t* buf, size_t len, size_t* loaded_count);

#ifdef __cplusplus
}
#endif

#endif
