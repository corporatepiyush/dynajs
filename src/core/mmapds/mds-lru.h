#ifndef MDS_LRU_H
#define MDS_LRU_H

#include "mds-val.h"

#ifdef __cplusplus
extern "C" {
#endif

// Partitioned O(1) LRU cache with optional TTL, size budget, and MRU/LRU order
#define MDS_LRU_MAGIC 0x4D444C52u

#define MDS_LRU_FLAG_ALLOW_STALE (1u << 0)
#define MDS_LRU_FLAG_UPDATE_AGE (1u << 1)

typedef struct {
    uint32_t magic;
    uint32_t flags;
    uint32_t capacity;
    uint32_t size;
    uint32_t head;
    uint32_t tail;
    uint32_t free_head;
    uint32_t node_used;
    uint32_t node_parts;
    uint32_t node_epp;
    uint32_t hash_cap;
    uint32_t hash_parts;
    uint32_t hash_epp;
    uint32_t hash_used;
    uint32_t active_blob_part;
    uint32_t reserved;
    uint64_t default_ttl_ms;
    uint64_t max_size;
    uint64_t calc_size;
    uint64_t hits;
    uint64_t misses;
    uint64_t evictions;
    uint64_t expired;
} mds_lru_smeta_t;

_Static_assert(sizeof(mds_lru_smeta_t) <= 256, "mds_lru_smeta_t must fit in smeta[256]");

typedef struct {
    dval_t key;
    dval_t val;
    uint32_t prev;
    uint32_t next;
    uint32_t entry_size;
    uint32_t state;
    uint64_t expire_ms;
    uint64_t hash;
} mds_lru_node_t;

_Static_assert(sizeof(mds_lru_node_t) == 64, "mds_lru_node_t must be 64 bytes");

typedef struct {
    uint64_t hash;
    uint32_t node_id;
    uint32_t state;
} mds_lru_hslot_t;

_Static_assert(sizeof(mds_lru_hslot_t) == 16, "mds_lru_hslot_t must be 16 bytes");

typedef struct {
    dval_t key;
    dval_t val;
} mds_lru_kv_t;

// Stack-only lookup key: zero blob allocation on get/peek/has/delete/TTL (readOnly-safe)
typedef struct {
    uint8_t kind;
    dval_t num_dv;
    const uint8_t* raw;
    size_t len;
} mds_lru_key_t;

int mds_lru_init(mds_store_t* st, uint32_t capacity, uint64_t default_ttl_ms, uint64_t max_size, uint32_t flags);
uint32_t* mds_lru_blob_part_ptr(mds_store_t* st);

int mds_lru_get(mds_store_t* st, const mds_lru_key_t* key, uint64_t now_ms, int touch, dval_t* out_val,
    int* out_found, int* out_release_val);
int mds_lru_put(mds_store_t* st, dval_t key, dval_t val, uint64_t now_ms, int has_ttl, uint64_t ttl_ms,
    uint32_t entry_size, mds_lru_kv_t** out_evicted, size_t* out_evicted_n);
int mds_lru_has(mds_store_t* st, const mds_lru_key_t* key, uint64_t now_ms, int* out_has);
int mds_lru_del(mds_store_t* st, const mds_lru_key_t* key, int* out_existed);
int mds_lru_rem_ttl(mds_store_t* st, const mds_lru_key_t* key, uint64_t now_ms, int* out_found, int* out_infinite, uint64_t* out_ms);
int mds_lru_purge_expired(mds_store_t* st, uint64_t now_ms, uint32_t* out_removed);
int mds_lru_clear(mds_store_t* st);
int mds_lru_entries(mds_store_t* st, uint64_t now_ms, int reverse, mds_lru_kv_t** out_items, size_t* out_n);

#ifdef __cplusplus
}
#endif

#endif
