#ifndef MDS_STORE_H
#define MDS_STORE_H

#include "mds-common.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct mds_store mds_store_t;
typedef struct mds_budget mds_budget_t;

// Shared resident-slab memory budget across multiple mds_store_t instances (e.g. Database collections + indexes)
mds_budget_t* mds_budget_create(uint64_t limit_bytes);
void mds_budget_destroy(mds_budget_t* budget);
int mds_store_attach_budget(mds_store_t* st, mds_budget_t* budget);
uint64_t mds_budget_mapped_bytes(const mds_budget_t* budget);
void mds_store_set_sequential(mds_store_t* st, int sequential);
void mds_store_evict_slab(mds_store_t* st, uint32_t slab_id);

// Create a new per-instance store (path == NULL => in-memory, path != NULL => disk directory)
int mds_store_create(mds_kind_t kind, const mds_opts_t* opts, mds_store_t** out);

// Open an existing disk-backed per-instance store (verifies header & meta CRCs, fails closed if DIRTY)
int mds_store_open(mds_kind_t kind, const mds_opts_t* opts, mds_store_t** out);

// Close store cleanly (updates CRCs, clears DIRTY, non-blocking MS_ASYNC only; NEVER hard-syncs)
int mds_store_close(mds_store_t* st);

// Access meta header, partition entries, and routing inline via offset-0 prefix (zero cross-TU call)
typedef struct {
    uint8_t* meta_base;
    uint32_t part_size;
    uint8_t part_shift;
    uint8_t is_disk;
    uint8_t read_only;
    uint8_t closed;
} mds_store_prefix_t;

static inline mds_meta_hdr_t* mds_store_hdr(mds_store_t* st)
{
    return (mds_meta_hdr_t*)(void*)((mds_store_prefix_t*)(void*)st)->meta_base;
}
static inline const mds_meta_hdr_t* mds_store_hdr_const(const mds_store_t* st)
{
    return (const mds_meta_hdr_t*)(const void*)((const mds_store_prefix_t*)(const void*)st)->meta_base;
}
static inline void* mds_store_smeta(mds_store_t* st)
{
    return (void*)mds_store_hdr(st)->smeta;
}
static inline const void* mds_store_smeta_const(const mds_store_t* st)
{
    return (const void*)mds_store_hdr_const(st)->smeta;
}
static inline mds_part_entry_t* mds_store_part_entry(mds_store_t* st, uint32_t part_id)
{
    uint8_t* mb = ((mds_store_prefix_t*)(void*)st)->meta_base;
    mds_meta_hdr_t* h = (mds_meta_hdr_t*)(void*)mb;
    if (part_id >= h->part_count)
        return NULL;
    return &((mds_part_entry_t*)(void*)(mb + h->part_table_off))[part_id];
}
static inline const mds_part_entry_t* mds_store_part_entry_const(const mds_store_t* st, uint32_t part_id)
{
    const uint8_t* mb = ((const mds_store_prefix_t*)(const void*)st)->meta_base;
    const mds_meta_hdr_t* h = (const mds_meta_hdr_t*)(const void*)mb;
    if (part_id >= h->part_count)
        return NULL;
    return &((const mds_part_entry_t*)(const void*)(mb + h->part_table_off))[part_id];
}
static inline uint32_t mds_store_part_count(const mds_store_t* st)
{
    return mds_store_hdr_const(st)->part_count;
}
static inline uint32_t mds_store_part_size(const mds_store_t* st)
{
    return ((const mds_store_prefix_t*)(const void*)st)->part_size;
}
static inline uint32_t mds_store_part_shift(const mds_store_t* st)
{
    return (uint32_t)((const mds_store_prefix_t*)(const void*)st)->part_shift;
}
static inline int mds_store_is_readonly(const mds_store_t* st)
{
    return (int)((const mds_store_prefix_t*)(const void*)st)->read_only;
}
static inline int mds_store_is_disk(const mds_store_t* st)
{
    return (int)((const mds_store_prefix_t*)(const void*)st)->is_disk;
}

// Routing index inside meta.mds (small per-instance indexes: hash part_dir, sorted fences, bboxes)
int mds_store_routing_resize(mds_store_t* st, size_t new_bytes);
static inline void* mds_store_routing_ptr(mds_store_t* st, size_t* out_bytes)
{
    uint8_t* mb = ((mds_store_prefix_t*)(void*)st)->meta_base;
    mds_meta_hdr_t* h = (mds_meta_hdr_t*)(void*)mb;
    if (out_bytes)
        *out_bytes = (size_t)h->routing_bytes;
    return mb + h->routing_off;
}
static inline const void* mds_store_routing_ptr_const(const mds_store_t* st, size_t* out_bytes)
{
    const uint8_t* mb = ((const mds_store_prefix_t*)(const void*)st)->meta_base;
    const mds_meta_hdr_t* h = (const mds_meta_hdr_t*)(const void*)mb;
    if (out_bytes)
        *out_bytes = (size_t)h->routing_bytes;
    return mb + h->routing_off;
}

// Mark meta.mds dirty (flips DIRTY bit 0->1 once; no-op if already dirty)
void mds_store_mark_meta_dirty(mds_store_t* st);

// Partition lifecycle (per-instance slab packing up to 16 MiB/slab, unlinks empty slabs)
int mds_part_alloc(mds_store_t* st, uint32_t flags, uint32_t* out_part_id);
int mds_part_free(mds_store_t* st, uint32_t part_id);
int mds_part_seal(mds_store_t* st, uint32_t part_id);

// Acquire/release mapped pointer to a partition (pins slab in Partition LRU Map Cache + per-partition RW-lock)
int mds_part_acquire_ro(mds_store_t* st, uint32_t part_id, const void** out_ptr);
void mds_part_release_ro(mds_store_t* st, uint32_t part_id);
int mds_part_acquire_rw(mds_store_t* st, uint32_t part_id, void** out_ptr);
void mds_part_release_rw(mds_store_t* st, uint32_t part_id, int modified);

// Stack-pinned RO partition cursor (0-frame fast-path hit, cold tail-call miss)
typedef struct {
    mds_store_t* st;
    const void* base;
    uint32_t pid;
} mds_part_rc_t;

int mds_part_rc_switch_cold(mds_part_rc_t* rc, uint32_t pid);

static inline void mds_part_rc_init(mds_part_rc_t* rc, mds_store_t* st)
{
    rc->st = st;
    rc->base = NULL;
    rc->pid = MDS_INVALID_ID;
}

static inline int mds_part_rc_pin(mds_part_rc_t* rc, uint32_t pid)
{
    if (__builtin_expect(rc->pid == pid && rc->base != NULL, 1))
        return MDS_OK;
    return mds_part_rc_switch_cold(rc, pid);
}

static inline void mds_part_rc_done(mds_part_rc_t* rc)
{
    if (rc->pid != MDS_INVALID_ID) {
        mds_part_release_ro(rc->st, rc->pid);
        rc->pid = MDS_INVALID_ID;
        rc->base = NULL;
    }
}

// Batch scatter-gather prefetch across partition IDs (Linux process_madvise PIDFD_SELF / macOS F_RDADVISEV)
void mds_part_prefetch(mds_store_t* st, const uint32_t* part_ids, size_t n, int keep_hot);

// Store-level exclusive/shared lock helpers for multi-partition operations
int mds_store_try_rlock(mds_store_t* st);
void mds_store_runlock(mds_store_t* st);
int mds_store_try_wlock(mds_store_t* st);
void mds_store_wunlock(mds_store_t* st);

// User-controlled durability (ONLY place that calls msync(MS_SYNC) + F_BARRIERFSYNC/F_FULLFSYNC/fdatasync/fsync)
int mds_store_persist(mds_store_t* st, int full);

// Two-phase dup(fd) persist plan: JS thread preps CRCs & dups fds (~20us), worker syncs fds lock-free (0 HTTP 500s)
typedef struct {
    mds_store_t* st;
    uint64_t start_gen;
    uint32_t nslabs;
    uint32_t* slab_ids;
    uint32_t* slab_crcs;
    int* data_fds;
    uint32_t ndata_fds;
    int meta_fd;
    int dir_fd;
} mds_persist_plan_t;

void mds_persist_plan_init(mds_persist_plan_t* p);
void mds_persist_plan_free(mds_persist_plan_t* p);
int mds_store_persist_prep(mds_store_t* st, mds_persist_plan_t* p);
int mds_store_persist_sync_data(mds_persist_plan_t* p, int full);
int mds_store_persist_commit_meta(mds_persist_plan_t* p, int full, int* out_clean);
int mds_store_persist_sync_meta(mds_persist_plan_t* p, int full);

// Full CRC32C verification of meta.mds and all live partition data
int mds_store_verify(mds_store_t* st);

// Explicit cold eviction across mapped slabs (respects OS semantics)
void mds_store_evict_cold(mds_store_t* st);

// Repacks sparse slabs via uncached temp files and unlinks dead slabs
int mds_store_compact(mds_store_t* st);

// Live observability telemetry
void mds_store_stats(mds_store_t* st, mds_stats_t* out);

// Fast O(1) disk byte total (zero syscalls / zero mincore)
uint64_t mds_store_disk_bytes(const mds_store_t* st);

// Promote heap-backed slab 0 to fixed-base anon mmap before concurrent async pins
int mds_store_promote_if_heap(mds_store_t* st);

// Return slab ID backing part_id (or MDS_INVALID_ID)
uint32_t mds_part_slab_id(const mds_store_t* st, uint32_t part_id);

// Epoch-based deferred blob release (keeps dval_t blob refs alive across async work() -> JS finish())
typedef void (*mds_val_reclaim_fn)(mds_store_t* st, uint64_t lo, uint64_t hi);
uint64_t mds_store_val_pin(mds_store_t* st);
void mds_store_val_unpin_only(mds_store_t* st, uint64_t epoch);
int mds_store_val_has_retired(const mds_store_t* st);
int mds_store_val_defer(mds_store_t* st, uint64_t lo, uint64_t hi, mds_val_reclaim_fn reclaim_fn);
void mds_store_val_sweep(mds_store_t* st, int force_all);

#ifdef __cplusplus
}
#endif

#endif
