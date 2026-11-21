#ifndef DYN_TEXTK_INT_H
#define DYN_TEXTK_INT_H

#include "textk.h"
#include "../dyn-hash.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define TK_UCD_BLK 128u
#define TK_UCD_NIDX 8704u
#define TK_NONE 0xFFFFFFFFu
#define TK_DENSE_MIN 32u

extern const uint16_t textk_ucd_idx[TK_UCD_NIDX];
extern const uint8_t textk_ucd_blk[];

#define TK_NORM_NIDX 8704u
#define TK_NI_NFD 0x100u
#define TK_NI_NFKD 0x200u
#define TK_NI_LOWER 0x4000u
#define TK_SBASE 0xAC00u
#define TK_SCOUNT 11172u

extern const uint16_t textk_norm_idx[TK_NORM_NIDX];
extern const uint16_t textk_norm_blk[];
extern const uint16_t textk_dec_idx[TK_NORM_NIDX];
extern const uint16_t textk_dec_blk[];
extern const uint16_t textk_dec_coff[];
extern const uint16_t textk_dec_koff[];
extern const uint8_t textk_dec_clen[];
extern const uint8_t textk_dec_klen[];
extern const uint16_t textk_dec_pool[];
extern const uint64_t textk_comp_key[961];
extern const uint32_t textk_comp_val[961];
extern const uint32_t textk_lc_cp[1488];
extern const uint32_t textk_lc_to[1488];
extern const uint16_t textk_gcb_idx[TK_NORM_NIDX];
extern const uint8_t textk_gcb_blk[];

size_t tk_decompose(uint32_t cp, int compat, uint32_t* out);

void* dyn_tk_malloc(size_t n);
void* dyn_tk_realloc(void* p, size_t n);
void dyn_tk_free(void* p);

static inline uint8_t tk_cls(uint32_t cp)
{
    if (cp < TK_UCD_BLK)
        return textk_ucd_blk[cp];
    if (cp >= 0x110000u)
        return DYN_TK_GC_CN;
    return textk_ucd_blk[((uint32_t)textk_ucd_idx[cp >> 7] << 7) | (cp & 127u)];
}

static inline uint16_t tk_ninfo(uint32_t cp)
{
    if (cp < TK_UCD_BLK)
        return textk_norm_blk[cp];
    if (cp >= 0x110000u)
        return 0;
    return textk_norm_blk[((uint32_t)textk_norm_idx[cp >> 7] << 7) | (cp & 127u)];
}

static inline uint8_t tk_gcbv(uint32_t cp)
{
    if (cp >= 0x110000u)
        return 0;
    return textk_gcb_blk[((uint32_t)textk_gcb_idx[cp >> 7] << 7) | (cp & 127u)];
}

static inline unsigned tk_dec_rec(uint32_t cp)
{
    if (cp >= 0x110000u)
        return 0;
    return textk_dec_blk[((uint32_t)textk_dec_idx[cp >> 7] << 7) | (cp & 127u)];
}

static inline uint64_t tk_load64(const uint8_t* p)
{
    uint64_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

static inline uint64_t tk_hash(uint64_t seed, const uint8_t* p, size_t n)
{
    return dyn_hash_key64(seed, p, n);
}

typedef struct {
    uint32_t hash;
    uint8_t klen;
    uint8_t nt;
    uint8_t key[24];
    uint32_t ids[8];
} tk_slot_t;

_Static_assert(sizeof(tk_slot_t) == 64, "a cache slot is one 64-byte line");

struct dyn_tk_vocab {
    _Atomic uint32_t refs;
    int pattern;
    uint32_t size;
    uint32_t nrank;
    uint32_t maxlen;
    uint8_t* blob;
    size_t bloblen;
    uint32_t* off;
    uint16_t* len;
    uint32_t* slots;
    uint32_t mask;
    uint64_t seed;
    uint32_t byte_id[256];
    uint32_t nsp;
    uint32_t* sp_id;
    uint32_t* sp_off;
    uint16_t* sp_len;
    uint8_t sp_fb[256];
};

struct dyn_tk_enc {
    const struct dyn_tk_vocab* v;
    tk_slot_t* cache;
    uint32_t cache_mask;
    uint32_t* tmp;
    size_t tmpcap;
    uint32_t* big;
    size_t bigcap;
    uint64_t* heap;
    size_t heapcap;
    uint32_t large_min;
    size_t hit_off;
    size_t hit_idx;
};

typedef struct {
    const uint8_t* pat;
    size_t plen;
    const uint8_t* content;
    size_t clen;
    size_t run_min;
} tk_rep_t;

int tk_nz_transform(const uint8_t* s, size_t n, const uint32_t* cp, const int32_t* ch, size_t nt, int want, dyn_tk_nstr_t* out);
int tk_nz_prepend(const uint8_t* pre, size_t pn, const uint8_t* s, size_t n, int want, dyn_tk_nstr_t* out);
int tk_nz_strip(const uint8_t* s, size_t n, int left, int right, int want, dyn_tk_nstr_t* out);
int tk_nz_replace(const tk_rep_t* r, const uint8_t* s, size_t n, int want, dyn_tk_nstr_t* out);

uint32_t tk_lookup(const struct dyn_tk_vocab* v, const uint8_t* p, size_t n);
int tk_b64decode(const uint8_t* p, size_t n, uint8_t* out, size_t* outn);

#endif
