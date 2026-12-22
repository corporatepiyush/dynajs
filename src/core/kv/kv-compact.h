#ifndef DYN_KV_COMPACT_H
#define DYN_KV_COMPACT_H

#include "kv-man.h"

typedef struct {
    uint32_t l0_trigger, l0_stop, level_mult;
    uint64_t level_bytes, table_bytes;
} kv_limits_t;

typedef struct {
    uint32_t level, up, nup, down, ndown;
    int move;
    int force_all;
} kv_plan_t;

// Snapshotted compaction input handles (refcounted so background merge is 100% independent of live s->ver!)
typedef struct {
    uint64_t num;
    kv_sst_t* t;
    uint8_t level;
} kv_cinput_t;

typedef struct {
    uint64_t slab_num;
    uint64_t dead_bytes;
    uint32_t dead_count;
} kv_vdelta_t;

typedef struct {
    kv_tab_t* out_tabs;
    uint32_t nout_tabs, cap_out_tabs;
    kv_vslab_ent_t* out_vslabs;
    uint32_t nout_vslabs, cap_out_vslabs;
    kv_vdelta_t* vdeltas;
    uint32_t nvdeltas, cap_vdeltas;
    uint64_t written_sst;
    uint64_t written_vslab;
} kv_merge_out_t;

typedef struct {
    const kv_env_t* env;
    const char* dir;
    const kv_sst_opts_t* sst;
    uint32_t part_size;
    uint32_t vsep_threshold;
    uint64_t table_bytes;
    uint64_t min_snap;
    uint8_t out_level;
    int drop_bottom;
    int gc_all_vslabs;
    // Refcounted inputs
    kv_cinput_t* up_tabs;
    uint32_t nup;
    kv_cinput_t* down_tabs;
    uint32_t ndown;
    // Refcounted snapshot of active vslabs for GC reads
    kv_vslab_ent_t* vslabs;
    uint32_t nvslabs;
    // Snapshot of active range tombstones
    kv_rtomb_t* rtombs;
    uint32_t nrtombs;
    // Monotonic file number allocator callback
    uint64_t (*alloc_num)(void* ud);
    void* alloc_ud;
} kv_merge_ctx_t;

int kv_pick(const kv_ver_t* v, const kv_limits_t* lim, int urgent, uint32_t* turn, kv_plan_t* out);
int kv_merge_exec(const kv_merge_ctx_t* ctx, kv_merge_out_t* out);
void kv_merge_out_free(kv_merge_out_t* out, int close_handles);
void kv_merge_ctx_free(kv_merge_ctx_t* ctx);

#endif
