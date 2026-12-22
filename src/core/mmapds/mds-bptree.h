#ifndef MDS_BPTREE_H
#define MDS_BPTREE_H

#include "mds-val.h"

#ifdef __cplusplus
extern "C" {
#endif

// Range-partitioned 4 KiB high-fanout B+Tree engine (ranked + interval-augmented + stateless scan)
#define MDS_BPT_MAGIC 0x4D444254u

typedef enum {
    MDS_BPT_KV = 0,
    MDS_BPT_SET = 1,
    MDS_BPT_INTERVAL = 2
} mds_bpt_mode_t;

typedef struct {
    uint32_t magic;
    uint32_t mode;
    uint64_t size;
    uint32_t num_parts;
    uint32_t active_blob_part;
    uint64_t first_key;
    uint64_t last_key;
} mds_bpt_smeta_t;

_Static_assert(sizeof(mds_bpt_smeta_t) <= 256, "mds_bpt_smeta_t must fit in smeta[256]");

int mds_bpt_init(mds_store_t* st, mds_bpt_mode_t mode);
uint64_t mds_bpt_size(const mds_store_t* st);
uint32_t* mds_bpt_blob_part_ptr(mds_store_t* st);

int mds_bpt_get(mds_store_t* st, uint64_t key, dval_t* out_val, uint64_t* out_hi, int* out_found);
int mds_bpt_set(mds_store_t* st, uint64_t key, dval_t val, uint64_t aux_hi, int* out_replaced);
int mds_bpt_set_aux(mds_store_t* st, uint64_t key, uint64_t aux_hi, int* out_found);
int mds_bpt_del(mds_store_t* st, uint64_t key, int* out_existed);
int mds_bpt_clear(mds_store_t* st);

// O(1) extremes and O(log N) order statistics (WBTree, SkipList, OrderedMap, ZSet, RangeSet)
int mds_bpt_first(mds_store_t* st, uint64_t* out_key, dval_t* out_val, int* out_found);
int mds_bpt_last(mds_store_t* st, uint64_t* out_key, dval_t* out_val, int* out_found);
int mds_bpt_floor(mds_store_t* st, uint64_t key, uint64_t* out_key, dval_t* out_val, int* out_found);
int mds_bpt_ceil(mds_store_t* st, uint64_t key, uint64_t* out_key, dval_t* out_val, int* out_found);
int mds_bpt_rank(mds_store_t* st, uint64_t key, uint64_t* out_rank);
int mds_bpt_at(mds_store_t* st, uint64_t index, uint64_t* out_key, dval_t* out_val, int* out_found);

// Stateless keyset-paginated range scan with rolling cold eviction (0 held locks between pages)
int mds_bpt_scan(mds_store_t* st, uint64_t lo, uint64_t hi, int has_after, uint64_t after_key,
    size_t limit, uint64_t* out_keys, dval_t* out_vals, size_t* out_n, int* out_has_more, uint64_t* out_next_cursor);

#ifdef __cplusplus
}
#endif

#endif
