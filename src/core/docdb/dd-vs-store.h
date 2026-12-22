#ifndef DDVS_STORE_H
#define DDVS_STORE_H

#include "dd-vs-sys.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ddvs_store ddvs_store_t;
void ddvs_store_set_sequential(ddvs_store_t* st, int sequential);
void ddvs_store_evict_slab(ddvs_store_t* st, uint32_t slab_id);

// Create a new per-instance store (path == NULL => in-memory, path != NULL => disk directory)
int ddvs_store_create(ddvs_kind_t kind, const ddvs_opts_t* opts, ddvs_store_t** out);

// Open an existing disk-backed per-instance store (verifies header & meta CRCs, fails closed if DIRTY)
int ddvs_store_open(ddvs_kind_t kind, const ddvs_opts_t* opts, ddvs_store_t** out);

// Close store cleanly (updates CRCs, clears DIRTY, non-blocking MS_ASYNC only; NEVER hard-syncs)
int ddvs_store_close(ddvs_store_t* st);

// Access meta header, partitioned part-table entries, and routing inline via offset-0 prefix (zero cross-TU call)
typedef struct {
    ddvs_meta_hdr_t* active_hdr;
    ddvs_part_entry_t* part_blk0;
    _Atomic(ddvs_part_entry_t**) part_blks;
    uint32_t part_size;
    uint32_t meta_part_size;
    uint32_t part_blk_mask;
    uint8_t part_shift;
    uint8_t part_blk_shift;
    uint8_t is_disk;
    uint8_t read_only;
    _Atomic uint8_t closed;
    uint8_t pad0[3];
} ddvs_store_prefix_t;

static inline ddvs_meta_hdr_t* ddvs_store_hdr(ddvs_store_t* st)
{
    return ((ddvs_store_prefix_t*)(void*)st)->active_hdr;
}
static inline const ddvs_meta_hdr_t* ddvs_store_hdr_const(const ddvs_store_t* st)
{
    return ((const ddvs_store_prefix_t*)(const void*)st)->active_hdr;
}
static inline void* ddvs_store_smeta(ddvs_store_t* st)
{
    return (void*)ddvs_store_hdr(st)->smeta;
}
static inline const void* ddvs_store_smeta_const(const ddvs_store_t* st)
{
    return (const void*)ddvs_store_hdr_const(st)->smeta;
}
static inline ddvs_part_entry_t* ddvs_store_part_entry(ddvs_store_t* st, uint32_t part_id)
{
    ddvs_store_prefix_t* p = (ddvs_store_prefix_t*)(void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    ddvs_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline const ddvs_part_entry_t* ddvs_store_part_entry_const(const ddvs_store_t* st, uint32_t part_id)
{
    const ddvs_store_prefix_t* p = (const ddvs_store_prefix_t*)(const void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    ddvs_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline uint32_t ddvs_store_part_count(const ddvs_store_t* st)
{
    return ddvs_store_hdr_const(st)->part_count;
}
static inline uint32_t ddvs_store_part_size(const ddvs_store_t* st)
{
    return ((const ddvs_store_prefix_t*)(const void*)st)->part_size;
}
static inline uint32_t ddvs_store_meta_part_size(const ddvs_store_t* st)
{
    return ((const ddvs_store_prefix_t*)(const void*)st)->meta_part_size;
}
static inline uint32_t ddvs_store_part_shift(const ddvs_store_t* st)
{
    return (uint32_t)((const ddvs_store_prefix_t*)(const void*)st)->part_shift;
}
static inline int ddvs_store_is_readonly(const ddvs_store_t* st)
{
    return (int)((const ddvs_store_prefix_t*)(const void*)st)->read_only;
}
static inline int ddvs_store_is_disk(const ddvs_store_t* st)
{
    return (int)((const ddvs_store_prefix_t*)(const void*)st)->is_disk;
}

// Mark meta dirty (coarse fallback marks active routing/part blocks dirty; fine helpers narrow CRC/flush scope)
void ddvs_store_mark_meta_dirty(ddvs_store_t* st);
void ddvs_store_mark_part_meta_dirty(ddvs_store_t* st, uint32_t part_id);
void ddvs_part_set_used(ddvs_store_t* st, uint32_t part_id, uint32_t used_bytes);

// Initialize a standard 64-byte per-data-partition metadata header at offset 0 of a partition
static inline void ddvs_dpart_hdr_init(ddvs_dpart_hdr_t* hdr, uint32_t part_id, ddvs_kind_t kind, uint32_t used_bytes)
{
    memset(hdr, 0, sizeof(*hdr));
    hdr->magic = DDVS_DPART_MAGIC;
    hdr->part_id = part_id;
    hdr->ds_kind = (uint32_t)kind;
    hdr->flags = DDVS_PART_ACTIVE;
    hdr->used_bytes = used_bytes;
}

// Partition lifecycle (per-instance slab packing up to 16 MiB/slab, unlinks empty slabs)
int ddvs_part_alloc(ddvs_store_t* st, uint32_t flags, uint32_t* out_part_id);
int ddvs_part_free(ddvs_store_t* st, uint32_t part_id);

// Acquire/release mapped pointer to a partition (pins slab in Partition LRU Map Cache + per-partition RW-lock)
int ddvs_part_acquire_ro(ddvs_store_t* st, uint32_t part_id, const void** out_ptr);
void ddvs_part_release_ro(ddvs_store_t* st, uint32_t part_id);
int ddvs_part_acquire_rw(ddvs_store_t* st, uint32_t part_id, void** out_ptr);
void ddvs_part_release_rw(ddvs_store_t* st, uint32_t part_id, int modified);

// User-controlled durability (ONLY place that calls msync(MS_SYNC) + F_BARRIERFSYNC/F_FULLFSYNC/fdatasync/fsync)
int ddvs_store_persist(ddvs_store_t* st, int full);

// Two-phase dup(fd) persist plan: JS thread preps CRCs & dups fds (~20us), worker syncs fds lock-free (0 HTTP 500s)
typedef struct {
    ddvs_store_t* st;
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
    ddvs_meta_hdr_t sb_hdr;
} ddvs_persist_plan_t;

void ddvs_persist_plan_init(ddvs_persist_plan_t* p);
void ddvs_persist_plan_free(ddvs_persist_plan_t* p);
int ddvs_store_persist_prep(ddvs_store_t* st, ddvs_persist_plan_t* p);
int ddvs_store_persist_sync_data(ddvs_persist_plan_t* p, int full);
int ddvs_store_persist_commit_meta(ddvs_persist_plan_t* p, int full, int* out_clean);
int ddvs_store_persist_sync_meta(ddvs_persist_plan_t* p, int full);
void ddvs_store_persist_finish_meta(ddvs_persist_plan_t* p, int sync_rc);

// Full CRC32C verification of meta.mds and all live partition data
int ddvs_store_verify(ddvs_store_t* st);

// Explicit cold eviction across mapped slabs (respects OS semantics)
void ddvs_store_evict_cold(ddvs_store_t* st);

// Repacks sparse slabs via uncached temp files and unlinks dead slabs
int ddvs_store_compact(ddvs_store_t* st);

// Live observability telemetry
void ddvs_store_stats(ddvs_store_t* st, ddvs_stats_t* out);

// Promote heap-backed slab 0 to fixed-base anon mmap before concurrent async pins
int ddvs_store_promote_if_heap(ddvs_store_t* st);

// Return slab ID backing part_id (or DDVS_INVALID_ID)
uint32_t ddvs_part_slab_id(const ddvs_store_t* st, uint32_t part_id);

#ifdef __cplusplus
}
#endif

#endif
