#ifndef DDID_STORE_H
#define DDID_STORE_H

#include "dd-id-sys.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ddid_store ddid_store_t;

// Create a new per-instance store (path == NULL => in-memory, path != NULL => disk directory)
int ddid_store_create(ddid_kind_t kind, const ddid_opts_t* opts, ddid_store_t** out);

// Open an existing disk-backed per-instance store (verifies header & meta CRCs, fails closed if DIRTY)
int ddid_store_open(ddid_kind_t kind, const ddid_opts_t* opts, ddid_store_t** out);

// Close store cleanly (updates CRCs, clears DIRTY, non-blocking MS_ASYNC only; NEVER hard-syncs)
int ddid_store_close(ddid_store_t* st);

// Access meta header, partitioned part-table entries, and routing inline via offset-0 prefix (zero cross-TU call)
typedef struct {
    ddid_meta_hdr_t* active_hdr;
    ddid_part_entry_t* part_blk0;
    _Atomic(ddid_part_entry_t**) part_blks;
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
} ddid_store_prefix_t;

static inline ddid_meta_hdr_t* ddid_store_hdr(ddid_store_t* st)
{
    return ((ddid_store_prefix_t*)(void*)st)->active_hdr;
}
static inline const ddid_meta_hdr_t* ddid_store_hdr_const(const ddid_store_t* st)
{
    return ((const ddid_store_prefix_t*)(const void*)st)->active_hdr;
}
static inline void* ddid_store_smeta(ddid_store_t* st)
{
    return (void*)ddid_store_hdr(st)->smeta;
}
static inline const void* ddid_store_smeta_const(const ddid_store_t* st)
{
    return (const void*)ddid_store_hdr_const(st)->smeta;
}
static inline ddid_part_entry_t* ddid_store_part_entry(ddid_store_t* st, uint32_t part_id)
{
    ddid_store_prefix_t* p = (ddid_store_prefix_t*)(void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    ddid_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline const ddid_part_entry_t* ddid_store_part_entry_const(const ddid_store_t* st, uint32_t part_id)
{
    const ddid_store_prefix_t* p = (const ddid_store_prefix_t*)(const void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    ddid_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline uint32_t ddid_store_part_count(const ddid_store_t* st)
{
    return ddid_store_hdr_const(st)->part_count;
}
static inline uint32_t ddid_store_part_size(const ddid_store_t* st)
{
    return ((const ddid_store_prefix_t*)(const void*)st)->part_size;
}
static inline uint32_t ddid_store_meta_part_size(const ddid_store_t* st)
{
    return ((const ddid_store_prefix_t*)(const void*)st)->meta_part_size;
}
static inline uint32_t ddid_store_part_shift(const ddid_store_t* st)
{
    return (uint32_t)((const ddid_store_prefix_t*)(const void*)st)->part_shift;
}
static inline int ddid_store_is_readonly(const ddid_store_t* st)
{
    return (int)((const ddid_store_prefix_t*)(const void*)st)->read_only;
}
static inline int ddid_store_is_disk(const ddid_store_t* st)
{
    return (int)((const ddid_store_prefix_t*)(const void*)st)->is_disk;
}

// Routing index inside partitioned idx.mds (contiguous VA, demand-paged in metaPartitionSize chunks)
int ddid_store_routing_resize(ddid_store_t* st, size_t new_bytes);
static inline void* ddid_store_routing_ptr(ddid_store_t* st, size_t* out_bytes)
{
    ddid_store_prefix_t* p = (ddid_store_prefix_t*)(void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}
static inline const void* ddid_store_routing_ptr_const(const ddid_store_t* st, size_t* out_bytes)
{
    const ddid_store_prefix_t* p = (const ddid_store_prefix_t*)(const void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}

// Mark meta dirty (coarse fallback marks active routing/part blocks dirty; fine helpers narrow CRC/flush scope)
void ddid_store_mark_meta_dirty(ddid_store_t* st);
void ddid_store_mark_part_meta_dirty(ddid_store_t* st, uint32_t part_id);
void ddid_store_mark_routing_dirty(ddid_store_t* st, size_t off, size_t len);
void ddid_part_set_used(ddid_store_t* st, uint32_t part_id, uint32_t used_bytes);

// Initialize a standard 64-byte per-data-partition metadata header at offset 0 of a partition
static inline void ddid_dpart_hdr_init(ddid_dpart_hdr_t* hdr, uint32_t part_id, ddid_kind_t kind, uint32_t used_bytes)
{
    memset(hdr, 0, sizeof(*hdr));
    hdr->magic = DDID_DPART_MAGIC;
    hdr->part_id = part_id;
    hdr->ds_kind = (uint32_t)kind;
    hdr->flags = DDID_PART_ACTIVE;
    hdr->used_bytes = used_bytes;
}

// Partition lifecycle (per-instance slab packing up to 16 MiB/slab, unlinks empty slabs)
int ddid_part_alloc(ddid_store_t* st, uint32_t flags, uint32_t* out_part_id);
int ddid_part_free(ddid_store_t* st, uint32_t part_id);

// Acquire/release mapped pointer to a partition (pins slab in Partition LRU Map Cache + per-partition RW-lock)
int ddid_part_acquire_ro(ddid_store_t* st, uint32_t part_id, const void** out_ptr);
void ddid_part_release_ro(ddid_store_t* st, uint32_t part_id);
int ddid_part_acquire_rw(ddid_store_t* st, uint32_t part_id, void** out_ptr);
void ddid_part_release_rw(ddid_store_t* st, uint32_t part_id, int modified);

// Batch scatter-gather prefetch across partition IDs (Linux process_madvise PIDFD_SELF / macOS F_RDADVISEV)
void ddid_part_prefetch(ddid_store_t* st, const uint32_t* part_ids, size_t n, int keep_hot);

// User-controlled durability (ONLY place that calls msync(MS_SYNC) + F_BARRIERFSYNC/F_FULLFSYNC/fdatasync/fsync)
int ddid_store_persist(ddid_store_t* st, int full);

// Two-phase dup(fd) persist plan: JS thread preps CRCs & dups fds (~20us), worker syncs fds lock-free (0 HTTP 500s)
typedef struct {
    ddid_store_t* st;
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
    ddid_meta_hdr_t sb_hdr;
} ddid_persist_plan_t;

void ddid_persist_plan_init(ddid_persist_plan_t* p);
void ddid_persist_plan_free(ddid_persist_plan_t* p);
int ddid_store_persist_prep(ddid_store_t* st, ddid_persist_plan_t* p);
int ddid_store_persist_sync_data(ddid_persist_plan_t* p, int full);
int ddid_store_persist_commit_meta(ddid_persist_plan_t* p, int full, int* out_clean);
int ddid_store_persist_sync_meta(ddid_persist_plan_t* p, int full);
void ddid_store_persist_finish_meta(ddid_persist_plan_t* p, int sync_rc);

// Full CRC32C verification of meta.mds and all live partition data
int ddid_store_verify(ddid_store_t* st);

// Explicit cold eviction across mapped slabs (respects OS semantics)
void ddid_store_evict_cold(ddid_store_t* st);

// Repacks sparse slabs via uncached temp files and unlinks dead slabs
int ddid_store_compact(ddid_store_t* st);

// Live observability telemetry
void ddid_store_stats(ddid_store_t* st, ddid_stats_t* out);

// Epoch-based deferred blob release (keeps ddid_dval_t blob refs alive across async work() -> JS finish())
typedef void (*ddid_val_reclaim_fn)(ddid_store_t* st, uint64_t lo, uint64_t hi);
uint64_t ddid_store_val_pin(ddid_store_t* st);
void ddid_store_val_unpin_only(ddid_store_t* st, uint64_t epoch);
int ddid_store_val_has_retired(const ddid_store_t* st);
int ddid_store_val_defer(ddid_store_t* st, uint64_t lo, uint64_t hi, ddid_val_reclaim_fn reclaim_fn);
void ddid_store_val_sweep(ddid_store_t* st, int force_all);

#ifdef __cplusplus
}
#endif

#endif
