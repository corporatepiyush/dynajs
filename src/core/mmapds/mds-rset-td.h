#ifndef MDS_RSET_TD_H
#define MDS_RSET_TD_H

#include "mds-bptree.h"

#ifdef __cplusplus
extern "C" {
#endif

// RangeSet: disjoint merged numeric intervals [lo, hi) backed by partitioned B+Tree (O(log N) add/remove)
int mds_rset_init(mds_store_t* st);
int mds_rset_add(mds_store_t* st, double lo, double hi);
int mds_rset_remove(mds_store_t* st, double lo, double hi);
int mds_rset_contains(mds_store_t* st, double x, int* out_has);
int mds_rset_encloses(mds_store_t* st, double lo, double hi, int* out_has);
int mds_rset_intersects(mds_store_t* st, double lo, double hi, int* out_has);
int mds_rset_clear(mds_store_t* st);
uint64_t mds_rset_size(const mds_store_t* st);
int mds_rset_measure(mds_store_t* st, double* out_measure);
int mds_rset_ranges(mds_store_t* st, double** out_lo, double** out_hi, size_t* out_n);
int mds_rset_complement(mds_store_t* st, double lo, double hi, double** out_lo, double** out_hi, size_t* out_n);
int mds_rset_scan(mds_store_t* st, double lo, double hi, int has_after, double after_lo, size_t limit,
    double* out_lo, double* out_hi, size_t* out_n, int* out_has_more, double* out_next_cursor);

// TDigest: k1-scale merging quantile estimator persisted in partitions
#define MDS_TDIGEST_MAGIC 0x4D445444u
#define MDS_TDIGEST_MIN_DELTA 10.0
#define MDS_TDIGEST_MAX_DELTA 10000.0
#define MDS_TDIGEST_MAX_TOTAL 0x1p1023

typedef struct {
    double m;
    double w;
} mds_td_cent_t;

typedef struct {
    uint32_t magic;
    uint32_t n;
    uint32_t nbuf;
    uint32_t cap;
    uint32_t num_parts;
    uint32_t epp;
    double delta;
    double total;
    double min;
    double max;
    double sum;
} mds_td_smeta_t;

_Static_assert(sizeof(mds_td_smeta_t) <= 256, "mds_td_smeta_t must fit in smeta[256]");

int mds_td_init(mds_store_t* st, double delta);
int mds_td_add(mds_store_t* st, double x, double w);
int mds_td_add_many(mds_store_t* st, const double* vals, const double* weights, size_t n);
int mds_td_quantile(mds_store_t* st, double q, double* out);
int mds_td_quantiles(mds_store_t* st, const double* qs, double* out, size_t n);
int mds_td_cdf(mds_store_t* st, double x, double* out);
int mds_td_cdfs(mds_store_t* st, const double* xs, double* out, size_t n);
int mds_td_merge(mds_store_t* dst, mds_store_t* src);
int mds_td_clear(mds_store_t* st);
int mds_td_centroid_count(mds_store_t* st, uint32_t* out_n);

#ifdef __cplusplus
}
#endif

#endif
