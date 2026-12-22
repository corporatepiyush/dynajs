#ifndef DDDS_SYS_H
#define DDDS_SYS_H


#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

// On-disk format constants (fixed 4 KiB internal page size, little-endian ABI across macOS, Linux & FreeBSD)
#define DDDS_MAGIC "DYNAMDS1"
#define DDDS_FORMAT_VERSION 2u
#define DDDS_ENDIAN_TAG 0x01020304u
#define DDDS_PAGE_SIZE 4096u
#define DDDS_MIN_PART_SIZE (64u * 1024u)
#define DDDS_MAX_PART_SIZE (64u * 1024u * 1024u)
#define DDDS_DEFAULT_PART_SIZE DDDS_MIN_PART_SIZE
#define DDDS_MIN_META_PART_SIZE (16u * 1024u)
#define DDDS_MAX_META_PART_SIZE (16u * 1024u * 1024u)
#define DDDS_DEFAULT_META_PART_SIZE DDDS_MIN_META_PART_SIZE
#define DDDS_SLAB_BYTES (64u * 1024u * 1024u)
#define DDDS_HEAP_PROMOTE_BYTES (64u * 1024u)
#define DDDS_DEFAULT_MAX_RESIDENT (256ull * 1024ull * 1024ull)
#define DDDS_MAX_OPEN_SLABS 256u
#define DDDS_INVALID_ID 0xFFFFFFFFu

// Partitioned meta.mds block directory tags (top 4 bits = kind, low 28 bits = logical seq)
#define DDDS_MBLK_FREE 0u
#define DDDS_MBLK_SLAB 1u
#define DDDS_MBLK_PART 2u
#define DDDS_MBLK_IDX 3u
#define DDDS_MBLK_DIR 4u
#define DDDS_MBLK_KIND_SHIFT 28u
#define DDDS_MBLK_SEQ_MASK ((1u << 28u) - 1u)
#define DDDS_MBLK_DIR_MAGIC 0x4D444452u

// Standard 64-byte per-data-partition metadata header magic
#define DDDS_DPART_MAGIC 0x4D445048u

// Meta header flags
#define DDDS_HDR_DIRTY (1u << 0)
#define DDDS_HDR_HAS_L0 (1u << 1)

// Slab info flags
#define DDDS_SLAB_LIVE (1u << 0)
#define DDDS_SLAB_SEALED (1u << 1)
#define DDDS_SLAB_DIRTY (1u << 2)

// Partition entry flags
#define DDDS_PART_ACTIVE (1u << 0)
#define DDDS_PART_SEALED (1u << 1)
#define DDDS_PART_L0 (1u << 2)
#define DDDS_PART_DIRTY (1u << 3)
#define DDDS_PART_FREE (1u << 4)
#define DDDS_PART_HAS_BLOOM (1u << 5)

// Bit-packed slab_slot helpers (up to 1024 slots of 16 KiB per 16 MiB slab; up to 4M slabs = 64 TiB)
#define DDDS_SLAB_SLOT_SHIFT 10u
#define DDDS_SLAB_SLOT_MASK ((1u << DDDS_SLAB_SLOT_SHIFT) - 1u)
#define DDDS_PACK_SLAB_SLOT(slab_id, slot_idx) \
    (((uint32_t)(slab_id) << DDDS_SLAB_SLOT_SHIFT) | ((uint32_t)(slot_idx) & DDDS_SLAB_SLOT_MASK))
#define DDDS_UNPACK_SLAB_ID(slab_slot) ((uint32_t)(slab_slot) >> DDDS_SLAB_SLOT_SHIFT)
#define DDDS_UNPACK_SLOT_IDX(slab_slot) ((uint32_t)(slab_slot) & DDDS_SLAB_SLOT_MASK)

typedef enum {
    DDDS_KIND_NONE = 0,
    DDDS_KIND_BLOOM = 1,
    DDDS_KIND_CMS = 2,
    DDDS_KIND_HLL = 3,
    DDDS_KIND_CUCKOO = 4,
    DDDS_KIND_BITSET = 5,
    DDDS_KIND_FENWICK = 6,
    DDDS_KIND_SEGTREE = 7,
    DDDS_KIND_UNIONFIND = 8,
    DDDS_KIND_CSRGRAPH = 9,
    DDDS_KIND_BKDTREE = 10,
    DDDS_KIND_KDTREE = 11,
    DDDS_KIND_SUFFIXARRAY = 12,
    DDDS_KIND_RSTARTREE = 13,
    DDDS_KIND_RANGESET = 14,
    DDDS_KIND_TDIGEST = 15,
    DDDS_KIND_BTREE = 16,
    DDDS_KIND_SORTEDSET = 17,
    DDDS_KIND_SORTEDMAP = 18,
    DDDS_KIND_RBTREE = 19,
    DDDS_KIND_WBTREE = 20,
    DDDS_KIND_SKIPLIST = 21,
    DDDS_KIND_ORDEREDMAP = 22,
    DDDS_KIND_RANGEMAP = 23,
    DDDS_KIND_INTERVALTREE = 24,
    DDDS_KIND_ZSET = 25,
    DDDS_KIND_LRU = 26,
    DDDS_KIND_MULTISET = 27,
    DDDS_KIND_MULTIMAP = 28,
    DDDS_KIND_BIMAP = 29,
    DDDS_KIND_TABLE = 30,
    DDDS_KIND_CONSISTENTHASH = 31,
    DDDS_KIND_TOPK = 32,
    DDDS_KIND_DEQUE = 33,
    DDDS_KIND_RINGBUFFER = 34,
    DDDS_KIND_LIST = 35,
    DDDS_KIND_HEAP = 36,
    DDDS_KIND_MINMAXHEAP = 37,
    DDDS_KIND_INDEXEDHEAP = 38,
    DDDS_KIND_ROARING = 39,
    DDDS_KIND_GRAPH = 40,
    DDDS_KIND_TRIE = 41,
    DDDS_KIND_PATRICIA = 42,
    DDDS_KIND_XARRAY = 43,
    DDDS_KIND_INTERNER = 44,
    DDDS_KIND_INVERTEDINDEX = 45,
    DDDS_KIND_SYNTAXTREE = 46,
    DDDS_KIND_DOC_STORE = 47,
    DDDS_KIND_DOC_ID = 48,
    DDDS_KIND_DOC_INDEX = 49,
    DDDS_KIND_DOC_VEC = 50,
    DDDS_KIND_DOC_FTS = 51,
    DDDS_KIND_MAX = 52
} ddds_kind_t;

typedef enum {
    DDDS_OK = 0,
    DDDS_ERR_OOM = -1,
    DDDS_ERR_IO = -2,
    DDDS_ERR_CORRUPT = -3,
    DDDS_ERR_DIRTY = -4,
    DDDS_ERR_LOCKED = -5,
    DDDS_ERR_RDONLY = -6,
    DDDS_ERR_INVALID = -7,
    DDDS_ERR_NOTFOUND = -8,
    DDDS_ERR_BUSY = -9,
    DDDS_ERR_FULL = -10,
    DDDS_ERR_TYPE = -11,
    DDDS_ERR_CLOSED = -12
} ddds_err_t;

typedef struct {
    const char* path;
    uint32_t partition_size;
    uint32_t meta_partition_size;
    uint64_t max_resident_bytes;
    uint8_t read_only;
    uint8_t preload;
} ddds_opts_t;

typedef struct {
    uint64_t partition_size;
    uint64_t meta_partition_size;
    uint64_t max_resident_bytes;
    uint64_t part_count;
    uint64_t meta_part_count;
    uint64_t live_parts;
    uint64_t dirty_parts;
    uint64_t slab_count;
    uint64_t mapped_slabs;
    uint64_t mapped_bytes;
    uint64_t resident_bytes;
    uint64_t disk_bytes;
    uint64_t bg_hints;
    uint64_t persist_count;
    uint8_t is_disk;
    uint8_t read_only;
    uint8_t using_mmap;
} ddds_stats_t;

// Superblock slot inside Meta Partition 0 (Slot A at 0..4095, Slot B at 4096..8191; exact 4096 bytes)
typedef struct {
    uint8_t magic[8];
    uint32_t format_version;
    uint32_t ds_kind;
    uint32_t endian_tag;
    uint32_t internal_page_size;
    uint32_t partition_size;
    uint32_t meta_partition_size;
    uint32_t slab_bytes;
    uint32_t flags;
    uint32_t header_crc32c;
    uint32_t active_slot;
    uint64_t clean_gen;
    uint64_t routing_bytes;
    uint32_t slab_count;
    uint32_t slab_cap;
    uint32_t part_count;
    uint32_t part_cap;
    uint32_t meta_blk_count;
    uint32_t dir_ent_count;
    uint32_t idx_blk_count;
    uint32_t dir_crc32c;
    uint32_t free_part_head;
    uint32_t dir_ext_head;
    uint32_t reserved[6];
    uint8_t smeta[256];
    uint8_t reserved_pad[4096 - 128 - 256];
} ddds_meta_hdr_t;

_Static_assert(sizeof(ddds_meta_hdr_t) == 4096, "ddds_meta_hdr_t must be 4096 bytes");
_Static_assert(offsetof(ddds_meta_hdr_t, smeta) == 128, "ddds_meta_hdr_t.smeta must be at offset 128");

// Partitioned meta.mds block directory entry (16 bytes; maps SLAB/PART/IDX/DIR blocks + CRC32C)
typedef struct {
    uint32_t kind_seq;
    uint32_t phys_blk;
    uint32_t crc32c;
    uint32_t used_len;
} ddds_mblk_ent_t;

_Static_assert(sizeof(ddds_mblk_ent_t) == 16, "ddds_mblk_ent_t must be 16 bytes");

typedef struct {
    uint32_t magic;
    uint32_t next_dir_blk;
    uint32_t count;
    uint32_t reserved0;
} ddds_mblk_dir_hdr_t;

_Static_assert(sizeof(ddds_mblk_dir_hdr_t) == 16, "ddds_mblk_dir_hdr_t must be 16 bytes");

// Self-describing 64-byte per-data-partition metadata header (offset 0 of partitioned data pages)
typedef struct {
    uint32_t magic;
    uint32_t part_id;
    uint32_t ds_kind;
    uint32_t flags;
    uint32_t item_count;
    uint32_t used_bytes;
    uint64_t dirty_gen;
    uint64_t key_lo;
    uint64_t key_hi;
    uint64_t bloom64;
    uint64_t aux;
} ddds_dpart_hdr_t;

_Static_assert(sizeof(ddds_dpart_hdr_t) == 64, "ddds_dpart_hdr_t must be 64 bytes");

// Per-slab physical file info stored inside meta.mds (exact 32 bytes)
typedef struct {
    uint32_t slab_id;
    uint32_t committed_bytes;
    uint32_t committed_slots;
    uint32_t live_slots;
    uint32_t flags;
    uint32_t slab_crc32c;
    uint64_t dirty_gen;
} ddds_slab_info_t;

_Static_assert(sizeof(ddds_slab_info_t) == 32, "ddds_slab_info_t must be 32 bytes");

// Per-partition metadata index entry stored inside meta.mds (exact 64 bytes = 1 cache line)
typedef struct {
    uint32_t part_id;
    uint32_t slab_slot;
    uint32_t flags;
    uint32_t item_count;
    uint32_t used_bytes;
    uint32_t data_crc32c;
    uint64_t dirty_gen;
    uint64_t bloom64;
    uint64_t key_lo;
    uint64_t key_hi;
    uint64_t aux;
} ddds_part_entry_t;

_Static_assert(sizeof(ddds_part_entry_t) == 64, "ddds_part_entry_t must be 64 bytes");

// Atomic RW-lock (bits 0..29 = active readers, bit 30 = writer, bit 31 = closed)
#define DDDS_RW_WRITE (1u << 30)
#define DDDS_RW_CLOSED (1u << 31)
#define DDDS_RW_RMASK ((1u << 30) - 1u)

typedef struct {
    _Atomic uint32_t state;
} ddds_rwlock_t;

static inline void ddds_rwlock_init(ddds_rwlock_t* lk)
{
    atomic_init(&lk->state, 0u);
}

static inline int ddds_rwlock_try_rlock(ddds_rwlock_t* lk)
{
    uint32_t s = atomic_load_explicit(&lk->state, memory_order_relaxed);
    for (;;) {
        if ((s & (DDDS_RW_WRITE | DDDS_RW_CLOSED)) != 0 || (s & DDDS_RW_RMASK) >= DDDS_RW_RMASK)
            return 0;
        if (atomic_compare_exchange_weak_explicit(
                &lk->state, &s, s + 1u, memory_order_acquire, memory_order_relaxed))
            return 1;
    }
}

static inline void ddds_rwlock_runlock(ddds_rwlock_t* lk)
{
    atomic_fetch_sub_explicit(&lk->state, 1u, memory_order_release);
}

static inline int ddds_rwlock_try_wlock(ddds_rwlock_t* lk)
{
    uint32_t expected = 0u;
    return atomic_compare_exchange_strong_explicit(
        &lk->state, &expected, DDDS_RW_WRITE, memory_order_acquire, memory_order_relaxed);
}

static inline void ddds_rwlock_wunlock(ddds_rwlock_t* lk)
{
    atomic_fetch_and_explicit(&lk->state, ~DDDS_RW_WRITE, memory_order_release);
}

static inline int ddds_rwlock_try_close(ddds_rwlock_t* lk)
{
    uint32_t expected = 0u;
    return atomic_compare_exchange_strong_explicit(
        &lk->state, &expected, DDDS_RW_CLOSED, memory_order_acq_rel, memory_order_relaxed);
}

// Fast 64-bit Split-Block Bloom helper stored directly inside ddds_part_entry_t.bloom64
static inline uint64_t ddds_bloom64_mask(uint64_t h)
{
    uint64_t b0 = 1ull << (h & 63u);
    uint64_t b1 = 1ull << ((h >> 6) & 63u);
    uint64_t b2 = 1ull << ((h >> 12) & 63u);
    return b0 | b1 | b2;
}

static inline int ddds_bloom64_add(uint64_t* bloom, uint64_t h)
{
    uint64_t m = ddds_bloom64_mask(h);
    uint64_t cur = *bloom;
    if ((cur & m) == m)
        return 0;
    *bloom = cur | m;
    return 1;
}

static inline int ddds_bloom64_may_contain(uint64_t bloom, uint64_t h)
{
    uint64_t m = ddds_bloom64_mask(h);
    return (bloom & m) == m;
}

// Fast 64-bit mixing hash (splitmix64 / wyhash-style finalizer)
static inline uint64_t ddds_mix64(uint64_t x)
{
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ull;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebull;
    x ^= x >> 31;
    return x;
}

static inline uint64_t ddds_hash_bytes(const void* data, size_t len)
{
    const uint8_t* p = (const uint8_t*)data;
    uint64_t h = 0x9e3779b97f4a7c15ull ^ ((uint64_t)len * 0xbf58476d1ce4e5b9ull);
    size_t i = 0;
    while (i + 8 <= len) {
        uint64_t w;
        memcpy(&w, p + i, 8);
        h = ddds_mix64(h ^ w);
        i += 8;
    }
    if (i < len) {
        const uint8_t* t = p + i;
        size_t rem = len - i;
        uint64_t tail = 0;
        if (rem >= 4u) {
            uint32_t lo;
            memcpy(&lo, t, 4u);
            tail = (uint64_t)lo;
            if (rem >= 6u) {
                uint16_t hi;
                memcpy(&hi, t + 4u, 2u);
                tail |= (uint64_t)hi << 32;
                if (rem == 7u)
                    tail |= (uint64_t)t[6] << 48;
            } else if (rem == 5u) {
                tail |= (uint64_t)t[4] << 32;
            }
        } else if (rem >= 2u) {
            uint16_t lo;
            memcpy(&lo, t, 2u);
            tail = (uint64_t)lo;
            if (rem == 3u)
                tail |= (uint64_t)t[2] << 16;
        } else {
            tail = (uint64_t)t[0];
        }
        h = ddds_mix64(h ^ tail ^ ((uint64_t)rem << 56));
    }
    return h;
}

static inline int ddds_is_pow2_u32(uint32_t v)
{
    return v != 0 && (v & (v - 1u)) == 0;
}

// Exact unsigned 32-bit reciprocal division (0 hardware udiv; exact for all 0 <= n <= UINT32_MAX, d >= 2)
static inline uint64_t ddds_fastdiv32_inv(uint32_t d)
{
    return (d >= 2u) ? ((0xFFFFFFFFFFFFFFFFull / (uint64_t)d) + 1ull) : 0ull;
}

static inline uint32_t ddds_fastdiv32_q(uint32_t n, uint32_t d, uint64_t inv)
{
    if (d <= 1u)
        return n;
    return (uint32_t)(((__uint128_t)n * inv) >> 64);
}

// Copy 0..16 bytes using constant-size loads/stores (avoids macOS _FORTIFY_SOURCE ___memcpy_chk call)
static inline void ddds_copy_small_le16(void* dst, const void* src, size_t len)
{
    uint8_t* d = (uint8_t*)dst;
    const uint8_t* s = (const uint8_t*)src;
    if (len >= 16u) {
        uint64_t a, b;
        memcpy(&a, s, 8u);
        memcpy(&b, s + 8u, 8u);
        memcpy(d, &a, 8u);
        memcpy(d + 8u, &b, 8u);
        return;
    }
    if (len >= 8u) {
        uint64_t w;
        memcpy(&w, s, 8u);
        memcpy(d, &w, 8u);
        d += 8u;
        s += 8u;
        len -= 8u;
    }
    if (len >= 4u) {
        uint32_t w;
        memcpy(&w, s, 4u);
        memcpy(d, &w, 4u);
        d += 4u;
        s += 4u;
        len -= 4u;
    }
    if (len >= 2u) {
        uint16_t w;
        memcpy(&w, s, 2u);
        memcpy(d, &w, 2u);
        d += 2u;
        s += 2u;
        len -= 2u;
    }
    if (len != 0u)
        d[0] = s[0];
}

// IEEE-754 double to order-preserving uint64_t key (NaN canonicalized, -0.0 == +0.0)
static inline uint64_t ddds_f64_to_ord(double d)
{
    if (d != d)
        return 0xFFF8000000000000ull;
    if (d == 0.0)
        d = 0.0;
    uint64_t u;
    memcpy(&u, &d, 8);
    uint64_t mask = (u & (1ull << 63)) ? ~0ull : (1ull << 63);
    return u ^ mask;
}

static inline double ddds_ord_to_f64(uint64_t o)
{
    uint64_t mask = (o & (1ull << 63)) ? (1ull << 63) : ~0ull;
    uint64_t u = o ^ mask;
    double d;
    memcpy(&d, &u, 8);
    return d;
}

// Hardware-accelerated CRC32C (ARM64 __crc32c / x86-64 SSE4.2 / Castagnoli table fallback)
uint32_t ddds_crc32c_update(uint32_t crc, const void* data, size_t len);
uint32_t ddds_crc32c(const void* data, size_t len);



size_t ddds_sys_pagesize(void);
int ddds_sys_mkdir_p(const char* path);
int ddds_sys_lock_fd(int fd, int read_only);
void ddds_sys_unlock_fd(int fd);

// Preallocates storage before extending file size to prevent disk-full SIGBUS
int ddds_sys_prealloc_extend(int fd, uint64_t cur_bytes, uint64_t new_bytes);

// Reserves max_bytes VA (0 RSS) and maps committed_bytes of fd at base; base never moves up to max_bytes
void* ddds_sys_map_file_reserve(int fd, size_t committed_bytes, size_t max_bytes, int read_only);
int ddds_sys_map_file_grow(void* base, int fd, size_t old_bytes, size_t new_bytes, size_t max_bytes, int read_only);

// Reserves max_bytes anonymous VA (0 RSS) and commits committed_bytes via mprotect
void* ddds_sys_map_anon_reserve(size_t committed_bytes, size_t max_bytes);
int ddds_sys_map_anon_grow(void* base, size_t old_bytes, size_t new_bytes, size_t max_bytes);

void ddds_sys_unmap(void* base, size_t reserved_bytes);

// Access pattern and prefetch hints (Linux 6.15+ PIDFD_SELF / macOS F_RDADVISEV + F_RDAHEAD)
void ddds_sys_advise_random(int fd, void* base, size_t len);
void ddds_sys_advise_sequential(int fd, void* base, size_t len);
void ddds_sys_advise_hugepage(void* base, size_t len, int collapse);
void ddds_sys_prefetch_vec(int fd, void* base, const uint64_t* offs, const uint32_t* lens, size_t n, int keep_hot);
int ddds_sys_preload(int fd, void* base, size_t len, int writable);

// Cold eviction (Linux MADV_COLD/MADV_PAGEOUT; macOS file MADV_DONTNEED / anon MADV_FREE_REUSABLE)
void ddds_sys_evict_cold(void* base, size_t len, int is_file, int hard);
void ddds_sys_zero_anon(void* base, size_t len);

// Tier 1 non-blocking OS writeback hint (NEVER hard-syncs)
void ddds_sys_bg_writeback(int fd, void* base, size_t off, size_t len);

// User-only persist primitives (ONLY called from ddds_store_persist)
int ddds_sys_persist_range(int fd, void* base, size_t off, size_t len);
int ddds_sys_barrier(int fd, int full);

// Best-effort resident bytes query (Linux cachestat / macOS mincore)
uint64_t ddds_sys_resident_bytes(int fd, void* base, size_t len, int is_file);

#ifdef __cplusplus
}
#endif

#endif
