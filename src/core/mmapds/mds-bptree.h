#ifndef MDS_BPTREE_H
#define MDS_BPTREE_H

#include "bpt-val.h"

#ifdef __cplusplus
extern "C" {
#endif

// Range-partitioned SoA 4 KiB high-fanout numeric B+Tree engine (KV, SET, INTERVAL, XARRAY)
#define MDS_BPT_MAGIC 0x4D444254u
#define MDS_BPT_KEEP_MARKS UINT64_MAX

typedef enum {
    MDS_BPT_KV = 0,
    MDS_BPT_SET = 1,
    MDS_BPT_INTERVAL = 2,
    MDS_BPT_XARRAY = 3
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

int mds_bpt_init(bpt_store_t* st, mds_bpt_mode_t mode);
int mds_bpt_validate_open(const bpt_store_t* st);
uint64_t mds_bpt_size(const bpt_store_t* st);
uint32_t* mds_bpt_blob_part_ptr(bpt_store_t* st);

int mds_bpt_get(bpt_store_t* st, uint64_t key, bpt_dval_t* out_val, uint64_t* out_hi, int* out_found);
int mds_bpt_set(bpt_store_t* st, uint64_t key, bpt_dval_t val, uint64_t aux_hi, int* out_replaced);
int mds_bpt_set_aux(bpt_store_t* st, uint64_t key, uint64_t aux_hi, int* out_found);
int mds_bpt_del(bpt_store_t* st, uint64_t key, int* out_existed);
int mds_bpt_clear(bpt_store_t* st);
int mds_bpt_compact(bpt_store_t* st);

// O(1) extremes and O(log P) order statistics / predecessors / successors
int mds_bpt_first(bpt_store_t* st, uint64_t* out_key, bpt_dval_t* out_val, int* out_found);
int mds_bpt_last(bpt_store_t* st, uint64_t* out_key, bpt_dval_t* out_val, int* out_found);
int mds_bpt_floor(bpt_store_t* st, uint64_t key, uint64_t* out_key, bpt_dval_t* out_val, int* out_found);
int mds_bpt_floor_aux(bpt_store_t* st, uint64_t key, uint64_t* out_key, bpt_dval_t* out_val, uint64_t* out_aux,
    int* out_found);
int mds_bpt_ceil(bpt_store_t* st, uint64_t key, uint64_t* out_key, bpt_dval_t* out_val, int* out_found);
int mds_bpt_ceil_aux(bpt_store_t* st, uint64_t key, uint64_t* out_key, bpt_dval_t* out_val, uint64_t* out_aux,
    int* out_found);
int mds_bpt_rank(bpt_store_t* st, uint64_t key, uint64_t* out_rank);
int mds_bpt_at(bpt_store_t* st, uint64_t index, uint64_t* out_key, bpt_dval_t* out_val, int* out_found);

// Stateless keyset-paginated range scan (0 held locks between pages)
int mds_bpt_scan(bpt_store_t* st, uint64_t lo, uint64_t hi, int has_after, uint64_t after_key,
    size_t limit, uint64_t* out_keys, bpt_dval_t* out_vals, size_t* out_n, int* out_has_more, uint64_t* out_next_cursor);
int mds_bpt_scan_aux(bpt_store_t* st, uint64_t lo, uint64_t hi, int has_after, uint64_t after_key,
    size_t limit, uint64_t* out_keys, bpt_dval_t* out_vals, uint64_t* out_aux, size_t* out_n, int* out_has_more,
    uint64_t* out_next_cursor);

// Hierarchical 3-bit mark-skipping primitives for MDS_BPT_XARRAY
int mds_bpt_xarray_set_mark(bpt_store_t* st, uint64_t key, uint32_t mark, int on, int* out_ok);
int mds_bpt_xarray_is_marked(bpt_store_t* st, uint64_t key, uint32_t mark, int* out_marked);
int mds_bpt_xarray_next_marked(bpt_store_t* st, uint32_t mark, uint64_t from, uint64_t max,
    uint64_t* out_key, bpt_dval_t* out_val, int* out_found);
int mds_bpt_xarray_find_marked(bpt_store_t* st, uint32_t mark, uint64_t from, uint64_t max, size_t limit,
    uint64_t** out_keys, size_t* out_n);

#ifdef __cplusplus
}
#endif

#endif
