#ifndef MDS_SPATIAL_H
#define MDS_SPATIAL_H

#include "sp-store.h"

#ifdef __cplusplus
extern "C" {
#endif

// --- KDTree (static partitioned Euclidean k-d tree: meta-resident split tree + leaf-ordered points) ---
#define MDS_KD_MAGIC 0x4D444B44u
#define MDS_KD_MAX_DIMS 64u
#define MDS_KD_LEAF 16u

typedef struct {
    uint32_t lo;
    uint32_t hi;
    int32_t l;
    int32_t r;
    uint32_t dim;
    uint32_t pad0;
    double split;
} mds_kd_node_t;

_Static_assert(sizeof(mds_kd_node_t) == 32, "mds_kd_node_t must be 32 bytes");

typedef struct {
    uint32_t magic;
    uint32_t n;
    uint32_t dims;
    uint32_t num_nodes;
    uint32_t perm_parts;
    uint32_t inv_parts;
    uint32_t pts_parts;
    uint32_t perm_epp;
    uint32_t pts_epp;
    uint32_t pad0;
    uint64_t perm_inv;
    uint64_t pts_inv;
} mds_kd_smeta_t;

_Static_assert(sizeof(mds_kd_smeta_t) <= 256, "mds_kd_smeta_t must fit in smeta[256]");

int mds_kd_init(sp_store_t* st, const double* pts, uint32_t n, uint32_t dims);
int mds_kd_validate_open(sp_store_t* st);
int mds_kd_point(sp_store_t* st, uint32_t orig_idx, double* out_coords);
int mds_kd_knn(sp_store_t* st, const double* query, uint32_t k, int32_t* out_idx, double* out_dist, uint32_t* out_n);
int mds_kd_knn_many(sp_store_t* st, const double* queries, uint32_t nq, uint32_t k,
    int32_t* out_idx, double* out_dist, uint32_t* out_k);
int mds_kd_nearest(sp_store_t* st, const double* query, int32_t* out_idx);
int mds_kd_radius(sp_store_t* st, const double* query, double r, int32_t** out_idx, double** out_dist, uint32_t* out_n);
int mds_kd_box(sp_store_t* st, const double* lo, const double* hi, int32_t** out_idx, uint32_t* out_n);

// --- BKDTree (immutable partitioned block k-d tree: meta split tree + tight leaf bboxes) ---
#define MDS_BKD_MAGIC 0x4D44424Bu
#define MDS_BKD_MAX_DIMS 4u
#define MDS_BKD_MAX_BPD 16u
#define MDS_BKD_MAX_KEY 32u
#define MDS_BKD_MAX_LEAF 65536u
#define MDS_BKD_EARTH_M 6371008.7714

typedef enum {
    MDS_BKD_F64 = 0,
    MDS_BKD_I64 = 1,
    MDS_BKD_IP = 2,
    MDS_BKD_LATLON = 3
} mds_bkd_type_t;

typedef struct {
    uint32_t magic;
    uint32_t type;
    uint32_t dims;
    uint32_t bpd;
    uint32_t kb;
    uint32_t leaf_size;
    uint32_t n;
    uint32_t nleaves;
    uint32_t nleaves_shift;
    uint32_t key_parts;
    uint32_t doc_parts;
    uint32_t keys_epp;
    uint32_t docs_epp;
    uint32_t split_off;
    uint32_t sdim_off;
    uint32_t lmin_off;
    uint32_t lmax_off;
    uint32_t pad0;
    uint64_t keys_inv;
    uint64_t docs_inv;
    uint8_t minp[MDS_BKD_MAX_KEY];
    uint8_t maxp[MDS_BKD_MAX_KEY];
} mds_bkd_smeta_t;

_Static_assert(sizeof(mds_bkd_smeta_t) <= 256, "mds_bkd_smeta_t must fit in smeta[256]");

void mds_bkd_enc_f64(double x, uint8_t* out);
void mds_bkd_enc_i64(int64_t x, uint8_t* out);
double mds_bkd_dec_f64(const uint8_t* p);
int64_t mds_bkd_dec_i64(const uint8_t* p);

int mds_bkd_init(sp_store_t* st, mds_bkd_type_t type, uint32_t dims, uint32_t bpd, uint32_t leaf_size,
    const uint8_t* keys, const uint32_t* docs, uint32_t n);
int mds_bkd_validate_open(sp_store_t* st);
int mds_bkd_range(sp_store_t* st, const uint8_t* lo, const uint8_t* hi, uint32_t** out_docs, size_t* out_n);
int mds_bkd_range_count(sp_store_t* st, const uint8_t* lo, const uint8_t* hi, uint64_t* out_count);
int mds_bkd_geo_box(sp_store_t* st, double min_lat, double max_lat, double min_lon, double max_lon,
    uint32_t** out_docs, size_t* out_n);
int mds_bkd_geo_dist(sp_store_t* st, double lat, double lon, double meters, uint32_t** out_docs, size_t* out_n);

#ifdef __cplusplus
}
#endif

#endif
