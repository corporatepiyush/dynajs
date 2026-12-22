#ifndef DYN_KV_COMPACT_H
#define DYN_KV_COMPACT_H

#include "kv-man.h"

typedef struct {
    uint32_t l0_trigger, l0_stop, level_mult;
    uint64_t level_bytes, table_bytes;
} kv_limits_t;

/* Tables [up, up + nup) of level and [down, down + ndown) of the next one; move: re-level without rewriting. */
typedef struct {
    uint32_t level, up, nup, down, ndown;
    int move;
} kv_plan_t;

/* 1 with a plan when a level is over its limit: level 0 at l0_trigger tables, a deeper one over its size. With urgent,
   only once a write should wait: level 0 at l0_stop, or a deeper level over twice its size. turn rotates picks. */
int kv_pick(const kv_ver_t* v, const kv_limits_t* lim, int urgent, uint32_t* turn, kv_plan_t* out);
/* Table numbers to reserve for the outputs of p. */
uint64_t kv_plan_reserve(const kv_ver_t* v, const kv_limits_t* lim, const kv_plan_t* p);

typedef struct {
    const kv_env_t* env;
    const char* dir;
    const kv_sst_opts_t* sst;
    const kv_ver_t* ver;
    uint64_t table_bytes;
    uint64_t min_snap;
} kv_merge_t;

/* Writes the merged inputs of p as tables first, first + 1, ... (at most count) and appends one put per table to edit;
   the newest version of each key stays, a tombstone only while a deeper level may hold its key. */
int kv_merge(const kv_merge_t* m, const kv_plan_t* p, uint64_t first, uint64_t count, kv_batch_t* edit,
    uint64_t* written);

#endif
