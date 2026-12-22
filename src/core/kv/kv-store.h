#ifndef DYN_KV_STORE_H
#define DYN_KV_STORE_H

#include "kv-sst.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A directory with a LOCK, a MANIFEST, write-ahead logs NNNNNN.log and tables NNNNNN.sst in levels, compacted as
   they grow. One thread at a time may call it. */
typedef struct kv_store kv_store_t;

typedef struct {
    /* NULL: posix. It needs open_read, remove and rename, and must be thread safe when background is set. */
    const kv_env_t* env;
    /* A memtable this large is flushed by the next write; 0 means 8 MiB. */
    size_t flush_bytes;
    /* Bound of the block cache; 0 means none. */
    size_t cache_bytes;
    kv_sst_opts_t sst;
    /* 0: flush and compaction run inside the write that needs them; else on a thread the store owns. */
    int background;
    /* Level 0 is compacted at l0_trigger tables (0: 4); a write needing a new memtable waits at l0_stop (0: 3x). */
    /* Such a write also waits for compaction while a deeper level is over twice its limit. */
    uint32_t l0_trigger, l0_stop;
    /* Level 1 is compacted over level_bytes (0: 4 x flush_bytes), a deeper one over level_mult (0: 10) times more. */
    uint64_t level_bytes;
    uint32_t level_mult;
    /* Compaction output tables are cut at this size; 0 means flush_bytes. */
    uint64_t table_bytes;
    /* A manifest over this size is rewritten; 0 means 64 KiB. */
    size_t manifest_bytes;
} kv_store_opts_t;

/* The counters and bytes written are those since open; compact_written is what compaction rewrote. */
typedef struct {
    uint64_t last_seq, tables, table_entries, table_bytes, flushes, compactions, moves, stalls;
    uint64_t flush_written, compact_written, manifest_bytes, snapshots;
    uint32_t level_tables[KV_LEVELS];
    size_t mem_bytes;
    int flushing, compacting;
    kv_cache_stats_t cache;
} kv_store_info_t;

typedef struct kv_snap kv_snap_t;
typedef struct kv_store_iter kv_store_iter_t;

/* dir must exist. KV_EBUSY for a second opener; KV_ECORRUPT when the manifest, a table or a log it names is damaged
   or missing, and no file it names is removed then. */
int kv_store_open(const char* dir, const kv_store_opts_t* opts, kv_store_t** out);
/* One atomic batch, as kv_db_write. A failed write, flush or compaction poisons the store: later writes return
   KV_EFAILED while reads go on. */
int kv_store_write(kv_store_t* s, const kv_batch_t* b, int sync);
/* Group-commits n batches in one WAL write and at most one sync; rcs (optional) receives per-batch status. */
int kv_store_write_group(kv_store_t* s, const kv_batch_t* const* batches, size_t n, int sync, int* rcs);
/* KV_OK or KV_NOTFOUND; *val lives until the next call on s, so key must not point into an earlier *val. */
int kv_store_get(kv_store_t* s, const void* key, size_t klen, const uint8_t** val, size_t* vlen);
/* As kv_store_get, reading at sequence snap (UINT64_MAX for latest, or kv_snap_seq(snap)). */
int kv_store_get_at(kv_store_t* s, const void* key, size_t klen, uint64_t snap, const uint8_t** val, size_t* vlen);
/* Thread-safe concurrent read under a reader lock: invokes cb (when non-NULL) with the live value slice, then unpins. */
typedef int (*kv_val_copy_fn)(void* ud, const uint8_t* val, size_t vlen);
int kv_store_get_copy_at(kv_store_t* s, const void* key, size_t klen, uint64_t snap, kv_val_copy_fn cb, void* ud);
/* Optional rwlock yield hooks allowing readers to proceed concurrently across WAL fsync, poll waits, and log rotation. */
void kv_store_set_lock_hooks(kv_store_t* s, void (*unlock_w)(void*), void (*lock_w)(void*), void* ud);
/* Pins the current sequence so compaction preserves versions visible at it; release with kv_store_unsnap before close. */
int kv_store_snap(kv_store_t* s, kv_snap_t** out);
void kv_store_unsnap(kv_store_t* s, kv_snap_t* snap);
uint64_t kv_snap_seq(const kv_snap_t* snap);
/* Forward merging iterator at snap starting at >= start (NULL/0 for beginning); borrows s until kv_store_iter_free. */
int kv_store_iter_new(kv_store_t* s, uint64_t snap, const void* start, size_t start_len, kv_store_iter_t** out);
/* Next live entry (tombstones skipped): KV_OK or KV_NOTFOUND at end; op points into it until the next call. */
int kv_store_iter_next(kv_store_iter_t* it, kv_op_t* op);
void kv_store_iter_free(kv_store_iter_t* it);
/* Freezes the memtable and waits until it is a table; returns the failure of a background job, if any. */
int kv_store_flush(kv_store_t* s);
/* kv_store_flush, then compacts until every level is within its limit. */
int kv_store_compact(kv_store_t* s);
void kv_store_info(kv_store_t* s, kv_store_info_t* out);
/* Waits for a running job, syncs the log and frees s in every case. */
int kv_store_close(kv_store_t* s);

#ifdef __cplusplus
}
#endif

#endif
