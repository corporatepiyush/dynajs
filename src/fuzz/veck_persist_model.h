#ifndef VECK_PERSIST_MODEL_H
#define VECK_PERSIST_MODEL_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "../core/dyn-hash.h"
#include "../core/dyn-persist.h"

#define VP_HEAD DYN_PERSIST_SUPER
#define VP_TABLE (DYN_PERSIST_SUPER + DYN_PERSIST_HDR)

typedef struct {
    size_t entry;
    uint64_t off, len;
    uint32_t kind, elem;
} vp_sec;

static inline uint32_t vp_get32(const uint8_t* p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static inline uint64_t vp_get64(const uint8_t* p)
{
    uint64_t v;
    memcpy(&v, p, 8);
    return v;
}

static inline void vp_set32(uint8_t* p, uint32_t v)
{
    memcpy(p, &v, 4);
}

static inline void vp_set64(uint8_t* p, uint64_t v)
{
    memcpy(p, &v, 8);
}

static inline uint32_t vp_count(const uint8_t* b, size_t n)
{
    uint32_t ns;
    if (n < VP_TABLE)
        return 0;
    ns = vp_get32(b + VP_HEAD + 24);
    return ns <= (n - VP_TABLE) / DYN_PERSIST_SEC ? ns : 0;
}

static inline int vp_at(const uint8_t* b, size_t n, uint32_t i, vp_sec* s)
{
    if (i >= vp_count(b, n))
        return 0;
    s->entry = VP_TABLE + (size_t)i * DYN_PERSIST_SEC;
    s->kind = vp_get32(b + s->entry);
    s->elem = vp_get32(b + s->entry + 8);
    s->off = vp_get64(b + s->entry + 16);
    s->len = vp_get64(b + s->entry + 24);
    return s->off <= n && s->len <= n - s->off;
}

static inline int vp_find(const uint8_t* b, size_t n, uint32_t kind, vp_sec* s)
{
    uint32_t i, ns = vp_count(b, n);
    for (i = 0; i < ns; i++)
        if (vp_at(b, n, i, s) && s->kind == kind)
            return 1;
    return 0;
}

static inline void vp_reseal(uint8_t* b, size_t n)
{
    uint32_t i, ns = vp_count(b, n);
    vp_sec s;
    if (n < VP_TABLE)
        return;
    for (i = 0; i < ns; i++)
        if (vp_at(b, n, i, &s))
            vp_set32(b + s.entry + 32, dyn_crc32c(b + s.off, (size_t)s.len));
    vp_set32(b + VP_HEAD + 128, 0);
    vp_set32(b + VP_HEAD + 128, dyn_crc32c(b + VP_HEAD, DYN_PERSIST_HDR + (size_t)ns * DYN_PERSIST_SEC));
}

#endif
