#ifndef BPT_STORE_H
#define BPT_STORE_H

#include "bpt-sys.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bpt_store bpt_store_t;

// Create a new per-instance store (path == NULL => in-memory, path != NULL => disk directory)
int bpt_store_create(bpt_kind_t kind, const bpt_opts_t* opts, bpt_store_t** out);

// Open an existing disk-backed per-instance store (verifies header & meta CRCs, fails closed if DIRTY)
int bpt_store_open(bpt_kind_t kind, const bpt_opts_t* opts, bpt_store_t** out);

// Close store cleanly (updates CRCs, clears DIRTY, non-blocking MS_ASYNC only; NEVER hard-syncs)
int bpt_store_close(bpt_store_t* st);

// Access meta header, partitioned part-table entries, and routing inline via offset-0 prefix (zero cross-TU call)
typedef struct {
    bpt_meta_hdr_t* active_hdr;
    bpt_part_entry_t* part_blk0;
    _Atomic(bpt_part_entry_t**) part_blks;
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
} bpt_store_prefix_t;

static inline bpt_meta_hdr_t* bpt_store_hdr(bpt_store_t* st)
{
    return ((bpt_store_prefix_t*)(void*)st)->active_hdr;
}
static inline const bpt_meta_hdr_t* bpt_store_hdr_const(const bpt_store_t* st)
{
    return ((const bpt_store_prefix_t*)(const void*)st)->active_hdr;
}
static inline void* bpt_store_smeta(bpt_store_t* st)
{
    return (void*)bpt_store_hdr(st)->smeta;
}
static inline const void* bpt_store_smeta_const(const bpt_store_t* st)
{
    return (const void*)bpt_store_hdr_const(st)->smeta;
}
static inline bpt_part_entry_t* bpt_store_part_entry(bpt_store_t* st, uint32_t part_id)
{
    bpt_store_prefix_t* p = (bpt_store_prefix_t*)(void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    bpt_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline const bpt_part_entry_t* bpt_store_part_entry_const(const bpt_store_t* st, uint32_t part_id)
{
    const bpt_store_prefix_t* p = (const bpt_store_prefix_t*)(const void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    bpt_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline uint32_t bpt_store_part_count(const bpt_store_t* st)
{
    return bpt_store_hdr_const(st)->part_count;
}
static inline uint32_t bpt_store_part_size(const bpt_store_t* st)
{
    return ((const bpt_store_prefix_t*)(const void*)st)->part_size;
}
static inline uint32_t bpt_store_meta_part_size(const bpt_store_t* st)
{
    return ((const bpt_store_prefix_t*)(const void*)st)->meta_part_size;
}
static inline uint32_t bpt_store_part_shift(const bpt_store_t* st)
{
    return (uint32_t)((const bpt_store_prefix_t*)(const void*)st)->part_shift;
}
static inline int bpt_store_is_readonly(const bpt_store_t* st)
{
    return (int)((const bpt_store_prefix_t*)(const void*)st)->read_only;
}
static inline int bpt_store_is_disk(const bpt_store_t* st)
{
    return (int)((const bpt_store_prefix_t*)(const void*)st)->is_disk;
}

// Routing index inside partitioned idx.mds (contiguous VA, demand-paged in metaPartitionSize chunks)
int bpt_store_routing_resize(bpt_store_t* st, size_t new_bytes);
static inline void* bpt_store_routing_ptr(bpt_store_t* st, size_t* out_bytes)
{
    bpt_store_prefix_t* p = (bpt_store_prefix_t*)(void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}
static inline const void* bpt_store_routing_ptr_const(const bpt_store_t* st, size_t* out_bytes)
{
    const bpt_store_prefix_t* p = (const bpt_store_prefix_t*)(const void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}

// Mark meta dirty (coarse fallback marks active routing/part blocks dirty; fine helpers narrow CRC/flush scope)
void bpt_store_mark_meta_dirty(bpt_store_t* st);
void bpt_store_mark_part_meta_dirty(bpt_store_t* st, uint32_t part_id);
void bpt_store_mark_routing_dirty(bpt_store_t* st, size_t off, size_t len);
void bpt_part_set_used(bpt_store_t* st, uint32_t part_id, uint32_t used_bytes);

// Initialize a standard 64-byte per-data-partition metadata header at offset 0 of a partition
static inline void bpt_dpart_hdr_init(bpt_dpart_hdr_t* hdr, uint32_t part_id, bpt_kind_t kind, uint32_t used_bytes)
{
    memset(hdr, 0, sizeof(*hdr));
    hdr->magic = BPT_DPART_MAGIC;
    hdr->part_id = part_id;
    hdr->ds_kind = (uint32_t)kind;
    hdr->flags = BPT_PART_ACTIVE;
    hdr->used_bytes = used_bytes;
}

// Partition lifecycle (per-instance slab packing up to 16 MiB/slab, unlinks empty slabs)
int bpt_part_alloc(bpt_store_t* st, uint32_t flags, uint32_t* out_part_id);
int bpt_part_free(bpt_store_t* st, uint32_t part_id);

// Acquire/release mapped pointer to a partition (pins slab in Partition LRU Map Cache + per-partition RW-lock)
int bpt_part_acquire_ro(bpt_store_t* st, uint32_t part_id, const void** out_ptr);
void bpt_part_release_ro(bpt_store_t* st, uint32_t part_id);
int bpt_part_acquire_rw(bpt_store_t* st, uint32_t part_id, void** out_ptr);
void bpt_part_release_rw(bpt_store_t* st, uint32_t part_id, int modified);

// User-controlled durability (ONLY place that calls msync(MS_SYNC) + F_BARRIERFSYNC/F_FULLFSYNC/fdatasync/fsync)
int bpt_store_persist(bpt_store_t* st, int full);

// Two-phase dup(fd) persist plan: JS thread preps CRCs & dups fds (~20us), worker syncs fds lock-free (0 HTTP 500s)
typedef struct {
    bpt_store_t* st;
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
    bpt_meta_hdr_t sb_hdr;
} bpt_persist_plan_t;

void bpt_persist_plan_init(bpt_persist_plan_t* p);
void bpt_persist_plan_free(bpt_persist_plan_t* p);
int bpt_store_persist_prep(bpt_store_t* st, bpt_persist_plan_t* p);
int bpt_store_persist_sync_data(bpt_persist_plan_t* p, int full);
int bpt_store_persist_commit_meta(bpt_persist_plan_t* p, int full, int* out_clean);
int bpt_store_persist_sync_meta(bpt_persist_plan_t* p, int full);
void bpt_store_persist_finish_meta(bpt_persist_plan_t* p, int sync_rc);

// Full CRC32C verification of meta.mds and all live partition data
int bpt_store_verify(bpt_store_t* st);

// Explicit cold eviction across mapped slabs (respects OS semantics)
void bpt_store_evict_cold(bpt_store_t* st);

// Repacks sparse slabs via uncached temp files and unlinks dead slabs
int bpt_store_compact(bpt_store_t* st);

// Live observability telemetry
void bpt_store_stats(bpt_store_t* st, bpt_stats_t* out);

// Promote heap-backed slab 0 to fixed-base anon mmap before concurrent async pins
int bpt_store_promote_if_heap(bpt_store_t* st);

// Epoch-based deferred blob release (keeps bpt_dval_t blob refs alive across async work() -> JS finish())
typedef void (*bpt_val_reclaim_fn)(bpt_store_t* st, uint64_t lo, uint64_t hi);
uint64_t bpt_store_val_pin(bpt_store_t* st);
void bpt_store_val_unpin_only(bpt_store_t* st, uint64_t epoch);
int bpt_store_val_has_retired(const bpt_store_t* st);
int bpt_store_val_defer(bpt_store_t* st, uint64_t lo, uint64_t hi, bpt_val_reclaim_fn reclaim_fn);
void bpt_store_val_sweep(bpt_store_t* st, int force_all);

#ifdef __cplusplus
}
#endif

#endif
