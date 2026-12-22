#ifndef DDDS_STORE_H
#define DDDS_STORE_H

#include "dd-ds-sys.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ddds_store ddds_store_t;
void ddds_store_set_sequential(ddds_store_t* st, int sequential);
void ddds_store_evict_slab(ddds_store_t* st, uint32_t slab_id);

// Create a new per-instance store (path == NULL => in-memory, path != NULL => disk directory)
int ddds_store_create(ddds_kind_t kind, const ddds_opts_t* opts, ddds_store_t** out);

// Open an existing disk-backed per-instance store (verifies header & meta CRCs, fails closed if DIRTY)
int ddds_store_open(ddds_kind_t kind, const ddds_opts_t* opts, ddds_store_t** out);

// Close store cleanly (updates CRCs, clears DIRTY, non-blocking MS_ASYNC only; NEVER hard-syncs)
int ddds_store_close(ddds_store_t* st);

// Access meta header, partitioned part-table entries, and routing inline via offset-0 prefix (zero cross-TU call)
typedef struct {
    ddds_meta_hdr_t* active_hdr;
    ddds_part_entry_t* part_blk0;
    _Atomic(ddds_part_entry_t**) part_blks;
    uint32_t part_size;
    uint32_t meta_part_size;
    uint32_t part_blk_mask;
    uint8_t part_shift;
    uint8_t part_blk_shift;
    uint8_t is_disk;
    uint8_t read_only;
    _Atomic uint8_t closed;
    uint8_t pad0[3];
} ddds_store_prefix_t;

static inline ddds_meta_hdr_t* ddds_store_hdr(ddds_store_t* st)
{
    return ((ddds_store_prefix_t*)(void*)st)->active_hdr;
}
static inline const ddds_meta_hdr_t* ddds_store_hdr_const(const ddds_store_t* st)
{
    return ((const ddds_store_prefix_t*)(const void*)st)->active_hdr;
}
static inline void* ddds_store_smeta(ddds_store_t* st)
{
    return (void*)ddds_store_hdr(st)->smeta;
}
static inline const void* ddds_store_smeta_const(const ddds_store_t* st)
{
    return (const void*)ddds_store_hdr_const(st)->smeta;
}
static inline ddds_part_entry_t* ddds_store_part_entry(ddds_store_t* st, uint32_t part_id)
{
    ddds_store_prefix_t* p = (ddds_store_prefix_t*)(void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    ddds_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline const ddds_part_entry_t* ddds_store_part_entry_const(const ddds_store_t* st, uint32_t part_id)
{
    const ddds_store_prefix_t* p = (const ddds_store_prefix_t*)(const void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    ddds_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline uint32_t ddds_store_part_count(const ddds_store_t* st)
{
    return ddds_store_hdr_const(st)->part_count;
}
static inline uint32_t ddds_store_part_size(const ddds_store_t* st)
{
    return ((const ddds_store_prefix_t*)(const void*)st)->part_size;
}
static inline uint32_t ddds_store_meta_part_size(const ddds_store_t* st)
{
    return ((const ddds_store_prefix_t*)(const void*)st)->meta_part_size;
}
static inline uint32_t ddds_store_part_shift(const ddds_store_t* st)
{
    return (uint32_t)((const ddds_store_prefix_t*)(const void*)st)->part_shift;
}
static inline int ddds_store_is_readonly(const ddds_store_t* st)
{
    return (int)((const ddds_store_prefix_t*)(const void*)st)->read_only;
}
static inline int ddds_store_is_disk(const ddds_store_t* st)
{
    return (int)((const ddds_store_prefix_t*)(const void*)st)->is_disk;
}

// Mark meta dirty (coarse fallback marks active routing/part blocks dirty; fine helpers narrow CRC/flush scope)
void ddds_store_mark_meta_dirty(ddds_store_t* st);
void ddds_store_mark_part_meta_dirty(ddds_store_t* st, uint32_t part_id);
void ddds_part_set_used(ddds_store_t* st, uint32_t part_id, uint32_t used_bytes);

// Initialize a standard 64-byte per-data-partition metadata header at offset 0 of a partition
static inline void ddds_dpart_hdr_init(ddds_dpart_hdr_t* hdr, uint32_t part_id, ddds_kind_t kind, uint32_t used_bytes)
{
    memset(hdr, 0, sizeof(*hdr));
    hdr->magic = DDDS_DPART_MAGIC;
    hdr->part_id = part_id;
    hdr->ds_kind = (uint32_t)kind;
    hdr->flags = DDDS_PART_ACTIVE;
    hdr->used_bytes = used_bytes;
}

// Partition lifecycle (per-instance slab packing up to 16 MiB/slab, unlinks empty slabs)
int ddds_part_alloc(ddds_store_t* st, uint32_t flags, uint32_t* out_part_id);
int ddds_part_free(ddds_store_t* st, uint32_t part_id);

// Acquire/release mapped pointer to a partition (pins slab in Partition LRU Map Cache + per-partition RW-lock)
int ddds_part_acquire_ro(ddds_store_t* st, uint32_t part_id, const void** out_ptr);
void ddds_part_release_ro(ddds_store_t* st, uint32_t part_id);
int ddds_part_acquire_rw(ddds_store_t* st, uint32_t part_id, void** out_ptr);
void ddds_part_release_rw(ddds_store_t* st, uint32_t part_id, int modified);

// Batch scatter-gather prefetch across partition IDs (Linux process_madvise PIDFD_SELF / macOS F_RDADVISEV)
void ddds_part_prefetch(ddds_store_t* st, const uint32_t* part_ids, size_t n, int keep_hot);

// User-controlled durability (ONLY place that calls msync(MS_SYNC) + F_BARRIERFSYNC/F_FULLFSYNC/fdatasync/fsync)
int ddds_store_persist(ddds_store_t* st, int full);

// Two-phase dup(fd) persist plan: JS thread preps CRCs & dups fds (~20us), worker syncs fds lock-free (0 HTTP 500s)
typedef struct {
    ddds_store_t* st;
    uint64_t start_gen;
    uint32_t nslabs;
    uint32_t* slab_ids;
    uint32_t* slab_crcs;
    int* data_fds;
    uint32_t ndata_fds;
    int meta_fd;
    int dir_fd;
    uint32_t sb_slot;
    uint8_t sb_pending;
    ddds_meta_hdr_t sb_hdr;
} ddds_persist_plan_t;

void ddds_persist_plan_init(ddds_persist_plan_t* p);
void ddds_persist_plan_free(ddds_persist_plan_t* p);
int ddds_store_persist_prep(ddds_store_t* st, ddds_persist_plan_t* p);
int ddds_store_persist_sync_data(ddds_persist_plan_t* p, int full);
int ddds_store_persist_commit_meta(ddds_persist_plan_t* p, int full, int* out_clean);
int ddds_store_persist_sync_meta(ddds_persist_plan_t* p, int full);
void ddds_store_persist_finish_meta(ddds_persist_plan_t* p, int sync_rc);

// Full CRC32C verification of meta.mds and all live partition data
int ddds_store_verify(ddds_store_t* st);

// Explicit cold eviction across mapped slabs (respects OS semantics)
void ddds_store_evict_cold(ddds_store_t* st);

// Repacks sparse slabs via uncached temp files and unlinks dead slabs
int ddds_store_compact(ddds_store_t* st);

// Live observability telemetry
void ddds_store_stats(ddds_store_t* st, ddds_stats_t* out);

// Fast O(1) disk byte total (zero syscalls / zero mincore)
uint64_t ddds_store_disk_bytes(const ddds_store_t* st);

// Promote heap-backed slab 0 to fixed-base anon mmap before concurrent async pins
int ddds_store_promote_if_heap(ddds_store_t* st);

// Return slab ID backing part_id (or DDDS_INVALID_ID)
uint32_t ddds_part_slab_id(const ddds_store_t* st, uint32_t part_id);

#ifdef __cplusplus
}
#endif

#endif
