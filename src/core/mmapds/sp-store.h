#ifndef SP_STORE_H
#define SP_STORE_H

#include "sp-sys.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct sp_store sp_store_t;

// Create a new per-instance store (path == NULL => in-memory, path != NULL => disk directory)
int sp_store_create(sp_kind_t kind, const sp_opts_t* opts, sp_store_t** out);

// Open an existing disk-backed per-instance store (verifies header & meta CRCs, fails closed if DIRTY)
int sp_store_open(sp_kind_t kind, const sp_opts_t* opts, sp_store_t** out);

// Close store cleanly (updates CRCs, clears DIRTY, non-blocking MS_ASYNC only; NEVER hard-syncs)
int sp_store_close(sp_store_t* st);

// Access meta header, partitioned part-table entries, and routing inline via offset-0 prefix (zero cross-TU call)
typedef struct {
    sp_meta_hdr_t* active_hdr;
    sp_part_entry_t* part_blk0;
    _Atomic(sp_part_entry_t**) part_blks;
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
} sp_store_prefix_t;

static inline sp_meta_hdr_t* sp_store_hdr(sp_store_t* st)
{
    return ((sp_store_prefix_t*)(void*)st)->active_hdr;
}
static inline const sp_meta_hdr_t* sp_store_hdr_const(const sp_store_t* st)
{
    return ((const sp_store_prefix_t*)(const void*)st)->active_hdr;
}
static inline void* sp_store_smeta(sp_store_t* st)
{
    return (void*)sp_store_hdr(st)->smeta;
}
static inline const void* sp_store_smeta_const(const sp_store_t* st)
{
    return (const void*)sp_store_hdr_const(st)->smeta;
}
static inline sp_part_entry_t* sp_store_part_entry(sp_store_t* st, uint32_t part_id)
{
    sp_store_prefix_t* p = (sp_store_prefix_t*)(void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    sp_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline const sp_part_entry_t* sp_store_part_entry_const(const sp_store_t* st, uint32_t part_id)
{
    const sp_store_prefix_t* p = (const sp_store_prefix_t*)(const void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    sp_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline uint32_t sp_store_part_count(const sp_store_t* st)
{
    return sp_store_hdr_const(st)->part_count;
}
static inline uint32_t sp_store_part_size(const sp_store_t* st)
{
    return ((const sp_store_prefix_t*)(const void*)st)->part_size;
}
static inline uint32_t sp_store_meta_part_size(const sp_store_t* st)
{
    return ((const sp_store_prefix_t*)(const void*)st)->meta_part_size;
}
static inline uint32_t sp_store_part_shift(const sp_store_t* st)
{
    return (uint32_t)((const sp_store_prefix_t*)(const void*)st)->part_shift;
}
static inline int sp_store_is_readonly(const sp_store_t* st)
{
    return (int)((const sp_store_prefix_t*)(const void*)st)->read_only;
}
static inline int sp_store_is_disk(const sp_store_t* st)
{
    return (int)((const sp_store_prefix_t*)(const void*)st)->is_disk;
}

// Routing index inside partitioned idx.mds (contiguous VA, demand-paged in metaPartitionSize chunks)
int sp_store_routing_resize(sp_store_t* st, size_t new_bytes);
static inline void* sp_store_routing_ptr(sp_store_t* st, size_t* out_bytes)
{
    sp_store_prefix_t* p = (sp_store_prefix_t*)(void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}
static inline const void* sp_store_routing_ptr_const(const sp_store_t* st, size_t* out_bytes)
{
    const sp_store_prefix_t* p = (const sp_store_prefix_t*)(const void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}

// Mark meta dirty (coarse fallback marks active routing/part blocks dirty; fine helpers narrow CRC/flush scope)
void sp_store_mark_meta_dirty(sp_store_t* st);
void sp_store_mark_part_meta_dirty(sp_store_t* st, uint32_t part_id);
void sp_store_mark_routing_dirty(sp_store_t* st, size_t off, size_t len);
void sp_part_set_used(sp_store_t* st, uint32_t part_id, uint32_t used_bytes);

// Initialize a standard 64-byte per-data-partition metadata header at offset 0 of a partition
static inline void sp_dpart_hdr_init(sp_dpart_hdr_t* hdr, uint32_t part_id, sp_kind_t kind, uint32_t used_bytes)
{
    memset(hdr, 0, sizeof(*hdr));
    hdr->magic = SP_DPART_MAGIC;
    hdr->part_id = part_id;
    hdr->ds_kind = (uint32_t)kind;
    hdr->flags = SP_PART_ACTIVE;
    hdr->used_bytes = used_bytes;
}

// Partition lifecycle (per-instance slab packing up to 16 MiB/slab, unlinks empty slabs)
int sp_part_alloc(sp_store_t* st, uint32_t flags, uint32_t* out_part_id);
int sp_part_free(sp_store_t* st, uint32_t part_id);
int sp_part_seal(sp_store_t* st, uint32_t part_id);

// Acquire/release mapped pointer to a partition (pins slab in Partition LRU Map Cache + per-partition RW-lock)
int sp_part_acquire_ro(sp_store_t* st, uint32_t part_id, const void** out_ptr);
void sp_part_release_ro(sp_store_t* st, uint32_t part_id);
int sp_part_acquire_rw(sp_store_t* st, uint32_t part_id, void** out_ptr);
void sp_part_release_rw(sp_store_t* st, uint32_t part_id, int modified);

// Two-phase dup(fd) persist plan: JS thread preps CRCs & dups fds (~20us), worker syncs fds lock-free (0 HTTP 500s)
typedef struct {
    sp_store_t* st;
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
    sp_meta_hdr_t sb_hdr;
} sp_persist_plan_t;

void sp_persist_plan_init(sp_persist_plan_t* p);
void sp_persist_plan_free(sp_persist_plan_t* p);
int sp_store_persist_prep(sp_store_t* st, sp_persist_plan_t* p);
int sp_store_persist_sync_data(sp_persist_plan_t* p, int full);
int sp_store_persist_commit_meta(sp_persist_plan_t* p, int full, int* out_clean);
int sp_store_persist_sync_meta(sp_persist_plan_t* p, int full);
void sp_store_persist_finish_meta(sp_persist_plan_t* p, int sync_rc);

// Full CRC32C verification of meta.mds and all live partition data
int sp_store_verify(sp_store_t* st);

// Explicit cold eviction across mapped slabs (respects OS semantics)
void sp_store_evict_cold(sp_store_t* st);

// Live observability telemetry
void sp_store_stats(sp_store_t* st, sp_stats_t* out);

// Promote heap-backed slab 0 to fixed-base anon mmap before concurrent async pins
int sp_store_promote_if_heap(sp_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
