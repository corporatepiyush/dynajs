#ifndef DYN_KV_SST_H
#define DYN_KV_SST_H

#include "kv.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KV_SST_BLOCK_SIZE_MAX (16u << 20)
#define KV_SST_RESTART_MAX 65536u
#define KV_SST_BITS_MAX 32u

/* Zero means the default: 4096 byte blocks, a restart every 16 entries, 10 Bloom bits per key, a fixed seed. */
typedef struct {
    size_t block;
    uint32_t restart, bits;
    uint64_t seed;
} kv_sst_opts_t;

typedef struct {
    uint64_t entries, max_seq, blocks, bytes;
} kv_sst_info_t;

/* Replaces whatever is at path. A table is complete and durable only once kv_sstw_finish returns KV_OK; a crash
   before that may leave a file that opens and then reports KV_ECORRUPT from a block, so a manifest must gate it. */
typedef struct kv_sstw kv_sstw_t;

int kv_sstw_open(const kv_env_t* env, const char* path, const kv_sst_opts_t* opts, kv_sstw_t** out);
/* Entries come in (key ascending, seq descending) order, else KV_EINVAL with the writer unchanged. Any other
   failure is sticky. op is copied. */
int kv_sstw_add(kv_sstw_t* w, const kv_op_t* op, uint64_t seq);
/* Writes filter, index and footer, syncs file and directory. Frees w in every case; a failed table is emptied. */
int kv_sstw_finish(kv_sstw_t* w);
void kv_sstw_abort(kv_sstw_t* w);
/* Writes every version and tombstone of the memtable's committed entries to one table. */
int kv_sst_flush(const kv_env_t* env, const char* path, const kv_mem_t* mem, const kv_sst_opts_t* opts);

/* A bounded LRU of validated data blocks, shared by any number of readers and safe across threads. */
typedef struct kv_cache kv_cache_t;

typedef struct {
    uint64_t hits, misses, evictions;
    size_t bytes, blocks;
} kv_cache_stats_t;

/* NULL without memory. capacity bounds the blocks held; beyond it live each cursor's pinned block and one spare. */
kv_cache_t* kv_cache_new(size_t capacity);
/* Only after every reader using it is closed. */
void kv_cache_free(kv_cache_t* c);
void kv_cache_stats(kv_cache_t* c, kv_cache_stats_t* out);

/* One reader per thread. */
typedef struct kv_sst kv_sst_t;
typedef struct kv_sst_iter kv_sst_iter_t;

/* KV_ECORRUPT for a damaged footer, filter or index; data blocks are checked when they are first read. */
int kv_sst_open(const kv_env_t* env, const char* path, kv_sst_t** out);
void kv_sst_close(kv_sst_t* t);
/* Call before the first read; a NULL cache or a second call changes nothing. t borrows the cache until closed. */
void kv_sst_use_cache(kv_sst_t* t, kv_cache_t* cache);
void kv_sst_info(const kv_sst_t* t, kv_sst_info_t* out);
/* Newest entry of key with seq <= snap: KV_OK with op->type telling a value from a tombstone, else KV_NOTFOUND.
   op points into t and lives until the next call on t. */
int kv_sst_get(kv_sst_t* t, const void* key, size_t klen, uint64_t snap, kv_op_t* op, uint64_t* seq);
/* A new iterator stands before the first entry. It borrows t, which must outlive it. */
int kv_sst_iter_new(kv_sst_t* t, kv_sst_iter_t** out);
/* Stands before the first entry at or after (key, snap). After a failure next returns it until a seek works. */
int kv_sst_iter_seek(kv_sst_iter_t* it, const void* key, size_t klen, uint64_t snap);
/* KV_OK or KV_NOTFOUND at the end. op points into it and lives until the next call on it. */
int kv_sst_iter_next(kv_sst_iter_t* it, kv_op_t* op, uint64_t* seq);
void kv_sst_iter_free(kv_sst_iter_t* it);

#ifdef __cplusplus
}
#endif

#endif
