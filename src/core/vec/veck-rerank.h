#ifndef VECK_RERANK_H
#define VECK_RERANK_H

#include "veck.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef int (*dyn_vec_stop_fn)(void* arg);

/* Exact ColBERT/ColPali late interaction: sum_i max_j dot(q[i], d[j]) using SIMD dot_f32. */
int dyn_vec_maxsim(const float* q, size_t nq, const float* d, size_t nd, size_t dim,
    double* out_score, dyn_vec_stop_fn stop, void* stop_arg);

/* Computes maxSim(q, docs[doc_i]) for n_docs contiguous variable-length documents (lengths in doc_lens). */
int dyn_vec_maxsim_batch(const float* q, size_t nq, const float* docs, const uint32_t* doc_lens,
    size_t n_docs, size_t dim, float* out_scores, dyn_vec_stop_fn stop, void* stop_arg);

typedef struct {
    uint64_t id;
    double score;
} dyn_vec_rrf_hit_t;

/* Reciprocal Rank Fusion over n_lists ranked ID arrays (1-based rank, dedup within each list, deterministic id tie-break).
   weights may be NULL (all 1.0); limit == 0 keeps all unique IDs. */
int dyn_vec_rrf(const uint64_t* const* lists, const size_t* lens, size_t n_lists,
    const double* weights, double k, size_t limit,
    dyn_vec_rrf_hit_t** out_hits, size_t* out_len, dyn_vec_stop_fn stop, void* stop_arg);

#ifdef __cplusplus
}
#endif

#endif
