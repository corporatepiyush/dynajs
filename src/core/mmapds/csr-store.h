#ifndef CSR_STORE_H
#define CSR_STORE_H

#include "csr-sys.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct csr_store csr_store_t;

// Create a new per-instance store (path == NULL => in-memory, path != NULL => disk directory)
int csr_store_create(csr_kind_t kind, const csr_opts_t* opts, csr_store_t** out);

// Open an existing disk-backed per-instance store (verifies header & meta CRCs, fails closed if DIRTY)
int csr_store_open(csr_kind_t kind, const csr_opts_t* opts, csr_store_t** out);

// Close store cleanly (updates CRCs, clears DIRTY, non-blocking MS_ASYNC only; NEVER hard-syncs)
int csr_store_close(csr_store_t* st);

// Access meta header, partitioned part-table entries, and routing inline via offset-0 prefix (zero cross-TU call)
typedef struct {
    csr_meta_hdr_t* active_hdr;
    csr_part_entry_t* part_blk0;
    _Atomic(csr_part_entry_t**) part_blks;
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
} csr_store_prefix_t;

static inline csr_meta_hdr_t* csr_store_hdr(csr_store_t* st)
{
    return ((csr_store_prefix_t*)(void*)st)->active_hdr;
}
static inline const csr_meta_hdr_t* csr_store_hdr_const(const csr_store_t* st)
{
    return ((const csr_store_prefix_t*)(const void*)st)->active_hdr;
}
static inline void* csr_store_smeta(csr_store_t* st)
{
    return (void*)csr_store_hdr(st)->smeta;
}
static inline const void* csr_store_smeta_const(const csr_store_t* st)
{
    return (const void*)csr_store_hdr_const(st)->smeta;
}
static inline csr_part_entry_t* csr_store_part_entry(csr_store_t* st, uint32_t part_id)
{
    csr_store_prefix_t* p = (csr_store_prefix_t*)(void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    csr_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline const csr_part_entry_t* csr_store_part_entry_const(const csr_store_t* st, uint32_t part_id)
{
    const csr_store_prefix_t* p = (const csr_store_prefix_t*)(const void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    csr_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline uint32_t csr_store_part_count(const csr_store_t* st)
{
    return csr_store_hdr_const(st)->part_count;
}
static inline uint32_t csr_store_part_size(const csr_store_t* st)
{
    return ((const csr_store_prefix_t*)(const void*)st)->part_size;
}
static inline uint32_t csr_store_meta_part_size(const csr_store_t* st)
{
    return ((const csr_store_prefix_t*)(const void*)st)->meta_part_size;
}
static inline uint32_t csr_store_part_shift(const csr_store_t* st)
{
    return (uint32_t)((const csr_store_prefix_t*)(const void*)st)->part_shift;
}
static inline int csr_store_is_readonly(const csr_store_t* st)
{
    return (int)((const csr_store_prefix_t*)(const void*)st)->read_only;
}
static inline int csr_store_is_disk(const csr_store_t* st)
{
    return (int)((const csr_store_prefix_t*)(const void*)st)->is_disk;
}

// Routing index inside partitioned idx.mds (contiguous VA, demand-paged in metaPartitionSize chunks)
int csr_store_routing_resize(csr_store_t* st, size_t new_bytes);
static inline void* csr_store_routing_ptr(csr_store_t* st, size_t* out_bytes)
{
    csr_store_prefix_t* p = (csr_store_prefix_t*)(void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}
static inline const void* csr_store_routing_ptr_const(const csr_store_t* st, size_t* out_bytes)
{
    const csr_store_prefix_t* p = (const csr_store_prefix_t*)(const void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}

// Mark meta dirty (coarse fallback marks active routing/part blocks dirty; fine helpers narrow CRC/flush scope)
void csr_store_mark_meta_dirty(csr_store_t* st);
void csr_store_mark_part_meta_dirty(csr_store_t* st, uint32_t part_id);
void csr_store_mark_routing_dirty(csr_store_t* st, size_t off, size_t len);
void csr_part_set_used(csr_store_t* st, uint32_t part_id, uint32_t used_bytes);

// Initialize a standard 64-byte per-data-partition metadata header at offset 0 of a partition
static inline void csr_dpart_hdr_init(csr_dpart_hdr_t* hdr, uint32_t part_id, csr_kind_t kind, uint32_t used_bytes)
{
    memset(hdr, 0, sizeof(*hdr));
    hdr->magic = CSR_DPART_MAGIC;
    hdr->part_id = part_id;
    hdr->ds_kind = (uint32_t)kind;
    hdr->flags = CSR_PART_ACTIVE;
    hdr->used_bytes = used_bytes;
}

// Partition lifecycle (per-instance slab packing up to 16 MiB/slab, unlinks empty slabs)
int csr_part_alloc(csr_store_t* st, uint32_t flags, uint32_t* out_part_id);
int csr_part_free(csr_store_t* st, uint32_t part_id);
int csr_part_seal(csr_store_t* st, uint32_t part_id);

// Acquire/release mapped pointer to a partition (pins slab in Partition LRU Map Cache + per-partition RW-lock)
int csr_part_acquire_ro(csr_store_t* st, uint32_t part_id, const void** out_ptr);
void csr_part_release_ro(csr_store_t* st, uint32_t part_id);
int csr_part_acquire_rw(csr_store_t* st, uint32_t part_id, void** out_ptr);
void csr_part_release_rw(csr_store_t* st, uint32_t part_id, int modified);

// Stack-pinned RO partition cursor (0-frame fast-path hit, cold tail-call miss)
typedef struct {
    csr_store_t* st;
    const void* base;
    uint32_t pid;
} csr_part_rc_t;

int csr_part_rc_switch_cold(csr_part_rc_t* rc, uint32_t pid);

static inline void csr_part_rc_init(csr_part_rc_t* rc, csr_store_t* st)
{
    rc->st = st;
    rc->base = NULL;
    rc->pid = CSR_INVALID_ID;
}

static inline int csr_part_rc_pin(csr_part_rc_t* rc, uint32_t pid)
{
    if (__builtin_expect(rc->pid == pid && rc->base != NULL, 1))
        return CSR_OK;
    return csr_part_rc_switch_cold(rc, pid);
}

static inline void csr_part_rc_done(csr_part_rc_t* rc)
{
    if (rc->pid != CSR_INVALID_ID) {
        csr_part_release_ro(rc->st, rc->pid);
        rc->pid = CSR_INVALID_ID;
        rc->base = NULL;
    }
}

// Two-phase dup(fd) persist plan: JS thread preps CRCs & dups fds (~20us), worker syncs fds lock-free (0 HTTP 500s)
typedef struct {
    csr_store_t* st;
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
    csr_meta_hdr_t sb_hdr;
} csr_persist_plan_t;

void csr_persist_plan_init(csr_persist_plan_t* p);
void csr_persist_plan_free(csr_persist_plan_t* p);
int csr_store_persist_prep(csr_store_t* st, csr_persist_plan_t* p);
int csr_store_persist_sync_data(csr_persist_plan_t* p, int full);
int csr_store_persist_commit_meta(csr_persist_plan_t* p, int full, int* out_clean);
int csr_store_persist_sync_meta(csr_persist_plan_t* p, int full);
void csr_store_persist_finish_meta(csr_persist_plan_t* p, int sync_rc);

// Full CRC32C verification of meta.mds and all live partition data
int csr_store_verify(csr_store_t* st);

// Explicit cold eviction across mapped slabs (respects OS semantics)
void csr_store_evict_cold(csr_store_t* st);

// Live observability telemetry
void csr_store_stats(csr_store_t* st, csr_stats_t* out);

// Promote heap-backed slab 0 to fixed-base anon mmap before concurrent async pins
int csr_store_promote_if_heap(csr_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
