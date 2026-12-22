#ifndef MDS_RSTAR_H
#define MDS_RSTAR_H

#include "mds-store.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MDS_RSTAR_MAGIC 0x4D445253u
#define MDS_RSTAR_MAX_DIMS 8u
#define MDS_RSTAR_M 16u
#define MDS_RSTAR_MIN 6u
#define MDS_RSTAR_REINSERT 5u

typedef struct {
    double b[2u * MDS_RSTAR_MAX_DIMS];
    uint64_t val;
} mds_rs_entry_t;

typedef struct {
    uint32_t level;
    uint32_t count;
    uint32_t next_free;
    uint32_t pad0;
    mds_rs_entry_t e[MDS_RSTAR_M + 1u];
} mds_rs_node_t;

typedef struct {
    uint32_t magic;
    uint32_t dims;
    uint32_t root_id;
    uint32_t height;
    uint32_t node_count;
    uint32_t free_head;
    uint32_t nodes_per_part;
    uint32_t num_parts;
    uint64_t size;
} mds_rstar_smeta_t;

_Static_assert(sizeof(mds_rstar_smeta_t) <= 256, "mds_rstar_smeta_t must fit in smeta[256]");

int mds_rstar_init(mds_store_t* st, uint32_t dims);
int mds_rstar_insert(mds_store_t* st, const double* lo, const double* hi, uint64_t id);
int mds_rstar_remove(mds_store_t* st, const double* lo, const double* hi, uint64_t id, int* out_removed);
int mds_rstar_search(mds_store_t* st, const double* lo, const double* hi, uint64_t** out_ids, size_t* out_n);
int mds_rstar_nearest(mds_store_t* st, const double* point, size_t k, uint64_t* out_ids, double* out_dists, size_t* out_n);

#ifdef __cplusplus
}
#endif

#endif
