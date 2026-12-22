#ifndef MDS_GRAPH_H
#define MDS_GRAPH_H

#include "mds-store.h"
#include "../graphk/graphk.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MDS_GRAPH_MAGIC 0x4D444752u

// Per-node adjacency head & tail (16 bytes, preserves insertion order!)
typedef struct {
    uint32_t head;
    uint32_t tail;
    uint32_t deg;
    uint32_t pad0;
} mds_gnode_t;

// Partitioned arc record (24 bytes)
typedef struct {
    uint32_t to;
    uint32_t next;
    double weight;
    uint8_t type;
    uint8_t pad[7];
} mds_garc_t;

_Static_assert(sizeof(mds_gnode_t) == 16, "mds_gnode_t must be 16 bytes");
_Static_assert(sizeof(mds_garc_t) == 24, "mds_garc_t must be 24 bytes");

typedef struct {
    uint32_t magic;
    uint32_t directed;
    uint32_t weighted;
    uint32_t node_count;
    uint64_t edge_count;
    uint64_t arc_count;
    uint64_t typed_count;
    uint32_t node_parts;
    uint32_t node_epp;
    uint32_t arc_parts;
    uint32_t arc_epp;
} mds_graph_smeta_t;

_Static_assert(sizeof(mds_graph_smeta_t) <= 256, "mds_graph_smeta_t must fit in smeta[256]");

int mds_graph_init(mds_store_t* st, int directed, int weighted);
int mds_graph_add_node(mds_store_t* st, uint32_t* out_id);
int mds_graph_add_edge(mds_store_t* st, uint32_t u, uint32_t v, double w, uint8_t type);
int mds_graph_has_edge(mds_store_t* st, uint32_t u, uint32_t v, int* out_has);
int mds_graph_neighbors(mds_store_t* st, uint32_t u, uint32_t** out_nbrs, uint32_t* out_n);

// Export partitioned adjacency lists into a contiguous graphk CSR (and optional edge types)
int mds_graph_to_csr(mds_store_t* st, uint32_t type_mask, int with_weights,
    dyn_gk_csr_t* out_csr, uint8_t** out_types);

#ifdef __cplusplus
}
#endif

#endif
