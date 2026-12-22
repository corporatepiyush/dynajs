#include "hd-store.h"
#include "hd-sys.h"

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
#define HD_ASAN_BUILD 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define HD_ASAN_BUILD 1
#endif
#endif

#if UINTPTR_MAX == UINT64_MAX && !defined(HD_ASAN_BUILD)
#define HD_META_RESERVE_BYTES (512u * 1024u * 1024u)
#define HD_IDX_RESERVE_BYTES (512u * 1024u * 1024u)
#elif UINTPTR_MAX == UINT64_MAX
#define HD_META_RESERVE_BYTES (256u * 1024u * 1024u)
#define HD_IDX_RESERVE_BYTES (256u * 1024u * 1024u)
#else
#define HD_META_RESERVE_BYTES (64u * 1024u * 1024u)
#define HD_IDX_RESERVE_BYTES (64u * 1024u * 1024u)
#endif

#define HD_BG_DIRTY_WATERMARK (32u * 1024u * 1024u)
#define HD_PIN_SHARDS 8u
#define HD_SLAB_DIRTY_WORDS 16u
#define HD_PCLK_RESIDENT 1u
#define HD_PCLK_REF 2u
#define HD_SLAB_CHUNK_SHIFT 4u
#define HD_SLAB_CHUNK_SIZE (1u << HD_SLAB_CHUNK_SHIFT)
#define HD_SLAB_CHUNK_MASK (HD_SLAB_CHUNK_SIZE - 1u)
#define HD_PART_RT_CHUNK_SHIFT 8u
#define HD_PART_RT_CHUNK_SIZE (1u << HD_PART_RT_CHUNK_SHIFT)
#define HD_PART_RT_CHUNK_MASK (HD_PART_RT_CHUNK_SIZE - 1u)

#if defined(__APPLE__) && defined(__aarch64__)
#define HD_PIN_PAD 124u
#else
#define HD_PIN_PAD 60u
#endif

typedef struct {
    _Alignas(64) _Atomic uint32_t count;
    uint8_t pad[HD_PIN_PAD];
} hd_pin_shard_t;

_Static_assert(sizeof(hd_pin_shard_t) == 64u || sizeof(hd_pin_shard_t) == 128u, "hd_pin_shard_t cache-line size");

typedef struct {
    _Atomic(uint8_t*) base_atomic;
    uint8_t* base;
    size_t reserved_bytes;
    size_t mapped_bytes;
    uint64_t lru_tick;
    uint64_t dirty_slots[HD_SLAB_DIRTY_WORDS];
    uint32_t* slot_part_id;
    uint32_t slot_part_cap;
    _Atomic uint32_t ro_map;
    int fd;
    uint8_t is_heap;
    uint8_t is_mapped;
    uint8_t read_only_map;
    uint8_t unlinked;
    _Alignas(64) hd_pin_shard_t pins[HD_PIN_SHARDS];
} hd_slab_rt_t;

_Static_assert(sizeof(hd_slab_rt_t) % 64u == 0u, "hd_slab_rt_t must be 64B aligned");

static void* hd_alloc_aligned64(size_t sz)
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

static inline uint32_t hd_pin_shard_idx(void)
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

static inline uint32_t hd_slab_pin_sum(const hd_slab_rt_t* rt)
{
    uint32_t sum = 0u;
    for (uint32_t i = 0; i < HD_PIN_SHARDS; i++)
        sum += atomic_load_explicit(&rt->pins[i].count, memory_order_acquire);
    return sum;
}

static inline void hd_slab_rt_init_atomics(hd_slab_rt_t* rt)
{
    atomic_init(&rt->base_atomic, NULL);
    atomic_init(&rt->ro_map, 0u);
    for (uint32_t i = 0; i < HD_PIN_SHARDS; i++)
        atomic_init(&rt->pins[i].count, 0u);
}

typedef struct {
    uint64_t epoch;
    uint64_t lo;
    uint64_t hi;
    uint64_t pad0;
} hd_val_ret_t;

_Static_assert(sizeof(hd_val_ret_t) == 32u, "hd_val_ret_t 32B aligned");

struct hd_store {
    // Prefix MUST match hd_store_prefix_t at offset 0 for zero-call inline accessors in mds-store.h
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
    hd_slab_info_t* slab_blk0;
    _Atomic(hd_slab_info_t**) slab_blks;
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
    hd_slab_rt_t* slabs_c0;
    _Atomic(hd_slab_rt_t**) slab_chunks;
    uint32_t slab_chunks_cnt;
    uint32_t slab_chunks_cap;
    hd_rwlock_t* part_locks_c0;
    _Atomic(hd_rwlock_t**) part_lock_chunks;
    _Atomic uint8_t* part_clock_c0;
    _Atomic(_Atomic uint8_t**) part_clock_chunks;
    uint32_t part_rt_chunks_cnt;
    uint32_t part_rt_chunks_cap;
    _Atomic uint32_t slabs_rt_cap;
    _Atomic uint32_t part_locks_cap;
    uint32_t slots_per_slab;
    uint32_t mapped_slab_count;
    uint32_t clock_hand;
    hd_kind_t kind;
    hd_rwlock_t store_lock;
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
    _Atomic uint32_t val_npins_a;
    _Atomic uint32_t val_nret_a;
    uint64_t val_epoch;
    uint64_t* val_pins;
    uint32_t val_npins;
    uint32_t val_cap_pins;
    hd_val_ret_t* val_ret;
    uint32_t val_nret;
    uint32_t val_cap_ret;
    hd_val_reclaim_fn val_reclaim_fn;
    _Alignas(64) hd_meta_hdr_t live_hdr;
};

_Static_assert(offsetof(struct hd_store, active_hdr) == offsetof(hd_store_prefix_t, active_hdr), "prefix active_hdr");
_Static_assert(offsetof(struct hd_store, part_blk0) == offsetof(hd_store_prefix_t, part_blk0), "prefix part_blk0");
_Static_assert(offsetof(struct hd_store, part_blks) == offsetof(hd_store_prefix_t, part_blks), "prefix part_blks");
_Static_assert(offsetof(struct hd_store, idx_base) == offsetof(hd_store_prefix_t, idx_base), "prefix idx_base");
_Static_assert(offsetof(struct hd_store, part_size) == offsetof(hd_store_prefix_t, part_size), "prefix part_size");
_Static_assert(
    offsetof(struct hd_store, meta_part_size) == offsetof(hd_store_prefix_t, meta_part_size), "prefix meta_part");
_Static_assert(
    offsetof(struct hd_store, part_blk_mask) == offsetof(hd_store_prefix_t, part_blk_mask), "prefix part_blk_mask");
_Static_assert(offsetof(struct hd_store, part_shift) == offsetof(hd_store_prefix_t, part_shift), "prefix part_shift");
_Static_assert(
    offsetof(struct hd_store, part_blk_shift) == offsetof(hd_store_prefix_t, part_blk_shift), "prefix pblk_shift");
_Static_assert(offsetof(struct hd_store, is_disk) == offsetof(hd_store_prefix_t, is_disk), "prefix is_disk");
_Static_assert(offsetof(struct hd_store, read_only) == offsetof(hd_store_prefix_t, read_only), "prefix read_only");
_Static_assert(offsetof(struct hd_store, closed) == offsetof(hd_store_prefix_t, closed), "prefix closed");

static inline size_t hd_align4k(size_t n)
{
    return (n + (HD_PAGE_SIZE - 1u)) & ~(size_t)(HD_PAGE_SIZE - 1u);
}

static inline uint32_t hd_mblk_pack(uint32_t kind, uint32_t seq)
{
    return (kind << HD_MBLK_KIND_SHIFT) | (seq & HD_MBLK_SEQ_MASK);
}

static inline uint32_t hd_mblk_kind(uint32_t ks)
{
    return ks >> HD_MBLK_KIND_SHIFT;
}

static inline uint32_t hd_mblk_seq(uint32_t ks)
{
    return ks & HD_MBLK_SEQ_MASK;
}

static inline uint32_t hd_dir0_cap(uint32_t mps)
{
    return (mps - 8192u) / (uint32_t)sizeof(hd_mblk_ent_t);
}

static inline uint32_t hd_dirx_cap(uint32_t mps)
{
    return (mps - (uint32_t)sizeof(hd_mblk_dir_hdr_t)) / (uint32_t)sizeof(hd_mblk_ent_t);
}

static inline hd_slab_info_t* hd_slab_info(hd_store_t* st, uint32_t slab_id)
{
    if (__builtin_expect(slab_id <= st->slab_blk_mask, 1))
        return &st->slab_blk0[slab_id];
    hd_slab_info_t** blks = atomic_load_explicit(&st->slab_blks, memory_order_acquire);
    return &blks[slab_id >> st->slab_blk_shift][slab_id & st->slab_blk_mask];
}

static inline const hd_slab_info_t* hd_slab_info_const(const hd_store_t* st, uint32_t slab_id)
{
    if (__builtin_expect(slab_id <= st->slab_blk_mask, 1))
        return &st->slab_blk0[slab_id];
    hd_slab_info_t** blks = atomic_load_explicit(&st->slab_blks, memory_order_acquire);
    return &blks[slab_id >> st->slab_blk_shift][slab_id & st->slab_blk_mask];
}

static inline hd_part_entry_t* hd_part_info(hd_store_t* st, uint32_t part_id)
{
    if (__builtin_expect(part_id <= st->part_blk_mask, 1))
        return &st->part_blk0[part_id];
    hd_part_entry_t** blks = atomic_load_explicit(&st->part_blks, memory_order_acquire);
    return &blks[part_id >> st->part_blk_shift][part_id & st->part_blk_mask];
}

static inline const hd_part_entry_t* hd_part_info_const(const hd_store_t* st, uint32_t part_id)
{
    if (__builtin_expect(part_id <= st->part_blk_mask, 1))
        return &st->part_blk0[part_id];
    hd_part_entry_t** blks = atomic_load_explicit(&st->part_blks, memory_order_acquire);
    return &blks[part_id >> st->part_blk_shift][part_id & st->part_blk_mask];
}

static inline hd_slab_rt_t* hd_slab_rt(const hd_store_t* st, uint32_t sid)
{
    if (__builtin_expect(sid <= HD_SLAB_CHUNK_MASK, 1))
        return &st->slabs_c0[sid];
    hd_slab_rt_t** cs = atomic_load_explicit(&st->slab_chunks, memory_order_acquire);
    return &cs[sid >> HD_SLAB_CHUNK_SHIFT][sid & HD_SLAB_CHUNK_MASK];
}

static inline hd_rwlock_t* hd_part_lock(const hd_store_t* st, uint32_t pid)
{
    if (__builtin_expect(pid <= HD_PART_RT_CHUNK_MASK, 1))
        return &st->part_locks_c0[pid];
    hd_rwlock_t** cs = atomic_load_explicit(&st->part_lock_chunks, memory_order_acquire);
    return &cs[pid >> HD_PART_RT_CHUNK_SHIFT][pid & HD_PART_RT_CHUNK_MASK];
}

static inline _Atomic uint8_t* hd_part_clk(const hd_store_t* st, uint32_t pid)
{
    if (__builtin_expect(pid <= HD_PART_RT_CHUNK_MASK, 1))
        return &st->part_clock_c0[pid];
    _Atomic uint8_t** cs = atomic_load_explicit(&st->part_clock_chunks, memory_order_acquire);
    return &cs[pid >> HD_PART_RT_CHUNK_SHIFT][pid & HD_PART_RT_CHUNK_MASK];
}

static int hd_pwrite_all(int fd, const void* buf, size_t len, off_t off)
{
    const uint8_t* p = (const uint8_t*)buf;
    size_t done = 0u;
    while (done < len) {
        ssize_t n = pwrite(fd, p + done, len - done, off + (off_t)done);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return HD_ERR_IO;
        }
        if (n == 0)
            return HD_ERR_IO;
        done += (size_t)n;
    }
    return HD_OK;
}

static inline size_t hd_part_crc_len(const hd_store_t* st, const hd_part_entry_t* pe)
{
    if (st->part_size > HD_MIN_PART_SIZE && pe->used_bytes > 0u && pe->used_bytes < st->part_size) {
        size_t u = hd_align4k((size_t)pe->used_bytes);
        return (u < st->part_size) ? u : (size_t)st->part_size;
    }
    return (size_t)st->part_size;
}

static inline void hd_mark_slab_blk_dirty(hd_store_t* st, uint32_t slab_id)
{
    uint32_t b = slab_id >> st->slab_blk_shift;
    if (b < st->slab_blks_cnt && st->slab_blk_dirty)
        st->slab_blk_dirty[b] = 1u;
}

static inline void hd_mark_part_blk_dirty(hd_store_t* st, uint32_t part_id)
{
    uint32_t b = part_id >> st->part_blk_shift;
    if (b < st->part_blks_cnt && st->part_blk_dirty)
        st->part_blk_dirty[b] = 1u;
}

static int hd_retire_ptr(hd_store_t* st, void* ptr)
{
    if (!ptr)
        return HD_OK;
    if (st->nretired == st->cap_retired) {
        uint32_t nc = st->cap_retired ? (st->cap_retired << 1) : 16u;
        void** np = (void**)realloc(st->retired_ptrs, (size_t)nc * sizeof(*np));
        if (!np)
            return HD_ERR_OOM;
        st->retired_ptrs = np;
        st->cap_retired = nc;
    }
    st->retired_ptrs[st->nretired++] = ptr;
    return HD_OK;
}

static inline void hd_mapped_add(hd_store_t* st, size_t delta)
{
    st->mapped_bytes_total += delta;
}

static inline void hd_mapped_sub(hd_store_t* st, size_t delta)
{
    if (st->mapped_bytes_total >= delta)
        st->mapped_bytes_total -= delta;
    else
        st->mapped_bytes_total = 0u;
}

static inline void hd_resident_add(hd_store_t* st, size_t delta)
{
    atomic_fetch_add_explicit(&st->resident_bytes_est, (uint64_t)delta, memory_order_relaxed);
}

static inline void hd_resident_sub(hd_store_t* st, size_t delta)
{
    uint64_t cur = atomic_load_explicit(&st->resident_bytes_est, memory_order_relaxed);
    while (cur > 0u) {
        uint64_t next = (cur >= (uint64_t)delta) ? (cur - (uint64_t)delta) : 0u;
        if (atomic_compare_exchange_weak_explicit(
                &st->resident_bytes_est, &cur, next, memory_order_relaxed, memory_order_relaxed))
            break;
    }
}

static int hd_build_path(const char* dir, const char* name, char out[PATH_MAX])
{
    int n = snprintf(out, PATH_MAX, "%s/%s", dir, name);
    return (n > 0 && (size_t)n < PATH_MAX) ? HD_OK : HD_ERR_INVALID;
}

static int hd_slab_path(const char* dir, uint32_t slab_id, char out[PATH_MAX])
{
    int n = snprintf(out, PATH_MAX, "%s/s%08x.part", dir, slab_id);
    return (n > 0 && (size_t)n < PATH_MAX) ? HD_OK : HD_ERR_INVALID;
}

static uint32_t hd_compute_hdr_crc(const hd_meta_hdr_t* h)
{
    hd_meta_hdr_t tmp;
    memcpy(&tmp, h, sizeof(tmp));
    tmp.header_crc32c = 0u;
    return hd_crc32c(&tmp, sizeof(tmp));
}

static inline hd_meta_hdr_t* hd_disk_slot(hd_store_t* st, uint32_t slot)
{
    return (hd_meta_hdr_t*)(void*)(st->meta_base + (size_t)(slot & 1u) * HD_PAGE_SIZE);
}

static inline const hd_meta_hdr_t* hd_disk_slot_const(const hd_store_t* st, uint32_t slot)
{
    return (const hd_meta_hdr_t*)(const void*)(st->meta_base + (size_t)(slot & 1u) * HD_PAGE_SIZE);
}

// Locate directory entry `idx` across Block 0 inline table + overflow HD_MBLK_DIR blocks
static hd_mblk_ent_t* hd_dir_entry_at(hd_store_t* st, uint32_t idx)
{
    uint32_t c0 = hd_dir0_cap(st->meta_part_size);
    if (idx < c0) {
        hd_mblk_ent_t* base = (hd_mblk_ent_t*)(void*)(st->meta_base + 8192u);
        return &base[idx];
    }
    uint32_t rem = idx - c0;
    uint32_t cx = hd_dirx_cap(st->meta_part_size);
    uint32_t dblk = rem / cx;
    uint32_t off = rem - dblk * cx;
    if (dblk >= st->dir_blks_cnt)
        return NULL;
    uint32_t phys = st->dir_blk_phys[dblk];
    uint8_t* ptr = st->meta_base + (size_t)phys * st->meta_part_size + sizeof(hd_mblk_dir_hdr_t);
    return &((hd_mblk_ent_t*)(void*)ptr)[off];
}

static const hd_mblk_ent_t* hd_dir_entry_at_const(const hd_store_t* st, uint32_t idx)
{
    uint32_t c0 = hd_dir0_cap(st->meta_part_size);
    if (idx < c0) {
        const hd_mblk_ent_t* base = (const hd_mblk_ent_t*)(const void*)(st->meta_base + 8192u);
        return &base[idx];
    }
    uint32_t rem = idx - c0;
    uint32_t cx = hd_dirx_cap(st->meta_part_size);
    uint32_t dblk = rem / cx;
    uint32_t off = rem - dblk * cx;
    if (dblk >= st->dir_blks_cnt)
        return NULL;
    uint32_t phys = st->dir_blk_phys[dblk];
    const uint8_t* ptr = st->meta_base + (size_t)phys * st->meta_part_size + sizeof(hd_mblk_dir_hdr_t);
    return &((const hd_mblk_ent_t*)(const void*)ptr)[off];
}

static int hd_meta_append_blk(hd_store_t* st, uint32_t* out_phys)
{
    hd_meta_hdr_t* h = &st->live_hdr;
    uint32_t blk = h->meta_blk_count;
    size_t new_bytes = (size_t)(blk + 1u) * st->meta_part_size;
    if (new_bytes > st->meta_reserved)
        return HD_ERR_FULL;
    if (new_bytes > st->meta_committed) {
        if (st->is_disk) {
            int rc = hd_sys_prealloc_extend(st->meta_fd, st->meta_committed, new_bytes);
            if (rc != HD_OK)
                return rc;
            rc = hd_sys_map_file_grow(st->meta_base, st->meta_fd, st->meta_committed, new_bytes, st->meta_reserved, 0);
            if (rc != HD_OK)
                return rc;
        } else {
            int rc = hd_sys_map_anon_grow(st->meta_base, st->meta_committed, new_bytes, st->meta_reserved);
            if (rc != HD_OK)
                return rc;
        }
        st->meta_committed = new_bytes;
    }
    h->meta_blk_count = blk + 1u;
    *out_phys = blk;
    return HD_OK;
}

static int hd_dir_alloc_entry(hd_store_t* st, uint32_t kind, uint32_t seq, uint32_t phys_blk, uint32_t* out_idx)
{
    hd_meta_hdr_t* h = &st->live_hdr;
    uint32_t idx = h->dir_ent_count;
    uint32_t c0 = hd_dir0_cap(st->meta_part_size);
    uint32_t cx = hd_dirx_cap(st->meta_part_size);
    uint32_t total_cap = c0 + st->dir_blks_cnt * cx;
    if (idx >= total_cap) {
        uint32_t dphys = 0u;
        int rc = hd_meta_append_blk(st, &dphys);
        if (rc != HD_OK)
            return rc;
        if (st->dir_blks_cnt == st->dir_blks_cap) {
            uint32_t nc = st->dir_blks_cap ? (st->dir_blks_cap << 1) : 4u;
            uint32_t* np = (uint32_t*)realloc(st->dir_blk_phys, (size_t)nc * sizeof(*np));
            if (!np) {
                h->meta_blk_count--;
                return HD_ERR_OOM;
            }
            st->dir_blk_phys = np;
            st->dir_blks_cap = nc;
        }
        hd_mblk_dir_hdr_t* dh = (hd_mblk_dir_hdr_t*)(void*)(st->meta_base + (size_t)dphys * st->meta_part_size);
        dh->magic = HD_MBLK_DIR_MAGIC;
        dh->next_dir_blk = 0u;
        dh->count = 0u;
        dh->reserved0 = 0u;
        if (st->dir_blks_cnt == 0u) {
            h->dir_ext_head = dphys;
        } else {
            uint32_t prev_phys = st->dir_blk_phys[st->dir_blks_cnt - 1u];
            hd_mblk_dir_hdr_t* ph
                = (hd_mblk_dir_hdr_t*)(void*)(st->meta_base + (size_t)prev_phys * st->meta_part_size);
            ph->next_dir_blk = dphys;
        }
        st->dir_blk_phys[st->dir_blks_cnt++] = dphys;
    }
    hd_mblk_ent_t* e = hd_dir_entry_at(st, idx);
    if (!e)
        return HD_ERR_CORRUPT;
    e->kind_seq = hd_mblk_pack(kind, seq);
    e->phys_blk = phys_blk;
    e->crc32c = 0u;
    e->used_len = 0u;
    if (idx >= c0) {
        uint32_t dblk = (idx - c0) / cx;
        uint32_t dphys = st->dir_blk_phys[dblk];
        hd_mblk_dir_hdr_t* dh = (hd_mblk_dir_hdr_t*)(void*)(st->meta_base + (size_t)dphys * st->meta_part_size);
        dh->count++;
    }
    h->dir_ent_count = idx + 1u;
    if (out_idx)
        *out_idx = idx;
    return HD_OK;
}

static int hd_add_slab_meta_blk(hd_store_t* st)
{
    uint32_t seq = st->slab_blks_cnt;
    hd_slab_info_t** old_blks = atomic_load_explicit(&st->slab_blks, memory_order_relaxed);
    hd_slab_info_t** nb = NULL;
    uint32_t nc = st->slab_blks_cap;
    if (seq >= st->slab_blks_cap) {
        nc = st->slab_blks_cap ? (st->slab_blks_cap << 1) : 4u;
        nb = (hd_slab_info_t**)calloc((size_t)nc, sizeof(*nb));
        if (!nb)
            return HD_ERR_OOM;
        if (old_blks && seq > 0u)
            memcpy(nb, old_blks, (size_t)seq * sizeof(*nb));
        uint32_t* nd = (uint32_t*)realloc(st->slab_blk_dir, (size_t)nc * sizeof(*nd));
        if (!nd) {
            free(nb);
            return HD_ERR_OOM;
        }
        st->slab_blk_dir = nd;
        uint8_t* nfl = (uint8_t*)realloc(st->slab_blk_dirty, (size_t)nc * sizeof(*nfl));
        if (!nfl) {
            free(nb);
            return HD_ERR_OOM;
        }
        st->slab_blk_dirty = nfl;
    }
    uint32_t phys = 0u;
    int rc = hd_meta_append_blk(st, &phys);
    if (rc != HD_OK) {
        free(nb);
        return rc;
    }
    uint32_t didx = 0u;
    rc = hd_dir_alloc_entry(st, HD_MBLK_SLAB, seq, phys, &didx);
    if (rc != HD_OK) {
        free(nb);
        return rc;
    }
    hd_slab_info_t* blk_ptr = (hd_slab_info_t*)(void*)(st->meta_base + (size_t)phys * st->meta_part_size);
    if (nb) {
        nb[seq] = blk_ptr;
        if (old_blks) {
            int rrc = hd_retire_ptr(st, old_blks);
            if (rrc != HD_OK) {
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
    st->live_hdr.slab_cap = st->slab_blks_cnt * (st->meta_part_size / (uint32_t)sizeof(hd_slab_info_t));
    return HD_OK;
}

static int hd_add_part_meta_blk(hd_store_t* st)
{
    uint32_t seq = st->part_blks_cnt;
    hd_part_entry_t** old_blks = atomic_load_explicit(&st->part_blks, memory_order_relaxed);
    hd_part_entry_t** nb = NULL;
    uint32_t nc = st->part_blks_cap;
    if (seq >= st->part_blks_cap) {
        nc = st->part_blks_cap ? (st->part_blks_cap << 1) : 4u;
        nb = (hd_part_entry_t**)calloc((size_t)nc, sizeof(*nb));
        if (!nb)
            return HD_ERR_OOM;
        if (old_blks && seq > 0u)
            memcpy(nb, old_blks, (size_t)seq * sizeof(*nb));
        uint32_t* nd = (uint32_t*)realloc(st->part_blk_dir, (size_t)nc * sizeof(*nd));
        if (!nd) {
            free(nb);
            return HD_ERR_OOM;
        }
        st->part_blk_dir = nd;
        uint8_t* nfl = (uint8_t*)realloc(st->part_blk_dirty, (size_t)nc * sizeof(*nfl));
        if (!nfl) {
            free(nb);
            return HD_ERR_OOM;
        }
        st->part_blk_dirty = nfl;
    }
    uint32_t phys = 0u;
    int rc = hd_meta_append_blk(st, &phys);
    if (rc != HD_OK) {
        free(nb);
        return rc;
    }
    uint32_t didx = 0u;
    rc = hd_dir_alloc_entry(st, HD_MBLK_PART, seq, phys, &didx);
    if (rc != HD_OK) {
        free(nb);
        return rc;
    }
    hd_part_entry_t* blk_ptr = (hd_part_entry_t*)(void*)(st->meta_base + (size_t)phys * st->meta_part_size);
    if (nb) {
        nb[seq] = blk_ptr;
        if (old_blks) {
            int rrc = hd_retire_ptr(st, old_blks);
            if (rrc != HD_OK) {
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
    st->live_hdr.part_cap = st->part_blks_cnt * (st->meta_part_size / (uint32_t)sizeof(hd_part_entry_t));
    return HD_OK;
}

static int hd_ensure_rt_arrays(hd_store_t* st, uint32_t need_slabs, uint32_t need_parts)
{
    uint32_t cur_sc = atomic_load_explicit(&st->slabs_rt_cap, memory_order_relaxed);
    if (need_slabs > cur_sc) {
        uint32_t need_chunks = (need_slabs + HD_SLAB_CHUNK_MASK) >> HD_SLAB_CHUNK_SHIFT;
        if (need_chunks > st->slab_chunks_cap) {
            uint32_t ncc = st->slab_chunks_cap ? st->slab_chunks_cap : 4u;
            while (ncc < need_chunks)
                ncc <<= 1;
            hd_slab_rt_t** old_cs = atomic_load_explicit(&st->slab_chunks, memory_order_relaxed);
            hd_slab_rt_t** ncs = (hd_slab_rt_t**)calloc((size_t)ncc, sizeof(*ncs));
            if (!ncs)
                return HD_ERR_OOM;
            if (old_cs && st->slab_chunks_cnt > 0u)
                memcpy(ncs, old_cs, (size_t)st->slab_chunks_cnt * sizeof(*ncs));
            if (old_cs) {
                int rrc = hd_retire_ptr(st, old_cs);
                if (rrc != HD_OK) {
                    free(ncs);
                    return rrc;
                }
            }
            atomic_store_explicit(&st->slab_chunks, ncs, memory_order_release);
            st->slab_chunks_cap = ncc;
        }
        hd_slab_rt_t** cs = atomic_load_explicit(&st->slab_chunks, memory_order_relaxed);
        while (st->slab_chunks_cnt < need_chunks) {
            hd_slab_rt_t* ch = (hd_slab_rt_t*)hd_alloc_aligned64((size_t)HD_SLAB_CHUNK_SIZE * sizeof(*ch));
            if (!ch)
                return HD_ERR_OOM;
            for (uint32_t i = 0u; i < HD_SLAB_CHUNK_SIZE; i++) {
                ch[i].fd = -1;
                hd_slab_rt_init_atomics(&ch[i]);
            }
            cs[st->slab_chunks_cnt] = ch;
            if (st->slab_chunks_cnt == 0u)
                st->slabs_c0 = ch;
            st->slab_chunks_cnt++;
            atomic_store_explicit(&st->slabs_rt_cap, st->slab_chunks_cnt << HD_SLAB_CHUNK_SHIFT, memory_order_release);
        }
    }
    uint32_t cur_pc = atomic_load_explicit(&st->part_locks_cap, memory_order_relaxed);
    if (need_parts > cur_pc) {
        uint32_t need_chunks = (need_parts + HD_PART_RT_CHUNK_MASK) >> HD_PART_RT_CHUNK_SHIFT;
        if (need_chunks > st->part_rt_chunks_cap) {
            uint32_t ncc = st->part_rt_chunks_cap ? st->part_rt_chunks_cap : 4u;
            while (ncc < need_chunks)
                ncc <<= 1;
            hd_rwlock_t** old_lc = atomic_load_explicit(&st->part_lock_chunks, memory_order_relaxed);
            _Atomic uint8_t** old_cc = atomic_load_explicit(&st->part_clock_chunks, memory_order_relaxed);
            hd_rwlock_t** nlc = (hd_rwlock_t**)calloc((size_t)ncc, sizeof(*nlc));
            _Atomic uint8_t** ncc_arr = (_Atomic uint8_t**)calloc((size_t)ncc, sizeof(*ncc_arr));
            if (!nlc || !ncc_arr) {
                free(nlc);
                free(ncc_arr);
                return HD_ERR_OOM;
            }
            if (old_lc && st->part_rt_chunks_cnt > 0u)
                memcpy(nlc, old_lc, (size_t)st->part_rt_chunks_cnt * sizeof(*nlc));
            if (old_cc && st->part_rt_chunks_cnt > 0u)
                memcpy(ncc_arr, old_cc, (size_t)st->part_rt_chunks_cnt * sizeof(*ncc_arr));
            if (old_lc && hd_retire_ptr(st, old_lc) != HD_OK) {
                free(nlc);
                free(ncc_arr);
                return HD_ERR_OOM;
            }
            if (old_cc && hd_retire_ptr(st, old_cc) != HD_OK) {
                free(nlc);
                free(ncc_arr);
                return HD_ERR_OOM;
            }
            atomic_store_explicit(&st->part_lock_chunks, nlc, memory_order_release);
            atomic_store_explicit(&st->part_clock_chunks, ncc_arr, memory_order_release);
            st->part_rt_chunks_cap = ncc;
        }
        hd_rwlock_t** lcs = atomic_load_explicit(&st->part_lock_chunks, memory_order_relaxed);
        _Atomic uint8_t** ccs = atomic_load_explicit(&st->part_clock_chunks, memory_order_relaxed);
        while (st->part_rt_chunks_cnt < need_chunks) {
            hd_rwlock_t* lch = (hd_rwlock_t*)calloc((size_t)HD_PART_RT_CHUNK_SIZE, sizeof(*lch));
            _Atomic uint8_t* cch = (_Atomic uint8_t*)calloc((size_t)HD_PART_RT_CHUNK_SIZE, sizeof(*cch));
            if (!lch || !cch) {
                free(lch);
                free(cch);
                return HD_ERR_OOM;
            }
            for (uint32_t i = 0u; i < HD_PART_RT_CHUNK_SIZE; i++) {
                hd_rwlock_init(&lch[i]);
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
                &st->part_locks_cap, st->part_rt_chunks_cnt << HD_PART_RT_CHUNK_SHIFT, memory_order_release);
        }
    }
    return HD_OK;
}

static int hd_slab_ensure_slot_map(hd_store_t* st, hd_slab_rt_t* rt)
{
    if (rt->slot_part_id && rt->slot_part_cap >= st->slots_per_slab)
        return HD_OK;
    uint32_t* nm = (uint32_t*)malloc((size_t)st->slots_per_slab * sizeof(uint32_t));
    if (!nm)
        return HD_ERR_OOM;
    for (uint32_t i = 0; i < st->slots_per_slab; i++)
        nm[i] = HD_INVALID_ID;
    free(rt->slot_part_id);
    rt->slot_part_id = nm;
    rt->slot_part_cap = st->slots_per_slab;
    return HD_OK;
}

static inline void hd_slab_mark_slot_dirty(hd_store_t* st, uint32_t sid, uint32_t slot, uint32_t part_id)
{
    if (sid >= atomic_load_explicit(&st->slabs_rt_cap, memory_order_acquire) || slot >= st->slots_per_slab)
        return;
    hd_slab_rt_t* rt = hd_slab_rt(st, sid);
    if (rt->slot_part_id && slot < rt->slot_part_cap)
        rt->slot_part_id[slot] = part_id;
    rt->dirty_slots[slot >> 6] |= (1ull << (slot & 63u));
}

static inline void hd_slab_clear_slot_dirty(hd_store_t* st, uint32_t sid, uint32_t slot)
{
    if (sid >= atomic_load_explicit(&st->slabs_rt_cap, memory_order_acquire) || slot >= st->slots_per_slab)
        return;
    hd_slab_rt(st, sid)->dirty_slots[slot >> 6] &= ~(1ull << (slot & 63u));
}

// Cold first-dirty superblock CRC stamp kept out-of-line so hot dirty markers need 0-byte stack frames
static __attribute__((noinline, cold)) void hd_stamp_dirty_hdr_cold(hd_store_t* st)
{
    hd_meta_hdr_t* h = &st->live_hdr;
    h->flags |= HD_HDR_DIRTY;
    if (st->is_disk && st->meta_base) {
        hd_meta_hdr_t* dslot = hd_disk_slot(st, st->active_slot);
        dslot->flags |= HD_HDR_DIRTY;
        dslot->header_crc32c = hd_compute_hdr_crc(dslot);
    }
}

// Mark header dirty once per persist cycle (stamps DIRTY + CRC on disk slot on first write so SIGKILL fails closed)
static inline void hd_mark_dirty_hdr_only(hd_store_t* st)
{
    if (__builtin_expect(!st || st->read_only, 0))
        return;
    atomic_fetch_add_explicit(&st->write_gen, 1u, memory_order_release);
    if (__builtin_expect((st->live_hdr.flags & HD_HDR_DIRTY) == 0u, 0))
        hd_stamp_dirty_hdr_cold(st);
}

void hd_store_mark_meta_dirty(hd_store_t* st)
{
    if (!st || st->read_only)
        return;
    st->part_dirty_all = 1u;
    st->idx_dirty_all = 1u;
    hd_mark_dirty_hdr_only(st);
}

void hd_store_mark_part_meta_dirty(hd_store_t* st, uint32_t part_id)
{
    if (!st || st->read_only)
        return;
    hd_mark_part_blk_dirty(st, part_id);
    hd_mark_dirty_hdr_only(st);
}

// Mark dirty routing blocks using power-of-2 shift instead of 64-bit division
void hd_store_mark_routing_dirty(hd_store_t* st, size_t off, size_t len)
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
    hd_mark_dirty_hdr_only(st);
}

// Update monotonic partition used_bytes high-water; skip cache_mu when existing high-water already covers write
void hd_part_set_used(hd_store_t* st, uint32_t part_id, uint32_t used_bytes)
{
    if (__builtin_expect(!st || st->read_only, 0))
        return;
    if (used_bytes > st->part_size)
        used_bytes = st->part_size;
    if (__builtin_expect(part_id < st->live_hdr.part_count, 1)) {
        const hd_part_entry_t* pe0 = hd_part_info(st, part_id);
        if (__builtin_expect((pe0->flags & HD_PART_FREE) == 0u && used_bytes <= pe0->used_bytes, 1))
            return;
    }
    pthread_mutex_lock(&st->cache_mu);
    if (part_id >= st->live_hdr.part_count) {
        pthread_mutex_unlock(&st->cache_mu);
        return;
    }
    hd_part_entry_t* pe = hd_part_info(st, part_id);
    if ((pe->flags & HD_PART_FREE) != 0u) {
        pthread_mutex_unlock(&st->cache_mu);
        return;
    }
    if (used_bytes > st->part_size)
        used_bytes = st->part_size;
    // Monotonic high-water ensures recycled partitions never miss dirty pages above align4k(used_bytes)
    if (used_bytes > pe->used_bytes) {
        pe->used_bytes = used_bytes;
        uint32_t sid = HD_UNPACK_SLAB_ID(pe->slab_slot);
        uint32_t slot = HD_UNPACK_SLOT_IDX(pe->slab_slot);
        uint64_t g = atomic_fetch_add_explicit(&st->write_gen, 1u, memory_order_relaxed) + 1u;
        pe->flags |= HD_PART_DIRTY;
        pe->flags &= ~HD_PART_SEALED;
        pe->dirty_gen = g;
        if (sid < st->live_hdr.slab_count) {
            hd_slab_info_t* si = hd_slab_info(st, sid);
            si->flags |= HD_SLAB_DIRTY;
            si->dirty_gen = g;
            hd_slab_mark_slot_dirty(st, sid, slot, part_id);
            hd_mark_slab_blk_dirty(st, sid);
        }
        hd_mark_part_blk_dirty(st, part_id);
        hd_mark_dirty_hdr_only(st);
    }
    pthread_mutex_unlock(&st->cache_mu);
}

// Recompute dirty SLAB/PART/IDX block CRCs, update Block Directory CRC, and write inactive A/B superblock slot
static inline uint32_t hd_meta_blk_crc_len(uint32_t mps, uint32_t used_len)
{
    if (mps <= HD_DEFAULT_PART_SIZE)
        return mps;
    if (used_len == 0u)
        return 0u;
    uint32_t aligned = (uint32_t)hd_align4k(used_len);
    return (aligned > mps) ? mps : aligned;
}

static int hd_flush_meta_blocks(hd_store_t* st, int clear_dirty, int sync_blocks, int full,
    hd_meta_hdr_t* out_deferred_sb, uint32_t* out_deferred_slot)
{
    hd_meta_hdr_t* h = &st->live_hdr;
    uint32_t mps = st->meta_part_size;
    uint32_t slabs_per_blk = mps / (uint32_t)sizeof(hd_slab_info_t);
    uint32_t parts_per_blk = mps / (uint32_t)sizeof(hd_part_entry_t);
    int rc = HD_OK;

    // 1. Update dirty SLAB meta blocks (retain dirty flags until meta barrier succeeds when sync_blocks != 0)
    hd_slab_info_t** sblks = atomic_load_explicit(&st->slab_blks, memory_order_acquire);
    for (uint32_t b = 0u; b < st->slab_blks_cnt; b++) {
        if (!st->slab_blk_dirty[b] && !st->part_dirty_all)
            continue;
        uint32_t start = b * slabs_per_blk;
        uint32_t cnt = (h->slab_count > start) ? (h->slab_count - start) : 0u;
        if (cnt > slabs_per_blk)
            cnt = slabs_per_blk;
        uint32_t ulen = cnt * (uint32_t)sizeof(hd_slab_info_t);
        uint32_t clen = hd_meta_blk_crc_len(mps, ulen);
        hd_mblk_ent_t* e = hd_dir_entry_at(st, st->slab_blk_dir[b]);
        if (!e)
            return HD_ERR_CORRUPT;
        e->used_len = ulen;
        e->crc32c = clen ? hd_crc32c(sblks[b], clen) : 0u;
        if (sync_blocks && st->is_disk && clen > 0u) {
            size_t off = (size_t)e->phys_blk * mps;
            rc = hd_sys_persist_range(st->meta_fd, st->meta_base, off, clen);
            if (rc != HD_OK)
                return rc;
        }
    }

    // 2. Update dirty PART meta blocks
    hd_part_entry_t** pblks = atomic_load_explicit(&st->part_blks, memory_order_acquire);
    for (uint32_t b = 0u; b < st->part_blks_cnt; b++) {
        if (!st->part_blk_dirty[b] && !st->part_dirty_all)
            continue;
        uint32_t start = b * parts_per_blk;
        uint32_t cnt = (h->part_count > start) ? (h->part_count - start) : 0u;
        if (cnt > parts_per_blk)
            cnt = parts_per_blk;
        uint32_t ulen = cnt * (uint32_t)sizeof(hd_part_entry_t);
        uint32_t clen = hd_meta_blk_crc_len(mps, ulen);
        hd_mblk_ent_t* e = hd_dir_entry_at(st, st->part_blk_dir[b]);
        if (!e)
            return HD_ERR_CORRUPT;
        e->used_len = ulen;
        e->crc32c = clen ? hd_crc32c(pblks[b], clen) : 0u;
        if (sync_blocks && st->is_disk && clen > 0u) {
            size_t off = (size_t)e->phys_blk * mps;
            rc = hd_sys_persist_range(st->meta_fd, st->meta_base, off, clen);
            if (rc != HD_OK)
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
        uint32_t clen = hd_meta_blk_crc_len(mps, ulen);
        hd_mblk_ent_t* e = hd_dir_entry_at(st, st->idx_blk_dir[b]);
        if (!e)
            return HD_ERR_CORRUPT;
        e->used_len = ulen;
        e->crc32c = (st->idx_base && clen > 0u) ? hd_crc32c(st->idx_base + off, clen) : 0u;
        if (sync_blocks && st->is_disk && st->idx_fd >= 0 && clen > 0u) {
            rc = hd_sys_persist_range(st->idx_fd, st->idx_base, off, clen);
            if (rc != HD_OK)
                return rc;
            any_idx_synced = 1;
        }
    }
    if (sync_blocks && any_idx_synced && st->idx_fd >= 0) {
        rc = hd_sys_barrier(st->idx_fd, full);
        if (rc != HD_OK)
            return rc;
    }
    for (uint32_t b = 0u; b < icnt; b++)
        st->idx_blk_dirty[b] = 0u;
    st->idx_dirty_all = 0u;

    // 4. Sync overflow directory blocks + inline directory [8192..mps) + compute unified dir_crc32c
    uint32_t dcrc = 0u;
    uint32_t dir_cnt = h->dir_ent_count;
    for (uint32_t i = 0u; i < dir_cnt; i++) {
        const hd_mblk_ent_t* e = hd_dir_entry_at_const(st, i);
        if (!e)
            return HD_ERR_CORRUPT;
        dcrc = hd_crc32c_update(dcrc, e, sizeof(*e));
    }
    if (sync_blocks && st->is_disk) {
        uint32_t dcnt = st->dir_blks_cnt;
        for (uint32_t d = 0u; d < dcnt; d++) {
            size_t off = (size_t)st->dir_blk_phys[d] * mps;
            rc = hd_sys_persist_range(st->meta_fd, st->meta_base, off, mps);
            if (rc != HD_OK)
                return rc;
        }
        // Barrier #1: ALL SLAB/PART/overflow-DIR blocks + inline directory [8192..mps) durable BEFORE superblock write!
        if (mps > 8192u) {
            rc = hd_sys_persist_range(st->meta_fd, st->meta_base, 8192u, mps - 8192u);
            if (rc != HD_OK)
                return rc;
        }
        rc = hd_sys_barrier(st->meta_fd, full);
        if (rc != HD_OK)
            return rc;
    }
    for (uint32_t b = 0u; b < st->slab_blks_cnt; b++)
        st->slab_blk_dirty[b] = 0u;
    for (uint32_t b = 0u; b < st->part_blks_cnt; b++)
        st->part_blk_dirty[b] = 0u;
    st->part_dirty_all = 0u;

    // 5. Publish inactive A/B superblock slot atomically (or defer to off-thread sync_meta barrier -> pwrite -> barrier)
    uint32_t target_slot = clear_dirty ? (uint32_t)(st->active_slot ^ 1u) : (uint32_t)st->active_slot;
    hd_meta_hdr_t next_h = *h;
    next_h.dir_crc32c = dcrc;
    if (clear_dirty) {
        next_h.clean_gen++;
        next_h.flags &= ~HD_HDR_DIRTY;
    }
    next_h.active_slot = target_slot;
    next_h.header_crc32c = hd_compute_hdr_crc(&next_h);

    if (out_deferred_sb && out_deferred_slot) {
        h->dir_crc32c = dcrc;
        *out_deferred_sb = next_h;
        *out_deferred_slot = target_slot;
        return HD_OK;
    }

    memcpy(hd_disk_slot(st, target_slot), &next_h, sizeof(next_h));
    if (sync_blocks && st->is_disk) {
        rc = hd_sys_persist_range(st->meta_fd, st->meta_base, (size_t)target_slot * HD_PAGE_SIZE, HD_PAGE_SIZE);
        if (rc != HD_OK)
            return rc;
        rc = hd_sys_barrier(st->meta_fd, full);
        if (rc != HD_OK)
            return rc;
    }
    *h = next_h;
    if (clear_dirty)
        st->active_slot = (uint8_t)target_slot;
    return HD_OK;
}

static int hd_validate_superblock(const hd_meta_hdr_t* h, hd_kind_t expect_kind, size_t file_size)
{
    if (memcmp(h->magic, HD_MAGIC, 8) != 0)
        return 0;
    if (h->format_version != HD_FORMAT_VERSION || h->endian_tag != HD_ENDIAN_TAG)
        return 0;
    if (h->internal_page_size != HD_PAGE_SIZE || h->slab_bytes != HD_SLAB_BYTES)
        return 0;
    if (!hd_is_pow2_u32(h->partition_size) || h->partition_size < HD_MIN_PART_SIZE
        || h->partition_size > HD_MAX_PART_SIZE)
        return 0;
    if (!hd_is_pow2_u32(h->meta_partition_size) || h->meta_partition_size < HD_MIN_META_PART_SIZE
        || h->meta_partition_size > HD_MAX_META_PART_SIZE)
        return 0;
    if (expect_kind != HD_KIND_NONE && h->ds_kind != (uint32_t)expect_kind)
        return 0;
    if (h->meta_blk_count < 3u || (uint64_t)h->meta_blk_count * h->meta_partition_size != (uint64_t)file_size)
        return 0;
    if (h->slab_count > h->slab_cap || h->part_count > h->part_cap)
        return 0;
    if (h->free_part_head != HD_INVALID_ID && h->free_part_head >= h->part_count)
        return 0;
    if (h->routing_bytes == 0u && h->idx_blk_count != 0u)
        return 0;
    if (h->routing_bytes > HD_IDX_RESERVE_BYTES)
        return 0;
    if (h->routing_bytes > 0u) {
        uint64_t expect_ib = (h->routing_bytes + h->meta_partition_size - 1ull) / h->meta_partition_size;
        if (expect_ib != (uint64_t)h->idx_blk_count)
            return 0;
    }
    return hd_compute_hdr_crc(h) == h->header_crc32c;
}

// Partition-granular CLOCK eviction (evicts cold 64 KiB+ partitions via madvise without munmap/close/open/mmap!)
static int hd_evict_clock_locked(hd_store_t* st, uint32_t skip_part, uint64_t target_bytes)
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
        _Atomic uint8_t* pclk = hd_part_clk(st, cand);
        uint8_t c = atomic_load_explicit(pclk, memory_order_relaxed);
        if ((c & HD_PCLK_RESIDENT) == 0u)
            continue;
        if ((c & HD_PCLK_REF) != 0u) {
            atomic_store_explicit(pclk, HD_PCLK_RESIDENT, memory_order_relaxed);
            continue;
        }
        // Never take plock in wlock here (causes spurious HD_ERR_BUSY on concurrent readers/writers).
        // File-backed MADV_PAGEOUT/MADV_COLD/MADV_DONTNEED is non-destructive; CAS on pclk prevents REF races.
        if (atomic_load_explicit(&hd_part_lock(st, cand)->state, memory_order_acquire) != 0u)
            continue;
        const hd_part_entry_t* pe = hd_part_info_const(st, cand);
        if ((pe->flags & HD_PART_FREE) != 0u)
            continue;
        uint32_t sid = HD_UNPACK_SLAB_ID(pe->slab_slot);
        uint32_t slot = HD_UNPACK_SLOT_IDX(pe->slab_slot);
        if (st->read_only && sid < slab_cap && hd_slab_pin_sum(hd_slab_rt(st, sid)) > 0u)
            continue;
        uint8_t expect = HD_PCLK_RESIDENT;
        if (!atomic_compare_exchange_strong_explicit(
                pclk, &expect, 0u, memory_order_acq_rel, memory_order_relaxed))
            continue;
        if (sid < slab_cap) {
            hd_slab_rt_t* rt = hd_slab_rt(st, sid);
            if (rt->is_mapped && !rt->is_heap && rt->base) {
                size_t poff = (size_t)slot * st->part_size;
                if (poff + st->part_size <= rt->mapped_bytes) {
                    if ((pe->flags & HD_PART_DIRTY) != 0u) {
                        hd_sys_bg_writeback(rt->fd, rt->base, poff, st->part_size);
                        st->bg_hints++;
                    }
                    hd_sys_evict_cold(rt->base + poff, st->part_size, 1, 1);
                }
            }
        }
        evicted_bytes += st->part_size;
        evicted++;
    }
    st->clock_hand = hand;
    if (evicted_bytes > 0u)
        hd_resident_sub(st, (size_t)evicted_bytes);
    return evicted;
}

static __attribute__((noinline, cold)) void hd_part_clock_touch_cold(hd_store_t* st, uint32_t part_id)
{
    if (!st->is_disk || part_id >= atomic_load_explicit(&st->part_locks_cap, memory_order_acquire))
        return;
    uint8_t prev = atomic_fetch_or_explicit(
        hd_part_clk(st, part_id), (uint8_t)(HD_PCLK_RESIDENT | HD_PCLK_REF), memory_order_relaxed);
    if ((prev & HD_PCLK_RESIDENT) != 0u)
        return;
    hd_resident_add(st, st->part_size);
    uint64_t cur_res = atomic_load_explicit(&st->resident_bytes_est, memory_order_relaxed);
    if (cur_res <= st->max_resident_bytes)
        return;
    if (pthread_mutex_trylock(&st->cache_mu) == 0) {
        (void)hd_evict_clock_locked(st, part_id, st->max_resident_bytes);
        pthread_mutex_unlock(&st->cache_mu);
    }
}

// Clear partition CLOCK bits for all slots in slab_id (caller holds cache_mu)
static void hd_clear_slab_clock_locked(hd_store_t* st, uint32_t sid)
{
    if (sid >= atomic_load_explicit(&st->slabs_rt_cap, memory_order_acquire))
        return;
    hd_slab_rt_t* rt = hd_slab_rt(st, sid);
    if (!rt->slot_part_id)
        return;
    uint32_t cap = rt->slot_part_cap;
    const uint32_t* spid = rt->slot_part_id;
    uint32_t pl_cap = atomic_load_explicit(&st->part_locks_cap, memory_order_acquire);
    uint64_t sub_bytes = 0u;
    for (uint32_t sl = 0u; sl < cap; sl++) {
        uint32_t pid = spid[sl];
        if (pid == HD_INVALID_ID || pid >= pl_cap)
            continue;
        uint8_t prev = atomic_exchange_explicit(hd_part_clk(st, pid), 0u, memory_order_relaxed);
        if ((prev & HD_PCLK_RESIDENT) != 0u)
            sub_bytes += st->part_size;
    }
    if (sub_bytes > 0u)
        hd_resident_sub(st, (size_t)sub_bytes);
}

// Whole-slab unmap ONLY when open FD count hits HD_MAX_OPEN_SLABS (256 slabs = 16 GiB VA!)
static void hd_evict_lru_slabs_locked(hd_store_t* st, uint32_t keep_slab)
{
    if (!st->is_disk)
        return;
    uint32_t sc = st->live_hdr.slab_count;
    uint32_t busy_skips = 0u;
    while (st->mapped_slab_count >= HD_MAX_OPEN_SLABS) {
        uint32_t victim = HD_INVALID_ID;
        uint64_t best_tick = UINT64_MAX;
        for (uint32_t i = 0; i < sc; i++) {
            if (i == keep_slab)
                continue;
            hd_slab_rt_t* rt = hd_slab_rt(st, i);
            if (!rt->is_mapped || hd_slab_pin_sum(rt) > 0u)
                continue;
            if (rt->lru_tick < best_tick) {
                best_tick = rt->lru_tick;
                victim = i;
            }
        }
        if (victim == HD_INVALID_ID)
            break;
        hd_slab_rt_t* vrt = hd_slab_rt(st, victim);
        atomic_store_explicit(&vrt->base_atomic, NULL, memory_order_relaxed);
        atomic_thread_fence(memory_order_seq_cst);
        if (hd_slab_pin_sum(vrt) > 0u) {
            atomic_store_explicit(&vrt->base_atomic, vrt->base, memory_order_release);
            vrt->lru_tick = ++st->lru_clock;
            if (++busy_skips > sc)
                break;
            continue;
        }
        hd_slab_info_t* si = hd_slab_info(st, victim);
        if ((si->flags & HD_SLAB_DIRTY) != 0u) {
            hd_sys_bg_writeback(vrt->fd, vrt->base, 0u, vrt->mapped_bytes);
            st->bg_hints++;
        }
        hd_clear_slab_clock_locked(st, victim);
        hd_sys_evict_cold(vrt->base, vrt->mapped_bytes, 1, 0);
        hd_sys_unmap(vrt->base, vrt->reserved_bytes);
        if (vrt->fd >= 0)
            close(vrt->fd);
        hd_mapped_sub(st, vrt->mapped_bytes);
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
static int hd_slab_ensure_mapped_locked(hd_store_t* st, uint32_t slab_id, int need_rw)
{
    if (slab_id >= st->live_hdr.slab_count)
        return HD_ERR_INVALID;
    hd_slab_info_t* si = hd_slab_info(st, slab_id);
    hd_slab_rt_t* rt = hd_slab_rt(st, slab_id);
    if (rt->is_mapped) {
        if (need_rw && rt->read_only_map) {
            if (st->read_only)
                return HD_ERR_RDONLY;
            atomic_store_explicit(&rt->base_atomic, NULL, memory_order_relaxed);
            atomic_thread_fence(memory_order_seq_cst);
            if (hd_slab_pin_sum(rt) > 0u) {
                atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
                return HD_ERR_BUSY;
            }
            hd_sys_unmap(rt->base, rt->reserved_bytes);
            hd_mapped_sub(st, rt->mapped_bytes);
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
            return HD_OK;
        }
    }
    if (!st->is_disk)
        return HD_ERR_CORRUPT;

    hd_evict_lru_slabs_locked(st, slab_id);

    char spath[PATH_MAX];
    int rc = hd_slab_path(st->dir_path, slab_id, spath);
    if (rc != HD_OK)
        return rc;
    int map_ro = (st->read_only || (!need_rw && (si->flags & HD_SLAB_SEALED) != 0u)) ? 1 : 0;
    int fd = open(spath, (map_ro ? O_RDONLY : O_RDWR) | O_CLOEXEC, 0644);
    if (fd < 0)
        return HD_ERR_IO;
    size_t cbytes = si->committed_bytes;
    struct stat sst;
    if (cbytes > HD_SLAB_BYTES || fstat(fd, &sst) != 0 || sst.st_size < (off_t)cbytes) {
        close(fd);
        return HD_ERR_CORRUPT;
    }
    uint8_t* base = (uint8_t*)hd_sys_map_file_reserve(fd, cbytes, HD_SLAB_BYTES, map_ro);
    if (!base) {
        close(fd);
        return HD_ERR_IO;
    }
    hd_sys_advise_random(fd, base, cbytes);
    if (map_ro && cbytes >= (2u * 1024u * 1024u))
        hd_sys_advise_hugepage(base, cbytes, 1);
    rt->fd = fd;
    rt->base = base;
    rt->reserved_bytes = HD_SLAB_BYTES;
    rt->mapped_bytes = cbytes;
    rt->is_heap = 0u;
    rt->is_mapped = 1u;
    rt->read_only_map = (uint8_t)map_ro;
    rt->lru_tick = ++st->lru_clock;
    atomic_store_explicit(&rt->ro_map, (uint32_t)map_ro, memory_order_relaxed);
    atomic_store_explicit(&rt->base_atomic, base, memory_order_release);
    hd_mapped_add(st, cbytes);
    st->mapped_slab_count++;
    return HD_OK;
}

static int hd_validate_opts(const hd_opts_t* opts, uint32_t* out_ps, uint32_t* out_mps, uint64_t* out_max_res)
{
    uint32_t ps = (opts && opts->partition_size != 0u) ? opts->partition_size : HD_DEFAULT_PART_SIZE;
    if (!hd_is_pow2_u32(ps) || ps < HD_MIN_PART_SIZE || ps > HD_MAX_PART_SIZE)
        return HD_ERR_INVALID;
    uint32_t mps = (opts && opts->meta_partition_size != 0u) ? opts->meta_partition_size : HD_DEFAULT_META_PART_SIZE;
    if (!hd_is_pow2_u32(mps) || mps < HD_MIN_META_PART_SIZE || mps > HD_MAX_META_PART_SIZE)
        return HD_ERR_INVALID;
    uint64_t mr = (opts && opts->max_resident_bytes != 0u) ? opts->max_resident_bytes : HD_DEFAULT_MAX_RESIDENT;
    if (mr < ps)
        mr = ps;
    if (opts && opts->read_only && (!opts->path || !opts->path[0]))
        return HD_ERR_INVALID;
    *out_ps = ps;
    *out_mps = mps;
    *out_max_res = mr;
    return HD_OK;
}

static void hd_store_destroy_fields(hd_store_t* st)
{
    if (!st)
        return;
    hd_slab_rt_t** scs = atomic_load_explicit(&st->slab_chunks, memory_order_relaxed);
    if (scs) {
        for (uint32_t c = 0u; c < st->slab_chunks_cnt; c++) {
            hd_slab_rt_t* ch = scs[c];
            if (!ch)
                continue;
            for (uint32_t i = 0u; i < HD_SLAB_CHUNK_SIZE; i++) {
                hd_slab_rt_t* rt = &ch[i];
                if (rt->is_mapped && rt->base) {
                    if (rt->is_heap)
                        free(rt->base);
                    else
                        hd_sys_unmap(rt->base, rt->reserved_bytes);
                }
                if (rt->fd >= 0)
                    close(rt->fd);
                free(rt->slot_part_id);
            }
            free(ch);
        }
        free(scs);
    }
    hd_rwlock_t** lcs = atomic_load_explicit(&st->part_lock_chunks, memory_order_relaxed);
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
        hd_sys_unmap(st->idx_base, st->idx_reserved);
    if (st->idx_fd >= 0)
        close(st->idx_fd);
    if (st->meta_base)
        hd_sys_unmap(st->meta_base, st->meta_reserved);
    if (st->meta_fd >= 0) {
        hd_sys_unlock_fd(st->meta_fd);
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
    free(st->val_pins);
    free(st->val_ret);
    free(st->dir_path);
    pthread_mutex_destroy(&st->cache_mu);
    free(st);
}

int hd_store_create(hd_kind_t kind, const hd_opts_t* opts, hd_store_t** out)
{
    if (!out)
        return HD_ERR_INVALID;
    *out = NULL;
    uint32_t ps = 0u, mps = 0u;
    uint64_t mr = 0u;
    int rc = hd_validate_opts(opts, &ps, &mps, &mr);
    if (rc != HD_OK)
        return rc;
    if (opts && opts->read_only)
        return HD_ERR_RDONLY;

    hd_store_t* st = (hd_store_t*)hd_alloc_aligned64(sizeof(*st));
    if (!st)
        return HD_ERR_OOM;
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
    uint32_t parts_per_blk = mps / (uint32_t)sizeof(hd_part_entry_t);
    uint32_t slabs_per_blk = mps / (uint32_t)sizeof(hd_slab_info_t);
    st->part_blk_shift = (uint8_t)__builtin_ctz(parts_per_blk);
    st->part_blk_mask = parts_per_blk - 1u;
    st->slab_blk_shift = (uint32_t)__builtin_ctz(slabs_per_blk);
    st->slab_blk_mask = slabs_per_blk - 1u;
    st->slots_per_slab = HD_SLAB_BYTES / ps;
    st->max_resident_bytes = mr;
    st->is_disk = (opts && opts->path && opts->path[0]) ? 1u : 0u;
    st->preload = (opts && opts->preload) ? 1u : 0u;
    hd_rwlock_init(&st->store_lock);
    pthread_mutex_init(&st->cache_mu, NULL);
    atomic_init(&st->resident_bytes_est, 0u);
    atomic_init(&st->write_gen, 0u);

    st->meta_reserved = HD_META_RESERVE_BYTES;
    st->idx_reserved = HD_IDX_RESERVE_BYTES;
    // Block 0 (A/B superblock + dir) + Block 1 (SLAB 0) + Block 2 (PART 0)
    size_t init_meta = (size_t)mps * 3u;

    if (st->is_disk && opts && opts->path) {
        st->dir_path = strdup(opts->path);
        if (!st->dir_path) {
            rc = HD_ERR_OOM;
            goto fail;
        }
        rc = hd_sys_mkdir_p(st->dir_path);
        if (rc != HD_OK)
            goto fail;
        char mpath[PATH_MAX];
        rc = hd_build_path(st->dir_path, "meta.mds", mpath);
        if (rc != HD_OK)
            goto fail;
        st->meta_fd = open(mpath, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (st->meta_fd < 0) {
            rc = HD_ERR_IO;
            goto fail;
        }
        rc = hd_sys_lock_fd(st->meta_fd, 0);
        if (rc != HD_OK)
            goto fail;
        if (ftruncate(st->meta_fd, 0) != 0) {
            rc = HD_ERR_IO;
            goto fail;
        }
        // Remove any stale idx.mds if recreating in an existing empty/reused directory
        char ipath[PATH_MAX];
        if (hd_build_path(st->dir_path, "idx.mds", ipath) == HD_OK)
            (void)unlink(ipath);
        rc = hd_sys_prealloc_extend(st->meta_fd, 0u, init_meta);
        if (rc != HD_OK)
            goto fail;
        st->meta_base = (uint8_t*)hd_sys_map_file_reserve(st->meta_fd, init_meta, st->meta_reserved, 0);
        if (!st->meta_base) {
            rc = HD_ERR_IO;
            goto fail;
        }
        st->meta_committed = init_meta;
    } else {
        st->meta_base = (uint8_t*)hd_sys_map_anon_reserve(init_meta, st->meta_reserved);
        if (!st->meta_base) {
            rc = HD_ERR_OOM;
            goto fail;
        }
        st->meta_committed = init_meta;
    }

    rc = hd_ensure_rt_arrays(st, 16u, 64u);
    if (rc != HD_OK)
        goto fail;

    hd_meta_hdr_t* h = &st->live_hdr;
    memset(h, 0, sizeof(*h));
    memcpy(h->magic, HD_MAGIC, 8);
    h->format_version = HD_FORMAT_VERSION;
    h->ds_kind = (uint32_t)kind;
    h->endian_tag = HD_ENDIAN_TAG;
    h->internal_page_size = HD_PAGE_SIZE;
    h->partition_size = ps;
    h->meta_partition_size = mps;
    h->slab_bytes = HD_SLAB_BYTES;
    h->flags = st->is_disk ? HD_HDR_DIRTY : 0u;
    h->meta_blk_count = 1u;
    h->free_part_head = HD_INVALID_ID;
    st->active_slot = 0u;

    rc = hd_add_slab_meta_blk(st);
    if (rc != HD_OK)
        goto fail;
    rc = hd_add_part_meta_blk(st);
    if (rc != HD_OK)
        goto fail;
    rc = hd_flush_meta_blocks(st, 0, 0, 0, NULL, NULL);
    if (rc != HD_OK)
        goto fail;

    *out = st;
    return HD_OK;

fail:
    hd_store_destroy_fields(st);
    return rc;
}

static int hd_verify_part_crcs(hd_store_t* st, int skip_dirty)
{
    uint32_t pc = st->live_hdr.part_count;
    int rc = HD_OK;
    pthread_mutex_lock(&st->cache_mu);
    for (uint32_t p = 0u; p < pc; p++) {
        const hd_part_entry_t* pe = hd_part_info_const(st, p);
        if ((pe->flags & HD_PART_FREE) != 0u)
            continue;
        if (skip_dirty && (pe->flags & HD_PART_DIRTY) != 0u)
            continue;
        uint32_t sid = HD_UNPACK_SLAB_ID(pe->slab_slot);
        uint32_t slot = HD_UNPACK_SLOT_IDX(pe->slab_slot);
        rc = hd_slab_ensure_mapped_locked(st, sid, 0);
        if (rc != HD_OK)
            break;
        size_t poff = (size_t)slot * st->part_size;
        size_t clen = hd_part_crc_len(st, pe);
        hd_slab_rt_t* rt = hd_slab_rt(st, sid);
        if (poff + st->part_size > rt->mapped_bytes) {
            rc = HD_ERR_CORRUPT;
            break;
        }
        if (hd_crc32c(rt->base + poff, clen) != pe->data_crc32c) {
            rc = HD_ERR_CORRUPT;
            break;
        }
    }
    pthread_mutex_unlock(&st->cache_mu);
    return rc;
}

static int hd_open_load_directory(hd_store_t* st, int ro)
{
    const hd_meta_hdr_t* h = &st->live_hdr;
    uint32_t mps = st->meta_part_size;
    uint32_t c0 = hd_dir0_cap(mps);
    uint32_t cx = hd_dirx_cap(mps);

    // 1. Walk overflow directory chain with cycle protection
    uint8_t* blk_seen = (uint8_t*)calloc((size_t)h->meta_blk_count, 1u);
    if (!blk_seen)
        return HD_ERR_OOM;
    blk_seen[0] = 1u;
    uint32_t cur_d = h->dir_ext_head;
    while (cur_d != 0u) {
        if (cur_d >= h->meta_blk_count || blk_seen[cur_d]) {
            free(blk_seen);
            return HD_ERR_CORRUPT;
        }
        blk_seen[cur_d] = 1u;
        const hd_mblk_dir_hdr_t* dh = (const hd_mblk_dir_hdr_t*)(const void*)(st->meta_base + (size_t)cur_d * mps);
        if (dh->magic != HD_MBLK_DIR_MAGIC || dh->count > cx) {
            free(blk_seen);
            return HD_ERR_CORRUPT;
        }
        if (st->dir_blks_cnt == st->dir_blks_cap) {
            uint32_t nc = st->dir_blks_cap ? (st->dir_blks_cap << 1) : 4u;
            uint32_t* np = (uint32_t*)realloc(st->dir_blk_phys, (size_t)nc * sizeof(*np));
            if (!np) {
                free(blk_seen);
                return HD_ERR_OOM;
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
        return HD_ERR_CORRUPT;
    }

    // 2. Verify unified dir_crc32c and count logical blocks per kind
    uint32_t dcrc = 0u;
    uint32_t n_slab_blks = 0u, n_part_blks = 0u, n_idx_blks = 0u;
    for (uint32_t i = 0u; i < h->dir_ent_count; i++) {
        const hd_mblk_ent_t* e = hd_dir_entry_at_const(st, i);
        if (!e) {
            free(blk_seen);
            return HD_ERR_CORRUPT;
        }
        dcrc = hd_crc32c_update(dcrc, e, sizeof(*e));
        uint32_t kind = hd_mblk_kind(e->kind_seq);
        if (kind == HD_MBLK_SLAB)
            n_slab_blks++;
        else if (kind == HD_MBLK_PART)
            n_part_blks++;
        else if (kind == HD_MBLK_IDX)
            n_idx_blks++;
        else {
            free(blk_seen);
            return HD_ERR_CORRUPT;
        }
    }
    if (dcrc != h->dir_crc32c || n_slab_blks == 0u || n_part_blks == 0u || n_idx_blks != h->idx_blk_count) {
        free(blk_seen);
        return HD_ERR_CORRUPT;
    }

    uint32_t slabs_per_blk = mps / (uint32_t)sizeof(hd_slab_info_t);
    uint32_t parts_per_blk = mps / (uint32_t)sizeof(hd_part_entry_t);
    if ((uint64_t)n_slab_blks * slabs_per_blk != (uint64_t)h->slab_cap
        || (uint64_t)n_part_blks * parts_per_blk != (uint64_t)h->part_cap) {
        free(blk_seen);
        return HD_ERR_CORRUPT;
    }

    // 3. Allocate block pointer arrays and optionally map idx.mds
    hd_slab_info_t** sblks = (hd_slab_info_t**)calloc((size_t)n_slab_blks, sizeof(*sblks));
    st->slab_blk_dir = (uint32_t*)calloc((size_t)n_slab_blks, sizeof(uint32_t));
    st->slab_blk_dirty = (uint8_t*)calloc((size_t)n_slab_blks, 1u);
    hd_part_entry_t** pblks = (hd_part_entry_t**)calloc((size_t)n_part_blks, sizeof(*pblks));
    st->part_blk_dir = (uint32_t*)calloc((size_t)n_part_blks, sizeof(uint32_t));
    st->part_blk_dirty = (uint8_t*)calloc((size_t)n_part_blks, 1u);
    if (!sblks || !st->slab_blk_dir || !st->slab_blk_dirty || !pblks || !st->part_blk_dir
        || !st->part_blk_dirty) {
        free(sblks);
        free(pblks);
        free(blk_seen);
        return HD_ERR_OOM;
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
            return HD_ERR_OOM;
        }
        st->idx_blks_cap = n_idx_blks;
        char ipath[PATH_MAX];
        if (hd_build_path(st->dir_path, "idx.mds", ipath) != HD_OK) {
            free(blk_seen);
            return HD_ERR_CORRUPT;
        }
        st->idx_fd = open(ipath, (ro ? O_RDONLY : O_RDWR) | O_CLOEXEC);
        if (st->idx_fd < 0) {
            free(blk_seen);
            return HD_ERR_CORRUPT;
        }
        struct stat ist;
        size_t expect_idx = (size_t)n_idx_blks * mps;
        if (fstat(st->idx_fd, &ist) != 0 || (uint64_t)ist.st_size != (uint64_t)expect_idx
            || expect_idx > st->idx_reserved) {
            free(blk_seen);
            return HD_ERR_CORRUPT;
        }
        st->idx_base = (uint8_t*)hd_sys_map_file_reserve(st->idx_fd, expect_idx, st->idx_reserved, ro);
        if (!st->idx_base) {
            free(blk_seen);
            return HD_ERR_IO;
        }
        st->idx_committed = expect_idx;
    }

    uint8_t* idx_seen = n_idx_blks ? (uint8_t*)calloc((size_t)n_idx_blks, 1u) : NULL;
    if (n_idx_blks && !idx_seen) {
        free(blk_seen);
        return HD_ERR_OOM;
    }

    // 4. Bind and CRC-verify every SLAB, PART, and IDX block
    int rc = HD_OK;
    for (uint32_t i = 0u; i < h->dir_ent_count; i++) {
        const hd_mblk_ent_t* e = hd_dir_entry_at_const(st, i);
        uint32_t kind = hd_mblk_kind(e->kind_seq);
        uint32_t seq = hd_mblk_seq(e->kind_seq);
        if (e->used_len > mps) {
            rc = HD_ERR_CORRUPT;
            break;
        }
        if (kind == HD_MBLK_SLAB) {
            if (seq >= n_slab_blks || e->phys_blk == 0u || e->phys_blk >= h->meta_blk_count || blk_seen[e->phys_blk]
                || sblks[seq] != NULL) {
                rc = HD_ERR_CORRUPT;
                break;
            }
            blk_seen[e->phys_blk] = 1u;
            uint32_t start = seq * slabs_per_blk;
            uint32_t cnt = (h->slab_count > start) ? (h->slab_count - start) : 0u;
            if (cnt > slabs_per_blk)
                cnt = slabs_per_blk;
            uint32_t exp_u = cnt * (uint32_t)sizeof(hd_slab_info_t);
            uint32_t clen = hd_meta_blk_crc_len(mps, exp_u);
            const uint8_t* ptr = st->meta_base + (size_t)e->phys_blk * mps;
            if (e->used_len != exp_u || (clen ? hd_crc32c(ptr, clen) : 0u) != e->crc32c) {
                rc = HD_ERR_CORRUPT;
                break;
            }
            sblks[seq] = (hd_slab_info_t*)(void*)(st->meta_base + (size_t)e->phys_blk * mps);
            if (seq == 0u)
                st->slab_blk0 = sblks[0];
            st->slab_blk_dir[seq] = i;
        } else if (kind == HD_MBLK_PART) {
            if (seq >= n_part_blks || e->phys_blk == 0u || e->phys_blk >= h->meta_blk_count || blk_seen[e->phys_blk]
                || pblks[seq] != NULL) {
                rc = HD_ERR_CORRUPT;
                break;
            }
            blk_seen[e->phys_blk] = 1u;
            uint32_t start = seq * parts_per_blk;
            uint32_t cnt = (h->part_count > start) ? (h->part_count - start) : 0u;
            if (cnt > parts_per_blk)
                cnt = parts_per_blk;
            uint32_t exp_u = cnt * (uint32_t)sizeof(hd_part_entry_t);
            uint32_t clen = hd_meta_blk_crc_len(mps, exp_u);
            const uint8_t* ptr = st->meta_base + (size_t)e->phys_blk * mps;
            if (e->used_len != exp_u || (clen ? hd_crc32c(ptr, clen) : 0u) != e->crc32c) {
                rc = HD_ERR_CORRUPT;
                break;
            }
            pblks[seq] = (hd_part_entry_t*)(void*)(st->meta_base + (size_t)e->phys_blk * mps);
            if (seq == 0u)
                st->part_blk0 = pblks[0];
            st->part_blk_dir[seq] = i;
        } else {
            if (seq >= n_idx_blks || e->phys_blk != seq || idx_seen[seq]) {
                rc = HD_ERR_CORRUPT;
                break;
            }
            idx_seen[seq] = 1u;
            size_t off = (size_t)seq * mps;
            size_t rem = (h->routing_bytes > off) ? (size_t)(h->routing_bytes - off) : 0u;
            uint32_t exp_u = (rem > mps) ? mps : (uint32_t)rem;
            uint32_t clen = hd_meta_blk_crc_len(mps, exp_u);
            if (e->used_len != exp_u || (clen ? hd_crc32c(st->idx_base + off, clen) : 0u) != e->crc32c) {
                rc = HD_ERR_CORRUPT;
                break;
            }
            st->idx_blk_dir[seq] = i;
        }
    }
    free(idx_seen);
    free(blk_seen);
    if (rc != HD_OK)
        return rc;

    for (uint32_t b = 0u; b < n_slab_blks; b++) {
        if (!sblks[b])
            return HD_ERR_CORRUPT;
    }
    for (uint32_t b = 0u; b < n_part_blks; b++) {
        if (!pblks[b])
            return HD_ERR_CORRUPT;
    }
    return HD_OK;
}

static int hd_verify_tables_integrity(const hd_store_t* st)
{
    const hd_meta_hdr_t* h = &st->live_hdr;
    const uint32_t sc = h->slab_count;
    const uint32_t pc = h->part_count;
    uint32_t slots_per_slab = HD_SLAB_BYTES / h->partition_size;
    for (uint32_t s = 0u; s < sc; s++) {
        const hd_slab_info_t* si = hd_slab_info_const(st, s);
        if (si->committed_bytes > HD_SLAB_BYTES || si->committed_slots > slots_per_slab
            || si->live_slots > si->committed_slots
            || (uint64_t)si->committed_slots * h->partition_size != (uint64_t)si->committed_bytes)
            return HD_ERR_CORRUPT;
    }
    uint32_t* live_cnt = NULL;
    uint64_t (*slot_seen)[HD_SLAB_DIRTY_WORDS] = NULL;
    if (sc > 0u) {
        live_cnt = (uint32_t*)calloc((size_t)sc, sizeof(uint32_t));
        slot_seen = (uint64_t (*)[HD_SLAB_DIRTY_WORDS])calloc((size_t)sc, sizeof(*slot_seen));
        if (!live_cnt || !slot_seen) {
            free(live_cnt);
            free(slot_seen);
            return HD_ERR_OOM;
        }
    }
    int rc = HD_OK;
    for (uint32_t p = 0u; p < pc; p++) {
        const hd_part_entry_t* pe = hd_part_info_const(st, p);
        if ((pe->flags & HD_PART_FREE) != 0u) {
            if (pe->item_count != HD_INVALID_ID && pe->item_count >= pc) {
                rc = HD_ERR_CORRUPT;
                break;
            }
            continue;
        }
        if (pe->part_id != p) {
            rc = HD_ERR_CORRUPT;
            break;
        }
        uint32_t sid = HD_UNPACK_SLAB_ID(pe->slab_slot);
        uint32_t slot = HD_UNPACK_SLOT_IDX(pe->slab_slot);
        if (sid >= sc || !slot_seen || !live_cnt) {
            rc = HD_ERR_CORRUPT;
            break;
        }
        const hd_slab_info_t* si = hd_slab_info_const(st, sid);
        if ((si->flags & HD_SLAB_LIVE) == 0u || slot >= si->committed_slots) {
            rc = HD_ERR_CORRUPT;
            break;
        }
        uint64_t bit = 1ull << (slot & 63u);
        if ((slot_seen[sid][slot >> 6] & bit) != 0u) {
            rc = HD_ERR_CORRUPT;
            break;
        }
        slot_seen[sid][slot >> 6] |= bit;
        live_cnt[sid]++;
    }
    if (rc == HD_OK && live_cnt) {
        for (uint32_t s = 0u; s < sc; s++) {
            const hd_slab_info_t* si = hd_slab_info_const(st, s);
            uint32_t expect = ((si->flags & HD_SLAB_LIVE) != 0u) ? si->live_slots : 0u;
            if (live_cnt[s] != expect) {
                rc = HD_ERR_CORRUPT;
                break;
            }
        }
    }
    free(live_cnt);
    free(slot_seen);
    return rc;
}

int hd_store_open(hd_kind_t kind, const hd_opts_t* opts, hd_store_t** out)
{
    if (!out || !opts || !opts->path || !opts->path[0])
        return HD_ERR_INVALID;
    *out = NULL;
    uint64_t mr = opts->max_resident_bytes ? opts->max_resident_bytes : HD_DEFAULT_MAX_RESIDENT;
    int ro = opts->read_only ? 1 : 0;

    hd_store_t* st = (hd_store_t*)hd_alloc_aligned64(sizeof(*st));
    if (!st)
        return HD_ERR_OOM;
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
    st->meta_reserved = HD_META_RESERVE_BYTES;
    st->idx_reserved = HD_IDX_RESERVE_BYTES;
    hd_rwlock_init(&st->store_lock);
    pthread_mutex_init(&st->cache_mu, NULL);
    atomic_init(&st->resident_bytes_est, 0u);
    atomic_init(&st->write_gen, 0u);

    st->dir_path = strdup(opts->path);
    int rc = HD_OK;
    if (!st->dir_path) {
        rc = HD_ERR_OOM;
        goto fail;
    }
    char mpath[PATH_MAX];
    rc = hd_build_path(st->dir_path, "meta.mds", mpath);
    if (rc != HD_OK)
        goto fail;

    st->meta_fd = open(mpath, (ro ? O_RDONLY : O_RDWR) | O_CLOEXEC);
    if (st->meta_fd < 0) {
        rc = (errno == ENOENT) ? HD_ERR_NOTFOUND : HD_ERR_IO;
        goto fail;
    }
    rc = hd_sys_lock_fd(st->meta_fd, ro);
    if (rc != HD_OK)
        goto fail;

    struct stat mst;
    if (fstat(st->meta_fd, &mst) != 0 || mst.st_size < (off_t)HD_MIN_META_PART_SIZE
        || (uint64_t)mst.st_size > HD_META_RESERVE_BYTES
        || ((uint64_t)mst.st_size & (HD_MIN_META_PART_SIZE - 1u)) != 0u) {
        rc = HD_ERR_CORRUPT;
        goto fail;
    }
    st->meta_committed = (size_t)mst.st_size;
    st->meta_base = (uint8_t*)hd_sys_map_file_reserve(st->meta_fd, st->meta_committed, st->meta_reserved, ro);
    if (!st->meta_base) {
        rc = HD_ERR_IO;
        goto fail;
    }

    // Atomic A/B superblock selection: pick valid slot with highest clean_gen (prefer DIRTY on tie)
    const hd_meta_hdr_t* s0 = hd_disk_slot_const(st, 0u);
    const hd_meta_hdr_t* s1 = hd_disk_slot_const(st, 1u);
    int ok0 = hd_validate_superblock(s0, kind, st->meta_committed);
    int ok1 = hd_validate_superblock(s1, kind, st->meta_committed);
    if (!ok0 && !ok1) {
        rc = HD_ERR_CORRUPT;
        goto fail;
    }
    uint32_t win = 0u;
    if (ok0 && ok1) {
        if (s1->clean_gen > s0->clean_gen)
            win = 1u;
        else if (s1->clean_gen == s0->clean_gen && (s1->flags & HD_HDR_DIRTY) != 0u)
            win = 1u;
    } else if (ok1) {
        win = 1u;
    }
    const hd_meta_hdr_t* h = win ? s1 : s0;
    if ((h->flags & HD_HDR_DIRTY) != 0u) {
        rc = HD_ERR_DIRTY;
        goto fail;
    }
    if (opts->partition_size != 0u && opts->partition_size != h->partition_size) {
        rc = HD_ERR_INVALID;
        goto fail;
    }
    if (opts->meta_partition_size != 0u && opts->meta_partition_size != h->meta_partition_size) {
        rc = HD_ERR_INVALID;
        goto fail;
    }

    memcpy(&st->live_hdr, h, sizeof(st->live_hdr));
    st->active_slot = (uint8_t)win;
    st->part_size = h->partition_size;
    st->part_shift = (uint8_t)__builtin_ctz(st->part_size);
    st->meta_part_size = h->meta_partition_size;
    uint32_t parts_per_blk = st->meta_part_size / (uint32_t)sizeof(hd_part_entry_t);
    uint32_t slabs_per_blk = st->meta_part_size / (uint32_t)sizeof(hd_slab_info_t);
    st->part_blk_shift = (uint8_t)__builtin_ctz(parts_per_blk);
    st->part_blk_mask = parts_per_blk - 1u;
    st->slab_blk_shift = (uint32_t)__builtin_ctz(slabs_per_blk);
    st->slab_blk_mask = slabs_per_blk - 1u;
    st->slots_per_slab = HD_SLAB_BYTES / st->part_size;
    if (st->max_resident_bytes < st->part_size)
        st->max_resident_bytes = st->part_size;

    rc = hd_open_load_directory(st, ro);
    if (rc != HD_OK)
        goto fail;
    rc = hd_verify_tables_integrity(st);
    if (rc != HD_OK)
        goto fail;
    uint32_t init_slabs = (h->slab_count > 16u) ? h->slab_count : 16u;
    uint32_t init_parts = (h->part_count > 64u) ? h->part_count : 64u;
    rc = hd_ensure_rt_arrays(st, init_slabs, init_parts);
    if (rc != HD_OK)
        goto fail;

    // Bind live slot->part_id maps for O(dirty_parts) persist
    for (uint32_t p = 0u; p < st->live_hdr.part_count; p++) {
        const hd_part_entry_t* pe = hd_part_info_const(st, p);
        if ((pe->flags & HD_PART_FREE) != 0u)
            continue;
        uint32_t sid = HD_UNPACK_SLAB_ID(pe->slab_slot);
        uint32_t slot = HD_UNPACK_SLOT_IDX(pe->slab_slot);
        hd_slab_rt_t* rt = hd_slab_rt(st, sid);
        rc = hd_slab_ensure_slot_map(st, rt);
        if (rc != HD_OK)
            goto fail;
        rt->slot_part_id[slot] = p;
    }

    rc = hd_verify_part_crcs(st, 0);
    if (rc != HD_OK)
        goto fail;

    if (st->preload) {
        (void)hd_sys_preload(st->meta_fd, st->meta_base, st->meta_committed, !ro);
        if (st->idx_base && st->idx_committed > 0u)
            (void)hd_sys_preload(st->idx_fd, st->idx_base, st->idx_committed, !ro);
        uint64_t budget = st->max_resident_bytes;
        pthread_mutex_lock(&st->cache_mu);
        for (uint32_t i = 0u; i < st->live_hdr.slab_count && budget > 0u; i++) {
            const hd_slab_info_t* si = hd_slab_info_const(st, i);
            if ((si->flags & HD_SLAB_LIVE) == 0u || si->committed_bytes == 0u)
                continue;
            if (hd_slab_ensure_mapped_locked(st, i, 0) == HD_OK) {
                hd_slab_rt_t* rt = hd_slab_rt(st, i);
                size_t len = rt->mapped_bytes;
                if (len > budget)
                    len = (size_t)budget;
                (void)hd_sys_preload(rt->fd, rt->base, len, 0);
                budget -= len;
            }
        }
        pthread_mutex_unlock(&st->cache_mu);
    }

    *out = st;
    return HD_OK;

fail:
    hd_store_destroy_fields(st);
    return rc;
}

static int hd_recompute_dirty_crcs(hd_store_t* st)
{
    uint32_t sc = st->live_hdr.slab_count;
    int rc = HD_OK;
    pthread_mutex_lock(&st->cache_mu);
    for (uint32_t s = 0u; s < sc; s++) {
        hd_slab_info_t* si = hd_slab_info(st, s);
        if ((si->flags & HD_SLAB_LIVE) == 0u || (si->flags & HD_SLAB_DIRTY) == 0u)
            continue;
        int mrc = hd_slab_ensure_mapped_locked(st, s, 0);
        if (mrc != HD_OK) {
            if (rc == HD_OK)
                rc = mrc;
            continue;
        }
        hd_slab_rt_t* rt = hd_slab_rt(st, s);
        for (uint32_t w = 0u; w < HD_SLAB_DIRTY_WORDS; w++) {
            uint64_t bits = rt->dirty_slots[w];
            while (bits != 0u) {
                uint32_t b = (uint32_t)__builtin_ctzll(bits);
                bits &= bits - 1u;
                uint32_t slot = (w << 6) | b;
                uint32_t pid = (rt->slot_part_id && slot < rt->slot_part_cap) ? rt->slot_part_id[slot] : HD_INVALID_ID;
                if (pid == HD_INVALID_ID || pid >= st->live_hdr.part_count)
                    continue;
                hd_part_entry_t* pe = hd_part_info(st, pid);
                if ((pe->flags & HD_PART_FREE) != 0u)
                    continue;
                size_t poff = (size_t)slot * st->part_size;
                pe->data_crc32c = hd_crc32c(rt->base + poff, hd_part_crc_len(st, pe));
                pe->flags &= ~HD_PART_DIRTY;
                hd_mark_part_blk_dirty(st, pid);
            }
            rt->dirty_slots[w] = 0u;
        }
        uint32_t scrc = 0u;
        uint32_t cslots = si->committed_slots;
        const uint32_t* spid = rt->slot_part_id;
        uint32_t spcap = rt->slot_part_cap;
        uint32_t pcnt = st->live_hdr.part_count;
        for (uint32_t slot = 0u; slot < cslots; slot++) {
            uint32_t pid = (spid && slot < spcap) ? spid[slot] : HD_INVALID_ID;
            if (pid == HD_INVALID_ID || pid >= pcnt)
                continue;
            const hd_part_entry_t* pe = hd_part_info_const(st, pid);
            if ((pe->flags & HD_PART_FREE) == 0u)
                scrc = hd_crc32c_update(scrc, &pe->data_crc32c, sizeof(uint32_t));
        }
        si->slab_crc32c = scrc;
        si->flags &= ~HD_SLAB_DIRTY;
        hd_mark_slab_blk_dirty(st, s);
    }
    pthread_mutex_unlock(&st->cache_mu);
    return rc;
}

static int hd_store_has_pending_dirty(const hd_store_t* st)
{
    if ((st->live_hdr.flags & HD_HDR_DIRTY) != 0u || st->part_dirty_all || st->idx_dirty_all)
        return 1;
    uint32_t sc = st->live_hdr.slab_count;
    for (uint32_t s = 0u; s < sc; s++) {
        const hd_slab_info_t* si = hd_slab_info_const(st, s);
        if ((si->flags & HD_SLAB_LIVE) != 0u && (si->flags & HD_SLAB_DIRTY) != 0u)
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

int hd_store_close(hd_store_t* st)
{
    if (!st)
        return HD_OK;
    if (!hd_rwlock_try_close(&st->store_lock))
        return HD_ERR_BUSY;
    atomic_store_explicit(&st->closed, 1u, memory_order_release);

    int close_rc = HD_OK;
    hd_store_val_sweep(st, 1);
    if (st->is_disk && !st->read_only && st->meta_base && hd_store_has_pending_dirty(st)) {
        close_rc = hd_recompute_dirty_crcs(st);
        int mrc = hd_flush_meta_blocks(st, close_rc == HD_OK ? 1 : 0, 0, 0, NULL, NULL);
        if (close_rc == HD_OK)
            close_rc = mrc;
        hd_sys_bg_writeback(st->meta_fd, st->meta_base, 0u, st->meta_committed);
        if (st->idx_fd >= 0 && st->idx_base && st->idx_committed > 0u)
            hd_sys_bg_writeback(st->idx_fd, st->idx_base, 0u, st->idx_committed);
    }

    if (st->slabs_c0) {
        uint32_t sc = st->live_hdr.slab_count;
        uint32_t cap = atomic_load_explicit(&st->slabs_rt_cap, memory_order_acquire);
        for (uint32_t i = 0u; i < sc && i < cap; i++) {
            hd_slab_rt_t* rt = hd_slab_rt(st, i);
            if (rt->is_mapped && rt->base && st->is_disk && !st->read_only)
                hd_sys_bg_writeback(rt->fd, rt->base, 0u, rt->mapped_bytes);
        }
    }

    hd_store_destroy_fields(st);
    return close_rc;
}

uint64_t hd_store_val_pin(hd_store_t* st)
{
    if (!st)
        return 0u;
    pthread_mutex_lock(&st->cache_mu);
    if (st->val_npins == st->val_cap_pins) {
        uint32_t nc = st->val_cap_pins ? (st->val_cap_pins * 2u) : 16u;
        uint64_t* np = (uint64_t*)realloc(st->val_pins, (size_t)nc * sizeof(*np));
        if (!np) {
            pthread_mutex_unlock(&st->cache_mu);
            return 0u;
        }
        st->val_pins = np;
        st->val_cap_pins = nc;
    }
    uint64_t ep = ++st->val_epoch;
    st->val_pins[st->val_npins++] = ep;
    atomic_store_explicit(&st->val_npins_a, st->val_npins, memory_order_release);
    pthread_mutex_unlock(&st->cache_mu);
    return ep;
}

void hd_store_val_unpin_only(hd_store_t* st, uint64_t epoch)
{
    if (!st || epoch == 0u)
        return;
    pthread_mutex_lock(&st->cache_mu);
    for (uint32_t i = 0u; i < st->val_npins; i++) {
        if (st->val_pins[i] == epoch) {
            st->val_pins[i] = st->val_pins[--st->val_npins];
            break;
        }
    }
    atomic_store_explicit(&st->val_npins_a, st->val_npins, memory_order_release);
    pthread_mutex_unlock(&st->cache_mu);
}

int hd_store_val_has_retired(const hd_store_t* st)
{
    return st && atomic_load_explicit(&st->val_nret_a, memory_order_acquire) != 0u;
}

int hd_store_val_defer(hd_store_t* st, uint64_t lo, uint64_t hi, hd_val_reclaim_fn reclaim_fn)
{
    if (!st || __builtin_expect(atomic_load_explicit(&st->val_npins_a, memory_order_acquire) == 0u, 1))
        return 0;
    pthread_mutex_lock(&st->cache_mu);
    if (st->val_npins == 0u) {
        pthread_mutex_unlock(&st->cache_mu);
        return 0;
    }
    if (st->val_nret == st->val_cap_ret) {
        uint32_t nc = st->val_cap_ret ? (st->val_cap_ret * 2u) : 32u;
        hd_val_ret_t* nr = (hd_val_ret_t*)realloc(st->val_ret, (size_t)nc * sizeof(*nr));
        if (!nr) {
            pthread_mutex_unlock(&st->cache_mu);
            return 0;
        }
        st->val_ret = nr;
        st->val_cap_ret = nc;
    }
    st->val_reclaim_fn = reclaim_fn;
    st->val_ret[st->val_nret].epoch = st->val_epoch;
    st->val_ret[st->val_nret].lo = lo;
    st->val_ret[st->val_nret].hi = hi;
    st->val_nret++;
    atomic_store_explicit(&st->val_nret_a, st->val_nret, memory_order_release);
    pthread_mutex_unlock(&st->cache_mu);
    return 1;
}

void hd_store_val_sweep(hd_store_t* st, int force_all)
{
    if (!st || (!force_all && atomic_load_explicit(&st->val_nret_a, memory_order_acquire) == 0u))
        return;
    hd_val_ret_t stack_buf[64];
    hd_val_ret_t* batch = stack_buf;
    uint32_t nbatch = 0u;
    hd_val_reclaim_fn fn = NULL;

    pthread_mutex_lock(&st->cache_mu);
    fn = st->val_reclaim_fn;
    if (st->val_nret > 0u && fn) {
        uint64_t min_ep = UINT64_MAX;
        if (!force_all) {
            for (uint32_t i = 0u; i < st->val_npins; i++) {
                if (st->val_pins[i] < min_ep)
                    min_ep = st->val_pins[i];
            }
        }
        uint32_t ready = 0u;
        uint32_t nret = st->val_nret;
        hd_val_ret_t* vret = st->val_ret;
        for (uint32_t i = 0u; i < nret; i++) {
            if (force_all || vret[i].epoch < min_ep)
                ready++;
        }
        if (ready > 0u) {
            if (ready > 64u) {
                batch = (hd_val_ret_t*)malloc((size_t)ready * sizeof(*batch));
                if (!batch) {
                    batch = stack_buf;
                    ready = 64u;
                }
            }
            uint32_t w = 0u;
            for (uint32_t i = 0u; i < nret; i++) {
                hd_val_ret_t item = vret[i];
                if ((force_all || item.epoch < min_ep) && nbatch < ready)
                    batch[nbatch++] = item;
                else
                    vret[w++] = item;
            }
            st->val_nret = w;
            atomic_store_explicit(&st->val_nret_a, st->val_nret, memory_order_release);
        }
    }
    pthread_mutex_unlock(&st->cache_mu);

    for (uint32_t i = 0u; i < nbatch; i++)
        fn(st, batch[i].lo, batch[i].hi);
    if (batch != stack_buf)
        free(batch);
}

int hd_part_rc_switch_cold(hd_part_rc_t* rc, uint32_t pid)
{
    if (rc->pid != HD_INVALID_ID) {
        hd_part_release_ro(rc->st, rc->pid);
        rc->pid = HD_INVALID_ID;
        rc->base = NULL;
    }
    const void* pbase = NULL;
    int err = hd_part_acquire_ro(rc->st, pid, &pbase);
    if (err != HD_OK)
        return err;
    rc->pid = pid;
    rc->base = pbase;
    return HD_OK;
}

static void hd_idx_shrink_dir(hd_store_t* st, uint32_t keep_idx_blks)
{
    hd_meta_hdr_t* h = &st->live_hdr;
    // Compact directory entries in-place to remove IDX entries with seq >= keep_idx_blks
    uint32_t w = 0u;
    for (uint32_t r = 0u; r < h->dir_ent_count; r++) {
        const hd_mblk_ent_t* src = hd_dir_entry_at_const(st, r);
        uint32_t kind = hd_mblk_kind(src->kind_seq);
        uint32_t seq = hd_mblk_seq(src->kind_seq);
        if (kind == HD_MBLK_IDX && seq >= keep_idx_blks)
            continue;
        if (w != r)
            *hd_dir_entry_at(st, w) = *src;
        if (kind == HD_MBLK_SLAB && seq < st->slab_blks_cnt)
            st->slab_blk_dir[seq] = w;
        else if (kind == HD_MBLK_PART && seq < st->part_blks_cnt)
            st->part_blk_dir[seq] = w;
        else if (kind == HD_MBLK_IDX && seq < keep_idx_blks)
            st->idx_blk_dir[seq] = w;
        w++;
    }
    uint32_t c0 = hd_dir0_cap(st->meta_part_size);
    uint32_t cx = hd_dirx_cap(st->meta_part_size);
    for (uint32_t d = 0u; d < st->dir_blks_cnt; d++) {
        uint32_t base_i = c0 + d * cx;
        uint32_t cnt = (w > base_i) ? (w - base_i) : 0u;
        if (cnt > cx)
            cnt = cx;
        hd_mblk_dir_hdr_t* dh
            = (hd_mblk_dir_hdr_t*)(void*)(st->meta_base + (size_t)st->dir_blk_phys[d] * st->meta_part_size);
        dh->count = cnt;
    }
    h->dir_ent_count = w;
    h->idx_blk_count = keep_idx_blks;
}

int hd_store_routing_resize(hd_store_t* st, size_t new_bytes)
{
    if (!st)
        return HD_ERR_INVALID;
    if (st->read_only)
        return HD_ERR_RDONLY;
    if (new_bytes > st->idx_reserved)
        return HD_ERR_FULL;

    hd_meta_hdr_t* h = &st->live_hdr;
    uint32_t mps = st->meta_part_size;
    size_t old_bytes = (size_t)h->routing_bytes;
    uint32_t old_blks = h->idx_blk_count;
    uint32_t need_blks = new_bytes ? (uint32_t)((new_bytes + mps - 1u) / mps) : 0u;
    size_t need_commit = (size_t)need_blks * mps;

    if (need_blks == 0u) {
        if (old_blks > 0u)
            hd_idx_shrink_dir(st, 0u);
        if (st->idx_base) {
            hd_sys_unmap(st->idx_base, st->idx_reserved);
            st->idx_base = NULL;
            st->idx_committed = 0u;
        }
        if (st->idx_fd >= 0) {
            close(st->idx_fd);
            st->idx_fd = -1;
            if (st->is_disk && st->dir_path) {
                char ipath[PATH_MAX];
                if (hd_build_path(st->dir_path, "idx.mds", ipath) == HD_OK)
                    (void)unlink(ipath);
            }
        }
        h->routing_bytes = 0u;
        hd_mark_dirty_hdr_only(st);
        return HD_OK;
    }

    if (need_blks > st->idx_blks_cap) {
        uint32_t nc = st->idx_blks_cap ? st->idx_blks_cap : 4u;
        while (nc < need_blks)
            nc <<= 1;
        uint32_t* nd = (uint32_t*)realloc(st->idx_blk_dir, (size_t)nc * sizeof(*nd));
        if (!nd)
            return HD_ERR_OOM;
        st->idx_blk_dir = nd;
        uint8_t* nfl = (uint8_t*)realloc(st->idx_blk_dirty, (size_t)nc * sizeof(*nfl));
        if (!nfl)
            return HD_ERR_OOM;
        memset(nfl + st->idx_blks_cap, 0, (size_t)(nc - st->idx_blks_cap));
        st->idx_blk_dirty = nfl;
        st->idx_blks_cap = nc;
    }

    int created_idx = (!st->idx_base);
    size_t old_committed = st->idx_committed;
    if (!st->idx_base) {
        if (st->is_disk) {
            char ipath[PATH_MAX];
            int rc = hd_build_path(st->dir_path, "idx.mds", ipath);
            if (rc != HD_OK)
                return rc;
            int fd = open(ipath, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
            if (fd < 0)
                return HD_ERR_IO;
            rc = hd_sys_prealloc_extend(fd, 0u, need_commit);
            if (rc != HD_OK) {
                close(fd);
                (void)unlink(ipath);
                return rc;
            }
            uint8_t* base = (uint8_t*)hd_sys_map_file_reserve(fd, need_commit, st->idx_reserved, 0);
            if (!base) {
                close(fd);
                (void)unlink(ipath);
                return HD_ERR_IO;
            }
            st->idx_fd = fd;
            st->idx_base = base;
            st->idx_committed = need_commit;
        } else {
            uint8_t* base = (uint8_t*)hd_sys_map_anon_reserve(need_commit, st->idx_reserved);
            if (!base)
                return HD_ERR_OOM;
            st->idx_base = base;
            st->idx_committed = need_commit;
        }
    } else if (need_commit > st->idx_committed) {
        if (st->is_disk) {
            int rc = hd_sys_prealloc_extend(st->idx_fd, st->idx_committed, need_commit);
            if (rc != HD_OK)
                return rc;
            rc = hd_sys_map_file_grow(st->idx_base, st->idx_fd, st->idx_committed, need_commit, st->idx_reserved, 0);
            if (rc != HD_OK)
                return rc;
        } else {
            int rc = hd_sys_map_anon_grow(st->idx_base, st->idx_committed, need_commit, st->idx_reserved);
            if (rc != HD_OK)
                return rc;
        }
        st->idx_committed = need_commit;
    } else if (need_commit < st->idx_committed && st->is_disk && st->idx_fd >= 0) {
        if (ftruncate(st->idx_fd, (off_t)need_commit) != 0)
            return HD_ERR_IO;
        st->idx_committed = need_commit;
    }

    if (need_blks > old_blks) {
        for (uint32_t b = old_blks; b < need_blks; b++) {
            uint32_t didx = 0u;
            int rc = hd_dir_alloc_entry(st, HD_MBLK_IDX, b, b, &didx);
            if (rc != HD_OK) {
                hd_idx_shrink_dir(st, old_blks);
                if (created_idx) {
                    if (st->idx_base) {
                        hd_sys_unmap(st->idx_base, st->idx_reserved);
                        st->idx_base = NULL;
                    }
                    if (st->idx_fd >= 0) {
                        close(st->idx_fd);
                        st->idx_fd = -1;
                        if (st->is_disk && st->dir_path) {
                            char ipath[PATH_MAX];
                            if (hd_build_path(st->dir_path, "idx.mds", ipath) == HD_OK)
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
        hd_idx_shrink_dir(st, need_blks);
    }

    if (new_bytes > old_bytes)
        memset(st->idx_base + old_bytes, 0, new_bytes - old_bytes);
    h->routing_bytes = new_bytes;
    st->idx_dirty_all = 1u;
    hd_mark_dirty_hdr_only(st);
    return HD_OK;
}

// Allocate one physical slot in an existing or newly created 64 MiB slab (caller holds cache_mu)
static int hd_slab_alloc_slot_locked(hd_store_t* st, uint32_t* out_slab_slot)
{
    hd_meta_hdr_t* h = &st->live_hdr;
    uint32_t sid = HD_INVALID_ID;
    for (uint32_t i = 0u; i < h->slab_count; i++) {
        const hd_slab_info_t* si = hd_slab_info_const(st, i);
        hd_slab_rt_t* rt = hd_slab_rt(st, i);
        if ((si->flags & HD_SLAB_LIVE) != 0u && (si->flags & HD_SLAB_SEALED) == 0u
            && si->committed_slots < st->slots_per_slab
            && !(rt->is_heap && hd_slab_pin_sum(rt) > 0u)) {
            sid = i;
            break;
        }
    }

    if (sid == HD_INVALID_ID) {
        if (h->slab_count >= h->slab_cap) {
            int rc = hd_add_slab_meta_blk(st);
            if (rc != HD_OK)
                return rc;
        }
        if (h->slab_count >= atomic_load_explicit(&st->slabs_rt_cap, memory_order_relaxed)) {
            int rc = hd_ensure_rt_arrays(st, h->slab_count + 1u, h->part_count);
            if (rc != HD_OK)
                return rc;
        }
        sid = h->slab_count;
        hd_slab_rt_t* rt = hd_slab_rt(st, sid);
        memset(rt, 0, sizeof(*rt));
        rt->fd = -1;
        hd_slab_rt_init_atomics(rt);
        int rc = hd_slab_ensure_slot_map(st, rt);
        if (rc != HD_OK)
            return rc;

        if (st->is_disk) {
            hd_evict_lru_slabs_locked(st, sid);
            char spath[PATH_MAX];
            rc = hd_slab_path(st->dir_path, sid, spath);
            if (rc != HD_OK)
                return rc;
            int fd = open(spath, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
            if (fd < 0)
                return HD_ERR_IO;
            rc = hd_sys_prealloc_extend(fd, 0u, st->part_size);
            if (rc != HD_OK) {
                close(fd);
                (void)unlink(spath);
                return rc;
            }
            uint8_t* base = (uint8_t*)hd_sys_map_file_reserve(fd, st->part_size, HD_SLAB_BYTES, 0);
            if (!base) {
                close(fd);
                (void)unlink(spath);
                return HD_ERR_IO;
            }
            hd_sys_advise_random(fd, base, st->part_size);
            rt->fd = fd;
            rt->base = base;
            rt->reserved_bytes = HD_SLAB_BYTES;
            rt->mapped_bytes = st->part_size;
            rt->is_heap = 0u;
            rt->is_mapped = 1u;
            rt->lru_tick = ++st->lru_clock;
            atomic_store_explicit(&rt->ro_map, 0u, memory_order_relaxed);
            atomic_store_explicit(&rt->base_atomic, base, memory_order_release);
            hd_mapped_add(st, st->part_size);
            st->mapped_slab_count++;
        } else if (sid == 0u && st->part_size <= HD_HEAP_PROMOTE_BYTES) {
            uint8_t* hb = (uint8_t*)calloc(1, st->part_size);
            if (!hb)
                return HD_ERR_OOM;
            rt->base = hb;
            rt->reserved_bytes = st->part_size;
            rt->mapped_bytes = st->part_size;
            rt->is_heap = 1u;
            rt->is_mapped = 1u;
            atomic_store_explicit(&rt->ro_map, 0u, memory_order_relaxed);
            atomic_store_explicit(&rt->base_atomic, hb, memory_order_release);
            hd_mapped_add(st, st->part_size);
            st->mapped_slab_count++;
        } else {
            uint8_t* ab = (uint8_t*)hd_sys_map_anon_reserve(st->part_size, HD_SLAB_BYTES);
            if (!ab)
                return HD_ERR_OOM;
            rt->base = ab;
            rt->reserved_bytes = HD_SLAB_BYTES;
            rt->mapped_bytes = st->part_size;
            rt->is_heap = 0u;
            rt->is_mapped = 1u;
            atomic_store_explicit(&rt->ro_map, 0u, memory_order_relaxed);
            atomic_store_explicit(&rt->base_atomic, ab, memory_order_release);
            hd_mapped_add(st, st->part_size);
            st->mapped_slab_count++;
        }
        h->slab_count = sid + 1u;
        hd_slab_info_t* si = hd_slab_info(st, sid);
        memset(si, 0, sizeof(*si));
        si->slab_id = sid;
        si->flags = HD_SLAB_LIVE | HD_SLAB_DIRTY;
        si->committed_bytes = st->part_size;
        si->committed_slots = 1u;
        si->live_slots = 1u;
        hd_mark_slab_blk_dirty(st, sid);
        *out_slab_slot = HD_PACK_SLAB_SLOT(sid, 0u);
        return HD_OK;
    }

    int rc = hd_slab_ensure_mapped_locked(st, sid, 1);
    if (rc != HD_OK)
        return rc;
    hd_slab_rt_t* rt = hd_slab_rt(st, sid);
    rc = hd_slab_ensure_slot_map(st, rt);
    if (rc != HD_OK)
        return rc;
    hd_slab_info_t* si = hd_slab_info(st, sid);
    uint32_t slot = si->committed_slots;
    size_t old_bytes = si->committed_bytes;
    size_t new_bytes = old_bytes + st->part_size;

    if (st->is_disk) {
        rc = hd_sys_prealloc_extend(rt->fd, old_bytes, new_bytes);
        if (rc != HD_OK)
            return rc;
        rc = hd_sys_map_file_grow(rt->base, rt->fd, old_bytes, new_bytes, rt->reserved_bytes, 0);
        if (rc != HD_OK)
            return rc;
        rt->mapped_bytes = new_bytes;
        hd_mapped_add(st, st->part_size);
    } else if (rt->is_heap) {
        atomic_store_explicit(&rt->base_atomic, NULL, memory_order_relaxed);
        atomic_thread_fence(memory_order_seq_cst);
        if (hd_slab_pin_sum(rt) > 0u) {
            atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
            return HD_ERR_BUSY;
        }
        if (new_bytes <= HD_HEAP_PROMOTE_BYTES) {
            uint8_t* nb = (uint8_t*)realloc(rt->base, new_bytes);
            if (!nb) {
                atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
                return HD_ERR_OOM;
            }
            memset(nb + old_bytes, 0, st->part_size);
            rt->base = nb;
            rt->reserved_bytes = new_bytes;
            rt->mapped_bytes = new_bytes;
            atomic_store_explicit(&rt->base_atomic, nb, memory_order_release);
        } else {
            uint8_t* ab = (uint8_t*)hd_sys_map_anon_reserve(new_bytes, HD_SLAB_BYTES);
            if (!ab) {
                atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
                return HD_ERR_OOM;
            }
            memcpy(ab, rt->base, old_bytes);
            free(rt->base);
            rt->base = ab;
            rt->reserved_bytes = HD_SLAB_BYTES;
            rt->mapped_bytes = new_bytes;
            rt->is_heap = 0u;
            atomic_store_explicit(&rt->base_atomic, ab, memory_order_release);
        }
        hd_mapped_add(st, st->part_size);
    } else {
        rc = hd_sys_map_anon_grow(rt->base, old_bytes, new_bytes, rt->reserved_bytes);
        if (rc != HD_OK)
            return rc;
        rt->mapped_bytes = new_bytes;
        hd_mapped_add(st, st->part_size);
    }

    si->committed_bytes = (uint32_t)new_bytes;
    si->committed_slots = slot + 1u;
    si->live_slots++;
    si->flags |= HD_SLAB_DIRTY;
    hd_mark_slab_blk_dirty(st, sid);
    *out_slab_slot = HD_PACK_SLAB_SLOT(sid, slot);
    return HD_OK;
}

int hd_part_alloc(hd_store_t* st, uint32_t flags, uint32_t* out_part_id)
{
    if (!st || !out_part_id)
        return HD_ERR_INVALID;
    if (st->read_only)
        return HD_ERR_RDONLY;
    pthread_mutex_lock(&st->cache_mu);
    hd_meta_hdr_t* h = &st->live_hdr;

    // Recycle freed part_id in O(1); zero only previously used bytes to preserve demand-paging on large parts
    uint32_t reuse_pid = HD_INVALID_ID;
    uint32_t reuse_ss = HD_INVALID_ID;
    uint32_t prev_used = 0u;
    if (h->free_part_head != HD_INVALID_ID) {
        uint32_t pid = h->free_part_head;
        if (pid < h->part_count) {
            hd_part_entry_t* rpe = hd_part_info(st, pid);
            h->free_part_head = rpe->item_count;
            reuse_pid = pid;
            prev_used = (uint32_t)rpe->aux;
            uint32_t ss = rpe->slab_slot;
            uint32_t sid = HD_UNPACK_SLAB_ID(ss);
            uint32_t slot = HD_UNPACK_SLOT_IDX(ss);
            if (ss != HD_INVALID_ID && sid < h->slab_count
                && (hd_slab_info_const(st, sid)->flags & HD_SLAB_LIVE) != 0u
                && slot < hd_slab_info_const(st, sid)->committed_slots) {
                reuse_ss = ss;
            }
        } else {
            h->free_part_head = HD_INVALID_ID;
        }
    }
    if (reuse_pid != HD_INVALID_ID) {
        if (reuse_ss != HD_INVALID_ID) {
            uint32_t rsid = HD_UNPACK_SLAB_ID(reuse_ss);
            uint32_t rslot = HD_UNPACK_SLOT_IDX(reuse_ss);
            int rc = hd_slab_ensure_mapped_locked(st, rsid, 1);
            if (rc != HD_OK) {
                hd_part_info(st, reuse_pid)->item_count = h->free_part_head;
                h->free_part_head = reuse_pid;
                pthread_mutex_unlock(&st->cache_mu);
                return rc;
            }
            hd_slab_rt_t* rrt = hd_slab_rt(st, rsid);
            rc = hd_slab_ensure_slot_map(st, rrt);
            if (rc != HD_OK) {
                hd_part_info(st, reuse_pid)->item_count = h->free_part_head;
                h->free_part_head = reuse_pid;
                pthread_mutex_unlock(&st->cache_mu);
                return rc;
            }
            uint8_t* ptr = rrt->base + (size_t)rslot * st->part_size;
            size_t zlen = (st->part_size > HD_MIN_PART_SIZE && prev_used > 0u && prev_used < st->part_size)
                ? hd_align4k(prev_used)
                : (size_t)st->part_size;
            if (zlen > st->part_size)
                zlen = st->part_size;
            if (!st->is_disk && !rrt->is_heap)
                hd_sys_zero_anon(ptr, zlen);
            else
                memset(ptr, 0, zlen);
            hd_slab_info_t* rsi = hd_slab_info(st, rsid);
            rsi->live_slots++;
            rsi->flags |= HD_SLAB_DIRTY;
            hd_mark_slab_blk_dirty(st, rsid);
        } else {
            int rc = hd_slab_alloc_slot_locked(st, &reuse_ss);
            if (rc != HD_OK) {
                hd_part_info(st, reuse_pid)->item_count = h->free_part_head;
                h->free_part_head = reuse_pid;
                pthread_mutex_unlock(&st->cache_mu);
                return rc;
            }
        }
        hd_part_entry_t* pe = hd_part_info(st, reuse_pid);
        memset(pe, 0, sizeof(*pe));
        pe->part_id = reuse_pid;
        pe->slab_slot = reuse_ss;
        pe->flags = (flags & ~HD_PART_FREE) | HD_PART_ACTIVE | HD_PART_DIRTY;
        pe->dirty_gen = atomic_fetch_add_explicit(&st->write_gen, 1u, memory_order_relaxed) + 1u;
        hd_slab_mark_slot_dirty(st, HD_UNPACK_SLAB_ID(reuse_ss), HD_UNPACK_SLOT_IDX(reuse_ss), reuse_pid);
        hd_mark_part_blk_dirty(st, reuse_pid);
        hd_mark_dirty_hdr_only(st);
        pthread_mutex_unlock(&st->cache_mu);
        *out_part_id = reuse_pid;
        return HD_OK;
    }

    if (h->part_count >= h->part_cap) {
        int rc = hd_add_part_meta_blk(st);
        if (rc != HD_OK) {
            pthread_mutex_unlock(&st->cache_mu);
            return rc;
        }
    }
    if (h->part_count >= atomic_load_explicit(&st->part_locks_cap, memory_order_relaxed)) {
        int rc = hd_ensure_rt_arrays(st, h->slab_count, h->part_count + 1u);
        if (rc != HD_OK) {
            pthread_mutex_unlock(&st->cache_mu);
            return rc;
        }
    }

    uint32_t slab_slot = 0u;
    int rc = hd_slab_alloc_slot_locked(st, &slab_slot);
    if (rc != HD_OK) {
        pthread_mutex_unlock(&st->cache_mu);
        return rc;
    }
    uint32_t pid = h->part_count;
    hd_part_entry_t* pe = hd_part_info(st, pid);
    memset(pe, 0, sizeof(*pe));
    pe->part_id = pid;
    pe->slab_slot = slab_slot;
    pe->flags = (flags & ~HD_PART_FREE) | HD_PART_ACTIVE | HD_PART_DIRTY;
    pe->dirty_gen = atomic_fetch_add_explicit(&st->write_gen, 1u, memory_order_relaxed) + 1u;
    h->part_count = pid + 1u;
    hd_slab_mark_slot_dirty(st, HD_UNPACK_SLAB_ID(slab_slot), HD_UNPACK_SLOT_IDX(slab_slot), pid);
    hd_mark_part_blk_dirty(st, pid);
    hd_mark_dirty_hdr_only(st);
    pthread_mutex_unlock(&st->cache_mu);
    *out_part_id = pid;
    return HD_OK;
}

int hd_part_free(hd_store_t* st, uint32_t part_id)
{
    if (!st)
        return HD_ERR_INVALID;
    if (st->read_only)
        return HD_ERR_RDONLY;
    hd_meta_hdr_t* h = &st->live_hdr;
    if (part_id >= h->part_count)
        return HD_ERR_INVALID;
    hd_rwlock_t* plock = hd_part_lock(st, part_id);
    if (!hd_rwlock_try_wlock(plock))
        return HD_ERR_BUSY;

    pthread_mutex_lock(&st->cache_mu);
    hd_part_entry_t* pe = hd_part_info(st, part_id);
    if ((pe->flags & HD_PART_FREE) != 0u) {
        pthread_mutex_unlock(&st->cache_mu);
        hd_rwlock_wunlock(plock);
        return HD_OK;
    }
    uint32_t sid = HD_UNPACK_SLAB_ID(pe->slab_slot);
    uint32_t slot = HD_UNPACK_SLOT_IDX(pe->slab_slot);
    uint32_t prev_used = pe->used_bytes;
    hd_slab_info_t* si = hd_slab_info(st, sid);

    uint8_t prev_clk = atomic_exchange_explicit(hd_part_clk(st, part_id), 0u, memory_order_relaxed);
    if ((prev_clk & HD_PCLK_RESIDENT) != 0u)
        hd_resident_sub(st, st->part_size);
    hd_slab_clear_slot_dirty(st, sid, slot);
    uint32_t slab_cap = atomic_load_explicit(&st->slabs_rt_cap, memory_order_acquire);
    if (sid < slab_cap) {
        hd_slab_rt_t* srt = hd_slab_rt(st, sid);
        if (srt->slot_part_id && slot < srt->slot_part_cap)
            srt->slot_part_id[slot] = HD_INVALID_ID;
    }

    pe->flags = HD_PART_FREE;
    pe->item_count = h->free_part_head;
    pe->used_bytes = 0u;
    pe->bloom64 = 0u;
    pe->aux = prev_used;
    h->free_part_head = part_id;
    hd_mark_part_blk_dirty(st, part_id);

    if (si->live_slots > 0u)
        si->live_slots--;
    hd_slab_rt_t* rt = hd_slab_rt(st, sid);
    if (si->live_slots == 0u && hd_slab_pin_sum(rt) == 0u) {
        atomic_store_explicit(&rt->base_atomic, NULL, memory_order_relaxed);
        atomic_thread_fence(memory_order_seq_cst);
        if (hd_slab_pin_sum(rt) > 0u) {
            atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
        } else {
            if (rt->is_mapped && rt->base) {
                if (rt->is_heap)
                    free(rt->base);
                else
                    hd_sys_unmap(rt->base, rt->reserved_bytes);
                hd_mapped_sub(st, rt->mapped_bytes);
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
                if (hd_slab_path(st->dir_path, sid, spath) == HD_OK)
                    (void)unlink(spath);
            }
            si->flags = 0u;
            si->committed_bytes = 0u;
            si->committed_slots = 0u;
            si->slab_crc32c = 0u;
        }
    }
    hd_mark_slab_blk_dirty(st, sid);
    hd_mark_dirty_hdr_only(st);
    pthread_mutex_unlock(&st->cache_mu);
    hd_rwlock_wunlock(plock);
    return HD_OK;
}

static __attribute__((noinline, cold)) int hd_part_acquire_ro_slow(
    hd_store_t* st, uint32_t part_id, uint32_t shard, int locked, const void** out_ptr)
{
    pthread_mutex_lock(&st->cache_mu);
    const hd_part_entry_t* pe = hd_part_info_const(st, part_id);
    if ((pe->flags & HD_PART_FREE) != 0u) {
        pthread_mutex_unlock(&st->cache_mu);
        if (locked)
            hd_rwlock_runlock(hd_part_lock(st, part_id));
        return HD_ERR_INVALID;
    }
    uint32_t sid = HD_UNPACK_SLAB_ID(pe->slab_slot);
    uint32_t slot = HD_UNPACK_SLOT_IDX(pe->slab_slot);
    int rc = hd_slab_ensure_mapped_locked(st, sid, 0);
    if (rc != HD_OK) {
        pthread_mutex_unlock(&st->cache_mu);
        if (locked)
            hd_rwlock_runlock(hd_part_lock(st, part_id));
        return rc;
    }
    hd_slab_rt_t* rt = hd_slab_rt(st, sid);
    atomic_fetch_add_explicit(&rt->pins[shard].count, 1u, memory_order_release);
    *out_ptr = rt->base + (size_t)slot * st->part_size;
    pthread_mutex_unlock(&st->cache_mu);
    if (st->is_disk)
        hd_part_clock_touch_cold(st, part_id);
    return HD_OK;
}

static __attribute__((noinline, cold)) int hd_part_clock_ro_tail(
    hd_store_t* st, uint32_t part_id, const void* ptr, const void** out_ptr)
{
    hd_part_clock_touch_cold(st, part_id);
    *out_ptr = ptr;
    return HD_OK;
}

static __attribute__((noinline, cold)) int hd_part_clock_rw_tail(
    hd_store_t* st, uint32_t part_id, void* ptr, void** out_ptr)
{
    hd_part_clock_touch_cold(st, part_id);
    *out_ptr = ptr;
    return HD_OK;
}

int hd_part_acquire_ro(hd_store_t* st, uint32_t part_id, const void** out_ptr)
{
    if (__builtin_expect(!st || !out_ptr, 0))
        return HD_ERR_INVALID;
    if (__builtin_expect(part_id >= st->live_hdr.part_count, 0))
        return HD_ERR_INVALID;
    int locked = !st->read_only;
    hd_rwlock_t* plock = locked ? hd_part_lock(st, part_id) : NULL;
    if (locked && __builtin_expect(!hd_rwlock_try_rlock(plock), 0))
        return HD_ERR_BUSY;

    const hd_part_entry_t* pe = hd_part_info_const(st, part_id);
    if (__builtin_expect((pe->flags & HD_PART_FREE) != 0u, 0)) {
        if (locked)
            hd_rwlock_runlock(plock);
        return HD_ERR_INVALID;
    }
    uint32_t sid = HD_UNPACK_SLAB_ID(pe->slab_slot);
    uint32_t slot = HD_UNPACK_SLOT_IDX(pe->slab_slot);
    uint32_t shard = hd_pin_shard_idx();

    if (__builtin_expect(sid < atomic_load_explicit(&st->slabs_rt_cap, memory_order_acquire), 1)) {
        hd_slab_rt_t* rt = hd_slab_rt(st, sid);
        atomic_fetch_add_explicit(&rt->pins[shard].count, 1u, memory_order_relaxed);
        atomic_thread_fence(memory_order_seq_cst);
        uint8_t* base = atomic_load_explicit(&rt->base_atomic, memory_order_acquire);
        if (__builtin_expect(base != NULL, 1)) {
            const void* ptr = base + (size_t)slot * st->part_size;
            if (st->is_disk) {
                uint8_t clk = atomic_load_explicit(hd_part_clk(st, part_id), memory_order_relaxed);
                if (__builtin_expect((clk & 3u) != 3u, 0))
                    return hd_part_clock_ro_tail(st, part_id, ptr, out_ptr);
            }
            *out_ptr = ptr;
            return HD_OK;
        }
        atomic_fetch_sub_explicit(&rt->pins[shard].count, 1u, memory_order_release);
    }
    return hd_part_acquire_ro_slow(st, part_id, shard, locked, out_ptr);
}

void hd_part_release_ro(hd_store_t* st, uint32_t part_id)
{
    if (__builtin_expect(!st, 0))
        return;
    const hd_part_entry_t* pe = hd_part_info_const(st, part_id);
    uint32_t sid = HD_UNPACK_SLAB_ID(pe->slab_slot);
    uint32_t shard = hd_pin_shard_idx();
    if (__builtin_expect(sid < atomic_load_explicit(&st->slabs_rt_cap, memory_order_acquire), 1))
        atomic_fetch_sub_explicit(&hd_slab_rt(st, sid)->pins[shard].count, 1u, memory_order_release);
    if (!st->read_only)
        hd_rwlock_runlock(hd_part_lock(st, part_id));
}

static __attribute__((noinline, cold)) int hd_part_acquire_rw_slow(
    hd_store_t* st, uint32_t part_id, uint32_t shard, void** out_ptr)
{
    pthread_mutex_lock(&st->cache_mu);
    hd_part_entry_t* pe = hd_part_info(st, part_id);
    if ((pe->flags & HD_PART_FREE) != 0u) {
        pthread_mutex_unlock(&st->cache_mu);
        hd_rwlock_wunlock(hd_part_lock(st, part_id));
        return HD_ERR_INVALID;
    }
    uint32_t sid = HD_UNPACK_SLAB_ID(pe->slab_slot);
    uint32_t slot = HD_UNPACK_SLOT_IDX(pe->slab_slot);
    int rc = hd_slab_ensure_mapped_locked(st, sid, 1);
    if (rc != HD_OK) {
        pthread_mutex_unlock(&st->cache_mu);
        hd_rwlock_wunlock(hd_part_lock(st, part_id));
        return rc;
    }
    hd_slab_rt_t* rt = hd_slab_rt(st, sid);
    atomic_fetch_add_explicit(&rt->pins[shard].count, 1u, memory_order_release);
    *out_ptr = rt->base + (size_t)slot * st->part_size;
    pthread_mutex_unlock(&st->cache_mu);
    if (st->is_disk)
        hd_part_clock_touch_cold(st, part_id);
    return HD_OK;
}

int hd_part_acquire_rw(hd_store_t* st, uint32_t part_id, void** out_ptr)
{
    if (__builtin_expect(!st || !out_ptr, 0))
        return HD_ERR_INVALID;
    if (__builtin_expect(st->read_only, 0))
        return HD_ERR_RDONLY;
    if (__builtin_expect(part_id >= st->live_hdr.part_count, 0))
        return HD_ERR_INVALID;
    hd_rwlock_t* plock = hd_part_lock(st, part_id);
    if (__builtin_expect(!hd_rwlock_try_wlock(plock), 0))
        return HD_ERR_BUSY;

    hd_part_entry_t* pe = hd_part_info(st, part_id);
    if (__builtin_expect((pe->flags & HD_PART_FREE) != 0u, 0)) {
        hd_rwlock_wunlock(plock);
        return HD_ERR_INVALID;
    }
    uint32_t sid = HD_UNPACK_SLAB_ID(pe->slab_slot);
    uint32_t slot = HD_UNPACK_SLOT_IDX(pe->slab_slot);
    uint32_t shard = hd_pin_shard_idx();

    if (__builtin_expect(sid < atomic_load_explicit(&st->slabs_rt_cap, memory_order_acquire), 1)) {
        hd_slab_rt_t* rt = hd_slab_rt(st, sid);
        atomic_fetch_add_explicit(&rt->pins[shard].count, 1u, memory_order_relaxed);
        atomic_thread_fence(memory_order_seq_cst);
        uint8_t* base = atomic_load_explicit(&rt->base_atomic, memory_order_acquire);
        if (__builtin_expect(base != NULL && atomic_load_explicit(&rt->ro_map, memory_order_relaxed) == 0u, 1)) {
            void* ptr = base + (size_t)slot * st->part_size;
            if (st->is_disk) {
                uint8_t clk = atomic_load_explicit(hd_part_clk(st, part_id), memory_order_relaxed);
                if (__builtin_expect((clk & 3u) != 3u, 0))
                    return hd_part_clock_rw_tail(st, part_id, ptr, out_ptr);
            }
            *out_ptr = ptr;
            return HD_OK;
        }
        atomic_fetch_sub_explicit(&rt->pins[shard].count, 1u, memory_order_release);
    }
    return hd_part_acquire_rw_slow(st, part_id, shard, out_ptr);
}

static __attribute__((noinline, cold)) void hd_part_release_rw_dirty_tail(
    hd_store_t* st, uint32_t part_id, uint32_t sid, uint32_t slot, uint32_t shard)
{
    pthread_mutex_lock(&st->cache_mu);
    hd_part_entry_t* pe = hd_part_info(st, part_id);
    hd_slab_info_t* si = hd_slab_info(st, sid);
    int was_dirty = (pe->flags & HD_PART_DIRTY) != 0u;
    pe->flags |= HD_PART_DIRTY;
    pe->flags &= ~HD_PART_SEALED;
    uint64_t g = atomic_fetch_add_explicit(&st->write_gen, 1u, memory_order_relaxed) + 1u;
    pe->dirty_gen = g;
    si->flags |= HD_SLAB_DIRTY;
    si->dirty_gen = g;
    hd_slab_mark_slot_dirty(st, sid, slot, part_id);
    hd_mark_part_blk_dirty(st, part_id);
    hd_mark_slab_blk_dirty(st, sid);
    hd_mark_dirty_hdr_only(st);
    if (st->is_disk && !was_dirty) {
        st->dirty_bytes_est += st->part_size;
        if (st->dirty_bytes_est >= HD_BG_DIRTY_WATERMARK) {
            hd_slab_rt_t* rt = hd_slab_rt(st, sid);
            if (rt->is_mapped) {
                hd_sys_bg_writeback(rt->fd, rt->base, 0u, rt->mapped_bytes);
                st->bg_hints++;
            }
            st->dirty_bytes_est = 0u;
        }
    }
    pthread_mutex_unlock(&st->cache_mu);
    if (__builtin_expect(sid < atomic_load_explicit(&st->slabs_rt_cap, memory_order_acquire), 1))
        atomic_fetch_sub_explicit(&hd_slab_rt(st, sid)->pins[shard].count, 1u, memory_order_release);
    hd_rwlock_wunlock(hd_part_lock(st, part_id));
}

void hd_part_release_rw(hd_store_t* st, uint32_t part_id, int modified)
{
    if (__builtin_expect(!st, 0))
        return;
    hd_part_entry_t* pe = hd_part_info(st, part_id);
    uint32_t sid = HD_UNPACK_SLAB_ID(pe->slab_slot);
    uint32_t slot = HD_UNPACK_SLOT_IDX(pe->slab_slot);
    uint32_t shard = hd_pin_shard_idx();
    if (modified) {
        hd_meta_hdr_t* h = &st->live_hdr;
        hd_slab_info_t* si = hd_slab_info(st, sid);
        if (__builtin_expect((pe->flags & HD_PART_DIRTY) != 0u && (pe->flags & HD_PART_SEALED) == 0u
                && (si->flags & HD_SLAB_DIRTY) != 0u && (h->flags & HD_HDR_DIRTY) != 0u,
                1)) {
            pe->dirty_gen = atomic_fetch_add_explicit(&st->write_gen, 1u, memory_order_relaxed) + 1u;
        } else {
            hd_part_release_rw_dirty_tail(st, part_id, sid, slot, shard);
            return;
        }
    }
    if (__builtin_expect(sid < atomic_load_explicit(&st->slabs_rt_cap, memory_order_acquire), 1))
        atomic_fetch_sub_explicit(&hd_slab_rt(st, sid)->pins[shard].count, 1u, memory_order_release);
    hd_rwlock_wunlock(hd_part_lock(st, part_id));
}

void hd_part_prefetch(hd_store_t* st, const uint32_t* part_ids, size_t n, int keep_hot)
{
    if (!st || !st->is_disk || !part_ids || n == 0u)
        return;
    // Skip prefetch when resident budget is too tight (avoids WILLNEED + CLOCK eviction thrash)
    uint64_t budget_parts = st->max_resident_bytes >> st->part_shift;
    if (budget_parts <= 4u)
        return;
    uint32_t pc = st->live_hdr.part_count;
    uint32_t pl_cap = atomic_load_explicit(&st->part_locks_cap, memory_order_acquire);
    int any_cold = 0;
    for (size_t k = 0u; k < n; k++) {
        uint32_t pid = part_ids[k];
        if (pid < pc && pid < pl_cap
            && (atomic_load_explicit(hd_part_clk(st, pid), memory_order_relaxed) & HD_PCLK_RESIDENT) == 0u) {
            any_cold = 1;
            break;
        }
    }
    if (!any_cold)
        return;
    size_t max_pref = (size_t)(budget_parts >> 1);
    if (max_pref > 64u)
        max_pref = 64u;
    size_t issued = 0u;
    pthread_mutex_lock(&st->cache_mu);
    pc = st->live_hdr.part_count;
    pl_cap = atomic_load_explicit(&st->part_locks_cap, memory_order_acquire);
    uint64_t offs[64];
    uint32_t lens[64];
    size_t i = 0u;
    while (i < n && issued < max_pref) {
        uint32_t pid = part_ids[i];
        if (pid >= pc || (hd_part_info_const(st, pid)->flags & HD_PART_FREE) != 0u
            || (pid < pl_cap
                && (atomic_load_explicit(hd_part_clk(st, pid), memory_order_relaxed) & HD_PCLK_RESIDENT) != 0u)) {
            i++;
            continue;
        }
        uint32_t sid = HD_UNPACK_SLAB_ID(hd_part_info_const(st, pid)->slab_slot);
        if (hd_slab_ensure_mapped_locked(st, sid, 0) != HD_OK) {
            i++;
            continue;
        }
        size_t cnt = 0u;
        while (i < n && cnt < 64u && issued < max_pref) {
            uint32_t p2 = part_ids[i];
            if (p2 >= pc) {
                i++;
                continue;
            }
            if (p2 < pl_cap
                && (atomic_load_explicit(hd_part_clk(st, p2), memory_order_relaxed) & HD_PCLK_RESIDENT) != 0u) {
                i++;
                continue;
            }
            const hd_part_entry_t* pe2 = hd_part_info_const(st, p2);
            if ((pe2->flags & HD_PART_FREE) != 0u) {
                i++;
                continue;
            }
            if (HD_UNPACK_SLAB_ID(pe2->slab_slot) != sid)
                break;
            offs[cnt] = (uint64_t)HD_UNPACK_SLOT_IDX(pe2->slab_slot) * st->part_size;
            lens[cnt] = (uint32_t)hd_part_crc_len(st, pe2);
            cnt++;
            issued++;
            i++;
        }
        if (cnt > 0u) {
            hd_slab_rt_t* rt = hd_slab_rt(st, sid);
            hd_sys_prefetch_vec(rt->fd, rt->base, offs, lens, cnt, keep_hot);
        }
    }
    pthread_mutex_unlock(&st->cache_mu);
}

int hd_store_persist(hd_store_t* st, int full)
{
    if (!st)
        return HD_ERR_INVALID;
    if (st->read_only)
        return HD_ERR_RDONLY;
    if (!st->is_disk)
        return HD_OK;
    if (!hd_rwlock_try_wlock(&st->store_lock))
        return HD_ERR_BUSY;

    uint32_t sc = st->live_hdr.slab_count;
    int rc = HD_OK;

    // Phase 1: O(dirty_parts) CRC32C + flush of dirty data partitions (clear dirty flags ONLY after barrier succeeds)
    pthread_mutex_lock(&st->cache_mu);
    for (uint32_t s = 0u; s < sc; s++) {
        hd_slab_info_t* si = hd_slab_info(st, s);
        if ((si->flags & HD_SLAB_LIVE) == 0u || (si->flags & HD_SLAB_DIRTY) == 0u)
            continue;
        rc = hd_slab_ensure_mapped_locked(st, s, 1);
        if (rc != HD_OK)
            break;
        hd_slab_rt_t* rt = hd_slab_rt(st, s);
        size_t span_start = SIZE_MAX;
        size_t span_end = 0u;
        for (uint32_t w = 0u; w < HD_SLAB_DIRTY_WORDS; w++) {
            uint64_t bits = rt->dirty_slots[w];
            while (bits != 0u) {
                uint32_t b = (uint32_t)__builtin_ctzll(bits);
                bits &= bits - 1u;
                uint32_t slot = (w << 6) | b;
                uint32_t pid = (rt->slot_part_id && slot < rt->slot_part_cap) ? rt->slot_part_id[slot] : HD_INVALID_ID;
                if (pid == HD_INVALID_ID || pid >= st->live_hdr.part_count)
                    continue;
                hd_part_entry_t* pe = hd_part_info(st, pid);
                if ((pe->flags & HD_PART_FREE) != 0u)
                    continue;
                size_t off = (size_t)slot * st->part_size;
                size_t clen = hd_part_crc_len(st, pe);
                pe->data_crc32c = hd_crc32c(rt->base + off, clen);
                hd_mark_part_blk_dirty(st, pid);
                if (off < span_start)
                    span_start = off;
                if (off + clen > span_end)
                    span_end = off + clen;
            }
        }
        uint32_t scrc = 0u;
        uint32_t cslots = si->committed_slots;
        const uint32_t* spid = rt->slot_part_id;
        uint32_t spcap = rt->slot_part_cap;
        uint32_t pcnt = st->live_hdr.part_count;
        for (uint32_t slot = 0u; slot < cslots; slot++) {
            uint32_t pid = (spid && slot < spcap) ? spid[slot] : HD_INVALID_ID;
            if (pid == HD_INVALID_ID || pid >= pcnt)
                continue;
            const hd_part_entry_t* pe = hd_part_info_const(st, pid);
            if ((pe->flags & HD_PART_FREE) == 0u)
                scrc = hd_crc32c_update(scrc, &pe->data_crc32c, sizeof(uint32_t));
        }
        if (span_start < span_end) {
            rc = hd_sys_persist_range(rt->fd, rt->base, span_start, span_end - span_start);
            if (rc != HD_OK)
                break;
        }
        rc = hd_sys_barrier(rt->fd, full);
        if (rc != HD_OK)
            break;
        for (uint32_t w = 0u; w < HD_SLAB_DIRTY_WORDS; w++) {
            uint64_t bits = rt->dirty_slots[w];
            while (bits != 0u) {
                uint32_t b = (uint32_t)__builtin_ctzll(bits);
                bits &= bits - 1u;
                uint32_t slot = (w << 6) | b;
                uint32_t pid = (spid && slot < spcap) ? spid[slot] : HD_INVALID_ID;
                if (pid == HD_INVALID_ID || pid >= pcnt)
                    continue;
                hd_part_entry_t* pe = hd_part_info(st, pid);
                if ((pe->flags & HD_PART_FREE) == 0u) {
                    pe->flags &= ~HD_PART_DIRTY;
                    hd_mark_part_blk_dirty(st, pid);
                }
            }
            rt->dirty_slots[w] = 0u;
        }
        si->slab_crc32c = scrc;
        si->flags &= ~HD_SLAB_DIRTY;
        hd_mark_slab_blk_dirty(st, s);
    }
    pthread_mutex_unlock(&st->cache_mu);

    // Phase 2: dirty-only idx.mds & meta.mds block CRC/flush + ordered atomic A/B superblock publish
    if (rc == HD_OK) {
        rc = hd_flush_meta_blocks(st, 1, 1, full, NULL, NULL);
        if (rc == HD_OK && full && st->dir_path) {
            int dfd = open(st->dir_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
            if (dfd >= 0) {
                rc = hd_sys_barrier(dfd, 1);
                close(dfd);
            }
        }
        if (rc == HD_OK) {
            st->dirty_bytes_est = 0u;
            st->persist_count++;
        } else {
            hd_store_mark_meta_dirty(st);
        }
    }

    hd_rwlock_wunlock(&st->store_lock);
    return rc;
}

void hd_persist_plan_init(hd_persist_plan_t* p)
{
    if (!p)
        return;
    memset(p, 0, sizeof(*p));
    p->idx_fd = -1;
    p->meta_fd = -1;
    p->dir_fd = -1;
}

void hd_persist_plan_free(hd_persist_plan_t* p)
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

int hd_store_persist_prep(hd_store_t* st, hd_persist_plan_t* p)
{
    if (!st || !p)
        return HD_ERR_INVALID;
    hd_persist_plan_init(p);
    if (st->read_only)
        return HD_ERR_RDONLY;
    if (!st->is_disk || atomic_load_explicit(&st->closed, memory_order_acquire))
        return HD_OK;

    p->st = st;
    p->start_gen = atomic_load_explicit(&st->write_gen, memory_order_acquire);
    uint32_t sc = st->live_hdr.slab_count;
    int rc = HD_OK;

    pthread_mutex_lock(&st->cache_mu);
    uint32_t dirty_cnt = 0u;
    for (uint32_t s = 0u; s < sc; s++) {
        const hd_slab_info_t* si = hd_slab_info_const(st, s);
        if ((si->flags & HD_SLAB_LIVE) != 0u && (si->flags & HD_SLAB_DIRTY) != 0u)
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
            hd_persist_plan_init(p);
            return HD_ERR_OOM;
        }
        for (uint32_t i = 0u; i < dirty_cnt; i++)
            p->data_fds[i] = -1;
        uint32_t n = 0u;
        for (uint32_t s = 0u; s < sc && n < dirty_cnt; s++) {
            const hd_slab_info_t* si = hd_slab_info_const(st, s);
            if ((si->flags & HD_SLAB_LIVE) == 0u || (si->flags & HD_SLAB_DIRTY) == 0u)
                continue;
            rc = hd_slab_ensure_mapped_locked(st, s, 1);
            if (rc != HD_OK)
                break;
            hd_slab_rt_t* rt = hd_slab_rt(st, s);
            for (uint32_t w = 0u; w < HD_SLAB_DIRTY_WORDS; w++) {
                uint64_t bits = rt->dirty_slots[w];
                while (bits != 0u) {
                    uint32_t b = (uint32_t)__builtin_ctzll(bits);
                    bits &= bits - 1u;
                    uint32_t slot = (w << 6) | b;
                    uint32_t pid = (rt->slot_part_id && slot < rt->slot_part_cap) ? rt->slot_part_id[slot] : HD_INVALID_ID;
                    if (pid == HD_INVALID_ID || pid >= st->live_hdr.part_count)
                        continue;
                    hd_part_entry_t* pe = hd_part_info(st, pid);
                    if ((pe->flags & HD_PART_FREE) != 0u)
                        continue;
                    size_t off = (size_t)slot * st->part_size;
                    pe->data_crc32c = hd_crc32c(rt->base + off, hd_part_crc_len(st, pe));
                    hd_mark_part_blk_dirty(st, pid);
                }
            }
            uint32_t scrc = 0u;
            for (uint32_t slot = 0u; slot < si->committed_slots; slot++) {
                uint32_t pid = (rt->slot_part_id && slot < rt->slot_part_cap) ? rt->slot_part_id[slot] : HD_INVALID_ID;
                if (pid == HD_INVALID_ID || pid >= st->live_hdr.part_count)
                    continue;
                const hd_part_entry_t* pe = hd_part_info_const(st, pid);
                if ((pe->flags & HD_PART_FREE) == 0u)
                    scrc = hd_crc32c_update(scrc, &pe->data_crc32c, sizeof(uint32_t));
            }
            int dfd = fcntl(rt->fd, F_DUPFD_CLOEXEC, 0);
            if (dfd < 0) {
                rc = HD_ERR_IO;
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
    if (rc == HD_OK && st->idx_fd >= 0) {
        p->idx_fd = fcntl(st->idx_fd, F_DUPFD_CLOEXEC, 0);
        if (p->idx_fd < 0)
            rc = HD_ERR_IO;
    }
    pthread_mutex_unlock(&st->cache_mu);
    if (rc != HD_OK)
        hd_persist_plan_free(p);
    return rc;
}

int hd_store_persist_sync_data(hd_persist_plan_t* p, int full)
{
    if (!p)
        return HD_OK;
    int rc = HD_OK;
    uint32_t nfds = p->ndata_fds;
    for (uint32_t i = 0u; i < nfds; i++) {
        int fd = p->data_fds[i];
        if (fd < 0)
            continue;
        if (rc == HD_OK)
            rc = hd_sys_barrier(fd, full);
        close(fd);
        p->data_fds[i] = -1;
    }
    if (p->idx_fd >= 0) {
        if (rc == HD_OK)
            rc = hd_sys_barrier(p->idx_fd, full);
        close(p->idx_fd);
        p->idx_fd = -1;
    }
    return rc;
}

int hd_store_persist_commit_meta(hd_persist_plan_t* p, int full, int* out_clean)
{
    if (out_clean)
        *out_clean = 1;
    if (!p || !p->st || !p->st->is_disk || atomic_load_explicit(&p->st->closed, memory_order_acquire))
        return HD_OK;
    hd_store_t* st = p->st;

    // Dup meta_fd (and optional dir_fd) BEFORE mutating dirty state so dup failure leaves store dirty for retry
    int mfd = fcntl(st->meta_fd, F_DUPFD_CLOEXEC, 0);
    if (mfd < 0)
        return HD_ERR_IO;
    int dfd = -1;
    if (full && st->dir_path)
        dfd = open(st->dir_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);

    pthread_mutex_lock(&st->cache_mu);
    for (uint32_t i = 0u; i < p->nslabs; i++) {
        uint32_t s = p->slab_ids[i];
        if (s >= st->live_hdr.slab_count)
            continue;
        hd_slab_info_t* si = hd_slab_info(st, s);
        if ((si->flags & HD_SLAB_LIVE) == 0u)
            continue;
        hd_slab_rt_t* rt = hd_slab_rt(st, s);
        int still_dirty = 0;
        for (uint32_t w = 0u; w < HD_SLAB_DIRTY_WORDS; w++) {
            uint64_t bits = rt->dirty_slots[w];
            uint64_t remain = 0u;
            while (bits != 0u) {
                uint32_t b = (uint32_t)__builtin_ctzll(bits);
                bits &= bits - 1u;
                uint32_t slot = (w << 6) | b;
                uint32_t pid = (rt->slot_part_id && slot < rt->slot_part_cap) ? rt->slot_part_id[slot] : HD_INVALID_ID;
                if (pid == HD_INVALID_ID || pid >= st->live_hdr.part_count)
                    continue;
                hd_part_entry_t* pe = hd_part_info(st, pid);
                if ((pe->flags & HD_PART_FREE) != 0u)
                    continue;
                if (pe->dirty_gen <= p->start_gen) {
                    pe->flags &= ~HD_PART_DIRTY;
                    hd_mark_part_blk_dirty(st, pid);
                } else {
                    remain |= (1ull << b);
                    still_dirty = 1;
                    hd_mark_part_blk_dirty(st, pid);
                }
            }
            rt->dirty_slots[w] = remain;
        }
        if (!still_dirty) {
            si->slab_crc32c = p->slab_crcs[i];
            si->flags &= ~HD_SLAB_DIRTY;
            hd_mark_slab_blk_dirty(st, s);
        }
    }
    pthread_mutex_unlock(&st->cache_mu);

    uint64_t cur_gen = atomic_load_explicit(&st->write_gen, memory_order_acquire);
    int all_clean = (cur_gen == p->start_gen);
    if (out_clean)
        *out_clean = all_clean;
    int rc = hd_flush_meta_blocks(st, all_clean, 0, full, &p->sb_hdr, &p->sb_slot);
    if (rc != HD_OK) {
        close(mfd);
        if (dfd >= 0)
            close(dfd);
        hd_store_mark_meta_dirty(st);
        return rc;
    }
    p->sb_pending = 1u;
    p->meta_fd = mfd;
    p->dir_fd = dfd;
    return HD_OK;
}

int hd_store_persist_sync_meta(hd_persist_plan_t* p, int full)
{
    if (!p)
        return HD_OK;
    int rc = HD_OK;
    if (p->meta_fd >= 0) {
        // Barrier #1: flush SLAB/PART/DIR blocks + Block 0 inline dir BEFORE publishing new A/B superblock slot
        rc = hd_sys_barrier(p->meta_fd, full);
        if (rc == HD_OK && p->sb_pending)
            rc = hd_pwrite_all(p->meta_fd, &p->sb_hdr, sizeof(p->sb_hdr), (off_t)p->sb_slot * HD_PAGE_SIZE);
        // Barrier #2: flush the newly published A/B superblock slot
        if (rc == HD_OK)
            rc = hd_sys_barrier(p->meta_fd, full);
        close(p->meta_fd);
        p->meta_fd = -1;
    }
    if (p->dir_fd >= 0) {
        if (rc == HD_OK)
            rc = hd_sys_barrier(p->dir_fd, 1);
        close(p->dir_fd);
        p->dir_fd = -1;
    }
    return rc;
}

void hd_store_persist_finish_meta(hd_persist_plan_t* p, int sync_rc)
{
    if (!p || !p->st || !p->st->is_disk || atomic_load_explicit(&p->st->closed, memory_order_acquire))
        return;
    hd_store_t* st = p->st;
    if (sync_rc != HD_OK) {
        hd_store_mark_meta_dirty(st);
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
    if (cur_gen == p->start_gen && (p->sb_hdr.flags & HD_HDR_DIRTY) == 0u) {
        st->live_hdr.flags &= ~HD_HDR_DIRTY;
        st->dirty_bytes_est = 0u;
    } else {
        // Concurrent JS write arrived during off-thread sync_meta: immediately mark newly active slot DIRTY
        st->live_hdr.flags |= HD_HDR_DIRTY;
        if (st->meta_base) {
            hd_meta_hdr_t* dslot = hd_disk_slot(st, st->active_slot);
            dslot->flags |= HD_HDR_DIRTY;
            dslot->header_crc32c = hd_compute_hdr_crc(dslot);
        }
    }
}

int hd_store_verify(hd_store_t* st)
{
    if (!st)
        return HD_ERR_INVALID;
    if (!hd_rwlock_try_rlock(&st->store_lock))
        return HD_ERR_BUSY;

    int rc = HD_OK;
    const hd_meta_hdr_t* h = &st->live_hdr;
    if ((h->flags & HD_HDR_DIRTY) == 0u) {
        if (!hd_validate_superblock(hd_disk_slot_const(st, st->active_slot), st->kind, st->meta_committed)) {
            rc = HD_ERR_CORRUPT;
        } else {
            hd_slab_info_t** sblks = atomic_load_explicit(&st->slab_blks, memory_order_acquire);
            hd_part_entry_t** pblks = atomic_load_explicit(&st->part_blks, memory_order_acquire);
            uint32_t dcrc = 0u;
            for (uint32_t i = 0u; i < h->dir_ent_count; i++) {
                const hd_mblk_ent_t* e = hd_dir_entry_at_const(st, i);
                if (!e) {
                    rc = HD_ERR_CORRUPT;
                    break;
                }
                dcrc = hd_crc32c_update(dcrc, e, sizeof(*e));
                uint32_t kind = hd_mblk_kind(e->kind_seq);
                uint32_t seq = hd_mblk_seq(e->kind_seq);
                const uint8_t* ptr = NULL;
                if (kind == HD_MBLK_SLAB && seq < st->slab_blks_cnt)
                    ptr = (const uint8_t*)sblks[seq];
                else if (kind == HD_MBLK_PART && seq < st->part_blks_cnt)
                    ptr = (const uint8_t*)pblks[seq];
                else if (kind == HD_MBLK_IDX && seq < h->idx_blk_count && st->idx_base)
                    ptr = st->idx_base + (size_t)seq * st->meta_part_size;
                else {
                    rc = HD_ERR_CORRUPT;
                    break;
                }
                uint32_t clen = hd_meta_blk_crc_len(st->meta_part_size, e->used_len);
                if (e->used_len > st->meta_part_size || (clen ? hd_crc32c(ptr, clen) : 0u) != e->crc32c) {
                    rc = HD_ERR_CORRUPT;
                    break;
                }
            }
            if (rc == HD_OK && dcrc != h->dir_crc32c)
                rc = HD_ERR_CORRUPT;
        }
    }
    if (rc == HD_OK)
        rc = hd_verify_tables_integrity(st);
    if (rc == HD_OK)
        rc = hd_verify_part_crcs(st, 1);

    hd_rwlock_runlock(&st->store_lock);
    return rc;
}

void hd_store_evict_cold(hd_store_t* st)
{
    if (!st)
        return;
    if (!hd_rwlock_try_rlock(&st->store_lock))
        return;
    uint32_t sc = st->live_hdr.slab_count;
    pthread_mutex_lock(&st->cache_mu);
    for (uint32_t s = 0u; s < sc; s++) {
        hd_slab_rt_t* rt = hd_slab_rt(st, s);
        if (!rt->is_mapped || rt->is_heap || hd_slab_pin_sum(rt) > 0u)
            continue;
        if (st->is_disk) {
            hd_sys_bg_writeback(rt->fd, rt->base, 0u, rt->mapped_bytes);
            st->bg_hints++;
            hd_clear_slab_clock_locked(st, s);
        }
        hd_sys_evict_cold(rt->base, rt->mapped_bytes, st->is_disk, 1);
    }
    pthread_mutex_unlock(&st->cache_mu);
    hd_rwlock_runlock(&st->store_lock);
}

int hd_store_compact(hd_store_t* st)
{
    if (!st)
        return HD_ERR_INVALID;
    if (st->read_only)
        return HD_ERR_RDONLY;
    if (!hd_rwlock_try_wlock(&st->store_lock))
        return HD_ERR_BUSY;

    uint32_t sc = st->live_hdr.slab_count;
    uint32_t pc = st->live_hdr.part_count;
    uint32_t psize = st->part_size;
    size_t max_bytes = 0u;
    uint32_t need_close_cap = 0u;
    for (uint32_t s = 0u; s < sc; s++) {
        const hd_slab_info_t* si = hd_slab_info_const(st, s);
        if ((si->flags & HD_SLAB_LIVE) == 0u || si->live_slots == si->committed_slots)
            continue;
        size_t nb = (size_t)si->live_slots * psize;
        if (nb > max_bytes)
            max_bytes = nb;
        need_close_cap++;
    }
    if (need_close_cap == 0u) {
        hd_rwlock_wunlock(&st->store_lock);
        return HD_OK;
    }
    const int is_disk = st->is_disk ? 1 : 0;
    uint8_t* tmp = is_disk ? NULL : (uint8_t*)malloc(max_bytes ? max_bytes : 1u);
    int* close_fds = (int*)malloc((size_t)need_close_cap * sizeof(int));
    if ((!is_disk && !tmp) || !close_fds) {
        free(tmp);
        free(close_fds);
        hd_rwlock_wunlock(&st->store_lock);
        return HD_ERR_OOM;
    }
    uint32_t n_close = 0u;
    int rc = HD_OK;

    pthread_mutex_lock(&st->cache_mu);
    for (uint32_t s = 0u; s < sc; s++) {
        hd_slab_info_t* si = hd_slab_info(st, s);
        if ((si->flags & HD_SLAB_LIVE) == 0u || si->live_slots == si->committed_slots)
            continue;
        rc = hd_slab_ensure_mapped_locked(st, s, 0);
        if (rc != HD_OK)
            break;
        hd_slab_rt_t* rt = hd_slab_rt(st, s);
        if (hd_slab_pin_sum(rt) > 0u) {
            rc = HD_ERR_BUSY;
            break;
        }
        size_t new_bytes = (size_t)si->live_slots * psize;

        if (is_disk) {
            char spath[PATH_MAX], tpath[PATH_MAX];
            rc = hd_slab_path(st->dir_path, s, spath);
            int n = snprintf(tpath, PATH_MAX, "%s/s%08x.compact", st->dir_path, s);
            if (rc != HD_OK || n <= 0 || (size_t)n >= PATH_MAX) {
                rc = HD_ERR_INVALID;
                break;
            }
            int tfd = open(tpath, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
            if (tfd < 0) {
                rc = HD_ERR_IO;
                break;
            }
            if (new_bytes > 0u) {
                rc = hd_sys_prealloc_extend(tfd, 0u, new_bytes);
                if (rc == HD_OK) {
                    void* dst_mb = mmap(NULL, new_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, tfd, 0);
                    if (dst_mb == MAP_FAILED) {
                        rc = HD_ERR_IO;
                    } else {
                        uint8_t* dst = (uint8_t*)dst_mb;
                        uint32_t dst_slot = 0u;
                        for (uint32_t p = 0u; p < pc; p++) {
                            const hd_part_entry_t* e = hd_part_info_const(st, p);
                            if ((e->flags & HD_PART_FREE) != 0u || HD_UNPACK_SLAB_ID(e->slab_slot) != s)
                                continue;
                            if (dst_slot >= si->live_slots) {
                                rc = HD_ERR_CORRUPT;
                                break;
                            }
                            uint32_t src_slot = HD_UNPACK_SLOT_IDX(e->slab_slot);
                            size_t clen = hd_part_crc_len(st, e);
                            memcpy(dst + (size_t)dst_slot * psize, rt->base + (size_t)src_slot * psize, clen);
                            dst_slot++;
                        }
                        if (rc == HD_OK && dst_slot != si->live_slots)
                            rc = HD_ERR_CORRUPT;
                        hd_sys_evict_cold(dst_mb, new_bytes, 1, 0);
                        (void)munmap(dst_mb, new_bytes);
                    }
                }
            }
            if (close(tfd) != 0 && rc == HD_OK)
                rc = HD_ERR_IO;
            if (rc != HD_OK) {
                (void)unlink(tpath);
                break;
            }
            // Stamp & persist DIRTY tombstone on active superblock BEFORE rename() so crash fails closed
            hd_mark_dirty_hdr_only(st);
            rc = hd_sys_persist_range(
                st->meta_fd, st->meta_base, (size_t)st->active_slot * HD_PAGE_SIZE, HD_PAGE_SIZE);
            if (rc == HD_OK)
                rc = hd_sys_barrier(st->meta_fd, 0);
            if (rc != HD_OK) {
                (void)unlink(tpath);
                break;
            }
            atomic_store_explicit(&rt->base_atomic, NULL, memory_order_relaxed);
            atomic_thread_fence(memory_order_seq_cst);
            if (hd_slab_pin_sum(rt) > 0u) {
                atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
                (void)unlink(tpath);
                rc = HD_ERR_BUSY;
                break;
            }
            if (rename(tpath, spath) != 0) {
                atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
                (void)unlink(tpath);
                rc = HD_ERR_IO;
                break;
            }
            hd_clear_slab_clock_locked(st, s);
            hd_sys_unmap(rt->base, rt->reserved_bytes);
            if (rt->fd >= 0 && n_close < need_close_cap)
                close_fds[n_close++] = rt->fd;
            hd_mapped_sub(st, rt->mapped_bytes);
            st->mapped_slab_count--;
            rt->base = NULL;
            rt->fd = -1;
            rt->is_mapped = 0u;
            rt->mapped_bytes = 0u;
            atomic_store_explicit(&rt->ro_map, 0u, memory_order_relaxed);
        } else {
            uint32_t dst_slot = 0u;
            for (uint32_t p = 0u; p < pc; p++) {
                const hd_part_entry_t* e = hd_part_info_const(st, p);
                if ((e->flags & HD_PART_FREE) != 0u || HD_UNPACK_SLAB_ID(e->slab_slot) != s)
                    continue;
                if (dst_slot >= si->live_slots) {
                    rc = HD_ERR_CORRUPT;
                    break;
                }
                uint32_t src_slot = HD_UNPACK_SLOT_IDX(e->slab_slot);
                memcpy(tmp + (size_t)dst_slot * psize, rt->base + (size_t)src_slot * psize, psize);
                dst_slot++;
            }
            if (rc == HD_OK && dst_slot != si->live_slots)
                rc = HD_ERR_CORRUPT;
            if (rc != HD_OK)
                break;
            atomic_store_explicit(&rt->base_atomic, NULL, memory_order_relaxed);
            atomic_thread_fence(memory_order_seq_cst);
            if (hd_slab_pin_sum(rt) > 0u) {
                atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
                rc = HD_ERR_BUSY;
                break;
            }
            if (new_bytes > 0u)
                memcpy(rt->base, tmp, new_bytes);
            if (rt->mapped_bytes > new_bytes) {
                size_t tail = rt->mapped_bytes - new_bytes;
                if (rt->is_heap)
                    memset(rt->base + new_bytes, 0, tail);
                else
                    hd_sys_zero_anon(rt->base + new_bytes, tail);
                hd_mapped_sub(st, tail);
                rt->mapped_bytes = new_bytes;
            }
            atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
        }

        // Rebuild slot->part_id map and dirty_slots for the compacted slab
        memset(rt->dirty_slots, 0, sizeof(rt->dirty_slots));
        if (rt->slot_part_id) {
            for (uint32_t k = 0u; k < rt->slot_part_cap; k++)
                rt->slot_part_id[k] = HD_INVALID_ID;
        }
        uint32_t wslot = 0u;
        for (uint32_t p = 0u; p < pc; p++) {
            hd_part_entry_t* e = hd_part_info(st, p);
            if ((e->flags & HD_PART_FREE) != 0u) {
                if (e->slab_slot != HD_INVALID_ID && HD_UNPACK_SLAB_ID(e->slab_slot) == s) {
                    e->slab_slot = HD_INVALID_ID;
                    hd_mark_part_blk_dirty(st, p);
                }
                continue;
            }
            if (HD_UNPACK_SLAB_ID(e->slab_slot) != s)
                continue;
            uint32_t ns = wslot++;
            e->slab_slot = HD_PACK_SLAB_SLOT(s, ns);
            e->flags |= HD_PART_DIRTY;
            e->dirty_gen = atomic_fetch_add_explicit(&st->write_gen, 1u, memory_order_relaxed) + 1u;
            hd_slab_mark_slot_dirty(st, s, ns, p);
            hd_mark_part_blk_dirty(st, p);
        }
        si->committed_bytes = (uint32_t)new_bytes;
        si->committed_slots = wslot;
        si->live_slots = wslot;
        si->flags |= HD_SLAB_DIRTY;
        hd_mark_slab_blk_dirty(st, s);
        hd_mark_dirty_hdr_only(st);
    }
    pthread_mutex_unlock(&st->cache_mu);
    hd_rwlock_wunlock(&st->store_lock);
    for (uint32_t i = 0u; i < n_close; i++)
        close(close_fds[i]);
    free(close_fds);
    free(tmp);
    return rc;
}

void hd_store_stats(hd_store_t* st, hd_stats_t* out)
{
    if (!st || !out)
        return;
    memset(out, 0, sizeof(*out));
    const hd_meta_hdr_t* h = &st->live_hdr;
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
        uint32_t fl = hd_part_info_const(st, p)->flags;
        if ((fl & HD_PART_FREE) == 0u) {
            live++;
            if ((fl & HD_PART_DIRTY) != 0u)
                dirty++;
        }
    }
    out->live_parts = live;
    out->dirty_parts = dirty;

    uint64_t disk = st->is_disk ? (st->meta_committed + st->idx_committed) : 0u;
    uint64_t res = hd_sys_resident_bytes(st->meta_fd, st->meta_base, st->meta_committed, st->is_disk);
    if (st->idx_base && st->idx_committed > 0u)
        res += hd_sys_resident_bytes(st->idx_fd, st->idx_base, st->idx_committed, st->is_disk);

    uint8_t any_mmap = st->is_disk ? 1u : 0u;
    pthread_mutex_lock(&st->cache_mu);
    out->mapped_slabs = st->mapped_slab_count;
    out->mapped_bytes = st->mapped_bytes_total + st->meta_committed + st->idx_committed;
    for (uint32_t s = 0u; s < sc; s++) {
        const hd_slab_info_t* si = hd_slab_info_const(st, s);
        if ((si->flags & HD_SLAB_LIVE) != 0u && st->is_disk)
            disk += si->committed_bytes;
        const hd_slab_rt_t* rt = hd_slab_rt(st, s);
        if (rt->is_mapped && rt->base) {
            if (rt->is_heap) {
                res += rt->mapped_bytes;
            } else {
                any_mmap = 1u;
                res += hd_sys_resident_bytes(rt->fd, rt->base, rt->mapped_bytes, st->is_disk);
            }
        }
    }
    pthread_mutex_unlock(&st->cache_mu);

    out->resident_bytes = res;
    out->disk_bytes = disk;
    out->using_mmap = any_mmap;
}

int hd_store_promote_if_heap(hd_store_t* st)
{
    if (!st || st->is_disk || atomic_load_explicit(&st->closed, memory_order_acquire))
        return HD_OK;
    pthread_mutex_lock(&st->cache_mu);
    if (st->live_hdr.slab_count > 0u && st->slabs_c0 && st->slabs_c0[0].is_mapped && st->slabs_c0[0].is_heap) {
        hd_slab_rt_t* rt = &st->slabs_c0[0];
        atomic_store_explicit(&rt->base_atomic, NULL, memory_order_relaxed);
        atomic_thread_fence(memory_order_seq_cst);
        if (hd_slab_pin_sum(rt) > 0u) {
            atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
            pthread_mutex_unlock(&st->cache_mu);
            return HD_ERR_BUSY;
        }
        size_t bytes = rt->mapped_bytes;
        uint8_t* ab = (uint8_t*)hd_sys_map_anon_reserve(bytes, HD_SLAB_BYTES);
        if (!ab) {
            atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
            pthread_mutex_unlock(&st->cache_mu);
            return HD_ERR_OOM;
        }
        memcpy(ab, rt->base, bytes);
        free(rt->base);
        rt->base = ab;
        rt->reserved_bytes = HD_SLAB_BYTES;
        rt->is_heap = 0u;
        atomic_store_explicit(&rt->base_atomic, ab, memory_order_release);
    }
    pthread_mutex_unlock(&st->cache_mu);
    return HD_OK;
}

