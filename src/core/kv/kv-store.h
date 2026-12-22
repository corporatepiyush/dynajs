#ifndef DYN_KV_STORE_H
#define DYN_KV_STORE_H

#include "kv-sst.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct kv_store kv_store_t;

typedef struct {
    const kv_env_t* env;
    // Data partition size (power of 2 in [64 KiB, 64 MiB], 0 => 64 KiB)
    uint32_t partition_size;
    // Meta-index partition size (power of 2 in [16 KiB, 16 MiB], 0 => 16 KiB)
    uint32_t meta_partition_size;
    // Resident RAM budget hint (>= 64 KiB, clamped to >= partition_size)
    uint64_t max_resident_bytes;
    // Preload mapped SSTables/value slabs on open
    int preload;
    // Open read-only with shared flock (only valid when path != NULL)
    int read_only;
    // Auto-create directory and meta.kv if absent (1 for new KV({path}) and KV.open RW; 0 for readOnly)
    int create_if_missing;
    // Memtable flush threshold (0 => 8 MiB)
    size_t flush_bytes;
    // Value separation threshold in bytes (0 => 512B; UINT32_MAX => disable value separation)
    uint32_t value_threshold;
    kv_sst_opts_t sst;
    // Background separate flush + compaction threads (default 1 in disk mode, -1 => default, 0 => sync, 1 => bg)
    int background;
    uint32_t l0_trigger, l0_stop;
    uint64_t level_bytes;
    uint32_t level_mult;
    uint64_t table_bytes;
} kv_store_opts_t;

typedef struct {
    int is_disk;
    int read_only;
    uint32_t partition_size;
    uint32_t meta_partition_size;
    uint64_t max_resident_bytes;
    uint64_t last_seq, tables, table_entries, table_bytes;
    uint64_t vslabs, vslab_bytes, vslab_live_bytes, range_tombstones;
    uint64_t disk_bytes, mapped_bytes, resident_bytes;
    uint64_t flushes, compactions, moves, stalls;
    uint64_t flush_written, compact_written, vslab_gc_written;
    uint64_t manifest_bytes, snapshots, persist_count;
    uint32_t level_tables[KV_LEVELS];
    size_t mem_bytes;
    int flushing, compacting;
} kv_store_info_t;

typedef struct kv_snap kv_snap_t;
typedef struct kv_store_iter kv_store_iter_t;

// dir == NULL creates an in-memory KV store; dir != NULL opens/creates a disk-backed partitioned mmap KV store
int kv_store_open(const char* dir, const kv_store_opts_t* opts, kv_store_t** out);
int kv_store_write(kv_store_t* s, const kv_batch_t* b);
int kv_store_write_group(kv_store_t* s, const kv_batch_t* const* batches, size_t n, int* rcs);
int kv_store_get(kv_store_t* s, const void* key, size_t klen, const uint8_t** val, size_t* vlen);
int kv_store_get_at(kv_store_t* s, const void* key, size_t klen, uint64_t snap, const uint8_t** val, size_t* vlen);
typedef int (*kv_val_copy_fn)(void* ud, const uint8_t* val, size_t vlen);
int kv_store_get_copy_at(kv_store_t* s, const void* key, size_t klen, uint64_t snap, kv_val_copy_fn cb, void* ud);
void kv_store_set_lock_hooks(kv_store_t* s, void (*unlock_w)(void*), void (*lock_w)(void*), void* ud);
int kv_store_snap(kv_store_t* s, kv_snap_t** out);
void kv_store_unsnap(kv_store_t* s, kv_snap_t* snap);
uint64_t kv_snap_seq(const kv_snap_t* snap);
int kv_store_iter_new(kv_store_t* s, uint64_t snap, const void* start, size_t start_len, kv_store_iter_t** out);
int kv_store_iter_next(kv_store_iter_t* it, kv_op_t* op);
void kv_store_iter_free(kv_store_iter_t* it);
int kv_store_flush(kv_store_t* s);
int kv_store_compact(kv_store_t* s);
int kv_store_persist(kv_store_t* s, int full);
int kv_store_verify(kv_store_t* s);
void kv_store_evict_cold(kv_store_t* s);
void kv_store_info(kv_store_t* s, kv_store_info_t* out);
int kv_store_close(kv_store_t* s);

#ifdef __cplusplus
}
#endif

#endif
