#ifndef DYN_DOCDB_DD_VECSTORE_H
#define DYN_DOCDB_DD_VECSTORE_H

#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

#include "dd-vs-store.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DD_VS_MAGIC 0x44445653u
#define DD_VS_VERSION 2u
#define DD_VBLK_MAGIC 0x44445642u
#define DD_VDIR_MAGIC 0x44445644u
#define DD_VS_L1_ROOTS 16u
#define DD_VS_PATH_MAX 112u
#define DD_VEC_F64 0u
#define DD_VEC_F32 1u

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t dim;
    uint32_t rows_per_block;
    uint32_t block_head_p1;
    uint32_t block_tail_p1;
    uint32_t block_count;
    uint32_t live_count;
    uint32_t dead_count;
    uint32_t l2_cap;
    uint32_t l1_cap;
    uint32_t path_len;
    uint64_t coll_version;
    uint32_t l1_roots[DD_VS_L1_ROOTS];
    uint32_t precision;
    uint32_t pad0;
    char path[DD_VS_PATH_MAX];
} dd_vs_smeta_t;

_Static_assert(sizeof(dd_vs_smeta_t) <= 256, "dd_vs_smeta_t must fit in 256-byte smeta");

typedef struct {
    // 0 = not indexed, else (block_part_id + 1)
    uint32_t block_p1;
    uint32_t row_idx;
} dd_vslot_t;

_Static_assert(sizeof(dd_vslot_t) == 8, "dd_vslot_t must be 8 bytes");

typedef struct {
    uint32_t magic;
    uint32_t prev_p1;
    uint32_t next_p1;
    uint32_t used_rows;
    uint32_t live_rows;
    uint32_t cap_rows;
    uint32_t docno_off;
    uint32_t norm_off;
    uint32_t vec_off;
    uint32_t rsv[7];
} dd_vblk_hdr_t;

_Static_assert(sizeof(dd_vblk_hdr_t) == 64, "dd_vblk_hdr_t must be 64 bytes");

typedef struct dd_vecstore {
    ddvs_store_t* st;
    char* dir_path;
    char* parent_dir;
    char* field_path;
    size_t field_path_len;
    uint32_t vec_id;
    uint32_t dim;
    uint32_t part_size;
    uint32_t rows_per_block;
    uint32_t tile_rows;
    uint32_t tile_bytes;
    uint32_t docno_off;
    uint32_t norm_off;
    uint32_t vec_off;
    uint32_t l2_cap;
    uint32_t l1_cap;
    uint32_t l2_parts_cap;
    uint64_t l2_inv;
    uint64_t tile_inv;
    uint32_t* l2_parts;
    _Atomic uint32_t refs;
    uint8_t is_disk;
    uint8_t read_only;
    uint8_t unlink_on_close;
    uint8_t precision;
    pthread_rwlock_t rwlock;
} dd_vecstore_t;

typedef struct {
    uint32_t docno;
    double score;
} dd_vec_hit_t;

// Optional per-doc prefilter callback (returns 1 match, 0 no match, -1 error)
typedef int (*dd_vec_filter_fn)(void* ud, uint32_t docno);

int dd_vecstore_create(dd_vecstore_t** out, const char* dir_path, uint32_t vec_id, const char* field_path,
    size_t field_path_len, uint32_t dim, uint8_t precision, const ddvs_opts_t* opts);
int dd_vecstore_open(dd_vecstore_t** out, const char* dir_path, uint32_t vec_id, const ddvs_opts_t* opts);
void dd_vecstore_retain(dd_vecstore_t* vs);
void dd_vecstore_mark_unlink(dd_vecstore_t* vs);
void dd_vecstore_set_parent_dir(dd_vecstore_t* vs, const char* parent_dir);
void dd_vecstore_release(dd_vecstore_t* vs);
int dd_vecstore_promote_async(dd_vecstore_t* vs);

uint64_t dd_vecstore_version(const dd_vecstore_t* vs);
void dd_vecstore_set_version(dd_vecstore_t* vs, uint64_t ver);
uint32_t dd_vecstore_live_count(const dd_vecstore_t* vs);

// O(dim) incremental insert/update (vec has `dim` finite doubles; inv_norm: 0=zero, >0=1/norm, -1=extreme scale)
int dd_vecstore_upsert(dd_vecstore_t* vs, uint32_t docno, const double* vec, double inv_norm);
// O(1) incremental remove
int dd_vecstore_remove(dd_vecstore_t* vs, uint32_t docno);
int dd_vecstore_clear(dd_vecstore_t* vs);

// Parallel partition-streaming SIMD top-K search (metric: 0=cosine, 1=euclidean, 2=dotProduct)
int dd_vecstore_search(dd_vecstore_t* vs, int metric, const double* q, const double* qscaled, double qnorm,
    double inv_qnorm, double (*dot_fn)(const double* restrict, const double* restrict, size_t),
    float (*dot_f32_fn)(const float* restrict, const float* restrict, size_t), uint32_t limit,
    dd_vec_filter_fn filter_fn, void* filter_ud, int allow_parallel, int evict_cold, dd_vec_hit_t* out_hits,
    uint32_t* out_nhits);

int dd_vecstore_compact(dd_vecstore_t* vs);
int dd_vecstore_persist(dd_vecstore_t* vs, int full);
ddvs_store_t* dd_vecstore_store(dd_vecstore_t* vs);
int dd_vecstore_verify(dd_vecstore_t* vs);
void dd_vecstore_evict_cold(dd_vecstore_t* vs);
void dd_vecstore_stats(dd_vecstore_t* vs, ddvs_stats_t* out);

#ifdef __cplusplus
}
#endif

#endif