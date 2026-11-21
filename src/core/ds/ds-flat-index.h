#ifndef DS_FLAT_INDEX_H
#define DS_FLAT_INDEX_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(__aarch64__) && defined(__ARM_NEON) && !defined(__AARCH64EB__)
#include <arm_neon.h>
#define DYN_FX_NEON 1
#define DYN_FX_SHIFT 2
#elif defined(__SSE2__)
#include <emmintrin.h>
#define DYN_FX_SSE2 1
#define DYN_FX_SHIFT 0
#else
#define DYN_FX_SHIFT 0
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define DYN_FX_SLOTS 12u
#define DYN_FX_OVF 15u
#define DYN_FX_ALIGN 64u

/* One 64-byte probe group: ctrl[0..11] slot fingerprints (0 = empty), ctrl[12..14] zero, ctrl[15] overflow bits;
   idx[i] is the caller's entry number for slot i. */
typedef struct {
    uint8_t ctrl[16];
    uint32_t idx[DYN_FX_SLOTS];
} dyn_fx_group;

/* Key-agnostic open-addressing index from a 64-bit hash to a u32 entry number; the caller owns the memory and
   compares keys. gmask + 1 (a power of two) groups; used counts occupied slots. */
typedef struct {
    dyn_fx_group* g;
    void* raw;
    uint32_t gmask;
    uint32_t used;
} dyn_fx_t;

typedef struct {
    uint32_t g;
    uint32_t step;
} dyn_fx_probe;

static inline uint8_t dyn_fx_fp(uint64_t h)
{
    uint8_t f = (uint8_t)h;
    return (uint8_t)(f + (f == 0));
}

static inline uint8_t dyn_fx_ovf_bit(uint64_t h)
{
    return (uint8_t)(1u << ((h >> 8) & 7u));
}

/* Portable group match: bit i of the result is set when slot i's control byte equals b. */
static inline uint32_t dyn_fx_match_swar(const dyn_fx_group* g, uint8_t b)
{
    uint32_t out = 0;
    unsigned w;
    for (w = 0; w < 2; w++) {
        uint64_t x, z;
        memcpy(&x, g->ctrl + 8u * w, sizeof x);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
        x = __builtin_bswap64(x);
#endif
        x ^= 0x0101010101010101ULL * b;
        z = ~(((x & 0x7F7F7F7F7F7F7F7FULL) + 0x7F7F7F7F7F7F7F7FULL) | x | 0x7F7F7F7F7F7F7F7FULL);
        out |= (uint32_t)(((z >> 7) * 0x0102040810204080ULL) >> 56) << (8u * w);
    }
    return out & 0xFFFu;
}

/* The fastest match of this build (NEON, SSE2 or SWAR). Visit hits with dyn_fx_slot(m), then m &= m - 1. */
static inline uint64_t dyn_fx_match(const dyn_fx_group* g, uint8_t b)
{
#if defined(DYN_FX_NEON)
    uint8x16_t eq = vceqq_u8(vld1q_u8(g->ctrl), vdupq_n_u8(b));
    uint8x8_t nib = vshrn_n_u16(vreinterpretq_u16_u8(eq), 4);
    return vget_lane_u64(vreinterpret_u64_u8(nib), 0) & 0x888888888888ULL;
#elif defined(DYN_FX_SSE2)
    __m128i v = _mm_loadu_si128((const __m128i*)(const void*)g->ctrl);
    return (uint64_t)((unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(v, _mm_set1_epi8((char)b))) & 0xFFFu);
#else
    return dyn_fx_match_swar(g, b);
#endif
}

static inline uint32_t dyn_fx_slot(uint64_t m)
{
    return (uint32_t)__builtin_ctzll(m) >> DYN_FX_SHIFT;
}

/* Entries ngroups groups may hold (load 7/8), and the smallest power-of-two group count for n entries. */
static inline uint32_t dyn_fx_room(uint32_t ngroups)
{
    return (uint32_t)(((uint64_t)ngroups * DYN_FX_SLOTS * 7u) / 8u);
}

static inline uint32_t dyn_fx_groups_for(uint32_t n)
{
    uint32_t g = 1;
    while (dyn_fx_room(g) < n && g < (1u << 28))
        g <<= 1;
    return g;
}

/* Bytes the caller allocates for ngroups groups, alignment slack included. */
static inline size_t dyn_fx_raw_bytes(uint32_t ngroups)
{
    return (size_t)ngroups * sizeof(dyn_fx_group) + DYN_FX_ALIGN - 1u;
}

/* Empties every group. */
static inline void dyn_fx_reset(dyn_fx_t* x)
{
    memset(x->g, 0, (size_t)(x->gmask + 1u) * sizeof(dyn_fx_group));
    x->used = 0;
}

/* Adopts raw (dyn_fx_raw_bytes(ngroups) bytes) as an empty index of ngroups (a power of two) groups. */
static inline void dyn_fx_attach(dyn_fx_t* x, void* raw, uint32_t ngroups)
{
    uintptr_t a = ((uintptr_t)raw + DYN_FX_ALIGN - 1u) & ~(uintptr_t)(DYN_FX_ALIGN - 1u);
    x->raw = raw;
    x->g = (dyn_fx_group*)(void*)((char*)raw + (a - (uintptr_t)raw));
    x->gmask = ngroups - 1u;
    dyn_fx_reset(x);
}

static inline dyn_fx_probe dyn_fx_start(const dyn_fx_t* x, uint64_t h)
{
    dyn_fx_probe p;
    p.g = (uint32_t)(h >> 32) & x->gmask;
    p.step = 0;
    return p;
}

/* Moves p to the next group h may live in; 0 when the search is over. */
static inline int dyn_fx_next(const dyn_fx_t* x, dyn_fx_probe* p, uint64_t h)
{
    if (!(x->g[p->g].ctrl[DYN_FX_OVF] & dyn_fx_ovf_bit(h)) || p->step >= x->gmask)
        return 0;
    p->step++;
    p->g = (p->g + p->step) & x->gmask;
    return 1;
}

/* Adds entry e under h. The caller keeps used < dyn_fx_room(gmask + 1) before the call. */
static inline void dyn_fx_insert(dyn_fx_t* x, uint64_t h, uint32_t e)
{
    dyn_fx_probe p = dyn_fx_start(x, h);
    for (;;) {
        dyn_fx_group* g = &x->g[p.g];
        uint64_t m = dyn_fx_match(g, 0);
        if (m) {
            uint32_t s = dyn_fx_slot(m);
            g->ctrl[s] = dyn_fx_fp(h);
            g->idx[s] = e;
            x->used++;
            return;
        }
        g->ctrl[DYN_FX_OVF] |= dyn_fx_ovf_bit(h);
        p.step++;
        p.g = (p.g + p.step) & x->gmask;
    }
}

/* Frees slot s of group g; no tombstone is left (the overflow bits stay until dyn_fx_reset). */
static inline void dyn_fx_erase(dyn_fx_t* x, uint32_t g, uint32_t s)
{
    x->g[g].ctrl[s] = 0;
    x->used--;
}

#ifdef __cplusplus
}
#endif

#endif
