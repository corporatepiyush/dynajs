#ifndef HD_STORE_H
#define HD_STORE_H

#include "hd-sys.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct hd_store hd_store_t;

// Create a new per-instance store (path == NULL => in-memory, path != NULL => disk directory)
int hd_store_create(hd_kind_t kind, const hd_opts_t* opts, hd_store_t** out);

// Open an existing disk-backed per-instance store (verifies header & meta CRCs, fails closed if DIRTY)
int hd_store_open(hd_kind_t kind, const hd_opts_t* opts, hd_store_t** out);

// Close store cleanly (updates CRCs, clears DIRTY, non-blocking MS_ASYNC only; NEVER hard-syncs)
int hd_store_close(hd_store_t* st);

// Access meta header, partitioned part-table entries, and routing inline via offset-0 prefix (zero cross-TU call)
typedef struct {
    hd_meta_hdr_t* active_hdr;
    hd_part_entry_t* part_blk0;
    _Atomic(hd_part_entry_t**) part_blks;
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
} hd_store_prefix_t;

static inline hd_meta_hdr_t* hd_store_hdr(hd_store_t* st)
{
    return ((hd_store_prefix_t*)(void*)st)->active_hdr;
}
static inline const hd_meta_hdr_t* hd_store_hdr_const(const hd_store_t* st)
{
    return ((const hd_store_prefix_t*)(const void*)st)->active_hdr;
}
static inline void* hd_store_smeta(hd_store_t* st)
{
    return (void*)hd_store_hdr(st)->smeta;
}
static inline const void* hd_store_smeta_const(const hd_store_t* st)
{
    return (const void*)hd_store_hdr_const(st)->smeta;
}
static inline hd_part_entry_t* hd_store_part_entry(hd_store_t* st, uint32_t part_id)
{
    hd_store_prefix_t* p = (hd_store_prefix_t*)(void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    hd_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline const hd_part_entry_t* hd_store_part_entry_const(const hd_store_t* st, uint32_t part_id)
{
    const hd_store_prefix_t* p = (const hd_store_prefix_t*)(const void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    hd_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline uint32_t hd_store_part_count(const hd_store_t* st)
{
    return hd_store_hdr_const(st)->part_count;
}
static inline uint32_t hd_store_part_size(const hd_store_t* st)
{
    return ((const hd_store_prefix_t*)(const void*)st)->part_size;
}
static inline uint32_t hd_store_meta_part_size(const hd_store_t* st)
{
    return ((const hd_store_prefix_t*)(const void*)st)->meta_part_size;
}
static inline uint32_t hd_store_part_shift(const hd_store_t* st)
{
    return (uint32_t)((const hd_store_prefix_t*)(const void*)st)->part_shift;
}
static inline int hd_store_is_readonly(const hd_store_t* st)
{
    return (int)((const hd_store_prefix_t*)(const void*)st)->read_only;
}
static inline int hd_store_is_disk(const hd_store_t* st)
{
    return (int)((const hd_store_prefix_t*)(const void*)st)->is_disk;
}

// Routing index inside partitioned idx.mds (contiguous VA, demand-paged in metaPartitionSize chunks)
int hd_store_routing_resize(hd_store_t* st, size_t new_bytes);
static inline void* hd_store_routing_ptr(hd_store_t* st, size_t* out_bytes)
{
    hd_store_prefix_t* p = (hd_store_prefix_t*)(void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}
static inline const void* hd_store_routing_ptr_const(const hd_store_t* st, size_t* out_bytes)
{
    const hd_store_prefix_t* p = (const hd_store_prefix_t*)(const void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}

// Mark meta dirty (coarse fallback marks active routing/part blocks dirty; fine helpers narrow CRC/flush scope)
void hd_store_mark_meta_dirty(hd_store_t* st);
void hd_store_mark_part_meta_dirty(hd_store_t* st, uint32_t part_id);
void hd_store_mark_routing_dirty(hd_store_t* st, size_t off, size_t len);
void hd_part_set_used(hd_store_t* st, uint32_t part_id, uint32_t used_bytes);

// Initialize a standard 64-byte per-data-partition metadata header at offset 0 of a partition
static inline void hd_dpart_hdr_init(hd_dpart_hdr_t* hdr, uint32_t part_id, hd_kind_t kind, uint32_t used_bytes)
{
    memset(hdr, 0, sizeof(*hdr));
    hdr->magic = HD_DPART_MAGIC;
    hdr->part_id = part_id;
    hdr->ds_kind = (uint32_t)kind;
    hdr->flags = HD_PART_ACTIVE;
    hdr->used_bytes = used_bytes;
}

// Partition lifecycle (per-instance slab packing up to 16 MiB/slab, unlinks empty slabs)
int hd_part_alloc(hd_store_t* st, uint32_t flags, uint32_t* out_part_id);
int hd_part_free(hd_store_t* st, uint32_t part_id);

// Acquire/release mapped pointer to a partition (pins slab in Partition LRU Map Cache + per-partition RW-lock)
int hd_part_acquire_ro(hd_store_t* st, uint32_t part_id, const void** out_ptr);
void hd_part_release_ro(hd_store_t* st, uint32_t part_id);
int hd_part_acquire_rw(hd_store_t* st, uint32_t part_id, void** out_ptr);
void hd_part_release_rw(hd_store_t* st, uint32_t part_id, int modified);

// Stack-pinned RO partition cursor (0-frame fast-path hit, cold tail-call miss)
typedef struct {
    hd_store_t* st;
    const void* base;
    uint32_t pid;
} hd_part_rc_t;

int hd_part_rc_switch_cold(hd_part_rc_t* rc, uint32_t pid);

static inline void hd_part_rc_init(hd_part_rc_t* rc, hd_store_t* st)
{
    rc->st = st;
    rc->base = NULL;
    rc->pid = HD_INVALID_ID;
}

static inline int hd_part_rc_pin(hd_part_rc_t* rc, uint32_t pid)
{
    if (__builtin_expect(rc->pid == pid && rc->base != NULL, 1))
        return HD_OK;
    return hd_part_rc_switch_cold(rc, pid);
}

static inline void hd_part_rc_done(hd_part_rc_t* rc)
{
    if (rc->pid != HD_INVALID_ID) {
        hd_part_release_ro(rc->st, rc->pid);
        rc->pid = HD_INVALID_ID;
        rc->base = NULL;
    }
}

// Batch scatter-gather prefetch across partition IDs (Linux process_madvise PIDFD_SELF / macOS F_RDADVISEV)
void hd_part_prefetch(hd_store_t* st, const uint32_t* part_ids, size_t n, int keep_hot);

// User-controlled durability (ONLY place that calls msync(MS_SYNC) + F_BARRIERFSYNC/F_FULLFSYNC/fdatasync/fsync)
int hd_store_persist(hd_store_t* st, int full);

// Two-phase dup(fd) persist plan: JS thread preps CRCs & dups fds (~20us), worker syncs fds lock-free (0 HTTP 500s)
typedef struct {
    hd_store_t* st;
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
    hd_meta_hdr_t sb_hdr;
} hd_persist_plan_t;

void hd_persist_plan_init(hd_persist_plan_t* p);
void hd_persist_plan_free(hd_persist_plan_t* p);
int hd_store_persist_prep(hd_store_t* st, hd_persist_plan_t* p);
int hd_store_persist_sync_data(hd_persist_plan_t* p, int full);
int hd_store_persist_commit_meta(hd_persist_plan_t* p, int full, int* out_clean);
int hd_store_persist_sync_meta(hd_persist_plan_t* p, int full);
void hd_store_persist_finish_meta(hd_persist_plan_t* p, int sync_rc);

// Full CRC32C verification of meta.mds and all live partition data
int hd_store_verify(hd_store_t* st);

// Explicit cold eviction across mapped slabs (respects OS semantics)
void hd_store_evict_cold(hd_store_t* st);

// Repacks sparse slabs via uncached temp files and unlinks dead slabs
int hd_store_compact(hd_store_t* st);

// Live observability telemetry
void hd_store_stats(hd_store_t* st, hd_stats_t* out);

// Promote heap-backed slab 0 to fixed-base anon mmap before concurrent async pins
int hd_store_promote_if_heap(hd_store_t* st);

// Epoch-based deferred blob release (keeps hd_dval_t blob refs alive across async work() -> JS finish())
typedef void (*hd_val_reclaim_fn)(hd_store_t* st, uint64_t lo, uint64_t hi);
uint64_t hd_store_val_pin(hd_store_t* st);
void hd_store_val_unpin_only(hd_store_t* st, uint64_t epoch);
int hd_store_val_has_retired(const hd_store_t* st);
int hd_store_val_defer(hd_store_t* st, uint64_t lo, uint64_t hi, hd_val_reclaim_fn reclaim_fn);
void hd_store_val_sweep(hd_store_t* st, int force_all);

#ifdef __cplusplus
}
#endif

#endif
