#ifndef AUDIOK_INT_H
#define AUDIOK_INT_H

#include "../dyn-audiok.h"
#include "../dyn-sigk.h"
#include "../dyn-harden.h"

#include <limits.h>
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#define AUDIOK_NEON 1
#elif defined(__AVX2__)
#include <immintrin.h>
#define AUDIOK_AVX2 1
#endif

static inline uint16_t ak_rd_u16le(const uint8_t* p)
{
    return (uint16_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8));
}

static inline uint16_t ak_rd_u16be(const uint8_t* p)
{
    return (uint16_t)(((uint32_t)p[0] << 8) | (uint32_t)p[1]);
}

static inline uint32_t ak_rd_u32le(const uint8_t* p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static inline uint32_t ak_rd_u32be(const uint8_t* p)
{
    return ((uint32_t)p[0] << 24)
        | ((uint32_t)p[1] << 16)
        | ((uint32_t)p[2] << 8)
        | (uint32_t)p[3];
}

static inline void ak_wr_u16le(uint8_t* p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static inline void ak_wr_u16be(uint8_t* p, uint16_t v)
{
    p[0] = (uint8_t)((v >> 8) & 0xFFu);
    p[1] = (uint8_t)(v & 0xFFu);
}

static inline void ak_wr_u32le(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline void ak_wr_u32be(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static inline int ak_alloc(size_t n, size_t sz, int zero, void** out)
{
    *out = NULL;
    if (n == 0 || sz == 0) return AUDIOK_ERR_INVAL;
    if (n > SIZE_MAX / sz) return AUDIOK_ERR_NOMEM;
    *out = zero ? calloc(n, sz) : malloc(n * sz);
    return *out ? AUDIOK_OK : AUDIOK_ERR_NOMEM;
}

static inline int ak_check_pcm_params(uint32_t rate, uint32_t ch, size_t frames)
{
    if (rate < AUDIOK_MIN_RATE || rate > AUDIOK_MAX_RATE || ch == 0 || ch > AUDIOK_MAX_CHANNELS)
        return AUDIOK_ERR_INVAL;
    if (frames > AUDIOK_MAX_FRAMES)
        return AUDIOK_ERR_LIMIT;
    if (frames > 0 && frames > SIZE_MAX / ch)
        return AUDIOK_ERR_NOMEM;
    return AUDIOK_OK;
}

static inline float ak_clamp_f32(double x)
{
    if (x > 1.0) return 1.0f;
    if (x < -1.0) return -1.0f;
    return (float)x;
}

typedef struct {
    uint8_t* data;
    size_t len;
    size_t cap;
} AkBuf;

static inline int akbuf_grow(AkBuf* b, size_t need)
{
    if (need <= b->cap) return AUDIOK_OK;
    size_t nc = b->cap ? b->cap : 4096u;
    while (nc < need) {
        if (nc > SIZE_MAX / 2u) return AUDIOK_ERR_NOMEM;
        nc *= 2u;
    }
    uint8_t* p = (uint8_t*)realloc(b->data, nc);
    if (!p) return AUDIOK_ERR_NOMEM;
    b->data = p;
    b->cap = nc;
    return AUDIOK_OK;
}

static inline int akbuf_append(AkBuf* b, const void* src, size_t n)
{
    if (n == 0) return AUDIOK_OK;
    if (b->len > SIZE_MAX - n) return AUDIOK_ERR_NOMEM;
    int rc = akbuf_grow(b, b->len + n);
    if (rc != AUDIOK_OK) return rc;
    memcpy(b->data + b->len, src, n);
    b->len += n;
    return AUDIOK_OK;
}

static inline int akbuf_u8(AkBuf* b, uint8_t v)
{
    return akbuf_append(b, &v, 1);
}

int audiok_mp3_probe(const uint8_t* buf, size_t len, audiok_info_t* info);
int audiok_mp3_decode(const uint8_t* buf, size_t len, audiok_pcm_t* pcm, audiok_info_t* info);
int audiok_mp3_encode(const audiok_pcm_t* pcm, const audiok_encode_opts_t* opts, uint8_t** out_buf, size_t* out_len);

int audiok_opus_probe(const uint8_t* buf, size_t len, audiok_info_t* info);
int audiok_opus_decode(const uint8_t* buf, size_t len, audiok_pcm_t* pcm, audiok_info_t* info);
int audiok_opus_encode(const audiok_pcm_t* pcm, const audiok_encode_opts_t* opts, uint8_t** out_buf, size_t* out_len);

#endif
