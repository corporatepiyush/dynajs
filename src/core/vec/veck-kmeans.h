#ifndef VECK_KMEANS_H
#define VECK_KMEANS_H

#include <stddef.h>
#include <stdint.h>
#include "../dyn-harden.h"

#define DYN_VKM_MAX_K 65536u
#define DYN_VKM_MAX_DIM 65536u
#define DYN_VKM_MAX_N 0x7FFFFFF0u
#define DYN_VKM_MAX_ABS 1e16f

enum { DYN_VKM_OK = 0,
    DYN_VKM_ENOMEM = -1,
    DYN_VKM_EARG = -2,
    DYN_VKM_ERANGE = -3,
    DYN_VKM_EINTR = -4 };

/* k, dim in [1, 65536]; niter >= 1; spherical = max dot with unit centroids, else min squared l2; threads 0 = auto.
   poll runs on the calling thread only; non-zero stops with DYN_VKM_EINTR. */
typedef struct {
    uint32_t dim, k, niter;
    uint64_t seed;
    int spherical;
    unsigned threads;
    int (*poll)(void* ud);
    void* ud;
} dyn_vkm_params_t;

/* Lloyd k-means over n >= k rows x[rows ? rows[i] : i]; same input and seed give the same bytes for any thread count.
   Writes k*dim centroids and n labels (assign may be NULL) only on DYN_VKM_OK; values must be finite, |v| <= 1e16. */
DYN_MUST_USE int dyn_vkm_train(const dyn_vkm_params_t* p, const float* x, const uint32_t* rows, uint32_t n,
    float* centroids, uint32_t* assign);

#endif
