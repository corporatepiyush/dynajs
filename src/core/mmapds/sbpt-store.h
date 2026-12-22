#ifndef SBPT_STORE_H
#define SBPT_STORE_H

#include "sbpt-sys.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct sbpt_store sbpt_store_t;

// Create a new per-instance store (path == NULL => in-memory, path != NULL => disk directory)
int sbpt_store_create(sbpt_kind_t kind, const sbpt_opts_t* opts, sbpt_store_t** out);

// Open an existing disk-backed per-instance store (verifies header & meta CRCs, fails closed if DIRTY)
int sbpt_store_open(sbpt_kind_t kind, const sbpt_opts_t* opts, sbpt_store_t** out);

// Close store cleanly (updates CRCs, clears DIRTY, non-blocking MS_ASYNC only; NEVER hard-syncs)
int sbpt_store_close(sbpt_store_t* st);

// Access meta header, partitioned part-table entries, and routing inline via offset-0 prefix (zero cross-TU call)
typedef struct {
    sbpt_meta_hdr_t* active_hdr;
    sbpt_part_entry_t* part_blk0;
    _Atomic(sbpt_part_entry_t**) part_blks;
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
} sbpt_store_prefix_t;

static inline sbpt_meta_hdr_t* sbpt_store_hdr(sbpt_store_t* st)
{
    return ((sbpt_store_prefix_t*)(void*)st)->active_hdr;
}
static inline const sbpt_meta_hdr_t* sbpt_store_hdr_const(const sbpt_store_t* st)
{
    return ((const sbpt_store_prefix_t*)(const void*)st)->active_hdr;
}
static inline void* sbpt_store_smeta(sbpt_store_t* st)
{
    return (void*)sbpt_store_hdr(st)->smeta;
}
static inline const void* sbpt_store_smeta_const(const sbpt_store_t* st)
{
    return (const void*)sbpt_store_hdr_const(st)->smeta;
}
static inline sbpt_part_entry_t* sbpt_store_part_entry(sbpt_store_t* st, uint32_t part_id)
{
    sbpt_store_prefix_t* p = (sbpt_store_prefix_t*)(void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    sbpt_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline const sbpt_part_entry_t* sbpt_store_part_entry_const(const sbpt_store_t* st, uint32_t part_id)
{
    const sbpt_store_prefix_t* p = (const sbpt_store_prefix_t*)(const void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    sbpt_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline uint32_t sbpt_store_part_count(const sbpt_store_t* st)
{
    return sbpt_store_hdr_const(st)->part_count;
}
static inline uint32_t sbpt_store_part_size(const sbpt_store_t* st)
{
    return ((const sbpt_store_prefix_t*)(const void*)st)->part_size;
}
static inline uint32_t sbpt_store_meta_part_size(const sbpt_store_t* st)
{
    return ((const sbpt_store_prefix_t*)(const void*)st)->meta_part_size;
}
static inline uint32_t sbpt_store_part_shift(const sbpt_store_t* st)
{
    return (uint32_t)((const sbpt_store_prefix_t*)(const void*)st)->part_shift;
}
static inline int sbpt_store_is_readonly(const sbpt_store_t* st)
{
    return (int)((const sbpt_store_prefix_t*)(const void*)st)->read_only;
}
static inline int sbpt_store_is_disk(const sbpt_store_t* st)
{
    return (int)((const sbpt_store_prefix_t*)(const void*)st)->is_disk;
}

// Routing index inside partitioned idx.mds (contiguous VA, demand-paged in metaPartitionSize chunks)
int sbpt_store_routing_resize(sbpt_store_t* st, size_t new_bytes);
static inline void* sbpt_store_routing_ptr(sbpt_store_t* st, size_t* out_bytes)
{
    sbpt_store_prefix_t* p = (sbpt_store_prefix_t*)(void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}
static inline const void* sbpt_store_routing_ptr_const(const sbpt_store_t* st, size_t* out_bytes)
{
    const sbpt_store_prefix_t* p = (const sbpt_store_prefix_t*)(const void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}

// Mark meta dirty (coarse fallback marks active routing/part blocks dirty; fine helpers narrow CRC/flush scope)
void sbpt_store_mark_meta_dirty(sbpt_store_t* st);
void sbpt_store_mark_part_meta_dirty(sbpt_store_t* st, uint32_t part_id);
void sbpt_store_mark_routing_dirty(sbpt_store_t* st, size_t off, size_t len);
void sbpt_part_set_used(sbpt_store_t* st, uint32_t part_id, uint32_t used_bytes);

// Initialize a standard 64-byte per-data-partition metadata header at offset 0 of a partition
static inline void sbpt_dpart_hdr_init(sbpt_dpart_hdr_t* hdr, uint32_t part_id, sbpt_kind_t kind, uint32_t used_bytes)
{
    memset(hdr, 0, sizeof(*hdr));
    hdr->magic = SBPT_DPART_MAGIC;
    hdr->part_id = part_id;
    hdr->ds_kind = (uint32_t)kind;
    hdr->flags = SBPT_PART_ACTIVE;
    hdr->used_bytes = used_bytes;
}

// Partition lifecycle (per-instance slab packing up to 16 MiB/slab, unlinks empty slabs)
int sbpt_part_alloc(sbpt_store_t* st, uint32_t flags, uint32_t* out_part_id);
int sbpt_part_free(sbpt_store_t* st, uint32_t part_id);

// Acquire/release mapped pointer to a partition (pins slab in Partition LRU Map Cache + per-partition RW-lock)
int sbpt_part_acquire_ro(sbpt_store_t* st, uint32_t part_id, const void** out_ptr);
void sbpt_part_release_ro(sbpt_store_t* st, uint32_t part_id);
int sbpt_part_acquire_rw(sbpt_store_t* st, uint32_t part_id, void** out_ptr);
void sbpt_part_release_rw(sbpt_store_t* st, uint32_t part_id, int modified);

// Stack-pinned RO partition cursor (0-frame fast-path hit, cold tail-call miss)
typedef struct {
    sbpt_store_t* st;
    const void* base;
    uint32_t pid;
} sbpt_part_rc_t;

int sbpt_part_rc_switch_cold(sbpt_part_rc_t* rc, uint32_t pid);

static inline void sbpt_part_rc_init(sbpt_part_rc_t* rc, sbpt_store_t* st)
{
    rc->st = st;
    rc->base = NULL;
    rc->pid = SBPT_INVALID_ID;
}

static inline int sbpt_part_rc_pin(sbpt_part_rc_t* rc, uint32_t pid)
{
    if (__builtin_expect(rc->pid == pid && rc->base != NULL, 1))
        return SBPT_OK;
    return sbpt_part_rc_switch_cold(rc, pid);
}

static inline void sbpt_part_rc_done(sbpt_part_rc_t* rc)
{
    if (rc->pid != SBPT_INVALID_ID) {
        sbpt_part_release_ro(rc->st, rc->pid);
        rc->pid = SBPT_INVALID_ID;
        rc->base = NULL;
    }
}

// Two-phase dup(fd) persist plan: JS thread preps CRCs & dups fds (~20us), worker syncs fds lock-free (0 HTTP 500s)
typedef struct {
    sbpt_store_t* st;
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
    sbpt_meta_hdr_t sb_hdr;
} sbpt_persist_plan_t;

void sbpt_persist_plan_init(sbpt_persist_plan_t* p);
void sbpt_persist_plan_free(sbpt_persist_plan_t* p);
int sbpt_store_persist_prep(sbpt_store_t* st, sbpt_persist_plan_t* p);
int sbpt_store_persist_sync_data(sbpt_persist_plan_t* p, int full);
int sbpt_store_persist_commit_meta(sbpt_persist_plan_t* p, int full, int* out_clean);
int sbpt_store_persist_sync_meta(sbpt_persist_plan_t* p, int full);
void sbpt_store_persist_finish_meta(sbpt_persist_plan_t* p, int sync_rc);

// Full CRC32C verification of meta.mds and all live partition data
int sbpt_store_verify(sbpt_store_t* st);

// Explicit cold eviction across mapped slabs (respects OS semantics)
void sbpt_store_evict_cold(sbpt_store_t* st);

// Repacks sparse slabs via uncached temp files and unlinks dead slabs
int sbpt_store_compact(sbpt_store_t* st);

// Live observability telemetry
void sbpt_store_stats(sbpt_store_t* st, sbpt_stats_t* out);

// Promote heap-backed slab 0 to fixed-base anon mmap before concurrent async pins
int sbpt_store_promote_if_heap(sbpt_store_t* st);

// Epoch-based deferred blob release (keeps sbpt_dval_t blob refs alive across async work() -> JS finish())
typedef void (*sbpt_val_reclaim_fn)(sbpt_store_t* st, uint64_t lo, uint64_t hi);
uint64_t sbpt_store_val_pin(sbpt_store_t* st);
void sbpt_store_val_unpin_only(sbpt_store_t* st, uint64_t epoch);
int sbpt_store_val_has_retired(const sbpt_store_t* st);
int sbpt_store_val_defer(sbpt_store_t* st, uint64_t lo, uint64_t hi, sbpt_val_reclaim_fn reclaim_fn);
void sbpt_store_val_sweep(sbpt_store_t* st, int force_all);
void sbpt_store_val_discard_retired(sbpt_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
