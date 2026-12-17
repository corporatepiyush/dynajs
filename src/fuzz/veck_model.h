#ifndef VECK_MODEL_H
#define VECK_MODEL_H

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "../core/dyn-prng.h"
#include "../core/vec/veck-kmeans.h"
#include "core/dyn-sat.h"

static inline float vkm_ref_dist(const float* v, const float* c, uint32_t dim, int sph)
{
    float s = 0;
    uint32_t j;
    for (j = 0; j < dim; j++) {
        if (sph) {
            s -= v[j] * c[j];
        } else {
            float t = v[j] - c[j];
            s += t * t;
        }
    }
    return s;
}

static inline uint32_t vkm_ref_nearest(const float* v, const float* cent, uint32_t k, uint32_t dim, int sph)
{
    uint32_t c, best = 0;
    float bd = vkm_ref_dist(v, cent, dim, sph);
    for (c = 1; c < k; c++) {
        float d = vkm_ref_dist(v, cent + (size_t)c * dim, dim, sph);
        if (d < bd) {
            bd = d;
            best = c;
        }
    }
    return best;
}

static inline void vkm_ref_unit(float* c, uint32_t dim)
{
    double s = 0, inv;
    uint32_t j;
    for (j = 0; j < dim; j++)
        s += (double)c[j] * (double)c[j];
    if (s == 0)
        return;
    inv = 1.0 / sqrt(s);
    for (j = 0; j < dim; j++)
        c[j] = (float)((double)c[j] * inv);
}

static inline const float* vkm_ref_row(const float* x, const uint32_t* rows, uint32_t i, uint32_t dim)
{
    return x + (size_t)(rows ? rows[i] : i) * dim;
}

static inline uint32_t vkm_ref_pass(const dyn_vkm_params_t* p, const float* x, const uint32_t* rows, uint32_t n,
    const float* cent, uint32_t* assign)
{
    uint32_t i, changed = 0;
    for (i = 0; i < n; i++) {
        uint32_t best = vkm_ref_nearest(vkm_ref_row(x, rows, i, p->dim), cent, p->k, p->dim, p->spherical);
        changed += assign[i] != best;
        assign[i] = best;
    }
    return changed;
}

static inline float vkm_ref_clamp(float v)
{
    return fabsf(v) > DYN_VKM_MAX_ABS ? copysignf(DYN_VKM_MAX_ABS, v) : v;
}

static inline uint32_t vkm_ref_update(const dyn_vkm_params_t* p, const float* x, const uint32_t* rows, uint32_t n,
    float* cent, const uint32_t* assign, double* sum, uint32_t* count)
{
    uint32_t i, c, o, j, dim = p->dim, splits = 0;
    memset(sum, 0, (size_t)p->k * dim * sizeof(double));
    memset(count, 0, (size_t)p->k * sizeof(uint32_t));
    for (i = 0; i < n; i++) {
        count[assign[i]]++;
        for (j = 0; j < dim; j++)
            sum[(size_t)assign[i] * dim + j] += (double)vkm_ref_row(x, rows, i, dim)[j];
    }
    for (c = 0; c < p->k; c++) {
        const double* s = sum + (size_t)c * dim;
        double q = 0, scale;
        if (!count[c])
            continue;
        for (j = 0; j < dim; j++)
            q += s[j] * s[j];
        if (p->spherical && q == 0)
            continue;
        scale = p->spherical ? 1.0 / sqrt(q) : 1.0 / (double)count[c];
        for (j = 0; j < dim; j++)
            cent[(size_t)c * dim + j] = (float)(s[j] * scale);
    }
    for (c = 0; c < p->k; c++) {
        uint32_t big = 0;
        if (count[c])
            continue;
        for (o = 0; o < p->k; o++)
            if (count[o] > count[big])
                big = o;
        for (j = 0; j < dim; j++) {
            float v = cent[(size_t)big * dim + j], e = j % 2 ? -1.0f / 1024.0f : 1.0f / 1024.0f;
            cent[(size_t)c * dim + j] = vkm_ref_clamp(v * (1.0f + e));
            cent[(size_t)big * dim + j] = vkm_ref_clamp(v * (1.0f - e));
        }
        if (p->spherical) {
            vkm_ref_unit(cent + (size_t)c * dim, dim);
            vkm_ref_unit(cent + (size_t)big * dim, dim);
        }
        count[c] = count[big] / 2;
        count[big] -= count[c];
        splits++;
    }
    return splits;
}

static inline int vkm_ref_train(const dyn_vkm_params_t* p, const float* x, const uint32_t* rows, uint32_t n,
    float* cent, uint32_t* assign, uint32_t* splits)
{
    double* sum = (double*)malloc(dyn_sat_mul3(p->k, p->dim, sizeof(double)));
    uint32_t* count = (uint32_t*)malloc((size_t)p->k * sizeof(uint32_t));
    uint32_t* perm = (uint32_t*)malloc((size_t)n * sizeof(uint32_t));
    uint64_t rng = p->seed;
    uint32_t i, c, it;
    int passes = 0;
    if (!sum || !count || !perm)
        abort();
    for (i = 0; i < n; i++) {
        perm[i] = i;
        assign[i] = UINT32_MAX;
    }
    for (c = 0; c < p->k; c++) {
        uint32_t j = c + (uint32_t)(dyn_splitmix64(&rng) % (n - c)), pick = perm[j];
        perm[j] = perm[c];
        perm[c] = pick;
        memcpy(cent + (size_t)c * p->dim, vkm_ref_row(x, rows, pick, p->dim), (size_t)p->dim * sizeof(float));
        if (p->spherical)
            vkm_ref_unit(cent + (size_t)c * p->dim, p->dim);
    }
    if (splits)
        *splits = 0;
    for (it = 0; it < p->niter; it++) {
        passes++;
        if (!vkm_ref_pass(p, x, rows, n, cent, assign))
            break;
        i = vkm_ref_update(p, x, rows, n, cent, assign, sum, count);
        if (splits)
            *splits += i;
    }
    if (it == p->niter) {
        passes++;
        (void)vkm_ref_pass(p, x, rows, n, cent, assign);
    }
    free(sum);
    free(count);
    free(perm);
    return passes;
}

#endif
