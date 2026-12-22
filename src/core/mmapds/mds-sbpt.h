#ifndef MDS_SBPT_H
#define MDS_SBPT_H

#include "mds-val.h"

#ifdef __cplusplus
extern "C" {
#endif

// Partitioned sorted string-key B+Tree (OrderedMap, string RBTree/WBTree/SkipList) and ZSet
#define MDS_SBPT_MAGIC 0x4D445342u
#define MDS_ZSET_MAGIC 0x4D445A53u

// String-key B+Tree metadata
typedef struct {
    uint32_t magic;
    uint32_t num_parts;
    uint64_t size;
    uint32_t active_blob_part;
    uint32_t flags;
} mds_sbpt_smeta_t;

_Static_assert(sizeof(mds_sbpt_smeta_t) <= 256, "mds_sbpt_smeta_t fits smeta");

typedef struct {
    dval_t key;
    dval_t val;
} mds_sbpt_kv_t;

_Static_assert(sizeof(mds_sbpt_kv_t) == 32, "mds_sbpt_kv_t must be 32 bytes");

int mds_sbpt_init(mds_store_t* st);
uint64_t mds_sbpt_size(const mds_store_t* st);
uint32_t* mds_sbpt_blob_part_ptr(mds_store_t* st);

int mds_sbpt_set(mds_store_t* st, const char* key, size_t klen, dval_t val, int* out_replaced);
int mds_sbpt_get(mds_store_t* st, const char* key, size_t klen, dval_t* out_val, int* out_found);
int mds_sbpt_del(mds_store_t* st, const char* key, size_t klen, int* out_existed);
int mds_sbpt_clear(mds_store_t* st);

int mds_sbpt_first(mds_store_t* st, dval_t* out_key, dval_t* out_val, int* out_found);
int mds_sbpt_last(mds_store_t* st, dval_t* out_key, dval_t* out_val, int* out_found);
int mds_sbpt_floor(mds_store_t* st, const char* key, size_t klen, int strict, dval_t* out_key, int* out_found);
int mds_sbpt_ceil(mds_store_t* st, const char* key, size_t klen, int strict, dval_t* out_key, int* out_found);
int mds_sbpt_rank(mds_store_t* st, const char* key, size_t klen, uint64_t* out_rank);
int mds_sbpt_at(mds_store_t* st, uint64_t idx, dval_t* out_key, dval_t* out_val, int* out_found);

int mds_sbpt_range(mds_store_t* st, int has_lo, const char* lo, size_t lo_len,
    int has_hi, const char* hi, size_t hi_len, int reverse, size_t limit,
    mds_sbpt_kv_t** out_items, size_t* out_n);
int mds_sbpt_prefix(mds_store_t* st, const char* pfx, size_t pfx_len, size_t limit,
    mds_sbpt_kv_t** out_items, size_t* out_n);
int mds_sbpt_delete_range(mds_store_t* st, const char* lo, size_t lo_len,
    const char* hi, size_t hi_len, uint64_t* out_removed);

// Partitioned ZSet: sorted (score, member) partitions + partitioned hash index member -> score
typedef struct {
    uint32_t magic;
    uint32_t seq_parts;
    uint64_t size;
    uint32_t hash_cap;
    uint32_t hash_parts;
    uint32_t hash_epp;
    uint32_t hash_used;
    uint32_t hash_tombs;
    uint32_t active_blob_part;
} mds_zset_smeta_t;

_Static_assert(sizeof(mds_zset_smeta_t) <= 256, "mds_zset_smeta_t fits smeta");

typedef struct {
    double score;
    uint64_t pad;
    dval_t member;
} mds_zset_entry_t;

_Static_assert(sizeof(mds_zset_entry_t) == 32, "mds_zset_entry_t must be 32 bytes");

typedef struct {
    uint64_t hash;
    double score;
    dval_t member;
    uint32_t state;
    uint32_t pad;
} mds_zset_hslot_t;

_Static_assert(sizeof(mds_zset_hslot_t) == 40, "mds_zset_hslot_t must be 40 bytes");

int mds_zset_init(mds_store_t* st);
uint64_t mds_zset_size(const mds_store_t* st);
int mds_zset_add(mds_store_t* st, const char* mem, size_t mlen, double score, int* out_is_new);
int mds_zset_incr_by(mds_store_t* st, const char* mem, size_t mlen, double delta, double* out_score);
int mds_zset_score(mds_store_t* st, const char* mem, size_t mlen, double* out_score, int* out_found);
int mds_zset_del(mds_store_t* st, const char* mem, size_t mlen, int* out_existed);
int mds_zset_rank(mds_store_t* st, const char* mem, size_t mlen, int rev, uint64_t* out_rank, int* out_found);
int mds_zset_at(mds_store_t* st, uint64_t idx, dval_t* out_mem, double* out_score, int* out_found);
int mds_zset_range_rank(mds_store_t* st, uint64_t start, uint64_t stop, int reverse,
    mds_zset_entry_t** out_items, size_t* out_n);
int mds_zset_range_score(mds_store_t* st, double lo, double hi, size_t offset, size_t limit, int reverse,
    mds_zset_entry_t** out_items, size_t* out_n);
int mds_zset_count_score(mds_store_t* st, double lo, double hi, uint64_t* out_cnt);
int mds_zset_rem_score(mds_store_t* st, double lo, double hi, uint64_t* out_removed);
int mds_zset_rem_rank(mds_store_t* st, uint64_t start, uint64_t stop, uint64_t* out_removed);
int mds_zset_pop(mds_store_t* st, int is_max, dval_t* out_mem, double* out_score, int* out_ok);
int mds_zset_clear(mds_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
