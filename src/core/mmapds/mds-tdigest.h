#ifndef MDS_TDIGEST_H
#define MDS_TDIGEST_H

#include "td-store.h"

#ifdef __cplusplus
extern "C" {
#endif

// TDigest: k1-scale merging quantile estimator persisted in partitions with 64B dpart headers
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

int mds_td_init(td_store_t* st, double delta);
int mds_td_validate_open(const td_store_t* st);
int mds_td_compact(td_store_t* st);
int mds_td_add(td_store_t* st, double x, double w);
int mds_td_add_many(td_store_t* st, const double* vals, const double* weights, size_t n);
int mds_td_quantile(td_store_t* st, double q, double* out);
int mds_td_quantiles(td_store_t* st, const double* qs, double* out, size_t n);
int mds_td_cdf(td_store_t* st, double x, double* out);
int mds_td_cdfs(td_store_t* st, const double* xs, double* out, size_t n);
int mds_td_merge(td_store_t* dst, td_store_t* src);
int mds_td_clear(td_store_t* st);
int mds_td_centroid_count(td_store_t* st, uint32_t* out_n);

#ifdef __cplusplus
}
#endif

#endif
