#ifndef MDS_EHASH_H
#define MDS_EHASH_H

#include "hd-val.h"

#ifdef __cplusplus
extern "C" {
#endif

// Hash-prefix partitioned 16-way SIMD SwissHash with bucket-local inline arena & Split-Block Bloom
#define MDS_EH_MAGIC 0x4D444548u
#define MDS_EH_LOCAL_MAX 128u

typedef struct {
    uint32_t magic;
    uint32_t global_depth;
    uint64_t size;
    uint32_t active_blob_part;
    uint32_t flags;
} mds_ehash_smeta_t;

_Static_assert(sizeof(mds_ehash_smeta_t) <= 64, "mds_ehash_smeta_t must fit in smeta[0..63]");

int mds_ehash_init(hd_store_t* st);
int mds_ehash_validate_open(const hd_store_t* st);
uint64_t mds_ehash_size(const hd_store_t* st);
uint32_t* mds_ehash_blob_part_ptr(hd_store_t* st);
void mds_ehash_release_ext_val(hd_store_t* st, hd_dval_t v);

int mds_ehash_get(hd_store_t* st, hd_dval_t key, hd_dval_t* out_val, int* out_found);
int mds_ehash_set(hd_store_t* st, hd_dval_t key, hd_dval_t val, int* out_replaced);
int mds_ehash_del(hd_store_t* st, hd_dval_t key, int* out_existed);
int mds_ehash_clear(hd_store_t* st);
int mds_ehash_compact(hd_store_t* st);

// Batched scatter-gather lookup with vectored prefetch (safe under worker threads)
int mds_ehash_get_many(hd_store_t* st, const hd_dval_t* keys, size_t n, hd_dval_t* out_vals, uint8_t* out_found);

// Zero-allocation raw string/bytes key helpers (inline <= 128B keys in bucket arena; readOnly-safe get)
int mds_ehash_get_raw(hd_store_t* st, uint8_t key_kind, const uint8_t* data, size_t len, hd_dval_t* out_val, int* out_found);
int mds_ehash_set_raw(hd_store_t* st, uint8_t key_kind, const uint8_t* data, size_t len, hd_dval_t val, int* out_replaced);
int mds_ehash_del_raw(hd_store_t* st, uint8_t key_kind, const uint8_t* data, size_t len, int* out_existed);

// Inline-capable raw value helpers: <= 128B string/bytes values live directly inside the bucket arena (1 fault!)
int mds_ehash_get_raw_val(hd_store_t* st, uint8_t key_kind, const uint8_t* data, size_t len,
    hd_dval_t* out_val, uint8_t* local_buf, size_t local_cap, size_t* out_local_len, uint8_t* out_local_tag, int* out_found);
int mds_ehash_set_raw_strval(hd_store_t* st, uint8_t key_kind, const uint8_t* data, size_t len,
    const char* vstr, size_t vlen, int* out_replaced);

// Snapshot-safe raw visitor (passes key bytes & either bucket-local value bytes or external hd_dval_t)
typedef int (*mds_ehash_visit_raw_fn)(hd_store_t* st, uint8_t ktag, const uint8_t* kdata, size_t klen,
    hd_dval_t val, const uint8_t* vlocal, size_t vlen, uint8_t vtag, void* udata);
int mds_ehash_foreach_raw(hd_store_t* st, mds_ehash_visit_raw_fn cb, void* udata);

// Legacy visitor for external hd_dval_t callers
typedef int (*mds_ehash_visit_fn)(hd_store_t* st, hd_dval_t key, hd_dval_t val, void* udata);
int mds_ehash_foreach(hd_store_t* st, mds_ehash_visit_fn cb, void* udata);

// Structural verification of routing directory and all bucket headers
int mds_ehash_verify(hd_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
