#ifndef MDS_COMMON_H
#define MDS_COMMON_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

// On-disk format constants (fixed 4 KiB internal page size, little-endian ABI across macOS & Linux)
#define MDS_MAGIC "DYNAMDS1"
#define MDS_FORMAT_VERSION 1u
#define MDS_ENDIAN_TAG 0x01020304u
#define MDS_PAGE_SIZE 4096u
#define MDS_MIN_PART_SIZE (16u * 1024u)
#define MDS_MAX_PART_SIZE (16u * 1024u * 1024u)
#define MDS_DEFAULT_PART_SIZE MDS_MIN_PART_SIZE
#define MDS_SLAB_BYTES (16u * 1024u * 1024u)
#define MDS_HEAP_PROMOTE_BYTES (64u * 1024u)
#define MDS_DEFAULT_MAX_RESIDENT (256ull * 1024ull * 1024ull)
#define MDS_MAX_OPEN_SLABS 128u
#define MDS_INVALID_ID 0xFFFFFFFFu

// Meta header flags
#define MDS_HDR_DIRTY (1u << 0)
#define MDS_HDR_HAS_L0 (1u << 1)

// Slab info flags
#define MDS_SLAB_LIVE (1u << 0)
#define MDS_SLAB_SEALED (1u << 1)
#define MDS_SLAB_DIRTY (1u << 2)

// Partition entry flags
#define MDS_PART_ACTIVE (1u << 0)
#define MDS_PART_SEALED (1u << 1)
#define MDS_PART_L0 (1u << 2)
#define MDS_PART_DIRTY (1u << 3)
#define MDS_PART_FREE (1u << 4)
#define MDS_PART_HAS_BLOOM (1u << 5)

// Bit-packed slab_slot helpers (up to 1024 slots of 16 KiB per 16 MiB slab; up to 4M slabs = 64 TiB)
#define MDS_SLAB_SLOT_SHIFT 10u
#define MDS_SLAB_SLOT_MASK ((1u << MDS_SLAB_SLOT_SHIFT) - 1u)
#define MDS_PACK_SLAB_SLOT(slab_id, slot_idx) \
    (((uint32_t)(slab_id) << MDS_SLAB_SLOT_SHIFT) | ((uint32_t)(slot_idx) & MDS_SLAB_SLOT_MASK))
#define MDS_UNPACK_SLAB_ID(slab_slot) ((uint32_t)(slab_slot) >> MDS_SLAB_SLOT_SHIFT)
#define MDS_UNPACK_SLOT_IDX(slab_slot) ((uint32_t)(slab_slot) & MDS_SLAB_SLOT_MASK)

typedef enum {
    MDS_KIND_NONE = 0,
    MDS_KIND_BLOOM = 1,
    MDS_KIND_CMS = 2,
    MDS_KIND_HLL = 3,
    MDS_KIND_CUCKOO = 4,
    MDS_KIND_BITSET = 5,
    MDS_KIND_FENWICK = 6,
    MDS_KIND_SEGTREE = 7,
    MDS_KIND_UNIONFIND = 8,
    MDS_KIND_CSRGRAPH = 9,
    MDS_KIND_BKDTREE = 10,
    MDS_KIND_KDTREE = 11,
    MDS_KIND_SUFFIXARRAY = 12,
    MDS_KIND_RSTARTREE = 13,
    MDS_KIND_RANGESET = 14,
    MDS_KIND_TDIGEST = 15,
    MDS_KIND_BTREE = 16,
    MDS_KIND_SORTEDSET = 17,
    MDS_KIND_SORTEDMAP = 18,
    MDS_KIND_RBTREE = 19,
    MDS_KIND_WBTREE = 20,
    MDS_KIND_SKIPLIST = 21,
    MDS_KIND_ORDEREDMAP = 22,
    MDS_KIND_RANGEMAP = 23,
    MDS_KIND_INTERVALTREE = 24,
    MDS_KIND_ZSET = 25,
    MDS_KIND_LRU = 26,
    MDS_KIND_MULTISET = 27,
    MDS_KIND_MULTIMAP = 28,
    MDS_KIND_BIMAP = 29,
    MDS_KIND_TABLE = 30,
    MDS_KIND_CONSISTENTHASH = 31,
    MDS_KIND_TOPK = 32,
    MDS_KIND_DEQUE = 33,
    MDS_KIND_RINGBUFFER = 34,
    MDS_KIND_LIST = 35,
    MDS_KIND_HEAP = 36,
    MDS_KIND_MINMAXHEAP = 37,
    MDS_KIND_INDEXEDHEAP = 38,
    MDS_KIND_ROARING = 39,
    MDS_KIND_GRAPH = 40,
    MDS_KIND_TRIE = 41,
    MDS_KIND_PATRICIA = 42,
    MDS_KIND_XARRAY = 43,
    MDS_KIND_INTERNER = 44,
    MDS_KIND_INVERTEDINDEX = 45,
    MDS_KIND_SYNTAXTREE = 46,
    MDS_KIND_DOC_STORE = 47,
    MDS_KIND_DOC_ID = 48,
    MDS_KIND_DOC_INDEX = 49,
    MDS_KIND_DOC_VEC = 50,
    MDS_KIND_DOC_FTS = 51,
    MDS_KIND_MAX = 52
} mds_kind_t;

typedef enum {
    MDS_OK = 0,
    MDS_ERR_OOM = -1,
    MDS_ERR_IO = -2,
    MDS_ERR_CORRUPT = -3,
    MDS_ERR_DIRTY = -4,
    MDS_ERR_LOCKED = -5,
    MDS_ERR_RDONLY = -6,
    MDS_ERR_INVALID = -7,
    MDS_ERR_NOTFOUND = -8,
    MDS_ERR_BUSY = -9,
    MDS_ERR_FULL = -10,
    MDS_ERR_TYPE = -11,
    MDS_ERR_CLOSED = -12
} mds_err_t;

typedef struct {
    const char* path;
    uint32_t partition_size;
    uint64_t max_resident_bytes;
    uint8_t read_only;
    uint8_t preload;
} mds_opts_t;

typedef struct {
    uint64_t partition_size;
    uint64_t max_resident_bytes;
    uint64_t part_count;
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
} mds_stats_t;

// Page 0 of per-instance meta.mds (exact 4096 bytes)
typedef struct {
    uint8_t magic[8];
    uint32_t format_version;
    uint32_t ds_kind;
    uint32_t endian_tag;
    uint32_t internal_page_size;
    uint32_t partition_size;
    uint32_t slab_bytes;
    uint32_t flags;
    uint32_t header_crc32c;
    uint64_t clean_gen;
    uint32_t slab_count;
    uint32_t slab_cap;
    uint32_t part_count;
    uint32_t part_cap;
    uint64_t slab_table_off;
    uint64_t part_table_off;
    uint64_t routing_off;
    uint64_t routing_bytes;
    uint64_t secondary_idx_off;
    uint32_t secondary_idx_count;
    uint32_t slab_table_crc32c;
    uint32_t part_table_crc32c;
    uint32_t routing_crc32c;
    uint32_t free_part_head;
    uint32_t reserved0;
    uint8_t smeta[256];
    uint8_t reserved_pad[4096 - 128 - 256];
} mds_meta_hdr_t;

_Static_assert(sizeof(mds_meta_hdr_t) == 4096, "mds_meta_hdr_t must be 4096 bytes");
_Static_assert(offsetof(mds_meta_hdr_t, smeta) == 128, "mds_meta_hdr_t.smeta must be at offset 128");

// Per-slab physical file info stored inside meta.mds (exact 32 bytes)
typedef struct {
    uint32_t slab_id;
    uint32_t committed_bytes;
    uint32_t committed_slots;
    uint32_t live_slots;
    uint32_t flags;
    uint32_t slab_crc32c;
    uint64_t dirty_gen;
} mds_slab_info_t;

_Static_assert(sizeof(mds_slab_info_t) == 32, "mds_slab_info_t must be 32 bytes");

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
} mds_part_entry_t;

_Static_assert(sizeof(mds_part_entry_t) == 64, "mds_part_entry_t must be 64 bytes");

// Atomic RW-lock (bits 0..29 = active readers, bit 30 = writer, bit 31 = closed)
#define MDS_RW_WRITE (1u << 30)
#define MDS_RW_CLOSED (1u << 31)
#define MDS_RW_RMASK ((1u << 30) - 1u)

typedef struct {
    _Atomic uint32_t state;
} mds_rwlock_t;

static inline void mds_rwlock_init(mds_rwlock_t* lk)
{
    atomic_init(&lk->state, 0u);
}

static inline int mds_rwlock_try_rlock(mds_rwlock_t* lk)
{
    uint32_t s = atomic_load_explicit(&lk->state, memory_order_relaxed);
    for (;;) {
        if ((s & (MDS_RW_WRITE | MDS_RW_CLOSED)) != 0 || (s & MDS_RW_RMASK) >= MDS_RW_RMASK)
            return 0;
        if (atomic_compare_exchange_weak_explicit(
                &lk->state, &s, s + 1u, memory_order_acquire, memory_order_relaxed))
            return 1;
    }
}

static inline void mds_rwlock_runlock(mds_rwlock_t* lk)
{
    atomic_fetch_sub_explicit(&lk->state, 1u, memory_order_release);
}

static inline int mds_rwlock_try_wlock(mds_rwlock_t* lk)
{
    uint32_t expected = 0u;
    return atomic_compare_exchange_strong_explicit(
        &lk->state, &expected, MDS_RW_WRITE, memory_order_acquire, memory_order_relaxed);
}

static inline void mds_rwlock_wunlock(mds_rwlock_t* lk)
{
    atomic_fetch_and_explicit(&lk->state, ~MDS_RW_WRITE, memory_order_release);
}

static inline int mds_rwlock_try_close(mds_rwlock_t* lk)
{
    uint32_t expected = 0u;
    return atomic_compare_exchange_strong_explicit(
        &lk->state, &expected, MDS_RW_CLOSED, memory_order_acq_rel, memory_order_relaxed);
}

// Fast 64-bit Split-Block Bloom helper stored directly inside mds_part_entry_t.bloom64
static inline uint64_t mds_bloom64_mask(uint64_t h)
{
    uint64_t b0 = 1ull << (h & 63u);
    uint64_t b1 = 1ull << ((h >> 6) & 63u);
    uint64_t b2 = 1ull << ((h >> 12) & 63u);
    return b0 | b1 | b2;
}

static inline int mds_bloom64_add(uint64_t* bloom, uint64_t h)
{
    uint64_t m = mds_bloom64_mask(h);
    uint64_t cur = *bloom;
    if ((cur & m) == m)
        return 0;
    *bloom = cur | m;
    return 1;
}

static inline int mds_bloom64_may_contain(uint64_t bloom, uint64_t h)
{
    uint64_t m = mds_bloom64_mask(h);
    return (bloom & m) == m;
}

// Fast 64-bit mixing hash (splitmix64 / wyhash-style finalizer)
static inline uint64_t mds_mix64(uint64_t x)
{
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ull;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebull;
    x ^= x >> 31;
    return x;
}

static inline uint64_t mds_hash_bytes(const void* data, size_t len)
{
    const uint8_t* p = (const uint8_t*)data;
    uint64_t h = 0x9e3779b97f4a7c15ull ^ ((uint64_t)len * 0xbf58476d1ce4e5b9ull);
    size_t i = 0;
    while (i + 8 <= len) {
        uint64_t w;
        memcpy(&w, p + i, 8);
        h = mds_mix64(h ^ w);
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
        h = mds_mix64(h ^ tail ^ ((uint64_t)rem << 56));
    }
    return h;
}

// Store-elision helpers: avoid dirtying clean disk pages when values are unchanged
static inline int mds_store_u64_if_ne(uint64_t* dst, uint64_t v)
{
    if (*dst == v)
        return 0;
    *dst = v;
    return 1;
}

static inline int mds_store_u32_if_ne(uint32_t* dst, uint32_t v)
{
    if (*dst == v)
        return 0;
    *dst = v;
    return 1;
}

static inline int mds_store_u8_if_gt(uint8_t* dst, uint8_t v)
{
    if (v <= *dst)
        return 0;
    *dst = v;
    return 1;
}

static inline int mds_is_pow2_u32(uint32_t v)
{
    return v != 0 && (v & (v - 1u)) == 0;
}

// Exact unsigned 32-bit reciprocal division (0 hardware udiv; exact for all 0 <= n <= UINT32_MAX, d >= 2)
static inline uint64_t mds_fastdiv32_inv(uint32_t d)
{
    return (d >= 2u) ? ((0xFFFFFFFFFFFFFFFFull / (uint64_t)d) + 1ull) : 0ull;
}

static inline uint32_t mds_fastdiv32_q(uint32_t n, uint32_t d, uint64_t inv)
{
    if (d <= 1u)
        return n;
    return (uint32_t)(((__uint128_t)n * inv) >> 64);
}

// Copy 0..16 bytes using constant-size loads/stores (avoids macOS _FORTIFY_SOURCE ___memcpy_chk call)
static inline void mds_copy_small_le16(void* dst, const void* src, size_t len)
{
    uint8_t* d = (uint8_t*)dst;
    const uint8_t* s = (const uint8_t*)src;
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
static inline uint64_t mds_f64_to_ord(double d)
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

static inline double mds_ord_to_f64(uint64_t o)
{
    uint64_t mask = (o & (1ull << 63)) ? (1ull << 63) : ~0ull;
    uint64_t u = o ^ mask;
    double d;
    memcpy(&d, &u, 8);
    return d;
}

// Hardware-accelerated CRC32C (ARM64 __crc32c / x86-64 SSE4.2 / Castagnoli table fallback)
uint32_t mds_crc32c_update(uint32_t crc, const void* data, size_t len);
uint32_t mds_crc32c(const void* data, size_t len);

#ifdef __cplusplus
}
#endif

#endif
