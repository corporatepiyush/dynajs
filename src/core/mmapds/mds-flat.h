#ifndef MDS_FLAT_H
#define MDS_FLAT_H

#include "flt-store.h"

#ifdef __cplusplus
extern "C" {
#endif

// Family 2 Flat Numeric & Disjoint-Set Engines: 2-Level Blocked Fenwick, Meta-Upper SegTree, Zero-Init UnionFind
#define MDS_FENWICK_MAGIC 0x4D444658u
#define MDS_SEGTREE_MAGIC 0x4D445348u
#define MDS_UF_MAGIC 0x4D445547u
#define MDS_FLAT_DPART_HDR_OFF 64u

typedef enum {
    MDS_SEG_SUM = 0,
    MDS_SEG_MIN = 1,
    MDS_SEG_MAX = 2
} mds_seg_op_t;

typedef struct {
    uint32_t magic;
    uint32_t n;
    uint32_t elems_per_part;
    uint32_t num_parts;
    double total_sum;
    uint64_t epp_inv;
} mds_fenwick_smeta_t;

_Static_assert(sizeof(mds_fenwick_smeta_t) <= 256u, "mds_fenwick_smeta_t must fit in smeta[256]");

#define MDS_SEG_MAX_LEVELS 12u

typedef struct {
    uint32_t magic;
    uint32_t n;
    uint32_t op;
    uint32_t num_levels;
    uint32_t meta_level;
    uint32_t elems_per_part;
    uint32_t num_parts;
    uint32_t meta_nodes;
    uint64_t data_nodes;
    uint64_t epp_inv;
    uint64_t level_off[MDS_SEG_MAX_LEVELS];
    uint32_t level_len[MDS_SEG_MAX_LEVELS];
} mds_segtree_smeta_t;

_Static_assert(sizeof(mds_segtree_smeta_t) <= 256u, "mds_segtree_smeta_t must fit in smeta[256]");

typedef struct {
    uint32_t magic;
    uint32_t n;
    uint32_t count;
    uint32_t elems_per_part;
    uint32_t num_parts;
    uint32_t pad0;
    uint64_t epp_inv;
} mds_uf_smeta_t;

_Static_assert(sizeof(mds_uf_smeta_t) <= 256u, "mds_uf_smeta_t must fit in smeta[256]");

// Fenwick (2-level blocked Fenwick: hot top-level block_bit[] in idx.mds + 64B-hdr partition-local Fenwick)
int mds_fenwick_init(flt_store_t* st, uint32_t n, const double* init_vals);
int mds_fenwick_validate_open(flt_store_t* st);
int mds_fenwick_update(flt_store_t* st, uint32_t idx, double delta);
int mds_fenwick_prefix_sum(flt_store_t* st, uint32_t idx, double* out);
int mds_fenwick_range_query(flt_store_t* st, uint32_t lo, uint32_t hi, double* out);
int mds_fenwick_get(flt_store_t* st, uint32_t idx, double* out);
int mds_fenwick_lower_bound(flt_store_t* st, double target, int upper, uint32_t* out);
int mds_fenwick_clear(flt_store_t* st);

// SegTree (8-ary segment tree with meta-resident upper tree in idx.mds + XOR-identity 0-fault demand paging)
int mds_segtree_init(flt_store_t* st, uint32_t n, mds_seg_op_t op, const double* init_vals);
int mds_segtree_validate_open(flt_store_t* st);
int mds_segtree_update(flt_store_t* st, uint32_t idx, double val);
int mds_segtree_get(flt_store_t* st, uint32_t idx, double* out);
int mds_segtree_range_query(flt_store_t* st, uint32_t lo, uint32_t hi, double* out);
int mds_segtree_clear(flt_store_t* st);

// UnionFind (zero-is-singleton 4B parent/size encoding, non-mutating readOnly find, path halving)
int mds_uf_init(flt_store_t* st, uint32_t n);
int mds_uf_validate_open(flt_store_t* st);
int mds_uf_find(flt_store_t* st, uint32_t x, uint32_t* out_root);
int mds_uf_union(flt_store_t* st, uint32_t x, uint32_t y, int* out_merged);
int mds_uf_connected(flt_store_t* st, uint32_t x, uint32_t y, int* out);
int mds_uf_set_size(flt_store_t* st, uint32_t x, uint32_t* out_sz);
int mds_uf_union_many(flt_store_t* st, const uint32_t* xs, const uint32_t* ys, size_t n, uint64_t* out_merges);
int mds_uf_connected_many(flt_store_t* st, const uint32_t* xs, const uint32_t* ys, size_t n, uint8_t* out_u8);
int mds_uf_find_many(flt_store_t* st, const uint32_t* xs, size_t n, uint32_t* out_roots);
int mds_uf_clear(flt_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
