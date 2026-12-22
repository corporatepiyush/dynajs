#ifndef DYN_DOCDB_DD_MIX_H
#define DYN_DOCDB_DD_MIX_H

#include <stddef.h>
#include <stdint.h>

#include "../ds/ds-roaring-bitmap.h"
#include "../mmapds/mds-store.h"

#ifdef __cplusplus
extern "C" {
#endif

// Forward declarations matching dd.h
struct dd_interval_s;

#define DD_MIX_MAGIC 0x44444958u
#define DD_MIX_VERSION 1u
#define DD_MIX_LEAF_MAGIC 0x44444C46u
#define DD_MIX_INT_MAGIC 0x4444494Eu
#define DD_MIX_POST_MAGIC 0x44445053u
#define DD_MIX_BLOB_MAGIC 0x4444424Cu

#define DD_MIX_POST_SINGLE 1u
#define DD_MIX_POST_SMALL 2u
#define DD_MIX_POST_ROAR 3u
#define DD_MIX_SMALL_MAX 16u

#define DD_MIX_FLAG_BLOB 1u
#define DD_MIX_L0_FLUSH_KEYS 4096u
#define DD_MIX_L0_SCAN_MERGE_MAX 512u
#define DD_MIX_MAX_HEIGHT 16u

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t root_p1;
    uint32_t height;
    uint32_t first_leaf_p1;
    uint32_t last_leaf_p1;
    uint32_t leaf_count;
    uint32_t int_count;
    uint32_t post_part_p1;
    uint32_t blob_part_p1;
    uint64_t total_keys;
    uint64_t total_entries;
    uint32_t multikey;
    uint32_t pad0;
} dd_mix_smeta_t;

_Static_assert(sizeof(dd_mix_smeta_t) <= 256, "dd_mix_smeta_t must fit in 256-byte smeta");

typedef struct {
    const uint8_t* lo;
    uint32_t lo_n;
    int lo_incl;
    const uint8_t* hi;
    uint32_t hi_n;
    int hi_incl;
    int exact;
} dd_mix_interval_t;

typedef int (*dd_mix_take_fn)(void* arg, const dyn_roar_t* post);
typedef int (*dd_mix_rep_fn)(void* arg, uint32_t docno);

typedef struct {
    const uint8_t* key;
    uint32_t klen;
    const dyn_roar_t* post;
} dd_mix_bulk_ent_t;

typedef struct dd_mix dd_mix_t;

int dd_mix_create(dd_mix_t** out, const char* dir_path, const mds_opts_t* opts, mds_budget_t* budget);
int dd_mix_open(dd_mix_t** out, const char* dir_path, const mds_opts_t* opts, mds_budget_t* budget);
void dd_mix_mark_unlink(dd_mix_t* mx);
void dd_mix_set_parent_dir(dd_mix_t* mx, const char* parent_dir);
void dd_mix_close(dd_mix_t* mx);

int dd_mix_add(dd_mix_t* mx, const uint8_t* key, uint32_t klen, uint32_t docno);
int dd_mix_remove(dd_mix_t* mx, const uint8_t* key, uint32_t klen, uint32_t docno);
// Returns 1 if key has at least one docno != self_docno (or any docno if self_docno == UINT32_MAX), 0 if ok, <0 err
int dd_mix_has_other(dd_mix_t* mx, const uint8_t* key, uint32_t klen, uint32_t self_docno);
// Bulk-load sorted distinct entries into an empty (or cleared) index
int dd_mix_bulk_load(dd_mix_t* mx, const dd_mix_bulk_ent_t* ents, size_t n);
// Flush L0 delta buffer into partitioned B+Tree
int dd_mix_flush(dd_mix_t* mx);

int dd_mix_scan(dd_mix_t* mx, const dd_mix_interval_t* iv, int niv, dyn_roar_t* out, uint64_t* keys_examined);
int dd_mix_walk(dd_mix_t* mx, const dd_mix_interval_t* iv, int niv, int rev, dd_mix_take_fn take, void* arg,
    uint64_t* keys_examined);
int dd_mix_walk_all(dd_mix_t* mx, int rev, dd_mix_take_fn take, void* arg, uint64_t* keys_examined);
uint64_t dd_mix_scan_card(dd_mix_t* mx, const dd_mix_interval_t* iv, int niv, uint64_t* keys_examined, uint64_t cap);

uint64_t dd_mix_entries(const dd_mix_t* mx);
int dd_mix_multikey(const dd_mix_t* mx);
void dd_mix_set_multikey(dd_mix_t* mx, int mk);

int dd_mix_compact(dd_mix_t* mx);
int dd_mix_persist(dd_mix_t* mx, int full);
mds_store_t* dd_mix_store_ptr(const dd_mix_t* mx);
mds_store_t* dd_mix_store_flushed(dd_mix_t* mx, int* out_rc);
int dd_mix_verify(dd_mix_t* mx);
void dd_mix_evict_cold(dd_mix_t* mx);
void dd_mix_stats(dd_mix_t* mx, mds_stats_t* out);
int dd_mix_attach_budget(dd_mix_t* mx, mds_budget_t* budget);

#ifdef __cplusplus
}
#endif

#endif