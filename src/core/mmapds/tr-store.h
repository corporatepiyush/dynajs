#ifndef TR_STORE_H
#define TR_STORE_H

#include "tr-sys.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct tr_store tr_store_t;

// Create a new per-instance store (path == NULL => in-memory, path != NULL => disk directory)
int tr_store_create(tr_kind_t kind, const tr_opts_t* opts, tr_store_t** out);

// Open an existing disk-backed per-instance store (verifies header & meta CRCs, fails closed if DIRTY)
int tr_store_open(tr_kind_t kind, const tr_opts_t* opts, tr_store_t** out);

// Close store cleanly (updates CRCs, clears DIRTY, non-blocking MS_ASYNC only; NEVER hard-syncs)
int tr_store_close(tr_store_t* st);

// Access meta header, partitioned part-table entries, and routing inline via offset-0 prefix (zero cross-TU call)
typedef struct {
    tr_meta_hdr_t* active_hdr;
    tr_part_entry_t* part_blk0;
    _Atomic(tr_part_entry_t**) part_blks;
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
} tr_store_prefix_t;

static inline tr_meta_hdr_t* tr_store_hdr(tr_store_t* st)
{
    return ((tr_store_prefix_t*)(void*)st)->active_hdr;
}
static inline const tr_meta_hdr_t* tr_store_hdr_const(const tr_store_t* st)
{
    return ((const tr_store_prefix_t*)(const void*)st)->active_hdr;
}
static inline void* tr_store_smeta(tr_store_t* st)
{
    return (void*)tr_store_hdr(st)->smeta;
}
static inline const void* tr_store_smeta_const(const tr_store_t* st)
{
    return (const void*)tr_store_hdr_const(st)->smeta;
}
static inline tr_part_entry_t* tr_store_part_entry(tr_store_t* st, uint32_t part_id)
{
    tr_store_prefix_t* p = (tr_store_prefix_t*)(void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    tr_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline const tr_part_entry_t* tr_store_part_entry_const(const tr_store_t* st, uint32_t part_id)
{
    const tr_store_prefix_t* p = (const tr_store_prefix_t*)(const void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    tr_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline uint32_t tr_store_part_count(const tr_store_t* st)
{
    return tr_store_hdr_const(st)->part_count;
}
static inline uint32_t tr_store_part_size(const tr_store_t* st)
{
    return ((const tr_store_prefix_t*)(const void*)st)->part_size;
}
static inline uint32_t tr_store_meta_part_size(const tr_store_t* st)
{
    return ((const tr_store_prefix_t*)(const void*)st)->meta_part_size;
}
static inline uint32_t tr_store_part_shift(const tr_store_t* st)
{
    return (uint32_t)((const tr_store_prefix_t*)(const void*)st)->part_shift;
}
static inline int tr_store_is_readonly(const tr_store_t* st)
{
    return (int)((const tr_store_prefix_t*)(const void*)st)->read_only;
}
static inline int tr_store_is_disk(const tr_store_t* st)
{
    return (int)((const tr_store_prefix_t*)(const void*)st)->is_disk;
}

// Routing index inside partitioned idx.mds (contiguous VA, demand-paged in metaPartitionSize chunks)
int tr_store_routing_resize(tr_store_t* st, size_t new_bytes);
static inline void* tr_store_routing_ptr(tr_store_t* st, size_t* out_bytes)
{
    tr_store_prefix_t* p = (tr_store_prefix_t*)(void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}
static inline const void* tr_store_routing_ptr_const(const tr_store_t* st, size_t* out_bytes)
{
    const tr_store_prefix_t* p = (const tr_store_prefix_t*)(const void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}

// Mark meta dirty (coarse fallback marks active routing/part blocks dirty; fine helpers narrow CRC/flush scope)
void tr_store_mark_meta_dirty(tr_store_t* st);
void tr_store_mark_part_meta_dirty(tr_store_t* st, uint32_t part_id);
void tr_store_mark_routing_dirty(tr_store_t* st, size_t off, size_t len);
void tr_part_set_used(tr_store_t* st, uint32_t part_id, uint32_t used_bytes);

// Initialize a standard 64-byte per-data-partition metadata header at offset 0 of a partition
static inline void tr_dpart_hdr_init(tr_dpart_hdr_t* hdr, uint32_t part_id, tr_kind_t kind, uint32_t used_bytes)
{
    memset(hdr, 0, sizeof(*hdr));
    hdr->magic = TR_DPART_MAGIC;
    hdr->part_id = part_id;
    hdr->ds_kind = (uint32_t)kind;
    hdr->flags = TR_PART_ACTIVE;
    hdr->used_bytes = used_bytes;
}

// Partition lifecycle (per-instance slab packing up to 16 MiB/slab, unlinks empty slabs)
int tr_part_alloc(tr_store_t* st, uint32_t flags, uint32_t* out_part_id);
int tr_part_free(tr_store_t* st, uint32_t part_id);

// Acquire/release mapped pointer to a partition (pins slab in Partition LRU Map Cache + per-partition RW-lock)
int tr_part_acquire_ro(tr_store_t* st, uint32_t part_id, const void** out_ptr);
void tr_part_release_ro(tr_store_t* st, uint32_t part_id);
int tr_part_acquire_rw(tr_store_t* st, uint32_t part_id, void** out_ptr);
void tr_part_release_rw(tr_store_t* st, uint32_t part_id, int modified);

// Stack-pinned RO partition cursor (0-frame fast-path hit, cold tail-call miss)
typedef struct {
    tr_store_t* st;
    const void* base;
    uint32_t pid;
} tr_part_rc_t;

int tr_part_rc_switch_cold(tr_part_rc_t* rc, uint32_t pid);

static inline void tr_part_rc_init(tr_part_rc_t* rc, tr_store_t* st)
{
    rc->st = st;
    rc->base = NULL;
    rc->pid = TR_INVALID_ID;
}

static inline int tr_part_rc_pin(tr_part_rc_t* rc, uint32_t pid)
{
    if (__builtin_expect(rc->pid == pid && rc->base != NULL, 1))
        return TR_OK;
    return tr_part_rc_switch_cold(rc, pid);
}

static inline void tr_part_rc_done(tr_part_rc_t* rc)
{
    if (rc->pid != TR_INVALID_ID) {
        tr_part_release_ro(rc->st, rc->pid);
        rc->pid = TR_INVALID_ID;
        rc->base = NULL;
    }
}

// Two-phase dup(fd) persist plan: JS thread preps CRCs & dups fds (~20us), worker syncs fds lock-free (0 HTTP 500s)
typedef struct {
    tr_store_t* st;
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
    tr_meta_hdr_t sb_hdr;
} tr_persist_plan_t;

void tr_persist_plan_init(tr_persist_plan_t* p);
void tr_persist_plan_free(tr_persist_plan_t* p);
int tr_store_persist_prep(tr_store_t* st, tr_persist_plan_t* p);
int tr_store_persist_sync_data(tr_persist_plan_t* p, int full);
int tr_store_persist_commit_meta(tr_persist_plan_t* p, int full, int* out_clean);
int tr_store_persist_sync_meta(tr_persist_plan_t* p, int full);
void tr_store_persist_finish_meta(tr_persist_plan_t* p, int sync_rc);

// Full CRC32C verification of meta.mds and all live partition data
int tr_store_verify(tr_store_t* st);

// Explicit cold eviction across mapped slabs (respects OS semantics)
void tr_store_evict_cold(tr_store_t* st);

// Repacks sparse slabs via uncached temp files and unlinks dead slabs
int tr_store_compact(tr_store_t* st);

// Live observability telemetry
void tr_store_stats(tr_store_t* st, tr_stats_t* out);

// Promote heap-backed slab 0 to fixed-base anon mmap before concurrent async pins
int tr_store_promote_if_heap(tr_store_t* st);

// Epoch-based deferred blob release (keeps tr_dval_t blob refs alive across async work() -> JS finish())
typedef void (*tr_val_reclaim_fn)(tr_store_t* st, uint64_t lo, uint64_t hi);
uint64_t tr_store_val_pin(tr_store_t* st);
void tr_store_val_unpin_only(tr_store_t* st, uint64_t epoch);
int tr_store_val_has_retired(const tr_store_t* st);
int tr_store_val_defer(tr_store_t* st, uint64_t lo, uint64_t hi, tr_val_reclaim_fn reclaim_fn);
void tr_store_val_sweep(tr_store_t* st, int force_all);

#ifdef __cplusplus
}
#endif

#endif
