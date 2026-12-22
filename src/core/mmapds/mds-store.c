#include "mds-store.h"
#include "mds-sys.h"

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

#if UINTPTR_MAX == UINT64_MAX
#define MDS_META_RESERVE_BYTES (256u * 1024u * 1024u)
#else
#define MDS_META_RESERVE_BYTES (64u * 1024u * 1024u)
#endif
#define MDS_INIT_SLAB_CAP 16u
#define MDS_INIT_PART_CAP 64u
#define MDS_BG_DIRTY_WATERMARK (32u * 1024u * 1024u)
#define MDS_PIN_SHARDS 8u

struct mds_budget {
    _Alignas(64) _Atomic uint64_t mapped_bytes;
    uint64_t limit_bytes;
    pthread_mutex_t mu;
    mds_store_t** stores;
    uint32_t count;
    uint32_t cap;
};

#if defined(__APPLE__) && defined(__aarch64__)
#define MDS_PIN_PAD 124u
#else
#define MDS_PIN_PAD 60u
#endif

typedef struct {
    _Alignas(64) _Atomic uint32_t count;
    uint8_t pad[MDS_PIN_PAD];
} mds_pin_shard_t;

_Static_assert(sizeof(mds_pin_shard_t) == 64u || sizeof(mds_pin_shard_t) == 128u, "mds_pin_shard_t cache-line size");

typedef struct {
    _Atomic(uint8_t*) base_atomic;
    uint8_t* base;
    size_t reserved_bytes;
    size_t mapped_bytes;
    uint64_t lru_tick;
    _Atomic uint32_t ro_map;
    int fd;
    uint8_t is_heap;
    uint8_t is_mapped;
    uint8_t read_only_map;
    uint8_t unlinked;
    _Alignas(64) mds_pin_shard_t pins[MDS_PIN_SHARDS];
} mds_slab_rt_t;

_Static_assert(sizeof(mds_slab_rt_t) % 64u == 0u, "mds_slab_rt_t must be 64B aligned");

static void* mds_alloc_aligned64(size_t sz)
{
    size_t asz = (sz + 63u) & ~(size_t)63u;
    if (asz == 0u)
        asz = 64u;
    void* p = NULL;
    if (posix_memalign(&p, 64u, asz) != 0)
        return NULL;
    memset(p, 0, asz);
    return p;
}

static inline uint32_t mds_pin_shard_idx(void)
{
    uint64_t tid;
#if defined(__APPLE__) && defined(__aarch64__)
    __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(tid));
    // >> 12 drops XNU tpidrro_el0 CPU-id low bits (matches _os_tsd_get_direct ~0xfff)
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

static inline uint32_t mds_slab_pin_sum(const mds_slab_rt_t* rt)
{
    uint32_t sum = 0u;
    for (uint32_t i = 0; i < MDS_PIN_SHARDS; i++)
        sum += atomic_load_explicit(&rt->pins[i].count, memory_order_acquire);
    return sum;
}

static inline void mds_slab_rt_init_atomics(mds_slab_rt_t* rt)
{
    atomic_init(&rt->base_atomic, NULL);
    atomic_init(&rt->ro_map, 0u);
    for (uint32_t i = 0; i < MDS_PIN_SHARDS; i++)
        atomic_init(&rt->pins[i].count, 0u);
}

typedef struct {
    uint64_t epoch;
    uint64_t lo;
    uint64_t hi;
} mds_val_ret_t;

struct mds_store {
    uint8_t* meta_base;
    uint32_t part_size;
    uint8_t part_shift;
    uint8_t is_disk;
    uint8_t read_only;
    uint8_t closed;
    mds_slab_rt_t* slabs;
    mds_rwlock_t* part_locks;
    uint32_t slabs_rt_cap;
    uint32_t part_locks_cap;
    uint32_t slots_per_slab;
    uint32_t mapped_slab_count;
    mds_kind_t kind;
    int meta_fd;
    uint8_t meta_is_heap;
    uint8_t preload;
    uint8_t sequential_hint;
    uint8_t pad0;
    mds_rwlock_t store_lock;
    char* dir_path;
    mds_budget_t* budget;
    size_t meta_reserved;
    size_t meta_committed;
    uint64_t max_resident_bytes;
    uint64_t lru_clock;
    uint64_t mapped_bytes_total;
    uint64_t dirty_bytes_est;
    uint64_t bg_hints;
    uint64_t persist_count;
    pthread_mutex_t cache_mu;
    _Alignas(64) _Atomic uint64_t write_gen;
    _Atomic uint32_t val_npins_a;
    _Atomic uint32_t val_nret_a;
    uint64_t val_epoch;
    uint64_t* val_pins;
    uint32_t val_npins;
    uint32_t val_cap_pins;
    mds_val_ret_t* val_ret;
    uint32_t val_nret;
    uint32_t val_cap_ret;
    mds_val_reclaim_fn val_reclaim_fn;
};

_Static_assert(offsetof(struct mds_store, meta_base) == offsetof(mds_store_prefix_t, meta_base), "prefix meta_base");
_Static_assert(offsetof(struct mds_store, part_size) == offsetof(mds_store_prefix_t, part_size), "prefix part_size");
_Static_assert(offsetof(struct mds_store, part_shift) == offsetof(mds_store_prefix_t, part_shift), "prefix part_shift");
_Static_assert(offsetof(struct mds_store, is_disk) == offsetof(mds_store_prefix_t, is_disk), "prefix is_disk");
_Static_assert(offsetof(struct mds_store, read_only) == offsetof(mds_store_prefix_t, read_only), "prefix read_only");
_Static_assert(offsetof(struct mds_store, closed) == offsetof(mds_store_prefix_t, closed), "prefix closed");

static inline void mds_mapped_add(mds_store_t* st, size_t delta)
{
    st->mapped_bytes_total += delta;
    if (st->budget)
        atomic_fetch_add_explicit(&st->budget->mapped_bytes, (uint64_t)delta, memory_order_relaxed);
}

static inline void mds_mapped_sub(mds_store_t* st, size_t delta)
{
    if (st->mapped_bytes_total >= delta)
        st->mapped_bytes_total -= delta;
    else
        st->mapped_bytes_total = 0u;
    if (st->budget) {
        uint64_t cur = atomic_load_explicit(&st->budget->mapped_bytes, memory_order_relaxed);
        while (cur > 0u) {
            uint64_t next = (cur >= (uint64_t)delta) ? (cur - (uint64_t)delta) : 0u;
            if (atomic_compare_exchange_weak_explicit(
                    &st->budget->mapped_bytes, &cur, next, memory_order_relaxed, memory_order_relaxed))
                break;
        }
    }
}

static int mds_evict_one_lru_trylock(mds_store_t* st);

static void mds_budget_evict_others(mds_budget_t* b, mds_store_t* skip)
{
    if (!b || !b->limit_bytes)
        return;
    if (atomic_load_explicit(&b->mapped_bytes, memory_order_relaxed) <= b->limit_bytes)
        return;
    if (pthread_mutex_trylock(&b->mu) != 0)
        return;
    uint32_t max_rounds = b->count * 2u + 4u;
    for (uint32_t r = 0u; r < max_rounds; r++) {
        if (atomic_load_explicit(&b->mapped_bytes, memory_order_relaxed) <= b->limit_bytes)
            break;
        int evicted = 0;
        for (uint32_t i = 0u; i < b->count; i++) {
            mds_store_t* other = b->stores[i];
            if (!other || other == skip || !other->is_disk)
                continue;
            if (mds_evict_one_lru_trylock(other)) {
                evicted = 1;
                if (atomic_load_explicit(&b->mapped_bytes, memory_order_relaxed) <= b->limit_bytes)
                    break;
            }
        }
        if (!evicted)
            break;
    }
    pthread_mutex_unlock(&b->mu);
}

static size_t mds_align4k(size_t n)
{
    return (n + (MDS_PAGE_SIZE - 1u)) & ~(size_t)(MDS_PAGE_SIZE - 1u);
}

static int mds_build_path(const char* dir, const char* name, char out[PATH_MAX])
{
    int n = snprintf(out, PATH_MAX, "%s/%s", dir, name);
    return (n > 0 && (size_t)n < PATH_MAX) ? MDS_OK : MDS_ERR_INVALID;
}

static int mds_slab_path(const char* dir, uint32_t slab_id, char out[PATH_MAX])
{
    int n = snprintf(out, PATH_MAX, "%s/s%08x.part", dir, slab_id);
    return (n > 0 && (size_t)n < PATH_MAX) ? MDS_OK : MDS_ERR_INVALID;
}

static mds_slab_info_t* mds_slab_table(mds_store_t* st)
{
    mds_meta_hdr_t* h = (mds_meta_hdr_t*)(void*)st->meta_base;
    return (mds_slab_info_t*)(void*)(st->meta_base + h->slab_table_off);
}

static const mds_slab_info_t* mds_slab_table_const(const mds_store_t* st)
{
    const mds_meta_hdr_t* h = (const mds_meta_hdr_t*)(const void*)st->meta_base;
    return (const mds_slab_info_t*)(const void*)(st->meta_base + h->slab_table_off);
}

static mds_part_entry_t* mds_part_table(mds_store_t* st)
{
    mds_meta_hdr_t* h = (mds_meta_hdr_t*)(void*)st->meta_base;
    return (mds_part_entry_t*)(void*)(st->meta_base + h->part_table_off);
}

static const mds_part_entry_t* mds_part_table_const(const mds_store_t* st)
{
    const mds_meta_hdr_t* h = (const mds_meta_hdr_t*)(const void*)st->meta_base;
    return (const mds_part_entry_t*)(const void*)(st->meta_base + h->part_table_off);
}

static uint32_t mds_compute_hdr_crc(const mds_meta_hdr_t* h)
{
    mds_meta_hdr_t tmp;
    memcpy(&tmp, h, sizeof(tmp));
    tmp.header_crc32c = 0u;
    return mds_crc32c(&tmp, sizeof(tmp));
}

static void mds_update_meta_crcs(mds_store_t* st)
{
    mds_meta_hdr_t* h = (mds_meta_hdr_t*)(void*)st->meta_base;
    h->slab_table_crc32c = mds_crc32c(
        st->meta_base + h->slab_table_off, (size_t)h->slab_count * sizeof(mds_slab_info_t));
    h->part_table_crc32c = mds_crc32c(
        st->meta_base + h->part_table_off, (size_t)h->part_count * sizeof(mds_part_entry_t));
    h->routing_crc32c = mds_crc32c(st->meta_base + h->routing_off, (size_t)h->routing_bytes);
    h->header_crc32c = mds_compute_hdr_crc(h);
}

static int mds_verify_meta_crcs(const mds_store_t* st)
{
    const mds_meta_hdr_t* h = (const mds_meta_hdr_t*)(const void*)st->meta_base;
    if (memcmp(h->magic, MDS_MAGIC, 8) != 0)
        return MDS_ERR_CORRUPT;
    if (h->format_version != MDS_FORMAT_VERSION || h->endian_tag != MDS_ENDIAN_TAG)
        return MDS_ERR_CORRUPT;
    if (h->internal_page_size != MDS_PAGE_SIZE || h->slab_bytes != MDS_SLAB_BYTES)
        return MDS_ERR_CORRUPT;
    if (!mds_is_pow2_u32(h->partition_size) || h->partition_size < MDS_MIN_PART_SIZE
        || h->partition_size > MDS_MAX_PART_SIZE)
        return MDS_ERR_CORRUPT;
    if (st->kind != MDS_KIND_NONE && h->ds_kind != (uint32_t)st->kind)
        return MDS_ERR_CORRUPT;
    if (h->slab_count > h->slab_cap || h->part_count > h->part_cap)
        return MDS_ERR_CORRUPT;
    if (h->free_part_head != MDS_INVALID_ID && h->free_part_head >= h->part_count)
        return MDS_ERR_CORRUPT;
    uint64_t slab_bytes = (uint64_t)h->slab_cap * sizeof(mds_slab_info_t);
    uint64_t part_bytes = (uint64_t)h->part_cap * sizeof(mds_part_entry_t);
    if (h->slab_table_off < MDS_PAGE_SIZE || h->slab_table_off > st->meta_committed
        || slab_bytes > st->meta_committed - h->slab_table_off)
        return MDS_ERR_CORRUPT;
    if (h->part_table_off < h->slab_table_off + slab_bytes || h->part_table_off > st->meta_committed
        || part_bytes > st->meta_committed - h->part_table_off)
        return MDS_ERR_CORRUPT;
    if (h->routing_off < h->part_table_off + part_bytes || h->routing_off > st->meta_committed
        || h->routing_bytes > st->meta_committed - h->routing_off)
        return MDS_ERR_CORRUPT;
    if (mds_compute_hdr_crc(h) != h->header_crc32c)
        return MDS_ERR_CORRUPT;
    uint32_t sc = mds_crc32c(
        st->meta_base + h->slab_table_off, (size_t)h->slab_count * sizeof(mds_slab_info_t));
    if (sc != h->slab_table_crc32c)
        return MDS_ERR_CORRUPT;
    uint32_t pc = mds_crc32c(
        st->meta_base + h->part_table_off, (size_t)h->part_count * sizeof(mds_part_entry_t));
    if (pc != h->part_table_crc32c)
        return MDS_ERR_CORRUPT;
    uint32_t rc = mds_crc32c(st->meta_base + h->routing_off, (size_t)h->routing_bytes);
    if (rc != h->routing_crc32c)
        return MDS_ERR_CORRUPT;
    uint32_t slots_per_slab = MDS_SLAB_BYTES / h->partition_size;
    const mds_slab_info_t* si = mds_slab_table_const(st);
    for (uint32_t s = 0; s < h->slab_count; s++) {
        if (si[s].committed_bytes > MDS_SLAB_BYTES || si[s].committed_slots > slots_per_slab
            || si[s].live_slots > si[s].committed_slots
            || (uint64_t)si[s].committed_slots * h->partition_size > si[s].committed_bytes)
            return MDS_ERR_CORRUPT;
    }
    const mds_part_entry_t* pe = mds_part_table_const(st);
    for (uint32_t p = 0; p < h->part_count; p++) {
        if ((pe[p].flags & MDS_PART_FREE) != 0)
            continue;
        uint32_t sid = MDS_UNPACK_SLAB_ID(pe[p].slab_slot);
        uint32_t slot = MDS_UNPACK_SLOT_IDX(pe[p].slab_slot);
        if (sid >= h->slab_count || (si[sid].flags & MDS_SLAB_LIVE) == 0 || slot >= si[sid].committed_slots
            || (uint64_t)(slot + 1u) * h->partition_size > si[sid].committed_bytes)
            return MDS_ERR_CORRUPT;
    }
    // Validate free_part_head list (bounded against cycles, OOB, or pointing at live partitions)
    uint32_t fcur = h->free_part_head;
    for (uint32_t steps = 0u; fcur != MDS_INVALID_ID; steps++) {
        if (steps >= h->part_count || fcur >= h->part_count || (pe[fcur].flags & MDS_PART_FREE) == 0)
            return MDS_ERR_CORRUPT;
        fcur = pe[fcur].item_count;
    }
    return MDS_OK;
}

static int mds_ensure_rt_arrays(mds_store_t* st, uint32_t need_slabs, uint32_t need_parts)
{
    if (need_slabs > st->slabs_rt_cap) {
        uint32_t cap = st->slabs_rt_cap ? st->slabs_rt_cap : MDS_INIT_SLAB_CAP;
        while (cap < need_slabs) {
            if (cap > (UINT32_MAX >> 1))
                return MDS_ERR_OOM;
            cap <<= 1;
        }
        mds_slab_rt_t* ns = (mds_slab_rt_t*)mds_alloc_aligned64((size_t)cap * sizeof(mds_slab_rt_t));
        if (!ns)
            return MDS_ERR_OOM;
        if (st->slabs && st->slabs_rt_cap > 0u)
            memcpy(ns, st->slabs, (size_t)st->slabs_rt_cap * sizeof(mds_slab_rt_t));
        free(st->slabs);
        for (uint32_t i = st->slabs_rt_cap; i < cap; i++) {
            ns[i].fd = -1;
            mds_slab_rt_init_atomics(&ns[i]);
        }
        st->slabs = ns;
        st->slabs_rt_cap = cap;
    }
    if (need_parts > st->part_locks_cap) {
        uint32_t cap = st->part_locks_cap ? st->part_locks_cap : MDS_INIT_PART_CAP;
        while (cap < need_parts) {
            if (cap > (UINT32_MAX >> 1))
                return MDS_ERR_OOM;
            cap <<= 1;
        }
        mds_rwlock_t* nl = (mds_rwlock_t*)realloc(st->part_locks, (size_t)cap * sizeof(mds_rwlock_t));
        if (!nl)
            return MDS_ERR_OOM;
        for (uint32_t i = st->part_locks_cap; i < cap; i++)
            mds_rwlock_init(&nl[i]);
        st->part_locks = nl;
        st->part_locks_cap = cap;
    }
    return MDS_OK;
}

static size_t mds_meta_align(size_t n)
{
    size_t pg = mds_sys_pagesize();
    if (pg < MDS_PAGE_SIZE)
        pg = MDS_PAGE_SIZE;
    return (n + pg - 1u) & ~(pg - 1u);
}

static int mds_meta_relayout(mds_store_t* st, uint32_t new_slab_cap, uint32_t new_part_cap, size_t new_routing_bytes)
{
    if (st->read_only)
        return MDS_ERR_RDONLY;
    if (new_routing_bytes > st->meta_reserved)
        return MDS_ERR_FULL;
    mds_meta_hdr_t* h = (mds_meta_hdr_t*)(void*)st->meta_base;
    size_t slab_bytes = mds_align4k((size_t)new_slab_cap * sizeof(mds_slab_info_t));
    size_t part_bytes = mds_align4k((size_t)new_part_cap * sizeof(mds_part_entry_t));
    size_t rout_bytes = new_routing_bytes ? mds_align4k(new_routing_bytes) : MDS_PAGE_SIZE;
    size_t slab_off = MDS_PAGE_SIZE;
    size_t part_off = slab_off + slab_bytes;
    size_t rout_off = part_off + part_bytes;
    size_t total = mds_meta_align(rout_off + rout_bytes);
    if (total > st->meta_reserved)
        return MDS_ERR_FULL;

    size_t old_part_off = (size_t)h->part_table_off;
    size_t old_rout_off = (size_t)h->routing_off;
    size_t old_rout_bytes = (size_t)h->routing_bytes;
    uint32_t old_part_count = h->part_count;
    uint32_t old_slab_count = h->slab_count;

    if (total > st->meta_committed) {
        if (st->is_disk) {
            int rc = mds_sys_prealloc_extend(st->meta_fd, st->meta_committed, total);
            if (rc != MDS_OK)
                return rc;
            rc = mds_sys_map_file_grow(st->meta_base, st->meta_fd, st->meta_committed, total, st->meta_reserved, 0);
            if (rc != MDS_OK)
                return rc;
        } else if (st->meta_is_heap) {
            if (total <= MDS_HEAP_PROMOTE_BYTES) {
                uint8_t* nb = (uint8_t*)realloc(st->meta_base, total);
                if (!nb)
                    return MDS_ERR_OOM;
                memset(nb + st->meta_committed, 0, total - st->meta_committed);
                st->meta_base = nb;
            } else {
                uint8_t* mb = (uint8_t*)mds_sys_map_anon_reserve(total, st->meta_reserved);
                if (!mb)
                    return MDS_ERR_OOM;
                memcpy(mb, st->meta_base, st->meta_committed);
                free(st->meta_base);
                st->meta_base = mb;
                st->meta_is_heap = 0;
            }
        } else {
            int rc = mds_sys_map_anon_grow(st->meta_base, st->meta_committed, total, st->meta_reserved);
            if (rc != MDS_OK)
                return rc;
        }
        st->meta_committed = total;
        h = (mds_meta_hdr_t*)(void*)st->meta_base;
    }

    size_t copy_rout = old_rout_bytes < new_routing_bytes ? old_rout_bytes : new_routing_bytes;
    if (rout_off != old_rout_off && copy_rout > 0)
        memmove(st->meta_base + rout_off, st->meta_base + old_rout_off, copy_rout);
    if (new_routing_bytes > copy_rout)
        memset(st->meta_base + rout_off + copy_rout, 0, new_routing_bytes - copy_rout);

    size_t copy_part = (size_t)old_part_count * sizeof(mds_part_entry_t);
    if (part_off != old_part_off && copy_part > 0)
        memmove(st->meta_base + part_off, st->meta_base + old_part_off, copy_part);
    if ((size_t)new_part_cap * sizeof(mds_part_entry_t) > copy_part)
        memset(st->meta_base + part_off + copy_part, 0, (size_t)new_part_cap * sizeof(mds_part_entry_t) - copy_part);

    size_t used_slab = (size_t)old_slab_count * sizeof(mds_slab_info_t);
    if ((size_t)new_slab_cap * sizeof(mds_slab_info_t) > used_slab)
        memset(st->meta_base + slab_off + used_slab, 0, (size_t)new_slab_cap * sizeof(mds_slab_info_t) - used_slab);

    h->slab_cap = new_slab_cap;
    h->part_cap = new_part_cap;
    h->slab_table_off = slab_off;
    h->part_table_off = part_off;
    h->routing_off = rout_off;
    h->routing_bytes = new_routing_bytes;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

void mds_store_mark_meta_dirty(mds_store_t* st)
{
    if (!st || st->read_only || !st->meta_base)
        return;
    atomic_fetch_add_explicit(&st->write_gen, 1u, memory_order_release);
    mds_meta_hdr_t* h = (mds_meta_hdr_t*)(void*)st->meta_base;
    if ((h->flags & MDS_HDR_DIRTY) == 0)
        h->flags |= MDS_HDR_DIRTY;
}

// Caller holds st->cache_mu
static void mds_evict_lru_slabs_locked(mds_store_t* st, uint32_t keep_slab)
{
    if (!st->is_disk)
        return;
    mds_meta_hdr_t* h = (mds_meta_hdr_t*)(void*)st->meta_base;
    mds_slab_info_t* si = mds_slab_table(st);
    uint32_t busy_skips = 0u;
    for (;;) {
        int over_local = (st->mapped_slab_count >= MDS_MAX_OPEN_SLABS || st->mapped_bytes_total > st->max_resident_bytes);
        int over_budget = (st->budget != NULL
            && atomic_load_explicit(&st->budget->mapped_bytes, memory_order_relaxed) > st->budget->limit_bytes);
        if (!over_local && !over_budget)
            break;
        uint32_t victim = MDS_INVALID_ID;
        uint64_t best_tick = UINT64_MAX;
        uint32_t sc = h->slab_count;
        for (uint32_t i = 0; i < sc; i++) {
            if (i == keep_slab)
                continue;
            mds_slab_rt_t* rt = &st->slabs[i];
            if (!rt->is_mapped || mds_slab_pin_sum(rt) > 0u)
                continue;
            if (rt->lru_tick < best_tick) {
                best_tick = rt->lru_tick;
                victim = i;
            }
        }
        if (victim == MDS_INVALID_ID)
            break;
        mds_slab_rt_t* vrt = &st->slabs[victim];
        // Dekker handshake: publish NULL base before checking pins so concurrent fast-path readers bail out
        atomic_store_explicit(&vrt->base_atomic, NULL, memory_order_relaxed);
        atomic_thread_fence(memory_order_seq_cst);
        if (mds_slab_pin_sum(vrt) > 0u) {
            atomic_store_explicit(&vrt->base_atomic, vrt->base, memory_order_release);
            vrt->lru_tick = ++st->lru_clock;
            if (++busy_skips >= sc)
                break;
            continue;
        }
        if ((si[victim].flags & MDS_SLAB_DIRTY) != 0) {
            mds_sys_bg_writeback(vrt->fd, vrt->base, 0, vrt->mapped_bytes);
            st->bg_hints++;
        }
        mds_sys_evict_cold(vrt->base, vrt->mapped_bytes, 1, 0);
        mds_sys_unmap(vrt->base, vrt->reserved_bytes);
        if (vrt->fd >= 0)
            close(vrt->fd);
        mds_mapped_sub(st, vrt->mapped_bytes);
        st->mapped_slab_count--;
        vrt->base = NULL;
        vrt->fd = -1;
        vrt->reserved_bytes = 0;
        vrt->mapped_bytes = 0;
        vrt->is_mapped = 0;
        atomic_store_explicit(&vrt->ro_map, 0u, memory_order_relaxed);
    }
    if (st->budget)
        mds_budget_evict_others(st->budget, st);
}

static int mds_evict_one_lru_trylock(mds_store_t* st)
{
    if (!st->is_disk || st->closed)
        return 0;
    if (pthread_mutex_trylock(&st->cache_mu) != 0)
        return 0;
    mds_meta_hdr_t* h = (mds_meta_hdr_t*)(void*)st->meta_base;
    mds_slab_info_t* si = mds_slab_table(st);
    uint32_t victim = MDS_INVALID_ID;
    uint64_t best_tick = UINT64_MAX;
    uint32_t sc = h->slab_count;
    for (uint32_t i = 0; i < sc; i++) {
        mds_slab_rt_t* rt = &st->slabs[i];
        if (!rt->is_mapped || mds_slab_pin_sum(rt) > 0u)
            continue;
        if (rt->lru_tick < best_tick) {
            best_tick = rt->lru_tick;
            victim = i;
        }
    }
    int did = 0;
    if (victim != MDS_INVALID_ID) {
        mds_slab_rt_t* vrt = &st->slabs[victim];
        atomic_store_explicit(&vrt->base_atomic, NULL, memory_order_relaxed);
        atomic_thread_fence(memory_order_seq_cst);
        if (mds_slab_pin_sum(vrt) > 0u) {
            atomic_store_explicit(&vrt->base_atomic, vrt->base, memory_order_release);
            vrt->lru_tick = ++st->lru_clock;
        } else {
            if ((si[victim].flags & MDS_SLAB_DIRTY) != 0) {
                mds_sys_bg_writeback(vrt->fd, vrt->base, 0, vrt->mapped_bytes);
                st->bg_hints++;
            }
            mds_sys_evict_cold(vrt->base, vrt->mapped_bytes, 1, 0);
            mds_sys_unmap(vrt->base, vrt->reserved_bytes);
            if (vrt->fd >= 0)
                close(vrt->fd);
            mds_mapped_sub(st, vrt->mapped_bytes);
            st->mapped_slab_count--;
            vrt->base = NULL;
            vrt->fd = -1;
            vrt->reserved_bytes = 0;
            vrt->mapped_bytes = 0;
            vrt->is_mapped = 0;
            atomic_store_explicit(&vrt->ro_map, 0u, memory_order_relaxed);
            did = 1;
        }
    }
    pthread_mutex_unlock(&st->cache_mu);
    return did;
}

// Caller holds st->cache_mu
static int mds_slab_ensure_mapped_locked(mds_store_t* st, uint32_t slab_id, int need_rw)
{
    mds_meta_hdr_t* h = (mds_meta_hdr_t*)(void*)st->meta_base;
    if (slab_id >= h->slab_count)
        return MDS_ERR_INVALID;
    mds_slab_info_t* si = &mds_slab_table(st)[slab_id];
    mds_slab_rt_t* rt = &st->slabs[slab_id];
    if (rt->is_mapped) {
        if (need_rw && rt->read_only_map) {
            if (st->read_only)
                return MDS_ERR_RDONLY;
            atomic_store_explicit(&rt->base_atomic, NULL, memory_order_relaxed);
            atomic_thread_fence(memory_order_seq_cst);
            if (mds_slab_pin_sum(rt) > 0u) {
                atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
                return MDS_ERR_BUSY;
            }
            mds_sys_unmap(rt->base, rt->reserved_bytes);
            mds_mapped_sub(st, rt->mapped_bytes);
            st->mapped_slab_count--;
            rt->base = NULL;
            rt->is_mapped = 0;
            atomic_store_explicit(&rt->ro_map, 0u, memory_order_relaxed);
            if (rt->fd >= 0) {
                close(rt->fd);
                rt->fd = -1;
            }
        } else {
            rt->lru_tick = ++st->lru_clock;
            return MDS_OK;
        }
    }
    if (!st->is_disk)
        return MDS_ERR_CORRUPT;

    mds_evict_lru_slabs_locked(st, slab_id);

    char spath[PATH_MAX];
    int rc = mds_slab_path(st->dir_path, slab_id, spath);
    if (rc != MDS_OK)
        return rc;
    int map_ro = (st->read_only || (!need_rw && (si->flags & MDS_SLAB_SEALED) != 0)) ? 1 : 0;
    int fd = open(spath, (map_ro ? O_RDONLY : O_RDWR) | O_CLOEXEC, 0644);
    if (fd < 0)
        return MDS_ERR_IO;
    size_t cbytes = si->committed_bytes;
    struct stat sst;
    if (cbytes > MDS_SLAB_BYTES || fstat(fd, &sst) != 0 || sst.st_size < (off_t)cbytes) {
        close(fd);
        return MDS_ERR_CORRUPT;
    }
    uint8_t* base = (uint8_t*)mds_sys_map_file_reserve(fd, cbytes, MDS_SLAB_BYTES, map_ro);
    if (!base) {
        close(fd);
        return MDS_ERR_IO;
    }
    if (st->sequential_hint)
        mds_sys_advise_sequential(fd, base, cbytes);
    else
        mds_sys_advise_random(fd, base, cbytes);
    if (map_ro && cbytes >= (2u * 1024u * 1024u))
        mds_sys_advise_hugepage(base, cbytes, 1);
    rt->fd = fd;
    rt->base = base;
    rt->reserved_bytes = MDS_SLAB_BYTES;
    rt->mapped_bytes = cbytes;
    rt->is_heap = 0;
    rt->is_mapped = 1;
    rt->read_only_map = (uint8_t)map_ro;
    rt->lru_tick = ++st->lru_clock;
    atomic_store_explicit(&rt->ro_map, (uint32_t)map_ro, memory_order_relaxed);
    atomic_store_explicit(&rt->base_atomic, base, memory_order_release);
    mds_mapped_add(st, cbytes);
    st->mapped_slab_count++;
    return MDS_OK;
}

static int mds_validate_opts(const mds_opts_t* opts, uint32_t* out_ps, uint64_t* out_max_res)
{
    uint32_t ps = (opts && opts->partition_size != 0) ? opts->partition_size : MDS_DEFAULT_PART_SIZE;
    if (!mds_is_pow2_u32(ps) || ps < MDS_MIN_PART_SIZE || ps > MDS_MAX_PART_SIZE)
        return MDS_ERR_INVALID;
    uint64_t mr = (opts && opts->max_resident_bytes != 0) ? opts->max_resident_bytes : MDS_DEFAULT_MAX_RESIDENT;
    if (mr < ps)
        mr = ps;
    if (opts && opts->read_only && (!opts->path || !opts->path[0]))
        return MDS_ERR_INVALID;
    *out_ps = ps;
    *out_max_res = mr;
    return MDS_OK;
}

static uint8_t mds_kind_default_sequential(mds_kind_t kind)
{
    if (kind == MDS_KIND_BITSET || kind == MDS_KIND_RANGESET || kind == MDS_KIND_TDIGEST
        || kind == MDS_KIND_DEQUE || kind == MDS_KIND_RINGBUFFER)
        return 1u;
    return 0u;
}

int mds_store_create(mds_kind_t kind, const mds_opts_t* opts, mds_store_t** out)
{
    if (!out)
        return MDS_ERR_INVALID;
    *out = NULL;
    uint32_t ps = 0;
    uint64_t mr = 0;
    int rc = mds_validate_opts(opts, &ps, &mr);
    if (rc != MDS_OK)
        return rc;
    if (opts && opts->read_only)
        return MDS_ERR_RDONLY;

    mds_store_t* st = (mds_store_t*)mds_alloc_aligned64(sizeof(*st));
    if (!st)
        return MDS_ERR_OOM;
    st->kind = kind;
    st->meta_fd = -1;
    st->part_size = ps;
    st->part_shift = (uint8_t)__builtin_ctz(ps);
    st->slots_per_slab = MDS_SLAB_BYTES / ps;
    st->max_resident_bytes = mr;
    st->is_disk = (opts && opts->path && opts->path[0]) ? 1u : 0u;
    st->preload = (opts && opts->preload) ? 1u : 0u;
    st->sequential_hint = mds_kind_default_sequential(kind);
    mds_rwlock_init(&st->store_lock);
    pthread_mutex_init(&st->cache_mu, NULL);

    size_t slab_bytes = mds_align4k(MDS_INIT_SLAB_CAP * sizeof(mds_slab_info_t));
    size_t part_bytes = mds_align4k(MDS_INIT_PART_CAP * sizeof(mds_part_entry_t));
    size_t init_meta = mds_meta_align(MDS_PAGE_SIZE + slab_bytes + part_bytes + MDS_PAGE_SIZE);
    st->meta_reserved = MDS_META_RESERVE_BYTES;
    st->meta_committed = init_meta;

    if (st->is_disk && opts && opts->path) {
        st->dir_path = strdup(opts->path);
        if (!st->dir_path) {
            rc = MDS_ERR_OOM;
            goto fail;
        }
        rc = mds_sys_mkdir_p(st->dir_path);
        if (rc != MDS_OK)
            goto fail;
        char mpath[PATH_MAX];
        rc = mds_build_path(st->dir_path, "meta.mds", mpath);
        if (rc != MDS_OK)
            goto fail;
        st->meta_fd = open(mpath, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (st->meta_fd < 0) {
            rc = MDS_ERR_IO;
            goto fail;
        }
        rc = mds_sys_lock_fd(st->meta_fd, 0);
        if (rc != MDS_OK)
            goto fail;
        if (ftruncate(st->meta_fd, 0) != 0) {
            rc = MDS_ERR_IO;
            goto fail;
        }
        rc = mds_sys_prealloc_extend(st->meta_fd, 0, init_meta);
        if (rc != MDS_OK)
            goto fail;
        st->meta_base = (uint8_t*)mds_sys_map_file_reserve(st->meta_fd, init_meta, st->meta_reserved, 0);
        if (!st->meta_base) {
            rc = MDS_ERR_IO;
            goto fail;
        }
        st->meta_is_heap = 0;
    } else {
        // Reserve stable anonymous VA so meta_base never reallocates/invalidates smeta pointers
        st->meta_base = (uint8_t*)mds_sys_map_anon_reserve(init_meta, st->meta_reserved);
        if (!st->meta_base) {
            rc = MDS_ERR_OOM;
            goto fail;
        }
        st->meta_is_heap = 0;
    }

    rc = mds_ensure_rt_arrays(st, MDS_INIT_SLAB_CAP, MDS_INIT_PART_CAP);
    if (rc != MDS_OK)
        goto fail;

    mds_meta_hdr_t* h = (mds_meta_hdr_t*)(void*)st->meta_base;
    memset(h, 0, sizeof(*h));
    memcpy(h->magic, MDS_MAGIC, 8);
    h->format_version = MDS_FORMAT_VERSION;
    h->ds_kind = (uint32_t)kind;
    h->endian_tag = MDS_ENDIAN_TAG;
    h->internal_page_size = MDS_PAGE_SIZE;
    h->partition_size = ps;
    h->slab_bytes = MDS_SLAB_BYTES;
    h->flags = st->is_disk ? MDS_HDR_DIRTY : 0u;
    h->slab_cap = MDS_INIT_SLAB_CAP;
    h->part_cap = MDS_INIT_PART_CAP;
    h->slab_table_off = MDS_PAGE_SIZE;
    h->part_table_off = MDS_PAGE_SIZE + slab_bytes;
    h->routing_off = h->part_table_off + part_bytes;
    h->routing_bytes = 0u;
    h->free_part_head = MDS_INVALID_ID;
    mds_update_meta_crcs(st);

    *out = st;
    return MDS_OK;

fail:
    if (st->meta_base) {
        if (st->meta_is_heap)
            free(st->meta_base);
        else
            mds_sys_unmap(st->meta_base, st->meta_reserved);
    }
    if (st->meta_fd >= 0) {
        mds_sys_unlock_fd(st->meta_fd);
        close(st->meta_fd);
    }
    free(st->slabs);
    free(st->part_locks);
    free(st->dir_path);
    pthread_mutex_destroy(&st->cache_mu);
    free(st);
    return rc;
}

// skip_dirty: a live store may hold partitions whose checksum is not recomputed yet; a file at open holds none
static int mds_verify_part_crcs(mds_store_t* st, int skip_dirty)
{
    const mds_meta_hdr_t* h = (const mds_meta_hdr_t*)(const void*)st->meta_base;
    const mds_part_entry_t* pe = mds_part_table_const(st);
    int rc = MDS_OK;
    pthread_mutex_lock(&st->cache_mu);
    for (uint32_t p = 0; p < h->part_count; p++) {
        if ((pe[p].flags & MDS_PART_FREE) != 0)
            continue;
        if (skip_dirty && (pe[p].flags & MDS_PART_DIRTY) != 0)
            continue;
        uint32_t sid = MDS_UNPACK_SLAB_ID(pe[p].slab_slot);
        uint32_t slot = MDS_UNPACK_SLOT_IDX(pe[p].slab_slot);
        rc = mds_slab_ensure_mapped_locked(st, sid, 0);
        if (rc != MDS_OK)
            break;
        size_t poff = (size_t)slot * st->part_size;
        if (poff + st->part_size > st->slabs[sid].mapped_bytes) {
            rc = MDS_ERR_CORRUPT;
            break;
        }
        if (mds_crc32c(st->slabs[sid].base + poff, st->part_size) != pe[p].data_crc32c) {
            rc = MDS_ERR_CORRUPT;
            break;
        }
    }
    pthread_mutex_unlock(&st->cache_mu);
    return rc;
}

int mds_store_open(mds_kind_t kind, const mds_opts_t* opts, mds_store_t** out)
{
    if (!out || !opts || !opts->path || !opts->path[0])
        return MDS_ERR_INVALID;
    *out = NULL;
    uint64_t mr = opts->max_resident_bytes ? opts->max_resident_bytes : MDS_DEFAULT_MAX_RESIDENT;
    int ro = opts->read_only ? 1 : 0;

    mds_store_t* st = (mds_store_t*)mds_alloc_aligned64(sizeof(*st));
    if (!st)
        return MDS_ERR_OOM;
    st->kind = kind;
    st->meta_fd = -1;
    st->is_disk = 1;
    st->read_only = (uint8_t)ro;
    st->preload = opts->preload ? 1u : 0u;
    st->sequential_hint = mds_kind_default_sequential(kind);
    st->max_resident_bytes = mr;
    mds_rwlock_init(&st->store_lock);
    pthread_mutex_init(&st->cache_mu, NULL);

    st->dir_path = strdup(opts->path);
    int rc = MDS_OK;
    if (!st->dir_path) {
        rc = MDS_ERR_OOM;
        goto fail;
    }
    char mpath[PATH_MAX];
    rc = mds_build_path(st->dir_path, "meta.mds", mpath);
    if (rc != MDS_OK)
        goto fail;

    st->meta_fd = open(mpath, (ro ? O_RDONLY : O_RDWR) | O_CLOEXEC);
    if (st->meta_fd < 0) {
        rc = (errno == ENOENT) ? MDS_ERR_NOTFOUND : MDS_ERR_IO;
        goto fail;
    }
    rc = mds_sys_lock_fd(st->meta_fd, ro);
    if (rc != MDS_OK)
        goto fail;

    struct stat mst;
    if (fstat(st->meta_fd, &mst) != 0 || mst.st_size < (off_t)MDS_PAGE_SIZE
        || (uint64_t)mst.st_size > MDS_META_RESERVE_BYTES
        || ((uint64_t)mst.st_size & (MDS_PAGE_SIZE - 1u)) != 0u) {
        rc = MDS_ERR_CORRUPT;
        goto fail;
    }
    st->meta_reserved = MDS_META_RESERVE_BYTES;
    st->meta_committed = (size_t)mst.st_size;
    st->meta_base = (uint8_t*)mds_sys_map_file_reserve(st->meta_fd, st->meta_committed, st->meta_reserved, ro);
    if (!st->meta_base) {
        rc = MDS_ERR_IO;
        goto fail;
    }

    rc = mds_verify_meta_crcs(st);
    if (rc != MDS_OK)
        goto fail;
    const mds_meta_hdr_t* h = (const mds_meta_hdr_t*)(const void*)st->meta_base;
    if ((h->flags & MDS_HDR_DIRTY) != 0) {
        rc = MDS_ERR_DIRTY;
        goto fail;
    }
    if (opts->partition_size != 0 && opts->partition_size != h->partition_size) {
        rc = MDS_ERR_INVALID;
        goto fail;
    }

    st->part_size = h->partition_size;
    st->part_shift = (uint8_t)__builtin_ctz(st->part_size);
    st->slots_per_slab = MDS_SLAB_BYTES / st->part_size;
    if (st->max_resident_bytes < st->part_size)
        st->max_resident_bytes = st->part_size;

    rc = mds_ensure_rt_arrays(st, h->slab_cap, h->part_cap);
    if (rc != MDS_OK)
        goto fail;

    // damaged partition data steers offsets out of the mapping, so it is refused before anything reads it
    rc = mds_verify_part_crcs(st, 0);
    if (rc != MDS_OK)
        goto fail;

    if (st->preload) {
        (void)mds_sys_preload(st->meta_fd, st->meta_base, st->meta_committed, !ro);
        uint64_t budget = st->max_resident_bytes;
        pthread_mutex_lock(&st->cache_mu);
        for (uint32_t i = 0; i < h->slab_count && budget > 0; i++) {
            const mds_slab_info_t* si = &mds_slab_table_const(st)[i];
            if ((si->flags & MDS_SLAB_LIVE) == 0 || si->committed_bytes == 0)
                continue;
            if (mds_slab_ensure_mapped_locked(st, i, 0) == MDS_OK) {
                size_t len = st->slabs[i].mapped_bytes;
                if (len > budget)
                    len = (size_t)budget;
                (void)mds_sys_preload(st->slabs[i].fd, st->slabs[i].base, len, 0);
                budget -= len;
            }
        }
        pthread_mutex_unlock(&st->cache_mu);
    }

    *out = st;
    return MDS_OK;

fail:
    if (st->slabs) {
        for (uint32_t i = 0u; i < st->slabs_rt_cap; i++) {
            mds_slab_rt_t* rt = &st->slabs[i];
            if (rt->is_mapped && rt->base) {
                if (rt->is_heap)
                    free(rt->base);
                else
                    mds_sys_unmap(rt->base, rt->reserved_bytes);
            }
            if (rt->fd >= 0)
                close(rt->fd);
        }
    }
    if (st->meta_base)
        mds_sys_unmap(st->meta_base, st->meta_reserved);
    if (st->meta_fd >= 0) {
        mds_sys_unlock_fd(st->meta_fd);
        close(st->meta_fd);
    }
    free(st->slabs);
    free(st->part_locks);
    free(st->dir_path);
    pthread_mutex_destroy(&st->cache_mu);
    free(st);
    return rc;
}

static int mds_recompute_dirty_crcs(mds_store_t* st)
{
    mds_meta_hdr_t* h = (mds_meta_hdr_t*)(void*)st->meta_base;
    mds_slab_info_t* si = mds_slab_table(st);
    mds_part_entry_t* pe = mds_part_table(st);
    int rc = MDS_OK;
    pthread_mutex_lock(&st->cache_mu);
    for (uint32_t p = 0; p < h->part_count; p++) {
        if ((pe[p].flags & MDS_PART_FREE) != 0)
            continue;
        if ((pe[p].flags & MDS_PART_DIRTY) == 0)
            continue;
        uint32_t sid = MDS_UNPACK_SLAB_ID(pe[p].slab_slot);
        uint32_t slot = MDS_UNPACK_SLOT_IDX(pe[p].slab_slot);
        int mrc = mds_slab_ensure_mapped_locked(st, sid, 0);
        if (mrc == MDS_OK) {
            const uint8_t* ptr = st->slabs[sid].base + (size_t)slot * st->part_size;
            pe[p].data_crc32c = mds_crc32c(ptr, st->part_size);
            pe[p].flags &= ~MDS_PART_DIRTY;
        } else if (rc == MDS_OK) {
            rc = mrc;
        }
    }
    for (uint32_t s = 0; s < h->slab_count; s++) {
        if ((si[s].flags & MDS_SLAB_LIVE) == 0 || (si[s].flags & MDS_SLAB_DIRTY) == 0)
            continue;
        int any_dirty = 0;
        uint32_t sc = 0u;
        for (uint32_t p = 0; p < h->part_count; p++) {
            if ((pe[p].flags & MDS_PART_FREE) == 0 && MDS_UNPACK_SLAB_ID(pe[p].slab_slot) == s) {
                if ((pe[p].flags & MDS_PART_DIRTY) != 0)
                    any_dirty = 1;
                sc = mds_crc32c_update(sc, &pe[p].data_crc32c, sizeof(uint32_t));
            }
        }
        if (!any_dirty) {
            si[s].slab_crc32c = sc;
            si[s].flags &= ~MDS_SLAB_DIRTY;
        }
    }
    pthread_mutex_unlock(&st->cache_mu);
    return rc;
}

int mds_store_close(mds_store_t* st)
{
    if (!st)
        return MDS_OK;
    if (!mds_rwlock_try_close(&st->store_lock))
        return MDS_ERR_BUSY;
    st->closed = 1u;

    int close_rc = MDS_OK;
    mds_store_val_sweep(st, 1);
    mds_meta_hdr_t* h = (mds_meta_hdr_t*)(void*)st->meta_base;
    if (st->is_disk && !st->read_only && h) {
        close_rc = mds_recompute_dirty_crcs(st);
        if (close_rc == MDS_OK)
            h->flags &= ~MDS_HDR_DIRTY;
        mds_update_meta_crcs(st);
        // Non-blocking OS hint only on close (NEVER hard-sync internally)
        mds_sys_bg_writeback(st->meta_fd, st->meta_base, 0, st->meta_committed);
    }

    if (st->budget) {
        mds_budget_t* b = st->budget;
        pthread_mutex_lock(&b->mu);
        for (uint32_t i = 0u; i < b->count; i++) {
            if (b->stores[i] == st) {
                b->stores[i] = b->stores[--b->count];
                break;
            }
        }
        pthread_mutex_unlock(&b->mu);
        mds_mapped_sub(st, st->mapped_bytes_total);
        st->budget = NULL;
    }

    if (st->slabs && h) {
        for (uint32_t i = 0; i < h->slab_count; i++) {
            mds_slab_rt_t* rt = &st->slabs[i];
            if (rt->is_mapped && rt->base) {
                if (st->is_disk && !st->read_only)
                    mds_sys_bg_writeback(rt->fd, rt->base, 0, rt->mapped_bytes);
                if (rt->is_heap)
                    free(rt->base);
                else
                    mds_sys_unmap(rt->base, rt->reserved_bytes);
            }
            if (rt->fd >= 0)
                close(rt->fd);
        }
    }

    if (st->meta_base) {
        if (st->meta_is_heap)
            free(st->meta_base);
        else
            mds_sys_unmap(st->meta_base, st->meta_reserved);
    }
    if (st->meta_fd >= 0) {
        mds_sys_unlock_fd(st->meta_fd);
        close(st->meta_fd);
    }
    free(st->val_pins);
    free(st->val_ret);
    free(st->slabs);
    free(st->part_locks);
    free(st->dir_path);
    pthread_mutex_destroy(&st->cache_mu);
    free(st);
    return close_rc;
}

uint64_t mds_store_val_pin(mds_store_t* st)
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

void mds_store_val_unpin_only(mds_store_t* st, uint64_t epoch)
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

int mds_store_val_has_retired(const mds_store_t* st)
{
    return st && atomic_load_explicit(&st->val_nret_a, memory_order_acquire) != 0u;
}

int mds_store_val_defer(mds_store_t* st, uint64_t lo, uint64_t hi, mds_val_reclaim_fn reclaim_fn)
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
        mds_val_ret_t* nr = (mds_val_ret_t*)realloc(st->val_ret, (size_t)nc * sizeof(*nr));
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

void mds_store_val_sweep(mds_store_t* st, int force_all)
{
    if (!st || (!force_all && atomic_load_explicit(&st->val_nret_a, memory_order_acquire) == 0u))
        return;
    mds_val_ret_t stack_buf[64];
    mds_val_ret_t* batch = stack_buf;
    uint32_t nbatch = 0u;
    mds_val_reclaim_fn fn = NULL;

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
        for (uint32_t i = 0u; i < st->val_nret; i++) {
            if (force_all || st->val_ret[i].epoch < min_ep)
                ready++;
        }
        if (ready > 0u) {
            if (ready > 64u) {
                batch = (mds_val_ret_t*)malloc((size_t)ready * sizeof(*batch));
                if (!batch) {
                    batch = stack_buf;
                    ready = 64u;
                }
            }
            uint32_t w = 0u;
            for (uint32_t i = 0u; i < st->val_nret; i++) {
                if ((force_all || st->val_ret[i].epoch < min_ep) && nbatch < ready)
                    batch[nbatch++] = st->val_ret[i];
                else
                    st->val_ret[w++] = st->val_ret[i];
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

int mds_part_rc_switch_cold(mds_part_rc_t* rc, uint32_t pid)
{
    if (rc->pid != MDS_INVALID_ID) {
        mds_part_release_ro(rc->st, rc->pid);
        rc->pid = MDS_INVALID_ID;
        rc->base = NULL;
    }
    const void* pbase = NULL;
    int err = mds_part_acquire_ro(rc->st, pid, &pbase);
    if (err != MDS_OK)
        return err;
    rc->pid = pid;
    rc->base = pbase;
    return MDS_OK;
}

int mds_store_routing_resize(mds_store_t* st, size_t new_bytes)
{
    if (st->read_only)
        return MDS_ERR_RDONLY;
    mds_meta_hdr_t* h = (mds_meta_hdr_t*)(void*)st->meta_base;
    return mds_meta_relayout(st, h->slab_cap, h->part_cap, new_bytes);
}

// Allocate one physical slot in an existing or newly created 16 MiB slab (caller holds cache_mu)
static int mds_slab_alloc_slot_locked(mds_store_t* st, uint32_t* out_slab_slot)
{
    mds_meta_hdr_t* h = (mds_meta_hdr_t*)(void*)st->meta_base;
    mds_slab_info_t* si = mds_slab_table(st);

    uint32_t sid = MDS_INVALID_ID;
    for (uint32_t i = 0; i < h->slab_count; i++) {
        if ((si[i].flags & MDS_SLAB_LIVE) != 0 && (si[i].flags & MDS_SLAB_SEALED) == 0
            && si[i].committed_slots < st->slots_per_slab
            && !(st->slabs[i].is_heap && mds_slab_pin_sum(&st->slabs[i]) > 0u)) {
            sid = i;
            break;
        }
    }

    if (sid == MDS_INVALID_ID) {
        if (h->slab_count >= h->slab_cap || h->slab_count >= st->slabs_rt_cap) {
            uint32_t ncap = (h->slab_count >= h->slab_cap) ? (h->slab_cap << 1) : h->slab_cap;
            uint32_t pcap = h->part_cap;
            int rc = mds_ensure_rt_arrays(st, ncap, pcap);
            if (rc != MDS_OK)
                return rc;
            if (ncap > h->slab_cap) {
                rc = mds_meta_relayout(st, ncap, pcap, (size_t)h->routing_bytes);
                if (rc != MDS_OK)
                    return rc;
                h = (mds_meta_hdr_t*)(void*)st->meta_base;
                si = mds_slab_table(st);
            }
        }
        sid = h->slab_count;
        mds_slab_rt_t* rt = &st->slabs[sid];
        memset(rt, 0, sizeof(*rt));
        rt->fd = -1;
        mds_slab_rt_init_atomics(rt);

        if (st->is_disk) {
            mds_evict_lru_slabs_locked(st, sid);
            char spath[PATH_MAX];
            int rc = mds_slab_path(st->dir_path, sid, spath);
            if (rc != MDS_OK)
                return rc;
            int fd = open(spath, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
            if (fd < 0)
                return MDS_ERR_IO;
            rc = mds_sys_prealloc_extend(fd, 0, st->part_size);
            if (rc != MDS_OK) {
                close(fd);
                (void)unlink(spath);
                return rc;
            }
            uint8_t* base = (uint8_t*)mds_sys_map_file_reserve(fd, st->part_size, MDS_SLAB_BYTES, 0);
            if (!base) {
                close(fd);
                (void)unlink(spath);
                return MDS_ERR_IO;
            }
            mds_sys_advise_random(fd, base, st->part_size);
            rt->fd = fd;
            rt->base = base;
            rt->reserved_bytes = MDS_SLAB_BYTES;
            rt->mapped_bytes = st->part_size;
            rt->is_heap = 0;
            rt->is_mapped = 1;
            rt->lru_tick = ++st->lru_clock;
            atomic_store_explicit(&rt->ro_map, 0u, memory_order_relaxed);
            atomic_store_explicit(&rt->base_atomic, base, memory_order_release);
            mds_mapped_add(st, st->part_size);
            st->mapped_slab_count++;
        } else if (sid == 0 && st->part_size <= MDS_HEAP_PROMOTE_BYTES) {
            uint8_t* hb = (uint8_t*)calloc(1, st->part_size);
            if (!hb)
                return MDS_ERR_OOM;
            rt->base = hb;
            rt->reserved_bytes = st->part_size;
            rt->mapped_bytes = st->part_size;
            rt->is_heap = 1;
            rt->is_mapped = 1;
            atomic_store_explicit(&rt->ro_map, 0u, memory_order_relaxed);
            atomic_store_explicit(&rt->base_atomic, hb, memory_order_release);
            mds_mapped_add(st, st->part_size);
            st->mapped_slab_count++;
        } else {
            uint8_t* ab = (uint8_t*)mds_sys_map_anon_reserve(st->part_size, MDS_SLAB_BYTES);
            if (!ab)
                return MDS_ERR_OOM;
            rt->base = ab;
            rt->reserved_bytes = MDS_SLAB_BYTES;
            rt->mapped_bytes = st->part_size;
            rt->is_heap = 0;
            rt->is_mapped = 1;
            atomic_store_explicit(&rt->ro_map, 0u, memory_order_relaxed);
            atomic_store_explicit(&rt->base_atomic, ab, memory_order_release);
            mds_mapped_add(st, st->part_size);
            st->mapped_slab_count++;
        }
        h->slab_count = sid + 1u;
        memset(&si[sid], 0, sizeof(si[sid]));
        si[sid].slab_id = sid;
        si[sid].flags = MDS_SLAB_LIVE | MDS_SLAB_DIRTY;
        si[sid].committed_bytes = st->part_size;
        si[sid].committed_slots = 1u;
        si[sid].live_slots = 1u;
        *out_slab_slot = MDS_PACK_SLAB_SLOT(sid, 0u);
        return MDS_OK;
    }

    int rc = mds_slab_ensure_mapped_locked(st, sid, 1);
    if (rc != MDS_OK)
        return rc;
    mds_slab_rt_t* rt = &st->slabs[sid];
    uint32_t slot = si[sid].committed_slots;
    size_t old_bytes = si[sid].committed_bytes;
    size_t new_bytes = old_bytes + st->part_size;

    if (st->is_disk) {
        rc = mds_sys_prealloc_extend(rt->fd, old_bytes, new_bytes);
        if (rc != MDS_OK)
            return rc;
        rc = mds_sys_map_file_grow(rt->base, rt->fd, old_bytes, new_bytes, rt->reserved_bytes, 0);
        if (rc != MDS_OK)
            return rc;
        rt->mapped_bytes = new_bytes;
        mds_mapped_add(st, st->part_size);
    } else if (rt->is_heap) {
        atomic_store_explicit(&rt->base_atomic, NULL, memory_order_relaxed);
        atomic_thread_fence(memory_order_seq_cst);
        if (mds_slab_pin_sum(rt) > 0u) {
            atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
            return MDS_ERR_BUSY;
        }
        if (new_bytes <= MDS_HEAP_PROMOTE_BYTES) {
            uint8_t* nb = (uint8_t*)realloc(rt->base, new_bytes);
            if (!nb) {
                atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
                return MDS_ERR_OOM;
            }
            memset(nb + old_bytes, 0, st->part_size);
            rt->base = nb;
            rt->reserved_bytes = new_bytes;
            rt->mapped_bytes = new_bytes;
            atomic_store_explicit(&rt->base_atomic, nb, memory_order_release);
        } else {
            uint8_t* ab = (uint8_t*)mds_sys_map_anon_reserve(new_bytes, MDS_SLAB_BYTES);
            if (!ab) {
                atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
                return MDS_ERR_OOM;
            }
            memcpy(ab, rt->base, old_bytes);
            free(rt->base);
            rt->base = ab;
            rt->reserved_bytes = MDS_SLAB_BYTES;
            rt->mapped_bytes = new_bytes;
            rt->is_heap = 0;
            atomic_store_explicit(&rt->base_atomic, ab, memory_order_release);
        }
        mds_mapped_add(st, st->part_size);
    } else {
        rc = mds_sys_map_anon_grow(rt->base, old_bytes, new_bytes, rt->reserved_bytes);
        if (rc != MDS_OK)
            return rc;
        rt->mapped_bytes = new_bytes;
        mds_mapped_add(st, st->part_size);
    }

    si[sid].committed_bytes = (uint32_t)new_bytes;
    si[sid].committed_slots = slot + 1u;
    si[sid].live_slots++;
    si[sid].flags |= MDS_SLAB_DIRTY;
    *out_slab_slot = MDS_PACK_SLAB_SLOT(sid, slot);
    return MDS_OK;
}

int mds_part_alloc(mds_store_t* st, uint32_t flags, uint32_t* out_part_id)
{
    if (!st || !out_part_id)
        return MDS_ERR_INVALID;
    if (st->read_only)
        return MDS_ERR_RDONLY;
    pthread_mutex_lock(&st->cache_mu);
    mds_meta_hdr_t* h = (mds_meta_hdr_t*)(void*)st->meta_base;
    mds_part_entry_t* pe = mds_part_table(st);
    mds_slab_info_t* si = mds_slab_table(st);

    // Recycle any freed part_id in O(1): reuse live backing slot directly, or bind a fresh slab slot
    uint32_t reuse_pid = MDS_INVALID_ID;
    uint32_t reuse_ss = MDS_INVALID_ID;
    uint32_t pcnt = h->part_count;
    uint32_t scnt = h->slab_count;
    if (h->free_part_head != MDS_INVALID_ID) {
        uint32_t pid = h->free_part_head;
        if (pid < pcnt) {
            h->free_part_head = pe[pid].item_count;
            reuse_pid = pid;
            uint32_t ss = pe[pid].slab_slot;
            uint32_t sid = MDS_UNPACK_SLAB_ID(ss);
            uint32_t slot = MDS_UNPACK_SLOT_IDX(ss);
            if (ss != MDS_INVALID_ID && sid < scnt && (si[sid].flags & MDS_SLAB_LIVE) != 0
                && slot < si[sid].committed_slots) {
                reuse_ss = ss;
            }
        } else {
            h->free_part_head = MDS_INVALID_ID;
        }
    }
    if (reuse_pid != MDS_INVALID_ID) {
        if (reuse_ss != MDS_INVALID_ID) {
            uint32_t reuse_sid = MDS_UNPACK_SLAB_ID(reuse_ss);
            uint32_t reuse_slot = MDS_UNPACK_SLOT_IDX(reuse_ss);
            int rc = mds_slab_ensure_mapped_locked(st, reuse_sid, 1);
            if (rc != MDS_OK) {
                pe[reuse_pid].item_count = h->free_part_head;
                h->free_part_head = reuse_pid;
                pthread_mutex_unlock(&st->cache_mu);
                return rc;
            }
            uint8_t* ptr = st->slabs[reuse_sid].base + (size_t)reuse_slot * st->part_size;
            if (!st->is_disk && !st->slabs[reuse_sid].is_heap)
                mds_sys_zero_anon(ptr, st->part_size);
            else
                memset(ptr, 0, st->part_size);
            si[reuse_sid].live_slots++;
            si[reuse_sid].flags |= MDS_SLAB_DIRTY;
        } else {
            int rc = mds_slab_alloc_slot_locked(st, &reuse_ss);
            if (rc != MDS_OK) {
                h = (mds_meta_hdr_t*)(void*)st->meta_base;
                pe = mds_part_table(st);
                pe[reuse_pid].item_count = h->free_part_head;
                h->free_part_head = reuse_pid;
                pthread_mutex_unlock(&st->cache_mu);
                return rc;
            }
            pe = mds_part_table(st);
        }
        memset(&pe[reuse_pid], 0, sizeof(pe[reuse_pid]));
        pe[reuse_pid].part_id = reuse_pid;
        pe[reuse_pid].slab_slot = reuse_ss;
        pe[reuse_pid].flags = (flags & ~MDS_PART_FREE) | MDS_PART_ACTIVE | MDS_PART_DIRTY;
        pe[reuse_pid].dirty_gen = atomic_fetch_add_explicit(&st->write_gen, 1u, memory_order_relaxed) + 1u;
        mds_store_mark_meta_dirty(st);
        pthread_mutex_unlock(&st->cache_mu);
        *out_part_id = reuse_pid;
        return MDS_OK;
    }

    if (h->part_count >= h->part_cap || h->part_count >= st->part_locks_cap) {
        uint32_t ncap = (h->part_count >= h->part_cap) ? (h->part_cap << 1) : h->part_cap;
        uint32_t scap = h->slab_cap;
        int rc = mds_ensure_rt_arrays(st, scap, ncap);
        if (rc != MDS_OK) {
            pthread_mutex_unlock(&st->cache_mu);
            return rc;
        }
        if (ncap > h->part_cap) {
            rc = mds_meta_relayout(st, scap, ncap, (size_t)h->routing_bytes);
            if (rc != MDS_OK) {
                pthread_mutex_unlock(&st->cache_mu);
                return rc;
            }
        }
    }

    uint32_t slab_slot = 0;
    int rc = mds_slab_alloc_slot_locked(st, &slab_slot);
    if (rc != MDS_OK) {
        pthread_mutex_unlock(&st->cache_mu);
        return rc;
    }
    h = (mds_meta_hdr_t*)(void*)st->meta_base;
    pe = mds_part_table(st);
    uint32_t pid = h->part_count++;
    memset(&pe[pid], 0, sizeof(pe[pid]));
    pe[pid].part_id = pid;
    pe[pid].slab_slot = slab_slot;
    pe[pid].flags = (flags & ~MDS_PART_FREE) | MDS_PART_ACTIVE | MDS_PART_DIRTY;
    pe[pid].dirty_gen = atomic_fetch_add_explicit(&st->write_gen, 1u, memory_order_relaxed) + 1u;
    mds_store_mark_meta_dirty(st);
    pthread_mutex_unlock(&st->cache_mu);
    *out_part_id = pid;
    return MDS_OK;
}

int mds_part_free(mds_store_t* st, uint32_t part_id)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (st->read_only)
        return MDS_ERR_RDONLY;
    mds_meta_hdr_t* h = (mds_meta_hdr_t*)(void*)st->meta_base;
    if (part_id >= h->part_count)
        return MDS_ERR_INVALID;
    if (!mds_rwlock_try_wlock(&st->part_locks[part_id]))
        return MDS_ERR_BUSY;

    pthread_mutex_lock(&st->cache_mu);
    mds_part_entry_t* pe = &mds_part_table(st)[part_id];
    if ((pe->flags & MDS_PART_FREE) != 0) {
        pthread_mutex_unlock(&st->cache_mu);
        mds_rwlock_wunlock(&st->part_locks[part_id]);
        return MDS_OK;
    }
    uint32_t sid = MDS_UNPACK_SLAB_ID(pe->slab_slot);
    mds_slab_info_t* si = &mds_slab_table(st)[sid];
    pe->flags = MDS_PART_FREE;
    pe->item_count = h->free_part_head;
    pe->used_bytes = 0u;
    pe->bloom64 = 0u;
    h->free_part_head = part_id;

    if (si->live_slots > 0)
        si->live_slots--;
    // Reclaim physical slab file immediately when all its slots are freed
    if (si->live_slots == 0 && mds_slab_pin_sum(&st->slabs[sid]) == 0u) {
        mds_slab_rt_t* rt = &st->slabs[sid];
        atomic_store_explicit(&rt->base_atomic, NULL, memory_order_relaxed);
        atomic_thread_fence(memory_order_seq_cst);
        if (mds_slab_pin_sum(rt) > 0u) {
            atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
        } else {
            if (rt->is_mapped && rt->base) {
                if (rt->is_heap)
                    free(rt->base);
                else
                    mds_sys_unmap(rt->base, rt->reserved_bytes);
                mds_mapped_sub(st, rt->mapped_bytes);
                st->mapped_slab_count--;
                rt->base = NULL;
                rt->mapped_bytes = 0;
                rt->reserved_bytes = 0;
                rt->is_mapped = 0;
                atomic_store_explicit(&rt->ro_map, 0u, memory_order_relaxed);
            }
            if (rt->fd >= 0) {
                close(rt->fd);
                rt->fd = -1;
            }
            if (st->is_disk) {
                char spath[PATH_MAX];
                if (mds_slab_path(st->dir_path, sid, spath) == MDS_OK)
                    (void)unlink(spath);
            }
            si->flags = 0u;
            si->committed_bytes = 0u;
            si->committed_slots = 0u;
            si->slab_crc32c = 0u;
        }
    }
    mds_store_mark_meta_dirty(st);
    pthread_mutex_unlock(&st->cache_mu);
    mds_rwlock_wunlock(&st->part_locks[part_id]);
    return MDS_OK;
}

int mds_part_seal(mds_store_t* st, uint32_t part_id)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (st->read_only)
        return MDS_ERR_RDONLY;
    mds_meta_hdr_t* h = (mds_meta_hdr_t*)(void*)st->meta_base;
    if (part_id >= h->part_count)
        return MDS_ERR_INVALID;
    if (!mds_rwlock_try_wlock(&st->part_locks[part_id]))
        return MDS_ERR_BUSY;
    pthread_mutex_lock(&st->cache_mu);
    mds_part_entry_t* pe = &mds_part_table(st)[part_id];
    if ((pe->flags & MDS_PART_FREE) != 0) {
        pthread_mutex_unlock(&st->cache_mu);
        mds_rwlock_wunlock(&st->part_locks[part_id]);
        return MDS_ERR_INVALID;
    }
    uint32_t sid = MDS_UNPACK_SLAB_ID(pe->slab_slot);
    uint32_t slot = MDS_UNPACK_SLOT_IDX(pe->slab_slot);
    int rc = mds_slab_ensure_mapped_locked(st, sid, 0);
    if (rc == MDS_OK) {
        const uint8_t* ptr = st->slabs[sid].base + (size_t)slot * st->part_size;
        pe->data_crc32c = mds_crc32c(ptr, st->part_size);
        pe->flags |= MDS_PART_SEALED;
        pe->flags &= ~MDS_PART_ACTIVE;
        mds_store_mark_meta_dirty(st);
    }
    pthread_mutex_unlock(&st->cache_mu);
    mds_rwlock_wunlock(&st->part_locks[part_id]);
    return rc;
}

static __attribute__((noinline, cold)) int mds_part_acquire_ro_slow(
    mds_store_t* st, uint32_t part_id, uint32_t shard, int locked, const void** out_ptr)
{
    pthread_mutex_lock(&st->cache_mu);
    const mds_part_entry_t* pe = &mds_part_table_const(st)[part_id];
    if ((pe->flags & MDS_PART_FREE) != 0) {
        pthread_mutex_unlock(&st->cache_mu);
        if (locked)
            mds_rwlock_runlock(&st->part_locks[part_id]);
        return MDS_ERR_INVALID;
    }
    uint32_t sid = MDS_UNPACK_SLAB_ID(pe->slab_slot);
    uint32_t slot = MDS_UNPACK_SLOT_IDX(pe->slab_slot);
    int rc = mds_slab_ensure_mapped_locked(st, sid, 0);
    if (rc != MDS_OK) {
        pthread_mutex_unlock(&st->cache_mu);
        if (locked)
            mds_rwlock_runlock(&st->part_locks[part_id]);
        return rc;
    }
    atomic_fetch_add_explicit(&st->slabs[sid].pins[shard].count, 1u, memory_order_release);
    *out_ptr = st->slabs[sid].base + (size_t)slot * st->part_size;
    pthread_mutex_unlock(&st->cache_mu);
    return MDS_OK;
}

int mds_part_acquire_ro(mds_store_t* st, uint32_t part_id, const void** out_ptr)
{
    if (__builtin_expect(!st || !out_ptr, 0))
        return MDS_ERR_INVALID;
    const mds_meta_hdr_t* h = (const mds_meta_hdr_t*)(const void*)st->meta_base;
    if (__builtin_expect(part_id >= h->part_count, 0))
        return MDS_ERR_INVALID;
    int locked = !st->read_only;
    if (locked && __builtin_expect(!mds_rwlock_try_rlock(&st->part_locks[part_id]), 0))
        return MDS_ERR_BUSY;

    const mds_part_entry_t* pe = &mds_part_table_const(st)[part_id];
    if (__builtin_expect((pe->flags & MDS_PART_FREE) != 0, 0)) {
        if (locked)
            mds_rwlock_runlock(&st->part_locks[part_id]);
        return MDS_ERR_INVALID;
    }
    uint32_t sid = MDS_UNPACK_SLAB_ID(pe->slab_slot);
    uint32_t slot = MDS_UNPACK_SLOT_IDX(pe->slab_slot);
    uint32_t shard = mds_pin_shard_idx();

    // Lock-free leaf fast path: pin thread-local shard before reading base_atomic
    if (__builtin_expect(sid < st->slabs_rt_cap, 1)) {
        mds_slab_rt_t* rt = &st->slabs[sid];
        atomic_fetch_add_explicit(&rt->pins[shard].count, 1u, memory_order_relaxed);
        atomic_thread_fence(memory_order_seq_cst);
        uint8_t* base = atomic_load_explicit(&rt->base_atomic, memory_order_acquire);
        if (__builtin_expect(base != NULL, 1)) {
            *out_ptr = base + (size_t)slot * st->part_size;
            return MDS_OK;
        }
        atomic_fetch_sub_explicit(&rt->pins[shard].count, 1u, memory_order_release);
    }
    return mds_part_acquire_ro_slow(st, part_id, shard, locked, out_ptr);
}

void mds_part_release_ro(mds_store_t* st, uint32_t part_id)
{
    if (__builtin_expect(!st, 0))
        return;
    const mds_part_entry_t* pe = &mds_part_table_const(st)[part_id];
    uint32_t sid = MDS_UNPACK_SLAB_ID(pe->slab_slot);
    uint32_t shard = mds_pin_shard_idx();
    if (__builtin_expect(sid < st->slabs_rt_cap, 1))
        atomic_fetch_sub_explicit(&st->slabs[sid].pins[shard].count, 1u, memory_order_release);
    if (!st->read_only)
        mds_rwlock_runlock(&st->part_locks[part_id]);
}

static __attribute__((noinline, cold)) int mds_part_acquire_rw_slow(
    mds_store_t* st, uint32_t part_id, uint32_t shard, void** out_ptr)
{
    pthread_mutex_lock(&st->cache_mu);
    mds_part_entry_t* pe = &mds_part_table(st)[part_id];
    if ((pe->flags & MDS_PART_FREE) != 0) {
        pthread_mutex_unlock(&st->cache_mu);
        mds_rwlock_wunlock(&st->part_locks[part_id]);
        return MDS_ERR_INVALID;
    }
    uint32_t sid = MDS_UNPACK_SLAB_ID(pe->slab_slot);
    uint32_t slot = MDS_UNPACK_SLOT_IDX(pe->slab_slot);
    int rc = mds_slab_ensure_mapped_locked(st, sid, 1);
    if (rc != MDS_OK) {
        pthread_mutex_unlock(&st->cache_mu);
        mds_rwlock_wunlock(&st->part_locks[part_id]);
        return rc;
    }
    atomic_fetch_add_explicit(&st->slabs[sid].pins[shard].count, 1u, memory_order_release);
    *out_ptr = st->slabs[sid].base + (size_t)slot * st->part_size;
    pthread_mutex_unlock(&st->cache_mu);
    return MDS_OK;
}

int mds_part_acquire_rw(mds_store_t* st, uint32_t part_id, void** out_ptr)
{
    if (__builtin_expect(!st || !out_ptr, 0))
        return MDS_ERR_INVALID;
    if (__builtin_expect(st->read_only, 0))
        return MDS_ERR_RDONLY;
    const mds_meta_hdr_t* h = (const mds_meta_hdr_t*)(const void*)st->meta_base;
    if (__builtin_expect(part_id >= h->part_count, 0))
        return MDS_ERR_INVALID;
    if (__builtin_expect(!mds_rwlock_try_wlock(&st->part_locks[part_id]), 0))
        return MDS_ERR_BUSY;

    mds_part_entry_t* pe = &mds_part_table(st)[part_id];
    if (__builtin_expect((pe->flags & MDS_PART_FREE) != 0, 0)) {
        mds_rwlock_wunlock(&st->part_locks[part_id]);
        return MDS_ERR_INVALID;
    }
    uint32_t sid = MDS_UNPACK_SLAB_ID(pe->slab_slot);
    uint32_t slot = MDS_UNPACK_SLOT_IDX(pe->slab_slot);
    uint32_t shard = mds_pin_shard_idx();

    // Lock-free leaf fast path for already RW-mapped slabs
    if (__builtin_expect(sid < st->slabs_rt_cap, 1)) {
        mds_slab_rt_t* rt = &st->slabs[sid];
        atomic_fetch_add_explicit(&rt->pins[shard].count, 1u, memory_order_relaxed);
        atomic_thread_fence(memory_order_seq_cst);
        uint8_t* base = atomic_load_explicit(&rt->base_atomic, memory_order_acquire);
        if (__builtin_expect(base != NULL && atomic_load_explicit(&rt->ro_map, memory_order_relaxed) == 0u, 1)) {
            *out_ptr = base + (size_t)slot * st->part_size;
            return MDS_OK;
        }
        atomic_fetch_sub_explicit(&rt->pins[shard].count, 1u, memory_order_release);
    }
    return mds_part_acquire_rw_slow(st, part_id, shard, out_ptr);
}

static __attribute__((noinline, cold)) void mds_part_release_rw_dirty_slow(
    mds_store_t* st, uint32_t part_id, uint32_t sid)
{
    pthread_mutex_lock(&st->cache_mu);
    mds_part_entry_t* pe = &mds_part_table(st)[part_id];
    mds_slab_info_t* si = &mds_slab_table(st)[sid];
    int was_dirty = (pe->flags & MDS_PART_DIRTY) != 0;
    pe->flags |= MDS_PART_DIRTY;
    pe->flags &= ~MDS_PART_SEALED;
    uint64_t g = atomic_fetch_add_explicit(&st->write_gen, 1u, memory_order_relaxed) + 1u;
    pe->dirty_gen = g;
    si->flags |= MDS_SLAB_DIRTY;
    si->dirty_gen = g;
    mds_store_mark_meta_dirty(st);
    if (st->is_disk && !was_dirty) {
        st->dirty_bytes_est += st->part_size;
        // Tier 1 non-blocking OS hint at dirty watermark (NEVER hard-syncs)
        if (st->dirty_bytes_est >= MDS_BG_DIRTY_WATERMARK) {
            mds_slab_rt_t* rt = &st->slabs[sid];
            if (rt->is_mapped) {
                mds_sys_bg_writeback(rt->fd, rt->base, 0, rt->mapped_bytes);
                st->bg_hints++;
            }
            st->dirty_bytes_est = 0;
        }
    }
    pthread_mutex_unlock(&st->cache_mu);
}

void mds_part_release_rw(mds_store_t* st, uint32_t part_id, int modified)
{
    if (__builtin_expect(!st, 0))
        return;
    mds_part_entry_t* pe = &mds_part_table(st)[part_id];
    uint32_t sid = MDS_UNPACK_SLAB_ID(pe->slab_slot);
    uint32_t shard = mds_pin_shard_idx();
    if (modified) {
        mds_meta_hdr_t* h = (mds_meta_hdr_t*)(void*)st->meta_base;
        mds_slab_info_t* si = &mds_slab_table(st)[sid];
        if (__builtin_expect((pe->flags & MDS_PART_DIRTY) != 0 && (pe->flags & MDS_PART_SEALED) == 0
                && (si->flags & MDS_SLAB_DIRTY) != 0 && (h->flags & MDS_HDR_DIRTY) != 0,
                1)) {
            pe->dirty_gen = atomic_fetch_add_explicit(&st->write_gen, 1u, memory_order_relaxed) + 1u;
        } else {
            mds_part_release_rw_dirty_slow(st, part_id, sid);
        }
    }
    if (__builtin_expect(sid < st->slabs_rt_cap, 1))
        atomic_fetch_sub_explicit(&st->slabs[sid].pins[shard].count, 1u, memory_order_release);
    mds_rwlock_wunlock(&st->part_locks[part_id]);
}

void mds_part_prefetch(mds_store_t* st, const uint32_t* part_ids, size_t n, int keep_hot)
{
    if (!st || !st->is_disk || !part_ids || n == 0)
        return;
    pthread_mutex_lock(&st->cache_mu);
    const mds_meta_hdr_t* h = (const mds_meta_hdr_t*)(const void*)st->meta_base;
    const mds_part_entry_t* pe = mds_part_table_const(st);
    uint64_t offs[64];
    uint32_t lens[64];
    size_t i = 0;
    while (i < n) {
        uint32_t pid = part_ids[i];
        if (pid >= h->part_count || (pe[pid].flags & MDS_PART_FREE) != 0) {
            i++;
            continue;
        }
        uint32_t sid = MDS_UNPACK_SLAB_ID(pe[pid].slab_slot);
        if (mds_slab_ensure_mapped_locked(st, sid, 0) != MDS_OK) {
            i++;
            continue;
        }
        size_t cnt = 0;
        while (i < n && cnt < 64u) {
            uint32_t p2 = part_ids[i];
            if (p2 >= h->part_count || (pe[p2].flags & MDS_PART_FREE) != 0) {
                i++;
                continue;
            }
            if (MDS_UNPACK_SLAB_ID(pe[p2].slab_slot) != sid)
                break;
            offs[cnt] = (uint64_t)MDS_UNPACK_SLOT_IDX(pe[p2].slab_slot) * st->part_size;
            lens[cnt] = st->part_size;
            cnt++;
            i++;
        }
        if (cnt > 0)
            mds_sys_prefetch_vec(st->slabs[sid].fd, st->slabs[sid].base, offs, lens, cnt, keep_hot);
    }
    pthread_mutex_unlock(&st->cache_mu);
}

int mds_store_try_rlock(mds_store_t* st)
{
    return st ? mds_rwlock_try_rlock(&st->store_lock) : 0;
}

void mds_store_runlock(mds_store_t* st)
{
    if (st)
        mds_rwlock_runlock(&st->store_lock);
}

int mds_store_try_wlock(mds_store_t* st)
{
    return st ? mds_rwlock_try_wlock(&st->store_lock) : 0;
}

void mds_store_wunlock(mds_store_t* st)
{
    if (st)
        mds_rwlock_wunlock(&st->store_lock);
}

int mds_store_persist(mds_store_t* st, int full)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (st->read_only)
        return MDS_ERR_RDONLY;
    if (!st->is_disk)
        return MDS_OK;
    if (!mds_rwlock_try_wlock(&st->store_lock))
        return MDS_ERR_BUSY;

    mds_meta_hdr_t* h = (mds_meta_hdr_t*)(void*)st->meta_base;
    mds_slab_info_t* si = mds_slab_table(st);
    mds_part_entry_t* pe = mds_part_table(st);
    int rc = MDS_OK;

    // Phase 1: flush only dirty partitions/slabs + recompute data & slab CRCs + barrier each dirty slab
    pthread_mutex_lock(&st->cache_mu);
    for (uint32_t s = 0; s < h->slab_count; s++) {
        if ((si[s].flags & MDS_SLAB_LIVE) == 0 || (si[s].flags & MDS_SLAB_DIRTY) == 0)
            continue;
        rc = mds_slab_ensure_mapped_locked(st, s, 1);
        if (rc != MDS_OK)
            break;
        mds_slab_rt_t* rt = &st->slabs[s];
        uint32_t sc = 0u;
        size_t span_start = SIZE_MAX;
        size_t span_end = 0;
        for (uint32_t p = 0; p < h->part_count; p++) {
            if ((pe[p].flags & MDS_PART_FREE) != 0)
                continue;
            if (MDS_UNPACK_SLAB_ID(pe[p].slab_slot) != s)
                continue;
            uint32_t slot = MDS_UNPACK_SLOT_IDX(pe[p].slab_slot);
            size_t off = (size_t)slot * st->part_size;
            if ((pe[p].flags & MDS_PART_DIRTY) != 0) {
                pe[p].data_crc32c = mds_crc32c(rt->base + off, st->part_size);
                if (off < span_start)
                    span_start = off;
                if (off + st->part_size > span_end)
                    span_end = off + st->part_size;
            }
            sc = mds_crc32c_update(sc, &pe[p].data_crc32c, sizeof(uint32_t));
        }
        if (span_start < span_end) {
            rc = mds_sys_persist_range(rt->fd, rt->base, span_start, span_end - span_start);
            if (rc != MDS_OK)
                break;
        }
        rc = mds_sys_barrier(rt->fd, full);
        if (rc != MDS_OK)
            break;
        for (uint32_t p = 0; p < h->part_count; p++) {
            if ((pe[p].flags & MDS_PART_FREE) == 0 && MDS_UNPACK_SLAB_ID(pe[p].slab_slot) == s)
                pe[p].flags &= ~MDS_PART_DIRTY;
        }
        si[s].slab_crc32c = sc;
        si[s].flags &= ~MDS_SLAB_DIRTY;
    }
    pthread_mutex_unlock(&st->cache_mu);

    // Phase 2: write-ordered meta.mds update (clears DIRTY = 0 + updates all CRCs + barrier)
    if (rc == MDS_OK) {
        h->clean_gen++;
        h->flags &= ~MDS_HDR_DIRTY;
        mds_update_meta_crcs(st);
        rc = mds_sys_persist_range(st->meta_fd, st->meta_base, 0, st->meta_committed);
        if (rc == MDS_OK)
            rc = mds_sys_barrier(st->meta_fd, full);
        if (rc == MDS_OK && full && st->dir_path) {
            int dfd = open(st->dir_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
            if (dfd >= 0) {
                rc = mds_sys_barrier(dfd, 1);
                close(dfd);
            }
        }
        if (rc == MDS_OK) {
            st->dirty_bytes_est = 0;
            st->persist_count++;
        } else {
            h->flags |= MDS_HDR_DIRTY;
            mds_update_meta_crcs(st);
        }
    }

    mds_rwlock_wunlock(&st->store_lock);
    return rc;
}

void mds_persist_plan_init(mds_persist_plan_t* p)
{
    if (!p)
        return;
    memset(p, 0, sizeof(*p));
    p->meta_fd = -1;
    p->dir_fd = -1;
}

void mds_persist_plan_free(mds_persist_plan_t* p)
{
    if (!p)
        return;
    for (uint32_t i = 0; i < p->ndata_fds; i++) {
        if (p->data_fds && p->data_fds[i] >= 0) {
            close(p->data_fds[i]);
            p->data_fds[i] = -1;
        }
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

int mds_store_persist_prep(mds_store_t* st, mds_persist_plan_t* p)
{
    if (!st || !p)
        return MDS_ERR_INVALID;
    mds_persist_plan_init(p);
    if (st->read_only)
        return MDS_ERR_RDONLY;
    if (!st->is_disk || st->closed)
        return MDS_OK;

    p->st = st;
    p->start_gen = atomic_load_explicit(&st->write_gen, memory_order_acquire);
    mds_meta_hdr_t* h = (mds_meta_hdr_t*)(void*)st->meta_base;
    mds_slab_info_t* si = mds_slab_table(st);
    mds_part_entry_t* pe = mds_part_table(st);
    int rc = MDS_OK;

    pthread_mutex_lock(&st->cache_mu);
    uint32_t dirty_cnt = 0u;
    for (uint32_t s = 0; s < h->slab_count; s++) {
        if ((si[s].flags & MDS_SLAB_LIVE) != 0 && (si[s].flags & MDS_SLAB_DIRTY) != 0)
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
            mds_persist_plan_init(p);
            return MDS_ERR_OOM;
        }
        for (uint32_t i = 0; i < dirty_cnt; i++)
            p->data_fds[i] = -1;
        uint32_t n = 0u;
        for (uint32_t s = 0; s < h->slab_count && n < dirty_cnt; s++) {
            if ((si[s].flags & MDS_SLAB_LIVE) == 0 || (si[s].flags & MDS_SLAB_DIRTY) == 0)
                continue;
            rc = mds_slab_ensure_mapped_locked(st, s, 1);
            if (rc != MDS_OK)
                break;
            mds_slab_rt_t* rt = &st->slabs[s];
            uint32_t sc = 0u;
            for (uint32_t pid = 0; pid < h->part_count; pid++) {
                if ((pe[pid].flags & MDS_PART_FREE) != 0)
                    continue;
                if (MDS_UNPACK_SLAB_ID(pe[pid].slab_slot) != s)
                    continue;
                uint32_t slot = MDS_UNPACK_SLOT_IDX(pe[pid].slab_slot);
                size_t off = (size_t)slot * st->part_size;
                if ((pe[pid].flags & MDS_PART_DIRTY) != 0)
                    pe[pid].data_crc32c = mds_crc32c(rt->base + off, st->part_size);
                sc = mds_crc32c_update(sc, &pe[pid].data_crc32c, sizeof(uint32_t));
            }
            int dfd = fcntl(rt->fd, F_DUPFD_CLOEXEC, 0);
            if (dfd < 0) {
                rc = MDS_ERR_IO;
                break;
            }
            p->slab_ids[n] = s;
            p->slab_crcs[n] = sc;
            p->data_fds[n] = dfd;
            n++;
        }
        p->nslabs = n;
        p->ndata_fds = n;
    }
    pthread_mutex_unlock(&st->cache_mu);
    if (rc != MDS_OK)
        mds_persist_plan_free(p);
    return rc;
}

int mds_store_persist_sync_data(mds_persist_plan_t* p, int full)
{
    if (!p)
        return MDS_OK;
    int rc = MDS_OK;
    for (uint32_t i = 0; i < p->ndata_fds; i++) {
        int fd = p->data_fds[i];
        if (fd < 0)
            continue;
        if (rc == MDS_OK)
            rc = mds_sys_barrier(fd, full);
        close(fd);
        p->data_fds[i] = -1;
    }
    return rc;
}

int mds_store_persist_commit_meta(mds_persist_plan_t* p, int full, int* out_clean)
{
    if (out_clean)
        *out_clean = 1;
    if (!p || !p->st || !p->st->is_disk || p->st->closed)
        return MDS_OK;
    mds_store_t* st = p->st;
    mds_meta_hdr_t* h = (mds_meta_hdr_t*)(void*)st->meta_base;
    mds_slab_info_t* si = mds_slab_table(st);
    mds_part_entry_t* pe = mds_part_table(st);

    pthread_mutex_lock(&st->cache_mu);
    for (uint32_t i = 0; i < p->nslabs; i++) {
        uint32_t s = p->slab_ids[i];
        if (s >= h->slab_count || (si[s].flags & MDS_SLAB_LIVE) == 0)
            continue;
        int still_dirty = 0;
        uint32_t sc = 0u;
        for (uint32_t pid = 0; pid < h->part_count; pid++) {
            if ((pe[pid].flags & MDS_PART_FREE) != 0 || MDS_UNPACK_SLAB_ID(pe[pid].slab_slot) != s)
                continue;
            if ((pe[pid].flags & MDS_PART_DIRTY) != 0) {
                if (pe[pid].dirty_gen <= p->start_gen)
                    pe[pid].flags &= ~MDS_PART_DIRTY;
                else
                    still_dirty = 1;
            }
            sc = mds_crc32c_update(sc, &pe[pid].data_crc32c, sizeof(uint32_t));
        }
        if (!still_dirty) {
            si[s].slab_crc32c = sc;
            si[s].flags &= ~MDS_SLAB_DIRTY;
        }
    }
    pthread_mutex_unlock(&st->cache_mu);

    uint64_t cur_gen = atomic_load_explicit(&st->write_gen, memory_order_acquire);
    int all_clean = (cur_gen == p->start_gen);
    if (out_clean)
        *out_clean = all_clean;
    if (all_clean) {
        h->clean_gen++;
        h->flags &= ~MDS_HDR_DIRTY;
        st->dirty_bytes_est = 0;
    }
    mds_update_meta_crcs(st);
    st->persist_count++;

    p->meta_fd = fcntl(st->meta_fd, F_DUPFD_CLOEXEC, 0);
    if (p->meta_fd < 0)
        return MDS_ERR_IO;
    if (full && st->dir_path) {
        p->dir_fd = open(st->dir_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    }
    return MDS_OK;
}

int mds_store_persist_sync_meta(mds_persist_plan_t* p, int full)
{
    if (!p)
        return MDS_OK;
    int rc = MDS_OK;
    if (p->meta_fd >= 0) {
        rc = mds_sys_barrier(p->meta_fd, full);
        close(p->meta_fd);
        p->meta_fd = -1;
    }
    if (p->dir_fd >= 0) {
        if (rc == MDS_OK)
            rc = mds_sys_barrier(p->dir_fd, 1);
        close(p->dir_fd);
        p->dir_fd = -1;
    }
    return rc;
}

int mds_store_verify(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (!mds_rwlock_try_rlock(&st->store_lock))
        return MDS_ERR_BUSY;

    mds_meta_hdr_t* h = (mds_meta_hdr_t*)(void*)st->meta_base;
    int rc = MDS_OK;
    if ((h->flags & MDS_HDR_DIRTY) == 0)
        rc = mds_verify_meta_crcs(st);

    if (rc == MDS_OK)
        rc = mds_verify_part_crcs(st, 1);

    mds_rwlock_runlock(&st->store_lock);
    return rc;
}

void mds_store_evict_cold(mds_store_t* st)
{
    if (!st)
        return;
    if (!mds_rwlock_try_rlock(&st->store_lock))
        return;
    const mds_meta_hdr_t* h = (const mds_meta_hdr_t*)(const void*)st->meta_base;
    pthread_mutex_lock(&st->cache_mu);
    for (uint32_t s = 0; s < h->slab_count; s++) {
        mds_slab_rt_t* rt = &st->slabs[s];
        if (!rt->is_mapped || rt->is_heap || mds_slab_pin_sum(rt) > 0u)
            continue;
        if (st->is_disk) {
            mds_sys_bg_writeback(rt->fd, rt->base, 0, rt->mapped_bytes);
            st->bg_hints++;
        }
        mds_sys_evict_cold(rt->base, rt->mapped_bytes, st->is_disk, 1);
    }
    pthread_mutex_unlock(&st->cache_mu);
    mds_rwlock_runlock(&st->store_lock);
}

int mds_store_compact(mds_store_t* st)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (st->read_only)
        return MDS_ERR_RDONLY;
    if (!mds_rwlock_try_wlock(&st->store_lock))
        return MDS_ERR_BUSY;

    mds_meta_hdr_t* h = (mds_meta_hdr_t*)(void*)st->meta_base;
    mds_slab_info_t* si = mds_slab_table(st);
    mds_part_entry_t* pe = mds_part_table(st);
    uint32_t sc = h->slab_count;
    uint32_t pc = h->part_count;
    uint32_t psize = st->part_size;
    size_t max_bytes = 0u;
    uint32_t need_close_cap = 0u;
    for (uint32_t s = 0; s < sc; s++) {
        if ((si[s].flags & MDS_SLAB_LIVE) == 0 || si[s].live_slots == si[s].committed_slots)
            continue;
        size_t nb = (size_t)si[s].live_slots * psize;
        if (nb > max_bytes)
            max_bytes = nb;
        need_close_cap++;
    }
    if (need_close_cap == 0u) {
        mds_rwlock_wunlock(&st->store_lock);
        return MDS_OK;
    }
    const int is_disk = st->is_disk ? 1 : 0;
    uint8_t* tmp = is_disk ? NULL : (uint8_t*)malloc(max_bytes ? max_bytes : 1u);
    int* close_fds = (int*)malloc((size_t)need_close_cap * sizeof(int));
    if ((!is_disk && !tmp) || !close_fds) {
        free(tmp);
        free(close_fds);
        mds_rwlock_wunlock(&st->store_lock);
        return MDS_ERR_OOM;
    }
    uint32_t n_close = 0u;
    int rc = MDS_OK;

    pthread_mutex_lock(&st->cache_mu);
    for (uint32_t s = 0; s < sc; s++) {
        if ((si[s].flags & MDS_SLAB_LIVE) == 0)
            continue;
        if (si[s].live_slots == si[s].committed_slots)
            continue;
        rc = mds_slab_ensure_mapped_locked(st, s, 0);
        if (rc != MDS_OK)
            break;
        mds_slab_rt_t* rt = &st->slabs[s];
        if (mds_slab_pin_sum(rt) > 0u) {
            rc = MDS_ERR_BUSY;
            break;
        }
        size_t new_bytes = (size_t)si[s].live_slots * psize;

        if (is_disk) {
            char spath[PATH_MAX], tpath[PATH_MAX];
            rc = mds_slab_path(st->dir_path, s, spath);
            int n = snprintf(tpath, PATH_MAX, "%s/s%08x.compact", st->dir_path, s);
            if (rc != MDS_OK || n <= 0 || (size_t)n >= PATH_MAX) {
                rc = MDS_ERR_INVALID;
                break;
            }
            // Direct mmap-to-mmap slab compaction (zero temp heap buffer, zero pwrite)
            int tfd = open(tpath, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
            if (tfd < 0) {
                rc = MDS_ERR_IO;
                break;
            }
            if (new_bytes > 0u) {
                rc = mds_sys_prealloc_extend(tfd, 0u, new_bytes);
                if (rc == MDS_OK) {
                    void* dst_mb = mmap(NULL, new_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, tfd, 0);
                    if (dst_mb == MAP_FAILED) {
                        rc = MDS_ERR_IO;
                    } else {
                        uint8_t* dst = (uint8_t*)dst_mb;
                        uint32_t dst_slot = 0u;
                        for (uint32_t p = 0; p < pc; p++) {
                            const mds_part_entry_t* e = &pe[p];
                            if ((e->flags & MDS_PART_FREE) != 0)
                                continue;
                            if (MDS_UNPACK_SLAB_ID(e->slab_slot) != s)
                                continue;
                            uint32_t src_slot = MDS_UNPACK_SLOT_IDX(e->slab_slot);
                            memcpy(dst + (size_t)dst_slot * psize, rt->base + (size_t)src_slot * psize, psize);
                            dst_slot++;
                        }
                        mds_sys_evict_cold(dst_mb, new_bytes, 1, 0);
                        (void)munmap(dst_mb, new_bytes);
                    }
                }
            }
            if (close(tfd) != 0 && rc == MDS_OK)
                rc = MDS_ERR_IO;
            if (rc != MDS_OK) {
                (void)unlink(tpath);
                break;
            }
            atomic_store_explicit(&rt->base_atomic, NULL, memory_order_relaxed);
            atomic_thread_fence(memory_order_seq_cst);
            if (mds_slab_pin_sum(rt) > 0u) {
                atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
                (void)unlink(tpath);
                rc = MDS_ERR_BUSY;
                break;
            }
            if (rename(tpath, spath) != 0) {
                atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
                (void)unlink(tpath);
                rc = MDS_ERR_IO;
                break;
            }
            mds_sys_unmap(rt->base, rt->reserved_bytes);
            if (rt->fd >= 0 && n_close < need_close_cap)
                close_fds[n_close++] = rt->fd;
            mds_mapped_sub(st, rt->mapped_bytes);
            st->mapped_slab_count--;
            rt->base = NULL;
            rt->fd = -1;
            rt->is_mapped = 0;
            rt->mapped_bytes = 0;
            atomic_store_explicit(&rt->ro_map, 0u, memory_order_relaxed);
        } else {
            uint32_t dst_slot = 0u;
            for (uint32_t p = 0; p < pc; p++) {
                const mds_part_entry_t* e = &pe[p];
                if ((e->flags & MDS_PART_FREE) != 0)
                    continue;
                if (MDS_UNPACK_SLAB_ID(e->slab_slot) != s)
                    continue;
                uint32_t src_slot = MDS_UNPACK_SLOT_IDX(e->slab_slot);
                memcpy(tmp + (size_t)dst_slot * psize, rt->base + (size_t)src_slot * psize, psize);
                dst_slot++;
            }
            atomic_store_explicit(&rt->base_atomic, NULL, memory_order_relaxed);
            atomic_thread_fence(memory_order_seq_cst);
            if (mds_slab_pin_sum(rt) > 0u) {
                atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
                rc = MDS_ERR_BUSY;
                break;
            }
            if (new_bytes > 0)
                memcpy(rt->base, tmp, new_bytes);
            if (rt->mapped_bytes > new_bytes) {
                size_t tail = rt->mapped_bytes - new_bytes;
                if (rt->is_heap)
                    memset(rt->base + new_bytes, 0, tail);
                else
                    mds_sys_zero_anon(rt->base + new_bytes, tail);
                mds_mapped_sub(st, tail);
                rt->mapped_bytes = new_bytes;
            }
            atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
        }
        // Update live partition slot mappings and invalidate stale free-list entries for this slab
        uint32_t wslot = 0u;
        for (uint32_t p = 0; p < pc; p++) {
            mds_part_entry_t* e = &pe[p];
            if ((e->flags & MDS_PART_FREE) != 0) {
                if (e->slab_slot != MDS_INVALID_ID && MDS_UNPACK_SLAB_ID(e->slab_slot) == s)
                    e->slab_slot = MDS_INVALID_ID;
                continue;
            }
            if (MDS_UNPACK_SLAB_ID(e->slab_slot) != s)
                continue;
            e->slab_slot = MDS_PACK_SLAB_SLOT(s, wslot++);
            e->flags |= MDS_PART_DIRTY;
            e->dirty_gen = atomic_fetch_add_explicit(&st->write_gen, 1u, memory_order_relaxed) + 1u;
        }
        si[s].committed_bytes = (uint32_t)new_bytes;
        si[s].committed_slots = wslot;
        si[s].live_slots = wslot;
        si[s].flags |= MDS_SLAB_DIRTY;
        mds_store_mark_meta_dirty(st);
    }
    pthread_mutex_unlock(&st->cache_mu);
    mds_rwlock_wunlock(&st->store_lock);
    for (uint32_t i = 0; i < n_close; i++)
        close(close_fds[i]);
    free(close_fds);
    free(tmp);
    return rc;
}

uint64_t mds_store_disk_bytes(const mds_store_t* st)
{
    if (!st || !st->is_disk || !st->meta_base)
        return 0u;
    const mds_meta_hdr_t* h = (const mds_meta_hdr_t*)(const void*)st->meta_base;
    const mds_slab_info_t* si = mds_slab_table_const(st);
    uint64_t disk = st->meta_committed;
    uint32_t sc = h->slab_count;
    for (uint32_t s = 0; s < sc; s++) {
        if ((si[s].flags & MDS_SLAB_LIVE) != 0)
            disk += si[s].committed_bytes;
    }
    return disk;
}

void mds_store_stats(mds_store_t* st, mds_stats_t* out)
{
    if (!st || !out)
        return;
    memset(out, 0, sizeof(*out));
    const mds_meta_hdr_t* h = (const mds_meta_hdr_t*)(const void*)st->meta_base;
    const mds_slab_info_t* si = mds_slab_table_const(st);
    const mds_part_entry_t* pe = mds_part_table_const(st);
    uint32_t pc = h->part_count;
    uint32_t sc = h->slab_count;

    out->partition_size = st->part_size;
    out->max_resident_bytes = st->max_resident_bytes;
    out->part_count = pc;
    out->slab_count = sc;
    out->bg_hints = st->bg_hints;
    out->persist_count = st->persist_count;
    out->is_disk = st->is_disk;
    out->read_only = st->read_only;

    uint32_t live = 0u;
    uint32_t dirty = 0u;
    for (uint32_t p = 0; p < pc; p++) {
        uint32_t fl = pe[p].flags;
        if ((fl & MDS_PART_FREE) == 0) {
            live++;
            if ((fl & MDS_PART_DIRTY) != 0)
                dirty++;
        }
    }
    out->live_parts = live;
    out->dirty_parts = dirty;

    uint64_t disk = st->is_disk ? st->meta_committed : 0u;
    uint64_t res = 0u;
    if (!st->meta_is_heap)
        res += mds_sys_resident_bytes(st->meta_fd, st->meta_base, st->meta_committed, st->is_disk);
    else
        res += st->meta_committed;

    uint8_t any_mmap = st->is_disk ? 1u : 0u;
    pthread_mutex_lock(&st->cache_mu);
    out->mapped_slabs = st->mapped_slab_count;
    out->mapped_bytes = st->mapped_bytes_total + st->meta_committed;
    for (uint32_t s = 0; s < sc; s++) {
        if ((si[s].flags & MDS_SLAB_LIVE) != 0 && st->is_disk)
            disk += si[s].committed_bytes;
        const mds_slab_rt_t* rt = &st->slabs[s];
        if (rt->is_mapped && rt->base) {
            if (rt->is_heap) {
                res += rt->mapped_bytes;
            } else {
                any_mmap = 1u;
                res += mds_sys_resident_bytes(rt->fd, rt->base, rt->mapped_bytes, st->is_disk);
            }
        }
    }
    pthread_mutex_unlock(&st->cache_mu);

    out->resident_bytes = res;
    out->disk_bytes = disk;
    out->using_mmap = any_mmap;
}

mds_budget_t* mds_budget_create(uint64_t limit_bytes)
{
    mds_budget_t* b = (mds_budget_t*)calloc(1, sizeof(*b));
    if (!b)
        return NULL;
    b->stores = (mds_store_t**)calloc(16u, sizeof(*b->stores));
    if (!b->stores) {
        free(b);
        return NULL;
    }
    b->cap = 16u;
    atomic_init(&b->mapped_bytes, 0u);
    b->limit_bytes = limit_bytes ? limit_bytes : MDS_DEFAULT_MAX_RESIDENT;
    pthread_mutex_init(&b->mu, NULL);
    return b;
}

void mds_budget_destroy(mds_budget_t* budget)
{
    if (!budget)
        return;
    pthread_mutex_destroy(&budget->mu);
    free(budget->stores);
    free(budget);
}

int mds_store_attach_budget(mds_store_t* st, mds_budget_t* budget)
{
    if (!st || !budget)
        return MDS_ERR_INVALID;
    pthread_mutex_lock(&st->cache_mu);
    if (st->budget == budget) {
        pthread_mutex_unlock(&st->cache_mu);
        return MDS_OK;
    }
    // Pre-reserve destination slot before detaching old budget so OOM leaves old budget intact
    pthread_mutex_lock(&budget->mu);
    if (budget->count == budget->cap) {
        uint32_t ncap = budget->cap ? budget->cap * 2u : 16u;
        mds_store_t** ns = (mds_store_t**)realloc(budget->stores, (size_t)ncap * sizeof(*ns));
        if (!ns) {
            pthread_mutex_unlock(&budget->mu);
            pthread_mutex_unlock(&st->cache_mu);
            return MDS_ERR_OOM;
        }
        budget->stores = ns;
        budget->cap = ncap;
    }
    pthread_mutex_unlock(&budget->mu);

    uint64_t mapped = st->mapped_bytes_total;
    if (st->budget) {
        mds_budget_t* old = st->budget;
        pthread_mutex_lock(&old->mu);
        for (uint32_t i = 0u; i < old->count; i++) {
            if (old->stores[i] == st) {
                old->stores[i] = old->stores[--old->count];
                break;
            }
        }
        if (mapped > 0u) {
            uint64_t cur = atomic_load_explicit(&old->mapped_bytes, memory_order_relaxed);
            while (cur > 0u) {
                uint64_t next = (cur >= mapped) ? (cur - mapped) : 0u;
                if (atomic_compare_exchange_weak_explicit(
                        &old->mapped_bytes, &cur, next, memory_order_relaxed, memory_order_relaxed))
                    break;
            }
        }
        st->budget = NULL;
        pthread_mutex_unlock(&old->mu);
    }
    pthread_mutex_lock(&budget->mu);
    if (budget->count >= budget->cap) {
        uint32_t ncap = budget->cap ? budget->cap * 2u : 16u;
        mds_store_t** ns = (mds_store_t**)realloc(budget->stores, (size_t)ncap * sizeof(*ns));
        if (!ns) {
            pthread_mutex_unlock(&budget->mu);
            pthread_mutex_unlock(&st->cache_mu);
            return MDS_ERR_OOM;
        }
        budget->stores = ns;
        budget->cap = ncap;
    }
    budget->stores[budget->count++] = st;
    st->budget = budget;
    if (mapped > 0u)
        atomic_fetch_add_explicit(&budget->mapped_bytes, mapped, memory_order_relaxed);
    pthread_mutex_unlock(&budget->mu);
    pthread_mutex_unlock(&st->cache_mu);
    return MDS_OK;
}

uint64_t mds_budget_mapped_bytes(const mds_budget_t* budget)
{
    if (!budget)
        return 0u;
    return atomic_load_explicit(&budget->mapped_bytes, memory_order_relaxed);
}

void mds_store_set_sequential(mds_store_t* st, int sequential)
{
    if (!st)
        return;
    st->sequential_hint = sequential ? 1u : 0u;
}

void mds_store_evict_slab(mds_store_t* st, uint32_t slab_id)
{
    if (!st || !st->is_disk || st->closed)
        return;
    if (pthread_mutex_trylock(&st->cache_mu) != 0)
        return;
    mds_meta_hdr_t* h = (mds_meta_hdr_t*)(void*)st->meta_base;
    if (slab_id < h->slab_count) {
        mds_slab_rt_t* rt = &st->slabs[slab_id];
        if (rt->is_mapped && mds_slab_pin_sum(rt) == 0u) {
            mds_slab_info_t* si = mds_slab_table(st);
            atomic_store_explicit(&rt->base_atomic, NULL, memory_order_relaxed);
            atomic_thread_fence(memory_order_seq_cst);
            if (mds_slab_pin_sum(rt) > 0u) {
                atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
            } else {
                if ((si[slab_id].flags & MDS_SLAB_DIRTY) != 0) {
                    mds_sys_bg_writeback(rt->fd, rt->base, 0, rt->mapped_bytes);
                    st->bg_hints++;
                }
                mds_sys_evict_cold(rt->base, rt->mapped_bytes, 1, 0);
                mds_sys_unmap(rt->base, rt->reserved_bytes);
                if (rt->fd >= 0)
                    close(rt->fd);
                mds_mapped_sub(st, rt->mapped_bytes);
                st->mapped_slab_count--;
                rt->base = NULL;
                rt->fd = -1;
                rt->reserved_bytes = 0;
                rt->mapped_bytes = 0;
                rt->is_mapped = 0;
                atomic_store_explicit(&rt->ro_map, 0u, memory_order_relaxed);
            }
        }
    }
    pthread_mutex_unlock(&st->cache_mu);
}

int mds_store_promote_if_heap(mds_store_t* st)
{
    if (!st || st->is_disk || st->closed)
        return MDS_OK;
    pthread_mutex_lock(&st->cache_mu);
    if (st->meta_is_heap) {
        uint8_t* mb = (uint8_t*)mds_sys_map_anon_reserve(st->meta_committed, st->meta_reserved);
        if (!mb) {
            pthread_mutex_unlock(&st->cache_mu);
            return MDS_ERR_OOM;
        }
        memcpy(mb, st->meta_base, st->meta_committed);
        free(st->meta_base);
        st->meta_base = mb;
        st->meta_is_heap = 0;
    }
    const mds_meta_hdr_t* h = (const mds_meta_hdr_t*)(const void*)st->meta_base;
    if (h->slab_count > 0u && st->slabs && st->slabs[0].is_mapped && st->slabs[0].is_heap) {
        mds_slab_rt_t* rt = &st->slabs[0];
        atomic_store_explicit(&rt->base_atomic, NULL, memory_order_relaxed);
        atomic_thread_fence(memory_order_seq_cst);
        if (mds_slab_pin_sum(rt) > 0u) {
            atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
            pthread_mutex_unlock(&st->cache_mu);
            return MDS_ERR_BUSY;
        }
        size_t bytes = rt->mapped_bytes;
        uint8_t* ab = (uint8_t*)mds_sys_map_anon_reserve(bytes, MDS_SLAB_BYTES);
        if (!ab) {
            atomic_store_explicit(&rt->base_atomic, rt->base, memory_order_release);
            pthread_mutex_unlock(&st->cache_mu);
            return MDS_ERR_OOM;
        }
        memcpy(ab, rt->base, bytes);
        free(rt->base);
        rt->base = ab;
        rt->reserved_bytes = MDS_SLAB_BYTES;
        rt->is_heap = 0;
        atomic_store_explicit(&rt->base_atomic, ab, memory_order_release);
    }
    pthread_mutex_unlock(&st->cache_mu);
    return MDS_OK;
}

uint32_t mds_part_slab_id(const mds_store_t* st, uint32_t part_id)
{
    if (!st || st->closed)
        return MDS_INVALID_ID;
    const mds_meta_hdr_t* h = (const mds_meta_hdr_t*)(const void*)st->meta_base;
    if (part_id >= h->part_count)
        return MDS_INVALID_ID;
    const mds_part_entry_t* pe = &mds_part_table_const(st)[part_id];
    if ((pe->flags & MDS_PART_FREE) != 0)
        return MDS_INVALID_ID;
    return MDS_UNPACK_SLAB_ID(pe->slab_slot);
}
