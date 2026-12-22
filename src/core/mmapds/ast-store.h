#ifndef AST_STORE_H
#define AST_STORE_H

#include "ast-sys.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ast_store ast_store_t;

// Create a new per-instance store (path == NULL => in-memory, path != NULL => disk directory)
int ast_store_create(ast_kind_t kind, const ast_opts_t* opts, ast_store_t** out);

// Open an existing disk-backed per-instance store (verifies header & meta CRCs, fails closed if DIRTY)
int ast_store_open(ast_kind_t kind, const ast_opts_t* opts, ast_store_t** out);

// Close store cleanly (updates CRCs, clears DIRTY, non-blocking MS_ASYNC only; NEVER hard-syncs)
int ast_store_close(ast_store_t* st);

// Access meta header, partitioned part-table entries, and routing inline via offset-0 prefix (zero cross-TU call)
typedef struct {
    ast_meta_hdr_t* active_hdr;
    ast_part_entry_t* part_blk0;
    _Atomic(ast_part_entry_t**) part_blks;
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
} ast_store_prefix_t;

static inline ast_meta_hdr_t* ast_store_hdr(ast_store_t* st)
{
    return ((ast_store_prefix_t*)(void*)st)->active_hdr;
}
static inline const ast_meta_hdr_t* ast_store_hdr_const(const ast_store_t* st)
{
    return ((const ast_store_prefix_t*)(const void*)st)->active_hdr;
}
static inline void* ast_store_smeta(ast_store_t* st)
{
    return (void*)ast_store_hdr(st)->smeta;
}
static inline const void* ast_store_smeta_const(const ast_store_t* st)
{
    return (const void*)ast_store_hdr_const(st)->smeta;
}
static inline ast_part_entry_t* ast_store_part_entry(ast_store_t* st, uint32_t part_id)
{
    ast_store_prefix_t* p = (ast_store_prefix_t*)(void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    ast_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline const ast_part_entry_t* ast_store_part_entry_const(const ast_store_t* st, uint32_t part_id)
{
    const ast_store_prefix_t* p = (const ast_store_prefix_t*)(const void*)st;
    if (__builtin_expect(part_id >= p->active_hdr->part_count, 0))
        return NULL;
    if (__builtin_expect(part_id <= p->part_blk_mask, 1))
        return &p->part_blk0[part_id];
    ast_part_entry_t** blks = atomic_load_explicit(&p->part_blks, memory_order_acquire);
    return &blks[part_id >> p->part_blk_shift][part_id & p->part_blk_mask];
}
static inline uint32_t ast_store_part_count(const ast_store_t* st)
{
    return ast_store_hdr_const(st)->part_count;
}
static inline uint32_t ast_store_part_size(const ast_store_t* st)
{
    return ((const ast_store_prefix_t*)(const void*)st)->part_size;
}
static inline uint32_t ast_store_meta_part_size(const ast_store_t* st)
{
    return ((const ast_store_prefix_t*)(const void*)st)->meta_part_size;
}
static inline uint32_t ast_store_part_shift(const ast_store_t* st)
{
    return (uint32_t)((const ast_store_prefix_t*)(const void*)st)->part_shift;
}
static inline int ast_store_is_readonly(const ast_store_t* st)
{
    return (int)((const ast_store_prefix_t*)(const void*)st)->read_only;
}
static inline int ast_store_is_disk(const ast_store_t* st)
{
    return (int)((const ast_store_prefix_t*)(const void*)st)->is_disk;
}

// Routing index inside partitioned idx.mds (contiguous VA, demand-paged in metaPartitionSize chunks)
int ast_store_routing_resize(ast_store_t* st, size_t new_bytes);
static inline void* ast_store_routing_ptr(ast_store_t* st, size_t* out_bytes)
{
    ast_store_prefix_t* p = (ast_store_prefix_t*)(void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}
static inline const void* ast_store_routing_ptr_const(const ast_store_t* st, size_t* out_bytes)
{
    const ast_store_prefix_t* p = (const ast_store_prefix_t*)(const void*)st;
    if (out_bytes)
        *out_bytes = (size_t)p->active_hdr->routing_bytes;
    return p->idx_base;
}

// Mark meta dirty (coarse fallback marks active routing/part blocks dirty; fine helpers narrow CRC/flush scope)
void ast_store_mark_meta_dirty(ast_store_t* st);
void ast_store_mark_part_meta_dirty(ast_store_t* st, uint32_t part_id);
void ast_store_mark_routing_dirty(ast_store_t* st, size_t off, size_t len);
void ast_part_set_used(ast_store_t* st, uint32_t part_id, uint32_t used_bytes);

// Initialize a standard 64-byte per-data-partition metadata header at offset 0 of a partition
static inline void ast_dpart_hdr_init(ast_dpart_hdr_t* hdr, uint32_t part_id, ast_kind_t kind, uint32_t used_bytes)
{
    memset(hdr, 0, sizeof(*hdr));
    hdr->magic = AST_DPART_MAGIC;
    hdr->part_id = part_id;
    hdr->ds_kind = (uint32_t)kind;
    hdr->flags = AST_PART_ACTIVE;
    hdr->used_bytes = used_bytes;
}

// Partition lifecycle (per-instance slab packing up to 16 MiB/slab, unlinks empty slabs)
int ast_part_alloc(ast_store_t* st, uint32_t flags, uint32_t* out_part_id);
int ast_part_free(ast_store_t* st, uint32_t part_id);
int ast_part_seal(ast_store_t* st, uint32_t part_id);

// Acquire/release mapped pointer to a partition (pins slab in Partition LRU Map Cache + per-partition RW-lock)
int ast_part_acquire_ro(ast_store_t* st, uint32_t part_id, const void** out_ptr);
void ast_part_release_ro(ast_store_t* st, uint32_t part_id);
int ast_part_acquire_rw(ast_store_t* st, uint32_t part_id, void** out_ptr);
void ast_part_release_rw(ast_store_t* st, uint32_t part_id, int modified);

// Two-phase dup(fd) persist plan: JS thread preps CRCs & dups fds (~20us), worker syncs fds lock-free (0 HTTP 500s)
typedef struct {
    ast_store_t* st;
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
    ast_meta_hdr_t sb_hdr;
} ast_persist_plan_t;

void ast_persist_plan_init(ast_persist_plan_t* p);
void ast_persist_plan_free(ast_persist_plan_t* p);
int ast_store_persist_prep(ast_store_t* st, ast_persist_plan_t* p);
int ast_store_persist_sync_data(ast_persist_plan_t* p, int full);
int ast_store_persist_commit_meta(ast_persist_plan_t* p, int full, int* out_clean);
int ast_store_persist_sync_meta(ast_persist_plan_t* p, int full);
void ast_store_persist_finish_meta(ast_persist_plan_t* p, int sync_rc);

// Full CRC32C verification of meta.mds and all live partition data
int ast_store_verify(ast_store_t* st);

// Explicit cold eviction across mapped slabs (respects OS semantics)
void ast_store_evict_cold(ast_store_t* st);

// Repacks sparse slabs via uncached temp files and unlinks dead slabs
int ast_store_compact(ast_store_t* st);

// Live observability telemetry
void ast_store_stats(ast_store_t* st, ast_stats_t* out);

// Promote heap-backed slab 0 to fixed-base anon mmap before concurrent async pins
int ast_store_promote_if_heap(ast_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
