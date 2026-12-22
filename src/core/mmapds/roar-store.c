#include "roar-store.h"
#include "roar-sys.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__SANITIZE_ADDRESS__)
#define ROAR_ASAN_BUILD 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define ROAR_ASAN_BUILD 1
#endif
#endif

#if UINTPTR_MAX == UINT64_MAX && !defined(ROAR_ASAN_BUILD)
#define ROAR_META_RESERVE_BYTES (512u * 1024u * 1024u)
#define ROAR_IDX_RESERVE_BYTES (512u * 1024u * 1024u)
#elif UINTPTR_MAX == UINT64_MAX
#define ROAR_META_RESERVE_BYTES (256u * 1024u * 1024u)
#define ROAR_IDX_RESERVE_BYTES (256u * 1024u * 1024u)
#else
#define ROAR_META_RESERVE_BYTES (64u * 1024u * 1024u)
#define ROAR_IDX_RESERVE_BYTES (64u * 1024u * 1024u)
#endif

#define ROAR_BG_DIRTY_WATERMARK (32u * 1024u * 1024u)
#define ROAR_PIN_SHARDS 8u
#define ROAR_SLAB_DIRTY_WORDS 16u
#define ROAR_PCLK_RESIDENT 1u
#define ROAR_PCLK_REF 2u
#define ROAR_SLAB_CHUNK_SHIFT 4u
#define ROAR_SLAB_CHUNK_SIZE (1u << ROAR_SLAB_CHUNK_SHIFT)
#define ROAR_SLAB_CHUNK_MASK (ROAR_SLAB_CHUNK_SIZE - 1u)
#define ROAR_PART_RT_CHUNK_SHIFT 8u
#define ROAR_PART_RT_CHUNK_SIZE (1u << ROAR_PART_RT_CHUNK_SHIFT)
#define ROAR_PART_RT_CHUNK_MASK (ROAR_PART_RT_CHUNK_SIZE - 1u)

#if defined(__APPLE__) && defined(__aarch64__)
#define ROAR_PIN_PAD 124u
#else
#define ROAR_PIN_PAD 60u
#endif

typedef struct {
    _Alignas(64) _Atomic uint32_t count;
    uint8_t pad[ROAR_PIN_PAD];
} roar_pin_shard_t;

_Static_assert(sizeof(roar_pin_shard_t) == 64u || sizeof(roar_pin_shard_t) == 128u, "roar_pin_shard_t cache-line size");

typedef struct {
    _Atomic(uint8_t*) base_atomic;
    uint8_t* base;
    size_t reserved_bytes;
    size_t mapped_bytes;
    uint64_t lru_tick;
    uint64_t dirty_slots[ROAR_SLAB_DIRTY_WORDS];
    uint32_t* slot_part_id;
    uint32_t slot_part_cap;
    _Atomic uint32_t ro_map;
    int fd;
    uint8_t is_heap;
    uint8_t is_mapped;
    uint8_t read_only_map;
    uint8_t unlinked;
    _Alignas(64) roar_pin_shard_t pins[ROAR_PIN_SHARDS];
} roar_slab_rt_t;

_Static_assert(sizeof(roar_slab_rt_t) % 64u == 0u, "roar_slab_rt_t must be 64B aligned");

static void* roar_alloc_aligned64(size_t sz)
{
    size_t asz = (sz + 63u) & ~(size_t)63u;
    if (asz == 0u)
        asz = 64u;
    void* p = aligned_alloc(64u, asz);
    if (!p)
        return NULL;
    memset(p, 0, asz);
    return p;
}

static inline uint32_t roar_pin_shard_idx(void)
{
    uint64_t tid;
#if defined(__APPLE__) && defined(__aarch64__)
    __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(tid));
    return (uint32_t)((((uint32_t)(tid >> 12)) * 2654435761u) >> 29);
#elif defined(__linux__) && defined(__aarch64__)
    __asm__ volatile("mrs %0, tpidr_el0" : "=r"(tid));
    return (uint32_t)((((uint32_t)(tid >> 8)) * 2654435761u) >> 29);
#elif defined(__linux__) && defined(__x86_64__)
    __asm__ volatile("movq %%fs:0, %0" : "=r"(tid));
    return (uint32_t)((((uint32_t)(tid >> 8)) * 2654435761u) >> 29);
#elif defined(__APPLE__) && defined(__x86_64__)
    __asm__ volatile("movq %%gs:0, %0" : "=r"(tid));
    return (uint32_t)((((uint32_t)(tid >> 8)) * 2654435761u) >> 29);
#else
    tid = (uint64_t)(uintptr_t)pthread_self();
    return (uint32_t)((((uint32_t)(tid >> 8)) * 2654435761u) >> 29);
#endif
}

static inline uint32_t roar_slab_pin_sum(const roar_slab_rt_t* rt)
{
    uint32_t sum = 0u;
    for (uint32_t i = 0; i < ROAR_PIN_SHARDS; i++)
        sum += atomic_load_explicit(&rt->pins[i].count, memory_order_acquire);
    return sum;
}

static inline void roar_slab_rt_init_atomics(roar_slab_rt_t* rt)
{
    atomic_init(&rt->base_atomic, NULL);
    atomic_init(&rt->ro_map, 0u);
    for (uint32_t i = 0; i < ROAR_PIN_SHARDS; i++)
        atomic_init(&rt->pins[i].count, 0u);
}

struct roar_store {
    // Prefix MUST match roar_store_prefix_t at offset 0 for zero-call inline accessors in mds-store.h
    roar_meta_hdr_t* active_hdr;
    roar_part_entry_t* part_blk0;
    _Atomic(roar_part_entry_t**) part_blks;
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

    // Partitioned meta.mds & idx.mds state
    uint8_t* meta_base;
    int meta_fd;
    int idx_fd;
    size_t meta_reserved;
    size_t meta_committed;
    size_t idx_reserved;
    size_t idx_committed;
    uint32_t slab_blk_shift;
    uint32_t slab_blk_mask;
    uint32_t slab_blks_cnt;
    uint32_t slab_blks_cap;
    roar_slab_info_t* slab_blk0;
    _Atomic(roar_slab_info_t**) slab_blks;
    uint32_t* slab_blk_dir;
    uint8_t* slab_blk_dirty;
    uint32_t part_blks_cnt;
    uint32_t part_blks_cap;
    uint32_t* part_blk_dir;
    uint8_t* part_blk_dirty;
    uint32_t idx_blks_cap;
    uint32_t* idx_blk_dir;
    uint8_t* idx_blk_dirty;
    uint32_t dir_blks_cnt;
    uint32_t dir_blks_cap;
    uint32_t* dir_blk_phys;
    uint8_t active_slot;
    uint8_t part_dirty_all;
    uint8_t idx_dirty_all;
    uint8_t preload;
    uint8_t pad1[4];

    // Retired wait-free pointer arrays freed on close()
    void** retired_ptrs;
    uint32_t nretired;
    uint32_t cap_retired;

    // 2-level fixed-size runtime slab, lock, and CLOCK tables (elements never relocate across concurrent growth)
    roar_slab_rt_t* slabs_c0;
    _Atomic(roar_slab_rt_t**) slab_chunks;
    uint32_t slab_chunks_cnt;
    uint32_t slab_chunks_cap;
    roar_rwlock_t* part_locks_c0;
    _Atomic(roar_rwlock_t**) part_lock_chunks;
    _Atomic uint8_t* part_clock_c0;
    _Atomic(_Atomic uint8_t**) part_clock_chunks;
    uint32_t part_rt_chunks_cnt;
    uint32_t part_rt_chunks_cap;
    _Atomic uint32_t slabs_rt_cap;
    _Atomic uint32_t part_locks_cap;
    uint32_t slots_per_slab;
    uint32_t mapped_slab_count;
    uint32_t clock_hand;
    roar_kind_t kind;
    roar_rwlock_t store_lock;
    char* dir_path;
    uint64_t max_resident_bytes;
    uint64_t lru_clock;
    uint64_t mapped_bytes_total;
    uint64_t dirty_bytes_est;
    uint64_t bg_hints;
    uint64_t persist_count;
    pthread_mutex_t cache_mu;
    _Alignas(64) _Atomic uint64_t resident_bytes_est;
    _Alignas(64) _Atomic uint64_t write_gen;
    _Alignas(64) roar_meta_hdr_t live_hdr;
};

_Static_assert(offsetof(struct roar_store, active_hdr) == offsetof(roar_store_prefix_t, active_hdr), "prefix active_hdr");
_Static_assert(offsetof(struct roar_store, part_blk0) == offsetof(roar_store_prefix_t, part_blk0), "prefix part_blk0");
_Static_assert(offsetof(struct roar_store, part_blks) == offsetof(roar_store_prefix_t, part_blks), "prefix part_blks");
_Static_assert(offsetof(struct roar_store, idx_base) == offsetof(roar_store_prefix_t, idx_base), "prefix idx_base");
_Static_assert(offsetof(struct roar_store, part_size) == offsetof(roar_store_prefix_t, part_size), "prefix part_size");
_Static_assert(
    offsetof(struct roar_store, meta_part_size) == offsetof(roar_store_prefix_t, meta_part_size), "prefix meta_part");
_Static_assert(
    offsetof(struct roar_store, part_blk_mask) == offsetof(roar_store_prefix_t, part_blk_mask), "prefix part_blk_mask");
_Static_assert(offsetof(struct roar_store, part_shift) == offsetof(roar_store_prefix_t, part_shift), "prefix part_shift");
_Static_assert(
    offsetof(struct roar_store, part_blk_shift) == offsetof(roar_store_prefix_t, part_blk_shift), "prefix pblk_shift");
_Static_assert(offsetof(struct roar_store, is_disk) == offsetof(roar_store_prefix_t, is_disk), "prefix is_disk");
_Static_assert(offsetof(struct roar_store, read_only) == offsetof(roar_store_prefix_t, read_only), "prefix read_only");
_Static_assert(offsetof(struct roar_store, closed) == offsetof(roar_store_prefix_t, closed), "prefix closed");

static inline size_t roar_align4k(size_t n)
{
    return (n + (ROAR_PAGE_SIZE - 1u)) & ~(size_t)(ROAR_PAGE_SIZE - 1u);
}

static inline uint32_t roar_mblk_pack(uint32_t kind, uint32_t seq)
{
    return (kind << ROAR_MBLK_KIND_SHIFT) | (seq & ROAR_MBLK_SEQ_MASK);
}

static inline uint32_t roar_mblk_kind(uint32_t ks)
{
    return ks >> ROAR_MBLK_KIND_SHIFT;
}

static inline uint32_t roar_mblk_seq(uint32_t ks)
{
    return ks & ROAR_MBLK_SEQ_MASK;
}

static inline uint32_t roar_dir0_cap(uint32_t mps)
{
    return (mps - 8192u) / (uint32_t)sizeof(roar_mblk_ent_t);
}

static inline uint32_t roar_dirx_cap(uint32_t mps)
{
    return (mps - (uint32_t)sizeof(roar_mblk_dir_hdr_t)) / (uint32_t)sizeof(roar_mblk_ent_t);
}

static inline roar_slab_info_t* roar_slab_info(roar_store_t* st, uint32_t slab_id)
{
    if (__builtin_expect(slab_id <= st->slab_blk_mask, 1))
        return &st->slab_blk0[slab_id];
    roar_slab_info_t** blks = atomic_load_explicit(&st->slab_blks, memory_order_acquire);
    return &blks[slab_id >> st->slab_blk_shift][slab_id & st->slab_blk_mask];
}

static inline const roar_slab_info_t* roar_slab_info_const(const roar_store_t* st, uint32_t slab_id)
{
    if (__builtin_expect(slab_id <= st->slab_blk_mask, 1))
        return &st->slab_blk0[slab_id];
    roar_slab_info_t** blks = atomic_load_explicit(&st->slab_blks, memory_order_acquire);
    return &blks[slab_id >> st->slab_blk_shift][slab_id & st->slab_blk_mask];
}

static inline roar_part_entry_t* roar_part_info(roar_store_t* st, uint32_t part_id)
{
    if (__builtin_expect(part_id <= st->part_blk_mask, 1))
        return &st->part_blk0[part_id];
    roar_part_entry_t** blks = atomic_load_explicit(&st->part_blks, memory_order_acquire);
    return &blks[part_id >> st->part_blk_shift][part_id & st->part_blk_mask];
}

static inline const roar_part_entry_t* roar_part_info_const(const roar_store_t* st, uint32_t part_id)
{
    if (__builtin_expect(part_id <= st->part_blk_mask, 1))
        return &st->part_blk0[part_id];
    roar_part_entry_t** blks = atomic_load_explicit(&st->part_blks, memory_order_acquire);
    return &blks[part_id >> st->part_blk_shift][part_id & st->part_blk_mask];
}

static inline roar_slab_rt_t* roar_slab_rt(const roar_store_t* st, uint32_t sid)
{
    if (__builtin_expect(sid <= ROAR_SLAB_CHUNK_MASK, 1))
        return &st->slabs_c0[sid];
    roar_slab_rt_t** cs = atomic_load_explicit(&st->slab_chunks, memory_order_acquire);
    return &cs[sid >> ROAR_SLAB_CHUNK_SHIFT][sid & ROAR_SLAB_CHUNK_MASK];
}

static inline roar_rwlock_t* roar_part_lock(const roar_store_t* st, uint32_t pid)
{
    if (__builtin_expect(pid <= ROAR_PART_RT_CHUNK_MASK, 1))
        return &st->part_locks_c0[pid];
    roar_rwlock_t** cs = atomic_load_explicit(&st->part_lock_chunks, memory_order_acquire);
    return &cs[pid >> ROAR_PART_RT_CHUNK_SHIFT][pid & ROAR_PART_RT_CHUNK_MASK];
}

static inline _Atomic uint8_t* roar_part_clk(const roar_store_t* st, uint32_t pid)
{
    if (__builtin_expect(pid <= ROAR_PART_RT_CHUNK_MASK, 1))
        return &st->part_clock_c0[pid];
    _Atomic uint8_t** cs = atomic_load_explicit(&st->part_clock_chunks, memory_order_acquire);
    return &cs[pid >> ROAR_PART_RT_CHUNK_SHIFT][pid & ROAR_PART_RT_CHUNK_MASK];
}

static int roar_pwrite_all(int fd, const void* buf, size_t len, off_t off)
{
    const uint8_t* p = (const uint8_t*)buf;
    size_t done = 0u;
    while (done < len) {
        ssize_t n = pwrite(fd, p + done, len - done, off + (off_t)done);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return ROAR_ERR_IO;
        }
        if (n == 0)
            return ROAR_ERR_IO;
        done += (size_t)n;
    }
    return ROAR_OK;
}

static inline size_t roar_part_crc_len(const roar_store_t* st, const roar_part_entry_t* pe)
{
    if (st->part_size > ROAR_MIN_PART_SIZE && pe->used_bytes > 0u && pe->used_bytes < st->part_size) {
        size_t u = roar_align4k((size_t)pe->used_bytes);
        return (u < st->part_size) ? u : (size_t)st->part_size;
    }
    return (size_t)st->part_size;
}

static inline void roar_mark_slab_blk_dirty(roar_store_t* st, uint32_t slab_id)
{
    uint32_t b = slab_id >> st->slab_blk_shift;
    if (b < st->slab_blks_cnt && st->slab_blk_dirty)
        st->slab_blk_dirty[b] = 1u;
}

static inline void roar_mark_part_blk_dirty(roar_store_t* st, uint32_t part_id)
{
    uint32_t b = part_id >> st->part_blk_shift;
    if (b < st->part_blks_cnt && st->part_blk_dirty)
        st->part_blk_dirty[b] = 1u;
}

static int roar_retire_ptr(roar_store_t* st, void* ptr)
{
    if (!ptr)
        return ROAR_OK;
    if (st->nretired == st->cap_retired) {
        uint32_t nc = st->cap_retired ? (st->cap_retired << 1) : 16u;
        void** np = (void**)realloc(st->retired_ptrs, (size_t)nc * sizeof(*np));
        if (!np)
            return ROAR_ERR_OOM;
        st->retired_ptrs = np;
        st->cap_retired = nc;
    }
    st->retired_ptrs[st->nretired++] = ptr;
    return ROAR_OK;
}

static inline void roar_mapped_add(roar_store_t* st, size_t delta)
{
    st->mapped_bytes_total += delta;
}

static inline void roar_mapped_sub(roar_store_t* st, size_t delta)
{
    if (st->mapped_bytes_total >= delta)
        st->mapped_bytes_total -= delta;
    else
        st->mapped_bytes_total = 0u;
}

static inline void roar_resident_add(roar_store_t* st, size_t delta)
{
    atomic_fetch_add_explicit(&st->resident_bytes_est, (uint64_t)delta, memory_order_relaxed);
}

static inline void roar_resident_sub(roar_store_t* st, size_t delta)
{
    uint64_t cur = atomic_load_explicit(&st->resident_bytes_est, memory_order_relaxed);
    while (cur > 0u) {
        uint64_t next = (cur >= (uint64_t)delta) ? (cur - (uint64_t)delta) : 0u;
        if (atomic_compare_exchange_weak_explicit(
                &st->resident_bytes_est, &cur, next, memory_order_relaxed, memory_order_relaxed))
            break;
    }
}

static int roar_build_path(const char* dir, const char* name, char out[PATH_MAX])
{
    int n = snprintf(out, PATH_MAX, "%s/%s", dir, name);
    return (n > 0 && (size_t)n < PATH_MAX) ? ROAR_OK : ROAR_ERR_INVALID;
}

static int roar_slab_path(const char* dir, uint32_t slab_id, char out[PATH_MAX])
{
    int n = snprintf(out, PATH_MAX, "%s/s%08x.part", dir, slab_id);
    return (n > 0 && (size_t)n < PATH_MAX) ? ROAR_OK : ROAR_ERR_INVALID;
}

static uint32_t roar_compute_hdr_crc(const roar_meta_hdr_t* h)
{
    roar_meta_hdr_t tmp;
    memcpy(&tmp, h, sizeof(tmp));
    tmp.header_crc32c = 0u;
    return roar_crc32c(&tmp, sizeof(tmp));
}

static inline roar_meta_hdr_t* roar_disk_slot(roar_store_t* st, uint32_t slot)
{
    return (roar_meta_hdr_t*)(void*)(st->meta_base + (size_t)(slot & 1u) * ROAR_PAGE_SIZE);
}

static inline const roar_meta_hdr_t* roar_disk_slot_const(const roar_store_t* st, uint32_t slot)
{
    return (const roar_meta_hdr_t*)(const void*)(st->meta_base + (size_t)(slot & 1u) * ROAR_PAGE_SIZE);
}

// Locate directory entry `idx` across Block 0 inline table + overflow ROAR_MBLK_DIR blocks
static roar_mblk_ent_t* roar_dir_entry_at(roar_store_t* st, uint32_t idx)
{
    uint32_t c0 = roar_dir0_cap(st->meta_part_size);
    if (idx < c0) {
        roar_mblk_ent_t* base = (roar_mblk_ent_t*)(void*)(st->meta_base + 8192u);
        return &base[idx];
    }
    uint32_t rem = idx - c0;
    uint32_t cx = roar_dirx_cap(st->meta_part_size);
    uint32_t dblk = rem / cx;
    uint32_t off = rem - dblk * cx;
    if (dblk >= st->dir_blks_cnt)
        return NULL;
    uint32_t phys = st->dir_blk_phys[dblk];
    uint8_t* ptr = st->meta_base + (size_t)phys * st->meta_part_size + sizeof(roar_mblk_dir_hdr_t);
    return &((roar_mblk_ent_t*)(void*)ptr)[off];
}

static const roar_mblk_ent_t* roar_dir_entry_at_const(const roar_store_t* st, uint32_t idx)
{
    uint32_t c0 = roar_dir0_cap(st->meta_part_size);
    if (idx < c0) {
        const roar_mblk_ent_t* base = (const roar_mblk_ent_t*)(const void*)(st->meta_base + 8192u);
        return &base[idx];
    }
    uint32_t rem = idx - c0;
    uint32_t cx = roar_dirx_cap(st->meta_part_size);
    uint32_t dblk = rem / cx;
    uint32_t off = rem - dblk * cx;
    if (dblk >= st->dir_blks_cnt)
        return NULL;
    uint32_t phys = st->dir_blk_phys[dblk];
    const uint8_t* ptr = st->meta_base + (size_t)phys * st->meta_part_size + sizeof(roar_mblk_dir_hdr_t);
    return &((const roar_mblk_ent_t*)(const void*)ptr)[off];
}

static int roar_meta_append_blk(roar_store_t* st, uint32_t* out_phys)
{
    roar_meta_hdr_t* h = &st->live_hdr;
    uint32_t blk = h->meta_blk_count;
    size_t new_bytes = (size_t)(blk + 1u) * st->meta_part_size;
    if (new_bytes > st->meta_reserved)
        return ROAR_ERR_FULL;
    if (new_bytes > st->meta_committed) {
        if (st->is_disk) {
            int rc = roar_sys_prealloc_extend(st->meta_fd, st->meta_committed, new_bytes);
            if (rc != ROAR_OK)
                return rc;
            rc = roar_sys_map_file_grow(st->meta_base, st->meta_fd, st->meta_committed, new_bytes, st->meta_reserved, 0);
            if (rc != ROAR_OK)
                return rc;
        } else {
            int rc = roar_sys_map_anon_grow(st->meta_base, st->meta_committed, new_bytes, st->meta_reserved);
            if (rc != ROAR_OK)
                return rc;
        }
        st->meta_committed = new_bytes;
    }
    h->meta_blk_count = blk + 1u;
    *out_phys = blk;
    return ROAR_OK;
}

static int roar_dir_alloc_entry(roar_store_t* st, uint32_t kind, uint32_t seq, uint32_t phys_blk, uint32_t* out_idx)
{
    roar_meta_hdr_t* h = &st->live_hdr;
    uint32_t idx = h->dir_ent_count;
    uint32_t c0 = roar_dir0_cap(st->meta_part_size);
    uint32_t cx = roar_dirx_cap(st->meta_part_size);
    uint32_t total_cap = c0 + st->dir_blks_cnt * cx;
    if (idx >= total_cap) {
        uint32_t dphys = 0u;
        int rc = roar_meta_append_blk(st, &dphys);
        if (rc != ROAR_OK)
            return rc;
        if (st->dir_blks_cnt == st->dir_blks_cap) {
            uint32_t nc = st->dir_blks_cap ? (st->dir_blks_cap << 1) : 4u;
            uint32_t* np = (uint32_t*)realloc(st->dir_blk_phys, (size_t)nc * sizeof(*np));
            if (!np) {
                h->meta_blk_count--;
                return ROAR_ERR_OOM;
            }
            st->dir_blk_phys = np;
            st->dir_blks_cap = nc;
        }
        roar_mblk_dir_hdr_t* dh = (roar_mblk_dir_hdr_t*)(void*)(st->meta_base + (size_t)dphys * st->meta_part_size);
        dh->magic = ROAR_MBLK_DIR_MAGIC;
        dh->next_dir_blk = 0u;
        dh->count = 0u;
        dh->reserved0 = 0u;
        if (st->dir_blks_cnt == 0u) {
            h->dir_ext_head = dphys;
        } else {
            uint32_t prev_phys = st->dir_blk_phys[st->dir_blks_cnt - 1u];
            roar_mblk_dir_hdr_t* ph
                = (roar_mblk_dir_hdr_t*)(void*)(st->meta_base + (size_t)prev_phys * st->meta_part_size);
            ph->next_dir_blk = dphys;
        }
        st->dir_blk_phys[st->dir_blks_cnt++] = dphys;
    }
    roar_mblk_ent_t* e = roar_dir_entry_at(st, idx);
    if (!e)
        return ROAR_ERR_CORRUPT;
    e->kind_seq = roar_mblk_pack(kind, seq);
    e->phys_blk = phys_blk;
    e->crc32c = 0u;
    e->used_len = 0u;
    if (idx >= c0) {
        uint32_t dblk = (idx - c0) / cx;
        uint32_t dphys = st->dir_blk_phys[dblk];
        roar_mblk_dir_hdr_t* dh = (roar_mblk_dir_hdr_t*)(void*)(st->meta_base + (size_t)dphys * st->meta_part_size);
        dh->count++;
    }
    h->dir_ent_count = idx + 1u;
    if (out_idx)
        *out_idx = idx;
    return ROAR_OK;
}

static int roar_add_slab_meta_blk(roar_store_t* st)
{
    uint32_t seq = st->slab_blks_cnt;
    roar_slab_info_t** old_blks = atomic_load_explicit(&st->slab_blks, memory_order_relaxed);
    roar_slab_info_t** nb = NULL;
    uint32_t nc = st->slab_blks_cap;
    if (seq >= st->slab_blks_cap) {
        nc = st->slab_blks_cap ? (st->slab_blks_cap << 1) : 4u;
        nb = (roar_slab_info_t**)calloc((size_t)nc, sizeof(*nb));
        if (!nb)
            return ROAR_ERR_OOM;
        if (old_blks && seq > 0u)
            memcpy(nb, old_blks, (size_t)seq * sizeof(*nb));
        uint32_t* nd = (uint32_t*)realloc(st->slab_blk_dir, (size_t)nc * sizeof(*nd));
        if (!nd) {
            free(nb);
            return ROAR_ERR_OOM;
        }
        st->slab_blk_dir = nd;
        uint8_t* nfl = (uint8_t*)realloc(st->slab_blk_dirty, (size_t)nc * sizeof(*nfl));
        if (!nfl) {
            free(nb);
            return ROAR_ERR_OOM;
        }
        st->slab_blk_dirty = nfl;
    }
    uint32_t phys = 0u;
    int rc = roar_meta_append_blk(st, &phys);
    if (rc != ROAR_OK) {
        free(nb);
        return rc;
    }
    uint32_t didx = 0u;
    rc = roar_dir_alloc_entry(st, ROAR_MBLK_SLAB, seq, phys, &didx);
    if (rc != ROAR_OK) {
        free(nb);
        return rc;
    }
    roar_slab_info_t* blk_ptr = (roar_slab_info_t*)(void*)(st->meta_base + (size_t)phys * st->meta_part_size);
    if (nb) {
        nb[seq] = blk_ptr;
        if (old_blks) {
            int rrc = roar_retire_ptr(st, old_blks);
            if (rrc != ROAR_OK) {
                free(nb);
                return rrc;
            }
        }
        atomic_store_explicit(&st->slab_blks, nb, memory_order_release);
        st->slab_blks_cap = nc;
    } else {
        old_blks[seq] = blk_ptr;
        atomic_thread_fence(memory_order_release);
    }
    if (seq == 0u)
        st->slab_blk0 = blk_ptr;
    st->slab_blk_dir[seq] = didx;
    st->slab_blk_dirty[seq] = 1u;
    st->slab_blks_cnt = seq + 1u;
    st->live_hdr.slab_cap = st->slab_blks_cnt * (st->meta_part_size / (uint32_t)sizeof(roar_slab_info_t));
    return ROAR_OK;
}

static int roar_add_part_meta_blk(roar_store_t* st)
{
    uint32_t seq = st->part_blks_cnt;
    roar_part_entry_t** old_blks = atomic_load_explicit(&st->part_blks, memory_order_relaxed);
    roar_part_entry_t** nb = NULL;
    uint32_t nc = st->part_blks_cap;
    if (seq >= st->part_blks_cap) {
        nc = st->part_blks_cap ? (st->part_blks_cap << 1) : 4u;
        nb = (roar_part_entry_t**)calloc((size_t)nc, sizeof(*nb));
        if (!nb)
            return ROAR_ERR_OOM;
        if (old_blks && seq > 0u)
            memcpy(nb, old_blks, (size_t)seq * sizeof(*nb));
        uint32_t* nd = (uint32_t*)realloc(st->part_blk_dir, (size_t)nc * sizeof(*nd));
        if (!nd) {
            free(nb);
            return ROAR_ERR_OOM;
        }
        st->part_blk_dir = nd;
        uint8_t* nfl = (uint8_t*)realloc(st->part_blk_dirty, (size_t)nc * sizeof(*nfl));
        if (!nfl) {
            free(nb);
            return ROAR_ERR_OOM;
        }
        st->part_blk_dirty = nfl;
    }
    uint32_t phys = 0u;
    int rc = roar_meta_append_blk(st, &phys);
    if (rc != ROAR_OK) {
        free(nb);
        return rc;
    }
    uint32_t didx = 0u;
    rc = roar_dir_alloc_entry(st, ROAR_MBLK_PART, seq, phys, &didx);
    if (rc != ROAR_OK) {
        free(nb);
        return rc;
    }
    roar_part_entry_t* blk_ptr = (roar_part_entry_t*)(void*)(st->meta_base + (size_t)phys * st->meta_part_size);
    if (nb) {
        nb[seq] = blk_ptr;
        if (old_blks) {
            int rrc = roar_retire_ptr(st, old_blks);
            if (rrc != ROAR_OK) {
                free(nb);
                return rrc;
            }
        }
        atomic_store_explicit(&st->part_blks, nb, memory_order_release);
        st->part_blks_cap = nc;
    } else {
        old_blks[seq] = blk_ptr;
        atomic_thread_fence(memory_order_release);
    }
    if (seq == 0u)
        st->part_blk0 = blk_ptr;
    st->part_blk_dir[seq] = didx;
    st->part_blk_dirty[seq] = 1u;
    st->part_blks_cnt = seq + 1u;
    st->live_hdr.part_cap = st->part_blks_cnt * (st->meta_part_size / (uint32_t)sizeof(roar_part_entry_t));
    return ROAR_OK;
}

static int roar_ensure_rt_arrays(roar_store_t* st, uint32_t need_slabs, uint32_t need_parts)
{
    uint32_t cur_sc = atomic_load_explicit(&st->slabs_rt_cap, memory_order_relaxed);
    if (need_slabs > cur_sc) {
        uint32_t need_chunks = (need_slabs + ROAR_SLAB_CHUNK_MASK) >> ROAR_SLAB_CHUNK_SHIFT;
        if (need_chunks > st->slab_chunks_cap) {
            uint32_t ncc = st->slab_chunks_cap ? st->slab_chunks_cap : 4u;
            while (ncc < need_chunks)
                ncc <<= 1;
            roar_slab_rt_t** old_cs = atomic_load_explicit(&st->slab_chunks, memory_order_relaxed);
            roar_slab_rt_t** ncs = (roar_slab_rt_t**)calloc((size_t)ncc, sizeof(*ncs));
            if (!ncs)
                return ROAR_ERR_OOM;
            if (old_cs && st->slab_chunks_cnt > 0u)
                memcpy(ncs, old_cs, (size_t)st->slab_chunks_cnt * sizeof(*ncs));
            if (old_cs) {
                int rrc = roar_retire_ptr(st, old_cs);
                if (rrc != ROAR_OK) {
                    free(ncs);
                    return rrc;
                }
            }
            atomic_store_explicit(&st->slab_chunks, ncs, memory_order_release);
            st->slab_chunks_cap = ncc;
        }
        roar_slab_rt_t** cs = atomic_load_explicit(&st->slab_chunks, memory_order_relaxed);
        while (st->slab_chunks_cnt < need_chunks) {
            roar_slab_rt_t* ch = (roar_slab_rt_t*)roar_alloc_aligned64((size_t)ROAR_SLAB_CHUNK_SIZE * sizeof(*ch));
            if (!ch)
                return ROAR_ERR_OOM;
            for (uint32_t i = 0u; i < ROAR_SLAB_CHUNK_SIZE; i++) {
                ch[i].fd = -1;
                roar_slab_rt_init_atomics(&ch[i]);
            }
            cs[st->slab_chunks_cnt] = ch;
            if (st->slab_chunks_cnt == 0u)
                st->slabs_c0 = ch;
            st->slab_chunks_cnt++;
            atomic_store_explicit(&st->slabs_rt_cap, st->slab_chunks_cnt << ROAR_SLAB_CHUNK_SHIFT, memory_order_release);
        }
    }
    uint32_t cur_pc = atomic_load_explicit(&st->part_locks_cap, memory_order_relaxed);
    if (need_parts > cur_pc) {
        uint32_t need_chunks = (need_parts + ROAR_PART_RT_CHUNK_MASK) >> ROAR_PART_RT_CHUNK_SHIFT;
        if (need_chunks > st->part_rt_chunks_cap) {
            uint32_t ncc = st->part_rt_chunks_cap ? st->part_rt_chunks_cap : 4u;
            while (ncc < need_chunks)
                ncc <<= 1;
            roar_rwlock_t** old_lc = atomic_load_explicit(&st->part_lock_chunks, memory_order_relaxed);
            _Atomic uint8_t** old_cc = atomic_load_explicit(&st->part_clock_chunks, memory_order_relaxed);
            roar_rwlock_t** nlc = (roar_rwlock_t**)calloc((size_t)ncc, sizeof(*nlc));
            _Atomic uint8_t** ncc_arr = (_Atomic uint8_t**)calloc((size_t)ncc, sizeof(*ncc_arr));
            if (!nlc || !ncc_arr) {
                free(nlc);
                free(ncc_arr);
                return ROAR_ERR_OOM;
            }
            if (old_lc && st->part_rt_chunks_cnt > 0u)
                memcpy(nlc, old_lc, (size_t)st->part_rt_chunks_cnt * sizeof(*nlc));
            if (old_cc && st->part_rt_chunks_cnt > 0u)
                memcpy(ncc_arr, old_cc, (size_t)st->part_rt_chunks_cnt * sizeof(*ncc_arr));
            if (old_lc && roar_retire_ptr(st, old_lc) != ROAR_OK) {
                free(nlc);
                free(ncc_arr);
                return ROAR_ERR_OOM;
            }
            if (old_cc && roar_retire_ptr(st, old_cc) != ROAR_OK) {
                free(nlc);
                free(ncc_arr);
                return ROAR_ERR_OOM;
            }
            atomic_store_explicit(&st->part_lock_chunks, nlc, memory_order_release);
            atomic_store_explicit(&st->part_clock_chunks, ncc_arr, memory_order_release);
            st->part_rt_chunks_cap = ncc;
        }
        roar_rwlock_t** lcs = atomic_load_explicit(&st->part_lock_chunks, memory_order_relaxed);
        _Atomic uint8_t** ccs = atomic_load_explicit(&st->part_clock_chunks, memory_order_relaxed);
        while (st->part_rt_chunks_cnt < need_chunks) {
            roar_rwlock_t* lch = (roar_rwlock_t*)calloc((size_t)ROAR_PART_RT_CHUNK_SIZE, sizeof(*lch));
            _Atomic uint8_t* cch = (_Atomic uint8_t*)calloc((size_t)ROAR_PART_RT_CHUNK_SIZE, sizeof(*cch));
            if (!lch || !cch) {
                free(lch);
                free(cch);
                return ROAR_ERR_OOM;
            }
            for (uint32_t i = 0u; i < ROAR_PART_RT_CHUNK_SIZE; i++) {
                roar_rwlock_init(&lch[i]);
                atomic_init(&cch[i], 0u);
            }
            lcs[st->part_rt_chunks_cnt] = lch;
            ccs[st->part_rt_chunks_cnt] = cch;
            if (st->part_rt_chunks_cnt == 0u) {
                st->part_locks_c0 = lch;
                st->part_clock_c0 = cch;
            }
            st->part_rt_chunks_cnt++;
            atomic_store_explicit(
                &st->part_locks_cap, st->part_rt_chunks_cnt << ROAR_PART_RT_CHUNK_SHIFT, memory_order_release);
        }
    }
    return ROAR_OK;
}

static int roar_slab_ensure_slot_map(roar_store_t* st, roar_slab_rt_t* rt)
{
    if (rt->slot_part_id && rt->slot_part_cap >= st->slots_per_slab)
        return ROAR_OK;
    uint32_t* nm = (uint32_t*)malloc((size_t)st->slots_per_slab * sizeof(uint32_t));
    if (!nm)
        return ROAR_ERR_OOM;
    for (uint32_t i = 0; i < st->slots_per_slab; i++)
        nm[i] = ROAR_INVALID_ID;
    free(rt->slot_part_id);
    rt->slot_part_id = nm;
    rt->slot_part_cap = st->slots_per_slab;
    return ROAR_OK;
}

static inline void roar_slab_mark_slot_dirty(roar_store_t* st, uint32_t sid, uint32_t slot, uint32_t part_id)
{
    if (sid >= atomic_load_explicit(&st->slabs_rt_cap, memory_order_acquire) || slot >= st->slots_per_slab)
        return;
    roar_slab_rt_t* rt = roar_slab_rt(st, sid);
    if (rt->slot_part_id && slot < rt->slot_part_cap)
        rt->slot_part_id[slot] = part_id;
    rt->dirty_slots[slot >> 6] |= (1ull << (slot & 63u));
}

static inline void roar_slab_clear_slot_dirty(roar_store_t* st, uint32_t sid, uint32_t slot)
{
    if (sid >= atomic_load_explicit(&st->slabs_rt_cap, memory_order_acquire) || slot >= st->slots_per_slab)
        return;
    roar_slab_rt(st, sid)->dirty_slots[slot >> 6] &= ~(1ull << (slot & 63u));
}

// Cold first-dirty superblock CRC stamp kept out-of-line so hot dirty markers need 0-byte stack frames
static __attribute__((noinline, cold)) void roar_stamp_dirty_hdr_cold(roar_store_t* st)
{
    roar_meta_hdr_t* h = &st->live_hdr;
    h->flags |= ROAR_HDR_DIRTY;
    if (st->is_disk && st->meta_base) {
        roar_meta_hdr_t* dslot = roar_disk_slot(st, st->active_slot);
        dslot->flags |= ROAR_HDR_DIRTY;
        dslot->header_crc32c = roar_compute_hdr_crc(dslot);
    }
}

// Mark header dirty once per persist cycle (stamps DIRTY + CRC on disk slot on first write so SIGKILL fails closed)
static inline void roar_mark_dirty_hdr_only(roar_store_t* st)
{
    if (__builtin_expect(!st || st->read_only, 0))
        return;
    atomic_fetch_add_explicit(&st->write_gen, 1u, memory_order_release);
    if (__builtin_expect((st->live_hdr.flags & ROAR_HDR_DIRTY) == 0u, 0))
        roar_stamp_dirty_hdr_cold(st);
}

void roar_store_mark_meta_dirty(roar_store_t* st)
{
    if (!st || st->read_only)
        return;
    st->part_dirty_all = 1u;
    st->idx_dirty_all = 1u;
    roar_mark_dirty_hdr_only(st);
}

void roar_store_mark_part_meta_dirty(roar_store_t* st, uint32_t part_id)
{
    if (!st || st->read_only)
        return;
    roar_mark_part_blk_dirty(st, part_id);
    roar_mark_dirty_hdr_only(st);
}

// Mark dirty routing blocks using power-of-2 shift instead of 64-bit division
void roar_store_mark_routing_dirty(roar_store_t* st, size_t off, size_t len)
{
    if (__builtin_expect(!st || st->read_only, 0))
        return;
    if (__builtin_expect(len > 0u && st->idx_blk_dirty != NULL && st->live_hdr.idx_blk_count > 0u, 1)) {
        uint32_t shift = (uint32_t)__builtin_ctz(st->meta_part_size);
        uint32_t cnt = st->live_hdr.idx_blk_count;
        uint32_t first = (uint32_t)(off >> shift);
        uint32_t last = (uint32_t)((off + len - 1u) >> shift);
        if (__builtin_expect(last >= cnt, 0))
            last = cnt - 1u;
        if (__builtin_expect(first == last, 1)) {
            st->idx_blk_dirty[first] = 1u;
        } else {
            for (uint32_t i = first; i <= last; i++)
                st->idx_blk_dirty[i] = 1u;
        }
    }
    roar_mark_dirty_hdr_only(st);
}

// Update monotonic partition used_bytes high-water; skip cache_mu when existing high-water already covers write
void roar_part_set_used(roar_store_t* st, uint32_t part_id, uint32_t used_bytes)
{
    if (__builtin_expect(!st || st->read_only, 0))
        return;
    if (used_bytes > st->part_size)
        used_bytes = st->part_size;
    if (__builtin_expect(part_id < st->live_hdr.part_count, 1)) {
        const roar_part_entry_t* pe0 = roar_part_info(st, part_id);
        if (__builtin_expect((pe0->flags & ROAR_PART_FREE) == 0u && used_bytes <= pe0->used_bytes, 1))
            return;
    }
    pthread_mutex_lock(&st->cache_mu);
    if (part_id >= st->live_hdr.part_count) {
        pthread_mutex_unlock(&st->cache_mu);
        return;
    }
    roar_part_entry_t* pe = roar_part_info(st, part_id);
    if ((pe->flags & ROAR_PART_FREE) != 0u) {
        pthread_mutex_unlock(&st->cache_mu);
        return;
    }
    if (used_bytes > st->part_size)
        used_bytes = st->part_size;
    // Monotonic high-water ensures recycled partitions never miss dirty pages above align4k(used_bytes)
    if (used_bytes > pe->used_bytes) {
        pe->used_bytes = used_bytes;
        uint32_t sid = ROAR_UNPACK_SLAB_ID(pe->slab_slot);
        uint32_t slot = ROAR_UNPACK_SLOT_IDX(pe->slab_slot);
        uint64_t g = atomic_fetch_add_explicit(&st->write_gen, 1u, memory_order_relaxed) + 1u;
        pe->flags |= ROAR_PART_DIRTY;
        pe->flags &= ~ROAR_PART_SEALED;
        pe->dirty_gen = g;
        if (sid < st->live_hdr.slab_count) {
            roar_slab_info_t* si = roar_slab_info(st, sid);
            si->flags |= ROAR_SLAB_DIRTY;
            si->dirty_gen = g;
            roar_slab_mark_slot_dirty(st, sid, slot, part_id);
            roar_mark_slab_blk_dirty(st, sid);
        }
        roar_mark_part_blk_dirty(st, part_id);
        roar_mark_dirty_hdr_only(st);
    }
    pthread_mutex_unlock(&st->cache_mu);
}

// Recompute dirty SLAB/PART/IDX block CRCs, update Block Directory CRC, and write inactive A/B superblock slot
static inline uint32_t roar_meta_blk_crc_len(uint32_t mps, uint32_t used_len)
{
    if (mps <= ROAR_DEFAULT_PART_SIZE)
        return mps;
    if (used_len == 0u)
        return 0u;
    uint32_t aligned = (uint32_t)roar_align4k(used_len);
    return (aligned > mps) ? mps : aligned;
}

static int roar_flush_meta_blocks(roar_store_t* st, int clear_dirty, int sync_blocks, int full,
    roar_meta_hdr_t* out_deferred_sb, uint32_t* out_deferred_slot)
{
    roar_meta_hdr_t* h = &st->live_hdr;
    uint32_t mps = st->meta_part_size;
    uint32_t slabs_per_blk = mps / (uint32_t)sizeof(roar_slab_info_t);
    uint32_t parts_per_blk = mps / (uint32_t)sizeof(roar_part_entry_t);
    int rc = ROAR_OK;

    // 1. Update dirty SLAB meta blocks (retain dirty flags until meta barrier succeeds when sync_blocks != 0)
    roar_slab_info_t** sblks = atomic_load_explicit(&st->slab_blks, memory_order_acquire);
    for (uint32_t b = 0u; b < st->slab_blks_cnt; b++) {
        if (!st->slab_blk_dirty[b] && !st->part_dirty_all)
            continue;
        uint32_t start = b * slabs_per_blk;
        uint32_t cnt = (h->slab_count > start) ? (h->slab_count - start) : 0u;
        if (cnt > slabs_per_blk)
            cnt = slabs_per_blk;
        uint32_t ulen = cnt * (uint32_t)sizeof(roar_slab_info_t);
        uint32_t clen = roar_meta_blk_crc_len(mps, ulen);
        roar_mblk_ent_t* e = roar_dir_entry_at(st, st->slab_blk_dir[b]);
        if (!e)
            return ROAR_ERR_CORRUPT;
        e->used_len = ulen;
        e->crc32c = clen ? roar_crc32c(sblks[b], clen) : 0u;
        if (sync_blocks && st->is_disk && clen > 0u) {
            size_t off = (size_t)e->phys_blk * mps;
            rc = roar_sys_persist_range(st->meta_fd, st->meta_base, off, clen);
            if (rc != ROAR_OK)
                return rc;
        }
    }

    // 2. Update dirty PART meta blocks
    roar_part_entry_t** pblks = atomic_load_explicit(&st->part_blks, memory_order_acquire);
    for (uint32_t b = 0u; b < st->part_blks_cnt; b++) {
        if (!st->part_blk_dirty[b] && !st->part_dirty_all)
            continue;
        uint32_t start = b * parts_per_blk;
        uint32_t cnt = (h->part_count > start) ? (h->part_count - start) : 0u;
        if (cnt > parts_per_blk)
            cnt = parts_per_blk;
        uint32_t ulen = cnt * (uint32_t)sizeof(roar_part_entry_t);
        uint32_t clen = roar_meta_blk_crc_len(mps, ulen);
        roar_mblk_ent_t* e = roar_dir_entry_at(st, st->part_blk_dir[b]);
        if (!e)
            return ROAR_ERR_CORRUPT;
        e->used_len = ulen;
        e->crc32c = clen ? roar_crc32c(pblks[b], clen) : 0u;
        if (sync_blocks && st->is_disk && clen > 0u) {
            size_t off = (size_t)e->phys_blk * mps;
            rc = roar_sys_persist_range(st->meta_fd, st->meta_base, off, clen);
            if (rc != ROAR_OK)
                return rc;
        }
    }

    // 3. Update dirty IDX (routing) chunks and barrier idx_fd BEFORE clearing idx dirty flags
    uint32_t icnt = h->idx_blk_count;
    int any_idx_synced = 0;
    for (uint32_t b = 0u; b < icnt; b++) {
        if (!st->idx_blk_dirty[b] && !st->idx_dirty_all)
            continue;
        size_t off = (size_t)b * mps;
        size_t rem = (h->routing_bytes > off) ? (size_t)(h->routing_bytes - off) : 0u;
        uint32_t ulen = (rem > mps) ? mps : (uint32_t)rem;
        uint32_t clen = roar_meta_blk_crc_len(mps, ulen);
        roar_mblk_ent_t* e = roar_dir_entry_at(st, st->idx_blk_dir[b]);
        if (!e)
            return ROAR_ERR_CORRUPT;
        e->used_len = ulen;
        e->crc32c = (st->idx_base && clen > 0u) ? roar_crc32c(st->idx_base + off, clen) : 0u;
        if (sync_blocks && st->is_disk && st->idx_fd >= 0 && clen > 0u) {
            rc = roar_sys_persist_range(st->idx_fd, st->idx_base, off, clen);
            if (rc != ROAR_OK)
                return rc;
            any_idx_synced = 1;
        }
    }
    if (sync_blocks && any_idx_synced && st->idx_fd >= 0) {
        rc = roar_sys_barrier(st->idx_fd, full);
        if (rc != ROAR_OK)
            return rc;
    }
    for (uint32_t b = 0u; b < icnt; b++)
        st->idx_blk_dirty[b] = 0u;
    st->idx_dirty_all = 0u;

    // 4. Sync overflow directory blocks + inline directory [8192..mps) + compute unified dir_crc32c
    uint32_t dcrc = 0u;
    uint32_t dir_cnt = h->dir_ent_count;
    for (uint32_t i = 0u; i < dir_cnt; i++) {
        const roar_mblk_ent_t* e = roar_dir_entry_at_const(st, i);
        if (!e)
            return ROAR_ERR_CORRUPT;
        dcrc = roar_crc32c_update(dcrc, e, sizeof(*e));
    }
    if (sync_blocks && st->is_disk) {
        uint32_t dcnt = st->dir_blks_cnt;
        for (uint32_t d = 0u; d < dcnt; d++) {
            size_t off = (size_t)st->dir_blk_phys[d] * mps;
            rc = roar_sys_persist_range(st->meta_fd, st->meta_base, off, mps);
            if (rc != ROAR_OK)
                return rc;
        }
        // Barrier #1: ALL SLAB/PART/overflow-DIR blocks + inline directory [8192..mps) durable BEFORE superblock write!
        if (mps > 8192u) {
            rc = roar_sys_persist_range(st->meta_fd, st->meta_base, 8192u, mps - 8192u);
            if (rc != ROAR_OK)
                return rc;
        }
        rc = roar_sys_barrier(st->meta_fd, full);
        if (rc != ROAR_OK)
            return rc;
    }
    for (uint32_t b = 0u; b < st->slab_blks_cnt; b++)
        st->slab_blk_dirty[b] = 0u;
    for (uint32_t b = 0u; b < st->part_blks_cnt; b++)
        st->part_blk_dirty[b] = 0u;
    st->part_dirty_all = 0u;

    // 5. Publish inactive A/B superblock slot atomically (or defer to off-thread sync_meta barrier -> pwrite -> barrier)
    uint32_t target_slot = clear_dirty ? (uint32_t)(st->active_slot ^ 1u) : (uint32_t)st->active_slot;
    roar_meta_hdr_t next_h = *h;
    next_h.dir_crc32c = dcrc;
    if (clear_dirty) {
        next_h.clean_gen++;
        next_h.flags &= ~ROAR_HDR_DIRTY;
    }
    next_h.active_slot = target_slot;
    next_h.header_crc32c = roar_compute_hdr_crc(&next_h);

    if (out_deferred_sb && out_deferred_slot) {
        h->dir_crc32c = dcrc;
        *out_deferred_sb = next_h;
        *out_deferred_slot = target_slot;
        return ROAR_OK;
    }

    memcpy(roar_disk_slot(st, target_slot), &next_h, sizeof(next_h));
    if (sync_blocks && st->is_disk) {
        rc = roar_sys_persist_range(st->meta_fd, st->meta_base, (size_t)target_slot * ROAR_PAGE_SIZE, ROAR_PAGE_SIZE);
        if (rc != ROAR_OK)
            return rc;
        rc = roar_sys_barrier(st->meta_fd, full);
        if (rc != ROAR_OK)
            return rc;
    }
    *h = next_h;
    if (clear_dirty)
        st->active_slot = (uint8_t)target_slot;
    return ROAR_OK;
}

static int roar_validate_superblock(const roar_meta_hdr_t* h, roar_kind_t expect_kind, size_t file_size)
{
    if (memcmp(h->magic, ROAR_MAGIC, 8) != 0)
        return 0;
    if (h->format_version != ROAR_FORMAT_VERSION || h->endian_tag != ROAR_ENDIAN_TAG)
        return 0;
    if (h->internal_page_size != ROAR_PAGE_SIZE || h->slab_bytes != ROAR_SLAB_BYTES)
        return 0;
    if (!roar_is_pow2_u32(h->partition_size) || h->partition_size < ROAR_MIN_PART_SIZE
        || h->partition_size > ROAR_MAX_PART_SIZE)
        return 0;
    if (!roar_is_pow2_u32(h->meta_partition_size) || h->meta_partition_size < ROAR_MIN_META_PART_SIZE
        || h->meta_partition_size > ROAR_MAX_META_PART_SIZE)
        return 0;
    if (expect_kind != ROAR_KIND_NONE && h->ds_kind != (uint32_t)expect_kind)
        return 0;
    if (h->meta_blk_count < 3u || (uint64_t)h->meta_blk_count * h->meta_partition_size != (uint64_t)file_size)
        return 0;
    if (h->slab_count > h->slab_cap || h->part_count > h->part_cap)
        return 0;
    if (h->free_part_head != ROAR_INVALID_ID && h->free_part_head >= h->part_count)
        return 0;
    if (h->routing_bytes == 0u && h->idx_blk_count != 0u)
        return 0;
    if (h->routing_bytes > ROAR_IDX_RESERVE_BYTES)
        return 0;
    if (h->routing_bytes > 0u) {
        uint64_t expect_ib = (h->routing_bytes + h->meta_partition_size - 1ull) / h->meta_partition_size;
        if (expect_ib != (uint64_t)h->idx_blk_count)
            return 0;
    }
    return roar_compute_hdr_crc(h) == h->header_crc32c;
}

// Partition-granular CLOCK eviction (evicts cold 64 KiB+ partitions via madvise without munmap/close/open/mmap!)
static int roar_evict_clock_locked(roar_store_t* st, uint32_t skip_part, uint64_t target_bytes)
{
    if (!st->is_disk || atomic_load_explicit(&st->closed, memory_order_acquire))
        return 0;
    uint32_t pc = st->live_hdr.part_count;
    if (pc == 0u)
        return 0;
    uint32_t max_steps = pc * 2u;
    if (max_steps > 256u)
        max_steps = 256u;
    uint64_t base_res = atomic_load_explicit(&st->resident_bytes_est, memory_order_relaxed);
    uint64_t evicted_bytes = 0u;
    uint32_t hand = st->clock_hand;
    uint32_t slab_cap = atomic_load_explicit(&st->slabs_rt_cap, memory_order_acquire);
    int evicted = 0;

    for (uint32_t step = 0u; step < max_steps; step++) {
        uint64_t cur_res = (base_res > evicted_bytes) ? (base_res - evicted_bytes) : 0u;
        if (cur_res <= target_bytes)
            break;
        uint32_t cand = hand++;
        if (cand >= pc) {
            cand = 0u;
            hand = 1u;
        }
        if (cand == skip_part)
            continue;
        _Atomic uint8_t* pclk = roar_part_clk(st, cand);
        uint8_t c = atomic_load_explicit(pclk, memory_order_relaxed);
        if ((c & ROAR_PCLK_RESIDENT) == 0u)
            continue;
        if ((c & ROAR_PCLK_REF) != 0u) {
            atomic_store_explicit(pclk, ROAR_PCLK_RESIDENT, memory_order_relaxed);
            continue;
        }
        // Never take plock in wlock here (causes spurious ROAR_ERR_BUSY on concurrent readers/writers).
        // File-backed MADV_PAGEOUT/MADV_COLD/MADV_DONTNEED is non-destructive; CAS on pclk prevents REF races.
        if (atomic_load_explicit(&roar_part_lock(st, cand)->state, memory_order_acquire) != 0u)
            continue;
        const roar_part_entry_t* pe = roar_part_info_const(st, cand);
        if ((pe->flags & ROAR_PART_FREE) != 0u)
            continue;
        uint32_t sid = ROAR_UNPACK_SLAB_ID(pe->slab_slot);
        uint32_t slot = ROAR_UNPACK_SLOT_IDX(pe->slab_slot);
        if (st->read_only && sid < slab_cap && roar_slab_pin_sum(roar_slab_rt(st, sid)) > 0u)
            continue;
        uint8_t expect = ROAR_PCLK_RESIDENT;
        if (!atomic_compare_exchange_strong_explicit(
                pclk, &expect, 0u, memory_order_acq_rel, memory_order_relaxed))
            continue;
        if (sid < slab_cap) {
            roar_slab_rt_t* rt = roar_slab_rt(st, sid);
            if (rt->is_mapped && !rt->is_heap && rt->base) {
                size_t poff = (size_t)slot * st->part_size;
                if (poff + st->part_size <= rt->mapped_bytes) {
                    if ((pe->flags & ROAR_PART_DIRTY) != 0u) {
                        roar_sys_bg_writeback(rt->fd, rt->base, poff, st->part_size);
                        st->bg_hints++;
                    }
                    roar_sys_evict_cold(rt->base + poff, st->part_size, 1, 1);
                }
            }
        }
        evicted_bytes += st->part_size;
        evicted++;
    }
    st->clock_hand = hand;
    if (evicted_bytes > 0u)
        roar_resident_sub(st, (size_t)evicted_bytes);
    return evicted;
}

static __attribute__((noinline, cold)) void roar_part_clock_touch_cold(roar_store_t* st, uint32_t part_id)
{
    if (!st->is_disk || part_id >= atomic_load_explicit(&st->part_locks_cap, memory_order_acquire))
        return;
    uint8_t prev = atomic_fetch_or_explicit(
        roar_part_clk(st, part_id), (uint8_t)(ROAR_PCLK_RESIDENT | ROAR_PCLK_REF), memory_order_relaxed);
    if ((prev & ROAR_PCLK_RESIDENT) != 0u)
        return;
    roar_resident_add(st, st->part_size);
    uint64_t cur_res = atomic_load_explicit(&st->resident_bytes_est, memory_order_relaxed);
    if (cur_res <= st->max_resident_bytes)
        return;
    if (pthread_mutex_trylock(&st->cache_mu) == 0) {
        (void)roar_evict_clock_locked(st, part_id, st->max_resident_bytes);
        pthread_mutex_unlock(&st->cache_mu);
    }
}

// Clear partition CLOCK bits for all slots in slab_id (caller holds cache_mu)
static void roar_clear_slab_clock_locked(roar_store_t* st, uint32_t sid)
{
    if (sid >= atomic_load_explicit(&st->slabs_rt_cap, memory_order_acquire))
        return;
    roar_slab_rt_t* rt = roar_slab_rt(st, sid);
    if (!rt->slot_part_id)
        return;
    uint32_t cap = rt->slot_part_cap;
    const uint32_t* spid = rt->slot_part_id;
    uint32_t pl_cap = atomic_load_explicit(&st->part_locks_cap, memory_order_acquire);
    uint64_t sub_bytes = 0u;
    for (uint32_t sl = 0u; sl < cap; sl++) {
        uint32_t pid = spid[sl];
        if (pid == ROAR_INVALID_ID || pid >= pl_cap)
            continue;
        uint8_t prev = atomic_exchange_explicit(roar_part_clk(st, pid), 0u, memory_order_relaxed);
        if ((prev & ROAR_PCLK_RESIDENT) != 0u)
            sub_bytes += st->part_size;
    }
    if (sub_bytes > 0u)
        roar_resident_sub(st, (size_t)sub_bytes);
}

// Whole-slab unmap ONLY when open FD count hits ROAR_MAX_OPEN_SLABS (256 slabs = 16 GiB VA!)
static void roar_evict_lru_slabs_locked(roar_store_t* st, uint32_t keep_slab)
{
    if (!st->is_disk)
        return;
    uint32_t sc = st->live_hdr.slab_count;
    uint32_t busy_skips = 0u;
    while (st->mapped_slab_count >= ROAR_MAX_OPEN_SLABS) {
        uint32_t victim = ROAR_INVALID_ID;
        uint64_t best_tick = UINT64_MAX;
        for (uint32_t i = 0; i < sc; i++) {
            if (i == keep_slab)
                continue;
            roar_slab_rt_t* rt = roar_slab_rt(st, i);
            if (!rt->is_mapped || roar_slab_pin_sum(rt) > 0u)
                continue;
            if (rt->lru_tick < best_tick) {
                best_tick = rt->lru_tick;
                victim = i;
            }
        }
        if (victim == ROAR_INVALID_ID)
            break;
        roar_slab_rt_t* vrt = roar_slab_rt(st, victim);
        atomic_store_explicit(&vrt->base_atomic, NULL, memory_order_relaxed);
        atomic_thread_fence(memory_order_seq_cst);
        if (roar_slab_pin_sum(vrt) > 0u) {
            atomic_store_explicit(&vrt->base_atomic, vrt->base, memory_order_release);
            vrt->lru_tick = ++st->lru_clock;
            if (++busy_skips > sc)
                break;
            continue;
        }
        roar_slab_info_t* si = roar_slab_info(st, victim);
        if ((si->flags & ROAR_SLAB_DIRTY) != 0u) {
            roar_sys_bg_writeback(vrt->fd, vrt->base, 0u, vrt->mapped_bytes);
            st->bg_hints++;
        }
        roar_clear_slab_clock_locked(st, victim);
        roar_sys_evict_cold(vrt->base, vrt->mapped_bytes, 1, 0);
        roar_sys_unmap(vrt->base, vrt->reserved_bytes);
        if (vrt->fd >= 0)
            close(vrt->fd);
        roar_mapped_sub(st, vrt->mapped_bytes);
        st->mapped_slab_count--;
        vrt->base = NULL;
        vrt->fd = -1;
        vrt->reserved_bytes = 0u;
        vrt->mapped_bytes = 0u;
        vrt->is_mapped = 0u;
        atomic_store_explicit(&vrt->ro_map, 0u, memory_order_relaxed);
    }
}

// Caller holds st->cache_mu
static int roar_slab_ensure_mapped_locked(roar_store_t* st, uint32_t slab_id, int need_rw)
{
    if (slab_id >= st->live_hdr.slab_count)
        return ROAR_ERR_INVALID;
    roar_slab_info_t* si = roar_slab_info(st, slab_id);
    roar_slab_rt_t* rt = roar_slab_rt(st, slab_id);
    if (rt->is_mapped) {
        if (need_rw && rt->read_only_map) {
            if (st->read_only)
                return ROAR_ERR_RDONLY;
            atomic_store_explicit(&rt->base_atomic, NULL, memory_order_relaxed);
            atomic_thread_fence(memory_order_seq_cst);
            if (roar_slab_pin_sum(rt) > 0u) {
                atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
                return ROAR_ERR_BUSY;
            }
            roar_sys_unmap(rt->base, rt->reserved_bytes);
            roar_mapped_sub(st, rt->mapped_bytes);
            st->mapped_slab_count--;
            rt->base = NULL;
            rt->is_mapped = 0u;
            atomic_store_explicit(&rt->ro_map, 0u, memory_order_relaxed);
            if (rt->fd >= 0) {
                close(rt->fd);
                rt->fd = -1;
            }
        } else {
            rt->lru_tick = ++st->lru_clock;
            return ROAR_OK;
        }
    }
    if (!st->is_disk)
        return ROAR_ERR_CORRUPT;

    roar_evict_lru_slabs_locked(st, slab_id);

    char spath[PATH_MAX];
    int rc = roar_slab_path(st->dir_path, slab_id, spath);
    if (rc != ROAR_OK)
        return rc;
    int map_ro = (st->read_only || (!need_rw && (si->flags & ROAR_SLAB_SEALED) != 0u)) ? 1 : 0;
    int fd = open(spath, (map_ro ? O_RDONLY : O_RDWR) | O_CLOEXEC, 0644);
    if (fd < 0)
        return ROAR_ERR_IO;
    size_t cbytes = si->committed_bytes;
    struct stat sst;
    if (cbytes > ROAR_SLAB_BYTES || fstat(fd, &sst) != 0 || sst.st_size < (off_t)cbytes) {
        close(fd);
        return ROAR_ERR_CORRUPT;
    }
    uint8_t* base = (uint8_t*)roar_sys_map_file_reserve(fd, cbytes, ROAR_SLAB_BYTES, map_ro);
    if (!base) {
        close(fd);
        return ROAR_ERR_IO;
    }
    roar_sys_advise_random(fd, base, cbytes);
    if (map_ro && cbytes >= (2u * 1024u * 1024u))
        roar_sys_advise_hugepage(base, cbytes, 1);
    rt->fd = fd;
    rt->base = base;
    rt->reserved_bytes = ROAR_SLAB_BYTES;
    rt->mapped_bytes = cbytes;
    rt->is_heap = 0u;
    rt->is_mapped = 1u;
    rt->read_only_map = (uint8_t)map_ro;
    rt->lru_tick = ++st->lru_clock;
    atomic_store_explicit(&rt->ro_map, (uint32_t)map_ro, memory_order_relaxed);
    atomic_store_explicit(&rt->base_atomic, base, memory_order_release);
    roar_mapped_add(st, cbytes);
    st->mapped_slab_count++;
    return ROAR_OK;
}

static int roar_validate_opts(const roar_opts_t* opts, uint32_t* out_ps, uint32_t* out_mps, uint64_t* out_max_res)
{
    uint32_t ps = (opts && opts->partition_size != 0u) ? opts->partition_size : ROAR_DEFAULT_PART_SIZE;
    if (!roar_is_pow2_u32(ps) || ps < ROAR_MIN_PART_SIZE || ps > ROAR_MAX_PART_SIZE)
        return ROAR_ERR_INVALID;
    uint32_t mps = (opts && opts->meta_partition_size != 0u) ? opts->meta_partition_size : ROAR_DEFAULT_META_PART_SIZE;
    if (!roar_is_pow2_u32(mps) || mps < ROAR_MIN_META_PART_SIZE || mps > ROAR_MAX_META_PART_SIZE)
        return ROAR_ERR_INVALID;
    uint64_t mr = (opts && opts->max_resident_bytes != 0u) ? opts->max_resident_bytes : ROAR_DEFAULT_MAX_RESIDENT;
    if (mr < ps)
        mr = ps;
    if (opts && opts->read_only && (!opts->path || !opts->path[0]))
        return ROAR_ERR_INVALID;
    *out_ps = ps;
    *out_mps = mps;
    *out_max_res = mr;
    return ROAR_OK;
}

static void roar_store_destroy_fields(roar_store_t* st)
{
    if (!st)
        return;
    roar_slab_rt_t** scs = atomic_load_explicit(&st->slab_chunks, memory_order_relaxed);
    if (scs) {
        for (uint32_t c = 0u; c < st->slab_chunks_cnt; c++) {
            roar_slab_rt_t* ch = scs[c];
            if (!ch)
                continue;
            for (uint32_t i = 0u; i < ROAR_SLAB_CHUNK_SIZE; i++) {
                roar_slab_rt_t* rt = &ch[i];
                if (rt->is_mapped && rt->base) {
                    if (rt->is_heap)
                        free(rt->base);
                    else
                        roar_sys_unmap(rt->base, rt->reserved_bytes);
                }
                if (rt->fd >= 0)
                    close(rt->fd);
                free(rt->slot_part_id);
            }
            free(ch);
        }
        free(scs);
    }
    roar_rwlock_t** lcs = atomic_load_explicit(&st->part_lock_chunks, memory_order_relaxed);
    if (lcs) {
        for (uint32_t c = 0u; c < st->part_rt_chunks_cnt; c++)
            free(lcs[c]);
        free(lcs);
    }
    _Atomic uint8_t** ccs = atomic_load_explicit(&st->part_clock_chunks, memory_order_relaxed);
    if (ccs) {
        for (uint32_t c = 0u; c < st->part_rt_chunks_cnt; c++)
            free(ccs[c]);
        free(ccs);
    }
    if (st->idx_base)
        roar_sys_unmap(st->idx_base, st->idx_reserved);
    if (st->idx_fd >= 0)
        close(st->idx_fd);
    if (st->meta_base)
        roar_sys_unmap(st->meta_base, st->meta_reserved);
    if (st->meta_fd >= 0) {
        roar_sys_unlock_fd(st->meta_fd);
        close(st->meta_fd);
    }
    free(atomic_load_explicit(&st->part_blks, memory_order_relaxed));
    free(atomic_load_explicit(&st->slab_blks, memory_order_relaxed));
    for (uint32_t i = 0u; i < st->nretired; i++)
        free(st->retired_ptrs[i]);
    free(st->retired_ptrs);
    free(st->slab_blk_dir);
    free(st->slab_blk_dirty);
    free(st->part_blk_dir);
    free(st->part_blk_dirty);
    free(st->idx_blk_dir);
    free(st->idx_blk_dirty);
    free(st->dir_blk_phys);
    free(st->dir_path);
    pthread_mutex_destroy(&st->cache_mu);
    free(st);
}

int roar_store_create(roar_kind_t kind, const roar_opts_t* opts, roar_store_t** out)
{
    if (!out)
        return ROAR_ERR_INVALID;
    *out = NULL;
    uint32_t ps = 0u, mps = 0u;
    uint64_t mr = 0u;
    int rc = roar_validate_opts(opts, &ps, &mps, &mr);
    if (rc != ROAR_OK)
        return rc;
    if (opts && opts->read_only)
        return ROAR_ERR_RDONLY;

    roar_store_t* st = (roar_store_t*)roar_alloc_aligned64(sizeof(*st));
    if (!st)
        return ROAR_ERR_OOM;
    st->active_hdr = &st->live_hdr;
    atomic_init(&st->part_blks, NULL);
    atomic_init(&st->slab_blks, NULL);
    atomic_init(&st->slab_chunks, NULL);
    atomic_init(&st->part_lock_chunks, NULL);
    atomic_init(&st->part_clock_chunks, NULL);
    atomic_init(&st->slabs_rt_cap, 0u);
    atomic_init(&st->part_locks_cap, 0u);
    atomic_init(&st->closed, 0u);
    st->kind = kind;
    st->meta_fd = -1;
    st->idx_fd = -1;
    st->part_size = ps;
    st->part_shift = (uint8_t)__builtin_ctz(ps);
    st->meta_part_size = mps;
    uint32_t parts_per_blk = mps / (uint32_t)sizeof(roar_part_entry_t);
    uint32_t slabs_per_blk = mps / (uint32_t)sizeof(roar_slab_info_t);
    st->part_blk_shift = (uint8_t)__builtin_ctz(parts_per_blk);
    st->part_blk_mask = parts_per_blk - 1u;
    st->slab_blk_shift = (uint32_t)__builtin_ctz(slabs_per_blk);
    st->slab_blk_mask = slabs_per_blk - 1u;
    st->slots_per_slab = ROAR_SLAB_BYTES / ps;
    st->max_resident_bytes = mr;
    st->is_disk = (opts && opts->path && opts->path[0]) ? 1u : 0u;
    st->preload = (opts && opts->preload) ? 1u : 0u;
    roar_rwlock_init(&st->store_lock);
    pthread_mutex_init(&st->cache_mu, NULL);
    atomic_init(&st->resident_bytes_est, 0u);
    atomic_init(&st->write_gen, 0u);

    st->meta_reserved = ROAR_META_RESERVE_BYTES;
    st->idx_reserved = ROAR_IDX_RESERVE_BYTES;
    // Block 0 (A/B superblock + dir) + Block 1 (SLAB 0) + Block 2 (PART 0)
    size_t init_meta = (size_t)mps * 3u;

    if (st->is_disk && opts && opts->path) {
        st->dir_path = strdup(opts->path);
        if (!st->dir_path) {
            rc = ROAR_ERR_OOM;
            goto fail;
        }
        rc = roar_sys_mkdir_p(st->dir_path);
        if (rc != ROAR_OK)
            goto fail;
        char mpath[PATH_MAX];
        rc = roar_build_path(st->dir_path, "meta.mds", mpath);
        if (rc != ROAR_OK)
            goto fail;
        st->meta_fd = open(mpath, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (st->meta_fd < 0) {
            rc = ROAR_ERR_IO;
            goto fail;
        }
        rc = roar_sys_lock_fd(st->meta_fd, 0);
        if (rc != ROAR_OK)
            goto fail;
        if (ftruncate(st->meta_fd, 0) != 0) {
            rc = ROAR_ERR_IO;
            goto fail;
        }
        // Remove any stale idx.mds if recreating in an existing empty/reused directory
        char ipath[PATH_MAX];
        if (roar_build_path(st->dir_path, "idx.mds", ipath) == ROAR_OK)
            (void)unlink(ipath);
        rc = roar_sys_prealloc_extend(st->meta_fd, 0u, init_meta);
        if (rc != ROAR_OK)
            goto fail;
        st->meta_base = (uint8_t*)roar_sys_map_file_reserve(st->meta_fd, init_meta, st->meta_reserved, 0);
        if (!st->meta_base) {
            rc = ROAR_ERR_IO;
            goto fail;
        }
        st->meta_committed = init_meta;
    } else {
        st->meta_base = (uint8_t*)roar_sys_map_anon_reserve(init_meta, st->meta_reserved);
        if (!st->meta_base) {
            rc = ROAR_ERR_OOM;
            goto fail;
        }
        st->meta_committed = init_meta;
    }

    rc = roar_ensure_rt_arrays(st, 16u, 64u);
    if (rc != ROAR_OK)
        goto fail;

    roar_meta_hdr_t* h = &st->live_hdr;
    memset(h, 0, sizeof(*h));
    memcpy(h->magic, ROAR_MAGIC, 8);
    h->format_version = ROAR_FORMAT_VERSION;
    h->ds_kind = (uint32_t)kind;
    h->endian_tag = ROAR_ENDIAN_TAG;
    h->internal_page_size = ROAR_PAGE_SIZE;
    h->partition_size = ps;
    h->meta_partition_size = mps;
    h->slab_bytes = ROAR_SLAB_BYTES;
    h->flags = st->is_disk ? ROAR_HDR_DIRTY : 0u;
    h->meta_blk_count = 1u;
    h->free_part_head = ROAR_INVALID_ID;
    st->active_slot = 0u;

    rc = roar_add_slab_meta_blk(st);
    if (rc != ROAR_OK)
        goto fail;
    rc = roar_add_part_meta_blk(st);
    if (rc != ROAR_OK)
        goto fail;
    rc = roar_flush_meta_blocks(st, 0, 0, 0, NULL, NULL);
    if (rc != ROAR_OK)
        goto fail;

    *out = st;
    return ROAR_OK;

fail:
    roar_store_destroy_fields(st);
    return rc;
}

static int roar_verify_part_crcs(roar_store_t* st, int skip_dirty)
{
    uint32_t pc = st->live_hdr.part_count;
    int rc = ROAR_OK;
    pthread_mutex_lock(&st->cache_mu);
    for (uint32_t p = 0u; p < pc; p++) {
        const roar_part_entry_t* pe = roar_part_info_const(st, p);
        if ((pe->flags & ROAR_PART_FREE) != 0u)
            continue;
        if (skip_dirty && (pe->flags & ROAR_PART_DIRTY) != 0u)
            continue;
        uint32_t sid = ROAR_UNPACK_SLAB_ID(pe->slab_slot);
        uint32_t slot = ROAR_UNPACK_SLOT_IDX(pe->slab_slot);
        rc = roar_slab_ensure_mapped_locked(st, sid, 0);
        if (rc != ROAR_OK)
            break;
        size_t poff = (size_t)slot * st->part_size;
        size_t clen = roar_part_crc_len(st, pe);
        roar_slab_rt_t* rt = roar_slab_rt(st, sid);
        if (poff + st->part_size > rt->mapped_bytes) {
            rc = ROAR_ERR_CORRUPT;
            break;
        }
        if (roar_crc32c(rt->base + poff, clen) != pe->data_crc32c) {
            rc = ROAR_ERR_CORRUPT;
            break;
        }
    }
    pthread_mutex_unlock(&st->cache_mu);
    return rc;
}

static int roar_open_load_directory(roar_store_t* st, int ro)
{
    const roar_meta_hdr_t* h = &st->live_hdr;
    uint32_t mps = st->meta_part_size;
    uint32_t c0 = roar_dir0_cap(mps);
    uint32_t cx = roar_dirx_cap(mps);

    // 1. Walk overflow directory chain with cycle protection
    uint8_t* blk_seen = (uint8_t*)calloc((size_t)h->meta_blk_count, 1u);
    if (!blk_seen)
        return ROAR_ERR_OOM;
    blk_seen[0] = 1u;
    uint32_t cur_d = h->dir_ext_head;
    while (cur_d != 0u) {
        if (cur_d >= h->meta_blk_count || blk_seen[cur_d]) {
            free(blk_seen);
            return ROAR_ERR_CORRUPT;
        }
        blk_seen[cur_d] = 1u;
        const roar_mblk_dir_hdr_t* dh = (const roar_mblk_dir_hdr_t*)(const void*)(st->meta_base + (size_t)cur_d * mps);
        if (dh->magic != ROAR_MBLK_DIR_MAGIC || dh->count > cx) {
            free(blk_seen);
            return ROAR_ERR_CORRUPT;
        }
        if (st->dir_blks_cnt == st->dir_blks_cap) {
            uint32_t nc = st->dir_blks_cap ? (st->dir_blks_cap << 1) : 4u;
            uint32_t* np = (uint32_t*)realloc(st->dir_blk_phys, (size_t)nc * sizeof(*np));
            if (!np) {
                free(blk_seen);
                return ROAR_ERR_OOM;
            }
            st->dir_blk_phys = np;
            st->dir_blks_cap = nc;
        }
        st->dir_blk_phys[st->dir_blks_cnt++] = cur_d;
        cur_d = dh->next_dir_blk;
    }

    uint32_t total_dir_cap = c0 + st->dir_blks_cnt * cx;
    if (h->dir_ent_count > total_dir_cap) {
        free(blk_seen);
        return ROAR_ERR_CORRUPT;
    }

    // 2. Verify unified dir_crc32c and count logical blocks per kind
    uint32_t dcrc = 0u;
    uint32_t n_slab_blks = 0u, n_part_blks = 0u, n_idx_blks = 0u;
    for (uint32_t i = 0u; i < h->dir_ent_count; i++) {
        const roar_mblk_ent_t* e = roar_dir_entry_at_const(st, i);
        if (!e) {
            free(blk_seen);
            return ROAR_ERR_CORRUPT;
        }
        dcrc = roar_crc32c_update(dcrc, e, sizeof(*e));
        uint32_t kind = roar_mblk_kind(e->kind_seq);
        if (kind == ROAR_MBLK_SLAB)
            n_slab_blks++;
        else if (kind == ROAR_MBLK_PART)
            n_part_blks++;
        else if (kind == ROAR_MBLK_IDX)
            n_idx_blks++;
        else {
            free(blk_seen);
            return ROAR_ERR_CORRUPT;
        }
    }
    if (dcrc != h->dir_crc32c || n_slab_blks == 0u || n_part_blks == 0u || n_idx_blks != h->idx_blk_count) {
        free(blk_seen);
        return ROAR_ERR_CORRUPT;
    }

    uint32_t slabs_per_blk = mps / (uint32_t)sizeof(roar_slab_info_t);
    uint32_t parts_per_blk = mps / (uint32_t)sizeof(roar_part_entry_t);
    if ((uint64_t)n_slab_blks * slabs_per_blk != (uint64_t)h->slab_cap
        || (uint64_t)n_part_blks * parts_per_blk != (uint64_t)h->part_cap) {
        free(blk_seen);
        return ROAR_ERR_CORRUPT;
    }

    // 3. Allocate block pointer arrays and optionally map idx.mds
    roar_slab_info_t** sblks = (roar_slab_info_t**)calloc((size_t)n_slab_blks, sizeof(*sblks));
    st->slab_blk_dir = (uint32_t*)calloc((size_t)n_slab_blks, sizeof(uint32_t));
    st->slab_blk_dirty = (uint8_t*)calloc((size_t)n_slab_blks, 1u);
    roar_part_entry_t** pblks = (roar_part_entry_t**)calloc((size_t)n_part_blks, sizeof(*pblks));
    st->part_blk_dir = (uint32_t*)calloc((size_t)n_part_blks, sizeof(uint32_t));
    st->part_blk_dirty = (uint8_t*)calloc((size_t)n_part_blks, 1u);
    if (!sblks || !st->slab_blk_dir || !st->slab_blk_dirty || !pblks || !st->part_blk_dir
        || !st->part_blk_dirty) {
        free(sblks);
        free(pblks);
        free(blk_seen);
        return ROAR_ERR_OOM;
    }
    atomic_store_explicit(&st->slab_blks, sblks, memory_order_release);
    atomic_store_explicit(&st->part_blks, pblks, memory_order_release);
    st->slab_blks_cnt = n_slab_blks;
    st->slab_blks_cap = n_slab_blks;
    st->part_blks_cnt = n_part_blks;
    st->part_blks_cap = n_part_blks;

    if (n_idx_blks > 0u) {
        st->idx_blk_dir = (uint32_t*)calloc((size_t)n_idx_blks, sizeof(uint32_t));
        st->idx_blk_dirty = (uint8_t*)calloc((size_t)n_idx_blks, 1u);
        if (!st->idx_blk_dir || !st->idx_blk_dirty) {
            free(blk_seen);
            return ROAR_ERR_OOM;
        }
        st->idx_blks_cap = n_idx_blks;
        char ipath[PATH_MAX];
        if (roar_build_path(st->dir_path, "idx.mds", ipath) != ROAR_OK) {
            free(blk_seen);
            return ROAR_ERR_CORRUPT;
        }
        st->idx_fd = open(ipath, (ro ? O_RDONLY : O_RDWR) | O_CLOEXEC);
        if (st->idx_fd < 0) {
            free(blk_seen);
            return ROAR_ERR_CORRUPT;
        }
        struct stat ist;
        size_t expect_idx = (size_t)n_idx_blks * mps;
        if (fstat(st->idx_fd, &ist) != 0 || (uint64_t)ist.st_size != (uint64_t)expect_idx
            || expect_idx > st->idx_reserved) {
            free(blk_seen);
            return ROAR_ERR_CORRUPT;
        }
        st->idx_base = (uint8_t*)roar_sys_map_file_reserve(st->idx_fd, expect_idx, st->idx_reserved, ro);
        if (!st->idx_base) {
            free(blk_seen);
            return ROAR_ERR_IO;
        }
        st->idx_committed = expect_idx;
    }

    uint8_t* idx_seen = n_idx_blks ? (uint8_t*)calloc((size_t)n_idx_blks, 1u) : NULL;
    if (n_idx_blks && !idx_seen) {
        free(blk_seen);
        return ROAR_ERR_OOM;
    }

    // 4. Bind and CRC-verify every SLAB, PART, and IDX block
    int rc = ROAR_OK;
    for (uint32_t i = 0u; i < h->dir_ent_count; i++) {
        const roar_mblk_ent_t* e = roar_dir_entry_at_const(st, i);
        uint32_t kind = roar_mblk_kind(e->kind_seq);
        uint32_t seq = roar_mblk_seq(e->kind_seq);
        if (e->used_len > mps) {
            rc = ROAR_ERR_CORRUPT;
            break;
        }
        if (kind == ROAR_MBLK_SLAB) {
            if (seq >= n_slab_blks || e->phys_blk == 0u || e->phys_blk >= h->meta_blk_count || blk_seen[e->phys_blk]
                || sblks[seq] != NULL) {
                rc = ROAR_ERR_CORRUPT;
                break;
            }
            blk_seen[e->phys_blk] = 1u;
            uint32_t start = seq * slabs_per_blk;
            uint32_t cnt = (h->slab_count > start) ? (h->slab_count - start) : 0u;
            if (cnt > slabs_per_blk)
                cnt = slabs_per_blk;
            uint32_t exp_u = cnt * (uint32_t)sizeof(roar_slab_info_t);
            uint32_t clen = roar_meta_blk_crc_len(mps, exp_u);
            const uint8_t* ptr = st->meta_base + (size_t)e->phys_blk * mps;
            if (e->used_len != exp_u || (clen ? roar_crc32c(ptr, clen) : 0u) != e->crc32c) {
                rc = ROAR_ERR_CORRUPT;
                break;
            }
            sblks[seq] = (roar_slab_info_t*)(void*)(st->meta_base + (size_t)e->phys_blk * mps);
            if (seq == 0u)
                st->slab_blk0 = sblks[0];
            st->slab_blk_dir[seq] = i;
        } else if (kind == ROAR_MBLK_PART) {
            if (seq >= n_part_blks || e->phys_blk == 0u || e->phys_blk >= h->meta_blk_count || blk_seen[e->phys_blk]
                || pblks[seq] != NULL) {
                rc = ROAR_ERR_CORRUPT;
                break;
            }
            blk_seen[e->phys_blk] = 1u;
            uint32_t start = seq * parts_per_blk;
            uint32_t cnt = (h->part_count > start) ? (h->part_count - start) : 0u;
            if (cnt > parts_per_blk)
                cnt = parts_per_blk;
            uint32_t exp_u = cnt * (uint32_t)sizeof(roar_part_entry_t);
            uint32_t clen = roar_meta_blk_crc_len(mps, exp_u);
            const uint8_t* ptr = st->meta_base + (size_t)e->phys_blk * mps;
            if (e->used_len != exp_u || (clen ? roar_crc32c(ptr, clen) : 0u) != e->crc32c) {
                rc = ROAR_ERR_CORRUPT;
                break;
            }
            pblks[seq] = (roar_part_entry_t*)(void*)(st->meta_base + (size_t)e->phys_blk * mps);
            if (seq == 0u)
                st->part_blk0 = pblks[0];
            st->part_blk_dir[seq] = i;
        } else {
            if (seq >= n_idx_blks || e->phys_blk != seq || idx_seen[seq]) {
                rc = ROAR_ERR_CORRUPT;
                break;
            }
            idx_seen[seq] = 1u;
            size_t off = (size_t)seq * mps;
            size_t rem = (h->routing_bytes > off) ? (size_t)(h->routing_bytes - off) : 0u;
            uint32_t exp_u = (rem > mps) ? mps : (uint32_t)rem;
            uint32_t clen = roar_meta_blk_crc_len(mps, exp_u);
            if (e->used_len != exp_u || (clen ? roar_crc32c(st->idx_base + off, clen) : 0u) != e->crc32c) {
                rc = ROAR_ERR_CORRUPT;
                break;
            }
            st->idx_blk_dir[seq] = i;
        }
    }
    free(idx_seen);
    free(blk_seen);
    if (rc != ROAR_OK)
        return rc;

    for (uint32_t b = 0u; b < n_slab_blks; b++) {
        if (!sblks[b])
            return ROAR_ERR_CORRUPT;
    }
    for (uint32_t b = 0u; b < n_part_blks; b++) {
        if (!pblks[b])
            return ROAR_ERR_CORRUPT;
    }
    return ROAR_OK;
}

static int roar_verify_tables_integrity(const roar_store_t* st)
{
    const roar_meta_hdr_t* h = &st->live_hdr;
    const uint32_t sc = h->slab_count;
    const uint32_t pc = h->part_count;
    uint32_t slots_per_slab = ROAR_SLAB_BYTES / h->partition_size;
    for (uint32_t s = 0u; s < sc; s++) {
        const roar_slab_info_t* si = roar_slab_info_const(st, s);
        if (si->committed_bytes > ROAR_SLAB_BYTES || si->committed_slots > slots_per_slab
            || si->live_slots > si->committed_slots
            || (uint64_t)si->committed_slots * h->partition_size != (uint64_t)si->committed_bytes)
            return ROAR_ERR_CORRUPT;
    }
    uint32_t* live_cnt = NULL;
    uint64_t (*slot_seen)[ROAR_SLAB_DIRTY_WORDS] = NULL;
    if (sc > 0u) {
        live_cnt = (uint32_t*)calloc((size_t)sc, sizeof(uint32_t));
        slot_seen = (uint64_t (*)[ROAR_SLAB_DIRTY_WORDS])calloc((size_t)sc, sizeof(*slot_seen));
        if (!live_cnt || !slot_seen) {
            free(live_cnt);
            free(slot_seen);
            return ROAR_ERR_OOM;
        }
    }
    int rc = ROAR_OK;
    for (uint32_t p = 0u; p < pc; p++) {
        const roar_part_entry_t* pe = roar_part_info_const(st, p);
        if ((pe->flags & ROAR_PART_FREE) != 0u) {
            if (pe->item_count != ROAR_INVALID_ID && pe->item_count >= pc) {
                rc = ROAR_ERR_CORRUPT;
                break;
            }
            continue;
        }
        if (pe->part_id != p) {
            rc = ROAR_ERR_CORRUPT;
            break;
        }
        uint32_t sid = ROAR_UNPACK_SLAB_ID(pe->slab_slot);
        uint32_t slot = ROAR_UNPACK_SLOT_IDX(pe->slab_slot);
        if (sid >= sc || !slot_seen || !live_cnt) {
            rc = ROAR_ERR_CORRUPT;
            break;
        }
        const roar_slab_info_t* si = roar_slab_info_const(st, sid);
        if ((si->flags & ROAR_SLAB_LIVE) == 0u || slot >= si->committed_slots) {
            rc = ROAR_ERR_CORRUPT;
            break;
        }
        uint64_t bit = 1ull << (slot & 63u);
        if ((slot_seen[sid][slot >> 6] & bit) != 0u) {
            rc = ROAR_ERR_CORRUPT;
            break;
        }
        slot_seen[sid][slot >> 6] |= bit;
        live_cnt[sid]++;
    }
    if (rc == ROAR_OK && live_cnt) {
        for (uint32_t s = 0u; s < sc; s++) {
            const roar_slab_info_t* si = roar_slab_info_const(st, s);
            uint32_t expect = ((si->flags & ROAR_SLAB_LIVE) != 0u) ? si->live_slots : 0u;
            if (live_cnt[s] != expect) {
                rc = ROAR_ERR_CORRUPT;
                break;
            }
        }
    }
    free(live_cnt);
    free(slot_seen);
    return rc;
}

int roar_store_open(roar_kind_t kind, const roar_opts_t* opts, roar_store_t** out)
{
    if (!out || !opts || !opts->path || !opts->path[0])
        return ROAR_ERR_INVALID;
    *out = NULL;
    uint64_t mr = opts->max_resident_bytes ? opts->max_resident_bytes : ROAR_DEFAULT_MAX_RESIDENT;
    int ro = opts->read_only ? 1 : 0;

    roar_store_t* st = (roar_store_t*)roar_alloc_aligned64(sizeof(*st));
    if (!st)
        return ROAR_ERR_OOM;
    st->active_hdr = &st->live_hdr;
    atomic_init(&st->part_blks, NULL);
    atomic_init(&st->slab_blks, NULL);
    atomic_init(&st->slab_chunks, NULL);
    atomic_init(&st->part_lock_chunks, NULL);
    atomic_init(&st->part_clock_chunks, NULL);
    atomic_init(&st->slabs_rt_cap, 0u);
    atomic_init(&st->part_locks_cap, 0u);
    atomic_init(&st->closed, 0u);
    st->kind = kind;
    st->meta_fd = -1;
    st->idx_fd = -1;
    st->is_disk = 1u;
    st->read_only = (uint8_t)ro;
    st->preload = opts->preload ? 1u : 0u;
    st->max_resident_bytes = mr;
    st->meta_reserved = ROAR_META_RESERVE_BYTES;
    st->idx_reserved = ROAR_IDX_RESERVE_BYTES;
    roar_rwlock_init(&st->store_lock);
    pthread_mutex_init(&st->cache_mu, NULL);
    atomic_init(&st->resident_bytes_est, 0u);
    atomic_init(&st->write_gen, 0u);

    st->dir_path = strdup(opts->path);
    int rc = ROAR_OK;
    if (!st->dir_path) {
        rc = ROAR_ERR_OOM;
        goto fail;
    }
    char mpath[PATH_MAX];
    rc = roar_build_path(st->dir_path, "meta.mds", mpath);
    if (rc != ROAR_OK)
        goto fail;

    st->meta_fd = open(mpath, (ro ? O_RDONLY : O_RDWR) | O_CLOEXEC);
    if (st->meta_fd < 0) {
        rc = (errno == ENOENT) ? ROAR_ERR_NOTFOUND : ROAR_ERR_IO;
        goto fail;
    }
    rc = roar_sys_lock_fd(st->meta_fd, ro);
    if (rc != ROAR_OK)
        goto fail;

    struct stat mst;
    if (fstat(st->meta_fd, &mst) != 0 || mst.st_size < (off_t)ROAR_MIN_META_PART_SIZE
        || (uint64_t)mst.st_size > ROAR_META_RESERVE_BYTES
        || ((uint64_t)mst.st_size & (ROAR_MIN_META_PART_SIZE - 1u)) != 0u) {
        rc = ROAR_ERR_CORRUPT;
        goto fail;
    }
    st->meta_committed = (size_t)mst.st_size;
    st->meta_base = (uint8_t*)roar_sys_map_file_reserve(st->meta_fd, st->meta_committed, st->meta_reserved, ro);
    if (!st->meta_base) {
        rc = ROAR_ERR_IO;
        goto fail;
    }

    // Atomic A/B superblock selection: pick valid slot with highest clean_gen (prefer DIRTY on tie)
    const roar_meta_hdr_t* s0 = roar_disk_slot_const(st, 0u);
    const roar_meta_hdr_t* s1 = roar_disk_slot_const(st, 1u);
    int ok0 = roar_validate_superblock(s0, kind, st->meta_committed);
    int ok1 = roar_validate_superblock(s1, kind, st->meta_committed);
    if (!ok0 && !ok1) {
        rc = ROAR_ERR_CORRUPT;
        goto fail;
    }
    uint32_t win = 0u;
    if (ok0 && ok1) {
        if (s1->clean_gen > s0->clean_gen)
            win = 1u;
        else if (s1->clean_gen == s0->clean_gen && (s1->flags & ROAR_HDR_DIRTY) != 0u)
            win = 1u;
    } else if (ok1) {
        win = 1u;
    }
    const roar_meta_hdr_t* h = win ? s1 : s0;
    if ((h->flags & ROAR_HDR_DIRTY) != 0u) {
        rc = ROAR_ERR_DIRTY;
        goto fail;
    }
    if (opts->partition_size != 0u && opts->partition_size != h->partition_size) {
        rc = ROAR_ERR_INVALID;
        goto fail;
    }
    if (opts->meta_partition_size != 0u && opts->meta_partition_size != h->meta_partition_size) {
        rc = ROAR_ERR_INVALID;
        goto fail;
    }

    memcpy(&st->live_hdr, h, sizeof(st->live_hdr));
    st->active_slot = (uint8_t)win;
    st->part_size = h->partition_size;
    st->part_shift = (uint8_t)__builtin_ctz(st->part_size);
    st->meta_part_size = h->meta_partition_size;
    uint32_t parts_per_blk = st->meta_part_size / (uint32_t)sizeof(roar_part_entry_t);
    uint32_t slabs_per_blk = st->meta_part_size / (uint32_t)sizeof(roar_slab_info_t);
    st->part_blk_shift = (uint8_t)__builtin_ctz(parts_per_blk);
    st->part_blk_mask = parts_per_blk - 1u;
    st->slab_blk_shift = (uint32_t)__builtin_ctz(slabs_per_blk);
    st->slab_blk_mask = slabs_per_blk - 1u;
    st->slots_per_slab = ROAR_SLAB_BYTES / st->part_size;
    if (st->max_resident_bytes < st->part_size)
        st->max_resident_bytes = st->part_size;

    rc = roar_open_load_directory(st, ro);
    if (rc != ROAR_OK)
        goto fail;
    rc = roar_verify_tables_integrity(st);
    if (rc != ROAR_OK)
        goto fail;
    uint32_t init_slabs = (h->slab_count > 16u) ? h->slab_count : 16u;
    uint32_t init_parts = (h->part_count > 64u) ? h->part_count : 64u;
    rc = roar_ensure_rt_arrays(st, init_slabs, init_parts);
    if (rc != ROAR_OK)
        goto fail;

    // Bind live slot->part_id maps for O(dirty_parts) persist
    for (uint32_t p = 0u; p < st->live_hdr.part_count; p++) {
        const roar_part_entry_t* pe = roar_part_info_const(st, p);
        if ((pe->flags & ROAR_PART_FREE) != 0u)
            continue;
        uint32_t sid = ROAR_UNPACK_SLAB_ID(pe->slab_slot);
        uint32_t slot = ROAR_UNPACK_SLOT_IDX(pe->slab_slot);
        roar_slab_rt_t* rt = roar_slab_rt(st, sid);
        rc = roar_slab_ensure_slot_map(st, rt);
        if (rc != ROAR_OK)
            goto fail;
        rt->slot_part_id[slot] = p;
    }

    rc = roar_verify_part_crcs(st, 0);
    if (rc != ROAR_OK)
        goto fail;

    if (st->preload) {
        (void)roar_sys_preload(st->meta_fd, st->meta_base, st->meta_committed, !ro);
        if (st->idx_base && st->idx_committed > 0u)
            (void)roar_sys_preload(st->idx_fd, st->idx_base, st->idx_committed, !ro);
        uint64_t budget = st->max_resident_bytes;
        pthread_mutex_lock(&st->cache_mu);
        for (uint32_t i = 0u; i < st->live_hdr.slab_count && budget > 0u; i++) {
            const roar_slab_info_t* si = roar_slab_info_const(st, i);
            if ((si->flags & ROAR_SLAB_LIVE) == 0u || si->committed_bytes == 0u)
                continue;
            if (roar_slab_ensure_mapped_locked(st, i, 0) == ROAR_OK) {
                roar_slab_rt_t* rt = roar_slab_rt(st, i);
                size_t len = rt->mapped_bytes;
                if (len > budget)
                    len = (size_t)budget;
                (void)roar_sys_preload(rt->fd, rt->base, len, 0);
                budget -= len;
            }
        }
        pthread_mutex_unlock(&st->cache_mu);
    }

    *out = st;
    return ROAR_OK;

fail:
    roar_store_destroy_fields(st);
    return rc;
}

static int roar_recompute_dirty_crcs(roar_store_t* st)
{
    uint32_t sc = st->live_hdr.slab_count;
    int rc = ROAR_OK;
    pthread_mutex_lock(&st->cache_mu);
    for (uint32_t s = 0u; s < sc; s++) {
        roar_slab_info_t* si = roar_slab_info(st, s);
        if ((si->flags & ROAR_SLAB_LIVE) == 0u || (si->flags & ROAR_SLAB_DIRTY) == 0u)
            continue;
        int mrc = roar_slab_ensure_mapped_locked(st, s, 0);
        if (mrc != ROAR_OK) {
            if (rc == ROAR_OK)
                rc = mrc;
            continue;
        }
        roar_slab_rt_t* rt = roar_slab_rt(st, s);
        for (uint32_t w = 0u; w < ROAR_SLAB_DIRTY_WORDS; w++) {
            uint64_t bits = rt->dirty_slots[w];
            while (bits != 0u) {
                uint32_t b = (uint32_t)__builtin_ctzll(bits);
                bits &= bits - 1u;
                uint32_t slot = (w << 6) | b;
                uint32_t pid = (rt->slot_part_id && slot < rt->slot_part_cap) ? rt->slot_part_id[slot] : ROAR_INVALID_ID;
                if (pid == ROAR_INVALID_ID || pid >= st->live_hdr.part_count)
                    continue;
                roar_part_entry_t* pe = roar_part_info(st, pid);
                if ((pe->flags & ROAR_PART_FREE) != 0u)
                    continue;
                size_t poff = (size_t)slot * st->part_size;
                pe->data_crc32c = roar_crc32c(rt->base + poff, roar_part_crc_len(st, pe));
                pe->flags &= ~ROAR_PART_DIRTY;
                roar_mark_part_blk_dirty(st, pid);
            }
            rt->dirty_slots[w] = 0u;
        }
        uint32_t scrc = 0u;
        uint32_t cslots = si->committed_slots;
        const uint32_t* spid = rt->slot_part_id;
        uint32_t spcap = rt->slot_part_cap;
        uint32_t pcnt = st->live_hdr.part_count;
        for (uint32_t slot = 0u; slot < cslots; slot++) {
            uint32_t pid = (spid && slot < spcap) ? spid[slot] : ROAR_INVALID_ID;
            if (pid == ROAR_INVALID_ID || pid >= pcnt)
                continue;
            const roar_part_entry_t* pe = roar_part_info_const(st, pid);
            if ((pe->flags & ROAR_PART_FREE) == 0u)
                scrc = roar_crc32c_update(scrc, &pe->data_crc32c, sizeof(uint32_t));
        }
        si->slab_crc32c = scrc;
        si->flags &= ~ROAR_SLAB_DIRTY;
        roar_mark_slab_blk_dirty(st, s);
    }
    pthread_mutex_unlock(&st->cache_mu);
    return rc;
}

static int roar_store_has_pending_dirty(const roar_store_t* st)
{
    if ((st->live_hdr.flags & ROAR_HDR_DIRTY) != 0u || st->part_dirty_all || st->idx_dirty_all)
        return 1;
    uint32_t sc = st->live_hdr.slab_count;
    for (uint32_t s = 0u; s < sc; s++) {
        const roar_slab_info_t* si = roar_slab_info_const(st, s);
        if ((si->flags & ROAR_SLAB_LIVE) != 0u && (si->flags & ROAR_SLAB_DIRTY) != 0u)
            return 1;
    }
    for (uint32_t b = 0u; b < st->slab_blks_cnt; b++) {
        if (st->slab_blk_dirty && st->slab_blk_dirty[b])
            return 1;
    }
    for (uint32_t b = 0u; b < st->part_blks_cnt; b++) {
        if (st->part_blk_dirty && st->part_blk_dirty[b])
            return 1;
    }
    for (uint32_t b = 0u; b < st->live_hdr.idx_blk_count; b++) {
        if (st->idx_blk_dirty && st->idx_blk_dirty[b])
            return 1;
    }
    return 0;
}

int roar_store_close(roar_store_t* st)
{
    if (!st)
        return ROAR_OK;
    if (!roar_rwlock_try_close(&st->store_lock))
        return ROAR_ERR_BUSY;
    atomic_store_explicit(&st->closed, 1u, memory_order_release);

    int close_rc = ROAR_OK;
    if (st->is_disk && !st->read_only && st->meta_base && roar_store_has_pending_dirty(st)) {
        close_rc = roar_recompute_dirty_crcs(st);
        int mrc = roar_flush_meta_blocks(st, close_rc == ROAR_OK ? 1 : 0, 0, 0, NULL, NULL);
        if (close_rc == ROAR_OK)
            close_rc = mrc;
        roar_sys_bg_writeback(st->meta_fd, st->meta_base, 0u, st->meta_committed);
        if (st->idx_fd >= 0 && st->idx_base && st->idx_committed > 0u)
            roar_sys_bg_writeback(st->idx_fd, st->idx_base, 0u, st->idx_committed);
    }

    if (st->slabs_c0) {
        uint32_t sc = st->live_hdr.slab_count;
        uint32_t cap = atomic_load_explicit(&st->slabs_rt_cap, memory_order_acquire);
        for (uint32_t i = 0u; i < sc && i < cap; i++) {
            roar_slab_rt_t* rt = roar_slab_rt(st, i);
            if (rt->is_mapped && rt->base && st->is_disk && !st->read_only)
                roar_sys_bg_writeback(rt->fd, rt->base, 0u, rt->mapped_bytes);
        }
    }

    roar_store_destroy_fields(st);
    return close_rc;
}

static void roar_idx_shrink_dir(roar_store_t* st, uint32_t keep_idx_blks)
{
    roar_meta_hdr_t* h = &st->live_hdr;
    // Compact directory entries in-place to remove IDX entries with seq >= keep_idx_blks
    uint32_t w = 0u;
    for (uint32_t r = 0u; r < h->dir_ent_count; r++) {
        const roar_mblk_ent_t* src = roar_dir_entry_at_const(st, r);
        uint32_t kind = roar_mblk_kind(src->kind_seq);
        uint32_t seq = roar_mblk_seq(src->kind_seq);
        if (kind == ROAR_MBLK_IDX && seq >= keep_idx_blks)
            continue;
        if (w != r)
            *roar_dir_entry_at(st, w) = *src;
        if (kind == ROAR_MBLK_SLAB && seq < st->slab_blks_cnt)
            st->slab_blk_dir[seq] = w;
        else if (kind == ROAR_MBLK_PART && seq < st->part_blks_cnt)
            st->part_blk_dir[seq] = w;
        else if (kind == ROAR_MBLK_IDX && seq < keep_idx_blks)
            st->idx_blk_dir[seq] = w;
        w++;
    }
    uint32_t c0 = roar_dir0_cap(st->meta_part_size);
    uint32_t cx = roar_dirx_cap(st->meta_part_size);
    for (uint32_t d = 0u; d < st->dir_blks_cnt; d++) {
        uint32_t base_i = c0 + d * cx;
        uint32_t cnt = (w > base_i) ? (w - base_i) : 0u;
        if (cnt > cx)
            cnt = cx;
        roar_mblk_dir_hdr_t* dh
            = (roar_mblk_dir_hdr_t*)(void*)(st->meta_base + (size_t)st->dir_blk_phys[d] * st->meta_part_size);
        dh->count = cnt;
    }
    h->dir_ent_count = w;
    h->idx_blk_count = keep_idx_blks;
}

int roar_store_routing_resize(roar_store_t* st, size_t new_bytes)
{
    if (!st)
        return ROAR_ERR_INVALID;
    if (st->read_only)
        return ROAR_ERR_RDONLY;
    if (new_bytes > st->idx_reserved)
        return ROAR_ERR_FULL;

    roar_meta_hdr_t* h = &st->live_hdr;
    uint32_t mps = st->meta_part_size;
    size_t old_bytes = (size_t)h->routing_bytes;
    uint32_t old_blks = h->idx_blk_count;
    uint32_t need_blks = new_bytes ? (uint32_t)((new_bytes + mps - 1u) / mps) : 0u;
    size_t need_commit = (size_t)need_blks * mps;

    if (need_blks == 0u) {
        if (old_blks > 0u)
            roar_idx_shrink_dir(st, 0u);
        if (st->idx_base) {
            roar_sys_unmap(st->idx_base, st->idx_reserved);
            st->idx_base = NULL;
            st->idx_committed = 0u;
        }
        if (st->idx_fd >= 0) {
            close(st->idx_fd);
            st->idx_fd = -1;
            if (st->is_disk && st->dir_path) {
                char ipath[PATH_MAX];
                if (roar_build_path(st->dir_path, "idx.mds", ipath) == ROAR_OK)
                    (void)unlink(ipath);
            }
        }
        h->routing_bytes = 0u;
        roar_mark_dirty_hdr_only(st);
        return ROAR_OK;
    }

    if (need_blks > st->idx_blks_cap) {
        uint32_t nc = st->idx_blks_cap ? st->idx_blks_cap : 4u;
        while (nc < need_blks)
            nc <<= 1;
        uint32_t* nd = (uint32_t*)realloc(st->idx_blk_dir, (size_t)nc * sizeof(*nd));
        if (!nd)
            return ROAR_ERR_OOM;
        st->idx_blk_dir = nd;
        uint8_t* nfl = (uint8_t*)realloc(st->idx_blk_dirty, (size_t)nc * sizeof(*nfl));
        if (!nfl)
            return ROAR_ERR_OOM;
        memset(nfl + st->idx_blks_cap, 0, (size_t)(nc - st->idx_blks_cap));
        st->idx_blk_dirty = nfl;
        st->idx_blks_cap = nc;
    }

    int created_idx = (!st->idx_base);
    size_t old_committed = st->idx_committed;
    if (!st->idx_base) {
        if (st->is_disk) {
            char ipath[PATH_MAX];
            int rc = roar_build_path(st->dir_path, "idx.mds", ipath);
            if (rc != ROAR_OK)
                return rc;
            int fd = open(ipath, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
            if (fd < 0)
                return ROAR_ERR_IO;
            rc = roar_sys_prealloc_extend(fd, 0u, need_commit);
            if (rc != ROAR_OK) {
                close(fd);
                (void)unlink(ipath);
                return rc;
            }
            uint8_t* base = (uint8_t*)roar_sys_map_file_reserve(fd, need_commit, st->idx_reserved, 0);
            if (!base) {
                close(fd);
                (void)unlink(ipath);
                return ROAR_ERR_IO;
            }
            st->idx_fd = fd;
            st->idx_base = base;
            st->idx_committed = need_commit;
        } else {
            uint8_t* base = (uint8_t*)roar_sys_map_anon_reserve(need_commit, st->idx_reserved);
            if (!base)
                return ROAR_ERR_OOM;
            st->idx_base = base;
            st->idx_committed = need_commit;
        }
    } else if (need_commit > st->idx_committed) {
        if (st->is_disk) {
            int rc = roar_sys_prealloc_extend(st->idx_fd, st->idx_committed, need_commit);
            if (rc != ROAR_OK)
                return rc;
            rc = roar_sys_map_file_grow(st->idx_base, st->idx_fd, st->idx_committed, need_commit, st->idx_reserved, 0);
            if (rc != ROAR_OK)
                return rc;
        } else {
            int rc = roar_sys_map_anon_grow(st->idx_base, st->idx_committed, need_commit, st->idx_reserved);
            if (rc != ROAR_OK)
                return rc;
        }
        st->idx_committed = need_commit;
    } else if (need_commit < st->idx_committed && st->is_disk && st->idx_fd >= 0) {
        if (ftruncate(st->idx_fd, (off_t)need_commit) != 0)
            return ROAR_ERR_IO;
        st->idx_committed = need_commit;
    }

    if (need_blks > old_blks) {
        for (uint32_t b = old_blks; b < need_blks; b++) {
            uint32_t didx = 0u;
            int rc = roar_dir_alloc_entry(st, ROAR_MBLK_IDX, b, b, &didx);
            if (rc != ROAR_OK) {
                roar_idx_shrink_dir(st, old_blks);
                if (created_idx) {
                    if (st->idx_base) {
                        roar_sys_unmap(st->idx_base, st->idx_reserved);
                        st->idx_base = NULL;
                    }
                    if (st->idx_fd >= 0) {
                        close(st->idx_fd);
                        st->idx_fd = -1;
                        if (st->is_disk && st->dir_path) {
                            char ipath[PATH_MAX];
                            if (roar_build_path(st->dir_path, "idx.mds", ipath) == ROAR_OK)
                                (void)unlink(ipath);
                        }
                    }
                    st->idx_committed = 0u;
                } else if (st->idx_committed > old_committed) {
                    if (st->is_disk && st->idx_fd >= 0) {
                        int trc = ftruncate(st->idx_fd, (off_t)old_committed);
                        (void)trc;
                    }
                    st->idx_committed = old_committed;
                }
                return rc;
            }
            st->idx_blk_dir[b] = didx;
            st->idx_blk_dirty[b] = 1u;
        }
        h->idx_blk_count = need_blks;
    } else if (need_blks < old_blks) {
        roar_idx_shrink_dir(st, need_blks);
    }

    if (new_bytes > old_bytes)
        memset(st->idx_base + old_bytes, 0, new_bytes - old_bytes);
    h->routing_bytes = new_bytes;
    st->idx_dirty_all = 1u;
    roar_mark_dirty_hdr_only(st);
    return ROAR_OK;
}

// Allocate one physical slot in an existing or newly created 64 MiB slab (caller holds cache_mu)
static int roar_slab_alloc_slot_locked(roar_store_t* st, uint32_t* out_slab_slot)
{
    roar_meta_hdr_t* h = &st->live_hdr;
    uint32_t sid = ROAR_INVALID_ID;
    for (uint32_t i = 0u; i < h->slab_count; i++) {
        const roar_slab_info_t* si = roar_slab_info_const(st, i);
        roar_slab_rt_t* rt = roar_slab_rt(st, i);
        if ((si->flags & ROAR_SLAB_LIVE) != 0u && (si->flags & ROAR_SLAB_SEALED) == 0u
            && si->committed_slots < st->slots_per_slab
            && !(rt->is_heap && roar_slab_pin_sum(rt) > 0u)) {
            sid = i;
            break;
        }
    }

    if (sid == ROAR_INVALID_ID) {
        if (h->slab_count >= h->slab_cap) {
            int rc = roar_add_slab_meta_blk(st);
            if (rc != ROAR_OK)
                return rc;
        }
        if (h->slab_count >= atomic_load_explicit(&st->slabs_rt_cap, memory_order_relaxed)) {
            int rc = roar_ensure_rt_arrays(st, h->slab_count + 1u, h->part_count);
            if (rc != ROAR_OK)
                return rc;
        }
        sid = h->slab_count;
        roar_slab_rt_t* rt = roar_slab_rt(st, sid);
        memset(rt, 0, sizeof(*rt));
        rt->fd = -1;
        roar_slab_rt_init_atomics(rt);
        int rc = roar_slab_ensure_slot_map(st, rt);
        if (rc != ROAR_OK)
            return rc;

        if (st->is_disk) {
            roar_evict_lru_slabs_locked(st, sid);
            char spath[PATH_MAX];
            rc = roar_slab_path(st->dir_path, sid, spath);
            if (rc != ROAR_OK)
                return rc;
            int fd = open(spath, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
            if (fd < 0)
                return ROAR_ERR_IO;
            rc = roar_sys_prealloc_extend(fd, 0u, st->part_size);
            if (rc != ROAR_OK) {
                close(fd);
                (void)unlink(spath);
                return rc;
            }
            uint8_t* base = (uint8_t*)roar_sys_map_file_reserve(fd, st->part_size, ROAR_SLAB_BYTES, 0);
            if (!base) {
                close(fd);
                (void)unlink(spath);
                return ROAR_ERR_IO;
            }
            roar_sys_advise_random(fd, base, st->part_size);
            rt->fd = fd;
            rt->base = base;
            rt->reserved_bytes = ROAR_SLAB_BYTES;
            rt->mapped_bytes = st->part_size;
            rt->is_heap = 0u;
            rt->is_mapped = 1u;
            rt->lru_tick = ++st->lru_clock;
            atomic_store_explicit(&rt->ro_map, 0u, memory_order_relaxed);
            atomic_store_explicit(&rt->base_atomic, base, memory_order_release);
            roar_mapped_add(st, st->part_size);
            st->mapped_slab_count++;
        } else if (sid == 0u && st->part_size <= ROAR_HEAP_PROMOTE_BYTES) {
            uint8_t* hb = (uint8_t*)calloc(1, st->part_size);
            if (!hb)
                return ROAR_ERR_OOM;
            rt->base = hb;
            rt->reserved_bytes = st->part_size;
            rt->mapped_bytes = st->part_size;
            rt->is_heap = 1u;
            rt->is_mapped = 1u;
            atomic_store_explicit(&rt->ro_map, 0u, memory_order_relaxed);
            atomic_store_explicit(&rt->base_atomic, hb, memory_order_release);
            roar_mapped_add(st, st->part_size);
            st->mapped_slab_count++;
        } else {
            uint8_t* ab = (uint8_t*)roar_sys_map_anon_reserve(st->part_size, ROAR_SLAB_BYTES);
            if (!ab)
                return ROAR_ERR_OOM;
            rt->base = ab;
            rt->reserved_bytes = ROAR_SLAB_BYTES;
            rt->mapped_bytes = st->part_size;
            rt->is_heap = 0u;
            rt->is_mapped = 1u;
            atomic_store_explicit(&rt->ro_map, 0u, memory_order_relaxed);
            atomic_store_explicit(&rt->base_atomic, ab, memory_order_release);
            roar_mapped_add(st, st->part_size);
            st->mapped_slab_count++;
        }
        h->slab_count = sid + 1u;
        roar_slab_info_t* si = roar_slab_info(st, sid);
        memset(si, 0, sizeof(*si));
        si->slab_id = sid;
        si->flags = ROAR_SLAB_LIVE | ROAR_SLAB_DIRTY;
        si->committed_bytes = st->part_size;
        si->committed_slots = 1u;
        si->live_slots = 1u;
        roar_mark_slab_blk_dirty(st, sid);
        *out_slab_slot = ROAR_PACK_SLAB_SLOT(sid, 0u);
        return ROAR_OK;
    }

    int rc = roar_slab_ensure_mapped_locked(st, sid, 1);
    if (rc != ROAR_OK)
        return rc;
    roar_slab_rt_t* rt = roar_slab_rt(st, sid);
    rc = roar_slab_ensure_slot_map(st, rt);
    if (rc != ROAR_OK)
        return rc;
    roar_slab_info_t* si = roar_slab_info(st, sid);
    uint32_t slot = si->committed_slots;
    size_t old_bytes = si->committed_bytes;
    size_t new_bytes = old_bytes + st->part_size;

    if (st->is_disk) {
        rc = roar_sys_prealloc_extend(rt->fd, old_bytes, new_bytes);
        if (rc != ROAR_OK)
            return rc;
        rc = roar_sys_map_file_grow(rt->base, rt->fd, old_bytes, new_bytes, rt->reserved_bytes, 0);
        if (rc != ROAR_OK)
            return rc;
        rt->mapped_bytes = new_bytes;
        roar_mapped_add(st, st->part_size);
    } else if (rt->is_heap) {
        atomic_store_explicit(&rt->base_atomic, NULL, memory_order_relaxed);
        atomic_thread_fence(memory_order_seq_cst);
        if (roar_slab_pin_sum(rt) > 0u) {
            atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
            return ROAR_ERR_BUSY;
        }
        if (new_bytes <= ROAR_HEAP_PROMOTE_BYTES) {
            uint8_t* nb = (uint8_t*)realloc(rt->base, new_bytes);
            if (!nb) {
                atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
                return ROAR_ERR_OOM;
            }
            memset(nb + old_bytes, 0, st->part_size);
            rt->base = nb;
            rt->reserved_bytes = new_bytes;
            rt->mapped_bytes = new_bytes;
            atomic_store_explicit(&rt->base_atomic, nb, memory_order_release);
        } else {
            uint8_t* ab = (uint8_t*)roar_sys_map_anon_reserve(new_bytes, ROAR_SLAB_BYTES);
            if (!ab) {
                atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
                return ROAR_ERR_OOM;
            }
            memcpy(ab, rt->base, old_bytes);
            free(rt->base);
            rt->base = ab;
            rt->reserved_bytes = ROAR_SLAB_BYTES;
            rt->mapped_bytes = new_bytes;
            rt->is_heap = 0u;
            atomic_store_explicit(&rt->base_atomic, ab, memory_order_release);
        }
        roar_mapped_add(st, st->part_size);
    } else {
        rc = roar_sys_map_anon_grow(rt->base, old_bytes, new_bytes, rt->reserved_bytes);
        if (rc != ROAR_OK)
            return rc;
        rt->mapped_bytes = new_bytes;
        roar_mapped_add(st, st->part_size);
    }

    si->committed_bytes = (uint32_t)new_bytes;
    si->committed_slots = slot + 1u;
    si->live_slots++;
    si->flags |= ROAR_SLAB_DIRTY;
    roar_mark_slab_blk_dirty(st, sid);
    *out_slab_slot = ROAR_PACK_SLAB_SLOT(sid, slot);
    return ROAR_OK;
}

int roar_part_alloc(roar_store_t* st, uint32_t flags, uint32_t* out_part_id)
{
    if (!st || !out_part_id)
        return ROAR_ERR_INVALID;
    if (st->read_only)
        return ROAR_ERR_RDONLY;
    pthread_mutex_lock(&st->cache_mu);
    roar_meta_hdr_t* h = &st->live_hdr;

    // Recycle freed part_id in O(1); zero only previously used bytes to preserve demand-paging on large parts
    uint32_t reuse_pid = ROAR_INVALID_ID;
    uint32_t reuse_ss = ROAR_INVALID_ID;
    uint32_t prev_used = 0u;
    if (h->free_part_head != ROAR_INVALID_ID) {
        uint32_t pid = h->free_part_head;
        if (pid < h->part_count) {
            roar_part_entry_t* rpe = roar_part_info(st, pid);
            h->free_part_head = rpe->item_count;
            reuse_pid = pid;
            prev_used = (uint32_t)rpe->aux;
            uint32_t ss = rpe->slab_slot;
            uint32_t sid = ROAR_UNPACK_SLAB_ID(ss);
            uint32_t slot = ROAR_UNPACK_SLOT_IDX(ss);
            if (ss != ROAR_INVALID_ID && sid < h->slab_count
                && (roar_slab_info_const(st, sid)->flags & ROAR_SLAB_LIVE) != 0u
                && slot < roar_slab_info_const(st, sid)->committed_slots) {
                reuse_ss = ss;
            }
        } else {
            h->free_part_head = ROAR_INVALID_ID;
        }
    }
    if (reuse_pid != ROAR_INVALID_ID) {
        if (reuse_ss != ROAR_INVALID_ID) {
            uint32_t rsid = ROAR_UNPACK_SLAB_ID(reuse_ss);
            uint32_t rslot = ROAR_UNPACK_SLOT_IDX(reuse_ss);
            int rc = roar_slab_ensure_mapped_locked(st, rsid, 1);
            if (rc != ROAR_OK) {
                roar_part_info(st, reuse_pid)->item_count = h->free_part_head;
                h->free_part_head = reuse_pid;
                pthread_mutex_unlock(&st->cache_mu);
                return rc;
            }
            roar_slab_rt_t* rrt = roar_slab_rt(st, rsid);
            rc = roar_slab_ensure_slot_map(st, rrt);
            if (rc != ROAR_OK) {
                roar_part_info(st, reuse_pid)->item_count = h->free_part_head;
                h->free_part_head = reuse_pid;
                pthread_mutex_unlock(&st->cache_mu);
                return rc;
            }
            uint8_t* ptr = rrt->base + (size_t)rslot * st->part_size;
            size_t zlen = (st->part_size > ROAR_MIN_PART_SIZE && prev_used > 0u && prev_used < st->part_size)
                ? roar_align4k(prev_used)
                : (size_t)st->part_size;
            if (zlen > st->part_size)
                zlen = st->part_size;
            if (!st->is_disk && !rrt->is_heap)
                roar_sys_zero_anon(ptr, zlen);
            else
                memset(ptr, 0, zlen);
            roar_slab_info_t* rsi = roar_slab_info(st, rsid);
            rsi->live_slots++;
            rsi->flags |= ROAR_SLAB_DIRTY;
            roar_mark_slab_blk_dirty(st, rsid);
        } else {
            int rc = roar_slab_alloc_slot_locked(st, &reuse_ss);
            if (rc != ROAR_OK) {
                roar_part_info(st, reuse_pid)->item_count = h->free_part_head;
                h->free_part_head = reuse_pid;
                pthread_mutex_unlock(&st->cache_mu);
                return rc;
            }
        }
        roar_part_entry_t* pe = roar_part_info(st, reuse_pid);
        memset(pe, 0, sizeof(*pe));
        pe->part_id = reuse_pid;
        pe->slab_slot = reuse_ss;
        pe->flags = (flags & ~ROAR_PART_FREE) | ROAR_PART_ACTIVE | ROAR_PART_DIRTY;
        pe->dirty_gen = atomic_fetch_add_explicit(&st->write_gen, 1u, memory_order_relaxed) + 1u;
        roar_slab_mark_slot_dirty(st, ROAR_UNPACK_SLAB_ID(reuse_ss), ROAR_UNPACK_SLOT_IDX(reuse_ss), reuse_pid);
        roar_mark_part_blk_dirty(st, reuse_pid);
        roar_mark_dirty_hdr_only(st);
        pthread_mutex_unlock(&st->cache_mu);
        *out_part_id = reuse_pid;
        return ROAR_OK;
    }

    if (h->part_count >= h->part_cap) {
        int rc = roar_add_part_meta_blk(st);
        if (rc != ROAR_OK) {
            pthread_mutex_unlock(&st->cache_mu);
            return rc;
        }
    }
    if (h->part_count >= atomic_load_explicit(&st->part_locks_cap, memory_order_relaxed)) {
        int rc = roar_ensure_rt_arrays(st, h->slab_count, h->part_count + 1u);
        if (rc != ROAR_OK) {
            pthread_mutex_unlock(&st->cache_mu);
            return rc;
        }
    }

    uint32_t slab_slot = 0u;
    int rc = roar_slab_alloc_slot_locked(st, &slab_slot);
    if (rc != ROAR_OK) {
        pthread_mutex_unlock(&st->cache_mu);
        return rc;
    }
    uint32_t pid = h->part_count;
    roar_part_entry_t* pe = roar_part_info(st, pid);
    memset(pe, 0, sizeof(*pe));
    pe->part_id = pid;
    pe->slab_slot = slab_slot;
    pe->flags = (flags & ~ROAR_PART_FREE) | ROAR_PART_ACTIVE | ROAR_PART_DIRTY;
    pe->dirty_gen = atomic_fetch_add_explicit(&st->write_gen, 1u, memory_order_relaxed) + 1u;
    h->part_count = pid + 1u;
    roar_slab_mark_slot_dirty(st, ROAR_UNPACK_SLAB_ID(slab_slot), ROAR_UNPACK_SLOT_IDX(slab_slot), pid);
    roar_mark_part_blk_dirty(st, pid);
    roar_mark_dirty_hdr_only(st);
    pthread_mutex_unlock(&st->cache_mu);
    *out_part_id = pid;
    return ROAR_OK;
}

int roar_part_free(roar_store_t* st, uint32_t part_id)
{
    if (!st)
        return ROAR_ERR_INVALID;
    if (st->read_only)
        return ROAR_ERR_RDONLY;
    roar_meta_hdr_t* h = &st->live_hdr;
    if (part_id >= h->part_count)
        return ROAR_ERR_INVALID;
    roar_rwlock_t* plock = roar_part_lock(st, part_id);
    if (!roar_rwlock_try_wlock(plock))
        return ROAR_ERR_BUSY;

    pthread_mutex_lock(&st->cache_mu);
    roar_part_entry_t* pe = roar_part_info(st, part_id);
    if ((pe->flags & ROAR_PART_FREE) != 0u) {
        pthread_mutex_unlock(&st->cache_mu);
        roar_rwlock_wunlock(plock);
        return ROAR_OK;
    }
    uint32_t sid = ROAR_UNPACK_SLAB_ID(pe->slab_slot);
    uint32_t slot = ROAR_UNPACK_SLOT_IDX(pe->slab_slot);
    uint32_t prev_used = pe->used_bytes;
    roar_slab_info_t* si = roar_slab_info(st, sid);

    uint8_t prev_clk = atomic_exchange_explicit(roar_part_clk(st, part_id), 0u, memory_order_relaxed);
    if ((prev_clk & ROAR_PCLK_RESIDENT) != 0u)
        roar_resident_sub(st, st->part_size);
    roar_slab_clear_slot_dirty(st, sid, slot);
    uint32_t slab_cap = atomic_load_explicit(&st->slabs_rt_cap, memory_order_acquire);
    if (sid < slab_cap) {
        roar_slab_rt_t* srt = roar_slab_rt(st, sid);
        if (srt->slot_part_id && slot < srt->slot_part_cap)
            srt->slot_part_id[slot] = ROAR_INVALID_ID;
    }

    pe->flags = ROAR_PART_FREE;
    pe->item_count = h->free_part_head;
    pe->used_bytes = 0u;
    pe->bloom64 = 0u;
    pe->aux = prev_used;
    h->free_part_head = part_id;
    roar_mark_part_blk_dirty(st, part_id);

    if (si->live_slots > 0u)
        si->live_slots--;
    roar_slab_rt_t* rt = roar_slab_rt(st, sid);
    if (si->live_slots == 0u && roar_slab_pin_sum(rt) == 0u) {
        atomic_store_explicit(&rt->base_atomic, NULL, memory_order_relaxed);
        atomic_thread_fence(memory_order_seq_cst);
        if (roar_slab_pin_sum(rt) > 0u) {
            atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
        } else {
            if (rt->is_mapped && rt->base) {
                if (rt->is_heap)
                    free(rt->base);
                else
                    roar_sys_unmap(rt->base, rt->reserved_bytes);
                roar_mapped_sub(st, rt->mapped_bytes);
                st->mapped_slab_count--;
                rt->base = NULL;
                rt->mapped_bytes = 0u;
                rt->reserved_bytes = 0u;
                rt->is_mapped = 0u;
                atomic_store_explicit(&rt->ro_map, 0u, memory_order_relaxed);
            }
            if (rt->fd >= 0) {
                close(rt->fd);
                rt->fd = -1;
            }
            memset(rt->dirty_slots, 0, sizeof(rt->dirty_slots));
            if (st->is_disk) {
                char spath[PATH_MAX];
                if (roar_slab_path(st->dir_path, sid, spath) == ROAR_OK)
                    (void)unlink(spath);
            }
            si->flags = 0u;
            si->committed_bytes = 0u;
            si->committed_slots = 0u;
            si->slab_crc32c = 0u;
        }
    }
    roar_mark_slab_blk_dirty(st, sid);
    roar_mark_dirty_hdr_only(st);
    pthread_mutex_unlock(&st->cache_mu);
    roar_rwlock_wunlock(plock);
    return ROAR_OK;
}

static __attribute__((noinline, cold)) int roar_part_acquire_ro_slow(
    roar_store_t* st, uint32_t part_id, uint32_t shard, int locked, const void** out_ptr)
{
    pthread_mutex_lock(&st->cache_mu);
    const roar_part_entry_t* pe = roar_part_info_const(st, part_id);
    if ((pe->flags & ROAR_PART_FREE) != 0u) {
        pthread_mutex_unlock(&st->cache_mu);
        if (locked)
            roar_rwlock_runlock(roar_part_lock(st, part_id));
        return ROAR_ERR_INVALID;
    }
    uint32_t sid = ROAR_UNPACK_SLAB_ID(pe->slab_slot);
    uint32_t slot = ROAR_UNPACK_SLOT_IDX(pe->slab_slot);
    int rc = roar_slab_ensure_mapped_locked(st, sid, 0);
    if (rc != ROAR_OK) {
        pthread_mutex_unlock(&st->cache_mu);
        if (locked)
            roar_rwlock_runlock(roar_part_lock(st, part_id));
        return rc;
    }
    roar_slab_rt_t* rt = roar_slab_rt(st, sid);
    atomic_fetch_add_explicit(&rt->pins[shard].count, 1u, memory_order_release);
    *out_ptr = rt->base + (size_t)slot * st->part_size;
    pthread_mutex_unlock(&st->cache_mu);
    if (st->is_disk)
        roar_part_clock_touch_cold(st, part_id);
    return ROAR_OK;
}

static __attribute__((noinline, cold)) int roar_part_clock_ro_tail(
    roar_store_t* st, uint32_t part_id, const void* ptr, const void** out_ptr)
{
    roar_part_clock_touch_cold(st, part_id);
    *out_ptr = ptr;
    return ROAR_OK;
}

static __attribute__((noinline, cold)) int roar_part_clock_rw_tail(
    roar_store_t* st, uint32_t part_id, void* ptr, void** out_ptr)
{
    roar_part_clock_touch_cold(st, part_id);
    *out_ptr = ptr;
    return ROAR_OK;
}

int roar_part_acquire_ro(roar_store_t* st, uint32_t part_id, const void** out_ptr)
{
    if (__builtin_expect(!st || !out_ptr, 0))
        return ROAR_ERR_INVALID;
    if (__builtin_expect(part_id >= st->live_hdr.part_count, 0))
        return ROAR_ERR_INVALID;
    int locked = !st->read_only;
    roar_rwlock_t* plock = locked ? roar_part_lock(st, part_id) : NULL;
    if (locked && __builtin_expect(!roar_rwlock_try_rlock(plock), 0))
        return ROAR_ERR_BUSY;

    const roar_part_entry_t* pe = roar_part_info_const(st, part_id);
    if (__builtin_expect((pe->flags & ROAR_PART_FREE) != 0u, 0)) {
        if (locked)
            roar_rwlock_runlock(plock);
        return ROAR_ERR_INVALID;
    }
    uint32_t sid = ROAR_UNPACK_SLAB_ID(pe->slab_slot);
    uint32_t slot = ROAR_UNPACK_SLOT_IDX(pe->slab_slot);
    uint32_t shard = roar_pin_shard_idx();

    if (__builtin_expect(sid < atomic_load_explicit(&st->slabs_rt_cap, memory_order_acquire), 1)) {
        roar_slab_rt_t* rt = roar_slab_rt(st, sid);
        atomic_fetch_add_explicit(&rt->pins[shard].count, 1u, memory_order_relaxed);
        atomic_thread_fence(memory_order_seq_cst);
        uint8_t* base = atomic_load_explicit(&rt->base_atomic, memory_order_acquire);
        if (__builtin_expect(base != NULL, 1)) {
            const void* ptr = base + (size_t)slot * st->part_size;
            if (st->is_disk) {
                uint8_t clk = atomic_load_explicit(roar_part_clk(st, part_id), memory_order_relaxed);
                if (__builtin_expect((clk & 3u) != 3u, 0))
                    return roar_part_clock_ro_tail(st, part_id, ptr, out_ptr);
            }
            *out_ptr = ptr;
            return ROAR_OK;
        }
        atomic_fetch_sub_explicit(&rt->pins[shard].count, 1u, memory_order_release);
    }
    return roar_part_acquire_ro_slow(st, part_id, shard, locked, out_ptr);
}

void roar_part_release_ro(roar_store_t* st, uint32_t part_id)
{
    if (__builtin_expect(!st, 0))
        return;
    const roar_part_entry_t* pe = roar_part_info_const(st, part_id);
    uint32_t sid = ROAR_UNPACK_SLAB_ID(pe->slab_slot);
    uint32_t shard = roar_pin_shard_idx();
    if (__builtin_expect(sid < atomic_load_explicit(&st->slabs_rt_cap, memory_order_acquire), 1))
        atomic_fetch_sub_explicit(&roar_slab_rt(st, sid)->pins[shard].count, 1u, memory_order_release);
    if (!st->read_only)
        roar_rwlock_runlock(roar_part_lock(st, part_id));
}

static __attribute__((noinline, cold)) int roar_part_acquire_rw_slow(
    roar_store_t* st, uint32_t part_id, uint32_t shard, void** out_ptr)
{
    pthread_mutex_lock(&st->cache_mu);
    roar_part_entry_t* pe = roar_part_info(st, part_id);
    if ((pe->flags & ROAR_PART_FREE) != 0u) {
        pthread_mutex_unlock(&st->cache_mu);
        roar_rwlock_wunlock(roar_part_lock(st, part_id));
        return ROAR_ERR_INVALID;
    }
    uint32_t sid = ROAR_UNPACK_SLAB_ID(pe->slab_slot);
    uint32_t slot = ROAR_UNPACK_SLOT_IDX(pe->slab_slot);
    int rc = roar_slab_ensure_mapped_locked(st, sid, 1);
    if (rc != ROAR_OK) {
        pthread_mutex_unlock(&st->cache_mu);
        roar_rwlock_wunlock(roar_part_lock(st, part_id));
        return rc;
    }
    roar_slab_rt_t* rt = roar_slab_rt(st, sid);
    atomic_fetch_add_explicit(&rt->pins[shard].count, 1u, memory_order_release);
    *out_ptr = rt->base + (size_t)slot * st->part_size;
    pthread_mutex_unlock(&st->cache_mu);
    if (st->is_disk)
        roar_part_clock_touch_cold(st, part_id);
    return ROAR_OK;
}

int roar_part_acquire_rw(roar_store_t* st, uint32_t part_id, void** out_ptr)
{
    if (__builtin_expect(!st || !out_ptr, 0))
        return ROAR_ERR_INVALID;
    if (__builtin_expect(st->read_only, 0))
        return ROAR_ERR_RDONLY;
    if (__builtin_expect(part_id >= st->live_hdr.part_count, 0))
        return ROAR_ERR_INVALID;
    roar_rwlock_t* plock = roar_part_lock(st, part_id);
    if (__builtin_expect(!roar_rwlock_try_wlock(plock), 0))
        return ROAR_ERR_BUSY;

    roar_part_entry_t* pe = roar_part_info(st, part_id);
    if (__builtin_expect((pe->flags & ROAR_PART_FREE) != 0u, 0)) {
        roar_rwlock_wunlock(plock);
        return ROAR_ERR_INVALID;
    }
    uint32_t sid = ROAR_UNPACK_SLAB_ID(pe->slab_slot);
    uint32_t slot = ROAR_UNPACK_SLOT_IDX(pe->slab_slot);
    uint32_t shard = roar_pin_shard_idx();

    if (__builtin_expect(sid < atomic_load_explicit(&st->slabs_rt_cap, memory_order_acquire), 1)) {
        roar_slab_rt_t* rt = roar_slab_rt(st, sid);
        atomic_fetch_add_explicit(&rt->pins[shard].count, 1u, memory_order_relaxed);
        atomic_thread_fence(memory_order_seq_cst);
        uint8_t* base = atomic_load_explicit(&rt->base_atomic, memory_order_acquire);
        if (__builtin_expect(base != NULL && atomic_load_explicit(&rt->ro_map, memory_order_relaxed) == 0u, 1)) {
            void* ptr = base + (size_t)slot * st->part_size;
            if (st->is_disk) {
                uint8_t clk = atomic_load_explicit(roar_part_clk(st, part_id), memory_order_relaxed);
                if (__builtin_expect((clk & 3u) != 3u, 0))
                    return roar_part_clock_rw_tail(st, part_id, ptr, out_ptr);
            }
            *out_ptr = ptr;
            return ROAR_OK;
        }
        atomic_fetch_sub_explicit(&rt->pins[shard].count, 1u, memory_order_release);
    }
    return roar_part_acquire_rw_slow(st, part_id, shard, out_ptr);
}

static __attribute__((noinline, cold)) void roar_part_release_rw_dirty_tail(
    roar_store_t* st, uint32_t part_id, uint32_t sid, uint32_t slot, uint32_t shard)
{
    pthread_mutex_lock(&st->cache_mu);
    roar_part_entry_t* pe = roar_part_info(st, part_id);
    roar_slab_info_t* si = roar_slab_info(st, sid);
    int was_dirty = (pe->flags & ROAR_PART_DIRTY) != 0u;
    pe->flags |= ROAR_PART_DIRTY;
    pe->flags &= ~ROAR_PART_SEALED;
    uint64_t g = atomic_fetch_add_explicit(&st->write_gen, 1u, memory_order_relaxed) + 1u;
    pe->dirty_gen = g;
    si->flags |= ROAR_SLAB_DIRTY;
    si->dirty_gen = g;
    roar_slab_mark_slot_dirty(st, sid, slot, part_id);
    roar_mark_part_blk_dirty(st, part_id);
    roar_mark_slab_blk_dirty(st, sid);
    roar_mark_dirty_hdr_only(st);
    if (st->is_disk && !was_dirty) {
        st->dirty_bytes_est += st->part_size;
        if (st->dirty_bytes_est >= ROAR_BG_DIRTY_WATERMARK) {
            roar_slab_rt_t* rt = roar_slab_rt(st, sid);
            if (rt->is_mapped) {
                roar_sys_bg_writeback(rt->fd, rt->base, 0u, rt->mapped_bytes);
                st->bg_hints++;
            }
            st->dirty_bytes_est = 0u;
        }
    }
    pthread_mutex_unlock(&st->cache_mu);
    if (__builtin_expect(sid < atomic_load_explicit(&st->slabs_rt_cap, memory_order_acquire), 1))
        atomic_fetch_sub_explicit(&roar_slab_rt(st, sid)->pins[shard].count, 1u, memory_order_release);
    roar_rwlock_wunlock(roar_part_lock(st, part_id));
}

void roar_part_release_rw(roar_store_t* st, uint32_t part_id, int modified)
{
    if (__builtin_expect(!st, 0))
        return;
    roar_part_entry_t* pe = roar_part_info(st, part_id);
    uint32_t sid = ROAR_UNPACK_SLAB_ID(pe->slab_slot);
    uint32_t slot = ROAR_UNPACK_SLOT_IDX(pe->slab_slot);
    uint32_t shard = roar_pin_shard_idx();
    if (modified) {
        roar_meta_hdr_t* h = &st->live_hdr;
        roar_slab_info_t* si = roar_slab_info(st, sid);
        if (__builtin_expect((pe->flags & ROAR_PART_DIRTY) != 0u && (pe->flags & ROAR_PART_SEALED) == 0u
                && (si->flags & ROAR_SLAB_DIRTY) != 0u && (h->flags & ROAR_HDR_DIRTY) != 0u,
                1)) {
            pe->dirty_gen = atomic_fetch_add_explicit(&st->write_gen, 1u, memory_order_relaxed) + 1u;
        } else {
            roar_part_release_rw_dirty_tail(st, part_id, sid, slot, shard);
            return;
        }
    }
    if (__builtin_expect(sid < atomic_load_explicit(&st->slabs_rt_cap, memory_order_acquire), 1))
        atomic_fetch_sub_explicit(&roar_slab_rt(st, sid)->pins[shard].count, 1u, memory_order_release);
    roar_rwlock_wunlock(roar_part_lock(st, part_id));
}

void roar_persist_plan_init(roar_persist_plan_t* p)
{
    if (!p)
        return;
    memset(p, 0, sizeof(*p));
    p->idx_fd = -1;
    p->meta_fd = -1;
    p->dir_fd = -1;
}

void roar_persist_plan_free(roar_persist_plan_t* p)
{
    if (!p)
        return;
    for (uint32_t i = 0u; i < p->ndata_fds; i++) {
        if (p->data_fds && p->data_fds[i] >= 0) {
            close(p->data_fds[i]);
            p->data_fds[i] = -1;
        }
    }
    if (p->idx_fd >= 0) {
        close(p->idx_fd);
        p->idx_fd = -1;
    }
    if (p->meta_fd >= 0) {
        close(p->meta_fd);
        p->meta_fd = -1;
    }
    if (p->dir_fd >= 0) {
        close(p->dir_fd);
        p->dir_fd = -1;
    }
    free(p->slab_ids);
    free(p->slab_crcs);
    free(p->data_fds);
    p->slab_ids = NULL;
    p->slab_crcs = NULL;
    p->data_fds = NULL;
    p->nslabs = 0u;
    p->ndata_fds = 0u;
    p->st = NULL;
}

int roar_store_persist_prep(roar_store_t* st, roar_persist_plan_t* p)
{
    if (!st || !p)
        return ROAR_ERR_INVALID;
    roar_persist_plan_init(p);
    if (st->read_only)
        return ROAR_ERR_RDONLY;
    if (!st->is_disk || atomic_load_explicit(&st->closed, memory_order_acquire))
        return ROAR_OK;

    p->st = st;
    p->start_gen = atomic_load_explicit(&st->write_gen, memory_order_acquire);
    uint32_t sc = st->live_hdr.slab_count;
    int rc = ROAR_OK;

    pthread_mutex_lock(&st->cache_mu);
    uint32_t dirty_cnt = 0u;
    for (uint32_t s = 0u; s < sc; s++) {
        const roar_slab_info_t* si = roar_slab_info_const(st, s);
        if ((si->flags & ROAR_SLAB_LIVE) != 0u && (si->flags & ROAR_SLAB_DIRTY) != 0u)
            dirty_cnt++;
    }
    if (dirty_cnt > 0u) {
        p->slab_ids = (uint32_t*)malloc((size_t)dirty_cnt * sizeof(uint32_t));
        p->slab_crcs = (uint32_t*)malloc((size_t)dirty_cnt * sizeof(uint32_t));
        p->data_fds = (int*)malloc((size_t)dirty_cnt * sizeof(int));
        if (!p->slab_ids || !p->slab_crcs || !p->data_fds) {
            pthread_mutex_unlock(&st->cache_mu);
            free(p->slab_ids);
            free(p->slab_crcs);
            free(p->data_fds);
            roar_persist_plan_init(p);
            return ROAR_ERR_OOM;
        }
        for (uint32_t i = 0u; i < dirty_cnt; i++)
            p->data_fds[i] = -1;
        uint32_t n = 0u;
        for (uint32_t s = 0u; s < sc && n < dirty_cnt; s++) {
            const roar_slab_info_t* si = roar_slab_info_const(st, s);
            if ((si->flags & ROAR_SLAB_LIVE) == 0u || (si->flags & ROAR_SLAB_DIRTY) == 0u)
                continue;
            rc = roar_slab_ensure_mapped_locked(st, s, 1);
            if (rc != ROAR_OK)
                break;
            roar_slab_rt_t* rt = roar_slab_rt(st, s);
            for (uint32_t w = 0u; w < ROAR_SLAB_DIRTY_WORDS; w++) {
                uint64_t bits = rt->dirty_slots[w];
                while (bits != 0u) {
                    uint32_t b = (uint32_t)__builtin_ctzll(bits);
                    bits &= bits - 1u;
                    uint32_t slot = (w << 6) | b;
                    uint32_t pid = (rt->slot_part_id && slot < rt->slot_part_cap) ? rt->slot_part_id[slot] : ROAR_INVALID_ID;
                    if (pid == ROAR_INVALID_ID || pid >= st->live_hdr.part_count)
                        continue;
                    roar_part_entry_t* pe = roar_part_info(st, pid);
                    if ((pe->flags & ROAR_PART_FREE) != 0u)
                        continue;
                    size_t off = (size_t)slot * st->part_size;
                    pe->data_crc32c = roar_crc32c(rt->base + off, roar_part_crc_len(st, pe));
                    roar_mark_part_blk_dirty(st, pid);
                }
            }
            uint32_t scrc = 0u;
            for (uint32_t slot = 0u; slot < si->committed_slots; slot++) {
                uint32_t pid = (rt->slot_part_id && slot < rt->slot_part_cap) ? rt->slot_part_id[slot] : ROAR_INVALID_ID;
                if (pid == ROAR_INVALID_ID || pid >= st->live_hdr.part_count)
                    continue;
                const roar_part_entry_t* pe = roar_part_info_const(st, pid);
                if ((pe->flags & ROAR_PART_FREE) == 0u)
                    scrc = roar_crc32c_update(scrc, &pe->data_crc32c, sizeof(uint32_t));
            }
            int dfd = fcntl(rt->fd, F_DUPFD_CLOEXEC, 0);
            if (dfd < 0) {
                rc = ROAR_ERR_IO;
                break;
            }
            p->slab_ids[n] = s;
            p->slab_crcs[n] = scrc;
            p->data_fds[n] = dfd;
            n++;
        }
        p->nslabs = n;
        p->ndata_fds = n;
    }
    if (rc == ROAR_OK && st->idx_fd >= 0) {
        p->idx_fd = fcntl(st->idx_fd, F_DUPFD_CLOEXEC, 0);
        if (p->idx_fd < 0)
            rc = ROAR_ERR_IO;
    }
    pthread_mutex_unlock(&st->cache_mu);
    if (rc != ROAR_OK)
        roar_persist_plan_free(p);
    return rc;
}

int roar_store_persist_sync_data(roar_persist_plan_t* p, int full)
{
    if (!p)
        return ROAR_OK;
    int rc = ROAR_OK;
    uint32_t nfds = p->ndata_fds;
    for (uint32_t i = 0u; i < nfds; i++) {
        int fd = p->data_fds[i];
        if (fd < 0)
            continue;
        if (rc == ROAR_OK)
            rc = roar_sys_barrier(fd, full);
        close(fd);
        p->data_fds[i] = -1;
    }
    if (p->idx_fd >= 0) {
        if (rc == ROAR_OK)
            rc = roar_sys_barrier(p->idx_fd, full);
        close(p->idx_fd);
        p->idx_fd = -1;
    }
    return rc;
}

int roar_store_persist_commit_meta(roar_persist_plan_t* p, int full, int* out_clean)
{
    if (out_clean)
        *out_clean = 1;
    if (!p || !p->st || !p->st->is_disk || atomic_load_explicit(&p->st->closed, memory_order_acquire))
        return ROAR_OK;
    roar_store_t* st = p->st;

    // Dup meta_fd (and optional dir_fd) BEFORE mutating dirty state so dup failure leaves store dirty for retry
    int mfd = fcntl(st->meta_fd, F_DUPFD_CLOEXEC, 0);
    if (mfd < 0)
        return ROAR_ERR_IO;
    int dfd = -1;
    if (full && st->dir_path)
        dfd = open(st->dir_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);

    pthread_mutex_lock(&st->cache_mu);
    for (uint32_t i = 0u; i < p->nslabs; i++) {
        uint32_t s = p->slab_ids[i];
        if (s >= st->live_hdr.slab_count)
            continue;
        roar_slab_info_t* si = roar_slab_info(st, s);
        if ((si->flags & ROAR_SLAB_LIVE) == 0u)
            continue;
        roar_slab_rt_t* rt = roar_slab_rt(st, s);
        int still_dirty = 0;
        for (uint32_t w = 0u; w < ROAR_SLAB_DIRTY_WORDS; w++) {
            uint64_t bits = rt->dirty_slots[w];
            uint64_t remain = 0u;
            while (bits != 0u) {
                uint32_t b = (uint32_t)__builtin_ctzll(bits);
                bits &= bits - 1u;
                uint32_t slot = (w << 6) | b;
                uint32_t pid = (rt->slot_part_id && slot < rt->slot_part_cap) ? rt->slot_part_id[slot] : ROAR_INVALID_ID;
                if (pid == ROAR_INVALID_ID || pid >= st->live_hdr.part_count)
                    continue;
                roar_part_entry_t* pe = roar_part_info(st, pid);
                if ((pe->flags & ROAR_PART_FREE) != 0u)
                    continue;
                if (pe->dirty_gen <= p->start_gen) {
                    pe->flags &= ~ROAR_PART_DIRTY;
                    roar_mark_part_blk_dirty(st, pid);
                } else {
                    remain |= (1ull << b);
                    still_dirty = 1;
                    roar_mark_part_blk_dirty(st, pid);
                }
            }
            rt->dirty_slots[w] = remain;
        }
        if (!still_dirty) {
            si->slab_crc32c = p->slab_crcs[i];
            si->flags &= ~ROAR_SLAB_DIRTY;
            roar_mark_slab_blk_dirty(st, s);
        }
    }
    pthread_mutex_unlock(&st->cache_mu);

    uint64_t cur_gen = atomic_load_explicit(&st->write_gen, memory_order_acquire);
    int all_clean = (cur_gen == p->start_gen);
    if (out_clean)
        *out_clean = all_clean;
    int rc = roar_flush_meta_blocks(st, all_clean, 0, full, &p->sb_hdr, &p->sb_slot);
    if (rc != ROAR_OK) {
        close(mfd);
        if (dfd >= 0)
            close(dfd);
        roar_store_mark_meta_dirty(st);
        return rc;
    }
    p->sb_pending = 1u;
    p->meta_fd = mfd;
    p->dir_fd = dfd;
    return ROAR_OK;
}

int roar_store_persist_sync_meta(roar_persist_plan_t* p, int full)
{
    if (!p)
        return ROAR_OK;
    int rc = ROAR_OK;
    if (p->meta_fd >= 0) {
        // Barrier #1: flush SLAB/PART/DIR blocks + Block 0 inline dir BEFORE publishing new A/B superblock slot
        rc = roar_sys_barrier(p->meta_fd, full);
        if (rc == ROAR_OK && p->sb_pending)
            rc = roar_pwrite_all(p->meta_fd, &p->sb_hdr, sizeof(p->sb_hdr), (off_t)p->sb_slot * ROAR_PAGE_SIZE);
        // Barrier #2: flush the newly published A/B superblock slot
        if (rc == ROAR_OK)
            rc = roar_sys_barrier(p->meta_fd, full);
        close(p->meta_fd);
        p->meta_fd = -1;
    }
    if (p->dir_fd >= 0) {
        if (rc == ROAR_OK)
            rc = roar_sys_barrier(p->dir_fd, 1);
        close(p->dir_fd);
        p->dir_fd = -1;
    }
    return rc;
}

void roar_store_persist_finish_meta(roar_persist_plan_t* p, int sync_rc)
{
    if (!p || !p->st || !p->st->is_disk || atomic_load_explicit(&p->st->closed, memory_order_acquire))
        return;
    roar_store_t* st = p->st;
    if (sync_rc != ROAR_OK) {
        roar_store_mark_meta_dirty(st);
        p->sb_pending = 0u;
        return;
    }
    if (!p->sb_pending)
        return;
    p->sb_pending = 0u;
    st->live_hdr.clean_gen = p->sb_hdr.clean_gen;
    st->live_hdr.active_slot = p->sb_slot;
    st->live_hdr.dir_crc32c = p->sb_hdr.dir_crc32c;
    st->live_hdr.header_crc32c = p->sb_hdr.header_crc32c;
    st->active_slot = (uint8_t)p->sb_slot;
    st->persist_count++;
    uint64_t cur_gen = atomic_load_explicit(&st->write_gen, memory_order_acquire);
    if (cur_gen == p->start_gen && (p->sb_hdr.flags & ROAR_HDR_DIRTY) == 0u) {
        st->live_hdr.flags &= ~ROAR_HDR_DIRTY;
        st->dirty_bytes_est = 0u;
    } else {
        // Concurrent JS write arrived during off-thread sync_meta: immediately mark newly active slot DIRTY
        st->live_hdr.flags |= ROAR_HDR_DIRTY;
        if (st->meta_base) {
            roar_meta_hdr_t* dslot = roar_disk_slot(st, st->active_slot);
            dslot->flags |= ROAR_HDR_DIRTY;
            dslot->header_crc32c = roar_compute_hdr_crc(dslot);
        }
    }
}

int roar_store_verify(roar_store_t* st)
{
    if (!st)
        return ROAR_ERR_INVALID;
    if (!roar_rwlock_try_rlock(&st->store_lock))
        return ROAR_ERR_BUSY;

    int rc = ROAR_OK;
    const roar_meta_hdr_t* h = &st->live_hdr;
    if ((h->flags & ROAR_HDR_DIRTY) == 0u) {
        if (!roar_validate_superblock(roar_disk_slot_const(st, st->active_slot), st->kind, st->meta_committed)) {
            rc = ROAR_ERR_CORRUPT;
        } else {
            roar_slab_info_t** sblks = atomic_load_explicit(&st->slab_blks, memory_order_acquire);
            roar_part_entry_t** pblks = atomic_load_explicit(&st->part_blks, memory_order_acquire);
            uint32_t dcrc = 0u;
            for (uint32_t i = 0u; i < h->dir_ent_count; i++) {
                const roar_mblk_ent_t* e = roar_dir_entry_at_const(st, i);
                if (!e) {
                    rc = ROAR_ERR_CORRUPT;
                    break;
                }
                dcrc = roar_crc32c_update(dcrc, e, sizeof(*e));
                uint32_t kind = roar_mblk_kind(e->kind_seq);
                uint32_t seq = roar_mblk_seq(e->kind_seq);
                const uint8_t* ptr = NULL;
                if (kind == ROAR_MBLK_SLAB && seq < st->slab_blks_cnt)
                    ptr = (const uint8_t*)sblks[seq];
                else if (kind == ROAR_MBLK_PART && seq < st->part_blks_cnt)
                    ptr = (const uint8_t*)pblks[seq];
                else if (kind == ROAR_MBLK_IDX && seq < h->idx_blk_count && st->idx_base)
                    ptr = st->idx_base + (size_t)seq * st->meta_part_size;
                else {
                    rc = ROAR_ERR_CORRUPT;
                    break;
                }
                uint32_t clen = roar_meta_blk_crc_len(st->meta_part_size, e->used_len);
                if (e->used_len > st->meta_part_size || (clen ? roar_crc32c(ptr, clen) : 0u) != e->crc32c) {
                    rc = ROAR_ERR_CORRUPT;
                    break;
                }
            }
            if (rc == ROAR_OK && dcrc != h->dir_crc32c)
                rc = ROAR_ERR_CORRUPT;
        }
    }
    if (rc == ROAR_OK)
        rc = roar_verify_tables_integrity(st);
    if (rc == ROAR_OK)
        rc = roar_verify_part_crcs(st, 1);

    roar_rwlock_runlock(&st->store_lock);
    return rc;
}

void roar_store_evict_cold(roar_store_t* st)
{
    if (!st)
        return;
    if (!roar_rwlock_try_rlock(&st->store_lock))
        return;
    uint32_t sc = st->live_hdr.slab_count;
    pthread_mutex_lock(&st->cache_mu);
    for (uint32_t s = 0u; s < sc; s++) {
        roar_slab_rt_t* rt = roar_slab_rt(st, s);
        if (!rt->is_mapped || rt->is_heap || roar_slab_pin_sum(rt) > 0u)
            continue;
        if (st->is_disk) {
            roar_sys_bg_writeback(rt->fd, rt->base, 0u, rt->mapped_bytes);
            st->bg_hints++;
            roar_clear_slab_clock_locked(st, s);
        }
        roar_sys_evict_cold(rt->base, rt->mapped_bytes, st->is_disk, 1);
    }
    pthread_mutex_unlock(&st->cache_mu);
    roar_rwlock_runlock(&st->store_lock);
}

int roar_store_compact(roar_store_t* st)
{
    if (!st)
        return ROAR_ERR_INVALID;
    if (st->read_only)
        return ROAR_ERR_RDONLY;
    if (!roar_rwlock_try_wlock(&st->store_lock))
        return ROAR_ERR_BUSY;

    uint32_t sc = st->live_hdr.slab_count;
    uint32_t pc = st->live_hdr.part_count;
    uint32_t psize = st->part_size;
    size_t max_bytes = 0u;
    uint32_t need_close_cap = 0u;
    for (uint32_t s = 0u; s < sc; s++) {
        const roar_slab_info_t* si = roar_slab_info_const(st, s);
        if ((si->flags & ROAR_SLAB_LIVE) == 0u || si->live_slots == si->committed_slots)
            continue;
        size_t nb = (size_t)si->live_slots * psize;
        if (nb > max_bytes)
            max_bytes = nb;
        need_close_cap++;
    }
    if (need_close_cap == 0u) {
        roar_rwlock_wunlock(&st->store_lock);
        return ROAR_OK;
    }
    const int is_disk = st->is_disk ? 1 : 0;
    uint8_t* tmp = is_disk ? NULL : (uint8_t*)malloc(max_bytes ? max_bytes : 1u);
    int* close_fds = (int*)malloc((size_t)need_close_cap * sizeof(int));
    if ((!is_disk && !tmp) || !close_fds) {
        free(tmp);
        free(close_fds);
        roar_rwlock_wunlock(&st->store_lock);
        return ROAR_ERR_OOM;
    }
    uint32_t n_close = 0u;
    int rc = ROAR_OK;

    pthread_mutex_lock(&st->cache_mu);
    for (uint32_t s = 0u; s < sc; s++) {
        roar_slab_info_t* si = roar_slab_info(st, s);
        if ((si->flags & ROAR_SLAB_LIVE) == 0u || si->live_slots == si->committed_slots)
            continue;
        rc = roar_slab_ensure_mapped_locked(st, s, 0);
        if (rc != ROAR_OK)
            break;
        roar_slab_rt_t* rt = roar_slab_rt(st, s);
        if (roar_slab_pin_sum(rt) > 0u) {
            rc = ROAR_ERR_BUSY;
            break;
        }
        size_t new_bytes = (size_t)si->live_slots * psize;

        if (is_disk) {
            char spath[PATH_MAX], tpath[PATH_MAX];
            rc = roar_slab_path(st->dir_path, s, spath);
            int n = snprintf(tpath, PATH_MAX, "%s/s%08x.compact", st->dir_path, s);
            if (rc != ROAR_OK || n <= 0 || (size_t)n >= PATH_MAX) {
                rc = ROAR_ERR_INVALID;
                break;
            }
            int tfd = open(tpath, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
            if (tfd < 0) {
                rc = ROAR_ERR_IO;
                break;
            }
            if (new_bytes > 0u) {
                rc = roar_sys_prealloc_extend(tfd, 0u, new_bytes);
                if (rc == ROAR_OK) {
                    void* dst_mb = mmap(NULL, new_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, tfd, 0);
                    if (dst_mb == MAP_FAILED) {
                        rc = ROAR_ERR_IO;
                    } else {
                        uint8_t* dst = (uint8_t*)dst_mb;
                        uint32_t dst_slot = 0u;
                        for (uint32_t p = 0u; p < pc; p++) {
                            const roar_part_entry_t* e = roar_part_info_const(st, p);
                            if ((e->flags & ROAR_PART_FREE) != 0u || ROAR_UNPACK_SLAB_ID(e->slab_slot) != s)
                                continue;
                            if (dst_slot >= si->live_slots) {
                                rc = ROAR_ERR_CORRUPT;
                                break;
                            }
                            uint32_t src_slot = ROAR_UNPACK_SLOT_IDX(e->slab_slot);
                            size_t clen = roar_part_crc_len(st, e);
                            memcpy(dst + (size_t)dst_slot * psize, rt->base + (size_t)src_slot * psize, clen);
                            dst_slot++;
                        }
                        if (rc == ROAR_OK && dst_slot != si->live_slots)
                            rc = ROAR_ERR_CORRUPT;
                        roar_sys_evict_cold(dst_mb, new_bytes, 1, 0);
                        (void)munmap(dst_mb, new_bytes);
                    }
                }
            }
            if (close(tfd) != 0 && rc == ROAR_OK)
                rc = ROAR_ERR_IO;
            if (rc != ROAR_OK) {
                (void)unlink(tpath);
                break;
            }
            // Stamp & persist DIRTY tombstone on active superblock BEFORE rename() so crash fails closed
            roar_mark_dirty_hdr_only(st);
            rc = roar_sys_persist_range(
                st->meta_fd, st->meta_base, (size_t)st->active_slot * ROAR_PAGE_SIZE, ROAR_PAGE_SIZE);
            if (rc == ROAR_OK)
                rc = roar_sys_barrier(st->meta_fd, 0);
            if (rc != ROAR_OK) {
                (void)unlink(tpath);
                break;
            }
            atomic_store_explicit(&rt->base_atomic, NULL, memory_order_relaxed);
            atomic_thread_fence(memory_order_seq_cst);
            if (roar_slab_pin_sum(rt) > 0u) {
                atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
                (void)unlink(tpath);
                rc = ROAR_ERR_BUSY;
                break;
            }
            if (rename(tpath, spath) != 0) {
                atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
                (void)unlink(tpath);
                rc = ROAR_ERR_IO;
                break;
            }
            roar_clear_slab_clock_locked(st, s);
            roar_sys_unmap(rt->base, rt->reserved_bytes);
            if (rt->fd >= 0 && n_close < need_close_cap)
                close_fds[n_close++] = rt->fd;
            roar_mapped_sub(st, rt->mapped_bytes);
            st->mapped_slab_count--;
            rt->base = NULL;
            rt->fd = -1;
            rt->is_mapped = 0u;
            rt->mapped_bytes = 0u;
            atomic_store_explicit(&rt->ro_map, 0u, memory_order_relaxed);
        } else {
            uint32_t dst_slot = 0u;
            for (uint32_t p = 0u; p < pc; p++) {
                const roar_part_entry_t* e = roar_part_info_const(st, p);
                if ((e->flags & ROAR_PART_FREE) != 0u || ROAR_UNPACK_SLAB_ID(e->slab_slot) != s)
                    continue;
                if (dst_slot >= si->live_slots) {
                    rc = ROAR_ERR_CORRUPT;
                    break;
                }
                uint32_t src_slot = ROAR_UNPACK_SLOT_IDX(e->slab_slot);
                memcpy(tmp + (size_t)dst_slot * psize, rt->base + (size_t)src_slot * psize, psize);
                dst_slot++;
            }
            if (rc == ROAR_OK && dst_slot != si->live_slots)
                rc = ROAR_ERR_CORRUPT;
            if (rc != ROAR_OK)
                break;
            atomic_store_explicit(&rt->base_atomic, NULL, memory_order_relaxed);
            atomic_thread_fence(memory_order_seq_cst);
            if (roar_slab_pin_sum(rt) > 0u) {
                atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
                rc = ROAR_ERR_BUSY;
                break;
            }
            if (new_bytes > 0u)
                memcpy(rt->base, tmp, new_bytes);
            if (rt->mapped_bytes > new_bytes) {
                size_t tail = rt->mapped_bytes - new_bytes;
                if (rt->is_heap)
                    memset(rt->base + new_bytes, 0, tail);
                else
                    roar_sys_zero_anon(rt->base + new_bytes, tail);
                roar_mapped_sub(st, tail);
                rt->mapped_bytes = new_bytes;
            }
            atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
        }

        // Rebuild slot->part_id map and dirty_slots for the compacted slab
        memset(rt->dirty_slots, 0, sizeof(rt->dirty_slots));
        if (rt->slot_part_id) {
            for (uint32_t k = 0u; k < rt->slot_part_cap; k++)
                rt->slot_part_id[k] = ROAR_INVALID_ID;
        }
        uint32_t wslot = 0u;
        for (uint32_t p = 0u; p < pc; p++) {
            roar_part_entry_t* e = roar_part_info(st, p);
            if ((e->flags & ROAR_PART_FREE) != 0u) {
                if (e->slab_slot != ROAR_INVALID_ID && ROAR_UNPACK_SLAB_ID(e->slab_slot) == s) {
                    e->slab_slot = ROAR_INVALID_ID;
                    roar_mark_part_blk_dirty(st, p);
                }
                continue;
            }
            if (ROAR_UNPACK_SLAB_ID(e->slab_slot) != s)
                continue;
            uint32_t ns = wslot++;
            e->slab_slot = ROAR_PACK_SLAB_SLOT(s, ns);
            e->flags |= ROAR_PART_DIRTY;
            e->dirty_gen = atomic_fetch_add_explicit(&st->write_gen, 1u, memory_order_relaxed) + 1u;
            roar_slab_mark_slot_dirty(st, s, ns, p);
            roar_mark_part_blk_dirty(st, p);
        }
        si->committed_bytes = (uint32_t)new_bytes;
        si->committed_slots = wslot;
        si->live_slots = wslot;
        si->flags |= ROAR_SLAB_DIRTY;
        roar_mark_slab_blk_dirty(st, s);
        roar_mark_dirty_hdr_only(st);
    }
    pthread_mutex_unlock(&st->cache_mu);
    roar_rwlock_wunlock(&st->store_lock);
    for (uint32_t i = 0u; i < n_close; i++)
        close(close_fds[i]);
    free(close_fds);
    free(tmp);
    return rc;
}

void roar_store_stats(roar_store_t* st, roar_stats_t* out)
{
    if (!st || !out)
        return;
    memset(out, 0, sizeof(*out));
    const roar_meta_hdr_t* h = &st->live_hdr;
    uint32_t pc = h->part_count;
    uint32_t sc = h->slab_count;

    out->partition_size = st->part_size;
    out->meta_partition_size = st->meta_part_size;
    out->max_resident_bytes = st->max_resident_bytes;
    out->part_count = pc;
    out->meta_part_count = (uint64_t)h->meta_blk_count + (uint64_t)h->idx_blk_count;
    out->slab_count = sc;
    out->bg_hints = st->bg_hints;
    out->persist_count = st->persist_count;
    out->is_disk = st->is_disk;
    out->read_only = st->read_only;

    uint32_t live = 0u, dirty = 0u;
    for (uint32_t p = 0u; p < pc; p++) {
        uint32_t fl = roar_part_info_const(st, p)->flags;
        if ((fl & ROAR_PART_FREE) == 0u) {
            live++;
            if ((fl & ROAR_PART_DIRTY) != 0u)
                dirty++;
        }
    }
    out->live_parts = live;
    out->dirty_parts = dirty;

    uint64_t disk = st->is_disk ? (st->meta_committed + st->idx_committed) : 0u;
    uint64_t res = roar_sys_resident_bytes(st->meta_fd, st->meta_base, st->meta_committed, st->is_disk);
    if (st->idx_base && st->idx_committed > 0u)
        res += roar_sys_resident_bytes(st->idx_fd, st->idx_base, st->idx_committed, st->is_disk);

    uint8_t any_mmap = st->is_disk ? 1u : 0u;
    pthread_mutex_lock(&st->cache_mu);
    out->mapped_slabs = st->mapped_slab_count;
    out->mapped_bytes = st->mapped_bytes_total + st->meta_committed + st->idx_committed;
    for (uint32_t s = 0u; s < sc; s++) {
        const roar_slab_info_t* si = roar_slab_info_const(st, s);
        if ((si->flags & ROAR_SLAB_LIVE) != 0u && st->is_disk)
            disk += si->committed_bytes;
        const roar_slab_rt_t* rt = roar_slab_rt(st, s);
        if (rt->is_mapped && rt->base) {
            if (rt->is_heap) {
                res += rt->mapped_bytes;
            } else {
                any_mmap = 1u;
                res += roar_sys_resident_bytes(rt->fd, rt->base, rt->mapped_bytes, st->is_disk);
            }
        }
    }
    pthread_mutex_unlock(&st->cache_mu);

    out->resident_bytes = res;
    out->disk_bytes = disk;
    out->using_mmap = any_mmap;
}

int roar_store_promote_if_heap(roar_store_t* st)
{
    if (!st || st->is_disk || atomic_load_explicit(&st->closed, memory_order_acquire))
        return ROAR_OK;
    pthread_mutex_lock(&st->cache_mu);
    if (st->live_hdr.slab_count > 0u && st->slabs_c0 && st->slabs_c0[0].is_mapped && st->slabs_c0[0].is_heap) {
        roar_slab_rt_t* rt = &st->slabs_c0[0];
        atomic_store_explicit(&rt->base_atomic, NULL, memory_order_relaxed);
        atomic_thread_fence(memory_order_seq_cst);
        if (roar_slab_pin_sum(rt) > 0u) {
            atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
            pthread_mutex_unlock(&st->cache_mu);
            return ROAR_ERR_BUSY;
        }
        size_t bytes = rt->mapped_bytes;
        uint8_t* ab = (uint8_t*)roar_sys_map_anon_reserve(bytes, ROAR_SLAB_BYTES);
        if (!ab) {
            atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
            pthread_mutex_unlock(&st->cache_mu);
            return ROAR_ERR_OOM;
        }
        memcpy(ab, rt->base, bytes);
        free(rt->base);
        rt->base = ab;
        rt->reserved_bytes = ROAR_SLAB_BYTES;
        rt->is_heap = 0u;
        atomic_store_explicit(&rt->base_atomic, ab, memory_order_release);
    }
    pthread_mutex_unlock(&st->cache_mu);
    return ROAR_OK;
}

