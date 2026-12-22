#ifndef DS_CUCKOO_FILTER_H
#define DS_CUCKOO_FILTER_H

#include <stddef.h>
#include <stdint.h>
#include "ds-common.h"
#include "ds-typed.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DYN_CUCKOO_SLOTS 4
#define DYN_CUCKOO_MAX_KICKS 500
#define DYN_CUCKOO_MAX_CAPACITY (1u << 26)
#define DYN_CUCKOO_LEGACY_SEED (DYN_DS_FIXED_SEED ^ 0xCFu)

typedef struct {
    uint16_t* t;
    uint32_t nb, mask;
    uint32_t count;
    uint16_t victim_fp;
    uint32_t victim_i;
    int has_victim;
    uint64_t rng;
    uint64_t seed;
} dyn_cuckoo_t;

/* Bucket index and 16-bit fingerprint of a key: xxh64(key, seed), low bits index, top 16 bits fingerprint (0 -> 1). */
void dyn_cuckoo_hash(const dyn_cuckoo_t* c, const char* k, size_t n, uint32_t* i, uint16_t* fp);

/* 1 inserted (the last may park in the one-entry victim stash), 0 full: the stash is taken. */
int dyn_cuckoo_insert(dyn_cuckoo_t* c, uint32_t i, uint16_t fp);

int dyn_cuckoo_contains(const dyn_cuckoo_t* c, uint32_t i, uint16_t fp);

/* Removes one copy of the fingerprint from either bucket or the stash; 1, or 0 when none matches. */
int dyn_cuckoo_delete(dyn_cuckoo_t* c, uint32_t i, uint16_t fp);

/* Buckets (a power of two) holding cap keys at <= 95% load; cap 1..2^26. */
uint32_t dyn_cuckoo_buckets_for(uint32_t cap);

/* Legacy layout: dyn_cuckoo_init_seeded with DYN_CUCKOO_LEGACY_SEED. */
int dyn_cuckoo_init(dyn_cuckoo_t* c, uint32_t nb);

/* nb must be a power of two; the eviction order is a function of the seed. 0, or -1 on allocation failure. */
int dyn_cuckoo_init_seeded(dyn_cuckoo_t* c, uint32_t nb, uint64_t seed);

void dyn_cuckoo_free(dyn_cuckoo_t* c);

/* Key i = buf[off[i]..off[i+1]). add_many inserts in order and stops at the first full insert: returns the count added. */
uint32_t dyn_cuckoo_add_many(dyn_cuckoo_t* c, const uint8_t* buf, const uint32_t* off, uint32_t n);
void dyn_cuckoo_has_many(const dyn_cuckoo_t* c, const uint8_t* buf, const uint32_t* off, uint32_t n, uint8_t* out);
uint32_t dyn_cuckoo_delete_many(dyn_cuckoo_t* c, const uint8_t* buf, const uint32_t* off, uint32_t n);

/* 1 when buckets, seed, count, stash and every slot are equal. */
int dyn_cuckoo_equals(const dyn_cuckoo_t* a, const dyn_cuckoo_t* b);

void dyn_cuckoo_clear(dyn_cuckoo_t* c);

/* dst becomes an independent copy (eviction state included); 0, or -1 on allocation failure (dst untouched). */
int dyn_cuckoo_clone(dyn_cuckoo_t* dst, const dyn_cuckoo_t* src);

/* Native bytes: the struct plus 2 per slot. */
uint64_t dyn_cuckoo_bytes(const dyn_cuckoo_t* c);

/* Writes slot fingerprints (0 = empty) from start into t; returns the count written. */
uint32_t dyn_cuckoo_copy_into(const dyn_cuckoo_t* c, uint64_t start, const dyn_tview_t* t);

/* Record body: SEEDED marker, buckets, count, stash, seed, slots; 0, or -1 when the sink fails. */
int dyn_cuckoo_encode(const dyn_cuckoo_t* c, const dyn_ds_sink* s);

/* Reads a seeded or legacy body into an uninitialised c; 0, -1 malformed, -2 allocation failure. */
int dyn_cuckoo_decode(dyn_cuckoo_t* c, const dyn_ds_source* s);

#ifdef __cplusplus
}
#endif

#endif
