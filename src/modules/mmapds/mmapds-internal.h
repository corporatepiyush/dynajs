#ifndef MMAPDS_INTERNAL_H
#define MMAPDS_INTERNAL_H

#include "cutils.h"
#include "dyna-aio.h"
#include "dyna-arg.h"
#include "dyna-nat.h"
#include <pthread.h>
#include <stdatomic.h>
#include "core/mmapds/mds-ast.h"
#include "core/mmapds/mds-bitset.h"
#include "core/mmapds/mds-bptree.h"
#include "core/mmapds/mds-csr.h"
#include "core/mmapds/mds-ehash.h"
#include "core/mmapds/mds-flat.h"
#include "core/mmapds/mds-graph.h"
#include "core/mmapds/mds-hashds.h"
#include "core/mmapds/mds-interner.h"
#include "core/mmapds/mds-invidx.h"
#include "core/mmapds/mds-linear.h"
#include "core/mmapds/mds-lru.h"
#include "core/mmapds/mds-ranges.h"
#include "core/mmapds/mds-ring-topk.h"
#include "core/mmapds/mds-roaring.h"
#include "core/mmapds/mds-rset-td.h"
#include "core/mmapds/mds-rstar.h"
#include "core/mmapds/mds-sbpt.h"
#include "core/mmapds/mds-sketch.h"
#include "core/mmapds/mds-spatial.h"
#include "core/mmapds/mds-store.h"
#include "core/mmapds/mds-suffix.h"
#include "core/mmapds/mds-trie.h"
#include "core/mmapds/mds-val.h"
#include "core/mmapds/mds-xarray.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

typedef struct mds_js_guard mds_js_guard_t;

typedef struct mds_js_obj {
    mds_store_t* st;
    mds_kind_t kind;
    pthread_rwlock_t io_rwlock;
    pthread_t js_tid;
    mds_js_guard_t* guard_top;
    uint32_t worker_jobs;
    uint8_t locks_init;
    uint8_t js_lock_mode;
} mds_js_obj_t;

struct mds_js_guard {
    mds_js_obj_t* obj;
    mds_js_guard_t* prev;
    uint8_t is_write;
};

void mds_js_guard_acquire_slow(mds_js_obj_t* obj, int write);
void mds_js_guard_release_slow(mds_js_obj_t* obj);

static inline void mds_js_guard_lock_obj(mds_js_obj_t* obj, int write, mds_js_guard_t* g)
{
    g->obj = obj;
    g->is_write = (uint8_t)(write != 0);
    g->prev = obj->guard_top;
    obj->guard_top = g;
    if (__builtin_expect(obj->worker_jobs > 0u, 0))
        mds_js_guard_acquire_slow(obj, write);
}

static inline void mds_js_guard_cleanup(mds_js_guard_t* g)
{
    mds_js_obj_t* obj = g->obj;
    if (__builtin_expect(!obj, 0))
        return;
    obj->guard_top = g->prev;
    if (__builtin_expect(obj->guard_top == NULL && obj->js_lock_mode != 0u, 0))
        mds_js_guard_release_slow(obj);
}

#define MDS_GUARD(name) __attribute__((cleanup(mds_js_guard_cleanup))) mds_js_guard_t name = { NULL, NULL, 0u }
#define MDS_GET_OBJ(var, ctx, tv, cid, write, who) \
    __attribute__((cleanup(mds_js_guard_cleanup))) mds_js_guard_t var##_guard_ = { NULL, NULL, 0u }; \
    mds_js_obj_t* var = mds_js_get_obj_guarded((ctx), (tv), (cid), (write), (who), &var##_guard_)

// Parse and strictly validate the 5-flag MmapDSOptions bag (path, readOnly, partitionSize, maxResidentBytes, preload)
int mds_js_parse_opts(JSContext* ctx, JSValueConst opt_val, const char* preset_path, mds_opts_t* out,
    const char** out_path_hold, JSValue* out_path_val, const char* who);
void mds_js_release_opts(JSContext* ctx, const char* path_hold, JSValue path_val);

// Map core mds_err_t to proper JS exception
JSValue mds_js_throw(JSContext* ctx, int err, const char* who);

// Uniform structured-value JS <-> dval_t codec (throws TypeError on functions, symbols, non-plain prototypes, cycles)
int mds_js_to_dval(JSContext* ctx, mds_store_t* st, uint32_t* active_blob_part, JSValueConst v, dval_t* out);
JSValue mds_dval_to_js(JSContext* ctx, mds_store_t* st, dval_t v);

// Offloaded async job helper over DynaJS global I/O + compute thread pool
typedef struct mds_async_job mds_async_job_t;
typedef void (*mds_job_work_fn)(mds_async_job_t* job);
typedef JSValue (*mds_job_finish_fn)(JSContext* ctx, mds_async_job_t* job);
typedef void (*mds_job_free_fn)(mds_async_job_t* job);

struct mds_async_job {
    JSContext* ctx;
    JSRuntime* rt;
    dyn_aio_t* aio;
    JSValue resolve;
    JSValue reject;
    JSValue obj_val;
    DynResource* res;
    mds_js_obj_t* obj;
    mds_js_obj_t* src_obj;
    uint64_t val_epoch;
    int err;
    uint8_t write_lock;
    uint8_t job_counted;
    mds_job_work_fn work;
    mds_job_finish_fn finish;
    mds_job_free_fn cleanup;
    void* udata;
    struct mds_async_job* prev;
    struct mds_async_job* next;
    int linked;
    int held;
    int dead;
    _Atomic int work_state;
};

JSValue mds_js_submit_job(JSContext* ctx, JSValueConst this_val, JSClassID class_id, int write_lock,
    mds_job_work_fn work, mds_job_finish_fn finish, mds_job_free_fn cleanup, void* udata, const char* who);
JSValue mds_js_submit_job2(JSContext* ctx, JSValueConst this_val, JSClassID class_id, int write_lock,
    mds_js_obj_t* src_obj, mds_job_work_fn work, mds_job_finish_fn finish, mds_job_free_fn cleanup,
    void* udata, const char* who);

// Common lifecycle & observability methods shared by all dyna:mmapds classes
JSValue mds_js_common_persist(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv,
    JSClassID class_id, const char* who);
JSValue mds_js_common_verify(JSContext* ctx, JSValueConst this_val, JSClassID class_id, const char* who);
JSValue mds_js_common_evict_cold(JSContext* ctx, JSValueConst this_val, JSClassID class_id, const char* who);
JSValue mds_js_common_compact(JSContext* ctx, JSValueConst this_val, JSClassID class_id, const char* who);
JSValue mds_js_common_stats(JSContext* ctx, JSValueConst this_val, JSClassID class_id, const char* who);
void mds_js_common_dispose(void* native);

// Parse optional seed (number 0..2^53-1 or bigint < 2^64; defaults to random seed)
int mds_js_parse_seed(JSContext* ctx, JSValueConst opt_val, uint64_t* out_seed, const char* who);

// Packed string/key batch for zero-JS-call worker-thread execution
typedef struct {
    uint8_t* data;
    size_t* offs;
    uint32_t* lens;
    size_t n;
} mds_key_batch_t;

int mds_js_extract_keys(JSContext* ctx, JSValueConst val, mds_key_batch_t* out, const char* who);
void mds_key_batch_free(mds_key_batch_t* b);

int mds_js_extract_u32_array(JSContext* ctx, JSValueConst val, uint32_t** out_arr, size_t* out_n,
    uint64_t max_excl, const char* who);
int mds_js_extract_f64_array(JSContext* ctx, JSValueConst val, double** out_arr, size_t* out_n, const char* who);

mds_js_obj_t* mds_js_get_obj_guarded(JSContext* ctx, JSValueConst tv, JSClassID cid, int write, const char* who,
    mds_js_guard_t* guard);
JSValue mds_js_open_common(JSContext* ctx, int argc, JSValueConst* argv, mds_kind_t kind, JSClassID cid, const char* who);
JSValue mds_js_take_ta(JSContext* ctx, void* owned_buf, size_t bytes, const char* ctor_name);
JSValue mds_js_copy_ta(JSContext* ctx, const void* src, size_t bytes, const char* ctor_name);

// Class registration hooks
int mds_btree_register(JSContext* ctx, JSModuleDef* m);
int mds_sketch_register(JSContext* ctx, JSModuleDef* m);
int mds_bitset_register(JSContext* ctx, JSModuleDef* m);
int mds_flat_register(JSContext* ctx, JSModuleDef* m);
int mds_csr_register(JSContext* ctx, JSModuleDef* m);
int mds_spatial_register(JSContext* ctx, JSModuleDef* m);
int mds_suffix_register(JSContext* ctx, JSModuleDef* m);
int mds_rstar_register(JSContext* ctx, JSModuleDef* m);
int mds_roaring_register(JSContext* ctx, JSModuleDef* m);
int mds_trie_register(JSContext* ctx, JSModuleDef* m);
int mds_xarray_register(JSContext* ctx, JSModuleDef* m);
int mds_invidx_register(JSContext* ctx, JSModuleDef* m);
int mds_graph_register(JSContext* ctx, JSModuleDef* m);
int mds_hashds_register(JSContext* ctx, JSModuleDef* m);
int mds_ring_topk_register(JSContext* ctx, JSModuleDef* m);
int mds_linear_register(JSContext* ctx, JSModuleDef* m);
int mds_heap_register(JSContext* ctx, JSModuleDef* m);
int mds_ordered_register(JSContext* ctx, JSModuleDef* m);
int mds_ranges_zset_register(JSContext* ctx, JSModuleDef* m);
int mds_ast_register(JSContext* ctx, JSModuleDef* m);

#endif
#endif
