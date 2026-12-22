#ifndef DYN_KV_KV_H
#define DYN_KV_KV_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KV_KEY_MAX 65535u
#define KV_VAL_MAX (64u << 20)
// Largest encoded batch: 4 count bytes plus per-op headers, keys, and values
#define KV_BATCH_MAX (128u << 20)
// Levels of the LSM table tree a store keeps
#define KV_LEVELS 7u

#define KV_MIN_PART_SIZE (64u * 1024u)
#define KV_MAX_PART_SIZE (64u * 1024u * 1024u)
#define KV_DEFAULT_PART_SIZE KV_MIN_PART_SIZE
#define KV_MIN_META_PART_SIZE (16u * 1024u)
#define KV_MAX_META_PART_SIZE (16u * 1024u * 1024u)
#define KV_DEFAULT_META_PART_SIZE KV_MIN_META_PART_SIZE
#define KV_DEFAULT_VSEP_THRESHOLD 512u

enum {
    KV_OK = 0,
    KV_NOTFOUND = 1,
    KV_EINVAL = -1,
    KV_ENOMEM = -2,
    KV_EIO = -3,
    KV_ECORRUPT = -4,
    KV_EFAILED = -5,
    KV_EBUSY = -6,
    KV_ERO = -7,
    KV_EDIRTY = -8
};

enum {
    KV_OP_DEL = 0,
    KV_OP_PUT = 1,
    KV_OP_VREF = 2,
    KV_OP_DELRANGE = 3
};

// Low-level file environment (used by POSIX default and fault-injection simulators)
typedef struct {
    void* ud;
    void* (*open)(void* ud, const char* path);
    int (*size)(void* ud, void* f, uint64_t* out);
    ptrdiff_t (*pread)(void* ud, void* f, void* buf, size_t n, uint64_t off);
    ptrdiff_t (*pwrite)(void* ud, void* f, const void* buf, size_t n, uint64_t off);
    int (*sync)(void* ud, void* f);
    int (*truncate)(void* ud, void* f, uint64_t len);
    void (*close)(void* ud, void* f);
    int (*sync_dir)(void* ud, const char* path);
    void* (*open_read)(void* ud, const char* path);
    int (*remove)(void* ud, const char* path);
    int (*rename)(void* ud, const char* from, const char* to);
} kv_env_t;

const kv_env_t* kv_env_posix(void);

typedef struct {
    int type;
    const uint8_t* key;
    size_t klen;
    const uint8_t* val;
    size_t vlen;
} kv_op_t;

typedef struct {
    uint8_t* p;
    size_t len, cap;
    uint32_t count;
} kv_batch_t;

void kv_batch_init(kv_batch_t* b);
void kv_batch_free(kv_batch_t* b);
void kv_batch_clear(kv_batch_t* b);
int kv_batch_put(kv_batch_t* b, const void* key, size_t klen, const void* val, size_t vlen);
int kv_batch_del(kv_batch_t* b, const void* key, size_t klen);
int kv_batch_del_range(kv_batch_t* b, const void* start, size_t slen, const void* end, size_t elen);
int kv_batch_next(const uint8_t* ops, size_t n, size_t* at, kv_op_t* op);

// Arena skiplist ordered by (key bytes ascending, seq descending). Single writer, concurrent readers under rwlock.
typedef struct kv_mem kv_mem_t;
typedef struct kv_node kv_node_t;

const kv_node_t* kv_mem_seek(const kv_mem_t* m, const void* key, size_t klen, uint64_t snap);
const kv_node_t* kv_mem_first(const kv_mem_t* m);
const kv_node_t* kv_node_next(const kv_mem_t* m, const kv_node_t* n);
void kv_node_read(const kv_node_t* n, kv_op_t* op, uint64_t* seq);
size_t kv_mem_bytes(const kv_mem_t* m);

#ifdef __cplusplus
}
#endif

#endif
