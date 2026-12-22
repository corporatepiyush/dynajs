#ifndef MDS_RSTAR_H
#define MDS_RSTAR_H

#include "rst-store.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MDS_RSTAR_MAGIC 0x4D445253u
#define MDS_RSTAR_MAX_DIMS 8u
#define MDS_RSTAR_M 16u
#define MDS_RSTAR_MIN 6u
#define MDS_RSTAR_REINSERT 5u

typedef struct {
    uint32_t magic;
    uint32_t dims;
    uint32_t root_id;
    uint32_t height;
    uint32_t node_count;
    uint32_t free_head;
    uint32_t nodes_per_part;
    uint32_t num_parts;
    uint32_t node_bytes;
    uint32_t root_valid;
    uint64_t size;
    uint64_t npp_inv;
    double root_lo[MDS_RSTAR_MAX_DIMS];
    double root_hi[MDS_RSTAR_MAX_DIMS];
} mds_rstar_smeta_t;

_Static_assert(sizeof(mds_rstar_smeta_t) <= 256, "mds_rstar_smeta_t must fit in smeta[256]");

int mds_rstar_init(rst_store_t* st, uint32_t dims);
int mds_rstar_validate_open(rst_store_t* st);
int mds_rstar_insert(rst_store_t* st, const double* lo, const double* hi, uint64_t id);
int mds_rstar_remove(rst_store_t* st, const double* lo, const double* hi, uint64_t id, int* out_removed);
int mds_rstar_search(rst_store_t* st, const double* lo, const double* hi, uint64_t** out_ids, size_t* out_n);
int mds_rstar_nearest(rst_store_t* st, const double* point, size_t k, uint64_t* out_ids, double* out_dists, size_t* out_n);
int mds_rstar_compact(rst_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
