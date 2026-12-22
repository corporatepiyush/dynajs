#ifndef LRU_STORE_H
#define LRU_STORE_H

#include "lru-sys.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct lru_store lru_store_t;

// Create a new per-instance store (path == NULL => in-memory, path != NULL => disk directory)
int lru_store_create(lru_kind_t kind, const lru_opts_t* opts, lru_store_t** out);

// Open an existing disk-backed per-instance store (verifies header & meta CRCs, fails closed if DIRTY)
int lru_store_open(lru_kind_t kind, const lru_opts_t* opts, lru_store_t** out);

// Close store cleanly (updates CRCs, clears DIRTY, non-blocking MS_ASYNC only; NEVER hard-syncs)
int lru_store_close(lru_store_t* st);

// Access meta header, partitioned part-table entries, and routing inline via offset-0 prefix (zero cross-TU call)
typedef struct {
    lru_meta_hdr_t* active_hdr;
    lru_part_entry_t* part_blk0;
    _Atomic(lru_part_entry_t**) part_blks;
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
} lru_store_prefix_t;

static inline lru_meta_hdr_t* lru_store_hdr(lru_store_t* st)
{
    return ((lru_store_prefix_t*)(void*)st)->active_hdr;
}
static inline const lru_meta_hdr_t* lru_store_hdr_const(const lru_store_t* st)
{
    return ((const lru_store_prefix_t*)(const void*)st)->active_hdr;
}
static inline void* lru_store_smeta(lru_store_t* st)
{
    return (void*)lru_store_hdr(st)->smeta;
}
static inline const void* lru_store_smeta_const(const lru_store_t* st)
{
    return (const void*)lru_store_hdr_const(st)->smeta;
}
static inline lru_part_entry_t* lru_store_part_entry(lru_store_t* st, uint32_t part_id)
{
    lru_store_prefix_t* p = (lru_store_prefix_t*)(void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    lru_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline const lru_part_entry_t* lru_store_part_entry_const(const lru_store_t* st, uint32_t part_id)
{
    const lru_store_prefix_t* p = (const lru_store_prefix_t*)(const void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    lru_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline uint32_t lru_store_part_count(const lru_store_t* st)
{
    return lru_store_hdr_const(st)->part_count;
}
static inline uint32_t lru_store_part_size(const lru_store_t* st)
{
    return ((const lru_store_prefix_t*)(const void*)st)->part_size;
}
static inline uint32_t lru_store_meta_part_size(const lru_store_t* st)
{
    return ((const lru_store_prefix_t*)(const void*)st)->meta_part_size;
}
static inline uint32_t lru_store_part_shift(const lru_store_t* st)
{
    return (uint32_t)((const lru_store_prefix_t*)(const void*)st)->part_shift;
}
static inline int lru_store_is_readonly(const lru_store_t* st)
{
    return (int)((const lru_store_prefix_t*)(const void*)st)->read_only;
}
static inline int lru_store_is_disk(const lru_store_t* st)
{
    return (int)((const lru_store_prefix_t*)(const void*)st)->is_disk;
}

// Routing index inside partitioned idx.mds (contiguous VA, demand-paged in metaPartitionSize chunks)
int lru_store_routing_resize(lru_store_t* st, size_t new_bytes);
static inline void* lru_store_routing_ptr(lru_store_t* st, size_t* out_bytes)
{
    lru_store_prefix_t* p = (lru_store_prefix_t*)(void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}
static inline const void* lru_store_routing_ptr_const(const lru_store_t* st, size_t* out_bytes)
{
    const lru_store_prefix_t* p = (const lru_store_prefix_t*)(const void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}

// Mark meta dirty (coarse fallback marks active routing/part blocks dirty; fine helpers narrow CRC/flush scope)
void lru_store_mark_meta_dirty(lru_store_t* st);
void lru_store_mark_part_meta_dirty(lru_store_t* st, uint32_t part_id);
void lru_store_mark_routing_dirty(lru_store_t* st, size_t off, size_t len);
void lru_part_set_used(lru_store_t* st, uint32_t part_id, uint32_t used_bytes);

// Initialize a standard 64-byte per-data-partition metadata header at offset 0 of a partition
static inline void lru_dpart_hdr_init(lru_dpart_hdr_t* hdr, uint32_t part_id, lru_kind_t kind, uint32_t used_bytes)
{
    memset(hdr, 0, sizeof(*hdr));
    hdr->magic = LRU_DPART_MAGIC;
    hdr->part_id = part_id;
    hdr->ds_kind = (uint32_t)kind;
    hdr->flags = LRU_PART_ACTIVE;
    hdr->used_bytes = used_bytes;
}

// Partition lifecycle (per-instance slab packing up to 16 MiB/slab, unlinks empty slabs)
int lru_part_alloc(lru_store_t* st, uint32_t flags, uint32_t* out_part_id);
int lru_part_free(lru_store_t* st, uint32_t part_id);

// Acquire/release mapped pointer to a partition (pins slab in Partition LRU Map Cache + per-partition RW-lock)
int lru_part_acquire_ro(lru_store_t* st, uint32_t part_id, const void** out_ptr);
void lru_part_release_ro(lru_store_t* st, uint32_t part_id);
int lru_part_acquire_rw(lru_store_t* st, uint32_t part_id, void** out_ptr);
void lru_part_release_rw(lru_store_t* st, uint32_t part_id, int modified);

// Stack-pinned RO partition cursor (0-frame fast-path hit, cold tail-call miss)
typedef struct {
    lru_store_t* st;
    const void* base;
    uint32_t pid;
} lru_part_rc_t;

int lru_part_rc_switch_cold(lru_part_rc_t* rc, uint32_t pid);

static inline void lru_part_rc_init(lru_part_rc_t* rc, lru_store_t* st)
{
    rc->st = st;
    rc->base = NULL;
    rc->pid = LRU_INVALID_ID;
}

static inline int lru_part_rc_pin(lru_part_rc_t* rc, uint32_t pid)
{
    if (__builtin_expect(rc->pid == pid && rc->base != NULL, 1))
        return LRU_OK;
    return lru_part_rc_switch_cold(rc, pid);
}

static inline void lru_part_rc_done(lru_part_rc_t* rc)
{
    if (rc->pid != LRU_INVALID_ID) {
        lru_part_release_ro(rc->st, rc->pid);
        rc->pid = LRU_INVALID_ID;
        rc->base = NULL;
    }
}

// Two-phase dup(fd) persist plan: JS thread preps CRCs & dups fds (~20us), worker syncs fds lock-free (0 HTTP 500s)
typedef struct {
    lru_store_t* st;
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
    lru_meta_hdr_t sb_hdr;
} lru_persist_plan_t;

void lru_persist_plan_init(lru_persist_plan_t* p);
void lru_persist_plan_free(lru_persist_plan_t* p);
int lru_store_persist_prep(lru_store_t* st, lru_persist_plan_t* p);
int lru_store_persist_sync_data(lru_persist_plan_t* p, int full);
int lru_store_persist_commit_meta(lru_persist_plan_t* p, int full, int* out_clean);
int lru_store_persist_sync_meta(lru_persist_plan_t* p, int full);
void lru_store_persist_finish_meta(lru_persist_plan_t* p, int sync_rc);

// Full CRC32C verification of meta.mds and all live partition data
int lru_store_verify(lru_store_t* st);

// Explicit cold eviction across mapped slabs (respects OS semantics)
void lru_store_evict_cold(lru_store_t* st);

// Repacks sparse slabs via uncached temp files and unlinks dead slabs
int lru_store_compact(lru_store_t* st);

// Live observability telemetry
void lru_store_stats(lru_store_t* st, lru_stats_t* out);

// Promote heap-backed slab 0 to fixed-base anon mmap before concurrent async pins
int lru_store_promote_if_heap(lru_store_t* st);

// Epoch-based deferred blob release (keeps lru_dval_t blob refs alive across async work() -> JS finish())
typedef void (*lru_val_reclaim_fn)(lru_store_t* st, uint64_t lo, uint64_t hi);
uint64_t lru_store_val_pin(lru_store_t* st);
void lru_store_val_unpin_only(lru_store_t* st, uint64_t epoch);
int lru_store_val_has_retired(const lru_store_t* st);
int lru_store_val_defer(lru_store_t* st, uint64_t lo, uint64_t hi, lru_val_reclaim_fn reclaim_fn);
void lru_store_val_sweep(lru_store_t* st, int force_all);

#ifdef __cplusplus
}
#endif

#endif
