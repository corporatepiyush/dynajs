#ifndef MDS_RMAP_H
#define MDS_RMAP_H

#include "mds-bptree.h"

#ifdef __cplusplus
extern "C" {
#endif

// RangeMap: disjoint [lo, hi) -> bpt_dval_t over partitioned B+Tree (MDS_BPT_INTERVAL)
typedef struct {
    double lo;
    double hi;
    bpt_dval_t val;
} mds_rmap_entry_t;

int mds_rmap_init(bpt_store_t* st);
uint64_t mds_rmap_size(const bpt_store_t* st);
uint32_t* mds_rmap_blob_part_ptr(bpt_store_t* st);
int mds_rmap_put(bpt_store_t* st, double lo, double hi, bpt_dval_t val);
int mds_rmap_get(bpt_store_t* st, double x, bpt_dval_t* out_val, int* out_found);
int mds_rmap_remove(bpt_store_t* st, double lo, double hi);
int mds_rmap_entries(bpt_store_t* st, mds_rmap_entry_t** out_items, size_t* out_n);
int mds_rmap_clear(bpt_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
