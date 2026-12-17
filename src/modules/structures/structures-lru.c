#include "structures-internal.h"
#include "core/ds/ds-lru.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_STRUCTURES)

typedef struct {
    dyn_lru_t lru;
    dyn_lru_t inflight;
    JSRuntime* rt;
    JSValue on_evict;
    JSValue size_calc;
    int busy;
} dsw_lru_t;

typedef struct {
    unsigned kind;
    const char* p;
    size_t n;
    const char* cstr;
    char buf[9];
} dsw_lru_key;

#define DSW_LRU_V2 0x80000000u

static void dsw_lru_free(void* native)
{
    dsw_lru_t* L = (dsw_lru_t*)native;
    if (!L)
        return;
    dyn_lru_free(&L->lru);
    dyn_lru_free(&L->inflight);
    JS_FreeValueRT(L->rt, L->on_evict);
    JS_FreeValueRT(L->rt, L->size_calc);
    dyn_ds_free(L);
}

JSClassID dsw_lru_class_id;

DYN_FINALIZER(dsw_lru)

static void dsw_lru_gc_mark(JSRuntime* rt, JSValueConst val,
    JS_MarkFunc* mark_func)
{
    dsw_lru_t* L = JS_GetOpaque(val, dsw_lru_class_id);
    ds_marker m = { rt, mark_func };
    if (!L)
        return;
    dyn_lru_each(&L->lru, ds_cell_mark, &m);
    dyn_lru_each(&L->inflight, ds_cell_mark, &m);
    JS_MarkValue(rt, L->on_evict, mark_func);
    JS_MarkValue(rt, L->size_calc, mark_func);
}

static uint64_t dsw_lru_clock(void* ud)
{
    struct timespec ts;
    (void)ud;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static dyn_lru_key dsw_lru_kv(const dsw_lru_key* k)
{
    dyn_lru_key r;
    r.kind = k->kind;
    r.p = k->p;
    r.n = k->n;
    return r;
}

const JSClassDef dsw_lru_class = {
    "LRU",
    .finalizer = dsw_lru_finalizer,
    .gc_mark = dsw_lru_gc_mark,
};

static const char* const dsw_lru_keys[] = { "ttlMs", "onEvict", "maxSize", "sizeCalculation", "allowStale", "updateAgeOnGet" };

static int dsw_lru_key_get(JSContext* ctx, JSValueConst v, dsw_lru_key* k)
{
    int tag = JS_VALUE_GET_TAG(v);
    k->cstr = NULL;
    if (tag == JS_TAG_INT || JS_TAG_IS_FLOAT64(tag)) {
        double d = tag == JS_TAG_INT ? (double)JS_VALUE_GET_INT(v) : JS_VALUE_GET_FLOAT64(v);
        if (d == 0)
            d = 0;
        if (d != d)
            d = (double)NAN;
        k->kind = DYN_LRU_KNUM;
        memcpy(k->buf, &d, 8);
        k->p = k->buf;
        k->n = 8;
        return 0;
    }
    if (JS_IsBigInt(ctx, v)) {
        int64_t x;
        JSValue back;
        int same;
        if (JS_ToBigInt64(ctx, &x, v))
            return -1;
        back = JS_NewBigInt64(ctx, x);
        if (JS_IsException(back))
            return -1;
        same = JS_StrictEq(ctx, back, v);
        JS_FreeValue(ctx, back);
        k->buf[0] = 0;
        if (!same) {
            back = JS_NewBigUint64(ctx, (uint64_t)x);
            if (JS_IsException(back))
                return -1;
            same = JS_StrictEq(ctx, back, v);
            JS_FreeValue(ctx, back);
            k->buf[0] = 1;
        }
        if (!same) {
            JS_ThrowRangeError(ctx, "LRU: a BigInt key must lie in -2^63..2^64-1");
            return -1;
        }
        memcpy(k->buf + 1, &x, 8);
        k->kind = DYN_LRU_KBIG;
        k->p = k->buf;
        k->n = 9;
        return 0;
    }
    k->cstr = JS_ToCStringLen(ctx, &k->n, v);
    if (!k->cstr)
        return -1;
    k->kind = DYN_LRU_KSTR;
    k->p = k->cstr;
    return 0;
}

static void dsw_lru_key_release(JSContext* ctx, dsw_lru_key* k)
{
    if (k->cstr)
        JS_FreeCString(ctx, k->cstr);
    k->cstr = NULL;
}

static JSValue dsw_lru_key_js(JSContext* ctx, unsigned kind, const char* p, size_t n)
{
    if (kind == DYN_LRU_KNUM && n == 8) {
        double d;
        memcpy(&d, p, 8);
        return JS_NewFloat64(ctx, d);
    }
    if (kind == DYN_LRU_KBIG && n == 9) {
        int64_t x;
        memcpy(&x, p + 1, 8);
        return p[0] ? JS_NewBigUint64(ctx, (uint64_t)x) : JS_NewBigInt64(ctx, x);
    }
    return JS_NewStringLenWtf8(ctx, p, n);
}

static JSValue dsw_lru_node_key(JSContext* ctx, const dyn_lru_node_t* n)
{
    return dsw_lru_key_js(ctx, n->kind, n->key, n->klen);
}

static int dsw_lru_opt_bool(JSContext* ctx, JSValueConst o, const char* name, int* out)
{
    JSValue v = JS_GetPropertyStr(ctx, o, name);
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v))
        *out = JS_ToBool(ctx, v);
    JS_FreeValue(ctx, v);
    return 0;
}

static int dsw_lru_opt_ms(JSContext* ctx, JSValueConst o, const char* name, int64_t* out, int allow_zero)
{
    JSValue v = JS_GetPropertyStr(ctx, o, name);
    double d;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (JS_ToFloat64(ctx, &d, v)) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    JS_FreeValue(ctx, v);
    if (!(d >= (allow_zero ? 0 : 1)) || d > 9007199254740991.0 || d != trunc(d)) {
        JS_ThrowRangeError(ctx, "LRU: %s must be an integer %s", name, allow_zero ? ">= 0" : "> 0");
        return -1;
    }
    *out = (int64_t)d;
    return 1;
}

static int dsw_lru_fn_opt(JSContext* ctx, JSValueConst o, const char* name, JSValue* out)
{
    JSValue v = JS_GetPropertyStr(ctx, o, name);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v) || JS_IsNull(v)) {
        JS_FreeValue(ctx, v);
        return 0;
    }
    if (!JS_IsFunction(ctx, v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "LRU: %s must be a function", name);
        return -1;
    }
    JS_FreeValue(ctx, *out);
    *out = v;
    return 0;
}

static dsw_lru_t* dsw_lru_new(JSContext* ctx, uint32_t cap)
{
    dsw_lru_t* L = (dsw_lru_t*)dyn_ds_calloc(1, sizeof(*L));
    if (!L)
        return NULL;
    L->rt = JS_GetRuntime(ctx);
    L->on_evict = JS_UNDEFINED;
    L->size_calc = JS_UNDEFINED;
    if (dyn_lru_init(&L->lru, cap, ds_cell_release, L->rt) < 0) {
        dyn_ds_free(L);
        return NULL;
    }
    if (dyn_lru_init(&L->inflight, DYN_MAX_CAPACITY, ds_cell_release, L->rt) < 0) {
        dyn_lru_free(&L->lru);
        dyn_ds_free(L);
        return NULL;
    }
    return L;
}

static int dsw_lru_apply_opts(JSContext* ctx, dsw_lru_t* L, JSValueConst o)
{
    int64_t ms = 0;
    int r, stale = L->lru.allow_stale, age = L->lru.update_age;
    if (dyn_opts_strict(ctx, o, dsw_lru_keys, countof(dsw_lru_keys)))
        return -1;
    r = dsw_lru_opt_ms(ctx, o, "ttlMs", &ms, 0);
    if (r < 0)
        return -1;
    if (r)
        L->lru.default_ttl = (uint64_t)ms;
    if (dsw_lru_fn_opt(ctx, o, "onEvict", &L->on_evict) < 0)
        return -1;
    r = dsw_lru_opt_ms(ctx, o, "maxSize", &ms, 0);
    if (r < 0)
        return -1;
    if (r)
        L->lru.max_size = (uint64_t)ms;
    if (dsw_lru_fn_opt(ctx, o, "sizeCalculation", &L->size_calc) < 0)
        return -1;
    if (!JS_IsUndefined(L->size_calc) && !L->lru.max_size) {
        JS_ThrowTypeError(ctx, "LRU: sizeCalculation needs maxSize");
        return -1;
    }
    if (dsw_lru_opt_bool(ctx, o, "allowStale", &stale) < 0 || dsw_lru_opt_bool(ctx, o, "updateAgeOnGet", &age) < 0)
        return -1;
    L->lru.allow_stale = (uint8_t)(stale != 0);
    L->lru.update_age = (uint8_t)(age != 0);
    return 0;
}

static int dsw_lru_cap_arg(JSContext* ctx, JSValueConst v, uint32_t* cap)
{
    if (JS_ToUint32(ctx, cap, v))
        return -1;
    if (*cap == 0) {
        JS_ThrowRangeError(ctx, "capacity must be > 0");
        return -1;
    }
    if (*cap > DYN_MAX_CAPACITY) {
        JS_ThrowRangeError(ctx, "capacity must be <= %u", DYN_MAX_CAPACITY);
        return -1;
    }
    return 0;
}

JSValue dsw_lru_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    dsw_lru_t* L;
    uint32_t cap;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "capacity required");
    if (dsw_lru_cap_arg(ctx, argv[0], &cap))
        return JS_EXCEPTION;
    L = dsw_lru_new(ctx, cap);
    if (!L)
        return JS_ThrowOutOfMemory(ctx);
    if (argc > 1 && JS_IsObject(argv[1]) && dsw_lru_apply_opts(ctx, L, argv[1]) < 0) {
        dsw_lru_free(L);
        return JS_EXCEPTION;
    }
    return dyn_plain_wrap(ctx, new_target, dsw_lru_class_id, L, dsw_lru_free);
}

static dsw_lru_t* dsw_lru_this(JSContext* ctx, JSValueConst this_val, int write)
{
    dsw_lru_t* L = (dsw_lru_t*)dyn_plain_get(ctx, this_val, dsw_lru_class_id);
    if (L && write && L->busy) {
        JS_ThrowTypeError(ctx, "LRU: onEvict must not modify the cache it is being called from");
        return NULL;
    }
    return L;
}

static int dsw_lru_notify(JSContext* ctx, dsw_lru_t* L, dyn_lru_node_t* n)
{
    JSValue args[2], r, fn;
    int rc = 0;
    dyn_cell_t v;

    if (JS_IsUndefined(L->on_evict) || L->busy) {
        dyn_lru_node_free(&L->lru, n);
        return 0;
    }
    args[0] = dsw_lru_node_key(ctx, n);
    v = dyn_lru_node_take(n);
    args[1] = ds_cell_val(&v);
    if (JS_IsException(args[0])) {
        JS_FreeValue(ctx, args[1]);
        return -1;
    }
    fn = JS_DupValue(ctx, L->on_evict);
    L->busy = 1;
    r = JS_Call(ctx, fn, JS_UNDEFINED, 2, (JSValueConst*)args);
    L->busy = 0;
    JS_FreeValue(ctx, fn);
    if (JS_IsException(r))
        rc = -1;
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, args[0]);
    JS_FreeValue(ctx, args[1]);
    return rc;
}

typedef struct {
    JSContext* ctx;
    JSValueConst this_val;
    JSValue first;
    int dead;
} dsw_lru_sink;

static void dsw_lru_notify_one(void* ud, dyn_lru_node_t* v)
{
    dsw_lru_sink* s = (dsw_lru_sink*)ud;
    dsw_lru_t* L = (dsw_lru_t*)JS_GetOpaque(s->this_val, dsw_lru_class_id);
    if (!L || s->dead) {
        dyn_cell_t c = dyn_lru_node_take(v);
        JS_FreeValue(s->ctx, ds_cell_val(&c));
    } else if (dsw_lru_notify(s->ctx, L, v) < 0) {
        if (JS_HasUncatchableException(s->ctx))
            s->dead = 1;
        else if (JS_IsUninitialized(s->first))
            s->first = JS_GetException(s->ctx);
        else
            JS_FreeValue(s->ctx, JS_GetException(s->ctx));
    }
}

static int dsw_lru_notify_chain(JSContext* ctx, JSValueConst this_val, dsw_lru_t* L, dyn_lru_node_t* chain)
{
    dsw_lru_sink s = { ctx, this_val, JS_UNINITIALIZED, 0 };
    (void)L;
    dyn_lru_chain_drain(chain, dsw_lru_notify_one, &s);
    if (s.dead) {
        JS_FreeValue(ctx, s.first);
        return -1;
    }
    if (!JS_IsUninitialized(s.first)) {
        JS_Throw(ctx, s.first);
        return -1;
    }
    return 0;
}

static int dsw_lru_sized(JSContext* ctx, JSValueConst this_val, int* sized)
{
    const dsw_lru_t* L = (const dsw_lru_t*)dyn_plain_get(ctx, this_val, dsw_lru_class_id);
    if (!L)
        return -1;
    *sized = L->lru.max_size != 0;
    return 0;
}

static int dsw_lru_size_calc_dup(JSContext* ctx, JSValueConst this_val, JSValue* fn)
{
    const dsw_lru_t* L = (const dsw_lru_t*)dyn_plain_get(ctx, this_val, dsw_lru_class_id);
    if (!L)
        return -1;
    *fn = JS_DupValue(ctx, L->size_calc);
    return 0;
}

static int dsw_lru_size_of(JSContext* ctx, JSValueConst this_val, JSValueConst key, JSValueConst value, JSValueConst opts, uint64_t* size)
{
    JSValue v = JS_UNDEFINED, fn;
    double d;
    int sized;
    *size = 0;
    if (dsw_lru_sized(ctx, this_val, &sized) < 0)
        return -1;
    if (!sized)
        return 0;
    if (JS_IsObject(opts)) {
        v = JS_GetPropertyStr(ctx, opts, "size");
        if (JS_IsException(v))
            return -1;
    }
    if (JS_IsUndefined(v)) {
        JSValueConst a[2];
        if (dsw_lru_size_calc_dup(ctx, this_val, &fn) < 0)
            return -1;
        if (JS_IsUndefined(fn)) {
            JS_ThrowTypeError(ctx, "LRU: an entry needs a size (opts.size or sizeCalculation) when maxSize is set");
            return -1;
        }
        a[0] = value;
        a[1] = key;
        v = JS_Call(ctx, fn, JS_UNDEFINED, 2, a);
        JS_FreeValue(ctx, fn);
        if (JS_IsException(v))
            return -1;
    }
    if (!JS_IsNumber(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "LRU: an entry size must be a number");
        return -1;
    }
    JS_ToFloat64(ctx, &d, v);
    JS_FreeValue(ctx, v);
    if (!(d >= 1) || d > 9007199254740991.0 || d != trunc(d)) {
        JS_ThrowRangeError(ctx, "LRU: an entry size must be a positive integer");
        return -1;
    }
    *size = (uint64_t)d;
    return 0;
}

static int dsw_lru_store(JSContext* ctx, JSValueConst this_val, JSValueConst key, JSValueConst value, int64_t ttl_ms, JSValueConst opts)
{
    dsw_lru_t* L;
    dsw_lru_key k;
    dyn_lru_key kk;
    dyn_lru_node_t* victims;
    dyn_cell_t c;
    uint64_t size;
    int rc;
    if (dsw_lru_size_of(ctx, this_val, key, value, opts, &size) < 0)
        return -1;
    if (dsw_lru_key_get(ctx, key, &k) < 0)
        return -1;
    L = dsw_lru_this(ctx, this_val, 1);
    if (!L) {
        dsw_lru_key_release(ctx, &k);
        return -1;
    }
    kk = dsw_lru_kv(&k);
    c = ds_val_cell(value);
    rc = dyn_lru_put(&L->lru, &L->inflight, &kk, &c, ttl_ms, size, dsw_lru_clock, NULL, &victims);
    dsw_lru_key_release(ctx, &k);
    if (rc < 0) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    if (rc == DYN_LRU_REJECTED)
        return 0;
    JS_DupValue(ctx, value);
    if (victims)
        return dsw_lru_notify_chain(ctx, this_val, L, victims);
    return 0;
}

static JSValue dsw_lru_put(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    int64_t ms = -1;
    JSValueConst opts = JS_UNDEFINED;
    JSValueConst value = argc > 1 ? argv[1] : JS_UNDEFINED;
    if (magic == 1) {
        if (argc < 3)
            return JS_ThrowTypeError(ctx, "setWithTTL(key, value, ms): ms is required");
        if (JS_ToInt64(ctx, &ms, argv[2]))
            return JS_EXCEPTION;
        if (ms <= 0)
            return JS_ThrowRangeError(ctx, "setWithTTL: ms must be > 0");
    } else if (magic == 0 && argc > 2 && !JS_IsUndefined(argv[2])) {
        static const char* const keys[] = { "ttl", "size" };
        int r;
        if (!JS_IsObject(argv[2]))
            return JS_ThrowTypeError(ctx, "LRU.set: options must be an object");
        if (dyn_opts_strict(ctx, argv[2], keys, countof(keys)))
            return JS_EXCEPTION;
        r = dsw_lru_opt_ms(ctx, argv[2], "ttl", &ms, 1);
        if (r < 0)
            return JS_EXCEPTION;
        if (!r)
            ms = -1;
        opts = argv[2];
    }
    if (dsw_lru_store(ctx, this_val, argc > 0 ? argv[0] : JS_UNDEFINED, value, ms, opts) < 0)
        return JS_EXCEPTION;
    return JS_DupValue(ctx, this_val);
}

static int dsw_lru_lookup(JSContext* ctx, JSValueConst this_val, JSValueConst key, int mode, JSValue* out)
{
    dsw_lru_t* L;
    dsw_lru_key k;
    dyn_lru_key kk;
    dyn_lru_node_t* dropped;
    const dyn_cell_t* val;
    int r;
    *out = JS_UNDEFINED;
    if (dsw_lru_key_get(ctx, key, &k) < 0)
        return -1;
    L = dsw_lru_this(ctx, this_val, mode == DYN_LRU_GET);
    if (!L) {
        dsw_lru_key_release(ctx, &k);
        return -1;
    }
    kk = dsw_lru_kv(&k);
    r = dyn_lru_lookup(&L->lru, &kk, mode, dsw_lru_clock, NULL, &val, &dropped);
    dsw_lru_key_release(ctx, &k);
    if (val && mode != DYN_LRU_HAS)
        *out = JS_DupValue(ctx, ds_cell_val(val));
    if (dropped && dsw_lru_notify_chain(ctx, this_val, L, dropped) < 0) {
        JS_FreeValue(ctx, *out);
        *out = JS_UNDEFINED;
        return -1;
    }
    return r;
}

static JSValue dsw_lru_get(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValue v;
    int r = dsw_lru_lookup(ctx, this_val, argc > 0 ? argv[0] : JS_UNDEFINED, magic, &v);
    if (r < 0)
        return JS_EXCEPTION;
    if (magic == 2)
        return JS_NewBool(ctx, r > 0);
    return v;
}

static JSValue dsw_lru_remaining(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_lru_t* L;
    dsw_lru_key k;
    dyn_lru_key kk;
    uint64_t ms = 0;
    int r;
    if (dsw_lru_key_get(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, &k) < 0)
        return JS_EXCEPTION;
    L = dsw_lru_this(ctx, this_val, 0);
    if (!L) {
        dsw_lru_key_release(ctx, &k);
        return JS_EXCEPTION;
    }
    kk = dsw_lru_kv(&k);
    r = dyn_lru_remaining(&L->lru, &kk, dsw_lru_clock, NULL, &ms);
    dsw_lru_key_release(ctx, &k);
    if (r == 0)
        return JS_NewInt32(ctx, 0);
    if (r == 1)
        return JS_NewFloat64(ctx, (double)INFINITY);
    return JS_NewInt64(ctx, (int64_t)ms);
}

static JSValue dsw_lru_delete(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_lru_t* L;
    dsw_lru_key k;
    dyn_lru_key kk;
    uint32_t r;
    if (dsw_lru_key_get(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, &k) < 0)
        return JS_EXCEPTION;
    L = dsw_lru_this(ctx, this_val, 1);
    if (!L) {
        dsw_lru_key_release(ctx, &k);
        return JS_EXCEPTION;
    }
    kk = dsw_lru_kv(&k);
    r = dyn_lru_delete_many(&L->lru, &L->inflight, &kk, 1);
    dsw_lru_key_release(ctx, &k);
    return JS_NewBool(ctx, r != 0);
}

static JSValue dsw_lru_purge_expired(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_lru_t* L;
    dyn_lru_node_t* dead;
    uint32_t removed;
    (void)argc;
    (void)argv;
    L = dsw_lru_this(ctx, this_val, 1);
    if (!L)
        return JS_EXCEPTION;
    removed = dyn_lru_purge(&L->lru, dsw_lru_clock(NULL), &dead);
    if (dsw_lru_notify_chain(ctx, this_val, L, dead) < 0)
        return JS_EXCEPTION;
    return JS_NewUint32(ctx, removed);
}

static JSValue dsw_lru_get_stats(JSContext* ctx, JSValueConst this_val)
{
    dsw_lru_t* L = (dsw_lru_t*)dyn_plain_get(ctx, this_val, dsw_lru_class_id);
    JSValue o;

    if (!L)
        return JS_EXCEPTION;
    o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
#define STAT(name, v)                                                           \
    if (JS_DefinePropertyValueStr(ctx, o, name, JS_NewInt64(ctx, (int64_t)(v)), \
            JS_PROP_C_W_E)                                                      \
        < 0) {                                                                  \
        JS_FreeValue(ctx, o);                                                   \
        return JS_EXCEPTION;                                                    \
    }
    STAT("hits", L->lru.hits)
    STAT("misses", L->lru.misses)
    STAT("evictions", L->lru.evictions)
    STAT("expired", L->lru.expired)
    STAT("size", L->lru.count)
    STAT("capacity", L->lru.cap)
#undef STAT
    return o;
}

static JSValue dsw_lru_getter(JSContext* ctx, JSValueConst this_val, int magic)
{
    dsw_lru_t* L = (dsw_lru_t*)dyn_plain_get(ctx, this_val, dsw_lru_class_id);
    if (!L)
        return JS_EXCEPTION;
    switch (magic) {
    case 0:
        return JS_NewInt64(ctx, (int64_t)L->lru.count);
    case 1:
        return JS_NewInt64(ctx, (int64_t)L->lru.cap);
    case 2:
        return JS_NewInt64(ctx, (int64_t)L->lru.total);
    case 3:
        return JS_NewInt64(ctx, (int64_t)L->lru.max_size);
    default:
        return ds_bytes_js(ctx, sizeof(*L) + dyn_lru_bytes(&L->lru) + dyn_lru_bytes(&L->inflight));
    }
}

static JSValue dsw_lru_list(JSContext* ctx, JSValueConst this_val, int what, int rev, int as_iter)
{
    dsw_lru_t* L = (dsw_lru_t*)dyn_plain_get(ctx, this_val, dsw_lru_class_id);
    const dyn_lru_node_t** nodes;
    JSValue* vals;
    uint32_t k, i;
    if (!L)
        return JS_EXCEPTION;
    nodes = (const dyn_lru_node_t**)dyn_ds_malloc(sizeof(*nodes) * ((size_t)L->lru.count + 1));
    vals = nodes ? ds_vals_alloc(ctx, L->lru.count) : NULL;
    if (!vals) {
        dyn_ds_free(nodes);
        return nodes ? JS_EXCEPTION : JS_ThrowOutOfMemory(ctx);
    }
    k = dyn_lru_collect(&L->lru, dsw_lru_clock(NULL), rev, nodes);
    for (i = 0; i < k; i++) {
        const dyn_lru_node_t* n = nodes[i];
        if (what == 0)
            vals[i] = dsw_lru_node_key(ctx, n);
        else if (what == 1)
            vals[i] = JS_DupValue(ctx, ds_cell_val(&n->value));
        else
            vals[i] = ds2_tuple2(ctx, dsw_lru_node_key(ctx, n), JS_DupValue(ctx, ds_cell_val(&n->value)));
        if (JS_IsException(vals[i])) {
            ds_vals_free(ctx, vals, i);
            dyn_ds_free(nodes);
            return JS_EXCEPTION;
        }
    }
    dyn_ds_free(nodes);
    return as_iter ? ds_iter_take(ctx, vals, k) : ds_arr_take(ctx, vals, k);
}

static JSValue dsw_lru_entries(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return dsw_lru_list(ctx, this_val, 2, 0, 0);
}

static JSValue dsw_lru_snapshot(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    (void)argc;
    (void)argv;
    return dsw_lru_list(ctx, this_val, magic & 3, magic & 4, 1);
}

static void dsw_lru_keys_release(JSContext* ctx, dsw_lru_key* ks, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        dsw_lru_key_release(ctx, &ks[i]);
    dyn_ds_free(ks);
}

static int dsw_lru_keys_get(JSContext* ctx, const JSValue* keys, uint32_t n, dsw_lru_key** pks, dyn_lru_key** pkv)
{
    dsw_lru_key* ks = (dsw_lru_key*)dyn_ds_malloc(sizeof(*ks) * ((size_t)n + 1));
    dyn_lru_key* kv = ks ? (dyn_lru_key*)dyn_ds_malloc(sizeof(*kv) * ((size_t)n + 1)) : NULL;
    uint32_t i;
    if (!kv) {
        dyn_ds_free(ks);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    for (i = 0; i < n; i++) {
        if (dsw_lru_key_get(ctx, keys[i], &ks[i]) < 0) {
            dsw_lru_keys_release(ctx, ks, i);
            dyn_ds_free(kv);
            return -1;
        }
        kv[i] = dsw_lru_kv(&ks[i]);
    }
    *pks = ks;
    *pkv = kv;
    return 0;
}

static JSValue dsw_lru_get_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValue* keys;
    dsw_lru_key* ks;
    dyn_lru_key* kv;
    dsw_lru_t* L;
    uint32_t n, i;
    JSValue r = JS_EXCEPTION;
    (void)argc;
    if (ds_vals_collect(ctx, argv[0], magic == 0 ? "getMany" : magic == 1 ? "hasMany" : "deleteMany", DYN_DS_MAX_ITEMS, &keys, &n) < 0)
        return JS_EXCEPTION;
    if (dsw_lru_keys_get(ctx, keys, n, &ks, &kv) < 0) {
        ds_vals_free(ctx, keys, n);
        return JS_EXCEPTION;
    }
    L = dsw_lru_this(ctx, this_val, magic != 1);
    if (!L)
        goto done;
    if (magic == 0) {
        const dyn_cell_t** vp = (const dyn_cell_t**)dyn_ds_malloc(sizeof(*vp) * ((size_t)n + 1));
        dyn_lru_node_t* dropped;
        if (!vp) {
            JS_ThrowOutOfMemory(ctx);
            goto done;
        }
        dyn_lru_get_many(&L->lru, kv, n, dsw_lru_clock, NULL, vp, &dropped);
        for (i = 0; i < n; i++) {
            JS_FreeValue(ctx, keys[i]);
            keys[i] = vp[i] ? JS_DupValue(ctx, ds_cell_val(vp[i])) : JS_UNDEFINED;
        }
        dyn_ds_free(vp);
        if (dropped && dsw_lru_notify_chain(ctx, this_val, L, dropped) < 0)
            goto done;
        dsw_lru_keys_release(ctx, ks, n);
        dyn_ds_free(kv);
        return ds_arr_take(ctx, keys, n);
    }
    if (magic == 1) {
        uint8_t* out = (uint8_t*)dyn_ds_malloc((size_t)n + 1);
        if (!out) {
            JS_ThrowOutOfMemory(ctx);
            goto done;
        }
        dyn_lru_has_many(&L->lru, kv, n, dsw_lru_clock, NULL, out);
        r = sdb_typed_out(ctx, out, n, JS_TYPED_ARRAY_UINT8);
        dyn_ds_free(out);
    } else {
        r = JS_NewInt64(ctx, dyn_lru_delete_many(&L->lru, &L->inflight, kv, n));
    }
done:
    dsw_lru_keys_release(ctx, ks, n);
    dyn_ds_free(kv);
    ds_vals_free(ctx, keys, n);
    return r;
}

static int dsw_lru_store_many(JSContext* ctx, JSValueConst this_val, JSValue* keys, dyn_cell_t* vals, uint32_t n)
{
    dsw_lru_key* ks = NULL;
    dyn_lru_key* kv = NULL;
    uint64_t* sizes;
    dyn_lru_node_t* victims;
    dsw_lru_t* L;
    uint32_t i;
    int rc = -1, consumed = 0;
    sizes = (uint64_t*)dyn_ds_malloc(sizeof(uint64_t) * ((size_t)n + 1));
    if (!sizes) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    for (i = 0; i < n; i++)
        if (dsw_lru_size_of(ctx, this_val, keys[i], ds_cell_val(&vals[i]), JS_UNDEFINED, &sizes[i]) < 0)
            goto fail;
    if (dsw_lru_keys_get(ctx, keys, n, &ks, &kv) < 0)
        goto fail;
    L = dsw_lru_this(ctx, this_val, 1);
    if (!L)
        goto fail;
    rc = dyn_lru_put_many(&L->lru, &L->inflight, kv, vals, sizes, n, dsw_lru_clock, NULL, &victims);
    consumed = 1;
    if (rc < 0)
        JS_ThrowOutOfMemory(ctx);
    if (victims && dsw_lru_notify_chain(ctx, this_val, L, victims) < 0)
        rc = -1;
fail:
    if (ks)
        dsw_lru_keys_release(ctx, ks, n);
    dyn_ds_free(kv);
    dyn_ds_free(sizes);
    if (consumed)
        dyn_ds_free(vals);
    else
        ds_cells_free(ctx, vals, n);
    return rc;
}

static JSValue dsw_lru_set_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue* keys;
    dyn_cell_t* vals;
    uint32_t n, nv;
    int rc;
    (void)argc;
    if (ds_vals_collect(ctx, argv[0], "setMany", DYN_DS_MAX_ITEMS, &keys, &n) < 0)
        return JS_EXCEPTION;
    if (ds_cells_collect(ctx, argv[1], "setMany", DYN_DS_MAX_ITEMS, &vals, &nv) < 0) {
        ds_vals_free(ctx, keys, n);
        return JS_EXCEPTION;
    }
    if (n != nv) {
        ds_vals_free(ctx, keys, n);
        ds_cells_free(ctx, vals, nv);
        return JS_ThrowRangeError(ctx, "setMany: %u keys but %u values", (unsigned)n, (unsigned)nv);
    }
    rc = dsw_lru_store_many(ctx, this_val, keys, vals, n);
    ds_vals_free(ctx, keys, n);
    return rc < 0 ? JS_EXCEPTION : JS_DupValue(ctx, this_val);
}

static JSValue dsw_lru_misc(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    dsw_lru_t* L = dsw_lru_this(ctx, this_val, 1);
    (void)argc;
    (void)argv;
    if (!L)
        return JS_EXCEPTION;
    if (magic == 0) {
        if (dyn_lru_reset(&L->lru) < 0)
            return JS_ThrowOutOfMemory(ctx);
        dyn_lru_flight_clear(&L->inflight);
        return JS_UNDEFINED;
    }
    dyn_lru_shrink(&L->lru);
    dyn_lru_shrink(&L->inflight);
    return JS_DupValue(ctx, this_val);
}

static JSValue dsw_lru_clone(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_lru_t *L, *C;
    (void)argc;
    (void)argv;
    L = (dsw_lru_t*)dyn_plain_get(ctx, this_val, dsw_lru_class_id);
    if (!L)
        return JS_EXCEPTION;
    C = dsw_lru_new(ctx, L->lru.cap);
    if (!C)
        return JS_ThrowOutOfMemory(ctx);
    C->on_evict = JS_DupValue(ctx, L->on_evict);
    C->size_calc = JS_DupValue(ctx, L->size_calc);
    if (dyn_lru_clone(&C->lru, &L->lru, ds_cell_dup, L->rt) < 0) {
        dsw_lru_free(C);
        return JS_ThrowOutOfMemory(ctx);
    }
    return dyn_plain_wrap(ctx, JS_UNDEFINED, dsw_lru_class_id, C, dsw_lru_free);
}

static JSValue dsw_lru_equals(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_lru_t *L, *O;
    (void)argc;
    L = (dsw_lru_t*)dyn_plain_get(ctx, this_val, dsw_lru_class_id);
    if (!L)
        return JS_EXCEPTION;
    if (!ds_same_class(ctx, argv[0], dsw_lru_class_id, (void**)&O))
        return JS_FALSE;
    return JS_NewBool(ctx, dyn_lru_equal(&L->lru, &O->lru, ds_cell_same, ctx) == 1);
}

static void dsw_lru_fetch_forget(JSValueConst self, JSValueConst p, const dsw_lru_key* k)
{
    dsw_lru_t* L = (dsw_lru_t*)JS_GetOpaque(self, dsw_lru_class_id);
    dyn_lru_key kk = dsw_lru_kv(k);
    dyn_cell_t token = ds_val_cell(p);
    if (L)
        dyn_lru_flight_end(&L->inflight, &kk, &token);
}

static JSValue dsw_lru_fetch_rx(JSContext* ctx, JSValueConst data, int magic, int is_reject, JSValueConst arg)
{
    JSValue self = JS_GetPropertyUint32(ctx, data, 0);
    JSValue p = JS_GetPropertyUint32(ctx, data, 1);
    JSValue key = JS_GetPropertyUint32(ctx, data, 2);
    dsw_lru_t* L = (dsw_lru_t*)JS_GetOpaque(self, dsw_lru_class_id);
    dsw_lru_key k;
    int own = 0, rc;
    (void)magic;
    if (JS_IsException(self) || JS_IsException(p) || JS_IsException(key)) {
        rc = -1;
        goto done;
    }
    if (L) {
        if (dsw_lru_key_get(ctx, key, &k) < 0) {
            rc = dyn_settle_value(ctx, p, JS_EXCEPTION);
            goto done;
        }
        L = (dsw_lru_t*)JS_GetOpaque(self, dsw_lru_class_id);
        if (L) {
            dyn_lru_key kk = dsw_lru_kv(&k);
            dyn_cell_t token = ds_val_cell(p);
            own = dyn_lru_flight_end(&L->inflight, &kk, &token);
        }
        dsw_lru_key_release(ctx, &k);
    }
    if (is_reject)
        rc = dyn_settle(ctx, p, arg, 1);
    else if (own && dsw_lru_store(ctx, self, key, arg, -1, JS_UNDEFINED) < 0)
        rc = dyn_settle_value(ctx, p, JS_EXCEPTION);
    else
        rc = dyn_settle(ctx, p, arg, 0);
done:
    JS_FreeValue(ctx, self);
    JS_FreeValue(ctx, p);
    JS_FreeValue(ctx, key);
    return rc < 0 ? JS_EXCEPTION : JS_UNDEFINED;
}

static JSValue dsw_lru_fetch_fail(JSContext* ctx, JSValue data, JSValue p, JSValueConst self, const dsw_lru_key* k)
{
    JSValue ex, r;
    if (JS_HasUncatchableException(ctx)) {
        dsw_lru_fetch_forget(self, p, k);
        JS_FreeValue(ctx, data);
        JS_FreeValue(ctx, p);
        return JS_EXCEPTION;
    }
    ex = JS_GetException(ctx);
    r = dsw_lru_fetch_rx(ctx, data, 0, 1, ex);
    JS_FreeValue(ctx, ex);
    JS_FreeValue(ctx, data);
    if (JS_IsException(r)) {
        JS_FreeValue(ctx, p);
        return JS_EXCEPTION;
    }
    return p;
}

static JSValue dsw_lru_fetch(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dsw_lru_t* L;
    dsw_lru_key k;
    dyn_lru_key kk;
    const dyn_cell_t* f;
    JSValue p, r, data, rx, cur, kv, fn, items[3];
    dyn_cell_t c;
    int hit;
    if (argc < 2 || !JS_IsFunction(ctx, argv[1]))
        return JS_ThrowTypeError(ctx, "LRU.fetch(key, loader): loader must be a function");
    hit = dsw_lru_lookup(ctx, this_val, argv[0], 0, &cur);
    if (hit < 0)
        return JS_EXCEPTION;
    if (hit) {
        p = JS_NewPromisePending(ctx);
        if (!JS_IsException(p) && JS_PromiseSettle(ctx, p, cur, 0) < 0) {
            JS_FreeValue(ctx, p);
            p = JS_EXCEPTION;
        }
        JS_FreeValue(ctx, cur);
        return p;
    }
    if (dsw_lru_key_get(ctx, argv[0], &k) < 0)
        return JS_EXCEPTION;
    L = dsw_lru_this(ctx, this_val, 0);
    if (!L) {
        dsw_lru_key_release(ctx, &k);
        return JS_EXCEPTION;
    }
    kk = dsw_lru_kv(&k);
    f = dyn_lru_flight_find(&L->inflight, &kk);
    if (f) {
        dsw_lru_key_release(ctx, &k);
        return JS_DupValue(ctx, ds_cell_val(f));
    }
    kv = dsw_lru_key_js(ctx, k.kind, k.p, k.n);
    if (JS_IsException(kv)) {
        dsw_lru_key_release(ctx, &k);
        return JS_EXCEPTION;
    }
    p = JS_NewPromisePending(ctx);
    if (JS_IsException(p)) {
        dsw_lru_key_release(ctx, &k);
        JS_FreeValue(ctx, kv);
        return p;
    }
    items[0] = JS_DupValue(ctx, this_val);
    items[1] = JS_DupValue(ctx, p);
    items[2] = JS_DupValue(ctx, kv);
    data = JS_NewArrayFrom(ctx, 3, items);
    if (JS_IsException(data)) {
        dsw_lru_key_release(ctx, &k);
        JS_FreeValue(ctx, kv);
        JS_FreeValue(ctx, p);
        return JS_EXCEPTION;
    }
    L = (dsw_lru_t*)JS_GetOpaque(this_val, dsw_lru_class_id);
    c = ds_val_cell(p);
    if (!L || dyn_lru_flight_begin(&L->inflight, &kk, &c) < 0) {
        dsw_lru_key_release(ctx, &k);
        JS_FreeValue(ctx, kv);
        JS_FreeValue(ctx, data);
        JS_FreeValue(ctx, p);
        return L ? JS_ThrowOutOfMemory(ctx) : JS_ThrowTypeError(ctx, "LRU: not an LRU");
    }
    JS_DupValue(ctx, p);
    fn = JS_DupValue(ctx, argv[1]);
    r = JS_Call(ctx, fn, JS_UNDEFINED, 1, (JSValueConst*)&kv);
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, kv);
    if (JS_IsException(r)) {
        p = dsw_lru_fetch_fail(ctx, data, p, this_val, &k);
        dsw_lru_key_release(ctx, &k);
        return p;
    }
    rx = JS_NewPromiseReaction(ctx, dsw_lru_fetch_rx, data, 0);
    if (JS_IsException(rx) || JS_PromiseUponResolvedWith(ctx, r, rx) < 0) {
        JS_FreeValue(ctx, rx);
        JS_FreeValue(ctx, r);
        p = dsw_lru_fetch_fail(ctx, data, p, this_val, &k);
        dsw_lru_key_release(ctx, &k);
        return p;
    }
    dsw_lru_key_release(ctx, &k);
    JS_FreeValue(ctx, rx);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, data);
    return p;
}

JSValue dsw_lru_from(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue* ents;
    JSValue *keys = NULL, obj, capv, a[2];
    dyn_cell_t* vals = NULL;
    uint32_t n, i, cap;
    (void)this_val;
    if (ds_vals_collect(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "LRU.from", DYN_DS_MAX_ITEMS, &ents, &n) < 0)
        return JS_EXCEPTION;
    cap = n ? n : 1;
    if (cap > DYN_MAX_CAPACITY)
        cap = DYN_MAX_CAPACITY;
    capv = argc > 1 && !JS_IsUndefined(argv[1]) ? JS_DupValue(ctx, argv[1]) : JS_NewInt64(ctx, cap);
    a[0] = capv;
    a[1] = argc > 2 ? argv[2] : JS_UNDEFINED;
    obj = dsw_lru_ctor(ctx, JS_UNDEFINED, 2, (JSValueConst*)a);
    JS_FreeValue(ctx, capv);
    if (JS_IsException(obj)) {
        ds_vals_free(ctx, ents, n);
        return obj;
    }
    keys = ds_vals_alloc(ctx, n);
    vals = keys ? ds_cells_alloc(ctx, n) : NULL;
    if (!vals)
        goto fail0;
    for (i = 0; i < n; i++) {
        JSValue k, v;
        if (!JS_IsObject(ents[i])) {
            JS_ThrowTypeError(ctx, "LRU.from: entry %u is not a [key, value] pair", (unsigned)i);
            goto fail;
        }
        k = JS_GetPropertyUint32(ctx, ents[i], 0);
        v = JS_IsException(k) ? JS_EXCEPTION : JS_GetPropertyUint32(ctx, ents[i], 1);
        if (JS_IsException(k) || JS_IsException(v)) {
            JS_FreeValue(ctx, k);
            goto fail;
        }
        keys[i] = k;
        vals[i] = ds_val_cell(v);
    }
    ds_vals_free(ctx, ents, n);
    i = dsw_lru_store_many(ctx, obj, keys, vals, n) < 0;
    ds_vals_free(ctx, keys, n);
    if (i) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
fail:
    ds_vals_free(ctx, keys, i);
    ds_cells_free(ctx, vals, i);
    keys = NULL;
    vals = NULL;
fail0:
    dyn_ds_free(keys);
    dyn_ds_free(vals);
    ds_vals_free(ctx, ents, n);
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

const JSCFunctionListEntry dsw_lru_proto[] = {
    JS_CFUNC_MAGIC_DEF("get", 1, dsw_lru_get, 0),
    JS_CFUNC_MAGIC_DEF("peek", 1, dsw_lru_get, 1),
    JS_CFUNC_MAGIC_DEF("has", 1, dsw_lru_get, 2),
    JS_CFUNC_MAGIC_DEF("put", 2, dsw_lru_put, 2),
    JS_CFUNC_MAGIC_DEF("set", 2, dsw_lru_put, 0),
    JS_CFUNC_MAGIC_DEF("setWithTTL", 3, dsw_lru_put, 1),
    JS_CFUNC_DEF("getRemainingTTL", 1, dsw_lru_remaining),
    JS_CFUNC_DEF("fetch", 2, dsw_lru_fetch),
    JS_CFUNC_DEF("purgeExpired", 0, dsw_lru_purge_expired),
    JS_CGETSET_DEF("stats", dsw_lru_get_stats, NULL),
    JS_CFUNC_DEF("delete", 1, dsw_lru_delete),
    JS_CFUNC_DEF("entries", 0, dsw_lru_entries),
    JS_CFUNC_MAGIC_DEF("keys", 0, dsw_lru_snapshot, 0),
    JS_CFUNC_MAGIC_DEF("values", 0, dsw_lru_snapshot, 1),
    JS_CFUNC_MAGIC_DEF("[Symbol.iterator]", 0, dsw_lru_snapshot, 2),
    JS_CFUNC_MAGIC_DEF("rkeys", 0, dsw_lru_snapshot, 4),
    JS_CFUNC_MAGIC_DEF("rvalues", 0, dsw_lru_snapshot, 5),
    JS_CFUNC_MAGIC_DEF("rentries", 0, dsw_lru_snapshot, 6),
    JS_CFUNC_MAGIC_DEF("getMany", 1, dsw_lru_get_many, 0),
    JS_CFUNC_MAGIC_DEF("hasMany", 1, dsw_lru_get_many, 1),
    JS_CFUNC_MAGIC_DEF("deleteMany", 1, dsw_lru_get_many, 2),
    JS_CFUNC_DEF("setMany", 2, dsw_lru_set_many),
    JS_CFUNC_MAGIC_DEF("clear", 0, dsw_lru_misc, 0),
    JS_CFUNC_MAGIC_DEF("shrinkToFit", 0, dsw_lru_misc, 1),
    JS_CFUNC_DEF("clone", 0, dsw_lru_clone),
    JS_CFUNC_DEF("equals", 1, dsw_lru_equals),
    JS_CGETSET_MAGIC_DEF("size", dsw_lru_getter, NULL, 0),
    JS_CGETSET_MAGIC_DEF("capacity", dsw_lru_getter, NULL, 1),
    JS_CGETSET_MAGIC_DEF("calculatedSize", dsw_lru_getter, NULL, 2),
    JS_CGETSET_MAGIC_DEF("maxSize", dsw_lru_getter, NULL, 3),
    JS_CGETSET_MAGIC_DEF("bytes", dsw_lru_getter, NULL, 4),
};

int dsw_lru_write(JSContext* ctx, dyn_ser_t* w, JSValueConst obj)
{
    dsw_lru_t* L = JS_GetOpaque(obj, dsw_lru_class_id);
    const dyn_lru_node_t** nodes;
    JSValue* vals;
    JSValue arr;
    uint32_t i, k, flag;
    int r = -1;
    if (!L)
        return -1;
    flag = dyn_lru_key_kinds(&L->lru) & ~(1u << DYN_LRU_KSTR) ? DSW_LRU_V2 : 0;
    if (dyn_ser_u32(w, L->lru.cap | flag) < 0 || dyn_ser_u32(w, L->lru.count) < 0)
        return -1;
    nodes = (const dyn_lru_node_t**)dyn_ds_malloc(sizeof(*nodes) * ((size_t)L->lru.count + 1));
    if (!nodes)
        return -1;
    k = dyn_lru_collect(&L->lru, 0, 1, nodes);
    for (i = 0; i < k; i++) {
        const dyn_lru_node_t* n = nodes[i];
        if (flag) {
            uint8_t* tmp = (uint8_t*)dyn_ds_malloc(n->klen + 1);
            int rc;
            if (!tmp)
                goto done;
            tmp[0] = (uint8_t)n->kind;
            memcpy(tmp + 1, n->key, n->klen);
            rc = dyn_ser_blob(w, (const char*)tmp, n->klen + 1);
            dyn_ds_free(tmp);
            if (rc < 0)
                goto done;
        } else if (dyn_ser_blob(w, n->key, n->klen) < 0) {
            goto done;
        }
    }
    vals = ds_vals_alloc(ctx, k);
    if (!vals)
        goto done;
    for (i = 0; i < k; i++)
        vals[i] = JS_DupValue(ctx, ds_cell_val(&nodes[i]->value));
    arr = ds_arr_take(ctx, vals, k);
    if (JS_IsException(arr))
        goto done;
    r = dyn_codec_write_values(ctx, w, arr);
    JS_FreeValue(ctx, arr);
done:
    dyn_ds_free(nodes);
    return r;
}

JSValue dsw_lru_read(JSContext* ctx, dyn_de_t* r, JSValueConst opts)
{
    uint32_t cap = dyn_de_u32(r), n, i, v2;
    JSValue obj, vals, arg;
    const char** keys;
    size_t* klens;
    JSAtom put_atom;
    (void)opts;

    v2 = cap & DSW_LRU_V2;
    cap &= ~DSW_LRU_V2;
    if (!dyn_de_ok(r) || cap == 0 || cap > DYN_MAX_CAPACITY)
        return dyn_codec_throw(ctx, DYN_DE_TRUNCATED);
    if (dyn_de_count(r, &n, 4) < 0 || n > cap)
        return dyn_codec_throw(ctx, DYN_DE_TRUNCATED);
    keys = dyn_ds_calloc(n ? n : 1, sizeof(*keys));
    klens = dyn_ds_calloc(n ? n : 1, sizeof(*klens));
    if (!keys || !klens) {
        dyn_ds_free(keys);
        dyn_ds_free(klens);
        return JS_ThrowOutOfMemory(ctx);
    }
    for (i = 0; i < n; i++) {
        keys[i] = dyn_de_blob(r, &klens[i]);
        if (v2 && dyn_de_ok(r)) {
            unsigned kd = klens[i] ? (unsigned char)keys[i][0] : 255u;
            if (kd > DYN_LRU_KBIG || (kd == DYN_LRU_KNUM && klens[i] != 9) || (kd == DYN_LRU_KBIG && (klens[i] != 10 || (unsigned char)keys[i][1] > 1))) {
                dyn_ds_free(keys);
                dyn_ds_free(klens);
                return dyn_codec_throw(ctx, DYN_DE_TRUNCATED);
            }
        }
    }
    if (!dyn_de_ok(r)) {
        dyn_ds_free(keys);
        dyn_ds_free(klens);
        return dyn_codec_throw(ctx, DYN_DE_TRUNCATED);
    }
    vals = dyn_ds_read_values(ctx, r, n);
    if (JS_IsException(vals)) {
        dyn_ds_free(keys);
        dyn_ds_free(klens);
        return vals;
    }
    arg = JS_NewInt64(ctx, (int64_t)cap);
    obj = dyn_ds_construct(ctx, dsw_lru_class_id, 1, (JSValueConst*)&arg);
    JS_FreeValue(ctx, arg);
    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, vals);
        dyn_ds_free(keys);
        dyn_ds_free(klens);
        return obj;
    }
    put_atom = JS_NewAtom(ctx, "put");
    for (i = 0; i < n; i++) {
        JSValue args[2];
        int bad;
        args[0] = v2 ? dsw_lru_key_js(ctx, (unsigned char)keys[i][0], keys[i] + 1, klens[i] - 1) : JS_NewStringLenWtf8(ctx, keys[i], klens[i]);
        args[1] = dyn_ds_value_at(ctx, vals, i);
        bad = put_atom == JS_ATOM_NULL || JS_IsException(args[0]) || JS_IsException(args[1]) || dyn_ds_invoke_atom(ctx, obj, put_atom, 2, (JSValueConst*)args) < 0;
        JS_FreeValue(ctx, args[0]);
        JS_FreeValue(ctx, args[1]);
        if (bad) {
            JS_FreeAtom(ctx, put_atom);
            JS_FreeValue(ctx, obj);
            JS_FreeValue(ctx, vals);
            dyn_ds_free(keys);
            dyn_ds_free(klens);
            return JS_EXCEPTION;
        }
    }
    JS_FreeAtom(ctx, put_atom);
    JS_FreeValue(ctx, vals);
    dyn_ds_free(keys);
    dyn_ds_free(klens);
    return obj;
}

#endif
