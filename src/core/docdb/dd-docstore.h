#ifndef DYN_DOCDB_DD_DOCSTORE_H
#define DYN_DOCDB_DD_DOCSTORE_H

#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

#include "../bson/bson.h"
#include "dd-ds-store.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DD_DS_MAGIC 0x44445354u
#define DD_DS_VERSION 1u
#define DD_DIR_MAGIC 0x44444452u
#define DD_DPART_MAGIC 0x44445054u
#define DD_LARGE_MAGIC 0x44444C47u

#define DD_DS_L1_ROOTS 16u
#define DD_SLOT_LARGE_P1 0xFFFFFFFFu
#define DD_REC_FLAG_FIDX 1u
#define DD_FIDX_MIN_FIELDS 16u
#define DD_FIDX_MAX_BSON 65500u

typedef struct {
    // 0 = free, 1..0xFFFFFFFE = (part_id + 1), 0xFFFFFFFF = large doc
    uint32_t p1;
    // free: next free docno (UINT32_MAX = end); data: byte offset; large: large_id
    uint32_t off;
} dd_slot_t;

_Static_assert(sizeof(dd_slot_t) == 8, "dd_slot_t must be 8 bytes");

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t nslots;
    uint32_t count;
    uint32_t free_head;
    uint32_t nfree;
    uint32_t data_head_p1;
    uint32_t data_tail_p1;
    uint32_t data_part_count;
    uint32_t large_count;
    uint32_t l2_cap;
    uint32_t l1_cap;
    uint64_t next_large_id;
    uint64_t live_bytes;
    uint64_t dead_bytes;
    uint64_t large_bytes;
    uint64_t coll_version;
    uint32_t l1_roots[DD_DS_L1_ROOTS];
} dd_ds_smeta_t;

_Static_assert(sizeof(dd_ds_smeta_t) <= 256, "dd_ds_smeta_t must fit in 256-byte smeta");

typedef struct {
    uint32_t magic;
    uint32_t level;
    uint32_t count;
    uint32_t rsv[5];
} dd_dir_hdr_t;

_Static_assert(sizeof(dd_dir_hdr_t) == 32, "dd_dir_hdr_t must be 32 bytes");

typedef struct {
    uint32_t magic;
    uint32_t prev_p1;
    uint32_t next_p1;
    uint32_t used;
    uint32_t live_count;
    uint32_t live_bytes;
    uint32_t dead_bytes;
    uint32_t free_head_off;
} dd_data_part_hdr_t;

_Static_assert(sizeof(dd_data_part_hdr_t) == 32, "dd_data_part_hdr_t must be 32 bytes");

typedef struct {
    uint32_t docno;
    uint32_t alloc_cap;
    uint16_t flags;
    uint16_t bson_off;
} dd_rec_hdr_t;

_Static_assert(sizeof(dd_rec_hdr_t) == 12, "dd_rec_hdr_t must be 12 bytes");

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t large_id;
    uint32_t docno;
    uint32_t bson_len;
    uint32_t data_crc32c;
    uint32_t hdr_crc32c;
    uint32_t reserved;
} dd_large_hdr_t;

_Static_assert(sizeof(dd_large_hdr_t) == 32, "dd_large_hdr_t must be 32 bytes");

typedef struct {
    uint32_t large_id;
    uint32_t docno;
    uint32_t bson_len;
    // bit 0 = is_mmap, bit 1 = dirty_disk, bit 2 = retired
    uint32_t flags;
    // points to BSON bytes (or mapping base + 32 when disk mmap)
    uint8_t* ptr;
    void* map_base;
    size_t map_len;
    int fd;
} dd_large_ent_t;

typedef struct {
    uint32_t pid;
    uint32_t off;
} dd_pend_del_t;

typedef struct dd_docstore {
    ddds_store_t* st;
    char* dir_path;
    char* parent_dir;
    uint32_t part_size;
    uint32_t max_inline;
    uint32_t l2_cap;
    uint32_t l1_cap;
    uint64_t l2_inv;
    // active append partition (0 = allocate new on next insert)
    uint32_t append_p1;
    // small ring of data partitions with intra-partition free slots (pid + 1, 0 = empty)
    uint32_t free_hint_p1[8];
    uint32_t free_hint_pos;
    // cached L2 partition IDs (0 = none, pid + 1)
    uint32_t* l2_parts;
    uint32_t l2_parts_cap;
    dd_large_ent_t* large;
    uint32_t nlarge;
    uint32_t caplarge;
    uint32_t* retired_parts;
    uint32_t nret_parts;
    uint32_t capret_parts;
    uint32_t* retired_large;
    uint32_t nret_large;
    uint32_t capret_large;
    dd_pend_del_t* pending_dels;
    uint32_t npend_dels;
    uint32_t cappend_dels;
    _Atomic uint32_t refs;
    uint32_t async_pins;
    uint8_t is_disk;
    uint8_t read_only;
    uint8_t unlink_on_close;
    uint8_t pad0;
    pthread_rwlock_t rt_rwlock;
} dd_docstore_t;

// 2-slot stack read cache: pins 1 L2 dir partition + 1 data partition
typedef struct {
    dd_docstore_t* ds;
    uint32_t dir_part;
    const uint8_t* dir_ptr;
    uint32_t data_part;
    const uint8_t* data_ptr;
    uint8_t use_rwlock;
    uint8_t rwlocked;
    uint8_t evict_cold;
    uint8_t pad;
} dd_doc_rc_t;

typedef struct {
    uint16_t hash16;
    uint16_t off;
} dd_fidx_ent_t;

int dd_docstore_create(dd_docstore_t** out, const char* dir_path, const ddds_opts_t* opts);
int dd_docstore_open(dd_docstore_t** out, const char* dir_path, const ddds_opts_t* opts);
void dd_docstore_retain(dd_docstore_t* ds);
void dd_docstore_release(dd_docstore_t* ds);
void dd_docstore_mark_unlink(dd_docstore_t* ds);
void dd_docstore_set_parent_dir(dd_docstore_t* ds, const char* parent_dir);

int dd_docstore_pin_async(dd_docstore_t* ds);
void dd_docstore_unpin_async(dd_docstore_t* ds);

uint32_t dd_docstore_nslots(const dd_docstore_t* ds);
uint32_t dd_docstore_count(const dd_docstore_t* ds);
uint64_t dd_docstore_live_bytes(const dd_docstore_t* ds);
uint64_t dd_docstore_version(const dd_docstore_t* ds);
void dd_docstore_set_version(dd_docstore_t* ds, uint64_t ver);

int dd_docstore_alloc_slot(dd_docstore_t* ds, uint32_t* out_docno);
int dd_docstore_unslot(dd_docstore_t* ds, uint32_t docno);
int dd_docstore_put_at(dd_docstore_t* ds, uint32_t docno, const uint8_t* bson, uint32_t len);
int dd_docstore_replace(dd_docstore_t* ds, uint32_t docno, const uint8_t* bson, uint32_t len);
int dd_docstore_remove(dd_docstore_t* ds, uint32_t docno);
int dd_docstore_clear(dd_docstore_t* ds);

// Zero-copy pinned read cache helpers
void dd_doc_rc_init(dd_doc_rc_t* rc, dd_docstore_t* ds, int use_rwlock);
void dd_doc_rc_release(dd_doc_rc_t* rc);
int dd_doc_rc_slot(dd_doc_rc_t* rc, uint32_t docno, dd_slot_t* out_slot);
const uint8_t* dd_doc_rc_get(dd_doc_rc_t* rc, uint32_t docno, uint32_t* out_len);
const uint8_t* dd_doc_rc_get_slot(dd_doc_rc_t* rc, dd_slot_t slot, uint32_t* out_len);
const uint8_t* dd_doc_rc_get_slot_with_fidx(dd_doc_rc_t* rc, dd_slot_t slot, uint32_t* out_len,
    const uint8_t** out_fidx, uint16_t* out_bson_off);
// Returns BSON pointer AND optional wide-doc field-index base (NULL if doc has no field index)
const uint8_t* dd_doc_rc_get_with_fidx(dd_doc_rc_t* rc, uint32_t docno, uint32_t* out_len,
    const uint8_t** out_fidx, uint16_t* out_bson_off);
// Snapshot array of dd_slot_t[0..nslots-1] for zero-copy async workers (caller frees)
int dd_docstore_snap_slots(dd_docstore_t* ds, dd_slot_t** out_slots, uint32_t* out_nslots);

// Sorted scatter-gather OS prefetch for a batch of docnos (no-op for in-memory stores or n < 8)
void dd_docstore_prefetch_docs(dd_docstore_t* ds, const uint32_t* docnos, uint32_t n, int keep_hot);

// Wide-doc O(log F) top-level field lookup (inline fast path skips stack spill when fidx == NULL)
int dd_doc_find_field_indexed(const uint8_t* bson, const uint8_t* fidx, uint16_t bson_off, const char* key, size_t klen,
    dyn_bson_val* out);

static inline int dd_doc_find_field(const uint8_t* bson, const uint8_t* fidx, uint16_t bson_off, const char* key,
    size_t klen, dyn_bson_val* out)
{
    if (__builtin_expect(!fidx || bson_off < 8u, 1))
        return dyn_bson_find(bson, key, klen, out);
    return dd_doc_find_field_indexed(bson, fidx, bson_off, key, klen, out);
}

// Partition-grouped sequential scan callback (return non-zero to stop)
typedef int (*dd_doc_scan_fn)(void* ud, uint32_t docno, const uint8_t* bson, uint32_t bson_len,
    const uint8_t* fidx, uint16_t bson_off);
int dd_docstore_scan(dd_docstore_t* ds, int evict_cold, dd_doc_scan_fn fn, void* ud);

// Lifecycle & durability
int dd_docstore_compact(dd_docstore_t* ds);
int dd_docstore_persist(dd_docstore_t* ds, int full);
int dd_docstore_verify(dd_docstore_t* ds);
void dd_docstore_evict_cold(dd_docstore_t* ds);
void dd_docstore_stats(dd_docstore_t* ds, ddds_stats_t* out);
uint64_t dd_docstore_disk_bytes(const dd_docstore_t* ds);
ddds_store_t* dd_docstore_store(dd_docstore_t* ds);
int dd_docstore_dup_dirty_large_fds(dd_docstore_t* ds, int** out_fds, uint32_t* out_n, uint32_t* out_cap, int* out_dir_fd);
void dd_docstore_clear_dirty_large(dd_docstore_t* ds, int committed);

#ifdef __cplusplus
}
#endif

#endif