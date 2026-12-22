#ifndef FLT_STORE_H
#define FLT_STORE_H

#include "flt-sys.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct flt_store flt_store_t;

// Create a new per-instance store (path == NULL => in-memory, path != NULL => disk directory)
int flt_store_create(flt_kind_t kind, const flt_opts_t* opts, flt_store_t** out);

// Open an existing disk-backed per-instance store (verifies header & meta CRCs, fails closed if DIRTY)
int flt_store_open(flt_kind_t kind, const flt_opts_t* opts, flt_store_t** out);

// Close store cleanly (updates CRCs, clears DIRTY, non-blocking MS_ASYNC only; NEVER hard-syncs)
int flt_store_close(flt_store_t* st);

// Access meta header, partitioned part-table entries, and routing inline via offset-0 prefix (zero cross-TU call)
typedef struct {
    flt_meta_hdr_t* active_hdr;
    flt_part_entry_t* part_blk0;
    _Atomic(flt_part_entry_t**) part_blks;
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
} flt_store_prefix_t;

static inline flt_meta_hdr_t* flt_store_hdr(flt_store_t* st)
{
    return ((flt_store_prefix_t*)(void*)st)->active_hdr;
}
static inline const flt_meta_hdr_t* flt_store_hdr_const(const flt_store_t* st)
{
    return ((const flt_store_prefix_t*)(const void*)st)->active_hdr;
}
static inline void* flt_store_smeta(flt_store_t* st)
{
    return (void*)flt_store_hdr(st)->smeta;
}
static inline const void* flt_store_smeta_const(const flt_store_t* st)
{
    return (const void*)flt_store_hdr_const(st)->smeta;
}
static inline flt_part_entry_t* flt_store_part_entry(flt_store_t* st, uint32_t part_id)
{
    flt_store_prefix_t* p = (flt_store_prefix_t*)(void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    flt_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline const flt_part_entry_t* flt_store_part_entry_const(const flt_store_t* st, uint32_t part_id)
{
    const flt_store_prefix_t* p = (const flt_store_prefix_t*)(const void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    flt_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline uint32_t flt_store_part_count(const flt_store_t* st)
{
    return flt_store_hdr_const(st)->part_count;
}
static inline uint32_t flt_store_part_size(const flt_store_t* st)
{
    return ((const flt_store_prefix_t*)(const void*)st)->part_size;
}
static inline uint32_t flt_store_meta_part_size(const flt_store_t* st)
{
    return ((const flt_store_prefix_t*)(const void*)st)->meta_part_size;
}
static inline uint32_t flt_store_part_shift(const flt_store_t* st)
{
    return (uint32_t)((const flt_store_prefix_t*)(const void*)st)->part_shift;
}
static inline int flt_store_is_readonly(const flt_store_t* st)
{
    return (int)((const flt_store_prefix_t*)(const void*)st)->read_only;
}
static inline int flt_store_is_disk(const flt_store_t* st)
{
    return (int)((const flt_store_prefix_t*)(const void*)st)->is_disk;
}

// Routing index inside partitioned idx.mds (contiguous VA, demand-paged in metaPartitionSize chunks)
int flt_store_routing_resize(flt_store_t* st, size_t new_bytes);
static inline void* flt_store_routing_ptr(flt_store_t* st, size_t* out_bytes)
{
    flt_store_prefix_t* p = (flt_store_prefix_t*)(void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}
static inline const void* flt_store_routing_ptr_const(const flt_store_t* st, size_t* out_bytes)
{
    const flt_store_prefix_t* p = (const flt_store_prefix_t*)(const void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}

// Mark meta dirty (coarse fallback marks active routing/part blocks dirty; fine helpers narrow CRC/flush scope)
void flt_store_mark_meta_dirty(flt_store_t* st);
void flt_store_mark_part_meta_dirty(flt_store_t* st, uint32_t part_id);
void flt_store_mark_routing_dirty(flt_store_t* st, size_t off, size_t len);
void flt_part_set_used(flt_store_t* st, uint32_t part_id, uint32_t used_bytes);

// Initialize a standard 64-byte per-data-partition metadata header at offset 0 of a partition
static inline void flt_dpart_hdr_init(flt_dpart_hdr_t* hdr, uint32_t part_id, flt_kind_t kind, uint32_t used_bytes)
{
    memset(hdr, 0, sizeof(*hdr));
    hdr->magic = FLT_DPART_MAGIC;
    hdr->part_id = part_id;
    hdr->ds_kind = (uint32_t)kind;
    hdr->flags = FLT_PART_ACTIVE;
    hdr->used_bytes = used_bytes;
}

// Partition lifecycle (per-instance slab packing up to 16 MiB/slab, unlinks empty slabs)
int flt_part_alloc(flt_store_t* st, uint32_t flags, uint32_t* out_part_id);

// Acquire/release mapped pointer to a partition (pins slab in Partition LRU Map Cache + per-partition RW-lock)
int flt_part_acquire_ro(flt_store_t* st, uint32_t part_id, const void** out_ptr);
void flt_part_release_ro(flt_store_t* st, uint32_t part_id);
int flt_part_acquire_rw(flt_store_t* st, uint32_t part_id, void** out_ptr);
void flt_part_release_rw(flt_store_t* st, uint32_t part_id, int modified);

// Stack-pinned RO partition cursor (0-frame fast-path hit, cold tail-call miss)
typedef struct {
    flt_store_t* st;
    const void* base;
    uint32_t pid;
} flt_part_rc_t;

int flt_part_rc_switch_cold(flt_part_rc_t* rc, uint32_t pid);

static inline void flt_part_rc_init(flt_part_rc_t* rc, flt_store_t* st)
{
    rc->st = st;
    rc->base = NULL;
    rc->pid = FLT_INVALID_ID;
}

static inline int flt_part_rc_pin(flt_part_rc_t* rc, uint32_t pid)
{
    if (__builtin_expect(rc->pid == pid && rc->base != NULL, 1))
        return FLT_OK;
    return flt_part_rc_switch_cold(rc, pid);
}

static inline void flt_part_rc_done(flt_part_rc_t* rc)
{
    if (rc->pid != FLT_INVALID_ID) {
        flt_part_release_ro(rc->st, rc->pid);
        rc->pid = FLT_INVALID_ID;
        rc->base = NULL;
    }
}

// Two-phase dup(fd) persist plan: JS thread preps CRCs & dups fds (~20us), worker syncs fds lock-free (0 HTTP 500s)
typedef struct {
    flt_store_t* st;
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
    flt_meta_hdr_t sb_hdr;
} flt_persist_plan_t;

void flt_persist_plan_init(flt_persist_plan_t* p);
void flt_persist_plan_free(flt_persist_plan_t* p);
int flt_store_persist_prep(flt_store_t* st, flt_persist_plan_t* p);
int flt_store_persist_sync_data(flt_persist_plan_t* p, int full);
int flt_store_persist_commit_meta(flt_persist_plan_t* p, int full, int* out_clean);
int flt_store_persist_sync_meta(flt_persist_plan_t* p, int full);
void flt_store_persist_finish_meta(flt_persist_plan_t* p, int sync_rc);

// Full CRC32C verification of meta.mds and all live partition data
int flt_store_verify(flt_store_t* st);

// Explicit cold eviction across mapped slabs (respects OS semantics)
void flt_store_evict_cold(flt_store_t* st);

// Live observability telemetry
void flt_store_stats(flt_store_t* st, flt_stats_t* out);

// Promote heap-backed slab 0 to fixed-base anon mmap before concurrent async pins
int flt_store_promote_if_heap(flt_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
