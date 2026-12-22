#ifndef MDS_XARRAY_H
#define MDS_XARRAY_H

#include "mds-bptree.h"

#ifdef __cplusplus
extern "C" {
#endif

// Sparse 64-bit indexed array with 3 mark bits (0..2) backed by partitioned B+Tree (aux_hi stores 3-bit mask)
int mds_xa_init(mds_store_t* st);
uint64_t mds_xa_size(const mds_store_t* st);
uint32_t* mds_xa_blob_part_ptr(mds_store_t* st);

int mds_xa_set(mds_store_t* st, uint64_t idx, dval_t val);
int mds_xa_get(mds_store_t* st, uint64_t idx, dval_t* out_val, int* out_found);
int mds_xa_delete(mds_store_t* st, uint64_t idx, int* out_existed);
int mds_xa_mark(mds_store_t* st, uint64_t idx, uint32_t mark, int on, int* out_ok);
int mds_xa_is_marked(mds_store_t* st, uint64_t idx, uint32_t mark, int* out_marked);
int mds_xa_erase_range(mds_store_t* st, uint64_t from, uint64_t max, uint64_t* out_removed);
int mds_xa_next(mds_store_t* st, uint64_t from, uint64_t max, uint64_t* out_idx, dval_t* out_val, int* out_found);
int mds_xa_next_marked(mds_store_t* st, uint32_t mark, uint64_t from, uint64_t max,
    uint64_t* out_idx, dval_t* out_val, int* out_found);
int mds_xa_find_marked(mds_store_t* st, uint32_t mark, uint64_t from, uint64_t max, size_t limit,
    uint64_t** out_idx, size_t* out_n);
int mds_xa_clear(mds_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
