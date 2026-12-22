#ifndef MDS_SBPT_H
#define MDS_SBPT_H

#include "sbpt-val.h"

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
    sbpt_dval_t key;
    sbpt_dval_t val;
} mds_sbpt_kv_t;

_Static_assert(sizeof(mds_sbpt_kv_t) == 32, "mds_sbpt_kv_t must be 32 bytes");

int mds_sbpt_init(sbpt_store_t* st);
uint64_t mds_sbpt_size(const sbpt_store_t* st);
uint32_t* mds_sbpt_blob_part_ptr(sbpt_store_t* st);

int mds_sbpt_set(sbpt_store_t* st, const char* key, size_t klen, sbpt_dval_t val, int* out_replaced);
int mds_sbpt_get(sbpt_store_t* st, const char* key, size_t klen, sbpt_dval_t* out_val, int* out_found);
int mds_sbpt_del(sbpt_store_t* st, const char* key, size_t klen, int* out_existed);
int mds_sbpt_clear(sbpt_store_t* st);

int mds_sbpt_first(sbpt_store_t* st, sbpt_dval_t* out_key, sbpt_dval_t* out_val, int* out_found);
int mds_sbpt_last(sbpt_store_t* st, sbpt_dval_t* out_key, sbpt_dval_t* out_val, int* out_found);
int mds_sbpt_floor(sbpt_store_t* st, const char* key, size_t klen, int strict, sbpt_dval_t* out_key, int* out_found);
int mds_sbpt_ceil(sbpt_store_t* st, const char* key, size_t klen, int strict, sbpt_dval_t* out_key, int* out_found);
int mds_sbpt_rank(sbpt_store_t* st, const char* key, size_t klen, uint64_t* out_rank);
int mds_sbpt_at(sbpt_store_t* st, uint64_t idx, sbpt_dval_t* out_key, sbpt_dval_t* out_val, int* out_found);

int mds_sbpt_range(sbpt_store_t* st, int has_lo, const char* lo, size_t lo_len,
    int has_hi, const char* hi, size_t hi_len, int reverse, size_t limit,
    mds_sbpt_kv_t** out_items, size_t* out_n);
int mds_sbpt_prefix(sbpt_store_t* st, const char* pfx, size_t pfx_len, size_t limit,
    mds_sbpt_kv_t** out_items, size_t* out_n);
int mds_sbpt_delete_range(sbpt_store_t* st, const char* lo, size_t lo_len,
    const char* hi, size_t hi_len, uint64_t* out_removed);
int mds_sbpt_compact(sbpt_store_t* st);
int mds_sbpt_validate_open(const sbpt_store_t* st);
int mds_sbpt_key_pin_ro(sbpt_store_t* st, sbpt_dval_t key, const uint8_t** out_ptr, size_t* out_len, uint32_t* out_pid);
int mds_sbpt_key_read(sbpt_store_t* st, sbpt_dval_t key, uint8_t** out_buf, size_t* out_len);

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
    sbpt_dval_t member;
} mds_zset_entry_t;

_Static_assert(sizeof(mds_zset_entry_t) == 32, "mds_zset_entry_t must be 32 bytes");

typedef struct {
    uint64_t hash;
    double score;
    sbpt_dval_t member;
    uint32_t state;
    uint32_t pad;
} mds_zset_hslot_t;

_Static_assert(sizeof(mds_zset_hslot_t) == 40, "mds_zset_hslot_t must be 40 bytes");

int mds_zset_init(sbpt_store_t* st);
uint64_t mds_zset_size(const sbpt_store_t* st);
int mds_zset_add(sbpt_store_t* st, const char* mem, size_t mlen, double score, int* out_is_new);
int mds_zset_incr_by(sbpt_store_t* st, const char* mem, size_t mlen, double delta, double* out_score);
int mds_zset_score(sbpt_store_t* st, const char* mem, size_t mlen, double* out_score, int* out_found);
int mds_zset_del(sbpt_store_t* st, const char* mem, size_t mlen, int* out_existed);
int mds_zset_rank(sbpt_store_t* st, const char* mem, size_t mlen, int rev, uint64_t* out_rank, int* out_found);
int mds_zset_at(sbpt_store_t* st, uint64_t idx, sbpt_dval_t* out_mem, double* out_score, int* out_found);
int mds_zset_range_rank(sbpt_store_t* st, uint64_t start, uint64_t stop, int reverse,
    mds_zset_entry_t** out_items, size_t* out_n);
int mds_zset_range_score(sbpt_store_t* st, double lo, double hi, size_t offset, size_t limit, int reverse,
    mds_zset_entry_t** out_items, size_t* out_n);
int mds_zset_count_score(sbpt_store_t* st, double lo, double hi, uint64_t* out_cnt);
int mds_zset_rem_score(sbpt_store_t* st, double lo, double hi, uint64_t* out_removed);
int mds_zset_rem_rank(sbpt_store_t* st, uint64_t start, uint64_t stop, uint64_t* out_removed);
int mds_zset_pop(sbpt_store_t* st, int is_max, sbpt_dval_t* out_mem, double* out_score, int* out_ok);
int mds_zset_clear(sbpt_store_t* st);
int mds_zset_compact(sbpt_store_t* st);
int mds_zset_validate_open(const sbpt_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
