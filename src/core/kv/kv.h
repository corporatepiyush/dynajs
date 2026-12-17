#ifndef DYN_KV_KV_H
#define DYN_KV_KV_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KV_KEY_MAX 65535u
#define KV_VAL_MAX (64u << 20)
/* Largest encoded batch: 4 count bytes plus 3 (del) or 7 (put) header bytes, key and value per op. */
#define KV_BATCH_MAX (128u << 20)
/* Levels of the table tree a store keeps. */
#define KV_LEVELS 7u

enum {
    KV_OK = 0,
    KV_NOTFOUND = 1,
    KV_EINVAL = -1,
    KV_ENOMEM = -2,
    KV_EIO = -3,
    KV_ECORRUPT = -4,
    KV_EFAILED = -5,
    KV_EBUSY = -6
};

enum { KV_OP_DEL = 0, KV_OP_PUT = 1 };

/* 0 or -1 with errno; pread/pwrite may transfer less. open creates and locks, open_read does neither; both NULL with
   errno (EWOULDBLOCK: already open for writing). sync_dir syncs path's directory; remove and rename as in POSIX. */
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

/* Regular files only, exclusive flock; sync is F_FULLFSYNC on macOS and fdatasync on Linux. */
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
/* Copy key and value in (neither may point into b); KV_EINVAL over a limit, KV_ENOMEM; b unchanged on failure. */
int kv_batch_put(kv_batch_t* b, const void* key, size_t klen, const void* val, size_t vlen);
int kv_batch_del(kv_batch_t* b, const void* key, size_t klen);
/* Decodes the op at *at of an encoded op list: 1 with *op pointing into ops, 0 at the end, -1 malformed. */
int kv_batch_next(const uint8_t* ops, size_t n, size_t* at, kv_op_t* op);

/* Arena skiplist ordered by (key bytes ascending, seq descending). Single writer, not thread safe. */
typedef struct kv_mem kv_mem_t;
typedef struct kv_node kv_node_t;

/* First entry at or after (key, snap): the newest version of key visible at snap, if it has one. */
const kv_node_t* kv_mem_seek(const kv_mem_t* m, const void* key, size_t klen, uint64_t snap);
const kv_node_t* kv_mem_first(const kv_mem_t* m);
const kv_node_t* kv_node_next(const kv_mem_t* m, const kv_node_t* n);
/* op points into the memtable and lives as long as it does. */
void kv_node_read(const kv_node_t* n, kv_op_t* op, uint64_t* seq);
size_t kv_mem_bytes(const kv_mem_t* m);

typedef struct {
    const kv_env_t* env;
    /* 0 draws a random one; a fixed value is for tests, it weakens the torn-tail check. */
    uint64_t salt;
} kv_opts_t;

typedef struct {
    uint64_t batches, ops, dropped;
    int created;
} kv_recovery_t;

/* One memtable over one write-ahead log. opts and info may be NULL. */
typedef struct kv_db kv_db_t;

/* Keeps the longest valid prefix; KV_ECORRUPT (file untouched) when a later frame vouches for the damaged one.
   Unvouched damage, the last synced group of an unclosed log included, reads as a torn write and is cut. */
int kv_db_open(const char* path, const kv_opts_t* opts, kv_db_t** out, kv_recovery_t* info);
/* Queues one atomic batch for the next commit; nothing is visible yet. KV_EINVAL for an inconsistent batch;
   on any failure the queue is unchanged. */
int kv_db_stage(kv_db_t* db, const kv_batch_t* b);
/* Group commit: one write and at most one sync for every queued batch, which become visible only on KV_OK.
   Without sync they survive a process crash, with sync a power loss. A failed write or sync poisons db. */
int kv_db_commit(kv_db_t* db, int sync);
/* kv_db_stage then kv_db_commit (which also commits what was queued before). */
int kv_db_write(kv_db_t* db, const kv_batch_t* b, int sync);
/* Makes committed batches power-loss safe; queued batches stay queued. */
int kv_db_sync(kv_db_t* db);
/* KV_OK or KV_NOTFOUND; *val points into the memtable and lives until kv_db_close. */
int kv_db_get(const kv_db_t* db, const void* key, size_t klen, const uint8_t** val, size_t* vlen);
uint64_t kv_db_last_seq(const kv_db_t* db);
const kv_mem_t* kv_db_mem(const kv_db_t* db);
/* Syncs, marks the log clean and frees db in every case; queued batches are dropped. */
int kv_db_close(kv_db_t* db);

#ifdef __cplusplus
}
#endif

#endif
