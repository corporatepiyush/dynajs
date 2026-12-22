#ifndef MDS_XARRAY_H
#define MDS_XARRAY_H

#include "mds-bptree.h"

#ifdef __cplusplus
extern "C" {
#endif

// Sparse 64-bit indexed array with 3 mark bits (0..2) backed by partitioned B+Tree (aux_hi stores 3-bit mask)
int mds_xa_init(bpt_store_t* st);
uint64_t mds_xa_size(const bpt_store_t* st);
uint32_t* mds_xa_blob_part_ptr(bpt_store_t* st);

int mds_xa_set(bpt_store_t* st, uint64_t idx, bpt_dval_t val);
int mds_xa_get(bpt_store_t* st, uint64_t idx, bpt_dval_t* out_val, int* out_found);
int mds_xa_delete(bpt_store_t* st, uint64_t idx, int* out_existed);
int mds_xa_mark(bpt_store_t* st, uint64_t idx, uint32_t mark, int on, int* out_ok);
int mds_xa_is_marked(bpt_store_t* st, uint64_t idx, uint32_t mark, int* out_marked);
int mds_xa_erase_range(bpt_store_t* st, uint64_t from, uint64_t max, uint64_t* out_removed);
int mds_xa_next(bpt_store_t* st, uint64_t from, uint64_t max, uint64_t* out_idx, bpt_dval_t* out_val, int* out_found);
int mds_xa_next_marked(bpt_store_t* st, uint32_t mark, uint64_t from, uint64_t max,
    uint64_t* out_idx, bpt_dval_t* out_val, int* out_found);
int mds_xa_find_marked(bpt_store_t* st, uint32_t mark, uint64_t from, uint64_t max, size_t limit,
    uint64_t** out_idx, size_t* out_n);
int mds_xa_clear(bpt_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
