#ifndef IMGK_INT_H
#define IMGK_INT_H

#include "../dyn-imgk.h"
#include "../dyn-harden.h"
#include "../dyn-compress.h"
#include "../dyn-hash.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#define IMGK_NEON 1
#elif defined(__AVX2__)
#include <immintrin.h>
#define IMGK_AVX2 1
#endif

static inline uint16_t imgk_rd_u16le(const uint8_t* p)
{
    uint16_t v = 0;
    memcpy(&v, p, sizeof(v));
#if defined(__BYTE_ORDER__) && defined(__ORDER_BIG_ENDIAN__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    return (uint16_t)((v >> 8) | (v << 8));
#else
    return v;
#endif
}

static inline uint16_t imgk_rd_u16be(const uint8_t* p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline uint32_t imgk_rd_u32le(const uint8_t* p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static inline uint32_t imgk_rd_u32be(const uint8_t* p)
{
    return ((uint32_t)p[0] << 24)
        | ((uint32_t)p[1] << 16)
        | ((uint32_t)p[2] << 8)
        | (uint32_t)p[3];
}

static inline void imgk_wr_u16le(uint8_t* p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static inline void imgk_wr_u16be(uint8_t* p, uint16_t v)
{
    p[0] = (uint8_t)((v >> 8) & 0xFFu);
    p[1] = (uint8_t)(v & 0xFFu);
}

static inline void imgk_wr_u32le(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline void imgk_wr_u32be(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static inline int imgk_check_dims(uint32_t w, uint32_t h)
{
    if (w == 0 || h == 0)
        return IMGK_ERR_INVAL;
    if (w > IMGK_MAX_DIM || h > IMGK_MAX_DIM)
        return IMGK_ERR_LIMIT;
    if ((uint64_t)w * (uint64_t)h > (uint64_t)IMGK_MAX_PIXELS)
        return IMGK_ERR_LIMIT;
    return IMGK_OK;
}

static inline int imgk_alloc_bytes(size_t count, size_t elem_sz, int zero, void** out)
{
    *out = NULL;
    if (count == 0 || elem_sz == 0)
        return IMGK_ERR_INVAL;
    if (count > SIZE_MAX / elem_sz)
        return IMGK_ERR_NOMEM;
    *out = zero ? calloc(count, elem_sz) : malloc(count * elem_sz);
    return *out ? IMGK_OK : IMGK_ERR_NOMEM;
}

static inline uint8_t imgk_clamp_u8_int(int v)
{
    if (v < 0) return 0;
    if (v > 255) return 255;
    return (uint8_t)v;
}

static inline uint8_t imgk_clamp_u8_f64(double v)
{
    if (!(v > 0.0)) return 0;
    if (v >= 255.0) return 255;
    return (uint8_t)(v + 0.5);
}

int imgk_webp_probe(const uint8_t* buf, size_t len, imgk_meta_t* meta);
int imgk_webp_decode(const uint8_t* buf, size_t len, imgk_img_t* img_out, imgk_meta_t* meta_out);
int imgk_webp_encode(const imgk_img_t* img, const imgk_encode_opts_t* opts, uint8_t** out_buf, size_t* out_len);

int imgk_tiff_lzw_decode(const uint8_t* src, size_t src_len, uint8_t* dst, size_t dst_cap, size_t* out_len);
int imgk_tiff_lzw_encode(const uint8_t* src, size_t src_len, uint8_t** out_buf, size_t* out_len);

#endif
