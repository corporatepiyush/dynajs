#ifndef MDS_SKETCH_H
#define MDS_SKETCH_H

#include "sk-store.h"

#ifdef __cplusplus
extern "C" {
#endif

// Family 1 Sketches: Split-Block Bloom, Tiled 1-Pin CMS, Persisted-Hist HLL, Intra-Slab 1-Pin Cuckoo
#define MDS_BLOOM_MAGIC 0x4D44424Du
#define MDS_CMS_MAGIC 0x4D44434Eu
#define MDS_HLL_MAGIC 0x4D44484Du
#define MDS_CUCKOO_MAGIC 0x4D44434Cu
#define MDS_SK_DPART_HDR_OFF 64u

typedef struct {
    uint32_t magic;
    uint32_t hashes;
    uint64_t bits;
    uint64_t num_blocks;
    uint64_t seed;
    uint64_t set_bits;
    uint32_t blocks_per_part;
    uint32_t num_parts;
    uint64_t bpp_inv;
} mds_bloom_smeta_t;

_Static_assert(sizeof(mds_bloom_smeta_t) <= 256u, "mds_bloom_smeta_t must fit in smeta[256]");

typedef struct {
    uint32_t magic;
    uint32_t width;
    uint32_t depth;
    uint32_t tile_shift;
    uint32_t num_tiles;
    uint32_t tile_cnt;
    uint32_t tiles_per_part;
    uint32_t num_parts;
    uint64_t seed;
    uint64_t total_count;
    uint64_t tpp_inv;
} mds_cms_smeta_t;

_Static_assert(sizeof(mds_cms_smeta_t) <= 256u, "mds_cms_smeta_t must fit in smeta[256]");

typedef struct {
    uint32_t magic;
    uint32_t precision;
    uint32_t num_regs;
    uint32_t zero_regs;
    uint64_t seed;
    double cached_card;
    uint32_t card_valid;
    uint32_t num_parts;
    uint32_t regs_per_part;
    uint32_t pad0;
    uint64_t rpp_inv;
} mds_hll_smeta_t;

_Static_assert(sizeof(mds_hll_smeta_t) <= 256u, "mds_hll_smeta_t must fit in smeta[256]");

typedef struct {
    uint32_t magic;
    uint32_t num_buckets;
    uint64_t capacity;
    uint64_t size;
    uint64_t seed;
    uint64_t rng_state;
    uint32_t buckets_per_part;
    uint32_t num_parts;
    uint32_t slab_mask;
    uint32_t stash_idx;
    uint64_t bpp_inv;
    uint16_t stash_fp;
    uint8_t has_stash;
    uint8_t pad0;
    uint32_t pad1;
} mds_cuckoo_smeta_t;

_Static_assert(sizeof(mds_cuckoo_smeta_t) <= 256u, "mds_cuckoo_smeta_t must fit in smeta[256]");

uint64_t mds_sketch_random_seed(void);

// BloomFilter (64B-hdr 64-byte Split-Block Bloom with fastrange64 + demand-paged used_bytes)
int mds_bloom_init(sk_store_t* st, uint64_t bits, uint32_t hashes, uint64_t seed);
int mds_bloom_validate_open(sk_store_t* st);
int mds_bloom_add(sk_store_t* st, const uint8_t* key, size_t len);
int mds_bloom_may_contain(sk_store_t* st, const uint8_t* key, size_t len, int* out);
int mds_bloom_merge(sk_store_t* dst, sk_store_t* src);
int mds_bloom_clear(sk_store_t* st);

// CountMinSketch (partitionSize-independent block-striped tiles: 1 pin per add/count + cross-size merge)
int mds_cms_init(sk_store_t* st, uint32_t width, uint32_t depth, uint64_t seed);
int mds_cms_validate_open(sk_store_t* st);
int mds_cms_add(sk_store_t* st, const uint8_t* key, size_t len, uint64_t delta);
int mds_cms_count(sk_store_t* st, const uint8_t* key, size_t len, uint64_t* out);
int mds_cms_merge(sk_store_t* dst, sk_store_t* src);
int mds_cms_clear(sk_store_t* st);

// HyperLogLog (persisted Ertl histogram in idx.mds + 64B-hdr demand-paged regs + NEON/SSE2 merge)
int mds_hll_init(sk_store_t* st, uint32_t precision, uint64_t seed);
int mds_hll_validate_open(sk_store_t* st);
int mds_hll_add(sk_store_t* st, const uint8_t* key, size_t len);
double mds_hll_count(sk_store_t* st);
int mds_hll_merge(sk_store_t* dst, sk_store_t* src);
int mds_hll_clear(sk_store_t* st);

// CuckooFilter (packed u64 buckets + intra-partition slab XOR: 1 pin for add/kicks/lookup/delete)
int mds_cuckoo_init(sk_store_t* st, uint64_t capacity, uint64_t seed);
int mds_cuckoo_validate_open(sk_store_t* st);
int mds_cuckoo_add(sk_store_t* st, const uint8_t* key, size_t len, int* out_added);
int mds_cuckoo_may_contain(sk_store_t* st, const uint8_t* key, size_t len, int* out);
int mds_cuckoo_delete(sk_store_t* st, const uint8_t* key, size_t len, int* out_deleted);
int mds_cuckoo_clear(sk_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
