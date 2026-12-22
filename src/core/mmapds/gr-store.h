#ifndef GR_STORE_H
#define GR_STORE_H

#include "gr-sys.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct gr_store gr_store_t;

// Create a new per-instance store (path == NULL => in-memory, path != NULL => disk directory)
int gr_store_create(gr_kind_t kind, const gr_opts_t* opts, gr_store_t** out);

// Open an existing disk-backed per-instance store (verifies header & meta CRCs, fails closed if DIRTY)
int gr_store_open(gr_kind_t kind, const gr_opts_t* opts, gr_store_t** out);

// Close store cleanly (updates CRCs, clears DIRTY, non-blocking MS_ASYNC only; NEVER hard-syncs)
int gr_store_close(gr_store_t* st);

// Access meta header, partitioned part-table entries, and routing inline via offset-0 prefix (zero cross-TU call)
typedef struct {
    gr_meta_hdr_t* active_hdr;
    gr_part_entry_t* part_blk0;
    _Atomic(gr_part_entry_t**) part_blks;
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
} gr_store_prefix_t;

static inline gr_meta_hdr_t* gr_store_hdr(gr_store_t* st)
{
    return ((gr_store_prefix_t*)(void*)st)->active_hdr;
}
static inline const gr_meta_hdr_t* gr_store_hdr_const(const gr_store_t* st)
{
    return ((const gr_store_prefix_t*)(const void*)st)->active_hdr;
}
static inline void* gr_store_smeta(gr_store_t* st)
{
    return (void*)gr_store_hdr(st)->smeta;
}
static inline const void* gr_store_smeta_const(const gr_store_t* st)
{
    return (const void*)gr_store_hdr_const(st)->smeta;
}
static inline gr_part_entry_t* gr_store_part_entry(gr_store_t* st, uint32_t part_id)
{
    gr_store_prefix_t* p = (gr_store_prefix_t*)(void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    gr_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline const gr_part_entry_t* gr_store_part_entry_const(const gr_store_t* st, uint32_t part_id)
{
    const gr_store_prefix_t* p = (const gr_store_prefix_t*)(const void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    gr_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline uint32_t gr_store_part_count(const gr_store_t* st)
{
    return gr_store_hdr_const(st)->part_count;
}
static inline uint32_t gr_store_part_size(const gr_store_t* st)
{
    return ((const gr_store_prefix_t*)(const void*)st)->part_size;
}
static inline uint32_t gr_store_meta_part_size(const gr_store_t* st)
{
    return ((const gr_store_prefix_t*)(const void*)st)->meta_part_size;
}
static inline uint32_t gr_store_part_shift(const gr_store_t* st)
{
    return (uint32_t)((const gr_store_prefix_t*)(const void*)st)->part_shift;
}
static inline int gr_store_is_readonly(const gr_store_t* st)
{
    return (int)((const gr_store_prefix_t*)(const void*)st)->read_only;
}
static inline int gr_store_is_disk(const gr_store_t* st)
{
    return (int)((const gr_store_prefix_t*)(const void*)st)->is_disk;
}

// Routing index inside partitioned idx.mds (contiguous VA, demand-paged in metaPartitionSize chunks)
int gr_store_routing_resize(gr_store_t* st, size_t new_bytes);
static inline void* gr_store_routing_ptr(gr_store_t* st, size_t* out_bytes)
{
    gr_store_prefix_t* p = (gr_store_prefix_t*)(void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}
static inline const void* gr_store_routing_ptr_const(const gr_store_t* st, size_t* out_bytes)
{
    const gr_store_prefix_t* p = (const gr_store_prefix_t*)(const void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}

// Mark meta dirty (coarse fallback marks active routing/part blocks dirty; fine helpers narrow CRC/flush scope)
void gr_store_mark_meta_dirty(gr_store_t* st);
void gr_store_mark_part_meta_dirty(gr_store_t* st, uint32_t part_id);
void gr_store_mark_routing_dirty(gr_store_t* st, size_t off, size_t len);
void gr_part_set_used(gr_store_t* st, uint32_t part_id, uint32_t used_bytes);

// Initialize a standard 64-byte per-data-partition metadata header at offset 0 of a partition
static inline void gr_dpart_hdr_init(gr_dpart_hdr_t* hdr, uint32_t part_id, gr_kind_t kind, uint32_t used_bytes)
{
    memset(hdr, 0, sizeof(*hdr));
    hdr->magic = GR_DPART_MAGIC;
    hdr->part_id = part_id;
    hdr->ds_kind = (uint32_t)kind;
    hdr->flags = GR_PART_ACTIVE;
    hdr->used_bytes = used_bytes;
}

// Partition lifecycle (per-instance slab packing up to 16 MiB/slab, unlinks empty slabs)
int gr_part_alloc(gr_store_t* st, uint32_t flags, uint32_t* out_part_id);
int gr_part_free(gr_store_t* st, uint32_t part_id);

// Acquire/release mapped pointer to a partition (pins slab in Partition LRU Map Cache + per-partition RW-lock)
int gr_part_acquire_ro(gr_store_t* st, uint32_t part_id, const void** out_ptr);
void gr_part_release_ro(gr_store_t* st, uint32_t part_id);
int gr_part_acquire_rw(gr_store_t* st, uint32_t part_id, void** out_ptr);
void gr_part_release_rw(gr_store_t* st, uint32_t part_id, int modified);

// Stack-pinned RO partition cursor (0-frame fast-path hit, cold tail-call miss)
typedef struct {
    gr_store_t* st;
    const void* base;
    uint32_t pid;
} gr_part_rc_t;

int gr_part_rc_switch_cold(gr_part_rc_t* rc, uint32_t pid);

static inline void gr_part_rc_init(gr_part_rc_t* rc, gr_store_t* st)
{
    rc->st = st;
    rc->base = NULL;
    rc->pid = GR_INVALID_ID;
}

static inline int gr_part_rc_pin(gr_part_rc_t* rc, uint32_t pid)
{
    if (__builtin_expect(rc->pid == pid && rc->base != NULL, 1))
        return GR_OK;
    return gr_part_rc_switch_cold(rc, pid);
}

static inline void gr_part_rc_done(gr_part_rc_t* rc)
{
    if (rc->pid != GR_INVALID_ID) {
        gr_part_release_ro(rc->st, rc->pid);
        rc->pid = GR_INVALID_ID;
        rc->base = NULL;
    }
}

// Two-phase dup(fd) persist plan: JS thread preps CRCs & dups fds (~20us), worker syncs fds lock-free (0 HTTP 500s)
typedef struct {
    gr_store_t* st;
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
    gr_meta_hdr_t sb_hdr;
} gr_persist_plan_t;

void gr_persist_plan_init(gr_persist_plan_t* p);
void gr_persist_plan_free(gr_persist_plan_t* p);
int gr_store_persist_prep(gr_store_t* st, gr_persist_plan_t* p);
int gr_store_persist_sync_data(gr_persist_plan_t* p, int full);
int gr_store_persist_commit_meta(gr_persist_plan_t* p, int full, int* out_clean);
int gr_store_persist_sync_meta(gr_persist_plan_t* p, int full);
void gr_store_persist_finish_meta(gr_persist_plan_t* p, int sync_rc);

// Full CRC32C verification of meta.mds and all live partition data
int gr_store_verify(gr_store_t* st);

// Explicit cold eviction across mapped slabs (respects OS semantics)
void gr_store_evict_cold(gr_store_t* st);

// Repacks sparse slabs via uncached temp files and unlinks dead slabs
int gr_store_compact(gr_store_t* st);

// Live observability telemetry
void gr_store_stats(gr_store_t* st, gr_stats_t* out);

// Promote heap-backed slab 0 to fixed-base anon mmap before concurrent async pins
int gr_store_promote_if_heap(gr_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
