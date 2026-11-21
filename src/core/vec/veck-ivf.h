#ifndef VECK_IVF_H
#define VECK_IVF_H

#include "veck.h"
#include "veck-pq.h"

/* IVF-PQ over a dyn_vec_t of kind DYN_VEC_IVFPQ, one call at a time per index; remove, find and free are dyn_vec_*.
   poll runs on the calling thread only; non-zero stops with DYN_VEC_EINTR and leaves the index unchanged. */
DYN_MUST_USE int dyn_vec_ivf_trained(const dyn_vec_t* v);

/* Checks all n rows; writes a malloc'd prepared training sample of *ns rows and the list count to pass to train.
   EFEW if n < max(nlist, 256); nlist is the index's, else dyn_vpq_default_nlist(n). May run beside a train. */
DYN_MUST_USE int dyn_vec_ivf_sample(const dyn_vec_t* v, const float* x, uint32_t n, float** sample, uint32_t* ns,
    uint32_t* nlist);

/* Once, all-or-nothing, on rows from dyn_vec_ivf_sample; t->seed is ignored (index seed), 0 niter/threads = default.
   ETRAINED if already trained, EFEW if ns < max(t->nlist, 256), EARG if t->nlist differs from the index's. */
DYN_MUST_USE int dyn_vec_ivf_train(dyn_vec_t* v, const dyn_vpq_train_t* t, const float* sample, uint32_t ns);

/* All-or-nothing batch of n rows: EUNTRAINED, EDUP (used, repeated or DYN_VEC_NOID id), ENONFINITE, EZERO, ERANGE
   (l2/ip |x| > 1e16), EFULL, ENOMEM, EINTR. Capacity may grow on a failed call. */
DYN_MUST_USE int dyn_vec_ivf_add(dyn_vec_t* v, const uint64_t* ids, const float* x, uint32_t n, unsigned threads,
    int (*poll)(void* ud), void* ud);

/* nprobe 0 = default, probing on until k live admitted rows are seen. With rerank the best max(ef, 4k)*factor are
   re-scored exactly. exact_fallback: a filter with card <= that pool (else max(ef, k)) or <= live/16 scans every id. */
DYN_MUST_USE int dyn_vec_ivf_search(dyn_vec_t* v, const float* q, uint32_t k, uint32_t ef, uint32_t nprobe,
    const dyn_vec_filter_t* f, dyn_vec_hit_t* out, uint32_t* nout);

/* Lists (configured while untrained; 0 = chosen by train), sub-quantizers and default probe count. */
void dyn_vec_ivf_shape(const dyn_vec_t* v, uint32_t* nlist, uint32_t* pq_m, uint32_t* nprobe);

/* Heap bytes of the model, the lists (at capacity) and the search scratch. */
uint64_t dyn_vec_ivf_bytes(const dyn_vec_t* v);

#endif
