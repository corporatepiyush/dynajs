#ifndef BS_STORE_H
#define BS_STORE_H

#include "bs-sys.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bs_store bs_store_t;

// Create a new per-instance store (path == NULL => in-memory, path != NULL => disk directory)
int bs_store_create(bs_kind_t kind, const bs_opts_t* opts, bs_store_t** out);

// Open an existing disk-backed per-instance store (verifies header & meta CRCs, fails closed if DIRTY)
int bs_store_open(bs_kind_t kind, const bs_opts_t* opts, bs_store_t** out);

// Close store cleanly (updates CRCs, clears DIRTY, non-blocking MS_ASYNC only; NEVER hard-syncs)
int bs_store_close(bs_store_t* st);

// Access meta header, partitioned part-table entries, and routing inline via offset-0 prefix (zero cross-TU call)
typedef struct {
    bs_meta_hdr_t* active_hdr;
    bs_part_entry_t* part_blk0;
    _Atomic(bs_part_entry_t**) part_blks;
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
} bs_store_prefix_t;

static inline bs_meta_hdr_t* bs_store_hdr(bs_store_t* st)
{
    return ((bs_store_prefix_t*)(void*)st)->active_hdr;
}
static inline const bs_meta_hdr_t* bs_store_hdr_const(const bs_store_t* st)
{
    return ((const bs_store_prefix_t*)(const void*)st)->active_hdr;
}
static inline void* bs_store_smeta(bs_store_t* st)
{
    return (void*)bs_store_hdr(st)->smeta;
}
static inline const void* bs_store_smeta_const(const bs_store_t* st)
{
    return (const void*)bs_store_hdr_const(st)->smeta;
}
static inline bs_part_entry_t* bs_store_part_entry(bs_store_t* st, uint32_t part_id)
{
    bs_store_prefix_t* p = (bs_store_prefix_t*)(void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    bs_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline const bs_part_entry_t* bs_store_part_entry_const(const bs_store_t* st, uint32_t part_id)
{
    const bs_store_prefix_t* p = (const bs_store_prefix_t*)(const void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    bs_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline uint32_t bs_store_part_count(const bs_store_t* st)
{
    return bs_store_hdr_const(st)->part_count;
}
static inline uint32_t bs_store_part_size(const bs_store_t* st)
{
    return ((const bs_store_prefix_t*)(const void*)st)->part_size;
}
static inline uint32_t bs_store_meta_part_size(const bs_store_t* st)
{
    return ((const bs_store_prefix_t*)(const void*)st)->meta_part_size;
}
static inline uint32_t bs_store_part_shift(const bs_store_t* st)
{
    return (uint32_t)((const bs_store_prefix_t*)(const void*)st)->part_shift;
}
static inline int bs_store_is_readonly(const bs_store_t* st)
{
    return (int)((const bs_store_prefix_t*)(const void*)st)->read_only;
}
static inline int bs_store_is_disk(const bs_store_t* st)
{
    return (int)((const bs_store_prefix_t*)(const void*)st)->is_disk;
}

// Routing index inside partitioned idx.mds (contiguous VA, demand-paged in metaPartitionSize chunks)
int bs_store_routing_resize(bs_store_t* st, size_t new_bytes);
static inline void* bs_store_routing_ptr(bs_store_t* st, size_t* out_bytes)
{
    bs_store_prefix_t* p = (bs_store_prefix_t*)(void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}
static inline const void* bs_store_routing_ptr_const(const bs_store_t* st, size_t* out_bytes)
{
    const bs_store_prefix_t* p = (const bs_store_prefix_t*)(const void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}

// Mark meta dirty (coarse fallback marks active routing/part blocks dirty; fine helpers narrow CRC/flush scope)
void bs_store_mark_meta_dirty(bs_store_t* st);
void bs_store_mark_part_meta_dirty(bs_store_t* st, uint32_t part_id);
void bs_store_mark_routing_dirty(bs_store_t* st, size_t off, size_t len);
void bs_part_set_used(bs_store_t* st, uint32_t part_id, uint32_t used_bytes);

// Initialize a standard 64-byte per-data-partition metadata header at offset 0 of a partition
static inline void bs_dpart_hdr_init(bs_dpart_hdr_t* hdr, uint32_t part_id, bs_kind_t kind, uint32_t used_bytes)
{
    memset(hdr, 0, sizeof(*hdr));
    hdr->magic = BS_DPART_MAGIC;
    hdr->part_id = part_id;
    hdr->ds_kind = (uint32_t)kind;
    hdr->flags = BS_PART_ACTIVE;
    hdr->used_bytes = used_bytes;
}

// Partition lifecycle (per-instance slab packing up to 16 MiB/slab, unlinks empty slabs)
int bs_part_alloc(bs_store_t* st, uint32_t flags, uint32_t* out_part_id);
int bs_part_free(bs_store_t* st, uint32_t part_id);

// Acquire/release mapped pointer to a partition (pins slab in Partition LRU Map Cache + per-partition RW-lock)
int bs_part_acquire_ro(bs_store_t* st, uint32_t part_id, const void** out_ptr);
void bs_part_release_ro(bs_store_t* st, uint32_t part_id);
int bs_part_acquire_rw(bs_store_t* st, uint32_t part_id, void** out_ptr);
void bs_part_release_rw(bs_store_t* st, uint32_t part_id, int modified);

// Two-phase dup(fd) persist plan: JS thread preps CRCs & dups fds (~20us), worker syncs fds lock-free (0 HTTP 500s)
typedef struct {
    bs_store_t* st;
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
    bs_meta_hdr_t sb_hdr;
} bs_persist_plan_t;

void bs_persist_plan_init(bs_persist_plan_t* p);
void bs_persist_plan_free(bs_persist_plan_t* p);
int bs_store_persist_prep(bs_store_t* st, bs_persist_plan_t* p);
int bs_store_persist_sync_data(bs_persist_plan_t* p, int full);
int bs_store_persist_commit_meta(bs_persist_plan_t* p, int full, int* out_clean);
int bs_store_persist_sync_meta(bs_persist_plan_t* p, int full);
void bs_store_persist_finish_meta(bs_persist_plan_t* p, int sync_rc);

// Full CRC32C verification of meta.mds and all live partition data
int bs_store_verify(bs_store_t* st);

// Explicit cold eviction across mapped slabs (respects OS semantics)
void bs_store_evict_cold(bs_store_t* st);

// Repacks sparse slabs via uncached temp files and unlinks dead slabs
int bs_store_compact(bs_store_t* st);

// Live observability telemetry
void bs_store_stats(bs_store_t* st, bs_stats_t* out);

// Promote heap-backed slab 0 to fixed-base anon mmap before concurrent async pins
int bs_store_promote_if_heap(bs_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
