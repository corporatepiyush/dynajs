#ifndef MDS_RANGES_H
#define MDS_RANGES_H

#include "mds-bptree.h"

#ifdef __cplusplus
extern "C" {
#endif

// RangeMap: disjoint [lo, hi) -> dval_t over partitioned B+Tree
typedef struct {
    double lo;
    double hi;
    dval_t val;
} mds_rmap_entry_t;

int mds_rmap_init(mds_store_t* st);
uint64_t mds_rmap_size(const mds_store_t* st);
uint32_t* mds_rmap_blob_part_ptr(mds_store_t* st);
int mds_rmap_put(mds_store_t* st, double lo, double hi, dval_t val);
int mds_rmap_get(mds_store_t* st, double x, dval_t* out_val, int* out_found);
int mds_rmap_remove(mds_store_t* st, double lo, double hi);
int mds_rmap_entries(mds_store_t* st, mds_rmap_entry_t** out_items, size_t* out_n);
int mds_rmap_clear(mds_store_t* st);

// IntervalTree: closed [lo, hi] -> dval_t allowing duplicates with meta.mds min_lo/max_hi pruning
#define MDS_IVT_MAGIC 0x4D444956u

typedef struct {
    uint32_t magic;
    uint32_t num_parts;
    uint64_t size;
    uint32_t active_blob_part;
    uint32_t reserved;
} mds_ivt_smeta_t;

_Static_assert(sizeof(mds_ivt_smeta_t) <= 256, "mds_ivt_smeta_t fits smeta");

typedef struct {
    double lo;
    double hi;
    dval_t val;
} mds_ivt_entry_t;

_Static_assert(sizeof(mds_ivt_entry_t) == 32, "mds_ivt_entry_t must be 32 bytes");

int mds_ivt_init(mds_store_t* st);
uint64_t mds_ivt_size(const mds_store_t* st);
uint32_t* mds_ivt_blob_part_ptr(mds_store_t* st);
int mds_ivt_insert(mds_store_t* st, double lo, double hi, dval_t val);
int mds_ivt_overlapping(mds_store_t* st, double lo, double hi, mds_ivt_entry_t** out_items, size_t* out_n);
int mds_ivt_clear(mds_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
