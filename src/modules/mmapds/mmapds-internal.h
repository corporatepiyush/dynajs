#ifndef MMAPDS_INTERNAL_H
#define MMAPDS_INTERNAL_H

#include "cutils.h"
#include "dyna-aio.h"
#include "dyna-arg.h"
#include "dyna-nat.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

// Binding-layer constants matching every standalone engine ABI (no shared core store/sys headers)
#define MDS_MIN_PART_SIZE (64u * 1024u)
#define MDS_MAX_PART_SIZE (64u * 1024u * 1024u)
#define MDS_DEFAULT_PART_SIZE MDS_MIN_PART_SIZE
#define MDS_MIN_META_PART_SIZE (16u * 1024u)
#define MDS_MAX_META_PART_SIZE (16u * 1024u * 1024u)
#define MDS_DEFAULT_META_PART_SIZE MDS_MIN_META_PART_SIZE
#define MDS_DEFAULT_MAX_RESIDENT (256ull * 1024ull * 1024ull)
#define MDS_SLAB_BYTES (64u * 1024u * 1024u)
#define MDS_INVALID_ID 0xFFFFFFFFu

typedef enum {
    MDS_KIND_NONE = 0,
    MDS_KIND_BLOOM = 1,
    MDS_KIND_CMS = 2,
    MDS_KIND_HLL = 3,
    MDS_KIND_CUCKOO = 4,
    MDS_KIND_BITSET = 5,
    MDS_KIND_FENWICK = 6,
    MDS_KIND_SEGTREE = 7,
    MDS_KIND_UNIONFIND = 8,
    MDS_KIND_CSRGRAPH = 9,
    MDS_KIND_BKDTREE = 10,
    MDS_KIND_KDTREE = 11,
    MDS_KIND_SUFFIXARRAY = 12,
    MDS_KIND_RSTARTREE = 13,
    MDS_KIND_RANGESET = 14,
    MDS_KIND_TDIGEST = 15,
    MDS_KIND_BTREE = 16,
    MDS_KIND_SORTEDSET = 17,
    MDS_KIND_SORTEDMAP = 18,
    MDS_KIND_RBTREE = 19,
    MDS_KIND_WBTREE = 20,
    MDS_KIND_SKIPLIST = 21,
    MDS_KIND_ORDEREDMAP = 22,
    MDS_KIND_RANGEMAP = 23,
    MDS_KIND_INTERVALTREE = 24,
    MDS_KIND_ZSET = 25,
    MDS_KIND_LRU = 26,
    MDS_KIND_MULTISET = 27,
    MDS_KIND_MULTIMAP = 28,
    MDS_KIND_BIMAP = 29,
    MDS_KIND_TABLE = 30,
    MDS_KIND_CONSISTENTHASH = 31,
    MDS_KIND_TOPK = 32,
    MDS_KIND_DEQUE = 33,
    MDS_KIND_RINGBUFFER = 34,
    MDS_KIND_LIST = 35,
    MDS_KIND_HEAP = 36,
    MDS_KIND_MINMAXHEAP = 37,
    MDS_KIND_INDEXEDHEAP = 38,
    MDS_KIND_ROARING = 39,
    MDS_KIND_GRAPH = 40,
    MDS_KIND_TRIE = 41,
    MDS_KIND_PATRICIA = 42,
    MDS_KIND_XARRAY = 43,
    MDS_KIND_INTERNER = 44,
    MDS_KIND_INVERTEDINDEX = 45,
    MDS_KIND_SYNTAXTREE = 46,
    MDS_KIND_DOC_STORE = 47,
    MDS_KIND_DOC_ID = 48,
    MDS_KIND_DOC_INDEX = 49,
    MDS_KIND_DOC_VEC = 50,
    MDS_KIND_DOC_FTS = 51,
    MDS_KIND_MAX = 52
} mds_kind_t;

typedef enum {
    MDS_OK = 0,
    MDS_ERR_OOM = -1,
    MDS_ERR_IO = -2,
    MDS_ERR_CORRUPT = -3,
    MDS_ERR_DIRTY = -4,
    MDS_ERR_LOCKED = -5,
    MDS_ERR_RDONLY = -6,
    MDS_ERR_INVALID = -7,
    MDS_ERR_NOTFOUND = -8,
    MDS_ERR_BUSY = -9,
    MDS_ERR_FULL = -10,
    MDS_ERR_TYPE = -11,
    MDS_ERR_CLOSED = -12
} mds_err_t;

typedef enum {
    MDS_VAL_UNDEF = 0,
    MDS_VAL_NULL = 1,
    MDS_VAL_BOOL = 2,
    MDS_VAL_I64 = 3,
    MDS_VAL_F64 = 4,
    MDS_VAL_STR_INLINE = 5,
    MDS_VAL_STR_REF = 6,
    MDS_VAL_BYTES_REF = 7,
    MDS_VAL_BLOB_REF = 8
} mds_val_tag_t;

#define MDS_VAL_META_CHUNKED (1u << 0)
#define MDS_VAL_INLINE_MAX 14u

typedef struct {
    const char* path;
    uint32_t partition_size;
    uint32_t meta_partition_size;
    uint64_t max_resident_bytes;
    uint8_t read_only;
    uint8_t preload;
} mds_opts_t;

typedef struct {
    uint64_t partition_size;
    uint64_t meta_partition_size;
    uint64_t max_resident_bytes;
    uint64_t part_count;
    uint64_t meta_part_count;
    uint64_t live_parts;
    uint64_t dirty_parts;
    uint64_t slab_count;
    uint64_t mapped_slabs;
    uint64_t mapped_bytes;
    uint64_t resident_bytes;
    uint64_t disk_bytes;
    uint64_t bg_hints;
    uint64_t persist_count;
    uint8_t is_disk;
    uint8_t read_only;
    uint8_t using_mmap;
} mds_stats_t;

typedef struct {
    uint64_t lo;
    uint64_t hi;
} dval_t;

_Static_assert(sizeof(dval_t) == 16, "dval_t must be 16 bytes");

static inline int mds_is_pow2_u32(uint32_t v)
{
    return v != 0 && (v & (v - 1u)) == 0;
}

static inline uint64_t mds_f64_to_ord(double d)
{
    if (d != d)
        return 0xFFF8000000000000ull;
    if (d == 0.0)
        d = 0.0;
    uint64_t u;
    memcpy(&u, &d, 8);
    uint64_t mask = (u & (1ull << 63)) ? ~0ull : (1ull << 63);
    return u ^ mask;
}

static inline double mds_ord_to_f64(uint64_t o)
{
    uint64_t mask = (o & (1ull << 63)) ? (1ull << 63) : ~0ull;
    uint64_t u = o ^ mask;
    double d;
    memcpy(&d, &u, 8);
    return d;
}

static inline uint8_t dval_tag(dval_t v) { return (uint8_t)(v.lo & 0xFFu); }
static inline uint8_t dval_meta(dval_t v) { return (uint8_t)((v.lo >> 8) & 0xFFu); }
static inline dval_t dval_undef(void) { dval_t v = { (uint64_t)MDS_VAL_UNDEF, 0u }; return v; }
static inline dval_t dval_null(void) { dval_t v = { (uint64_t)MDS_VAL_NULL, 0u }; return v; }
static inline dval_t dval_bool(int b) { dval_t v = { (uint64_t)MDS_VAL_BOOL | ((uint64_t)(b ? 1u : 0u) << 8), 0u }; return v; }
static inline dval_t dval_i64(int64_t x) { dval_t v = { (uint64_t)MDS_VAL_I64, (uint64_t)x }; return v; }
static inline dval_t dval_f64(double d) { uint64_t b; memcpy(&b, &d, 8); dval_t v = { (uint64_t)MDS_VAL_F64, b }; return v; }
static inline int dval_as_bool(dval_t v) { return dval_meta(v) != 0u; }
static inline int64_t dval_as_i64(dval_t v) { return (int64_t)v.hi; }
static inline double dval_as_f64(dval_t v) { double d; memcpy(&d, &v.hi, 8); return d; }
static inline int dval_is_ref(dval_t v)
{
    uint8_t t = dval_tag(v);
    return t == MDS_VAL_STR_REF || t == MDS_VAL_BYTES_REF || t == MDS_VAL_BLOB_REF;
}
static inline size_t dval_inline_str_bytes(dval_t v, char out[15])
{
    uint8_t raw[16];
    memcpy(raw, &v, 16u);
    size_t len = raw[1];
    if (len > MDS_VAL_INLINE_MAX)
        len = MDS_VAL_INLINE_MAX;
    memcpy(out, raw + 2, MDS_VAL_INLINE_MAX);
    out[len] = '\0';
    return len;
}

typedef int (*mds_open_store_fn)(mds_kind_t kind, const mds_opts_t* opts, void** out_st);
typedef int (*mds_validate_store_fn)(void* st);

typedef struct mds_store_ops {
    int (*close_fn)(void* st);
    int (*is_readonly)(const void* st);
    int (*promote_if_heap)(void* st);
    int (*verify)(void* st);
    void (*evict_cold)(void* st);
    int (*compact)(void* st);
    void (*stats)(void* st, mds_stats_t* out);
    int (*persist_prep)(void* st, void** out_plan);
    int (*persist_sync_data)(void* plan, int full);
    int (*persist_commit_meta)(void* plan, int full, int* out_clean);
    int (*persist_sync_meta)(void* plan, int full);
    void (*persist_finish_meta)(void* plan, int sync_rc);
    void (*persist_plan_release)(void* plan);
    uint64_t (*val_pin)(void* st);
    void (*val_unpin_only)(void* st, uint64_t epoch);
    int (*val_has_retired)(const void* st);
    void (*val_sweep)(void* st, int force_all);
    int (*dval_make_str)(void* st, uint32_t* bp, const char* s, size_t len, dval_t* out);
    int (*dval_make_bytes)(void* st, uint32_t* bp, const uint8_t* p, size_t len, dval_t* out);
    int (*dval_make_blob)(void* st, uint32_t* bp, const uint8_t* p, size_t len, dval_t* out);
    int (*dval_pin_ro)(void* st, dval_t v, const uint8_t** ptr, size_t* len, uint32_t* pid);
    void (*dval_unpin_ro)(void* st, uint32_t pid);
    int (*dval_read_payload)(void* st, dval_t v, uint8_t** buf, size_t* len);
    void (*dval_release)(void* st, dval_t v);
} mds_store_ops_t;

#define MDS_COPY_OPTS(dst, src) \
    do { \
        memset(&(dst), 0, sizeof(dst)); \
        (dst).path = (src).path; \
        (dst).partition_size = (src).partition_size; \
        (dst).meta_partition_size = (src).meta_partition_size; \
        (dst).max_resident_bytes = (src).max_resident_bytes; \
        (dst).read_only = (src).read_only; \
        (dst).preload = (src).preload; \
    } while (0)

#define MDS_DEFINE_STORE_OPS_BASE(opname, pfx) \
    static int opname##_close(void* st) { return pfx##_store_close((pfx##_store_t*)st); } \
    static int opname##_is_ro(const void* st) { return pfx##_store_is_readonly((const pfx##_store_t*)st); } \
    static int opname##_promote(void* st) { return pfx##_store_promote_if_heap((pfx##_store_t*)st); } \
    static int opname##_verify(void* st) { return pfx##_store_verify((pfx##_store_t*)st); } \
    static void opname##_evict(void* st) { pfx##_store_evict_cold((pfx##_store_t*)st); } \
    static void opname##_stats(void* st, mds_stats_t* out) { \
        pfx##_stats_t s; \
        pfx##_store_stats((pfx##_store_t*)st, &s); \
        memcpy(out, &s, sizeof(*out)); \
    } \
    static int opname##_pprep(void* st, void** out_plan) { \
        pfx##_persist_plan_t* p = (pfx##_persist_plan_t*)calloc(1, sizeof(*p)); \
        if (!p) return MDS_ERR_OOM; \
        pfx##_persist_plan_init(p); \
        int rc = pfx##_store_persist_prep((pfx##_store_t*)st, p); \
        if (rc != MDS_OK) { pfx##_persist_plan_free(p); free(p); return rc; } \
        *out_plan = p; \
        return MDS_OK; \
    } \
    static int opname##_psdata(void* plan, int full) { return pfx##_store_persist_sync_data((pfx##_persist_plan_t*)plan, full); } \
    static int opname##_pcmeta(void* plan, int full, int* oc) { return pfx##_store_persist_commit_meta((pfx##_persist_plan_t*)plan, full, oc); } \
    static int opname##_psmeta(void* plan, int full) { return pfx##_store_persist_sync_meta((pfx##_persist_plan_t*)plan, full); } \
    static void opname##_pfmeta(void* plan, int rc) { pfx##_store_persist_finish_meta((pfx##_persist_plan_t*)plan, rc); } \
    static void opname##_pfree(void* plan) { \
        if (!plan) return; \
        pfx##_persist_plan_free((pfx##_persist_plan_t*)plan); \
        free(plan); \
    } \
    static inline __attribute__((unused)) int opname##_create_st(mds_kind_t k, const mds_opts_t* opts, pfx##_store_t** out_st) { \
        pfx##_opts_t po; \
        MDS_COPY_OPTS(po, *opts); \
        return pfx##_store_create((pfx##_kind_t)k, &po, out_st); \
    } \
    static inline __attribute__((unused)) int opname##_open_st(mds_kind_t k, const mds_opts_t* opts, void** out_st) { \
        pfx##_opts_t po; \
        MDS_COPY_OPTS(po, *opts); \
        pfx##_store_t* st = NULL; \
        int rc = pfx##_store_open((pfx##_kind_t)k, &po, &st); \
        *out_st = st; \
        return rc; \
    }

#define MDS_DEFINE_STORE_OPS_NOCOMPACT(opname, pfx) \
    MDS_DEFINE_STORE_OPS_BASE(opname, pfx) \
    static const mds_store_ops_t opname = { \
        .close_fn = opname##_close, .is_readonly = opname##_is_ro, .promote_if_heap = opname##_promote, \
        .verify = opname##_verify, .evict_cold = opname##_evict, \
        .stats = opname##_stats, .persist_prep = opname##_pprep, .persist_sync_data = opname##_psdata, \
        .persist_commit_meta = opname##_pcmeta, .persist_sync_meta = opname##_psmeta, \
        .persist_finish_meta = opname##_pfmeta, .persist_plan_release = opname##_pfree, \
    }

#define MDS_DEFINE_STORE_OPS(opname, pfx, ds_compact_expr) \
    MDS_DEFINE_STORE_OPS_BASE(opname, pfx) \
    static int opname##_compact(void* st) { \
        pfx##_store_t* s = (pfx##_store_t*)st; \
        int rc = (ds_compact_expr); \
        if (rc == MDS_OK) \
            rc = pfx##_store_compact(s); \
        return rc; \
    } \
    static const mds_store_ops_t opname = { \
        .close_fn = opname##_close, .is_readonly = opname##_is_ro, .promote_if_heap = opname##_promote, \
        .verify = opname##_verify, .evict_cold = opname##_evict, .compact = opname##_compact, \
        .stats = opname##_stats, .persist_prep = opname##_pprep, .persist_sync_data = opname##_psdata, \
        .persist_commit_meta = opname##_pcmeta, .persist_sync_meta = opname##_psmeta, \
        .persist_finish_meta = opname##_pfmeta, .persist_plan_release = opname##_pfree, \
    }

#define MDS_DEFINE_VAL_STORE_OPS(opname, pfx, ds_compact_expr) \
    MDS_DEFINE_STORE_OPS_BASE(opname, pfx) \
    static int opname##_compact(void* st) { \
        pfx##_store_t* s = (pfx##_store_t*)st; \
        int rc = (ds_compact_expr); \
        if (rc == MDS_OK) { \
            pfx##_store_val_sweep(s, 0); \
            rc = pfx##_store_compact(s); \
        } \
        return rc; \
    } \
    static uint64_t opname##_vpin(void* st) { return pfx##_store_val_pin((pfx##_store_t*)st); } \
    static void opname##_vunpin(void* st, uint64_t ep) { pfx##_store_val_unpin_only((pfx##_store_t*)st, ep); } \
    static int opname##_vhret(const void* st) { return pfx##_store_val_has_retired((const pfx##_store_t*)st); } \
    static void opname##_vsweep(void* st, int fa) { pfx##_store_val_sweep((pfx##_store_t*)st, fa); } \
    static int opname##_dmstr(void* st, uint32_t* bp, const char* s, size_t n, dval_t* out) { \
        pfx##_dval_t v; \
        int rc = pfx##_dval_make_str((pfx##_store_t*)st, bp, s, n, &v); \
        if (rc == MDS_OK && out) { out->lo = v.lo; out->hi = v.hi; } \
        return rc; \
    } \
    static int opname##_dmbytes(void* st, uint32_t* bp, const uint8_t* p, size_t n, dval_t* out) { \
        pfx##_dval_t v; \
        int rc = pfx##_dval_make_bytes((pfx##_store_t*)st, bp, p, n, &v); \
        if (rc == MDS_OK && out) { out->lo = v.lo; out->hi = v.hi; } \
        return rc; \
    } \
    static int opname##_dmblob(void* st, uint32_t* bp, const uint8_t* p, size_t n, dval_t* out) { \
        pfx##_dval_t v; \
        int rc = pfx##_dval_make_blob((pfx##_store_t*)st, bp, p, n, &v); \
        if (rc == MDS_OK && out) { out->lo = v.lo; out->hi = v.hi; } \
        return rc; \
    } \
    static int opname##_dpin(void* st, dval_t v, const uint8_t** ptr, size_t* n, uint32_t* pid) { \
        pfx##_dval_t pv = { v.lo, v.hi }; \
        return pfx##_dval_pin_ro((pfx##_store_t*)st, pv, ptr, n, pid); \
    } \
    static void opname##_dunpin(void* st, uint32_t pid) { pfx##_dval_unpin_ro((pfx##_store_t*)st, pid); } \
    static int opname##_dread(void* st, dval_t v, uint8_t** buf, size_t* n) { \
        pfx##_dval_t pv = { v.lo, v.hi }; \
        return pfx##_dval_read_payload((pfx##_store_t*)st, pv, buf, n); \
    } \
    static void opname##_drel(void* st, dval_t v) { \
        pfx##_dval_t pv = { v.lo, v.hi }; \
        pfx##_dval_release((pfx##_store_t*)st, pv); \
    } \
    static const mds_store_ops_t opname = { \
        .close_fn = opname##_close, .is_readonly = opname##_is_ro, .promote_if_heap = opname##_promote, \
        .verify = opname##_verify, .evict_cold = opname##_evict, .compact = opname##_compact, \
        .stats = opname##_stats, .persist_prep = opname##_pprep, .persist_sync_data = opname##_psdata, \
        .persist_commit_meta = opname##_pcmeta, .persist_sync_meta = opname##_psmeta, \
        .persist_finish_meta = opname##_pfmeta, .persist_plan_release = opname##_pfree, \
        .val_pin = opname##_vpin, .val_unpin_only = opname##_vunpin, \
        .val_has_retired = opname##_vhret, .val_sweep = opname##_vsweep, \
        .dval_make_str = opname##_dmstr, .dval_make_bytes = opname##_dmbytes, .dval_make_blob = opname##_dmblob, \
        .dval_pin_ro = opname##_dpin, .dval_unpin_ro = opname##_dunpin, .dval_read_payload = opname##_dread, \
        .dval_release = opname##_drel, \
    }; \
    static inline __attribute__((unused)) int opname##_js_to_dval(JSContext* ctx, pfx##_store_t* st, uint32_t* bp, JSValueConst v, \
        pfx##_dval_t* out) { \
        dval_t dv = dval_undef(); \
        int rc = mds_js_to_dval_ops(ctx, &opname, st, bp, v, &dv); \
        if (rc == 0 && out) { out->lo = dv.lo; out->hi = dv.hi; } \
        return rc; \
    } \
    static inline __attribute__((unused)) JSValue opname##_dval_to_js(JSContext* ctx, pfx##_store_t* st, pfx##_dval_t v) { \
        dval_t dv = { v.lo, v.hi }; \
        return mds_dval_to_js_ops(ctx, &opname, st, dv); \
    }

typedef struct mds_js_guard mds_js_guard_t;
typedef struct mds_persist_fiber mds_persist_fiber_t;

typedef struct mds_js_obj {
    void* st;
    const mds_store_ops_t* ops;
    mds_kind_t kind;
    pthread_rwlock_t io_rwlock;
    pthread_t js_tid;
    mds_js_guard_t* guard_top;
    mds_persist_fiber_t* persist_q_head;
    mds_persist_fiber_t* persist_q_tail;
    uint32_t worker_jobs;
    uint8_t locks_init;
    uint8_t js_lock_mode;
    uint8_t persist_in_flight;
    uint8_t pad0;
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

int mds_is_plain_object(JSContext* ctx, JSValueConst v);
int mds_js_is_plain_opts(JSContext* ctx, JSValueConst v);
JSValue mds_js_get_own_prop(JSContext* ctx, JSValueConst obj, const char* name);
int mds_js_parse_opts(JSContext* ctx, JSValueConst opt_val, const char* preset_path, mds_opts_t* out,
    const char** out_path_hold, JSValue* out_path_val, const char* who);
void mds_js_release_opts(JSContext* ctx, const char* path_hold, JSValue path_val);
JSValue mds_js_throw(JSContext* ctx, int err, const char* who);

int mds_js_to_dval_ops(JSContext* ctx, const mds_store_ops_t* ops, void* st, uint32_t* active_blob_part,
    JSValueConst v, dval_t* out);
JSValue mds_dval_to_js_ops(JSContext* ctx, const mds_store_ops_t* ops, void* st, dval_t v);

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

JSValue mds_js_common_persist(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv,
    JSClassID class_id, const char* who);
JSValue mds_js_common_verify(JSContext* ctx, JSValueConst this_val, JSClassID class_id, const char* who);
JSValue mds_js_common_evict_cold(JSContext* ctx, JSValueConst this_val, JSClassID class_id, const char* who);
JSValue mds_js_common_compact(JSContext* ctx, JSValueConst this_val, JSClassID class_id, const char* who);
JSValue mds_js_common_stats(JSContext* ctx, JSValueConst this_val, JSClassID class_id, const char* who);
void mds_js_common_dispose(void* native);

int mds_js_parse_seed(JSContext* ctx, JSValueConst opt_val, uint64_t* out_seed, const char* who);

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
JSValue mds_js_open_common(JSContext* ctx, int argc, JSValueConst* argv, mds_kind_t kind, JSClassID cid,
    const mds_store_ops_t* ops, mds_open_store_fn open_fn, mds_validate_store_fn validate_fn, const char* who);
JSValue mds_js_take_ta(JSContext* ctx, void* owned_buf, size_t bytes, const char* ctor_name);
JSValue mds_js_copy_ta(JSContext* ctx, const void* src, size_t bytes, const char* ctor_name);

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
