#ifndef MDS_GRAPH_H
#define MDS_GRAPH_H

#include "gr-store.h"
#include "../graphk/graphk.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MDS_GRAPH_MAGIC 0x4D444752u
#define MDS_GRAPH_INL_CAP 3u
#define MDS_GRAPH_CHK_CAP 8u

// 64-byte cache-line vertex slot: 3 inline edges + 64-bit neighbor Bloom filter (0 chunk faults on miss/low-deg!)
typedef struct {
    double inl_w[MDS_GRAPH_INL_CAP];
    uint64_t nbr_bloom;
    uint32_t inl_to[MDS_GRAPH_INL_CAP];
    uint32_t deg;
    uint32_t head_chk;
    uint32_t tail_chk;
    uint8_t inl_type[MDS_GRAPH_INL_CAP];
    uint8_t pad0;
    uint32_t pad1;
} mds_gnode_t;

// 112-byte contiguous 8-edge SoA chunk (compact for sparse nodes, 8x fewer hops for hubs!)
typedef struct {
    double w[MDS_GRAPH_CHK_CAP];
    uint32_t to[MDS_GRAPH_CHK_CAP];
    uint8_t type[MDS_GRAPH_CHK_CAP];
    uint32_t next;
    uint32_t count;
} mds_gchunk_t;

_Static_assert(sizeof(mds_gnode_t) == 64, "mds_gnode_t must be 64 bytes");
_Static_assert(sizeof(mds_gchunk_t) == 112, "mds_gchunk_t must be 112 bytes");

typedef struct {
    uint32_t magic;
    uint32_t directed;
    uint32_t weighted;
    uint32_t node_count;
    uint32_t node_parts;
    uint32_t node_epp;
    uint32_t chk_parts;
    uint32_t chk_epp;
    uint64_t edge_count;
    uint64_t arc_count;
    uint64_t typed_count;
    uint64_t chk_count;
    uint64_t node_inv;
    uint64_t chk_inv;
} mds_graph_smeta_t;

_Static_assert(sizeof(mds_graph_smeta_t) <= 256, "mds_graph_smeta_t must fit in smeta[256]");

int mds_graph_init(gr_store_t* st, int directed, int weighted);
int mds_graph_validate_open(gr_store_t* st);
int mds_graph_add_node(gr_store_t* st, uint32_t* out_id);
int mds_graph_add_edge(gr_store_t* st, uint32_t u, uint32_t v, double w, uint8_t type);
int mds_graph_has_edge(gr_store_t* st, uint32_t u, uint32_t v, int* out_has);
int mds_graph_neighbors(gr_store_t* st, uint32_t u, uint32_t** out_nbrs, uint32_t* out_n);
int mds_graph_compact(gr_store_t* st);

// Export partitioned adjacency lists into a contiguous graphk CSR (and optional edge types)
int mds_graph_to_csr(gr_store_t* st, uint32_t type_mask, int with_weights,
    dyn_gk_csr_t* out_csr, uint8_t** out_types);

#ifdef __cplusplus
}
#endif

#endif
