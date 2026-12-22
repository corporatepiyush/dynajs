#ifndef DDMX_STORE_H
#define DDMX_STORE_H

#include "dd-mx-sys.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ddmx_store ddmx_store_t;

// Create a new per-instance store (path == NULL => in-memory, path != NULL => disk directory)
int ddmx_store_create(ddmx_kind_t kind, const ddmx_opts_t* opts, ddmx_store_t** out);

// Open an existing disk-backed per-instance store (verifies header & meta CRCs, fails closed if DIRTY)
int ddmx_store_open(ddmx_kind_t kind, const ddmx_opts_t* opts, ddmx_store_t** out);

// Close store cleanly (updates CRCs, clears DIRTY, non-blocking MS_ASYNC only; NEVER hard-syncs)
int ddmx_store_close(ddmx_store_t* st);

// Access meta header, partitioned part-table entries, and routing inline via offset-0 prefix (zero cross-TU call)
typedef struct {
    ddmx_meta_hdr_t* active_hdr;
    ddmx_part_entry_t* part_blk0;
    _Atomic(ddmx_part_entry_t**) part_blks;
    uint8_t* idx_base;
    uint32_t part_size;
    uint32_t meta_part_size;
    uint32_t part_blk_mask;
    uint8_t part_shift;
    uint8_t part_blk_shift;
    uint8_t is_disk;
    uint8_t read_only;
    _Atomic uint8_t closed;
    uint8_t pad0[3];
} ddmx_store_prefix_t;

static inline ddmx_meta_hdr_t* ddmx_store_hdr(ddmx_store_t* st)
{
    return ((ddmx_store_prefix_t*)(void*)st)->active_hdr;
}
static inline const ddmx_meta_hdr_t* ddmx_store_hdr_const(const ddmx_store_t* st)
{
    return ((const ddmx_store_prefix_t*)(const void*)st)->active_hdr;
}
static inline void* ddmx_store_smeta(ddmx_store_t* st)
{
    return (void*)ddmx_store_hdr(st)->smeta;
}
static inline const void* ddmx_store_smeta_const(const ddmx_store_t* st)
{
    return (const void*)ddmx_store_hdr_const(st)->smeta;
}
static inline ddmx_part_entry_t* ddmx_store_part_entry(ddmx_store_t* st, uint32_t part_id)
{
    ddmx_store_prefix_t* p = (ddmx_store_prefix_t*)(void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    ddmx_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline const ddmx_part_entry_t* ddmx_store_part_entry_const(const ddmx_store_t* st, uint32_t part_id)
{
    const ddmx_store_prefix_t* p = (const ddmx_store_prefix_t*)(const void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    ddmx_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline uint32_t ddmx_store_part_count(const ddmx_store_t* st)
{
    return ddmx_store_hdr_const(st)->part_count;
}
static inline uint32_t ddmx_store_part_size(const ddmx_store_t* st)
{
    return ((const ddmx_store_prefix_t*)(const void*)st)->part_size;
}
static inline uint32_t ddmx_store_meta_part_size(const ddmx_store_t* st)
{
    return ((const ddmx_store_prefix_t*)(const void*)st)->meta_part_size;
}
static inline uint32_t ddmx_store_part_shift(const ddmx_store_t* st)
{
    return (uint32_t)((const ddmx_store_prefix_t*)(const void*)st)->part_shift;
}
static inline int ddmx_store_is_readonly(const ddmx_store_t* st)
{
    return (int)((const ddmx_store_prefix_t*)(const void*)st)->read_only;
}
static inline int ddmx_store_is_disk(const ddmx_store_t* st)
{
    return (int)((const ddmx_store_prefix_t*)(const void*)st)->is_disk;
}

// Routing index inside partitioned idx.mds (contiguous VA, demand-paged in metaPartitionSize chunks)
int ddmx_store_routing_resize(ddmx_store_t* st, size_t new_bytes);
static inline void* ddmx_store_routing_ptr(ddmx_store_t* st, size_t* out_bytes)
{
    ddmx_store_prefix_t* p = (ddmx_store_prefix_t*)(void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}
static inline const void* ddmx_store_routing_ptr_const(const ddmx_store_t* st, size_t* out_bytes)
{
    const ddmx_store_prefix_t* p = (const ddmx_store_prefix_t*)(const void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}

// Mark meta dirty (coarse fallback marks active routing/part blocks dirty; fine helpers narrow CRC/flush scope)
void ddmx_store_mark_meta_dirty(ddmx_store_t* st);
void ddmx_store_mark_part_meta_dirty(ddmx_store_t* st, uint32_t part_id);
void ddmx_store_mark_routing_dirty(ddmx_store_t* st, size_t off, size_t len);
void ddmx_part_set_used(ddmx_store_t* st, uint32_t part_id, uint32_t used_bytes);

// Initialize a standard 64-byte per-data-partition metadata header at offset 0 of a partition
static inline void ddmx_dpart_hdr_init(ddmx_dpart_hdr_t* hdr, uint32_t part_id, ddmx_kind_t kind, uint32_t used_bytes)
{
    memset(hdr, 0, sizeof(*hdr));
    hdr->magic = DDMX_DPART_MAGIC;
    hdr->part_id = part_id;
    hdr->ds_kind = (uint32_t)kind;
    hdr->flags = DDMX_PART_ACTIVE;
    hdr->used_bytes = used_bytes;
}

// Partition lifecycle (per-instance slab packing up to 16 MiB/slab, unlinks empty slabs)
int ddmx_part_alloc(ddmx_store_t* st, uint32_t flags, uint32_t* out_part_id);
int ddmx_part_free(ddmx_store_t* st, uint32_t part_id);

// Acquire/release mapped pointer to a partition (pins slab in Partition LRU Map Cache + per-partition RW-lock)
int ddmx_part_acquire_ro(ddmx_store_t* st, uint32_t part_id, const void** out_ptr);
void ddmx_part_release_ro(ddmx_store_t* st, uint32_t part_id);
int ddmx_part_acquire_rw(ddmx_store_t* st, uint32_t part_id, void** out_ptr);
void ddmx_part_release_rw(ddmx_store_t* st, uint32_t part_id, int modified);

// User-controlled durability (ONLY place that calls msync(MS_SYNC) + F_BARRIERFSYNC/F_FULLFSYNC/fdatasync/fsync)
int ddmx_store_persist(ddmx_store_t* st, int full);

// Two-phase dup(fd) persist plan: JS thread preps CRCs & dups fds (~20us), worker syncs fds lock-free (0 HTTP 500s)
typedef struct {
    ddmx_store_t* st;
    uint64_t start_gen;
    uint32_t nslabs;
    uint32_t* slab_ids;
    uint32_t* slab_crcs;
    int* data_fds;
    uint32_t ndata_fds;
    int idx_fd;
    int meta_fd;
    int dir_fd;
    uint32_t sb_slot;
    uint8_t sb_pending;
    ddmx_meta_hdr_t sb_hdr;
} ddmx_persist_plan_t;

void ddmx_persist_plan_init(ddmx_persist_plan_t* p);
void ddmx_persist_plan_free(ddmx_persist_plan_t* p);
int ddmx_store_persist_prep(ddmx_store_t* st, ddmx_persist_plan_t* p);
int ddmx_store_persist_sync_data(ddmx_persist_plan_t* p, int full);
int ddmx_store_persist_commit_meta(ddmx_persist_plan_t* p, int full, int* out_clean);
int ddmx_store_persist_sync_meta(ddmx_persist_plan_t* p, int full);
void ddmx_store_persist_finish_meta(ddmx_persist_plan_t* p, int sync_rc);

// Full CRC32C verification of meta.mds and all live partition data
int ddmx_store_verify(ddmx_store_t* st);

// Explicit cold eviction across mapped slabs (respects OS semantics)
void ddmx_store_evict_cold(ddmx_store_t* st);

// Repacks sparse slabs via uncached temp files and unlinks dead slabs
int ddmx_store_compact(ddmx_store_t* st);

// Live observability telemetry
void ddmx_store_stats(ddmx_store_t* st, ddmx_stats_t* out);

#ifdef __cplusplus
}
#endif

#endif
