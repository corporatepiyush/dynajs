#ifndef DYN_TENSORK_NN_H
#define DYN_TENSORK_NN_H

#include "tensork.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Row-major f32 kernels of one ISA tier: any pointer alignment, n >= 0, out may alias in.
   vexp 3 ulp, erf-gelu 2e-7 absolute, softmax a -Inf row = zeros, layernorm out = (x+res+bias) normalised. */
typedef struct tk_ops {
    const char* name;
    unsigned lanes;
    void (*vexp)(float* out, const float* in, size_t n);
    void (*gelu_erf)(float* out, const float* in, size_t n);
    void (*gelu_tanh)(float* out, const float* in, size_t n);
    void (*bias_gelu)(float* x, const float* bias, size_t rows, size_t n, int tanh_form);
    void (*add_bias)(float* x, const float* bias, size_t rows, size_t n);
    float (*rowmax)(const float* x, size_t n);
    float (*expsum)(float* out, const float* in, size_t n, float shift);
    void (*scale)(float* x, size_t n, float a);
    void (*softmax)(float* out, const float* in, size_t rows, size_t n);
    void (*layernorm)(float* out, const float* x, const float* res, const float* bias, const float* gamma, const float* beta, size_t rows, size_t n, float eps);
    void (*rmsnorm)(float* out, const float* x, const float* gamma, size_t rows, size_t n, float eps);
    void (*l2norm)(float* x, size_t rows, size_t n, float eps);
} tk_ops_t;

/* The ops of the ISA behind a kernel tier (TK_T_*), NULL when this CPU cannot run it; tk_ops_best is the fastest. */
const tk_ops_t* tk_ops_tier(int tier);
const tk_ops_t* tk_ops_best(void);

/* softmax over [rows, n] with an optional per-column keep mask (0 = masked to -Inf); out may alias in. */
void tk_softmax_masked(const tk_ops_t* ops, float* out, const float* in, size_t rows, size_t n, const uint8_t* keep);

typedef struct {
    const float *q, *k, *v;
    float* o;
    size_t ldq, ldk, ldv, ldo, nq, nk, dh;
    float scale;
    const uint8_t* keep;
} tk_attn_t;

/* o = softmax(scale * q k^T over kept keys) v for one head, tiled with online softmax: O(1) scratch (stack), no allocation.
   A query with no kept key gets zeros; TK_EINVAL on a null pointer, ld < dh or dh == 0 with work to do. */
int tk_attention(const tk_kern_t* kern, const tk_ops_t* ops, const tk_attn_t* a);

/* out[h] = sum_t keep[t] x[t,h] / max(sum keep, 1e-9) (keep NULL = all ones); zeros when nothing is kept. */
void tk_pool_mean(const tk_kern_t* kern, float* out, const float* x, size_t ldx, size_t rows, size_t h, const uint8_t* keep);

#define TK_ST_MAX_HEADER 100000000u
#define TK_ST_MAX_TENSORS 1048576u
#define TK_ST_MAX_NAME 4096u

enum {
    TK_ST_E_SHORT = -100,
    TK_ST_E_HEADER_SIZE = -101,
    TK_ST_E_JSON = -102,
    TK_ST_E_KEY = -103,
    TK_ST_E_DTYPE = -104,
    TK_ST_E_SHAPE = -105,
    TK_ST_E_OFFSETS = -106,
    TK_ST_E_LAYOUT = -107,
    TK_ST_E_DUPLICATE = -108,
    TK_ST_E_NAME = -109,
    TK_ST_E_METADATA = -110,
    TK_ST_E_COUNT = -111,
    TK_ST_E_TRAILING = -112,
    TK_ST_E_SIZE = -113
};

typedef enum {
    TK_ST_BOOL = 1, TK_ST_U8, TK_ST_I8, TK_ST_F8_E5M2, TK_ST_F8_E4M3, TK_ST_I16, TK_ST_U16, TK_ST_F16, TK_ST_BF16,
    TK_ST_I32, TK_ST_U32, TK_ST_F32, TK_ST_F64, TK_ST_I64, TK_ST_U64
} tk_st_dtype_t;

typedef struct {
    const char* name;
    size_t name_len;
    int dtype, ndim;
    uint64_t shape[TK_MAXDIM];
    uint64_t begin, end;
} tk_st_tensor_t;

typedef struct tk_st tk_st_t;

/* Parses and validates an image (8-byte LE header size, JSON header, tensors tiling the data exactly); buf must outlive the result.
   0 or a TK_ST_E_* / TK_ENOMEM code; unknown keys, duplicates, NUL, holes, overlaps and rank > 8 are errors. */
int tk_st_parse(const uint8_t* buf, size_t len, tk_st_t** out);
void tk_st_free(tk_st_t* st);
const char* tk_st_strerror(int rc);
size_t tk_st_count(const tk_st_t* st);
/* Tensors in file-offset order (by begin, then end). */
const tk_st_tensor_t* tk_st_at(const tk_st_t* st, size_t i);
const tk_st_tensor_t* tk_st_find(const tk_st_t* st, const char* name, size_t name_len);
/* Bytes of tensor t inside the image passed to tk_st_parse. */
const uint8_t* tk_st_data(const tk_st_t* st, const tk_st_tensor_t* t);
size_t tk_st_meta_count(const tk_st_t* st);
int tk_st_meta_at(const tk_st_t* st, size_t i, const char** key, size_t* klen, const char** val, size_t* vlen);
/* Element size in bytes of a tk_st_dtype_t (0 unknown) and its safetensors spelling. */
size_t tk_st_dtype_size(int dtype);
const char* tk_st_dtype_name(int dtype);

typedef struct tk_st_file tk_st_file_t;

/* Maps (copy 0, read-only) or reads (copy 1, 64-byte aligned) a regular file and parses it; *err gets errno on TK_EINVAL.
   The mapping must not be truncated while in use. */
int tk_st_file_open(const char* path, int copy, tk_st_file_t** out, int* err);
tk_st_file_t* tk_st_file_retain(tk_st_file_t* f);
void tk_st_file_release(tk_st_file_t* f);
const tk_st_t* tk_st_file_st(const tk_st_file_t* f);
const uint8_t* tk_st_file_bytes(const tk_st_file_t* f, size_t* len);

#define TK_BERT_MAX_LAYERS 1024u
#define TK_BERT_MAX_HIDDEN 16384u
#define TK_BERT_MAX_INTER 65536u
#define TK_BERT_CHUNK_TOKENS 1024u
#define TK_BERT_MAX_LABELS 4096u

typedef struct {
    unsigned layers, hidden, heads, inter, vocab, max_pos, type_vocab;
    float eps;
    int tanh_gelu;
} tk_bert_cfg_t;

/* A row-major weight: TK_F32, TK_F16, TK_BF16, or TK_Q8_0 and TK_Q4_0 for projections (cols a multiple of 32). */
typedef struct {
    const void* data;
    int dtype;
} tk_bert_mat_t;

typedef struct {
    tk_bert_mat_t q, k, v, o, up, down;
    const float *bq, *bk, *bv, *bo, *bup, *bdown, *ln1_g, *ln1_b, *ln2_g, *ln2_b;
} tk_bert_layer_t;

/* Sequence classifier, f32/f16/bf16 [out, in]: logits = classifier * tanh(pooler * first token); labels 0 = no head. */
typedef struct {
    tk_bert_mat_t pooler, classifier;
    const float *pooler_b, *classifier_b;
    unsigned labels;
} tk_bert_head_t;

/* Projections are [out, in]; tables are word [vocab, hidden], pos [max_pos, hidden], type [type_vocab, hidden]. */
typedef struct {
    tk_bert_cfg_t cfg;
    tk_bert_mat_t word, pos, type;
    const float *emb_g, *emb_b;
    const tk_bert_layer_t* layer;
    tk_bert_head_t head;
} tk_bert_weights_t;

typedef struct tk_bert tk_bert_t;

/* Validates the config and keeps pointers into w, which must outlive the encoder; TK_EINVAL or TK_ENOMEM. */
int tk_bert_new(const tk_bert_weights_t* w, tk_bert_t** out);
void tk_bert_free(tk_bert_t* b);
/* Embeds batch sequences of seq ids into out[batch, hidden]: pooling 0 = masked mean, 1 = first token; mask 0 hides a key.
   TK_ERANGE bad id, TK_EINVAL seq > max_pos, TK_EBUSY a call is running; warm calls allocate nothing. */
int tk_bert_embed(tk_bert_t* b, const tk_opts_t* o, const uint32_t* ids, const uint32_t* types, const uint8_t* mask, size_t batch, size_t seq, int pooling, int normalize, float* out);
/* Classifies batch sequences into out[batch, labels] (activation 0 = logits, 1 = sigmoid); codes as tk_bert_embed,
   and TK_EINVAL without a head or on another activation. */
int tk_bert_score(tk_bert_t* b, const tk_opts_t* o, const uint32_t* ids, const uint32_t* types, const uint8_t* mask, size_t batch, size_t seq, int activation, float* out);
/* Bytes of owned work memory right now (activation arena + gemm scratch). */
size_t tk_bert_work_bytes(const tk_bert_t* b);

#ifdef __cplusplus
}
#endif

#endif
