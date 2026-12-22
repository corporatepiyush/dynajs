#ifndef DYN_KV_INT_H
#define DYN_KV_INT_H

#include "kv.h"
#include "kv-sst.h"
#include "kv-vslab.h"
#include "../dyn-common.h"
#include "../dyn-hash.h"
#include "../ds/ds-common.h"

#define KV_HEIGHT_MAX 12
#define KV_SST_MAGIC "DYKVSST2"
#define KV_DPART_MAGIC "DYKVDP2\0"
#define KV_META_MAGIC "DYKVMET2"
#define KV_VSLAB_MAGIC "DYKVVSL2"
#define KV_SST_FOOT 64u
#define KV_SST_TRAIL 5u
#define KV_SST_FILTER_HDR 16u
#define KV_SST_BLOCK_MAX (132u << 20)
#define KV_SST_SEED 0x6b7673737432ULL
#define KV_BLOOM_FMT_SPLIT 2u

// 64-byte per-data-partition metadata header at offset 0 of every SSTable data partition
typedef struct {
    char magic[8];
    uint32_t part_id;
    uint32_t flags;
    uint32_t nentries;
    uint32_t nrestarts;
    uint32_t data_end;
    uint32_t part_bytes;
    uint64_t min_seq;
    uint64_t max_seq;
    uint64_t bloom64;
    uint32_t data_crc32c;
    uint32_t hdr_crc32c;
} kv_dpart_hdr_t;

_Static_assert(sizeof(kv_dpart_hdr_t) == 64u, "kv_dpart_hdr_t must be 64B");

struct kv_node {
    uint64_t seq;
    uint32_t vlen;
    uint16_t klen;
    uint8_t type, height;
    uint32_t next[];
};

typedef struct {
    uint32_t nblk, cur, cur_used, cur_cap;
    size_t bytes;
} kv_mark_t;

kv_mem_t* kv_mem_new(uint64_t seed);
void kv_mem_free(kv_mem_t* m);
uint32_t kv_mem_alloc(kv_mem_t* m, uint64_t seq, const kv_op_t* op);
void kv_mem_link(kv_mem_t* m, uint32_t ref);
kv_node_t* kv_mem_node(const kv_mem_t* m, uint32_t ref);
int kv_mem_find(const kv_mem_t* m, const void* key, size_t klen, uint64_t snap, kv_op_t* op, uint64_t* out_seq);
int kv_mem_may_hold(const kv_mem_t* m, uint64_t hash);
void kv_mem_mark(const kv_mem_t* m, kv_mark_t* out);
void kv_mem_rewind(kv_mem_t* m, const kv_mark_t* mark);

int kv_entropy(uint64_t* out);
char* kv_path(const char* dir, uint64_t num, const char* ext);
uint64_t kv_sstw_size(const kv_sstw_t* w);
int kv_sstw_done(kv_sstw_t* w, kv_sst_info_t* info);
int kv_sst_flush_info(const kv_env_t* env, const char* path, const kv_mem_t* mem, const kv_sst_opts_t* opts,
    kv_sst_info_t* info, kv_op_t* first, kv_op_t* last);
void kv_sst_last(const kv_sst_t* t, const uint8_t** key, size_t* klen);
int kv_io_write(const kv_env_t* env, void* file, const uint8_t* p, size_t n, uint64_t off);
int kv_io_read(const kv_env_t* env, void* file, uint8_t* p, size_t n, uint64_t off);

// OS-level mmap, lock, barrier, preload, eviction, and resident-bytes helpers
void* kv_env_mmap_ro(const kv_env_t* env, void* file, uint64_t* out_size);
void kv_env_munmap_ro(void* map, size_t size);
void kv_env_madvise_ro(void* map, size_t size, int sequential);
void kv_env_madvise_cold(void* map, size_t size);
void kv_env_madvise_preload(void* map, size_t size);
uint64_t kv_env_resident_bytes(const void* map, size_t size);
int kv_env_sync_barrier(const kv_env_t* env, void* file, int full);
int kv_env_mkdir_p(const char* dir);
int kv_env_open_meta_fd(const char* path, int read_only, int create, int* out_fd);
int kv_env_sync_fd(int fd, int full);
int kv_env_sync_dir_path(const char* dir, int full);
int kv_env_pwrite_all(int fd, const void* buf, size_t len, uint64_t off);
int kv_env_pread_all(int fd, void* buf, size_t len, uint64_t off);
int kv_env_sync_file_path(const kv_env_t* env, const char* path, int full);
int kv_env_is_pow2_u32(uint32_t v);

// Byte order, then length. Short keys compare in place by words.
static inline int kv_cmp(const void* a, size_t an, const void* b, size_t bn)
{
    const uint8_t *x = (const uint8_t*)a, *y = (const uint8_t*)b;
    size_t min = an < bn ? an : bn, i = 0;
    if (min > 64) {
        int c = memcmp(x, y, min);
        if (c)
            return c;
    } else {
        for (; i + 8 <= min; i += 8) {
            uint64_t u = dyn_ld64be(x + i), v = dyn_ld64be(y + i);
            if (u != v)
                return u < v ? -1 : 1;
        }
        for (; i < min; i++)
            if (x[i] != y[i])
                return x[i] < y[i] ? -1 : 1;
    }
    return (an > bn) - (an < bn);
}

// Per-key hash state shared across all SSTables of the same seed
typedef struct {
    uint64_t key_seed, key_hash;
    uint64_t mask64;
    int have_hash;
} kv_probe_t;

struct kv_sst;
typedef int (*kv_sst_val_cb_t)(void* ud, int type, const uint8_t* val, size_t vlen, uint64_t seq);
int kv_sst_get_probed(struct kv_sst* t, const void* key, size_t klen, uint64_t snap, kv_probe_t* probe, kv_op_t* op,
    uint64_t* seq);
int kv_sst_get_copy_probed(struct kv_sst* t, const void* key, size_t klen, uint64_t snap, kv_probe_t* probe,
    kv_sst_val_cb_t cb, void* cb_ud, int* out_type, uint64_t* seq);
void kv_sst_advise(struct kv_sst* t, int sequential);
void kv_sst_evict_cold(struct kv_sst* t);
void kv_sst_preload(struct kv_sst* t);
uint64_t kv_sst_resident_bytes(const struct kv_sst* t);
uint64_t kv_sst_mapped_bytes(const struct kv_sst* t);
void kv_sst_ref(struct kv_sst* t);
int kv_sst_verify(struct kv_sst* t);

static inline size_t kv_leb_put(uint8_t* p, uint64_t v)
{
    size_t n = 0;
    for (; v >= 128; v >>= 7)
        p[n++] = (uint8_t)(v | 128);
    p[n++] = (uint8_t)v;
    return n;
}

static inline int kv_leb_get(const uint8_t* p, size_t n, size_t* at, uint64_t* out)
{
    uint64_t v = 0;
    size_t i = *at;
    unsigned shift;
    if (i < n && p[i] < 128) {
        *at = i + 1;
        *out = p[i];
        return 0;
    }
    for (shift = 0; shift < 64 && i < n; shift += 7) {
        uint8_t b = p[i++];
        if (shift == 63 && b > 1)
            return -1;
        v |= (uint64_t)(b & 127) << shift;
        if (!(b & 128)) {
            if (!b && shift)
                return -1;
            *at = i;
            *out = v;
            return 0;
        }
    }
    return -1;
}

static inline uint32_t kv_sst_crc(uint64_t off, const uint8_t* p, size_t n)
{
    uint8_t s[8];
    dyn_st64le(s, off);
    return dyn_crc32c_update(dyn_crc32c_update(0, s, sizeof s), p, n);
}

static inline uint64_t kv_sst_hash(const void* key, size_t klen, uint64_t seed)
{
    return dyn_ds_xxh64(klen ? key : "", klen, seed);
}

static inline uint64_t kv_bloom64_mask(uint64_t kh)
{
    return (1ull << (kh & 63u)) | (1ull << ((kh >> 6) & 63u));
}

static inline void kv_vref_encode(uint8_t dst[KV_VREF_SIZE], const kv_vref_t* r)
{
    dyn_st64le(dst, r->slab_num);
    dyn_st32le(dst + 8, r->off);
    dyn_st32le(dst + 12, r->len);
    dyn_st32le(dst + 16, r->crc32c);
}

static inline void kv_vref_decode(const uint8_t src[KV_VREF_SIZE], kv_vref_t* r)
{
    r->slab_num = dyn_ld64le(src);
    r->off = dyn_ld32le(src + 8);
    r->len = dyn_ld32le(src + 12);
    r->crc32c = dyn_ld32le(src + 16);
}

#endif
