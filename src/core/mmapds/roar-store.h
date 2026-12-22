#ifndef ROAR_STORE_H
#define ROAR_STORE_H

#include "roar-sys.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct roar_store roar_store_t;

// Create a new per-instance store (path == NULL => in-memory, path != NULL => disk directory)
int roar_store_create(roar_kind_t kind, const roar_opts_t* opts, roar_store_t** out);

// Open an existing disk-backed per-instance store (verifies header & meta CRCs, fails closed if DIRTY)
int roar_store_open(roar_kind_t kind, const roar_opts_t* opts, roar_store_t** out);

// Close store cleanly (updates CRCs, clears DIRTY, non-blocking MS_ASYNC only; NEVER hard-syncs)
int roar_store_close(roar_store_t* st);

// Access meta header, partitioned part-table entries, and routing inline via offset-0 prefix (zero cross-TU call)
typedef struct {
    roar_meta_hdr_t* active_hdr;
    roar_part_entry_t* part_blk0;
    _Atomic(roar_part_entry_t**) part_blks;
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
} roar_store_prefix_t;

static inline roar_meta_hdr_t* roar_store_hdr(roar_store_t* st)
{
    return ((roar_store_prefix_t*)(void*)st)->active_hdr;
}
static inline const roar_meta_hdr_t* roar_store_hdr_const(const roar_store_t* st)
{
    return ((const roar_store_prefix_t*)(const void*)st)->active_hdr;
}
static inline void* roar_store_smeta(roar_store_t* st)
{
    return (void*)roar_store_hdr(st)->smeta;
}
static inline const void* roar_store_smeta_const(const roar_store_t* st)
{
    return (const void*)roar_store_hdr_const(st)->smeta;
}
static inline roar_part_entry_t* roar_store_part_entry(roar_store_t* st, uint32_t part_id)
{
    roar_store_prefix_t* p = (roar_store_prefix_t*)(void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    roar_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline const roar_part_entry_t* roar_store_part_entry_const(const roar_store_t* st, uint32_t part_id)
{
    const roar_store_prefix_t* p = (const roar_store_prefix_t*)(const void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    roar_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline uint32_t roar_store_part_count(const roar_store_t* st)
{
    return roar_store_hdr_const(st)->part_count;
}
static inline uint32_t roar_store_part_size(const roar_store_t* st)
{
    return ((const roar_store_prefix_t*)(const void*)st)->part_size;
}
static inline uint32_t roar_store_meta_part_size(const roar_store_t* st)
{
    return ((const roar_store_prefix_t*)(const void*)st)->meta_part_size;
}
static inline uint32_t roar_store_part_shift(const roar_store_t* st)
{
    return (uint32_t)((const roar_store_prefix_t*)(const void*)st)->part_shift;
}
static inline int roar_store_is_readonly(const roar_store_t* st)
{
    return (int)((const roar_store_prefix_t*)(const void*)st)->read_only;
}
static inline int roar_store_is_disk(const roar_store_t* st)
{
    return (int)((const roar_store_prefix_t*)(const void*)st)->is_disk;
}

// Routing index inside partitioned idx.mds (contiguous VA, demand-paged in metaPartitionSize chunks)
int roar_store_routing_resize(roar_store_t* st, size_t new_bytes);
static inline void* roar_store_routing_ptr(roar_store_t* st, size_t* out_bytes)
{
    roar_store_prefix_t* p = (roar_store_prefix_t*)(void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}
static inline const void* roar_store_routing_ptr_const(const roar_store_t* st, size_t* out_bytes)
{
    const roar_store_prefix_t* p = (const roar_store_prefix_t*)(const void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}

// Mark meta dirty (coarse fallback marks active routing/part blocks dirty; fine helpers narrow CRC/flush scope)
void roar_store_mark_meta_dirty(roar_store_t* st);
void roar_store_mark_part_meta_dirty(roar_store_t* st, uint32_t part_id);
void roar_store_mark_routing_dirty(roar_store_t* st, size_t off, size_t len);
void roar_part_set_used(roar_store_t* st, uint32_t part_id, uint32_t used_bytes);

// Initialize a standard 64-byte per-data-partition metadata header at offset 0 of a partition
static inline void roar_dpart_hdr_init(roar_dpart_hdr_t* hdr, uint32_t part_id, roar_kind_t kind, uint32_t used_bytes)
{
    memset(hdr, 0, sizeof(*hdr));
    hdr->magic = ROAR_DPART_MAGIC;
    hdr->part_id = part_id;
    hdr->ds_kind = (uint32_t)kind;
    hdr->flags = ROAR_PART_ACTIVE;
    hdr->used_bytes = used_bytes;
}

// Partition lifecycle (per-instance slab packing up to 16 MiB/slab, unlinks empty slabs)
int roar_part_alloc(roar_store_t* st, uint32_t flags, uint32_t* out_part_id);
int roar_part_free(roar_store_t* st, uint32_t part_id);

// Acquire/release mapped pointer to a partition (pins slab in Partition LRU Map Cache + per-partition RW-lock)
int roar_part_acquire_ro(roar_store_t* st, uint32_t part_id, const void** out_ptr);
void roar_part_release_ro(roar_store_t* st, uint32_t part_id);
int roar_part_acquire_rw(roar_store_t* st, uint32_t part_id, void** out_ptr);
void roar_part_release_rw(roar_store_t* st, uint32_t part_id, int modified);

// Two-phase dup(fd) persist plan: JS thread preps CRCs & dups fds (~20us), worker syncs fds lock-free (0 HTTP 500s)
typedef struct {
    roar_store_t* st;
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
    roar_meta_hdr_t sb_hdr;
} roar_persist_plan_t;

void roar_persist_plan_init(roar_persist_plan_t* p);
void roar_persist_plan_free(roar_persist_plan_t* p);
int roar_store_persist_prep(roar_store_t* st, roar_persist_plan_t* p);
int roar_store_persist_sync_data(roar_persist_plan_t* p, int full);
int roar_store_persist_commit_meta(roar_persist_plan_t* p, int full, int* out_clean);
int roar_store_persist_sync_meta(roar_persist_plan_t* p, int full);
void roar_store_persist_finish_meta(roar_persist_plan_t* p, int sync_rc);

// Full CRC32C verification of meta.mds and all live partition data
int roar_store_verify(roar_store_t* st);

// Explicit cold eviction across mapped slabs (respects OS semantics)
void roar_store_evict_cold(roar_store_t* st);

// Repacks sparse slabs via uncached temp files and unlinks dead slabs
int roar_store_compact(roar_store_t* st);

// Live observability telemetry
void roar_store_stats(roar_store_t* st, roar_stats_t* out);

// Promote heap-backed slab 0 to fixed-base anon mmap before concurrent async pins
int roar_store_promote_if_heap(roar_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
