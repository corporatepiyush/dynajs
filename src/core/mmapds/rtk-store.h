#ifndef RTK_STORE_H
#define RTK_STORE_H

#include "rtk-sys.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct rtk_store rtk_store_t;

// Create a new per-instance store (path == NULL => in-memory, path != NULL => disk directory)
int rtk_store_create(rtk_kind_t kind, const rtk_opts_t* opts, rtk_store_t** out);

// Open an existing disk-backed per-instance store (verifies header & meta CRCs, fails closed if DIRTY)
int rtk_store_open(rtk_kind_t kind, const rtk_opts_t* opts, rtk_store_t** out);

// Close store cleanly (updates CRCs, clears DIRTY, non-blocking MS_ASYNC only; NEVER hard-syncs)
int rtk_store_close(rtk_store_t* st);

// Access meta header, partitioned part-table entries, and routing inline via offset-0 prefix (zero cross-TU call)
typedef struct {
    rtk_meta_hdr_t* active_hdr;
    rtk_part_entry_t* part_blk0;
    _Atomic(rtk_part_entry_t**) part_blks;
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
} rtk_store_prefix_t;

static inline rtk_meta_hdr_t* rtk_store_hdr(rtk_store_t* st)
{
    return ((rtk_store_prefix_t*)(void*)st)->active_hdr;
}
static inline const rtk_meta_hdr_t* rtk_store_hdr_const(const rtk_store_t* st)
{
    return ((const rtk_store_prefix_t*)(const void*)st)->active_hdr;
}
static inline void* rtk_store_smeta(rtk_store_t* st)
{
    return (void*)rtk_store_hdr(st)->smeta;
}
static inline const void* rtk_store_smeta_const(const rtk_store_t* st)
{
    return (const void*)rtk_store_hdr_const(st)->smeta;
}
static inline rtk_part_entry_t* rtk_store_part_entry(rtk_store_t* st, uint32_t part_id)
{
    rtk_store_prefix_t* p = (rtk_store_prefix_t*)(void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    rtk_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline const rtk_part_entry_t* rtk_store_part_entry_const(const rtk_store_t* st, uint32_t part_id)
{
    const rtk_store_prefix_t* p = (const rtk_store_prefix_t*)(const void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    rtk_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline uint32_t rtk_store_part_count(const rtk_store_t* st)
{
    return rtk_store_hdr_const(st)->part_count;
}
static inline uint32_t rtk_store_part_size(const rtk_store_t* st)
{
    return ((const rtk_store_prefix_t*)(const void*)st)->part_size;
}
static inline uint32_t rtk_store_meta_part_size(const rtk_store_t* st)
{
    return ((const rtk_store_prefix_t*)(const void*)st)->meta_part_size;
}
static inline uint32_t rtk_store_part_shift(const rtk_store_t* st)
{
    return (uint32_t)((const rtk_store_prefix_t*)(const void*)st)->part_shift;
}
static inline int rtk_store_is_readonly(const rtk_store_t* st)
{
    return (int)((const rtk_store_prefix_t*)(const void*)st)->read_only;
}
static inline int rtk_store_is_disk(const rtk_store_t* st)
{
    return (int)((const rtk_store_prefix_t*)(const void*)st)->is_disk;
}

// Routing index inside partitioned idx.mds (contiguous VA, demand-paged in metaPartitionSize chunks)
int rtk_store_routing_resize(rtk_store_t* st, size_t new_bytes);
static inline void* rtk_store_routing_ptr(rtk_store_t* st, size_t* out_bytes)
{
    rtk_store_prefix_t* p = (rtk_store_prefix_t*)(void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}
static inline const void* rtk_store_routing_ptr_const(const rtk_store_t* st, size_t* out_bytes)
{
    const rtk_store_prefix_t* p = (const rtk_store_prefix_t*)(const void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}

// Mark meta dirty (coarse fallback marks active routing/part blocks dirty; fine helpers narrow CRC/flush scope)
void rtk_store_mark_meta_dirty(rtk_store_t* st);
void rtk_store_mark_part_meta_dirty(rtk_store_t* st, uint32_t part_id);
void rtk_store_mark_routing_dirty(rtk_store_t* st, size_t off, size_t len);
void rtk_part_set_used(rtk_store_t* st, uint32_t part_id, uint32_t used_bytes);

// Initialize a standard 64-byte per-data-partition metadata header at offset 0 of a partition
static inline void rtk_dpart_hdr_init(rtk_dpart_hdr_t* hdr, uint32_t part_id, rtk_kind_t kind, uint32_t used_bytes)
{
    memset(hdr, 0, sizeof(*hdr));
    hdr->magic = RTK_DPART_MAGIC;
    hdr->part_id = part_id;
    hdr->ds_kind = (uint32_t)kind;
    hdr->flags = RTK_PART_ACTIVE;
    hdr->used_bytes = used_bytes;
}

// Partition lifecycle (per-instance slab packing up to 16 MiB/slab, unlinks empty slabs)
int rtk_part_alloc(rtk_store_t* st, uint32_t flags, uint32_t* out_part_id);
int rtk_part_free(rtk_store_t* st, uint32_t part_id);

// Acquire/release mapped pointer to a partition (pins slab in Partition LRU Map Cache + per-partition RW-lock)
int rtk_part_acquire_ro(rtk_store_t* st, uint32_t part_id, const void** out_ptr);
void rtk_part_release_ro(rtk_store_t* st, uint32_t part_id);
int rtk_part_acquire_rw(rtk_store_t* st, uint32_t part_id, void** out_ptr);
void rtk_part_release_rw(rtk_store_t* st, uint32_t part_id, int modified);

// Stack-pinned RO partition cursor (0-frame fast-path hit, cold tail-call miss)
typedef struct {
    rtk_store_t* st;
    const void* base;
    uint32_t pid;
} rtk_part_rc_t;

int rtk_part_rc_switch_cold(rtk_part_rc_t* rc, uint32_t pid);

static inline void rtk_part_rc_init(rtk_part_rc_t* rc, rtk_store_t* st)
{
    rc->st = st;
    rc->base = NULL;
    rc->pid = RTK_INVALID_ID;
}

static inline int rtk_part_rc_pin(rtk_part_rc_t* rc, uint32_t pid)
{
    if (__builtin_expect(rc->pid == pid && rc->base != NULL, 1))
        return RTK_OK;
    return rtk_part_rc_switch_cold(rc, pid);
}

static inline void rtk_part_rc_done(rtk_part_rc_t* rc)
{
    if (rc->pid != RTK_INVALID_ID) {
        rtk_part_release_ro(rc->st, rc->pid);
        rc->pid = RTK_INVALID_ID;
        rc->base = NULL;
    }
}

// Two-phase dup(fd) persist plan: JS thread preps CRCs & dups fds (~20us), worker syncs fds lock-free (0 HTTP 500s)
typedef struct {
    rtk_store_t* st;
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
    rtk_meta_hdr_t sb_hdr;
} rtk_persist_plan_t;

void rtk_persist_plan_init(rtk_persist_plan_t* p);
void rtk_persist_plan_free(rtk_persist_plan_t* p);
int rtk_store_persist_prep(rtk_store_t* st, rtk_persist_plan_t* p);
int rtk_store_persist_sync_data(rtk_persist_plan_t* p, int full);
int rtk_store_persist_commit_meta(rtk_persist_plan_t* p, int full, int* out_clean);
int rtk_store_persist_sync_meta(rtk_persist_plan_t* p, int full);
void rtk_store_persist_finish_meta(rtk_persist_plan_t* p, int sync_rc);

// Full CRC32C verification of meta.mds and all live partition data
int rtk_store_verify(rtk_store_t* st);

// Explicit cold eviction across mapped slabs (respects OS semantics)
void rtk_store_evict_cold(rtk_store_t* st);

// Repacks sparse slabs via uncached temp files and unlinks dead slabs
int rtk_store_compact(rtk_store_t* st);

// Live observability telemetry
void rtk_store_stats(rtk_store_t* st, rtk_stats_t* out);

// Promote heap-backed slab 0 to fixed-base anon mmap before concurrent async pins
int rtk_store_promote_if_heap(rtk_store_t* st);

// Epoch-based deferred blob release (keeps rtk_dval_t blob refs alive across async work() -> JS finish())
typedef void (*rtk_val_reclaim_fn)(rtk_store_t* st, uint64_t lo, uint64_t hi);
uint64_t rtk_store_val_pin(rtk_store_t* st);
void rtk_store_val_unpin_only(rtk_store_t* st, uint64_t epoch);
int rtk_store_val_has_retired(const rtk_store_t* st);
int rtk_store_val_defer(rtk_store_t* st, uint64_t lo, uint64_t hi, rtk_val_reclaim_fn reclaim_fn);
void rtk_store_val_sweep(rtk_store_t* st, int force_all);

#ifdef __cplusplus
}
#endif

#endif
