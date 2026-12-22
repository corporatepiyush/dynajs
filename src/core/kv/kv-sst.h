#ifndef DYN_KV_SST_H
#define DYN_KV_SST_H

#include "kv.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KV_SST_BLOCK_SIZE_MAX KV_MAX_PART_SIZE
#define KV_SST_RESTART_MAX 65536u
#define KV_SST_BITS_MAX 32u

// Zero means defaults: 64 KiB data partition, 16 KiB meta index partition, restart=16, 10 Split-Block Bloom bits/key
typedef struct {
    size_t block;
    size_t meta_block;
    uint32_t restart, bits;
    uint64_t seed;
    int no_bloom;
} kv_sst_opts_t;

typedef struct {
    uint64_t entries, max_seq, blocks, bytes;
} kv_sst_info_t;

typedef struct kv_sstw kv_sstw_t;

int kv_sstw_open(const kv_env_t* env, const char* path, const kv_sst_opts_t* opts, kv_sstw_t** out);
int kv_sstw_add(kv_sstw_t* w, const kv_op_t* op, uint64_t seq);
int kv_sstw_finish(kv_sstw_t* w);
void kv_sstw_abort(kv_sstw_t* w);
int kv_sst_flush(const kv_env_t* env, const char* path, const kv_mem_t* mem, const kv_sst_opts_t* opts);

typedef struct kv_sst kv_sst_t;
typedef struct kv_sst_iter kv_sst_iter_t;

int kv_sst_open(const kv_env_t* env, const char* path, kv_sst_t** out);
void kv_sst_close(kv_sst_t* t);
void kv_sst_info(const kv_sst_t* t, kv_sst_info_t* out);
int kv_sst_get(kv_sst_t* t, const void* key, size_t klen, uint64_t snap, kv_op_t* op, uint64_t* seq);
int kv_sst_iter_new(kv_sst_t* t, kv_sst_iter_t** out);
int kv_sst_iter_seek(kv_sst_iter_t* it, const void* key, size_t klen, uint64_t snap);
int kv_sst_iter_next(kv_sst_iter_t* it, kv_op_t* op, uint64_t* seq);
void kv_sst_iter_free(kv_sst_iter_t* it);

#ifdef __cplusplus
}
#endif

#endif
