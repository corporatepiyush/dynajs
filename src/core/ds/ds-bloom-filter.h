#ifndef DS_BLOOM_FILTER_H
#define DS_BLOOM_FILTER_H

#include <stddef.h>
#include <stdint.h>
#include "ds-common.h"
#include "ds-typed.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DYN_BLOOM_MAX_BITS (1u << 30)
#define DYN_BLOOM_MAX_HASHES 32
#define DYN_BLOOM_HASH_LEGACY 0
#define DYN_BLOOM_HASH_XXH 1

typedef struct {
    uint64_t* words;
    uint32_t nbits;
    uint32_t nwords;
    uint32_t k;
    uint32_t hash;
    uint64_t seed;
} dyn_bloom_t;

/* hash XXH: h1 = xxh64(key, seed); LEGACY: the unseeded FNV pair of old records (seed ignored). 0, or -1 on a bad
   size (nbits 1..2^30, k 1..32) or allocation failure. */
int dyn_bloom_init(dyn_bloom_t* b, uint32_t nbits, uint32_t k, uint32_t hash, uint64_t seed);

void dyn_bloom_free(dyn_bloom_t* b);

void dyn_bloom_add(dyn_bloom_t* b, const void* key, size_t n);

int dyn_bloom_may_contain(const dyn_bloom_t* b, const void* key, size_t n);

/* may_contain in two halves: the hashes of a key serve every filter with the same hash kind and seed. */
void dyn_bloom_hashes(const dyn_bloom_t* b, const void* key, size_t n, uint64_t* h1, uint64_t* h2);
int dyn_bloom_test_hashes(const dyn_bloom_t* b, uint64_t h1, uint64_t h2);

/* Key i = buf[off[i]..off[i+1]) for i < n; has_many writes 1 or 0 per key. */
void dyn_bloom_add_many(dyn_bloom_t* b, const uint8_t* buf, const uint32_t* off, uint32_t n);
void dyn_bloom_has_many(const dyn_bloom_t* b, const uint8_t* buf, const uint32_t* off, uint32_t n, uint8_t* out);

/* Word OR of src into dst; 0, -1 when bits or hashes differ, -2 when hash kind or seed differ. */
int dyn_bloom_merge(dyn_bloom_t* dst, const dyn_bloom_t* src);

/* 1 when size, hashes, hash kind, seed and every word are equal. */
int dyn_bloom_equals(const dyn_bloom_t* a, const dyn_bloom_t* b);

void dyn_bloom_clear(dyn_bloom_t* b);

/* dst becomes an independent copy of src; 0, or -1 on allocation failure (dst untouched). */
int dyn_bloom_clone(dyn_bloom_t* dst, const dyn_bloom_t* src);

/* Native bytes: the struct plus 8 per word. */
uint64_t dyn_bloom_bytes(const dyn_bloom_t* b);

/* Number of set bits. */
uint64_t dyn_bloom_popcount(const dyn_bloom_t* b);

/* Writes set-bit indices, ascending, from the start-th into t; returns the count written. */
uint32_t dyn_bloom_copy_into(const dyn_bloom_t* b, uint64_t start, const dyn_tview_t* t);

/* Record body: SEEDED marker, bits, hashes, hash kind, seed, words (raw or sparse); 0, or -1 when the sink fails. */
int dyn_bloom_encode(const dyn_bloom_t* b, const dyn_ds_sink* s);

/* Reads a seeded or legacy body into an uninitialised b; 0, -1 malformed, -2 allocation failure. */
int dyn_bloom_decode(dyn_bloom_t* b, const dyn_ds_source* s);

#ifdef __cplusplus
}
#endif

#endif
