#ifndef MDS_RING_TOPK_H
#define MDS_RING_TOPK_H

#include "mds-val.h"

#ifdef __cplusplus
extern "C" {
#endif

// Standard XXH64 (bit-exact with xxHash64 / dyna:structures ConsistentHash)
uint64_t mds_xxh64(const void* data, size_t len, uint64_t seed);

// Jump Consistent Hash (Lamping & Veach 2014) over XXH64(key, 0)
uint32_t mds_chash_jump(const uint8_t* key, size_t len, uint32_t buckets);

// ConsistentHash partitioned ring (up to 4,194,304 virtual points)
#define MDS_CH_MAGIC 0x4D444348u
#define MDS_CH_MAX_POINTS 4194304u

typedef struct {
    uint32_t magic;
    uint32_t replicas;
    uint32_t node_count;
    uint32_t point_count;
    uint32_t node_parts;
    uint32_t node_epp;
    uint32_t ring_parts;
    uint32_t ring_epp;
    uint32_t active_blob_part;
    uint32_t flags;
    uint64_t seed;
} mds_ch_smeta_t;

_Static_assert(sizeof(mds_ch_smeta_t) <= 256, "mds_ch_smeta_t must fit in smeta[256]");

typedef struct {
    dval_t name;
    uint32_t weight;
    uint32_t active;
    uint64_t pad;
} mds_ch_node_t;

_Static_assert(sizeof(mds_ch_node_t) == 32, "mds_ch_node_t must be 32 bytes");

typedef struct {
    uint64_t hash;
    uint32_t node_idx;
    uint32_t pad;
} mds_ch_pt_t;

_Static_assert(sizeof(mds_ch_pt_t) == 16, "mds_ch_pt_t must be 16 bytes");

int mds_ch_init(mds_store_t* st, uint32_t replicas, uint64_t seed);
int mds_ch_add_node(mds_store_t* st, const char* name, size_t nlen, uint32_t weight);
int mds_ch_remove_node(mds_store_t* st, const char* name, size_t nlen, int* out_removed);
int mds_ch_has_node(mds_store_t* st, const char* name, size_t nlen, int* out_has);
int mds_ch_get(mds_store_t* st, const uint8_t* key, size_t klen, uint32_t* out_node_idx, int* out_found);
int mds_ch_get_n(mds_store_t* st, const uint8_t* key, size_t klen, uint32_t n, uint32_t* out_idxs, uint32_t* out_cnt);
int mds_ch_get_many(mds_store_t* st, const uint8_t* data, const size_t* offs, const uint32_t* lens,
    size_t n, uint32_t* out_idxs);
int mds_ch_node_info(mds_store_t* st, uint32_t idx, dval_t* out_name, uint32_t* out_weight);
int mds_ch_clear(mds_store_t* st);

// TopK Space-Saving heavy hitters (exact Cafaro et al. merge)
#define MDS_TOPK_MAGIC 0x4D44544Bu
#define MDS_TOPK_MAX_K 1048576u

typedef struct {
    uint32_t magic;
    uint32_t k;
    uint32_t size;
    uint32_t slot_parts;
    uint32_t slot_epp;
    uint32_t hash_cap;
    uint32_t hash_parts;
    uint32_t hash_epp;
    uint32_t active_blob_part;
    uint32_t hash_tombs;
    uint64_t total;
} mds_topk_smeta_t;

_Static_assert(sizeof(mds_topk_smeta_t) <= 256, "mds_topk_smeta_t must fit in smeta[256]");

typedef struct {
    dval_t key;
    uint64_t count;
    uint64_t error;
} mds_topk_slot_t;

_Static_assert(sizeof(mds_topk_slot_t) == 32, "mds_topk_slot_t must be 32 bytes");

typedef struct {
    uint64_t hash;
    uint32_t slot_idx;
    uint32_t state;
} mds_topk_hslot_t;

_Static_assert(sizeof(mds_topk_hslot_t) == 16, "mds_topk_hslot_t must be 16 bytes");

typedef struct {
    dval_t key;
    uint64_t count;
    uint64_t error;
} mds_topk_item_t;

int mds_topk_init(mds_store_t* st, uint32_t k);
int mds_topk_add(mds_store_t* st, const char* key, size_t klen, uint64_t n, int* out_evicted,
    char** out_evicted_key, size_t* out_evicted_len);
int mds_topk_add_many(mds_store_t* st, const uint8_t* data, const size_t* offs, const uint32_t* lens,
    const uint64_t* counts, size_t n);
int mds_topk_query(mds_store_t* st, const char* key, size_t klen, int* out_found,
    uint64_t* out_count, uint64_t* out_error);
int mds_topk_query_many(mds_store_t* st, const uint8_t* data, const size_t* offs, const uint32_t* lens,
    size_t n, double* out_counts, uint8_t* out_has);
int mds_topk_list(mds_store_t* st, mds_topk_item_t** out_items, size_t* out_n);
int mds_topk_merge(mds_store_t* dst, mds_store_t* src);
int mds_topk_clear(mds_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
