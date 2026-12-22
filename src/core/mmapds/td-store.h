#ifndef TD_STORE_H
#define TD_STORE_H

#include "td-sys.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct td_store td_store_t;

// Create a new per-instance store (path == NULL => in-memory, path != NULL => disk directory)
int td_store_create(td_kind_t kind, const td_opts_t* opts, td_store_t** out);

// Open an existing disk-backed per-instance store (verifies header & meta CRCs, fails closed if DIRTY)
int td_store_open(td_kind_t kind, const td_opts_t* opts, td_store_t** out);

// Close store cleanly (updates CRCs, clears DIRTY, non-blocking MS_ASYNC only; NEVER hard-syncs)
int td_store_close(td_store_t* st);

// Access meta header, partitioned part-table entries, and routing inline via offset-0 prefix (zero cross-TU call)
typedef struct {
    td_meta_hdr_t* active_hdr;
    td_part_entry_t* part_blk0;
    _Atomic(td_part_entry_t**) part_blks;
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
} td_store_prefix_t;

static inline td_meta_hdr_t* td_store_hdr(td_store_t* st)
{
    return ((td_store_prefix_t*)(void*)st)->active_hdr;
}
static inline const td_meta_hdr_t* td_store_hdr_const(const td_store_t* st)
{
    return ((const td_store_prefix_t*)(const void*)st)->active_hdr;
}
static inline void* td_store_smeta(td_store_t* st)
{
    return (void*)td_store_hdr(st)->smeta;
}
static inline const void* td_store_smeta_const(const td_store_t* st)
{
    return (const void*)td_store_hdr_const(st)->smeta;
}
static inline td_part_entry_t* td_store_part_entry(td_store_t* st, uint32_t part_id)
{
    td_store_prefix_t* p = (td_store_prefix_t*)(void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    td_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline const td_part_entry_t* td_store_part_entry_const(const td_store_t* st, uint32_t part_id)
{
    const td_store_prefix_t* p = (const td_store_prefix_t*)(const void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    td_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline uint32_t td_store_part_count(const td_store_t* st)
{
    return td_store_hdr_const(st)->part_count;
}
static inline uint32_t td_store_part_size(const td_store_t* st)
{
    return ((const td_store_prefix_t*)(const void*)st)->part_size;
}
static inline uint32_t td_store_meta_part_size(const td_store_t* st)
{
    return ((const td_store_prefix_t*)(const void*)st)->meta_part_size;
}
static inline uint32_t td_store_part_shift(const td_store_t* st)
{
    return (uint32_t)((const td_store_prefix_t*)(const void*)st)->part_shift;
}
static inline int td_store_is_readonly(const td_store_t* st)
{
    return (int)((const td_store_prefix_t*)(const void*)st)->read_only;
}
static inline int td_store_is_disk(const td_store_t* st)
{
    return (int)((const td_store_prefix_t*)(const void*)st)->is_disk;
}

// Routing index inside partitioned idx.mds (contiguous VA, demand-paged in metaPartitionSize chunks)
int td_store_routing_resize(td_store_t* st, size_t new_bytes);
static inline void* td_store_routing_ptr(td_store_t* st, size_t* out_bytes)
{
    td_store_prefix_t* p = (td_store_prefix_t*)(void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}
static inline const void* td_store_routing_ptr_const(const td_store_t* st, size_t* out_bytes)
{
    const td_store_prefix_t* p = (const td_store_prefix_t*)(const void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}

// Mark meta dirty (coarse fallback marks active routing/part blocks dirty; fine helpers narrow CRC/flush scope)
void td_store_mark_meta_dirty(td_store_t* st);
void td_store_mark_part_meta_dirty(td_store_t* st, uint32_t part_id);
void td_store_mark_routing_dirty(td_store_t* st, size_t off, size_t len);
void td_part_set_used(td_store_t* st, uint32_t part_id, uint32_t used_bytes);

// Initialize a standard 64-byte per-data-partition metadata header at offset 0 of a partition
static inline void td_dpart_hdr_init(td_dpart_hdr_t* hdr, uint32_t part_id, td_kind_t kind, uint32_t used_bytes)
{
    memset(hdr, 0, sizeof(*hdr));
    hdr->magic = TD_DPART_MAGIC;
    hdr->part_id = part_id;
    hdr->ds_kind = (uint32_t)kind;
    hdr->flags = TD_PART_ACTIVE;
    hdr->used_bytes = used_bytes;
}

// Partition lifecycle (per-instance slab packing up to 16 MiB/slab, unlinks empty slabs)
int td_part_alloc(td_store_t* st, uint32_t flags, uint32_t* out_part_id);
int td_part_free(td_store_t* st, uint32_t part_id);

// Acquire/release mapped pointer to a partition (pins slab in Partition LRU Map Cache + per-partition RW-lock)
int td_part_acquire_ro(td_store_t* st, uint32_t part_id, const void** out_ptr);
void td_part_release_ro(td_store_t* st, uint32_t part_id);
int td_part_acquire_rw(td_store_t* st, uint32_t part_id, void** out_ptr);
void td_part_release_rw(td_store_t* st, uint32_t part_id, int modified);

// Two-phase dup(fd) persist plan: JS thread preps CRCs & dups fds (~20us), worker syncs fds lock-free (0 HTTP 500s)
typedef struct {
    td_store_t* st;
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
    td_meta_hdr_t sb_hdr;
} td_persist_plan_t;

void td_persist_plan_init(td_persist_plan_t* p);
void td_persist_plan_free(td_persist_plan_t* p);
int td_store_persist_prep(td_store_t* st, td_persist_plan_t* p);
int td_store_persist_sync_data(td_persist_plan_t* p, int full);
int td_store_persist_commit_meta(td_persist_plan_t* p, int full, int* out_clean);
int td_store_persist_sync_meta(td_persist_plan_t* p, int full);
void td_store_persist_finish_meta(td_persist_plan_t* p, int sync_rc);

// Full CRC32C verification of meta.mds and all live partition data
int td_store_verify(td_store_t* st);

// Explicit cold eviction across mapped slabs (respects OS semantics)
void td_store_evict_cold(td_store_t* st);

// Repacks sparse slabs via uncached temp files and unlinks dead slabs
int td_store_compact(td_store_t* st);

// Live observability telemetry
void td_store_stats(td_store_t* st, td_stats_t* out);

// Promote heap-backed slab 0 to fixed-base anon mmap before concurrent async pins
int td_store_promote_if_heap(td_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
