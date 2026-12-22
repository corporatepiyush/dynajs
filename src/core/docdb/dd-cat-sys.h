#ifndef DDCAT_SYS_H
#define DDCAT_SYS_H


#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

// On-disk format constants (fixed 4 KiB internal page size, little-endian ABI across macOS, Linux & FreeBSD)
#define DDCAT_MAGIC "DYNAMDS1"
#define DDCAT_FORMAT_VERSION 2u
#define DDCAT_ENDIAN_TAG 0x01020304u
#define DDCAT_PAGE_SIZE 4096u
#define DDCAT_MIN_PART_SIZE (64u * 1024u)
#define DDCAT_MAX_PART_SIZE (64u * 1024u * 1024u)
#define DDCAT_DEFAULT_PART_SIZE DDCAT_MIN_PART_SIZE
#define DDCAT_MIN_META_PART_SIZE (16u * 1024u)
#define DDCAT_MAX_META_PART_SIZE (16u * 1024u * 1024u)
#define DDCAT_DEFAULT_META_PART_SIZE DDCAT_MIN_META_PART_SIZE
#define DDCAT_SLAB_BYTES (64u * 1024u * 1024u)
#define DDCAT_HEAP_PROMOTE_BYTES (64u * 1024u)
#define DDCAT_DEFAULT_MAX_RESIDENT (256ull * 1024ull * 1024ull)
#define DDCAT_MAX_OPEN_SLABS 256u
#define DDCAT_INVALID_ID 0xFFFFFFFFu

// Partitioned meta.mds block directory tags (top 4 bits = kind, low 28 bits = logical seq)
#define DDCAT_MBLK_FREE 0u
#define DDCAT_MBLK_SLAB 1u
#define DDCAT_MBLK_PART 2u
#define DDCAT_MBLK_IDX 3u
#define DDCAT_MBLK_DIR 4u
#define DDCAT_MBLK_KIND_SHIFT 28u
#define DDCAT_MBLK_SEQ_MASK ((1u << 28u) - 1u)
#define DDCAT_MBLK_DIR_MAGIC 0x4D444452u

// Standard 64-byte per-data-partition metadata header magic
#define DDCAT_DPART_MAGIC 0x4D445048u

// Meta header flags
#define DDCAT_HDR_DIRTY (1u << 0)
#define DDCAT_HDR_HAS_L0 (1u << 1)

// Slab info flags
#define DDCAT_SLAB_LIVE (1u << 0)
#define DDCAT_SLAB_SEALED (1u << 1)
#define DDCAT_SLAB_DIRTY (1u << 2)

// Partition entry flags
#define DDCAT_PART_ACTIVE (1u << 0)
#define DDCAT_PART_SEALED (1u << 1)
#define DDCAT_PART_L0 (1u << 2)
#define DDCAT_PART_DIRTY (1u << 3)
#define DDCAT_PART_FREE (1u << 4)
#define DDCAT_PART_HAS_BLOOM (1u << 5)

// Bit-packed slab_slot helpers (up to 1024 slots of 16 KiB per 16 MiB slab; up to 4M slabs = 64 TiB)
#define DDCAT_SLAB_SLOT_SHIFT 10u
#define DDCAT_SLAB_SLOT_MASK ((1u << DDCAT_SLAB_SLOT_SHIFT) - 1u)
#define DDCAT_PACK_SLAB_SLOT(slab_id, slot_idx) \
    (((uint32_t)(slab_id) << DDCAT_SLAB_SLOT_SHIFT) | ((uint32_t)(slot_idx) & DDCAT_SLAB_SLOT_MASK))
#define DDCAT_UNPACK_SLAB_ID(slab_slot) ((uint32_t)(slab_slot) >> DDCAT_SLAB_SLOT_SHIFT)
#define DDCAT_UNPACK_SLOT_IDX(slab_slot) ((uint32_t)(slab_slot) & DDCAT_SLAB_SLOT_MASK)

typedef enum {
    DDCAT_KIND_NONE = 0,
    DDCAT_KIND_BLOOM = 1,
    DDCAT_KIND_CMS = 2,
    DDCAT_KIND_HLL = 3,
    DDCAT_KIND_CUCKOO = 4,
    DDCAT_KIND_BITSET = 5,
    DDCAT_KIND_FENWICK = 6,
    DDCAT_KIND_SEGTREE = 7,
    DDCAT_KIND_UNIONFIND = 8,
    DDCAT_KIND_CSRGRAPH = 9,
    DDCAT_KIND_BKDTREE = 10,
    DDCAT_KIND_KDTREE = 11,
    DDCAT_KIND_SUFFIXARRAY = 12,
    DDCAT_KIND_RSTARTREE = 13,
    DDCAT_KIND_RANGESET = 14,
    DDCAT_KIND_TDIGEST = 15,
    DDCAT_KIND_BTREE = 16,
    DDCAT_KIND_SORTEDSET = 17,
    DDCAT_KIND_SORTEDMAP = 18,
    DDCAT_KIND_RBTREE = 19,
    DDCAT_KIND_WBTREE = 20,
    DDCAT_KIND_SKIPLIST = 21,
    DDCAT_KIND_ORDEREDMAP = 22,
    DDCAT_KIND_RANGEMAP = 23,
    DDCAT_KIND_INTERVALTREE = 24,
    DDCAT_KIND_ZSET = 25,
    DDCAT_KIND_LRU = 26,
    DDCAT_KIND_MULTISET = 27,
    DDCAT_KIND_MULTIMAP = 28,
    DDCAT_KIND_BIMAP = 29,
    DDCAT_KIND_TABLE = 30,
    DDCAT_KIND_CONSISTENTHASH = 31,
    DDCAT_KIND_TOPK = 32,
    DDCAT_KIND_DEQUE = 33,
    DDCAT_KIND_RINGBUFFER = 34,
    DDCAT_KIND_LIST = 35,
    DDCAT_KIND_HEAP = 36,
    DDCAT_KIND_MINMAXHEAP = 37,
    DDCAT_KIND_INDEXEDHEAP = 38,
    DDCAT_KIND_ROARING = 39,
    DDCAT_KIND_GRAPH = 40,
    DDCAT_KIND_TRIE = 41,
    DDCAT_KIND_PATRICIA = 42,
    DDCAT_KIND_XARRAY = 43,
    DDCAT_KIND_INTERNER = 44,
    DDCAT_KIND_INVERTEDINDEX = 45,
    DDCAT_KIND_SYNTAXTREE = 46,
    DDCAT_KIND_DOC_STORE = 47,
    DDCAT_KIND_DOC_ID = 48,
    DDCAT_KIND_DOC_INDEX = 49,
    DDCAT_KIND_DOC_VEC = 50,
    DDCAT_KIND_DOC_FTS = 51,
    DDCAT_KIND_MAX = 52
} ddcat_kind_t;

typedef enum {
    DDCAT_OK = 0,
    DDCAT_ERR_OOM = -1,
    DDCAT_ERR_IO = -2,
    DDCAT_ERR_CORRUPT = -3,
    DDCAT_ERR_DIRTY = -4,
    DDCAT_ERR_LOCKED = -5,
    DDCAT_ERR_RDONLY = -6,
    DDCAT_ERR_INVALID = -7,
    DDCAT_ERR_NOTFOUND = -8,
    DDCAT_ERR_BUSY = -9,
    DDCAT_ERR_FULL = -10,
    DDCAT_ERR_TYPE = -11,
    DDCAT_ERR_CLOSED = -12
} ddcat_err_t;

typedef struct {
    const char* path;
    uint32_t partition_size;
    uint32_t meta_partition_size;
    uint64_t max_resident_bytes;
    uint8_t read_only;
    uint8_t preload;
} ddcat_opts_t;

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
} ddcat_stats_t;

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
} ddcat_meta_hdr_t;

_Static_assert(sizeof(ddcat_meta_hdr_t) == 4096, "ddcat_meta_hdr_t must be 4096 bytes");
_Static_assert(offsetof(ddcat_meta_hdr_t, smeta) == 128, "ddcat_meta_hdr_t.smeta must be at offset 128");

// Partitioned meta.mds block directory entry (16 bytes; maps SLAB/PART/IDX/DIR blocks + CRC32C)
typedef struct {
    uint32_t kind_seq;
    uint32_t phys_blk;
    uint32_t crc32c;
    uint32_t used_len;
} ddcat_mblk_ent_t;

_Static_assert(sizeof(ddcat_mblk_ent_t) == 16, "ddcat_mblk_ent_t must be 16 bytes");

typedef struct {
    uint32_t magic;
    uint32_t next_dir_blk;
    uint32_t count;
    uint32_t reserved0;
} ddcat_mblk_dir_hdr_t;

_Static_assert(sizeof(ddcat_mblk_dir_hdr_t) == 16, "ddcat_mblk_dir_hdr_t must be 16 bytes");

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
} ddcat_dpart_hdr_t;

_Static_assert(sizeof(ddcat_dpart_hdr_t) == 64, "ddcat_dpart_hdr_t must be 64 bytes");

// Per-slab physical file info stored inside meta.mds (exact 32 bytes)
typedef struct {
    uint32_t slab_id;
    uint32_t committed_bytes;
    uint32_t committed_slots;
    uint32_t live_slots;
    uint32_t flags;
    uint32_t slab_crc32c;
    uint64_t dirty_gen;
} ddcat_slab_info_t;

_Static_assert(sizeof(ddcat_slab_info_t) == 32, "ddcat_slab_info_t must be 32 bytes");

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
} ddcat_part_entry_t;

_Static_assert(sizeof(ddcat_part_entry_t) == 64, "ddcat_part_entry_t must be 64 bytes");

// Atomic RW-lock (bits 0..29 = active readers, bit 30 = writer, bit 31 = closed)
#define DDCAT_RW_WRITE (1u << 30)
#define DDCAT_RW_CLOSED (1u << 31)
#define DDCAT_RW_RMASK ((1u << 30) - 1u)

typedef struct {
    _Atomic uint32_t state;
} ddcat_rwlock_t;

static inline void ddcat_rwlock_init(ddcat_rwlock_t* lk)
{
    atomic_init(&lk->state, 0u);
}

static inline int ddcat_rwlock_try_rlock(ddcat_rwlock_t* lk)
{
    uint32_t s = atomic_load_explicit(&lk->state, memory_order_relaxed);
    for (;;) {
        if ((s & (DDCAT_RW_WRITE | DDCAT_RW_CLOSED)) != 0 || (s & DDCAT_RW_RMASK) >= DDCAT_RW_RMASK)
            return 0;
        if (atomic_compare_exchange_weak_explicit(
                &lk->state, &s, s + 1u, memory_order_acquire, memory_order_relaxed))
            return 1;
    }
}

static inline void ddcat_rwlock_runlock(ddcat_rwlock_t* lk)
{
    atomic_fetch_sub_explicit(&lk->state, 1u, memory_order_release);
}

static inline int ddcat_rwlock_try_wlock(ddcat_rwlock_t* lk)
{
    uint32_t expected = 0u;
    return atomic_compare_exchange_strong_explicit(
        &lk->state, &expected, DDCAT_RW_WRITE, memory_order_acquire, memory_order_relaxed);
}

static inline void ddcat_rwlock_wunlock(ddcat_rwlock_t* lk)
{
    atomic_fetch_and_explicit(&lk->state, ~DDCAT_RW_WRITE, memory_order_release);
}

static inline int ddcat_rwlock_try_close(ddcat_rwlock_t* lk)
{
    uint32_t expected = 0u;
    return atomic_compare_exchange_strong_explicit(
        &lk->state, &expected, DDCAT_RW_CLOSED, memory_order_acq_rel, memory_order_relaxed);
}

static inline int ddcat_is_pow2_u32(uint32_t v)
{
    return v != 0 && (v & (v - 1u)) == 0;
}

// Hardware-accelerated CRC32C (ARM64 __crc32c / x86-64 SSE4.2 / Castagnoli table fallback)
uint32_t ddcat_crc32c_update(uint32_t crc, const void* data, size_t len);
uint32_t ddcat_crc32c(const void* data, size_t len);



size_t ddcat_sys_pagesize(void);
int ddcat_sys_mkdir_p(const char* path);
int ddcat_sys_lock_fd(int fd, int read_only);
void ddcat_sys_unlock_fd(int fd);

// Preallocates storage before extending file size to prevent disk-full SIGBUS
int ddcat_sys_prealloc_extend(int fd, uint64_t cur_bytes, uint64_t new_bytes);

// Reserves max_bytes VA (0 RSS) and maps committed_bytes of fd at base; base never moves up to max_bytes

// Reserves max_bytes anonymous VA (0 RSS) and commits committed_bytes via mprotect


// Access pattern and prefetch hints (Linux 6.15+ PIDFD_SELF / macOS F_RDADVISEV + F_RDAHEAD)

// Cold eviction (Linux MADV_COLD/MADV_PAGEOUT; macOS file MADV_DONTNEED / anon MADV_FREE_REUSABLE)

// Tier 1 non-blocking OS writeback hint (NEVER hard-syncs)

// User-only persist primitives (ONLY called from ddcat_store_persist)
int ddcat_sys_persist_range(int fd, void* base, size_t off, size_t len);
int ddcat_sys_barrier(int fd, int full);

// Best-effort resident bytes query (Linux cachestat / macOS mincore)

#ifdef __cplusplus
}
#endif

#endif
