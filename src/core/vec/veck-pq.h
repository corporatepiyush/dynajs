#ifndef VECK_PQ_H
#define VECK_PQ_H

#include <stddef.h>
#include <stdint.h>
#include "veck.h"
#include "veck-kmeans.h"

#define DYN_VPQ_KSUB 256u
#define DYN_VPQ_LANES 8u
#define DYN_VPQ_MAX_NLIST 65536u
#define DYN_VPQ_SUBSAMPLE 65536u
#define DYN_VPQ_COARSE_NITER 10u
#define DYN_VPQ_PQ_NITER 25u

enum { DYN_VPQ_OK = DYN_VKM_OK,
    DYN_VPQ_ENOMEM = DYN_VKM_ENOMEM,
    DYN_VPQ_EARG = DYN_VKM_EARG,
    DYN_VPQ_ERANGE = DYN_VKM_ERANGE,
    DYN_VPQ_EINTR = DYN_VKM_EINTR,
    DYN_VPQ_ETRAINED = -5,
    DYN_VPQ_EZERO = -6 };

/* IVF-PQ model, trained iff cent != NULL: nlist centroids in 32-lane blocks, 256 residual codewords per sub-vector s,
   which covers [s*dim/m, (s+1)*dim/m). metric is DYN_VEC_L2, DYN_VEC_COSINE or DYN_VEC_IP. */
typedef struct {
    uint32_t dim, metric, m, nlist;
    float* cent;
    float* books;
} dyn_vpq_t;

/* nlist in [1, 65536]; niter 0 = default (10 coarse, 25 PQ); threads 0 = auto.
   poll runs on the calling thread only; non-zero stops the call with DYN_VPQ_EINTR. */
typedef struct {
    uint32_t nlist, coarse_niter, pq_niter;
    uint64_t seed;
    unsigned threads;
    int (*poll)(void* ud);
    void* ud;
} dyn_vpq_train_t;

/* max(1, floor(min(4 sqrt n, n / 39))), at most 65536. */
uint32_t dyn_vpq_default_nlist(uint32_t n);

/* ceil(dim / 4) code bytes per vector. */
static inline uint32_t dyn_vpq_default_m(uint32_t dim)
{
    return dim / 4u + (dim % 4u != 0);
}

/* Fewest training rows for nlist lists: max(nlist, 256). */
static inline uint32_t dyn_vpq_min_rows(uint32_t nlist)
{
    return nlist > DYN_VPQ_KSUB ? nlist : DYN_VPQ_KSUB;
}

/* Rows to train on out of n: min(n, max(64 nlist, 65536)). */
uint32_t dyn_vpq_sample_size(uint32_t n, uint32_t nlist);

/* Writes ns <= n distinct row numbers of [0, n) in ascending order; deterministic for a seed. */
void dyn_vpq_sample_rows(uint32_t n, uint32_t ns, uint64_t seed, uint32_t* rows);

/* dim in [1, 65536], m in [1, dim] or 0 for the default; DYN_VPQ_EARG otherwise. Leaves q untrained. */
DYN_MUST_USE int dyn_vpq_init(dyn_vpq_t* q, uint32_t dim, uint32_t metric, uint32_t m);

void dyn_vpq_free(dyn_vpq_t* q);

/* Validates one vector into out (may be x): l2/ip need |x| <= 1e16 (ERANGE); cosine needs finite (ERANGE), non-zero
   (EZERO) input and writes it L2-normalized. train, encode and lut expect vectors in this form. */
DYN_MUST_USE int dyn_vpq_prepare(const dyn_vpq_t* q, const float* x, float* out);

/* Once, on ns >= max(nlist, 256) prepared rows. Same input and seed give the same bytes for any thread count.
   On error q is unchanged: ERANGE for a value not finite or above 1e16, ETRAINED if already trained. */
DYN_MUST_USE int dyn_vpq_train(dyn_vpq_t* q, const dyn_vpq_train_t* t, const float* x, uint32_t ns);

/* Trained q: nlist*dim centroid floats, then per sub-vector s its 256 codewords (word w at lo*256 + w*dsub). */
void dyn_vpq_export(const dyn_vpq_t* q, float* cent, float* books);

/* Sets an untrained q from that form: ERANGE unless every |centroid| <= 1e16 and |codeword| <= 2e16; ENOMEM. */
DYN_MUST_USE int dyn_vpq_import(dyn_vpq_t* q, uint32_t nlist, const float* cent, const float* books);

/* n prepared rows to lists[n] and codes[n*m]: nearest list by the metric, nearest codeword by l2, ties to the lower
   index. On error the outputs are unspecified. */
DYN_MUST_USE int dyn_vpq_encode(const dyn_vpq_t* q, const float* x, uint32_t n, uint32_t* lists, uint8_t* codes,
    unsigned threads, int (*poll)(void* ud), void* ud);

/* Trained q and list < nlist: writes the reconstructed vector, centroid + codewords. */
void dyn_vpq_decode(const dyn_vpq_t* q, uint32_t list, const uint8_t* code, float* out);

/* Trained q, prepared query: writes nlist rounded up to 32 distances to the centroids (squared l2, else -dot); the
   lanes past nlist are those of a zero centroid. */
void dyn_vpq_coarse(const dyn_vpq_t* q, const float* x, float* dist);

/* Trained q, list < nlist, prepared query: fills lut[m*256] (tmp holds dim floats) and returns the list's bias.
   For cosine and ip the table does not depend on the list. */
double dyn_vpq_lut(const dyn_vpq_t* q, const float* x, uint32_t list, float* tmp, float* lut);

/* The list's bias and in *from what table entries are computed against: the residual in tmp (l2), else x.
   For cosine and ip *from does not depend on the list. */
double dyn_vpq_from(const dyn_vpq_t* q, const float* x, uint32_t list, float* tmp, const float** from);

/* dyn_vpq_adc without a table: each entry is computed from from and the codeword, with the same bits. */
double dyn_vpq_direct(const dyn_vpq_t* q, const float* from, const uint8_t* code, double bias);

/* dyn_vpq_direct for DYN_VPQ_LANES codes at once, same bits. */
void dyn_vpq_direct_lanes(const dyn_vpq_t* q, const float* from, const uint8_t* const code[DYN_VPQ_LANES], double bias,
    double out[DYN_VPQ_LANES]);

/* Estimated distance of one code: bias plus the m table entries added in order (l2 squared, 1 - dot, or -dot). */
static inline double dyn_vpq_adc(const float* restrict lut, uint32_t m, const uint8_t* restrict code, double bias)
{
    double s = bias;
    uint32_t i;
    for (i = 0; i < m; i++)
        s += (double)lut[(size_t)i * DYN_VPQ_KSUB + code[i]];
    return s;
}

#endif
