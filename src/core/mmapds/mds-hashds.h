#ifndef MDS_HASHDS_H
#define MDS_HASHDS_H

#include "mds-ehash.h"

#ifdef __cplusplus
extern "C" {
#endif

// Family 5 hash-backed structures over mds_ehash: Multiset, Multimap, BiMap, Table
#define MDS_MSET_MAGIC 0x4D444D53u
#define MDS_MMAP_MAGIC 0x4D444D4Du
#define MDS_BMAP_MAGIC 0x4D44424Du
#define MDS_TBL_MAGIC 0x4D445442u

// Sub-header sits at offset 64 inside smeta[256], leaving [0..63] for mds_ehash_smeta_t
#define MDS_EH_EXTRA_OFF 64u

typedef struct {
    uint32_t sub_magic;
    uint32_t reserved;
    uint64_t total_size;
} mds_mset_extra_t;

typedef struct {
    uint32_t sub_magic;
    uint32_t node_epp;
    uint64_t total_vals;
    uint32_t node_used;
    uint32_t free_head;
    uint32_t list_parts;
    uint32_t list_dir_pid;
    uint32_t list_pids[32];
} mds_mmap_extra_t;

typedef struct {
    uint32_t sub_magic;
    uint32_t reserved;
    uint64_t pair_count;
} mds_bmap_extra_t;

typedef struct {
    uint32_t sub_magic;
    uint32_t reserved;
    uint64_t cell_count;
} mds_tbl_extra_t;

_Static_assert(MDS_EH_EXTRA_OFF + sizeof(mds_mset_extra_t) <= 256, "mset extra fits smeta");
_Static_assert(MDS_EH_EXTRA_OFF + sizeof(mds_mmap_extra_t) <= 256, "mmap extra fits smeta");
_Static_assert(MDS_EH_EXTRA_OFF + sizeof(mds_bmap_extra_t) <= 256, "bmap extra fits smeta");
_Static_assert(MDS_EH_EXTRA_OFF + sizeof(mds_tbl_extra_t) <= 256, "tbl extra fits smeta");

typedef struct {
    dval_t val;
    uint32_t next;
    uint32_t state;
    uint64_t pad;
} mds_mm_node_t;

_Static_assert(sizeof(mds_mm_node_t) == 32, "mds_mm_node_t must be 32 bytes");

// Multiset
int mds_mset_init(mds_store_t* st);
uint64_t mds_mset_size(const mds_store_t* st);
uint64_t mds_mset_total(const mds_store_t* st);
int mds_mset_add(mds_store_t* st, const char* key, size_t klen, uint64_t n, uint64_t* out_count);
int mds_mset_remove(mds_store_t* st, const char* key, size_t klen, uint64_t n, uint64_t* out_count);
int mds_mset_count(mds_store_t* st, const char* key, size_t klen, uint64_t* out_count);
int mds_mset_set_count(mds_store_t* st, const char* key, size_t klen, uint64_t count);
int mds_mset_del(mds_store_t* st, const char* key, size_t klen, int* out_existed);
int mds_mset_clear(mds_store_t* st);

// Multimap
int mds_mmap_init(mds_store_t* st);
uint64_t mds_mmap_size(const mds_store_t* st);
uint64_t mds_mmap_key_count(const mds_store_t* st);
int mds_mmap_put(mds_store_t* st, const char* key, size_t klen, dval_t val);
int mds_mmap_get(mds_store_t* st, const char* key, size_t klen, dval_t** out_vals, size_t* out_n);
int mds_mmap_count(mds_store_t* st, const char* key, size_t klen, uint32_t* out_count);
int mds_mmap_del(mds_store_t* st, const char* key, size_t klen, uint32_t* out_removed);
int mds_mmap_remove_at(mds_store_t* st, const char* key, size_t klen, uint32_t idx, dval_t* out_val, int* out_found);
int mds_mmap_read_chain(mds_store_t* st, dval_t packed_hdr, dval_t** out_vals, size_t* out_n);

// BiMap
int mds_bmap_init(mds_store_t* st);
uint64_t mds_bmap_size(const mds_store_t* st);
int mds_bmap_set(mds_store_t* st, const char* key, size_t klen, const char* val, size_t vlen, int force);
int mds_bmap_get(mds_store_t* st, const char* key, size_t klen, dval_t* out_val, int* out_found);
int mds_bmap_key_of(mds_store_t* st, const char* val, size_t vlen, dval_t* out_key, int* out_found);
int mds_bmap_del(mds_store_t* st, const char* key, size_t klen, int* out_existed);
int mds_bmap_del_val(mds_store_t* st, const char* val, size_t vlen, int* out_existed);
int mds_bmap_clear(mds_store_t* st);

// Table
int mds_tbl_init(mds_store_t* st);
uint64_t mds_tbl_size(const mds_store_t* st);
int mds_tbl_put(mds_store_t* st, const char* row, size_t rlen, const char* col, size_t clen, dval_t val);
int mds_tbl_get(mds_store_t* st, const char* row, size_t rlen, const char* col, size_t clen,
    dval_t* out_val, int* out_found);
int mds_tbl_del(mds_store_t* st, const char* row, size_t rlen, const char* col, size_t clen, int* out_existed);
int mds_tbl_clear(mds_store_t* st);
int mds_tbl_decode_key(const uint8_t* raw, size_t raw_len, const char** out_row, size_t* out_rlen,
    const char** out_col, size_t* out_clen);

#ifdef __cplusplus
}
#endif

#endif
