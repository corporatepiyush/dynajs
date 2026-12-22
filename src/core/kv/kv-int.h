#ifndef DYN_KV_INT_H
#define DYN_KV_INT_H

#include "kv.h"
#include "kv-sst.h"
#include "../dyn-common.h"
#include "../dyn-hash.h"
#include "../ds/ds-common.h"

#define KV_HEIGHT_MAX 12
#define KV_WAL_HDR 24u
#define KV_FRAME_HDR 28u
#define KV_SST_MAGIC "DYKVSST\1"
#define KV_SST_FOOT 48u
#define KV_SST_TRAIL 5u
#define KV_SST_FILTER_HDR 16u
#define KV_SST_BLOCK_MAX (132u << 20)
#define KV_SST_SEED 0x6b7673737431ULL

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

/* The caller frees the result with kv_mem_free, which frees every node. */
kv_mem_t* kv_mem_new(uint64_t seed);
void kv_mem_free(kv_mem_t* m);
/* All allocation happens here; the node joins the list only in kv_mem_link, which cannot fail. */
uint32_t kv_mem_alloc(kv_mem_t* m, uint64_t seq, const kv_op_t* op);
void kv_mem_link(kv_mem_t* m, uint32_t ref);
kv_node_t* kv_mem_node(const kv_mem_t* m, uint32_t ref);
/* 1 with *op pointing into m: the newest version of key visible at snap, a tombstone included; else 0. */
int kv_mem_find(const kv_mem_t* m, const void* key, size_t klen, uint64_t snap, kv_op_t* op);
/* 0 when m surely holds no key with this kv_sst_hash (seed KV_SST_SEED): one word read instead of a search. */
int kv_mem_may_hold(const kv_mem_t* m, uint64_t hash);
void kv_mem_mark(const kv_mem_t* m, kv_mark_t* out);
/* Frees every node allocated since the mark; none of them may be linked. */
void kv_mem_rewind(kv_mem_t* m, const kv_mark_t* mark);

typedef struct {
    const kv_env_t* env;
    void* file;
    uint64_t salt, size, durable, next_seq, written_seq;
    uint8_t* pend;
    size_t pend_len, pend_cap;
    int failed, marked;
} kv_wal_t;

/* ops is borrowed for the call and already validated; seq numbers its first op. */
typedef int (*kv_apply_fn)(void* ud, uint64_t seq, const uint8_t* ops, size_t n);

/* On success w owns the open file until kv_wal_close; on failure nothing is left open. */
int kv_wal_open(kv_wal_t* w, const kv_env_t* env, const char* path, uint64_t salt, kv_apply_fn apply, void* ud,
    kv_recovery_t* info);
/* Appends a frame for count ops to the pending group and advances next_seq by count. */
int kv_wal_append(kv_wal_t* w, uint32_t count, const uint8_t* ops, size_t n);
int kv_wal_commit(kv_wal_t* w, int sync);
/* Syncs what was already written; pending frames stay pending. */
int kv_wal_sync(kv_wal_t* w);
int kv_wal_close(kv_wal_t* w);
/* Appends and syncs an empty frame that vouches for everything synced before it. */
int kv_wal_mark(kv_wal_t* w);
/* Closes without writing anything; for a log that is about to be removed or was never used. */
void kv_wal_drop(kv_wal_t* w);

/* Frees db without writing to its log. */
void kv_db_drop(kv_db_t* db);
/* Split commit for rwlock-yielding WAL I/O: commit_wal touches only db->wal; commit_link links staged mem nodes. */
int kv_db_commit_wal(kv_db_t* db, int sync);
int kv_db_commit_link(kv_db_t* db, int wal_rc);
/* The sequence number of the first replayed batch, 0 for a log that held none. */
uint64_t kv_db_first_seq(const kv_db_t* db);
/* Lets a log that holds no batch continue the numbering after last. */
void kv_db_resume(kv_db_t* db, uint64_t last);

int kv_entropy(uint64_t* out);
/* dir/NNNNNNext, or dir/ext for num 0. The caller frees the result; NULL without memory. */
char* kv_path(const char* dir, uint64_t num, const char* ext);
/* Bytes of the table written so far. */
uint64_t kv_sstw_size(const kv_sstw_t* w);
/* kv_sstw_finish, filling info (unless NULL) on KV_OK. */
int kv_sstw_done(kv_sstw_t* w, kv_sst_info_t* info);
/* kv_sst_flush of a memtable that is not empty; first and last point into mem. */
int kv_sst_flush_info(const kv_env_t* env, const char* path, const kv_mem_t* mem, const kv_sst_opts_t* opts,
    kv_sst_info_t* info, kv_op_t* first, kv_op_t* last);
/* The largest key; *key points into t and lives until it is closed, NULL for an empty table. */
void kv_sst_last(const kv_sst_t* t, const uint8_t** key, size_t* klen);
/* Whole-range transfers over env: EINTR and short counts are retried, KV_EIO otherwise. */
int kv_io_write(const kv_env_t* env, void* file, const uint8_t* p, size_t n, uint64_t off);
int kv_io_read(const kv_env_t* env, void* file, uint8_t* p, size_t n, uint64_t off);
/* Read-only mmap strictly for immutable POSIX SSTables; returns NULL when unavailable or on error. */
void* kv_env_mmap_ro(const kv_env_t* env, void* file, uint64_t* out_size);
void kv_env_munmap_ro(void* map, size_t size);
void kv_env_madvise_ro(void* map, size_t size, int sequential);

/* Byte order, then length. Short keys compare in place by words: a call to memcmp costs more than the compare. */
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

/* The Bloom probe of one key, computed once for all tables of the same seed. Zero it before the first use. */
typedef struct {
    uint64_t seed, h1, h2;
    uint64_t key_seed, key_hash;
    int set, have_hash;
} kv_probe_t;

struct kv_sst;
typedef int (*kv_sst_val_cb_t)(void* ud, const uint8_t* val, size_t vlen);
/* kv_sst_get for a valid key, sharing probe across tables. */
int kv_sst_get_probed(struct kv_sst* t, const void* key, size_t klen, uint64_t snap, kv_probe_t* probe, kv_op_t* op,
    uint64_t* seq);
/* Thread-safe concurrent read using stack-local cursor; invokes cb while block is pinned then unpins. */
int kv_sst_get_copy_probed(struct kv_sst* t, const void* key, size_t klen, uint64_t snap, kv_probe_t* probe,
    kv_sst_val_cb_t cb, void* cb_ud, int* out_type, uint64_t* seq);
/* Hints sequential (1) or random (0) access on a mapped SSTable; no-op when unmapped. */
void kv_sst_advise(struct kv_sst* t, int sequential);

static inline size_t kv_leb_put(uint8_t* p, uint64_t v)
{
    size_t n = 0;
    for (; v >= 128; v >>= 7)
        p[n++] = (uint8_t)(v | 128);
    p[n++] = (uint8_t)v;
    return n;
}

/* 0, or -1 for a cut, over-long or over-64-bit encoding. */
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

/* Salted with the block's offset so a block read from the wrong place fails. */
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

#endif
