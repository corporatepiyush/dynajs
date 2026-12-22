#ifndef MDS_TRIE_H
#define MDS_TRIE_H

#include "tr-val.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MDS_TRIE_MAGIC 0x4D445452u
#define MDS_TRIE_EDGE_MAX 16u

// 48-byte path-compressed radix trie node (inline 1..16B edge label, 0 padding)
typedef struct {
    uint32_t first_child;
    uint32_t next_sibling;
    uint32_t sub_count;
    uint8_t pfx_len;
    uint8_t has_val;
    uint8_t flags;
    uint8_t pad0;
    uint8_t pfx[MDS_TRIE_EDGE_MAX];
    tr_dval_t val;
} mds_trie_node_t;

_Static_assert(sizeof(mds_trie_node_t) == 48, "mds_trie_node_t must be 48 bytes");

typedef struct {
    uint32_t magic;
    uint32_t key_mode;
    uint32_t root_id;
    uint32_t cidr_root_id;
    uint32_t node_count;
    uint32_t free_head;
    uint32_t nodes_per_part;
    uint32_t num_parts;
    uint32_t active_blob_part;
    uint32_t pad0;
    uint64_t size;
} mds_trie_smeta_t;

_Static_assert(sizeof(mds_trie_smeta_t) <= 256, "mds_trie_smeta_t must fit in smeta[256]");

typedef struct {
    uint8_t* key;
    size_t key_len;
    tr_dval_t val;
} mds_trie_entry_t;

int mds_trie_init(tr_store_t* st, uint32_t key_mode);
int mds_trie_validate_open(tr_store_t* st);
uint64_t mds_trie_size(const tr_store_t* st);
uint32_t* mds_trie_blob_part_ptr(tr_store_t* st);

int mds_trie_set(tr_store_t* st, int use_cidr, const uint8_t* key, size_t len, tr_dval_t val);
int mds_trie_get(tr_store_t* st, int use_cidr, const uint8_t* key, size_t len, tr_dval_t* out_val, int* out_found);
int mds_trie_delete(tr_store_t* st, int use_cidr, const uint8_t* key, size_t len, int* out_existed);
int mds_trie_has_prefix(tr_store_t* st, const uint8_t* pfx, size_t len, int* out_has);
int mds_trie_longest_prefix(tr_store_t* st, int use_cidr, const uint8_t* key, size_t len,
    size_t* out_match_len, tr_dval_t* out_val, int* out_found);
int mds_trie_with_prefix(tr_store_t* st, const uint8_t* pfx, size_t len,
    mds_trie_entry_t** out_entries, size_t* out_n);
void mds_trie_entries_free(mds_trie_entry_t* entries, size_t n);
int mds_trie_clear(tr_store_t* st);
int mds_trie_compact(tr_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
