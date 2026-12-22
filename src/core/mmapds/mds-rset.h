#ifndef MDS_RSET_H
#define MDS_RSET_H

#include "mds-bptree.h"

#ifdef __cplusplus
extern "C" {
#endif

// RangeSet: disjoint merged numeric intervals [lo, hi) backed by partitioned B+Tree (O(log N) add/remove)
int mds_rset_init(bpt_store_t* st);
int mds_rset_add(bpt_store_t* st, double lo, double hi);
int mds_rset_remove(bpt_store_t* st, double lo, double hi);
int mds_rset_contains(bpt_store_t* st, double x, int* out_has);
int mds_rset_encloses(bpt_store_t* st, double lo, double hi, int* out_has);
int mds_rset_intersects(bpt_store_t* st, double lo, double hi, int* out_has);
int mds_rset_clear(bpt_store_t* st);
uint64_t mds_rset_size(const bpt_store_t* st);
int mds_rset_measure(bpt_store_t* st, double* out_measure);
int mds_rset_ranges(bpt_store_t* st, double** out_lo, double** out_hi, size_t* out_n);
int mds_rset_complement(bpt_store_t* st, double lo, double hi, double** out_lo, double** out_hi, size_t* out_n);
int mds_rset_scan(bpt_store_t* st, double lo, double hi, int has_after, double after_lo, size_t limit,
    double* out_lo, double* out_hi, size_t* out_n, int* out_has_more, double* out_next_cursor);

#ifdef __cplusplus
}
#endif

#endif
