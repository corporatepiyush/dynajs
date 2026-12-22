#ifndef INV_STORE_H
#define INV_STORE_H

#include "inv-sys.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct inv_store inv_store_t;

// Create a new per-instance store (path == NULL => in-memory, path != NULL => disk directory)
int inv_store_create(inv_kind_t kind, const inv_opts_t* opts, inv_store_t** out);

// Open an existing disk-backed per-instance store (verifies header & meta CRCs, fails closed if DIRTY)
int inv_store_open(inv_kind_t kind, const inv_opts_t* opts, inv_store_t** out);

// Close store cleanly (updates CRCs, clears DIRTY, non-blocking MS_ASYNC only; NEVER hard-syncs)
int inv_store_close(inv_store_t* st);

// Access meta header, partitioned part-table entries, and routing inline via offset-0 prefix (zero cross-TU call)
typedef struct {
    inv_meta_hdr_t* active_hdr;
    inv_part_entry_t* part_blk0;
    _Atomic(inv_part_entry_t**) part_blks;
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
} inv_store_prefix_t;

static inline inv_meta_hdr_t* inv_store_hdr(inv_store_t* st)
{
    return ((inv_store_prefix_t*)(void*)st)->active_hdr;
}
static inline const inv_meta_hdr_t* inv_store_hdr_const(const inv_store_t* st)
{
    return ((const inv_store_prefix_t*)(const void*)st)->active_hdr;
}
static inline void* inv_store_smeta(inv_store_t* st)
{
    return (void*)inv_store_hdr(st)->smeta;
}
static inline const void* inv_store_smeta_const(const inv_store_t* st)
{
    return (const void*)inv_store_hdr_const(st)->smeta;
}
static inline inv_part_entry_t* inv_store_part_entry(inv_store_t* st, uint32_t part_id)
{
    inv_store_prefix_t* p = (inv_store_prefix_t*)(void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    inv_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline const inv_part_entry_t* inv_store_part_entry_const(const inv_store_t* st, uint32_t part_id)
{
    const inv_store_prefix_t* p = (const inv_store_prefix_t*)(const void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    inv_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline uint32_t inv_store_part_count(const inv_store_t* st)
{
    return inv_store_hdr_const(st)->part_count;
}
static inline uint32_t inv_store_part_size(const inv_store_t* st)
{
    return ((const inv_store_prefix_t*)(const void*)st)->part_size;
}
static inline uint32_t inv_store_meta_part_size(const inv_store_t* st)
{
    return ((const inv_store_prefix_t*)(const void*)st)->meta_part_size;
}
static inline uint32_t inv_store_part_shift(const inv_store_t* st)
{
    return (uint32_t)((const inv_store_prefix_t*)(const void*)st)->part_shift;
}
static inline int inv_store_is_readonly(const inv_store_t* st)
{
    return (int)((const inv_store_prefix_t*)(const void*)st)->read_only;
}
static inline int inv_store_is_disk(const inv_store_t* st)
{
    return (int)((const inv_store_prefix_t*)(const void*)st)->is_disk;
}

// Routing index inside partitioned idx.mds (contiguous VA, demand-paged in metaPartitionSize chunks)
int inv_store_routing_resize(inv_store_t* st, size_t new_bytes);
static inline void* inv_store_routing_ptr(inv_store_t* st, size_t* out_bytes)
{
    inv_store_prefix_t* p = (inv_store_prefix_t*)(void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}
static inline const void* inv_store_routing_ptr_const(const inv_store_t* st, size_t* out_bytes)
{
    const inv_store_prefix_t* p = (const inv_store_prefix_t*)(const void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}

// Mark meta dirty (coarse fallback marks active routing/part blocks dirty; fine helpers narrow CRC/flush scope)
void inv_store_mark_meta_dirty(inv_store_t* st);
void inv_store_mark_part_meta_dirty(inv_store_t* st, uint32_t part_id);
void inv_store_mark_routing_dirty(inv_store_t* st, size_t off, size_t len);
void inv_part_set_used(inv_store_t* st, uint32_t part_id, uint32_t used_bytes);

// Initialize a standard 64-byte per-data-partition metadata header at offset 0 of a partition
static inline void inv_dpart_hdr_init(inv_dpart_hdr_t* hdr, uint32_t part_id, inv_kind_t kind, uint32_t used_bytes)
{
    memset(hdr, 0, sizeof(*hdr));
    hdr->magic = INV_DPART_MAGIC;
    hdr->part_id = part_id;
    hdr->ds_kind = (uint32_t)kind;
    hdr->flags = INV_PART_ACTIVE;
    hdr->used_bytes = used_bytes;
}

// Partition lifecycle (per-instance slab packing up to 16 MiB/slab, unlinks empty slabs)
int inv_part_alloc(inv_store_t* st, uint32_t flags, uint32_t* out_part_id);
int inv_part_free(inv_store_t* st, uint32_t part_id);

// Acquire/release mapped pointer to a partition (pins slab in Partition LRU Map Cache + per-partition RW-lock)
int inv_part_acquire_ro(inv_store_t* st, uint32_t part_id, const void** out_ptr);
void inv_part_release_ro(inv_store_t* st, uint32_t part_id);
int inv_part_acquire_rw(inv_store_t* st, uint32_t part_id, void** out_ptr);
void inv_part_release_rw(inv_store_t* st, uint32_t part_id, int modified);

// Stack-pinned RO partition cursor (0-frame fast-path hit, cold tail-call miss)
typedef struct {
    inv_store_t* st;
    const void* base;
    uint32_t pid;
} inv_part_rc_t;

int inv_part_rc_switch_cold(inv_part_rc_t* rc, uint32_t pid);

static inline void inv_part_rc_init(inv_part_rc_t* rc, inv_store_t* st)
{
    rc->st = st;
    rc->base = NULL;
    rc->pid = INV_INVALID_ID;
}

static inline int inv_part_rc_pin(inv_part_rc_t* rc, uint32_t pid)
{
    if (__builtin_expect(rc->pid == pid && rc->base != NULL, 1))
        return INV_OK;
    return inv_part_rc_switch_cold(rc, pid);
}

static inline void inv_part_rc_done(inv_part_rc_t* rc)
{
    if (rc->pid != INV_INVALID_ID) {
        inv_part_release_ro(rc->st, rc->pid);
        rc->pid = INV_INVALID_ID;
        rc->base = NULL;
    }
}

// Two-phase dup(fd) persist plan: JS thread preps CRCs & dups fds (~20us), worker syncs fds lock-free (0 HTTP 500s)
typedef struct {
    inv_store_t* st;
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
    inv_meta_hdr_t sb_hdr;
} inv_persist_plan_t;

void inv_persist_plan_init(inv_persist_plan_t* p);
void inv_persist_plan_free(inv_persist_plan_t* p);
int inv_store_persist_prep(inv_store_t* st, inv_persist_plan_t* p);
int inv_store_persist_sync_data(inv_persist_plan_t* p, int full);
int inv_store_persist_commit_meta(inv_persist_plan_t* p, int full, int* out_clean);
int inv_store_persist_sync_meta(inv_persist_plan_t* p, int full);
void inv_store_persist_finish_meta(inv_persist_plan_t* p, int sync_rc);

// Full CRC32C verification of meta.mds and all live partition data
int inv_store_verify(inv_store_t* st);

// Explicit cold eviction across mapped slabs (respects OS semantics)
void inv_store_evict_cold(inv_store_t* st);

// Repacks sparse slabs via uncached temp files and unlinks dead slabs
int inv_store_compact(inv_store_t* st);

// Live observability telemetry
void inv_store_stats(inv_store_t* st, inv_stats_t* out);

// Promote heap-backed slab 0 to fixed-base anon mmap before concurrent async pins
int inv_store_promote_if_heap(inv_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
