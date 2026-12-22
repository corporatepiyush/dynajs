#ifndef MDS_CSR_H
#define MDS_CSR_H

#include "mds-store.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MDS_CSR_MAGIC 0x4D444352u

typedef struct {
    uint32_t src;
    uint32_t dst;
    double w;
} mds_csr_edge_t;

typedef struct {
    uint32_t magic;
    uint32_t nodes;
    uint64_t edges;
    uint32_t directed;
    uint32_t row_parts;
    uint32_t col_parts;
    uint32_t w_parts;
    uint32_t row_epp;
    uint32_t col_epp;
    uint32_t w_epp;
} mds_csr_smeta_t;

_Static_assert(sizeof(mds_csr_smeta_t) <= 256, "mds_csr_smeta_t must fit in smeta[256]");

int mds_csr_init(mds_store_t* st, uint32_t nodes, const mds_csr_edge_t* edges, size_t nedges, int directed);
int mds_csr_degree(mds_store_t* st, uint32_t v, uint32_t* out_deg);
int mds_csr_neighbors(mds_store_t* st, uint32_t v, uint32_t** out_col, double** out_w, uint32_t* out_cnt);
int mds_csr_bfs(mds_store_t* st, uint32_t src, int32_t* out_dist);
int mds_csr_dijkstra(mds_store_t* st, uint32_t src, double* out_dist, int32_t* out_prev);
int mds_csr_pagerank(mds_store_t* st, double damping, uint32_t iters, double tol, double* out_rank);
int mds_csr_components(mds_store_t* st, uint32_t* out_labels, uint32_t* out_count);

#ifdef __cplusplus
}
#endif

#endif
