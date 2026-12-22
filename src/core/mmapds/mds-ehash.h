#ifndef MDS_EHASH_H
#define MDS_EHASH_H

#include "mds-val.h"

#ifdef __cplusplus
extern "C" {
#endif

// Hash-prefix partitioned 16-way SIMD SwissHash engine (0 global rehash, single-partition split)
#define MDS_EH_MAGIC 0x4D444548u

typedef struct {
    uint32_t magic;
    uint32_t global_depth;
    uint64_t size;
    uint32_t active_blob_part;
    uint32_t flags;
} mds_ehash_smeta_t;

_Static_assert(sizeof(mds_ehash_smeta_t) <= 256, "mds_ehash_smeta_t must fit in smeta[256]");

int mds_ehash_init(mds_store_t* st);
uint64_t mds_ehash_size(const mds_store_t* st);
uint32_t* mds_ehash_blob_part_ptr(mds_store_t* st);

int mds_ehash_get(mds_store_t* st, dval_t key, dval_t* out_val, int* out_found);
int mds_ehash_set(mds_store_t* st, dval_t key, dval_t val, int* out_replaced);
int mds_ehash_del(mds_store_t* st, dval_t key, int* out_existed);
int mds_ehash_clear(mds_store_t* st);

// Batched scatter-gather lookup with vectored prefetch (safe under worker threads)
int mds_ehash_get_many(mds_store_t* st, const dval_t* keys, size_t n, dval_t* out_vals, uint8_t* out_found);

// Zero-allocation raw string/bytes key helpers (readOnly-safe for get; avoids blob alloc on update/miss)
int mds_ehash_get_raw(mds_store_t* st, uint8_t key_kind, const uint8_t* data, size_t len, dval_t* out_val, int* out_found);
int mds_ehash_set_raw(mds_store_t* st, uint8_t key_kind, const uint8_t* data, size_t len, dval_t val, int* out_replaced);
int mds_ehash_del_raw(mds_store_t* st, uint8_t key_kind, const uint8_t* data, size_t len, int* out_existed);

// Iterate all live (key, val) entries across unique partitions; return non-zero from cb to stop
typedef int (*mds_ehash_visit_fn)(mds_store_t* st, dval_t key, dval_t val, void* udata);
int mds_ehash_foreach(mds_store_t* st, mds_ehash_visit_fn cb, void* udata);

// Structural verification of routing directory and all bucket headers
int mds_ehash_verify(mds_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
