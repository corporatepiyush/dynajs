#ifndef MDS_IVT_H
#define MDS_IVT_H

#include "ivt-val.h"

#ifdef __cplusplus
extern "C" {
#endif

// IntervalTree: closed [lo, hi] -> ivt_dval_t allowing duplicates with augmented idx.mds routing
#define MDS_IVT_MAGIC 0x4D444956u

typedef struct {
    uint32_t magic;
    uint32_t num_parts;
    uint64_t size;
    uint32_t active_blob_part;
    uint32_t flags;
} mds_ivt_smeta_t;

_Static_assert(sizeof(mds_ivt_smeta_t) <= 256, "mds_ivt_smeta_t fits smeta");

typedef struct {
    double lo;
    double hi;
    ivt_dval_t val;
} mds_ivt_entry_t;

_Static_assert(sizeof(mds_ivt_entry_t) == 32, "mds_ivt_entry_t must be 32 bytes");

int mds_ivt_init(ivt_store_t* st);
int mds_ivt_validate_open(const ivt_store_t* st);
uint64_t mds_ivt_size(const ivt_store_t* st);
uint32_t* mds_ivt_blob_part_ptr(ivt_store_t* st);
int mds_ivt_insert(ivt_store_t* st, double lo, double hi, ivt_dval_t val);
int mds_ivt_overlapping(ivt_store_t* st, double lo, double hi, mds_ivt_entry_t** out_items, size_t* out_n);
int mds_ivt_clear(ivt_store_t* st);
int mds_ivt_compact(ivt_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
