#ifndef DYN_KV_MAN_H
#define DYN_KV_MAN_H

#include "kv-sst.h"
#include "kv-vslab.h"

#define KV_NUM_MAX ((uint64_t)1 << 62)
#define KV_META_VERSION 2u
#define KV_HDR_DIRTY 1u

// 128-byte dual-slot A/B superblock at offset 0 (Slot 0) and 4096 (Slot 1) of meta.kv
typedef struct {
    char magic[8];
    uint32_t format_version;
    uint32_t endian_tag;
    uint32_t partition_size;
    uint32_t meta_part_size;
    uint32_t flags;
    uint32_t active_slot;
    uint64_t clean_gen;
    uint64_t last_seq;
    uint64_t next_num;
    uint32_t table_count;
    uint32_t vslab_count;
    uint32_t rtomb_count;
    uint32_t state_blk_start;
    uint32_t state_blk_count;
    uint32_t state_bytes;
    uint32_t state_crc32c;
    uint32_t meta_blk_count;
    uint8_t reserved[36];
    uint32_t header_crc32c;
} kv_meta_hdr_t;

_Static_assert(sizeof(kv_meta_hdr_t) == 128u, "kv_meta_hdr_t must be 128B");

typedef struct {
    uint64_t num, entries, bytes, max_seq;
    kv_sst_t* t;
    uint8_t* key;
    uint16_t lo, hi;
    uint8_t level, synced, committed;
} kv_tab_t;

typedef struct {
    kv_tab_t* tab;
    uint32_t n, cap;
} kv_list_t;

typedef struct {
    uint64_t num;
    uint64_t file_bytes;
    uint64_t total_bytes;
    uint64_t live_bytes;
    uint32_t total_count;
    uint32_t live_count;
    uint8_t synced;
    uint8_t gc_mark;
    uint8_t committed;
    kv_vslab_t* vs;
} kv_vslab_ent_t;

// Range tombstone: start (slen bytes) followed by end (elen bytes)
typedef struct {
    uint8_t* key;
    uint16_t slen, elen;
    uint64_t seq;
} kv_rtomb_t;

// Live LSM version: L0..L6 SSTables, Value Slabs (sorted by num), and active Range Tombstones
typedef struct {
    kv_list_t lvl[KV_LEVELS];
    kv_vslab_ent_t* vslabs;
    uint32_t nvslabs, cap_vslabs;
    kv_rtomb_t* rtombs;
    uint32_t nrtombs, cap_rtombs;
    uint64_t next_num;
    uint64_t seq;
} kv_ver_t;

// Partitioned A/B manifest file state (meta.kv)
typedef struct {
    int fd;
    uint32_t part_size;
    uint32_t meta_part_size;
    uint32_t active_slot;
    uint64_t file_bytes;
    kv_meta_hdr_t hdr;
} kv_man_t;

void kv_ver_init(kv_ver_t* v);
void kv_ver_free(kv_ver_t* v);
int kv_ver_reserve_tab(kv_ver_t* v, uint32_t level, uint32_t add);
int kv_ver_reserve_vslabs(kv_ver_t* v, uint32_t add);
int kv_ver_insert_tab(kv_ver_t* v, const kv_tab_t* t);
int kv_ver_remove_tab(kv_ver_t* v, uint64_t num, kv_tab_t* out_removed);
kv_tab_t* kv_ver_find_tab(const kv_ver_t* v, uint64_t num);
uint32_t kv_ver_lower(const kv_list_t* l, const void* key, size_t klen);

int kv_ver_add_vslab(kv_ver_t* v, const kv_vslab_ent_t* e);
kv_vslab_ent_t* kv_ver_find_vslab(const kv_ver_t* v, uint64_t num);
void kv_ver_remove_vslab(kv_ver_t* v, uint64_t num);

int kv_ver_add_rtomb(kv_ver_t* v, const uint8_t* start, uint16_t slen, const uint8_t* end, uint16_t elen,
    uint64_t seq);
void kv_ver_coalesce_rtombs(kv_ver_t* v, uint64_t min_snap);
uint64_t kv_ver_rtomb_max_seq(const kv_rtomb_t* rtombs, uint32_t n, const void* key, size_t klen, uint64_t snap);
int kv_ver_clone_rtombs(const kv_ver_t* src, kv_rtomb_t** out, uint32_t* out_n);
void kv_rtombs_free(kv_rtomb_t* r, uint32_t n);

// Atomic Dual-Slot A/B meta.kv operations
int kv_man_open(kv_man_t* m, const char* dir, uint32_t expect_ps, uint32_t expect_mps, int read_only, int create,
    kv_ver_t* ver, int* out_created);
int kv_man_mark_dirty(kv_man_t* m);
int kv_man_clear_slot_dirty(kv_man_t* m, uint32_t slot, kv_meta_hdr_t* slot_hdr);
int kv_man_commit(kv_man_t* m, const kv_ver_t* ver, int clear_dirty, int do_barrier, int full);
int kv_man_verify(const kv_man_t* m);
void kv_man_close(kv_man_t* m);

#endif
