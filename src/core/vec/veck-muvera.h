#ifndef VECK_MUVERA_H
#define VECK_MUVERA_H

#include "veck-rerank.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DYN_MUVERA_MAX_REPS 64u
#define DYN_MUVERA_MAX_KSIM 10u
#define DYN_MUVERA_MAX_DIM  65536u

typedef struct {
    size_t dim;
    uint32_t reps;
    uint32_t k_sim;
    uint32_t proj_dim;
    uint64_t seed;
    int is_query;
    int fill_empty;
} dyn_muvera_opts_t;

/* Returns output vector length (reps * 2^k_sim * eff_proj), or 0 on invalid/overflowing opts. */
size_t dyn_vec_muvera_out_dim(const dyn_muvera_opts_t* opts);

/* MUVERA Fixed Dimensional Encoding (NeurIPS 2024): maps [n_vecs, dim] -> [out_dim] scaled by 1/sqrt(reps). */
int dyn_vec_muvera_encode(const float* vecs, size_t n_vecs, const dyn_muvera_opts_t* opts,
    float* out, dyn_vec_stop_fn stop, void* stop_arg);

#ifdef __cplusplus
}
#endif

#endif
