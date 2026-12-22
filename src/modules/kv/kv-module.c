#include "dyna-nat.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_KV)

#include "core/dyn-kv.h"
#include "cutils.h"

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define KV_SAFE_INT 9007199254740991ull
#define KV_LIMIT_DEFAULT 65536u
#define KV_LIMIT_MAX (1u << 20)
#define KV_SIZE_OPT_MAX (1u << 30)
#define KV_L0_MAX 1000000u
#define KV_MULT_MAX 100u
#define KV_SCAN_BYTES_MAX (128u << 20)
#define KV_KEY_INLINE 128u
#define KV_VAL_INLINE 256u
#define KV_GROUP_MAX 64u
#define KV_GROUP_MAX_BYTES (16u << 20)

static JSClassID kv_class_id;
static JSClassID kv_snap_class_id;

typedef struct kv_handle kv_handle_t;
typedef struct kv_snap_node kv_snap_node_t;
typedef struct kv_job kv_job_t;
typedef struct kv_wreq kv_wreq_t;

struct kv_wreq {
    kv_wreq_t* next;
    kv_batch_t batch;
    size_t batch_tracked;
    int sync;
    JSValue resolve;
    JSValue reject;
};

struct kv_snap_node {
    /* owns one ref on h; freed by kv_snap_unref when refcount reaches zero */
    kv_handle_t* h;
    kv_snap_t* snap;
    uint64_t seq;
    _Atomic uint32_t refcount;
    _Atomic int closed;
    kv_snap_node_t *prev, *next;
};

struct kv_handle {
    /* Lock order: write_mu before rw when holding both. Readers take rw rdlock only. */
    pthread_mutex_t write_mu;
    pthread_rwlock_t rw;
    /* Event-loop WAL group-commit queue (JS-thread owned; 1 drain fiber -> 0 pool starvation). */
    kv_wreq_t *wq_head, *wq_tail;
    int wq_active;
    /* store is owned here until kv_handle_close_locked frees it */
    kv_store_t* store;
    kv_snap_node_t *snaps_head, *snaps_tail;
    size_t tracked;
    _Atomic uint32_t refcount;
    _Atomic int closed;
};

typedef struct {
    uint8_t* p;
    size_t len;
    int heap;
} kv_buf_t;

typedef struct {
    kv_buf_t key, val;
} kv_pair_t;

typedef struct {
    size_t koff, klen, voff, vlen;
} kv_span_t;

struct kv_job {
    kv_handle_t* h;
    kv_snap_node_t* sn;
    kv_job_t* wq_next;
    char* dir;
    kv_store_opts_t opts;
    kv_buf_t key, val, start, end;
    kv_batch_t batch;
    size_t batch_tracked;
    uint8_t* arena;
    size_t arena_len, arena_cap;
    kv_span_t* spans;
    kv_pair_t* pairs;
    size_t npairs, cap_pairs, scan_bytes, ring_head;
    kv_store_info_t info;
    kv_snap_t* new_snap;
    uint64_t snap_seq;
    uint32_t limit;
    int sync, has_end, reverse, found, has_only, rc, wq_done, wq_leader;
    uint8_t key_inl[KV_KEY_INLINE];
    uint8_t val_inl[KV_VAL_INLINE];
};

static void kv_buf_free(kv_buf_t* b)
{
    if (b->heap)
        dyn_nat_free(b->p);
    b->p = NULL;
    b->len = 0;
    b->heap = 0;
}

static void kv_rw_unlock_w(void* ud)
{
    kv_handle_t* h = ud;
    pthread_rwlock_unlock(&h->rw);
}

static void kv_rw_lock_w(void* ud)
{
    kv_handle_t* h = ud;
    pthread_rwlock_wrlock(&h->rw);
}

static inline void kv_wlock(kv_handle_t* h)
{
    pthread_mutex_lock(&h->write_mu);
    pthread_rwlock_wrlock(&h->rw);
}

static inline void kv_wunlock(kv_handle_t* h)
{
    pthread_rwlock_unlock(&h->rw);
    pthread_mutex_unlock(&h->write_mu);
}

static void kv_handle_ref(kv_handle_t* h)
{
    atomic_fetch_add_explicit(&h->refcount, 1u, memory_order_relaxed);
}

static int kv_handle_close_locked(kv_handle_t* h)
{
    kv_snap_node_t* sn;
    int rc = KV_OK;
    if (atomic_load_explicit(&h->closed, memory_order_acquire))
        return KV_OK;
    atomic_store_explicit(&h->closed, 1, memory_order_release);
    sn = h->snaps_head;
    while (sn) {
        kv_snap_node_t* next = sn->next;
        atomic_store_explicit(&sn->closed, 1, memory_order_release);
        sn->prev = NULL;
        sn->next = NULL;
        if (h->store && sn->snap)
            kv_store_unsnap(h->store, sn->snap);
        sn->snap = NULL;
        sn = next;
    }
    h->snaps_head = NULL;
    h->snaps_tail = NULL;
    if (h->store) {
        rc = kv_store_close(h->store);
        h->store = NULL;
    }
    return rc;
}

static void kv_handle_unref(kv_handle_t* h)
{
    if (!h)
        return;
    if (atomic_fetch_sub_explicit(&h->refcount, 1u, memory_order_acq_rel) != 1u)
        return;
    (void)kv_handle_close_locked(h);
    if (h->tracked) {
        dyn_nat_untrack(h->tracked);
        h->tracked = 0;
    }
    pthread_rwlock_destroy(&h->rw);
    pthread_mutex_destroy(&h->write_mu);
    free(h);
}

static void kv_res_dispose(void* native)
{
    kv_handle_t* h = native;
    if (!h)
        return;
    kv_wlock(h);
    (void)kv_handle_close_locked(h);
    kv_wunlock(h);
    kv_handle_unref(h);
}

static void kv_snap_ref(kv_snap_node_t* sn)
{
    atomic_fetch_add_explicit(&sn->refcount, 1u, memory_order_relaxed);
}

static void kv_snap_unref(kv_snap_node_t* sn)
{
    kv_handle_t* h;
    if (!sn)
        return;
    if (atomic_fetch_sub_explicit(&sn->refcount, 1u, memory_order_acq_rel) != 1u)
        return;
    h = sn->h;
    kv_handle_unref(h);
    free(sn);
}

static void kv_snap_dispose(void* native)
{
    kv_snap_node_t* sn = native;
    kv_handle_t* h;
    if (!sn)
        return;
    h = sn->h;
    kv_wlock(h);
    if (!atomic_load_explicit(&sn->closed, memory_order_acquire)) {
        atomic_store_explicit(&sn->closed, 1, memory_order_release);
        if (sn->prev)
            sn->prev->next = sn->next;
        else
            h->snaps_head = sn->next;
        if (sn->next)
            sn->next->prev = sn->prev;
        else
            h->snaps_tail = sn->prev;
        sn->prev = NULL;
        sn->next = NULL;
        if (h->store && sn->snap)
            kv_store_unsnap(h->store, sn->snap);
        sn->snap = NULL;
    }
    kv_wunlock(h);
    kv_snap_unref(sn);
}

static const JSClassDef kv_class = {
    "KV",
    .finalizer = dyn_res_finalizer,
};

static const JSClassDef kv_snap_class = {
    "KVSnapshot",
    .finalizer = dyn_res_finalizer,
};

static void kv_job_free(kv_job_t* j)
{
    size_t i;
    if (!j)
        return;
    if (j->new_snap && j->h) {
        kv_wlock(j->h);
        if (j->h->store)
            kv_store_unsnap(j->h->store, j->new_snap);
        kv_wunlock(j->h);
        j->new_snap = NULL;
    }
    kv_snap_unref(j->sn);
    kv_handle_unref(j->h);
    dyn_nat_free(j->dir);
    kv_buf_free(&j->key);
    kv_buf_free(&j->val);
    kv_buf_free(&j->start);
    kv_buf_free(&j->end);
    kv_batch_free(&j->batch);
    if (j->batch_tracked)
        dyn_nat_untrack(j->batch_tracked);
    dyn_nat_free(j->arena);
    dyn_nat_free(j->spans);
    for (i = 0; j->pairs && i < j->npairs; i++) {
        kv_buf_free(&j->pairs[i].key);
        kv_buf_free(&j->pairs[i].val);
    }
    dyn_nat_free(j->pairs);
    free(j);
}

static kv_job_t* kv_job_new(JSContext* ctx)
{
    kv_job_t* j = malloc(sizeof *j);
    if (!j) {
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    memset(j, 0, offsetof(kv_job_t, key_inl));
    kv_batch_init(&j->batch);
    return j;
}

static JSValue kv_rejected(JSContext* ctx)
{
    JSValue funcs[2], p, e, r;
    if (JS_HasUncatchableException(ctx))
        return JS_EXCEPTION;
    e = JS_GetException(ctx);
    p = JS_NewPromiseCapability(ctx, funcs);
    if (!JS_IsException(p)) {
        r = JS_Call(ctx, funcs[1], JS_UNDEFINED, 1, (JSValueConst*)&e);
        if (JS_IsException(r)) {
            JS_FreeValue(ctx, p);
            p = JS_EXCEPTION;
        }
        JS_FreeValue(ctx, r);
        JS_FreeValue(ctx, funcs[0]);
        JS_FreeValue(ctx, funcs[1]);
    }
    JS_FreeValue(ctx, e);
    return p;
}

static JSValue kv_throw(JSContext* ctx, int rc, const char* who)
{
    if (rc == KV_ENOMEM)
        return JS_ThrowOutOfMemory(ctx);
    if (rc == KV_EINVAL)
        return JS_ThrowRangeError(ctx, "KV.%s: invalid argument or limit exceeded", who);
    if (rc == KV_EBUSY)
        return JS_ThrowInternalError(ctx, "KV.%s: store directory is already locked", who);
    if (rc == KV_ECORRUPT)
        return JS_ThrowSyntaxError(ctx, "KV.%s: store is corrupt", who);
    return JS_ThrowInternalError(ctx, "KV.%s: I/O error", who);
}

static JSValue kv_start(JSContext* ctx, DynFiberEntry* entry, kv_job_t* j)
{
    JSValue p = dyn_fiber_start(ctx, entry, j);
    if (JS_IsException(p))
        kv_job_free(j);
    return p;
}

static int kv_check_opts(JSContext* ctx, JSValueConst opts, const char* const* keys, int nkeys, const char* fn)
{
    JSPropertyEnum* syms = NULL;
    uint32_t nsyms = 0;
    int arr;
    if (JS_IsUndefined(opts))
        return 0;
    arr = JS_IsArray(ctx, opts);
    if (arr < 0)
        return -1;
    if (!JS_IsObject(opts) || arr || JS_IsFunction(ctx, opts) || JS_GetBufferKind(opts) != JS_BUFFER_KIND_NONE) {
        JS_ThrowTypeError(ctx, "%s: options must be a plain object", fn);
        return -1;
    }
    if (dyn_opts_strict(ctx, opts, keys, nkeys))
        return -1;
    if (JS_GetOwnPropertyNames(ctx, &syms, &nsyms, opts, JS_GPN_SYMBOL_MASK | JS_GPN_ENUM_ONLY))
        return -1;
    if (nsyms > 0) {
        JS_FreePropertyEnum(ctx, syms, nsyms);
        JS_ThrowTypeError(ctx, "%s: symbol option keys are not allowed", fn);
        return -1;
    }
    JS_FreePropertyEnum(ctx, syms, nsyms);
    return 0;
}

static int kv_opt_u64(JSContext* ctx, JSValueConst opts, const char* name, uint64_t lo, uint64_t hi, const char* fn,
    int* set, uint64_t* out)
{
    JSValue v;
    double d;
    if (JS_IsUndefined(opts))
        return 0;
    v = JS_GetPropertyStr(ctx, opts, name);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsNumber(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "%s: %s must be a number", fn, name);
        return -1;
    }
    if (JS_ToFloat64(ctx, &d, v)) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    JS_FreeValue(ctx, v);
    if (!isfinite(d) || d != floor(d) || d < (double)lo || d > (double)hi) {
        JS_ThrowRangeError(ctx, "%s: %s must be an integer in %llu..%llu", fn, name, (unsigned long long)lo,
            (unsigned long long)hi);
        return -1;
    }
    *out = (uint64_t)d;
    if (set)
        *set = 1;
    return 0;
}

static int kv_opt_bool(JSContext* ctx, JSValueConst opts, const char* name, const char* fn, int* out)
{
    JSValue v;
    int b;
    if (JS_IsUndefined(opts))
        return 0;
    v = JS_GetPropertyStr(ctx, opts, name);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsBool(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "%s: %s must be a boolean", fn, name);
        return -1;
    }
    b = JS_ToBool(ctx, v);
    JS_FreeValue(ctx, v);
    if (b < 0)
        return -1;
    *out = b;
    return 0;
}

typedef struct {
    const uint8_t* p;
    size_t len;
    const char* cstr;
    JSValue ab;
} kv_borrow_t;

static void kv_borrow_end(JSContext* ctx, kv_borrow_t* b)
{
    if (b->cstr)
        JS_FreeCString(ctx, b->cstr);
    if (!JS_IsUndefined(b->ab))
        JS_FreeValue(ctx, b->ab);
    b->p = NULL;
    b->len = 0;
    b->cstr = NULL;
    b->ab = JS_UNDEFINED;
}

/* Borrows JS bytes for one synchronous copy into native memory; caller must release with kv_borrow_end. */
static int kv_borrow_bytes(JSContext* ctx, JSValueConst v, size_t max_len, const char* what, kv_borrow_t* out)
{
    int kind;
    size_t off = 0, len = 0, total = 0, bpe = 1;
    const uint8_t* base = NULL;
    out->p = NULL;
    out->len = 0;
    out->cstr = NULL;
    out->ab = JS_UNDEFINED;
    if (JS_IsString(v)) {
        const char* s = JS_ToCStringLen(ctx, &len, v);
        if (!s)
            return -1;
        if (len > max_len) {
            JS_FreeCString(ctx, s);
            JS_ThrowRangeError(ctx, "%s exceeds maximum length of %zu bytes", what, max_len);
            return -1;
        }
        out->p = (const uint8_t*)s;
        out->len = len;
        out->cstr = s;
        return 0;
    }
    kind = JS_GetBufferKind(v);
    if (kind == JS_BUFFER_KIND_BUFFER && !JS_IsSharedArrayBuffer(v)) {
        base = JS_GetArrayBuffer(ctx, &total, v);
        if (!base && JS_HasException(ctx))
            return -1;
        len = total;
    } else if (kind == JS_BUFFER_KIND_VIEW) {
        JSValue ab = JS_GetArrayBufferView(ctx, v, &off, &len, &bpe);
        if (JS_IsException(ab))
            return -1;
        if (bpe != 1) {
            JS_FreeValue(ctx, ab);
            JS_ThrowTypeError(ctx, "%s must be a string, Uint8Array, Int8Array, Uint8ClampedArray, DataView or ArrayBuffer",
                what);
            return -1;
        }
        base = JS_GetArrayBuffer(ctx, &total, ab);
        if (!base && JS_HasException(ctx)) {
            JS_FreeValue(ctx, ab);
            return -1;
        }
        if (!base)
            total = 0;
        if (off > total || len > total - off) {
            JS_FreeValue(ctx, ab);
            JS_ThrowTypeError(ctx, "%s view is out of bounds or detached", what);
            return -1;
        }
        out->ab = ab;
    } else {
        JS_ThrowTypeError(ctx, "%s must be a string, Uint8Array, Int8Array, Uint8ClampedArray, DataView or ArrayBuffer",
            what);
        return -1;
    }
    if (len > max_len) {
        kv_borrow_end(ctx, out);
        JS_ThrowRangeError(ctx, "%s exceeds maximum length of %zu bytes", what, max_len);
        return -1;
    }
    out->p = base ? base + off : (const uint8_t*)"";
    out->len = len;
    return 0;
}

/* Copies JS bytes once into inline scratch or a tracked native buffer so SharedArrayBuffer writers cannot race. */
static int kv_copy_bytes_inl(JSContext* ctx, JSValueConst v, size_t max_len, const char* what, uint8_t* inl,
    size_t inl_cap, kv_buf_t* out)
{
    kv_borrow_t b;
    if (kv_borrow_bytes(ctx, v, max_len, what, &b))
        return -1;
    if (inl && b.len <= inl_cap) {
        if (b.len)
            memcpy(inl, b.p, b.len);
        out->p = inl;
        out->len = b.len;
        out->heap = 0;
    } else {
        uint8_t* copy = dyn_nat_malloc(b.len ? b.len : 1);
        if (!copy) {
            kv_borrow_end(ctx, &b);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        if (b.len)
            memcpy(copy, b.p, b.len);
        out->p = copy;
        out->len = b.len;
        out->heap = 1;
    }
    kv_borrow_end(ctx, &b);
    return 0;
}

static kv_handle_t* kv_get_handle(JSContext* ctx, JSValueConst this_val)
{
    kv_handle_t* h = dyn_res_native(ctx, this_val, kv_class_id);
    if (!h)
        return NULL;
    if (atomic_load_explicit(&h->closed, memory_order_acquire)) {
        JS_ThrowTypeError(ctx, "KV is closed");
        return NULL;
    }
    return h;
}

static kv_snap_node_t* kv_get_snap(JSContext* ctx, JSValueConst this_val)
{
    kv_snap_node_t* sn = dyn_res_native(ctx, this_val, kv_snap_class_id);
    if (!sn)
        return NULL;
    if (atomic_load_explicit(&sn->closed, memory_order_acquire)
        || atomic_load_explicit(&sn->h->closed, memory_order_acquire)) {
        JS_ThrowTypeError(ctx, "KVSnapshot is closed");
        return NULL;
    }
    return sn;
}

static JSValue kv_open_entry(JSContext* ctx, void* arg)
{
    kv_job_t* j = arg;
    kv_store_t* store = NULL;
    kv_handle_t* h = NULL;
    JSValue res;
    if (j->opts.cache_bytes && dyn_nat_track(j->opts.cache_bytes)) {
        kv_job_free(j);
        return JS_ThrowOutOfMemory(ctx);
    }
    j->rc = DYN_OFFLOAD_IO(kv_store_open(j->dir, &j->opts, &store));
    if (j->rc != KV_OK) {
        if (j->opts.cache_bytes)
            dyn_nat_untrack(j->opts.cache_bytes);
        res = kv_throw(ctx, j->rc, "open");
        kv_job_free(j);
        return res;
    }
    h = calloc(1, sizeof *h);
    if (!h) {
        (void)DYN_OFFLOAD_IO(kv_store_close(store));
        if (j->opts.cache_bytes)
            dyn_nat_untrack(j->opts.cache_bytes);
        kv_job_free(j);
        return JS_ThrowOutOfMemory(ctx);
    }
    if (pthread_mutex_init(&h->write_mu, NULL) != 0) {
        free(h);
        (void)DYN_OFFLOAD_IO(kv_store_close(store));
        if (j->opts.cache_bytes)
            dyn_nat_untrack(j->opts.cache_bytes);
        kv_job_free(j);
        return JS_ThrowOutOfMemory(ctx);
    }
    if (pthread_rwlock_init(&h->rw, NULL) != 0) {
        pthread_mutex_destroy(&h->write_mu);
        free(h);
        (void)DYN_OFFLOAD_IO(kv_store_close(store));
        if (j->opts.cache_bytes)
            dyn_nat_untrack(j->opts.cache_bytes);
        kv_job_free(j);
        return JS_ThrowOutOfMemory(ctx);
    }
    kv_store_set_lock_hooks(store, kv_rw_unlock_w, kv_rw_lock_w, h);
    h->store = store;
    h->tracked = j->opts.cache_bytes;
    atomic_init(&h->refcount, 1u);
    atomic_init(&h->closed, 0);
    kv_job_free(j);
    return dyn_res_wrap(ctx, JS_UNDEFINED, kv_class_id, h, kv_res_dispose);
}

static JSValue kv_open(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = {
        "flushBytes", "cacheBytes", "blockSize", "bloomBits",
        "l0Trigger", "l0Stop", "levelBytes", "levelMult",
        "tableBytes", "manifestBytes", "background",
    };
    kv_job_t* j;
    const char* dir = NULL;
    size_t dlen = 0;
    uint64_t u = 0;
    int set = 0, is_path = 0;
    (void)this_val;
    if (argc < 1) {
        JS_ThrowTypeError(ctx, "KV.open: directory path is required");
        return kv_rejected(ctx);
    }
    if (dyn_value_is_path(argv[0])) {
        dir = dyn_path_borrow(ctx, argv[0], "KV.open: dir", &dlen);
        is_path = 1;
    } else if (JS_IsString(argv[0])) {
        dir = dyn_nat_cstring_nonul_len(ctx, &dlen, argv[0], "KV.open: dir");
    } else {
        JS_ThrowTypeError(ctx, "KV.open: dir must be a string or Path");
        return kv_rejected(ctx);
    }
    if (!dir)
        return kv_rejected(ctx);
    if (dlen == 0) {
        if (!is_path)
            JS_FreeCString(ctx, dir);
        JS_ThrowRangeError(ctx, "KV.open: dir must not be empty");
        return kv_rejected(ctx);
    }
    j = kv_job_new(ctx);
    if (!j) {
        if (!is_path)
            JS_FreeCString(ctx, dir);
        return kv_rejected(ctx);
    }
    j->dir = dyn_nat_malloc(dlen + 1);
    if (!j->dir) {
        if (!is_path)
            JS_FreeCString(ctx, dir);
        kv_job_free(j);
        JS_ThrowOutOfMemory(ctx);
        return kv_rejected(ctx);
    }
    memcpy(j->dir, dir, dlen);
    j->dir[dlen] = '\0';
    if (!is_path)
        JS_FreeCString(ctx, dir);
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        JSValueConst opts = argv[1];
        if (kv_check_opts(ctx, opts, keys, (int)countof(keys), "KV.open"))
            goto fail;
        set = 0;
        if (kv_opt_u64(ctx, opts, "flushBytes", 1, KV_SIZE_OPT_MAX, "KV.open", &set, &u))
            goto fail;
        if (set)
            j->opts.flush_bytes = (size_t)u;
        set = 0;
        if (kv_opt_u64(ctx, opts, "cacheBytes", 0, KV_SIZE_OPT_MAX, "KV.open", &set, &u))
            goto fail;
        if (set)
            j->opts.cache_bytes = (size_t)u;
        set = 0;
        if (kv_opt_u64(ctx, opts, "blockSize", 1, KV_SST_BLOCK_SIZE_MAX, "KV.open", &set, &u))
            goto fail;
        if (set)
            j->opts.sst.block = (size_t)u;
        set = 0;
        if (kv_opt_u64(ctx, opts, "bloomBits", 0, KV_SST_BITS_MAX, "KV.open", &set, &u))
            goto fail;
        if (set)
            j->opts.sst.bits = (uint32_t)u;
        set = 0;
        if (kv_opt_u64(ctx, opts, "l0Trigger", 1, KV_L0_MAX, "KV.open", &set, &u))
            goto fail;
        if (set)
            j->opts.l0_trigger = (uint32_t)u;
        set = 0;
        if (kv_opt_u64(ctx, opts, "l0Stop", 1, KV_L0_MAX, "KV.open", &set, &u))
            goto fail;
        if (set)
            j->opts.l0_stop = (uint32_t)u;
        set = 0;
        if (kv_opt_u64(ctx, opts, "levelBytes", 1, KV_SAFE_INT, "KV.open", &set, &u))
            goto fail;
        if (set)
            j->opts.level_bytes = u;
        set = 0;
        if (kv_opt_u64(ctx, opts, "levelMult", 2, KV_MULT_MAX, "KV.open", &set, &u))
            goto fail;
        if (set)
            j->opts.level_mult = (uint32_t)u;
        set = 0;
        if (kv_opt_u64(ctx, opts, "tableBytes", 1, KV_SAFE_INT, "KV.open", &set, &u))
            goto fail;
        if (set)
            j->opts.table_bytes = u;
        set = 0;
        if (kv_opt_u64(ctx, opts, "manifestBytes", 1, KV_SIZE_OPT_MAX, "KV.open", &set, &u))
            goto fail;
        if (set)
            j->opts.manifest_bytes = (size_t)u;
        if (kv_opt_bool(ctx, opts, "background", "KV.open", &j->opts.background))
            goto fail;
        if (j->opts.l0_stop) {
            uint32_t trig = j->opts.l0_trigger ? j->opts.l0_trigger : 4;
            if (j->opts.l0_stop < trig) {
                JS_ThrowRangeError(ctx, "KV.open: l0Stop must be >= l0Trigger");
                goto fail;
            }
        }
    }
    return kv_start(ctx, kv_open_entry, j);
fail:
    kv_job_free(j);
    return kv_rejected(ctx);
}

static int kv_get_copy_cb(void* ud, const uint8_t* val, size_t vlen)
{
    kv_job_t* j = ud;
    if (j->has_only)
        return KV_OK;
    if (vlen <= KV_VAL_INLINE) {
        if (vlen)
            memcpy(j->val_inl, val, vlen);
        j->val.p = j->val_inl;
        j->val.len = vlen;
        j->val.heap = 0;
        return KV_OK;
    }
    j->val.p = dyn_nat_malloc(vlen);
    if (!j->val.p)
        return KV_ENOMEM;
    memcpy(j->val.p, val, vlen);
    j->val.len = vlen;
    j->val.heap = 1;
    return KV_OK;
}

static int kv_get_work(kv_job_t* j)
{
    int rc;
    pthread_rwlock_rdlock(&j->h->rw);
    if (atomic_load_explicit(&j->h->closed, memory_order_acquire) || !j->h->store) {
        pthread_rwlock_unlock(&j->h->rw);
        return -99;
    }
    if (j->sn && atomic_load_explicit(&j->sn->closed, memory_order_acquire)) {
        pthread_rwlock_unlock(&j->h->rw);
        return -98;
    }
    rc = kv_store_get_copy_at(j->h->store, j->key.p, j->key.len, j->snap_seq,
        j->has_only ? NULL : kv_get_copy_cb, j);
    if (rc == KV_OK) {
        j->found = 1;
    } else if (rc == KV_NOTFOUND) {
        j->found = 0;
        rc = KV_OK;
    }
    pthread_rwlock_unlock(&j->h->rw);
    return rc;
}

static JSValue kv_get_entry(JSContext* ctx, void* arg)
{
    kv_job_t* j = arg;
    JSValue res;
    j->rc = DYN_OFFLOAD_IO(kv_get_work(j));
    if (j->rc == -99)
        res = JS_ThrowTypeError(ctx, "KV is closed");
    else if (j->rc == -98)
        res = JS_ThrowTypeError(ctx, "KVSnapshot is closed");
    else if (j->rc != KV_OK)
        res = kv_throw(ctx, j->rc, j->has_only ? "has" : "get");
    else if (j->has_only)
        res = JS_NewBool(ctx, j->found);
    else if (!j->found)
        res = JS_UNDEFINED;
    else
        res = dyn_nat_u8_copy(ctx, j->val.p, j->val.len);
    kv_job_free(j);
    return res;
}

static JSValue kv_get_common(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, int is_snap)
{
    kv_job_t* j;
    kv_handle_t* h;
    kv_snap_node_t* sn = NULL;
    uint64_t seq = UINT64_MAX;
    const char* who = magic ? "has" : "get";
    if (is_snap) {
        sn = kv_get_snap(ctx, this_val);
        if (!sn)
            return kv_rejected(ctx);
        seq = sn->seq;
    } else {
        if (!kv_get_handle(ctx, this_val))
            return kv_rejected(ctx);
    }
    if (argc < 1) {
        JS_ThrowTypeError(ctx, "%s.%s: key is required", is_snap ? "KVSnapshot" : "KV", who);
        return kv_rejected(ctx);
    }
    j = kv_job_new(ctx);
    if (!j)
        return kv_rejected(ctx);
    if (kv_copy_bytes_inl(ctx, argv[0], KV_KEY_MAX, "key", j->key_inl, sizeof j->key_inl, &j->key)) {
        kv_job_free(j);
        return kv_rejected(ctx);
    }
    if (is_snap) {
        sn = kv_get_snap(ctx, this_val);
        if (!sn) {
            kv_job_free(j);
            return kv_rejected(ctx);
        }
        h = sn->h;
    } else {
        h = kv_get_handle(ctx, this_val);
        if (!h) {
            kv_job_free(j);
            return kv_rejected(ctx);
        }
    }
    kv_handle_ref(h);
    if (sn)
        kv_snap_ref(sn);
    j->h = h;
    j->sn = sn;
    j->snap_seq = seq;
    j->has_only = magic;
    return kv_start(ctx, kv_get_entry, j);
}

static JSValue kv_get(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    return kv_get_common(ctx, this_val, argc, argv, magic, 0);
}

static JSValue kv_snap_get(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    return kv_get_common(ctx, this_val, argc, argv, magic, 1);
}

typedef struct {
    kv_handle_t* h;
    const kv_batch_t* const* batches;
    int* rcs;
    size_t n;
    int any_sync;
} kv_wgrp_arg_t;

static void kv_wreq_free(JSContext* ctx, kv_wreq_t* w)
{
    if (!w)
        return;
    kv_batch_free(&w->batch);
    if (w->batch_tracked)
        dyn_nat_untrack(w->batch_tracked);
    JS_FreeValue(ctx, w->resolve);
    JS_FreeValue(ctx, w->reject);
    free(w);
}

static int kv_wreq_settle(JSContext* ctx, kv_wreq_t* w, int rc)
{
    JSValue fn, arg, r;
    if (JS_HasUncatchableException(ctx))
        return -1;
    if (rc == KV_OK) {
        fn = w->resolve;
        arg = JS_UNDEFINED;
    } else {
        if (rc == -99)
            (void)JS_ThrowTypeError(ctx, "KV is closed");
        else
            (void)kv_throw(ctx, rc, "write");
        if (JS_HasUncatchableException(ctx))
            return -1;
        fn = w->reject;
        arg = JS_GetException(ctx);
    }
    r = JS_Call(ctx, fn, JS_UNDEFINED, 1, (JSValueConst*)&arg);
    JS_FreeValue(ctx, arg);
    if (JS_IsException(r))
        return -1;
    JS_FreeValue(ctx, r);
    return JS_HasUncatchableException(ctx) ? -1 : 0;
}

static int kv_write_group_work(kv_wgrp_arg_t* a)
{
    kv_handle_t* h = a->h;
    size_t i;
    kv_wlock(h);
    if (atomic_load_explicit(&h->closed, memory_order_acquire) || !h->store) {
        for (i = 0; i < a->n; i++)
            a->rcs[i] = -99;
    } else {
        (void)kv_store_write_group(h->store, a->batches, a->n, a->any_sync, a->rcs);
    }
    kv_wunlock(h);
    return 0;
}

static void kv_wq_drain_abort(JSContext* ctx, kv_handle_t* h)
{
    while (h->wq_head) {
        kv_wreq_t* w = h->wq_head;
        h->wq_head = w->next;
        kv_wreq_free(ctx, w);
    }
    h->wq_tail = NULL;
    h->wq_active = 0;
}

/* Single event-loop drain fiber per KV handle: batches concurrent writes with zero worker-thread starvation. */
static JSValue kv_write_drain_entry(JSContext* ctx, void* arg)
{
    kv_handle_t* h = arg;
    int aborted = 0;
    for (;;) {
        kv_wreq_t* grp[KV_GROUP_MAX];
        const kv_batch_t* batches[KV_GROUP_MAX];
        int rcs[KV_GROUP_MAX];
        size_t n = 0, grp_bytes = 0, i;
        int any_sync = 0;
        if (JS_HasUncatchableException(ctx) || dyn_fiber_cancel_state() > 0) {
            aborted = 1;
            break;
        }
        while (h->wq_head && n < KV_GROUP_MAX) {
            kv_wreq_t* w = h->wq_head;
            if (n > 0 && (grp_bytes >= KV_GROUP_MAX_BYTES || w->batch.len > KV_GROUP_MAX_BYTES - grp_bytes))
                break;
            h->wq_head = w->next;
            if (!h->wq_head)
                h->wq_tail = NULL;
            w->next = NULL;
            grp[n] = w;
            batches[n] = &w->batch;
            rcs[n] = KV_OK;
            grp_bytes += w->batch.len;
            any_sync |= w->sync;
            n++;
        }
        if (n == 0) {
            h->wq_active = 0;
            break;
        }
        {
            kv_wgrp_arg_t wa = { h, batches, rcs, n, any_sync };
            (void)DYN_OFFLOAD_IO(kv_write_group_work(&wa));
        }
        if (JS_HasUncatchableException(ctx) || dyn_fiber_cancel_state() > 0)
            aborted = 1;
        for (i = 0; i < n; i++) {
            if (!aborted && kv_wreq_settle(ctx, grp[i], rcs[i]) < 0)
                aborted = 1;
            kv_wreq_free(ctx, grp[i]);
        }
        if (aborted)
            break;
    }
    if (aborted)
        kv_wq_drain_abort(ctx, h);
    kv_handle_unref(h);
    return (aborted && JS_HasException(ctx)) ? JS_EXCEPTION : JS_UNDEFINED;
}

static JSValue kv_enqueue_write(JSContext* ctx, kv_handle_t* h, kv_job_t* j)
{
    kv_wreq_t* w = calloc(1, sizeof *w);
    JSValue funcs[2], p;
    if (!w) {
        kv_job_free(j);
        JS_ThrowOutOfMemory(ctx);
        return kv_rejected(ctx);
    }
    p = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(p)) {
        free(w);
        kv_job_free(j);
        return p;
    }
    w->batch = j->batch;
    kv_batch_init(&j->batch);
    w->batch_tracked = j->batch_tracked;
    j->batch_tracked = 0;
    w->sync = j->sync;
    w->resolve = funcs[0];
    w->reject = funcs[1];
    kv_job_free(j);

    if (h->wq_tail)
        h->wq_tail->next = w;
    else
        h->wq_head = w;
    h->wq_tail = w;

    if (!h->wq_active) {
        JSValue fp;
        h->wq_active = 1;
        kv_handle_ref(h);
        fp = dyn_fiber_start(ctx, kv_write_drain_entry, h);
        if (JS_IsException(fp)) {
            if (h->wq_head == w) {
                h->wq_head = w->next;
                if (!h->wq_head)
                    h->wq_tail = NULL;
                h->wq_active = 0;
                kv_handle_unref(h);
                kv_wreq_free(ctx, w);
            }
            JS_FreeValue(ctx, p);
            return kv_rejected(ctx);
        }
        JS_FreeValue(ctx, fp);
    }
    return p;
}

static int kv_parse_write_opts(JSContext* ctx, int argc, JSValueConst* argv, int idx, const char* fn, int* sync)
{
    static const char* const keys[] = { "sync" };
    if (argc <= idx || JS_IsUndefined(argv[idx]))
        return 0;
    if (kv_check_opts(ctx, argv[idx], keys, (int)countof(keys), fn))
        return -1;
    return kv_opt_bool(ctx, argv[idx], "sync", fn, sync);
}

static JSValue kv_put(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    kv_handle_t* h = kv_get_handle(ctx, this_val);
    kv_borrow_t kb = { NULL, 0, NULL, JS_UNDEFINED }, vb = { NULL, 0, NULL, JS_UNDEFINED };
    kv_job_t* j;
    int rc;
    if (!h)
        return kv_rejected(ctx);
    if (argc < 2) {
        JS_ThrowTypeError(ctx, "KV.put: key and value are required");
        return kv_rejected(ctx);
    }
    j = kv_job_new(ctx);
    if (!j)
        return kv_rejected(ctx);
    if (kv_borrow_bytes(ctx, argv[0], KV_KEY_MAX, "KV.put: key", &kb)
        || kv_borrow_bytes(ctx, argv[1], KV_VAL_MAX, "KV.put: value", &vb)
        || kv_parse_write_opts(ctx, argc, argv, 2, "KV.put", &j->sync))
        goto fail;
    h = kv_get_handle(ctx, this_val);
    if (!h)
        goto fail;
    rc = kv_batch_put(&j->batch, kb.p, kb.len, vb.p, vb.len);
    kv_borrow_end(ctx, &kb);
    kv_borrow_end(ctx, &vb);
    if (rc != KV_OK) {
        kv_throw(ctx, rc, "put");
        goto fail;
    }
    if (j->batch.cap && dyn_nat_track(j->batch.cap)) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    j->batch_tracked = j->batch.cap;
    return kv_enqueue_write(ctx, h, j);
fail:
    kv_borrow_end(ctx, &kb);
    kv_borrow_end(ctx, &vb);
    kv_job_free(j);
    return kv_rejected(ctx);
}

static JSValue kv_del(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    kv_handle_t* h = kv_get_handle(ctx, this_val);
    kv_borrow_t kb = { NULL, 0, NULL, JS_UNDEFINED };
    kv_job_t* j;
    int rc;
    if (!h)
        return kv_rejected(ctx);
    if (argc < 1) {
        JS_ThrowTypeError(ctx, "KV.del: key is required");
        return kv_rejected(ctx);
    }
    j = kv_job_new(ctx);
    if (!j)
        return kv_rejected(ctx);
    if (kv_borrow_bytes(ctx, argv[0], KV_KEY_MAX, "KV.del: key", &kb)
        || kv_parse_write_opts(ctx, argc, argv, 1, "KV.del", &j->sync))
        goto fail;
    h = kv_get_handle(ctx, this_val);
    if (!h)
        goto fail;
    rc = kv_batch_del(&j->batch, kb.p, kb.len);
    kv_borrow_end(ctx, &kb);
    if (rc != KV_OK) {
        kv_throw(ctx, rc, "del");
        goto fail;
    }
    if (j->batch.cap && dyn_nat_track(j->batch.cap)) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    j->batch_tracked = j->batch.cap;
    return kv_enqueue_write(ctx, h, j);
fail:
    kv_borrow_end(ctx, &kb);
    kv_job_free(j);
    return kv_rejected(ctx);
}

static int kv_take_batch_op(JSContext* ctx, kv_job_t* j, JSValueConst item)
{
    static const char* const put_keys[] = { "type", "key", "value" };
    static const char* const del_keys[] = { "type", "key" };
    JSValue tv = JS_UNDEFINED, kv = JS_UNDEFINED, vv = JS_UNDEFINED;
    const char* ts = NULL;
    size_t tlen = 0;
    kv_borrow_t kb = { NULL, 0, NULL, JS_UNDEFINED }, vb = { NULL, 0, NULL, JS_UNDEFINED };
    int is_put = 0, rc = -1, arr;
    arr = JS_IsArray(ctx, item);
    if (arr < 0)
        return -1;
    if (!JS_IsObject(item) || arr || JS_IsFunction(ctx, item) || JS_GetBufferKind(item) != JS_BUFFER_KIND_NONE) {
        JS_ThrowTypeError(ctx, "KV.batch: each operation must be an object");
        return -1;
    }
    tv = JS_GetPropertyStr(ctx, item, "type");
    if (JS_IsException(tv))
        return -1;
    if (!JS_IsString(tv)) {
        JS_FreeValue(ctx, tv);
        JS_ThrowTypeError(ctx, "KV.batch: op.type must be \"put\" or \"del\"");
        return -1;
    }
    ts = JS_ToCStringLen(ctx, &tlen, tv);
    JS_FreeValue(ctx, tv);
    if (!ts)
        return -1;
    if (tlen == 3 && memcmp(ts, "put", 3) == 0)
        is_put = 1;
    else if (tlen == 3 && memcmp(ts, "del", 3) == 0)
        is_put = 0;
    else {
        JS_FreeCString(ctx, ts);
        JS_ThrowTypeError(ctx, "KV.batch: op.type must be \"put\" or \"del\"");
        return -1;
    }
    JS_FreeCString(ctx, ts);
    if (kv_check_opts(ctx, item, is_put ? put_keys : del_keys, is_put ? 3 : 2, "KV.batch"))
        return -1;
    kv = JS_GetPropertyStr(ctx, item, "key");
    if (JS_IsException(kv))
        return -1;
    if (kv_borrow_bytes(ctx, kv, KV_KEY_MAX, "KV.batch: key", &kb))
        goto done;
    if (is_put) {
        vv = JS_GetPropertyStr(ctx, item, "value");
        if (JS_IsException(vv))
            goto done;
        if (kv_borrow_bytes(ctx, vv, KV_VAL_MAX, "KV.batch: value", &vb))
            goto done;
        rc = kv_batch_put(&j->batch, kb.p, kb.len, vb.p, vb.len);
    } else {
        rc = kv_batch_del(&j->batch, kb.p, kb.len);
    }
    if (rc != KV_OK) {
        kv_throw(ctx, rc, "batch");
        rc = -1;
    } else {
        rc = 0;
    }
done:
    kv_borrow_end(ctx, &kb);
    kv_borrow_end(ctx, &vb);
    JS_FreeValue(ctx, kv);
    JS_FreeValue(ctx, vv);
    return rc;
}

static JSValue kv_batch(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    kv_handle_t* h = kv_get_handle(ctx, this_val);
    kv_job_t* j;
    int64_t n = 0, i;
    int arr;
    if (!h)
        return kv_rejected(ctx);
    if (argc < 1) {
        JS_ThrowTypeError(ctx, "KV.batch: ops array is required");
        return kv_rejected(ctx);
    }
    arr = JS_IsArray(ctx, argv[0]);
    if (arr <= 0) {
        if (!arr)
            JS_ThrowTypeError(ctx, "KV.batch: ops must be an array");
        return kv_rejected(ctx);
    }
    if (dyn_js_len(ctx, argv[0], &n))
        return kv_rejected(ctx);
    if (n > (int64_t)KV_LIMIT_MAX) {
        JS_ThrowRangeError(ctx, "KV.batch: too many operations");
        return kv_rejected(ctx);
    }
    j = kv_job_new(ctx);
    if (!j)
        return kv_rejected(ctx);
    if (kv_parse_write_opts(ctx, argc, argv, 1, "KV.batch", &j->sync))
        goto fail;
    for (i = 0; i < n; i++) {
        JSValue* fe = NULL;
        uint32_t fc = 0;
        JSValue item;
        int rc;
        if (JS_GetFastArray(ctx, argv[0], &fe, &fc) && (uint64_t)i < (uint64_t)fc) {
            item = JS_DupValue(ctx, fe[i]);
        } else {
            item = JS_GetPropertyUint32(ctx, argv[0], (uint32_t)i);
            if (JS_IsException(item))
                goto fail;
        }
        rc = kv_take_batch_op(ctx, j, item);
        JS_FreeValue(ctx, item);
        if (rc || ((i & 255) == 255 && JS_CheckInterrupt(ctx)))
            goto fail;
    }
    h = kv_get_handle(ctx, this_val);
    if (!h)
        goto fail;
    if (j->batch.cap && dyn_nat_track(j->batch.cap)) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    j->batch_tracked = j->batch.cap;
    return kv_enqueue_write(ctx, h, j);
fail:
    kv_job_free(j);
    return kv_rejected(ctx);
}

static int kv_bytes_cmp(const uint8_t* a, size_t alen, const uint8_t* b, size_t blen)
{
    size_t m = alen < blen ? alen : blen;
    int c = m ? memcmp(a, b, m) : 0;
    return c ? c : (alen > blen) - (alen < blen);
}

static int kv_buf_cmp(const kv_buf_t* a, const kv_buf_t* b)
{
    return kv_bytes_cmp(a->p, a->len, b->p, b->len);
}

static int kv_pair_copy(kv_pair_t* dst, const kv_op_t* op)
{
    dst->key.p = dyn_nat_malloc(op->klen ? op->klen : 1);
    if (!dst->key.p)
        return KV_ENOMEM;
    dst->key.heap = 1;
    dst->val.p = dyn_nat_malloc(op->vlen ? op->vlen : 1);
    if (!dst->val.p) {
        kv_buf_free(&dst->key);
        return KV_ENOMEM;
    }
    dst->val.heap = 1;
    if (op->klen)
        memcpy(dst->key.p, op->key, op->klen);
    if (op->vlen)
        memcpy(dst->val.p, op->val, op->vlen);
    dst->key.len = op->klen;
    dst->val.len = op->vlen;
    return KV_OK;
}

static int kv_scan_push(kv_job_t* j, const kv_op_t* op)
{
    size_t add = op->klen + op->vlen;
    if (j->reverse) {
        size_t slot;
        kv_pair_t p;
        int rc;
        if (!j->limit)
            return KV_OK;
        if (j->npairs < j->limit) {
            if (add > KV_SCAN_BYTES_MAX - j->scan_bytes)
                return KV_EINVAL;
            if (j->npairs == j->cap_pairs) {
                size_t cap = j->cap_pairs ? j->cap_pairs * 2 : 16;
                kv_pair_t* next;
                if (cap > j->limit)
                    cap = j->limit;
                next = dyn_nat_realloc(j->pairs, cap * sizeof *next);
                if (!next)
                    return KV_ENOMEM;
                j->pairs = next;
                j->cap_pairs = cap;
            }
            rc = kv_pair_copy(&j->pairs[j->npairs], op);
            if (rc != KV_OK)
                return rc;
            j->npairs++;
            j->scan_bytes += add;
            return KV_OK;
        }
        slot = j->ring_head % j->limit;
        j->ring_head++;
        rc = kv_pair_copy(&p, op);
        if (rc != KV_OK)
            return rc;
        j->scan_bytes -= j->pairs[slot].key.len + j->pairs[slot].val.len;
        kv_buf_free(&j->pairs[slot].key);
        kv_buf_free(&j->pairs[slot].val);
        if (add > KV_SCAN_BYTES_MAX - j->scan_bytes) {
            kv_buf_free(&p.key);
            kv_buf_free(&p.val);
            j->pairs[slot].key.p = NULL;
            j->pairs[slot].val.p = NULL;
            return KV_EINVAL;
        }
        j->pairs[slot] = p;
        j->scan_bytes += add;
        return KV_OK;
    }
    if (add > KV_SCAN_BYTES_MAX - j->scan_bytes)
        return KV_EINVAL;
    if (j->npairs == j->cap_pairs) {
        size_t cap = j->cap_pairs ? j->cap_pairs * 2 : 32;
        kv_span_t* next;
        if (cap > j->limit)
            cap = j->limit;
        next = dyn_nat_realloc(j->spans, cap * sizeof *next);
        if (!next)
            return KV_ENOMEM;
        j->spans = next;
        j->cap_pairs = cap;
    }
    if (add > j->arena_cap - j->arena_len) {
        size_t cap = j->arena_cap ? j->arena_cap * 2 : 4096;
        uint8_t* next;
        if (cap < j->arena_len + add)
            cap = j->arena_len + add;
        next = dyn_nat_realloc(j->arena, cap);
        if (!next)
            return KV_ENOMEM;
        j->arena = next;
        j->arena_cap = cap;
    }
    j->spans[j->npairs].koff = j->arena_len;
    j->spans[j->npairs].klen = op->klen;
    if (op->klen)
        memcpy(j->arena + j->arena_len, op->key, op->klen);
    j->arena_len += op->klen;
    j->spans[j->npairs].voff = j->arena_len;
    j->spans[j->npairs].vlen = op->vlen;
    if (op->vlen)
        memcpy(j->arena + j->arena_len, op->val, op->vlen);
    j->arena_len += op->vlen;
    j->npairs++;
    j->scan_bytes += add;
    return KV_OK;
}

static int kv_scan_work(kv_job_t* j)
{
    kv_store_iter_t* it = NULL;
    kv_op_t op;
    int rc;
    if (j->limit == 0)
        return KV_OK;
    if (j->has_end && j->start.p && kv_buf_cmp(&j->start, &j->end) >= 0)
        return KV_OK;
    pthread_rwlock_rdlock(&j->h->rw);
    if (atomic_load_explicit(&j->h->closed, memory_order_acquire) || !j->h->store) {
        pthread_rwlock_unlock(&j->h->rw);
        return -99;
    }
    if (j->sn && atomic_load_explicit(&j->sn->closed, memory_order_acquire)) {
        pthread_rwlock_unlock(&j->h->rw);
        return -98;
    }
    rc = kv_store_iter_new(j->h->store, j->snap_seq, j->start.p, j->start.len, &it);
    while (rc == KV_OK) {
        rc = kv_store_iter_next(it, &op);
        if (rc == KV_NOTFOUND) {
            rc = KV_OK;
            break;
        }
        if (rc != KV_OK)
            break;
        if (j->has_end && kv_bytes_cmp(op.key, op.klen, j->end.p, j->end.len) >= 0)
            break;
        rc = kv_scan_push(j, &op);
        if (rc != KV_OK)
            break;
        if (!j->reverse && j->npairs >= j->limit)
            break;
    }
    kv_store_iter_free(it);
    pthread_rwlock_unlock(&j->h->rw);
    return rc;
}

static JSValue kv_scan_entry(JSContext* ctx, void* arg)
{
    kv_job_t* j = arg;
    JSValue arr = JS_EXCEPTION;
    size_t i;
    j->rc = DYN_OFFLOAD_IO(kv_scan_work(j));
    if (j->rc == -99) {
        arr = JS_ThrowTypeError(ctx, "KV is closed");
        goto done;
    }
    if (j->rc == -98) {
        arr = JS_ThrowTypeError(ctx, "KVSnapshot is closed");
        goto done;
    }
    if (j->rc != KV_OK) {
        arr = kv_throw(ctx, j->rc, "scan");
        goto done;
    }
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        goto done;
    for (i = 0; i < j->npairs; i++) {
        const uint8_t *kp, *vp;
        size_t kl, vl;
        JSValue obj, k, v;
        if ((i & 255) == 255 && JS_CheckInterrupt(ctx)) {
            JS_FreeValue(ctx, arr);
            arr = JS_EXCEPTION;
            goto done;
        }
        if (j->reverse) {
            size_t head = j->ring_head % j->npairs;
            size_t idx = (head + j->npairs - 1 - i) % j->npairs;
            kp = j->pairs[idx].key.p;
            kl = j->pairs[idx].key.len;
            vp = j->pairs[idx].val.p;
            vl = j->pairs[idx].val.len;
        } else {
            kp = j->arena + j->spans[i].koff;
            kl = j->spans[i].klen;
            vp = j->arena + j->spans[i].voff;
            vl = j->spans[i].vlen;
        }
        k = dyn_nat_u8_copy(ctx, kp, kl);
        if (JS_IsException(k)) {
            JS_FreeValue(ctx, arr);
            arr = JS_EXCEPTION;
            goto done;
        }
        v = dyn_nat_u8_copy(ctx, vp, vl);
        if (JS_IsException(v)) {
            JS_FreeValue(ctx, k);
            JS_FreeValue(ctx, arr);
            arr = JS_EXCEPTION;
            goto done;
        }
        obj = JS_NewObject(ctx);
        if (JS_IsException(obj)) {
            JS_FreeValue(ctx, k);
            JS_FreeValue(ctx, v);
            JS_FreeValue(ctx, arr);
            arr = JS_EXCEPTION;
            goto done;
        }
        if (JS_DefinePropertyValueStr(ctx, obj, "key", k, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, v);
            JS_FreeValue(ctx, obj);
            JS_FreeValue(ctx, arr);
            arr = JS_EXCEPTION;
            goto done;
        }
        if (JS_DefinePropertyValueStr(ctx, obj, "value", v, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, obj);
            JS_FreeValue(ctx, arr);
            arr = JS_EXCEPTION;
            goto done;
        }
        if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, obj, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            arr = JS_EXCEPTION;
            goto done;
        }
    }
done:
    kv_job_free(j);
    return arr;
}

static int kv_apply_prefix(JSContext* ctx, kv_job_t* j, kv_buf_t* pfx)
{
    size_t i = pfx->len;
    if (!j->start.p || kv_buf_cmp(pfx, &j->start) > 0) {
        uint8_t* s = dyn_nat_malloc(pfx->len ? pfx->len : 1);
        if (!s) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        if (pfx->len)
            memcpy(s, pfx->p, pfx->len);
        kv_buf_free(&j->start);
        j->start.p = s;
        j->start.len = pfx->len;
        j->start.heap = 1;
    }
    while (i > 0 && pfx->p[i - 1] == 0xff)
        i--;
    if (i > 0) {
        kv_buf_t hi = { dyn_nat_malloc(i), i, 1 };
        if (!hi.p) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        memcpy(hi.p, pfx->p, i);
        hi.p[i - 1]++;
        if (!j->has_end || kv_buf_cmp(&hi, &j->end) < 0) {
            kv_buf_free(&j->end);
            j->end = hi;
            j->has_end = 1;
        } else {
            kv_buf_free(&hi);
        }
    }
    return 0;
}

static JSValue kv_scan_common(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int is_snap)
{
    static const char* const keys[] = { "prefix", "start", "end", "limit", "reverse" };
    const char* fn = is_snap ? "KVSnapshot.scan" : "KV.scan";
    kv_handle_t* h;
    kv_snap_node_t* sn = NULL;
    uint64_t seq = UINT64_MAX;
    kv_job_t* j;
    kv_buf_t pfx = { NULL, 0, 0 };
    int has_pfx = 0;
    if (is_snap) {
        sn = kv_get_snap(ctx, this_val);
        if (!sn)
            return kv_rejected(ctx);
        seq = sn->seq;
    } else {
        if (!kv_get_handle(ctx, this_val))
            return kv_rejected(ctx);
    }
    j = kv_job_new(ctx);
    if (!j)
        return kv_rejected(ctx);
    j->limit = KV_LIMIT_DEFAULT;
    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        JSValueConst opts = argv[0];
        JSValue v;
        uint64_t lim = KV_LIMIT_DEFAULT;
        if (kv_check_opts(ctx, opts, keys, (int)countof(keys), fn))
            goto fail;
        v = JS_GetPropertyStr(ctx, opts, "prefix");
        if (JS_IsException(v))
            goto fail;
        if (!JS_IsUndefined(v)) {
            int rc = kv_copy_bytes_inl(ctx, v, KV_KEY_MAX, "scan: prefix", NULL, 0, &pfx);
            JS_FreeValue(ctx, v);
            if (rc)
                goto fail;
            has_pfx = 1;
        }
        v = JS_GetPropertyStr(ctx, opts, "start");
        if (JS_IsException(v))
            goto fail;
        if (!JS_IsUndefined(v)) {
            int rc = kv_copy_bytes_inl(ctx, v, KV_KEY_MAX, "scan: start", j->key_inl, sizeof j->key_inl, &j->start);
            JS_FreeValue(ctx, v);
            if (rc)
                goto fail;
        }
        v = JS_GetPropertyStr(ctx, opts, "end");
        if (JS_IsException(v))
            goto fail;
        if (!JS_IsUndefined(v)) {
            int rc = kv_copy_bytes_inl(ctx, v, KV_KEY_MAX, "scan: end", j->val_inl, sizeof j->val_inl, &j->end);
            JS_FreeValue(ctx, v);
            if (rc)
                goto fail;
            j->has_end = 1;
        }
        if (kv_opt_u64(ctx, opts, "limit", 0, KV_LIMIT_MAX, fn, NULL, &lim))
            goto fail;
        j->limit = (uint32_t)lim;
        if (kv_opt_bool(ctx, opts, "reverse", fn, &j->reverse))
            goto fail;
    }
    if (has_pfx) {
        int rc = kv_apply_prefix(ctx, j, &pfx);
        kv_buf_free(&pfx);
        if (rc)
            goto fail;
    }
    if (is_snap) {
        sn = kv_get_snap(ctx, this_val);
        if (!sn)
            goto fail;
        h = sn->h;
    } else {
        h = kv_get_handle(ctx, this_val);
        if (!h)
            goto fail;
    }
    kv_handle_ref(h);
    if (sn)
        kv_snap_ref(sn);
    j->h = h;
    j->sn = sn;
    j->snap_seq = seq;
    return kv_start(ctx, kv_scan_entry, j);
fail:
    kv_buf_free(&pfx);
    kv_job_free(j);
    return kv_rejected(ctx);
}

static JSValue kv_scan(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return kv_scan_common(ctx, this_val, argc, argv, 0);
}

static JSValue kv_snap_scan(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return kv_scan_common(ctx, this_val, argc, argv, 1);
}

static int kv_snapshot_work(kv_job_t* j)
{
    int rc;
    kv_wlock(j->h);
    if (atomic_load_explicit(&j->h->closed, memory_order_acquire) || !j->h->store) {
        kv_wunlock(j->h);
        return -99;
    }
    rc = kv_store_snap(j->h->store, &j->new_snap);
    if (rc == KV_OK)
        j->snap_seq = kv_snap_seq(j->new_snap);
    kv_wunlock(j->h);
    return rc;
}

static JSValue kv_snapshot_entry(JSContext* ctx, void* arg)
{
    kv_job_t* j = arg;
    kv_snap_node_t* sn;
    JSValue res;
    j->rc = DYN_OFFLOAD_IO(kv_snapshot_work(j));
    if (j->rc == -99) {
        res = JS_ThrowTypeError(ctx, "KV is closed");
        kv_job_free(j);
        return res;
    }
    if (j->rc != KV_OK) {
        res = kv_throw(ctx, j->rc, "snapshot");
        kv_job_free(j);
        return res;
    }
    sn = calloc(1, sizeof *sn);
    if (!sn) {
        kv_job_free(j);
        return JS_ThrowOutOfMemory(ctx);
    }
    kv_wlock(j->h);
    if (atomic_load_explicit(&j->h->closed, memory_order_acquire) || !j->h->store) {
        kv_wunlock(j->h);
        free(sn);
        j->new_snap = NULL;
        kv_job_free(j);
        return JS_ThrowTypeError(ctx, "KV is closed");
    }
    kv_handle_ref(j->h);
    sn->h = j->h;
    sn->snap = j->new_snap;
    sn->seq = j->snap_seq;
    atomic_init(&sn->refcount, 1u);
    atomic_init(&sn->closed, 0);
    sn->prev = j->h->snaps_tail;
    if (j->h->snaps_tail)
        j->h->snaps_tail->next = sn;
    else
        j->h->snaps_head = sn;
    j->h->snaps_tail = sn;
    j->new_snap = NULL;
    kv_wunlock(j->h);
    kv_job_free(j);
    return dyn_res_wrap(ctx, JS_UNDEFINED, kv_snap_class_id, sn, kv_snap_dispose);
}

static JSValue kv_snapshot(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    kv_handle_t* h = kv_get_handle(ctx, this_val);
    kv_job_t* j;
    (void)argc;
    (void)argv;
    if (!h)
        return kv_rejected(ctx);
    j = kv_job_new(ctx);
    if (!j)
        return kv_rejected(ctx);
    kv_handle_ref(h);
    j->h = h;
    return kv_start(ctx, kv_snapshot_entry, j);
}

static int kv_maint_work(kv_job_t* j)
{
    int rc;
    kv_wlock(j->h);
    if (atomic_load_explicit(&j->h->closed, memory_order_acquire) || !j->h->store) {
        kv_wunlock(j->h);
        return -99;
    }
    rc = j->has_only ? kv_store_compact(j->h->store) : kv_store_flush(j->h->store);
    kv_wunlock(j->h);
    return rc;
}

static JSValue kv_maint_entry(JSContext* ctx, void* arg)
{
    kv_job_t* j = arg;
    JSValue res;
    j->rc = DYN_OFFLOAD_IO(kv_maint_work(j));
    if (j->rc == -99)
        res = JS_ThrowTypeError(ctx, "KV is closed");
    else if (j->rc != KV_OK)
        res = kv_throw(ctx, j->rc, j->has_only ? "compact" : "flush");
    else
        res = JS_UNDEFINED;
    kv_job_free(j);
    return res;
}

static JSValue kv_maint(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    kv_handle_t* h = kv_get_handle(ctx, this_val);
    kv_job_t* j;
    (void)argc;
    (void)argv;
    if (!h)
        return kv_rejected(ctx);
    j = kv_job_new(ctx);
    if (!j)
        return kv_rejected(ctx);
    kv_handle_ref(h);
    j->h = h;
    j->has_only = magic;
    return kv_start(ctx, kv_maint_entry, j);
}

static int kv_stats_work(kv_job_t* j)
{
    kv_wlock(j->h);
    if (atomic_load_explicit(&j->h->closed, memory_order_acquire) || !j->h->store) {
        kv_wunlock(j->h);
        return -99;
    }
    kv_store_info(j->h->store, &j->info);
    kv_wunlock(j->h);
    return KV_OK;
}

static int kv_def_u64(JSContext* ctx, JSValue obj, const char* name, uint64_t v)
{
    return JS_DefinePropertyValueStr(ctx, obj, name, JS_NewInt64(ctx, (int64_t)v), JS_PROP_C_W_E) < 0 ? -1 : 0;
}

static JSValue kv_stats_entry(JSContext* ctx, void* arg)
{
    kv_job_t* j = arg;
    JSValue obj = JS_EXCEPTION, lvls = JS_EXCEPTION, cache = JS_EXCEPTION;
    uint32_t i;
    j->rc = DYN_OFFLOAD_IO(kv_stats_work(j));
    if (j->rc == -99) {
        obj = JS_ThrowTypeError(ctx, "KV is closed");
        goto done;
    }
    obj = JS_NewObject(ctx);
    lvls = JS_NewArray(ctx);
    cache = JS_NewObject(ctx);
    if (JS_IsException(obj) || JS_IsException(lvls) || JS_IsException(cache))
        goto fail;
    for (i = 0; i < KV_LEVELS; i++) {
        if (JS_DefinePropertyValueUint32(ctx, lvls, i, JS_NewUint32(ctx, j->info.level_tables[i]), JS_PROP_C_W_E) < 0)
            goto fail;
    }
    if (kv_def_u64(ctx, cache, "hits", j->info.cache.hits)
        || kv_def_u64(ctx, cache, "misses", j->info.cache.misses)
        || kv_def_u64(ctx, cache, "evictions", j->info.cache.evictions)
        || kv_def_u64(ctx, cache, "bytes", j->info.cache.bytes)
        || kv_def_u64(ctx, cache, "blocks", j->info.cache.blocks))
        goto fail;
    if (kv_def_u64(ctx, obj, "lastSeq", j->info.last_seq)
        || kv_def_u64(ctx, obj, "tables", j->info.tables)
        || kv_def_u64(ctx, obj, "tableEntries", j->info.table_entries)
        || kv_def_u64(ctx, obj, "tableBytes", j->info.table_bytes)
        || kv_def_u64(ctx, obj, "flushes", j->info.flushes)
        || kv_def_u64(ctx, obj, "compactions", j->info.compactions)
        || kv_def_u64(ctx, obj, "moves", j->info.moves)
        || kv_def_u64(ctx, obj, "stalls", j->info.stalls)
        || kv_def_u64(ctx, obj, "flushWritten", j->info.flush_written)
        || kv_def_u64(ctx, obj, "compactWritten", j->info.compact_written)
        || kv_def_u64(ctx, obj, "manifestBytes", j->info.manifest_bytes)
        || kv_def_u64(ctx, obj, "memBytes", j->info.mem_bytes)
        || kv_def_u64(ctx, obj, "snapshots", j->info.snapshots)
        || JS_DefinePropertyValueStr(ctx, obj, "flushing", JS_NewBool(ctx, j->info.flushing), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "compacting", JS_NewBool(ctx, j->info.compacting), JS_PROP_C_W_E) < 0)
        goto fail;
    if (JS_DefinePropertyValueStr(ctx, obj, "levelTables", lvls, JS_PROP_C_W_E) < 0) {
        lvls = JS_UNDEFINED;
        goto fail;
    }
    lvls = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, obj, "cache", cache, JS_PROP_C_W_E) < 0) {
        cache = JS_UNDEFINED;
        goto fail;
    }
done:
    kv_job_free(j);
    return obj;
fail:
    JS_FreeValue(ctx, lvls);
    JS_FreeValue(ctx, cache);
    JS_FreeValue(ctx, obj);
    kv_job_free(j);
    return JS_EXCEPTION;
}

static JSValue kv_stats(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    kv_handle_t* h = kv_get_handle(ctx, this_val);
    kv_job_t* j;
    (void)argc;
    (void)argv;
    if (!h)
        return kv_rejected(ctx);
    j = kv_job_new(ctx);
    if (!j)
        return kv_rejected(ctx);
    kv_handle_ref(h);
    j->h = h;
    return kv_start(ctx, kv_stats_entry, j);
}

static int kv_close_work(kv_job_t* j)
{
    int rc;
    kv_wlock(j->h);
    rc = kv_handle_close_locked(j->h);
    kv_wunlock(j->h);
    return rc;
}

static JSValue kv_close_entry(JSContext* ctx, void* arg)
{
    kv_job_t* j = arg;
    JSValue res;
    j->rc = DYN_OFFLOAD_IO(kv_close_work(j));
    if (j->rc != KV_OK)
        res = kv_throw(ctx, j->rc, "close");
    else
        res = JS_UNDEFINED;
    kv_job_free(j);
    return res;
}

static JSValue kv_close(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    kv_handle_t* h;
    kv_job_t* j;
    (void)argc;
    (void)argv;
    if (!JS_GetOpaque(this_val, kv_class_id)) {
        JS_ThrowTypeError(ctx, "KV.close: not a KV instance");
        return kv_rejected(ctx);
    }
    h = dyn_res_peek(this_val, kv_class_id);
    if (!h || atomic_load_explicit(&h->closed, memory_order_acquire)) {
        JSValue funcs[2], p, r;
        p = JS_NewPromiseCapability(ctx, funcs);
        if (JS_IsException(p))
            return p;
        r = JS_Call(ctx, funcs[0], JS_UNDEFINED, 0, NULL);
        if (JS_IsException(r)) {
            JS_FreeValue(ctx, p);
            p = JS_EXCEPTION;
        }
        JS_FreeValue(ctx, r);
        JS_FreeValue(ctx, funcs[0]);
        JS_FreeValue(ctx, funcs[1]);
        return p;
    }
    j = kv_job_new(ctx);
    if (!j)
        return kv_rejected(ctx);
    kv_handle_ref(h);
    j->h = h;
    return kv_start(ctx, kv_close_entry, j);
}

static JSValue kv_dispose_method(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    kv_handle_t* h;
    (void)argc;
    (void)argv;
    if (!JS_GetOpaque(this_val, kv_class_id))
        return JS_ThrowTypeError(ctx, "KV.dispose: not a KV instance");
    h = dyn_res_peek(this_val, kv_class_id);
    if (h) {
        kv_wlock(h);
        (void)kv_handle_close_locked(h);
        kv_wunlock(h);
    }
    return JS_UNDEFINED;
}

static JSValue kv_closed_get(JSContext* ctx, JSValueConst this_val)
{
    kv_handle_t* h;
    if (!JS_GetOpaque(this_val, kv_class_id))
        return JS_ThrowTypeError(ctx, "KV.closed: not a KV instance");
    h = dyn_res_peek(this_val, kv_class_id);
    return JS_NewBool(ctx, !h || atomic_load_explicit(&h->closed, memory_order_acquire));
}

static JSValue kv_snap_seq_get(JSContext* ctx, JSValueConst this_val)
{
    kv_snap_node_t* sn = kv_get_snap(ctx, this_val);
    return sn ? JS_NewInt64(ctx, (int64_t)sn->seq) : JS_EXCEPTION;
}

static JSValue kv_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    (void)new_target;
    (void)argc;
    (void)argv;
    return JS_ThrowTypeError(ctx, "KV: use KV.open(dir, opts?)");
}

static JSValue kv_snap_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    (void)new_target;
    (void)argc;
    (void)argv;
    return JS_ThrowTypeError(ctx, "KVSnapshot: use kv.snapshot()");
}

static const JSCFunctionListEntry kv_proto[] = {
    JS_CFUNC_MAGIC_DEF("get", 1, kv_get, 0),
    JS_CFUNC_MAGIC_DEF("has", 1, kv_get, 1),
    JS_CFUNC_DEF("put", 3, kv_put),
    JS_CFUNC_DEF("del", 2, kv_del),
    JS_CFUNC_DEF("batch", 2, kv_batch),
    JS_CFUNC_DEF("scan", 1, kv_scan),
    JS_CFUNC_DEF("range", 1, kv_scan),
    JS_CFUNC_DEF("snapshot", 0, kv_snapshot),
    JS_CFUNC_MAGIC_DEF("flush", 0, kv_maint, 0),
    JS_CFUNC_MAGIC_DEF("compact", 0, kv_maint, 1),
    JS_CFUNC_DEF("stats", 0, kv_stats),
    JS_CFUNC_DEF("close", 0, kv_close),
    JS_CFUNC_DEF("dispose", 0, kv_dispose_method),
    JS_CFUNC_DEF("[Symbol.dispose]", 0, kv_dispose_method),
    JS_CFUNC_DEF("[Symbol.asyncDispose]", 0, kv_close),
    JS_CGETSET_DEF("closed", kv_closed_get, NULL),
};

static const JSCFunctionListEntry kv_static[] = {
    JS_CFUNC_DEF("open", 2, kv_open),
};

static const JSCFunctionListEntry kv_snap_proto[] = {
    JS_CFUNC_MAGIC_DEF("get", 1, kv_snap_get, 0),
    JS_CFUNC_MAGIC_DEF("has", 1, kv_snap_get, 1),
    JS_CFUNC_DEF("scan", 1, kv_snap_scan),
    JS_CFUNC_DEF("range", 1, kv_snap_scan),
    JS_CGETSET_DEF("seq", kv_snap_seq_get, NULL),
};

static int kv_register(JSContext* ctx, JSModuleDef* m)
{
    if (dyn_register_class_static(ctx, m, &kv_class_id, &kv_class,
            kv_proto, (int)countof(kv_proto), kv_static, (int)countof(kv_static),
            kv_ctor, "KV"))
        return -1;
    return dyn_register_class(ctx, m, &kv_snap_class_id, &kv_snap_class,
        kv_snap_proto, (int)countof(kv_snap_proto), kv_snap_ctor, "KVSnapshot");
}

int js_nat_init_kv(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:kv", kv_register);
    if (!m)
        return -1;
    if (JS_AddModuleExport(ctx, m, "KV") || JS_AddModuleExport(ctx, m, "KVSnapshot"))
        return -1;
    return 0;
}

#endif
