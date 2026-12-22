#ifndef MDS_SKETCH_H
#define MDS_SKETCH_H

#include "mds-store.h"

#ifdef __cplusplus
extern "C" {
#endif

// Family 1 Sketches: Split-Block BloomFilter, CountMinSketch, HyperLogLog, SWAR CuckooFilter
#define MDS_BLOOM_MAGIC 0x4D44424Cu
#define MDS_CMS_MAGIC 0x4D44434Du
#define MDS_HLL_MAGIC 0x4D44484Cu
#define MDS_CUCKOO_MAGIC 0x4D44434Bu

typedef struct {
    uint32_t magic;
    uint32_t hashes;
    uint64_t bits;
    uint64_t num_blocks;
    uint64_t seed;
    uint64_t set_bits;
    uint32_t blocks_per_part;
    uint32_t num_parts;
} mds_bloom_smeta_t;

_Static_assert(sizeof(mds_bloom_smeta_t) <= 256, "mds_bloom_smeta_t must fit in smeta[256]");

typedef struct {
    uint32_t magic;
    uint32_t width;
    uint32_t row_stride;
    uint32_t depth;
    uint64_t seed;
    uint64_t total_count;
    uint32_t counters_per_part;
    uint32_t num_parts;
} mds_cms_smeta_t;

_Static_assert(sizeof(mds_cms_smeta_t) <= 256, "mds_cms_smeta_t must fit in smeta[256]");

typedef struct {
    uint32_t magic;
    uint32_t precision;
    uint32_t num_regs;
    uint32_t zero_regs;
    uint64_t seed;
    double cached_card;
    uint32_t card_valid;
    uint32_t num_parts;
} mds_hll_smeta_t;

_Static_assert(sizeof(mds_hll_smeta_t) <= 256, "mds_hll_smeta_t must fit in smeta[256]");

typedef struct {
    uint32_t magic;
    uint32_t num_buckets;
    uint64_t capacity;
    uint64_t size;
    uint64_t seed;
    uint64_t rng_state;
    uint32_t buckets_per_part;
    uint32_t num_parts;
    uint32_t stash_idx;
    uint16_t stash_fp;
    uint8_t has_stash;
    uint8_t pad0;
} mds_cuckoo_smeta_t;

_Static_assert(sizeof(mds_cuckoo_smeta_t) <= 256, "mds_cuckoo_smeta_t must fit in smeta[256]");

uint64_t mds_sketch_random_seed(void);

// BloomFilter (64-byte cache-line Split-Block Bloom with fastrange32 + store-elision)
int mds_bloom_init(mds_store_t* st, uint64_t bits, uint32_t hashes, uint64_t seed);
int mds_bloom_add(mds_store_t* st, const uint8_t* key, size_t len);
int mds_bloom_may_contain(mds_store_t* st, const uint8_t* key, size_t len, int* out);
int mds_bloom_merge(mds_store_t* dst, mds_store_t* src);
int mds_bloom_clear(mds_store_t* st);

// CountMinSketch (64B-aligned row stride + store-elision + SIMD merge)
int mds_cms_init(mds_store_t* st, uint32_t width, uint32_t depth, uint64_t seed);
int mds_cms_add(mds_store_t* st, const uint8_t* key, size_t len, uint64_t delta);
int mds_cms_count(mds_store_t* st, const uint8_t* key, size_t len, uint64_t* out);
int mds_cms_merge(mds_store_t* dst, mds_store_t* src);
int mds_cms_clear(mds_store_t* st);

// HyperLogLog (persisted Ertl histogram in meta.mds + O(1) count on reopen + NEON/SSE2 merge)
int mds_hll_init(mds_store_t* st, uint32_t precision, uint64_t seed);
int mds_hll_add(mds_store_t* st, const uint8_t* key, size_t len);
double mds_hll_count(mds_store_t* st);
int mds_hll_merge(mds_store_t* dst, mds_store_t* src);
int mds_hll_clear(mds_store_t* st);

// CuckooFilter (packed u64 buckets = 4 x u16 + branchless SWAR 4-slot match)
int mds_cuckoo_init(mds_store_t* st, uint64_t capacity, uint64_t seed);
int mds_cuckoo_add(mds_store_t* st, const uint8_t* key, size_t len, int* out_added);
int mds_cuckoo_may_contain(mds_store_t* st, const uint8_t* key, size_t len, int* out);
int mds_cuckoo_delete(mds_store_t* st, const uint8_t* key, size_t len, int* out_deleted);
int mds_cuckoo_clear(mds_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
