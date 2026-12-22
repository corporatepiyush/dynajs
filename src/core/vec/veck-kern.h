#ifndef VECK_KERN_H
#define VECK_KERN_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define VK_BLOCK 32u

static inline void vk_interleave(const float* x, const uint32_t* rows, uint32_t first, uint32_t count, uint32_t dim,
    float* restrict out)
{
    uint32_t i, j;
    for (i = 0; i < count; i++) {
        const float* restrict row = x + (size_t)(rows ? rows[first + i] : first + i) * dim;
        for (j = 0; j < dim; j++)
            out[(size_t)j * VK_BLOCK + i] = row[j];
    }
    for (; i < VK_BLOCK; i++)
        for (j = 0; j < dim; j++)
            out[(size_t)j * VK_BLOCK + i] = 0;
}

static inline void vk_block_l2(const float* restrict x, const float* restrict blk, uint32_t dim, float* restrict out)
{
    float acc[VK_BLOCK] = { 0 };
    uint32_t i, j;
    for (j = 0; j < dim; j++) {
        float v = x[j];
        const float* c = blk + (size_t)j * VK_BLOCK;
        for (i = 0; i < VK_BLOCK; i++) {
            float t = v - c[i];
            acc[i] += t * t;
        }
    }
    memcpy(out, acc, sizeof acc);
}

static inline void vk_block_ndot(const float* restrict x, const float* restrict blk, uint32_t dim, float* restrict out)
{
    float acc[VK_BLOCK] = { 0 };
    uint32_t i, j;
    for (j = 0; j < dim; j++) {
        float v = x[j];
        const float* c = blk + (size_t)j * VK_BLOCK;
        for (i = 0; i < VK_BLOCK; i++)
            acc[i] -= v * c[i];
    }
    memcpy(out, acc, sizeof acc);
}

#endif
