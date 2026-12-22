#ifndef DYN_DOCDB_DD_IDHASH_H
#define DYN_DOCDB_DD_IDHASH_H

#include "dd-id-val.h"

#ifdef __cplusplus
extern "C" {
#endif

// Hash-prefix partitioned 16-way SIMD SwissHash with bucket-local inline arena & Split-Block Bloom
#define DD_IDH_MAGIC 0x4D444548u
#define DD_IDH_LOCAL_MAX 128u

typedef struct {
    uint32_t magic;
    uint32_t global_depth;
    uint64_t size;
    uint32_t active_blob_part;
    uint32_t flags;
} dd_idhash_smeta_t;

_Static_assert(sizeof(dd_idhash_smeta_t) <= 64, "dd_idhash_smeta_t must fit in smeta[0..63]");

int dd_idhash_init(ddid_store_t* st);
int dd_idhash_validate_open(const ddid_store_t* st);
uint64_t dd_idhash_size(const ddid_store_t* st);
uint32_t* dd_idhash_blob_part_ptr(ddid_store_t* st);
void dd_idhash_release_ext_val(ddid_store_t* st, ddid_dval_t v);

int dd_idhash_get(ddid_store_t* st, ddid_dval_t key, ddid_dval_t* out_val, int* out_found);
int dd_idhash_set(ddid_store_t* st, ddid_dval_t key, ddid_dval_t val, int* out_replaced);
int dd_idhash_del(ddid_store_t* st, ddid_dval_t key, int* out_existed);
int dd_idhash_clear(ddid_store_t* st);
int dd_idhash_compact(ddid_store_t* st);

// Batched scatter-gather lookup with vectored prefetch (safe under worker threads)
int dd_idhash_get_many(ddid_store_t* st, const ddid_dval_t* keys, size_t n, ddid_dval_t* out_vals, uint8_t* out_found);

// Zero-allocation raw string/bytes key helpers (inline <= 128B keys in bucket arena; readOnly-safe get)
int dd_idhash_get_raw(ddid_store_t* st, uint8_t key_kind, const uint8_t* data, size_t len, ddid_dval_t* out_val, int* out_found);
int dd_idhash_set_raw(ddid_store_t* st, uint8_t key_kind, const uint8_t* data, size_t len, ddid_dval_t val, int* out_replaced);
int dd_idhash_del_raw(ddid_store_t* st, uint8_t key_kind, const uint8_t* data, size_t len, int* out_existed);

// Inline-capable raw value helpers: <= 128B string/bytes values live directly inside the bucket arena (1 fault!)
int dd_idhash_get_raw_val(ddid_store_t* st, uint8_t key_kind, const uint8_t* data, size_t len,
    ddid_dval_t* out_val, uint8_t* local_buf, size_t local_cap, size_t* out_local_len, uint8_t* out_local_tag, int* out_found);
int dd_idhash_set_raw_strval(ddid_store_t* st, uint8_t key_kind, const uint8_t* data, size_t len,
    const char* vstr, size_t vlen, int* out_replaced);

// Snapshot-safe raw visitor (passes key bytes & either bucket-local value bytes or external ddid_dval_t)
typedef int (*dd_idhash_visit_raw_fn)(ddid_store_t* st, uint8_t ktag, const uint8_t* kdata, size_t klen,
    ddid_dval_t val, const uint8_t* vlocal, size_t vlen, uint8_t vtag, void* udata);
int dd_idhash_foreach_raw(ddid_store_t* st, dd_idhash_visit_raw_fn cb, void* udata);

// Legacy visitor for external ddid_dval_t callers
typedef int (*dd_idhash_visit_fn)(ddid_store_t* st, ddid_dval_t key, ddid_dval_t val, void* udata);
int dd_idhash_foreach(ddid_store_t* st, dd_idhash_visit_fn cb, void* udata);

// Structural verification of routing directory and all bucket headers
int dd_idhash_verify(ddid_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
