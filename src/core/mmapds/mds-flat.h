#ifndef MDS_FLAT_H
#define MDS_FLAT_H

#include "mds-store.h"

#ifdef __cplusplus
extern "C" {
#endif

// Family 2 Flat Numeric & Disjoint-Set Engines: 2-Level Blocked Fenwick, 8-ary SIMD SegTree, 4B UnionFind
#define MDS_FENWICK_MAGIC 0x4D444657u
#define MDS_SEGTREE_MAGIC 0x4D445347u
#define MDS_UF_MAGIC 0x4D445546u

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
} mds_fenwick_smeta_t;

_Static_assert(sizeof(mds_fenwick_smeta_t) <= 256, "mds_fenwick_smeta_t must fit in smeta[256]");

#define MDS_SEG_MAX_LEVELS 12u

typedef struct {
    uint32_t magic;
    uint32_t n;
    uint32_t op;
    uint32_t num_levels;
    uint32_t elems_per_part;
    uint32_t num_parts;
    uint64_t total_nodes;
    uint64_t level_off[MDS_SEG_MAX_LEVELS];
    uint32_t level_len[MDS_SEG_MAX_LEVELS];
} mds_segtree_smeta_t;

_Static_assert(sizeof(mds_segtree_smeta_t) <= 256, "mds_segtree_smeta_t must fit in smeta[256]");

typedef struct {
    uint32_t magic;
    uint32_t n;
    uint32_t count;
    uint32_t elems_per_part;
    uint32_t num_parts;
} mds_uf_smeta_t;

_Static_assert(sizeof(mds_uf_smeta_t) <= 256, "mds_uf_smeta_t must fit in smeta[256]");

// Fenwick (2-level blocked Fenwick: hot top-level block_bit[] in meta.mds + partition-local Fenwick)
int mds_fenwick_init(mds_store_t* st, uint32_t n, const double* init_vals);
int mds_fenwick_update(mds_store_t* st, uint32_t idx, double delta);
int mds_fenwick_prefix_sum(mds_store_t* st, uint32_t idx, double* out);
int mds_fenwick_range_query(mds_store_t* st, uint32_t lo, uint32_t hi, double* out);
int mds_fenwick_get(mds_store_t* st, uint32_t idx, double* out);
int mds_fenwick_lower_bound(mds_store_t* st, double target, int upper, uint32_t* out);
int mds_fenwick_clear(mds_store_t* st);

// SegTree (8-ary cache-line-aligned segment tree: sum/min/max with exact JS NaN and -0/+0 semantics)
int mds_segtree_init(mds_store_t* st, uint32_t n, mds_seg_op_t op, const double* init_vals);
int mds_segtree_update(mds_store_t* st, uint32_t idx, double val);
int mds_segtree_get(mds_store_t* st, uint32_t idx, double* out);
int mds_segtree_range_query(mds_store_t* st, uint32_t lo, uint32_t hi, double* out);
int mds_segtree_clear(mds_store_t* st);

// UnionFind (4B negative-size parent_or_size[], non-mutating readOnly find, path halving with store-elision)
int mds_uf_init(mds_store_t* st, uint32_t n);
int mds_uf_find(mds_store_t* st, uint32_t x, uint32_t* out_root);
int mds_uf_union(mds_store_t* st, uint32_t x, uint32_t y, int* out_merged);
int mds_uf_connected(mds_store_t* st, uint32_t x, uint32_t y, int* out);
int mds_uf_set_size(mds_store_t* st, uint32_t x, uint32_t* out_sz);
int mds_uf_clear(mds_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
