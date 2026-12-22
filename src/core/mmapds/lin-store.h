#ifndef LIN_STORE_H
#define LIN_STORE_H

#include "lin-sys.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct lin_store lin_store_t;

// Create a new per-instance store (path == NULL => in-memory, path != NULL => disk directory)
int lin_store_create(lin_kind_t kind, const lin_opts_t* opts, lin_store_t** out);

// Open an existing disk-backed per-instance store (verifies header & meta CRCs, fails closed if DIRTY)
int lin_store_open(lin_kind_t kind, const lin_opts_t* opts, lin_store_t** out);

// Close store cleanly (updates CRCs, clears DIRTY, non-blocking MS_ASYNC only; NEVER hard-syncs)
int lin_store_close(lin_store_t* st);

// Access meta header, partitioned part-table entries, and routing inline via offset-0 prefix (zero cross-TU call)
typedef struct {
    lin_meta_hdr_t* active_hdr;
    lin_part_entry_t* part_blk0;
    _Atomic(lin_part_entry_t**) part_blks;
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
} lin_store_prefix_t;

static inline lin_meta_hdr_t* lin_store_hdr(lin_store_t* st)
{
    return ((lin_store_prefix_t*)(void*)st)->active_hdr;
}
static inline const lin_meta_hdr_t* lin_store_hdr_const(const lin_store_t* st)
{
    return ((const lin_store_prefix_t*)(const void*)st)->active_hdr;
}
static inline void* lin_store_smeta(lin_store_t* st)
{
    return (void*)lin_store_hdr(st)->smeta;
}
static inline const void* lin_store_smeta_const(const lin_store_t* st)
{
    return (const void*)lin_store_hdr_const(st)->smeta;
}
static inline lin_part_entry_t* lin_store_part_entry(lin_store_t* st, uint32_t part_id)
{
    lin_store_prefix_t* p = (lin_store_prefix_t*)(void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    lin_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline const lin_part_entry_t* lin_store_part_entry_const(const lin_store_t* st, uint32_t part_id)
{
    const lin_store_prefix_t* p = (const lin_store_prefix_t*)(const void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    lin_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline uint32_t lin_store_part_count(const lin_store_t* st)
{
    return lin_store_hdr_const(st)->part_count;
}
static inline uint32_t lin_store_part_size(const lin_store_t* st)
{
    return ((const lin_store_prefix_t*)(const void*)st)->part_size;
}
static inline uint32_t lin_store_meta_part_size(const lin_store_t* st)
{
    return ((const lin_store_prefix_t*)(const void*)st)->meta_part_size;
}
static inline uint32_t lin_store_part_shift(const lin_store_t* st)
{
    return (uint32_t)((const lin_store_prefix_t*)(const void*)st)->part_shift;
}
static inline int lin_store_is_readonly(const lin_store_t* st)
{
    return (int)((const lin_store_prefix_t*)(const void*)st)->read_only;
}
static inline int lin_store_is_disk(const lin_store_t* st)
{
    return (int)((const lin_store_prefix_t*)(const void*)st)->is_disk;
}

// Routing index inside partitioned idx.mds (contiguous VA, demand-paged in metaPartitionSize chunks)
int lin_store_routing_resize(lin_store_t* st, size_t new_bytes);
static inline void* lin_store_routing_ptr(lin_store_t* st, size_t* out_bytes)
{
    lin_store_prefix_t* p = (lin_store_prefix_t*)(void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}
static inline const void* lin_store_routing_ptr_const(const lin_store_t* st, size_t* out_bytes)
{
    const lin_store_prefix_t* p = (const lin_store_prefix_t*)(const void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}

// Mark meta dirty (coarse fallback marks active routing/part blocks dirty; fine helpers narrow CRC/flush scope)
void lin_store_mark_meta_dirty(lin_store_t* st);
void lin_store_mark_part_meta_dirty(lin_store_t* st, uint32_t part_id);
void lin_store_mark_routing_dirty(lin_store_t* st, size_t off, size_t len);
void lin_part_set_used(lin_store_t* st, uint32_t part_id, uint32_t used_bytes);

// Initialize a standard 64-byte per-data-partition metadata header at offset 0 of a partition
static inline void lin_dpart_hdr_init(lin_dpart_hdr_t* hdr, uint32_t part_id, lin_kind_t kind, uint32_t used_bytes)
{
    memset(hdr, 0, sizeof(*hdr));
    hdr->magic = LIN_DPART_MAGIC;
    hdr->part_id = part_id;
    hdr->ds_kind = (uint32_t)kind;
    hdr->flags = LIN_PART_ACTIVE;
    hdr->used_bytes = used_bytes;
}

// Partition lifecycle (per-instance slab packing up to 16 MiB/slab, unlinks empty slabs)
int lin_part_alloc(lin_store_t* st, uint32_t flags, uint32_t* out_part_id);
int lin_part_free(lin_store_t* st, uint32_t part_id);

// Acquire/release mapped pointer to a partition (pins slab in Partition LRU Map Cache + per-partition RW-lock)
int lin_part_acquire_ro(lin_store_t* st, uint32_t part_id, const void** out_ptr);
void lin_part_release_ro(lin_store_t* st, uint32_t part_id);
int lin_part_acquire_rw(lin_store_t* st, uint32_t part_id, void** out_ptr);
void lin_part_release_rw(lin_store_t* st, uint32_t part_id, int modified);

// Stack-pinned RO partition cursor (0-frame fast-path hit, cold tail-call miss)
typedef struct {
    lin_store_t* st;
    const void* base;
    uint32_t pid;
} lin_part_rc_t;

int lin_part_rc_switch_cold(lin_part_rc_t* rc, uint32_t pid);

static inline void lin_part_rc_init(lin_part_rc_t* rc, lin_store_t* st)
{
    rc->st = st;
    rc->base = NULL;
    rc->pid = LIN_INVALID_ID;
}

static inline int lin_part_rc_pin(lin_part_rc_t* rc, uint32_t pid)
{
    if (__builtin_expect(rc->pid == pid && rc->base != NULL, 1))
        return LIN_OK;
    return lin_part_rc_switch_cold(rc, pid);
}

static inline void lin_part_rc_done(lin_part_rc_t* rc)
{
    if (rc->pid != LIN_INVALID_ID) {
        lin_part_release_ro(rc->st, rc->pid);
        rc->pid = LIN_INVALID_ID;
        rc->base = NULL;
    }
}

// Two-phase dup(fd) persist plan: JS thread preps CRCs & dups fds (~20us), worker syncs fds lock-free (0 HTTP 500s)
typedef struct {
    lin_store_t* st;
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
    lin_meta_hdr_t sb_hdr;
} lin_persist_plan_t;

void lin_persist_plan_init(lin_persist_plan_t* p);
void lin_persist_plan_free(lin_persist_plan_t* p);
int lin_store_persist_prep(lin_store_t* st, lin_persist_plan_t* p);
int lin_store_persist_sync_data(lin_persist_plan_t* p, int full);
int lin_store_persist_commit_meta(lin_persist_plan_t* p, int full, int* out_clean);
int lin_store_persist_sync_meta(lin_persist_plan_t* p, int full);
void lin_store_persist_finish_meta(lin_persist_plan_t* p, int sync_rc);

// Full CRC32C verification of meta.mds and all live partition data
int lin_store_verify(lin_store_t* st);

// Explicit cold eviction across mapped slabs (respects OS semantics)
void lin_store_evict_cold(lin_store_t* st);

// Repacks sparse slabs via uncached temp files and unlinks dead slabs
int lin_store_compact(lin_store_t* st);

// Live observability telemetry
void lin_store_stats(lin_store_t* st, lin_stats_t* out);

// Promote heap-backed slab 0 to fixed-base anon mmap before concurrent async pins
int lin_store_promote_if_heap(lin_store_t* st);

// Epoch-based deferred blob release (keeps lin_dval_t blob refs alive across async work() -> JS finish())
typedef void (*lin_val_reclaim_fn)(lin_store_t* st, uint64_t lo, uint64_t hi);
uint64_t lin_store_val_pin(lin_store_t* st);
void lin_store_val_unpin_only(lin_store_t* st, uint64_t epoch);
int lin_store_val_has_retired(const lin_store_t* st);
int lin_store_val_defer(lin_store_t* st, uint64_t lo, uint64_t hi, lin_val_reclaim_fn reclaim_fn);
void lin_store_val_sweep(lin_store_t* st, int force_all);

#ifdef __cplusplus
}
#endif

#endif
