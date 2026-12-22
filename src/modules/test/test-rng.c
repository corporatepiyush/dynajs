#include "test-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_TEST)

#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>

#if defined(__APPLE__)
#include <mach/mach.h>
#else
#include <stdio.h>
#include <unistd.h>
#endif

JSClassID dyn_test_rng_class_id;
JSClassID dyn_test_gen_class_id;

double dyn_test_now_ms(void)
{
#if defined(__APPLE__)
    return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec / 1e6;
#endif
}

uint64_t dyn_test_rss_bytes(void)
{
#if defined(__APPLE__)
    struct mach_task_basic_info info;
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, (task_info_t)&info, &count) == KERN_SUCCESS)
        return (uint64_t)info.resident_size;
    return 0;
#else
    FILE* f = fopen("/proc/self/statm", "r");
    unsigned long pages = 0, rss = 0;
    long ps;
    if (!f)
        return 0;
    if (fscanf(f, "%lu %lu", &pages, &rss) != 2)
        rss = 0;
    fclose(f);
    ps = sysconf(_SC_PAGESIZE);
    return ps > 0 ? (uint64_t)rss * (uint64_t)ps : 0;
#endif
}

static uint64_t splitmix64(uint64_t* x)
{
    uint64_t z = (*x += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

static inline uint64_t rotl64(uint64_t x, int k)
{
    return (x << k) | (x >> (64 - k));
}

void dyn_test_rng_seed(dyn_test_rng_t* r, uint64_t seed)
{
    uint64_t x = seed;
    r->seed = seed;
    r->s[0] = splitmix64(&x);
    r->s[1] = splitmix64(&x);
    r->s[2] = splitmix64(&x);
    r->s[3] = splitmix64(&x);
    if ((r->s[0] | r->s[1] | r->s[2] | r->s[3]) == 0)
        r->s[0] = 0x9e3779b97f4a7c15ULL;
}

uint64_t dyn_test_rng_next(dyn_test_rng_t* r)
{
    uint64_t res = rotl64(r->s[1] * 5ULL, 7) * 9ULL;
    uint64_t t = r->s[1] << 17;
    r->s[2] ^= r->s[0];
    r->s[3] ^= r->s[1];
    r->s[1] ^= r->s[2];
    r->s[0] ^= r->s[3];
    r->s[2] ^= t;
    r->s[3] = rotl64(r->s[3], 45);
    return res;
}

int64_t dyn_test_rng_range(dyn_test_rng_t* r, int64_t lo, int64_t hi)
{
    uint64_t span, lim, x;
    if (hi <= lo)
        return lo;
    span = (uint64_t)hi - (uint64_t)lo;
    if (span == UINT64_MAX)
        return (int64_t)dyn_test_rng_next(r);
    span += 1ULL;
    lim = UINT64_MAX - (UINT64_MAX % span);
    do {
        x = dyn_test_rng_next(r);
    } while (x >= lim);
    return (int64_t)((uint64_t)lo + (x % span));
}

double dyn_test_rng_f64(dyn_test_rng_t* r)
{
    return (double)(dyn_test_rng_next(r) >> 11) * (1.0 / 9007199254740992.0);
}

static uint64_t rng_hash_str(const char* s, size_t n)
{
    uint64_t h = 0xcbf29ce484222325ULL;
    size_t i;
    for (i = 0; i < n; i++) {
        h ^= (uint8_t)s[i];
        h *= 0x100000001b3ULL;
    }
    return h;
}

static uint64_t rng_default_seed(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return ((uint64_t)ts.tv_sec << 32) ^ (uint64_t)ts.tv_nsec ^ 0x517cc1b727220a95ULL;
}

static void test_rng_finalizer(JSRuntime* rt, JSValue val)
{
    dyn_test_rng_t* r = (dyn_test_rng_t*)JS_GetOpaque(val, dyn_test_rng_class_id);
    (void)rt;
    free(r);
}

static const JSClassDef test_rng_class = {
    "TestRng",
    .finalizer = test_rng_finalizer,
};

static JSValue test_rng_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    JSValue proto, obj;
    dyn_test_rng_t* r;
    uint64_t seed;
    if (JS_IsUndefined(new_target))
        return JS_ThrowTypeError(ctx, "TestRng: must be called with new");
    if (argc < 1 || JS_IsUndefined(argv[0]) || JS_IsNull(argv[0])) {
        seed = rng_default_seed();
    } else if (JS_IsString(argv[0])) {
        size_t n = 0;
        const char* s = JS_ToCStringLen(ctx, &n, argv[0]);
        if (!s)
            return JS_EXCEPTION;
        seed = rng_hash_str(s, n);
        JS_FreeCString(ctx, s);
    } else {
        int64_t sv = 0;
        if (JS_ToInt64(ctx, &sv, argv[0]) < 0)
            return JS_EXCEPTION;
        seed = (uint64_t)sv;
    }
    r = (dyn_test_rng_t*)malloc(sizeof(*r));
    if (!r)
        return JS_ThrowOutOfMemory(ctx);
    dyn_test_rng_seed(r, seed);
    proto = JS_GetPropertyStr(ctx, new_target, "prototype");
    if (JS_IsException(proto)) {
        free(r);
        return JS_EXCEPTION;
    }
    obj = JS_NewObjectProtoClass(ctx, proto, dyn_test_rng_class_id);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj)) {
        free(r);
        return JS_EXCEPTION;
    }
    JS_SetOpaque(obj, r);
    return obj;
}

static dyn_test_rng_t* rng_of(JSContext* ctx, JSValueConst v)
{
    return (dyn_test_rng_t*)JS_GetOpaque2(ctx, v, dyn_test_rng_class_id);
}

static JSValue test_rng_seed_get(JSContext* ctx, JSValueConst this_val)
{
    dyn_test_rng_t* r = rng_of(ctx, this_val);
    if (!r)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, (int64_t)(r->seed & 0x1fffffffffffffULL));
}

static JSValue test_rng_u32(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_rng_t* r = rng_of(ctx, this_val);
    (void)argc;
    (void)argv;
    if (!r)
        return JS_EXCEPTION;
    return JS_NewUint32(ctx, (uint32_t)(dyn_test_rng_next(r) >> 32));
}

static JSValue test_rng_int(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_rng_t* r = rng_of(ctx, this_val);
    int64_t lo = 0, hi = 100;
    if (!r)
        return JS_EXCEPTION;
    if (argc >= 1 && !JS_IsUndefined(argv[0]) && JS_ToInt64(ctx, &lo, argv[0]) < 0)
        return JS_EXCEPTION;
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && JS_ToInt64(ctx, &hi, argv[1]) < 0)
        return JS_EXCEPTION;
    if (lo > hi)
        return JS_ThrowRangeError(ctx, "TestRng.int: min > max");
    return JS_NewInt64(ctx, dyn_test_rng_range(r, lo, hi));
}

static JSValue test_rng_float(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_rng_t* r = rng_of(ctx, this_val);
    double lo = 0.0, hi = 1.0;
    if (!r)
        return JS_EXCEPTION;
    if (argc >= 1 && !JS_IsUndefined(argv[0]) && JS_ToFloat64(ctx, &lo, argv[0]) < 0)
        return JS_EXCEPTION;
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && JS_ToFloat64(ctx, &hi, argv[1]) < 0)
        return JS_EXCEPTION;
    if (!isfinite(lo) || !isfinite(hi) || lo > hi)
        return JS_ThrowRangeError(ctx, "TestRng.float: invalid finite bounds");
    return JS_NewFloat64(ctx, lo + dyn_test_rng_f64(r) * (hi - lo));
}

static JSValue test_rng_bool(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_rng_t* r = rng_of(ctx, this_val);
    double p = 0.5;
    if (!r)
        return JS_EXCEPTION;
    if (argc >= 1 && !JS_IsUndefined(argv[0]) && JS_ToFloat64(ctx, &p, argv[0]) < 0)
        return JS_EXCEPTION;
    if (isnan(p) || p < 0.0 || p > 1.0)
        return JS_ThrowRangeError(ctx, "TestRng.bool: probability must be in [0, 1]");
    return JS_NewBool(ctx, dyn_test_rng_f64(r) < p);
}

static JSValue test_rng_bytes(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_rng_t* r = rng_of(ctx, this_val);
    int64_t lo = 0, hi = 32, len, i;
    uint8_t* buf;
    JSValue u8;
    if (!r)
        return JS_EXCEPTION;
    if (argc >= 1 && !JS_IsUndefined(argv[0]) && JS_ToInt64(ctx, &lo, argv[0]) < 0)
        return JS_EXCEPTION;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (JS_ToInt64(ctx, &hi, argv[1]) < 0)
            return JS_EXCEPTION;
    } else if (argc >= 1) {
        hi = lo;
    }
    if (lo < 0 || hi < lo || hi > (16 << 20))
        return JS_ThrowRangeError(ctx, "TestRng.bytes: invalid length bounds");
    len = dyn_test_rng_range(r, lo, hi);
    buf = (uint8_t*)malloc(len > 0 ? (size_t)len : 1u);
    if (!buf)
        return JS_ThrowOutOfMemory(ctx);
    for (i = 0; i + 8 <= len; i += 8) {
        uint64_t v = dyn_test_rng_next(r);
        memcpy(buf + i, &v, 8);
    }
    if (i < len) {
        uint64_t v = dyn_test_rng_next(r);
        memcpy(buf + i, &v, (size_t)(len - i));
    }
    u8 = dyn_nat_u8_copy(ctx, buf, (size_t)len);
    free(buf);
    return u8;
}

static JSValue test_rng_ascii(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_rng_t* r = rng_of(ctx, this_val);
    int64_t lo = 0, hi = 24, len, i;
    char* buf;
    JSValue out;
    if (!r)
        return JS_EXCEPTION;
    if (argc >= 1 && !JS_IsUndefined(argv[0]) && JS_ToInt64(ctx, &lo, argv[0]) < 0)
        return JS_EXCEPTION;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (JS_ToInt64(ctx, &hi, argv[1]) < 0)
            return JS_EXCEPTION;
    } else if (argc >= 1) {
        hi = lo;
    }
    if (lo < 0 || hi < lo || hi > (1 << 20))
        return JS_ThrowRangeError(ctx, "TestRng.ascii: invalid length bounds");
    len = dyn_test_rng_range(r, lo, hi);
    buf = (char*)malloc(len > 0 ? (size_t)len : 1u);
    if (!buf)
        return JS_ThrowOutOfMemory(ctx);
    for (i = 0; i < len; i++)
        buf[i] = (char)(32 + (dyn_test_rng_next(r) % 95ULL));
    out = JS_NewStringLen(ctx, buf, (size_t)len);
    free(buf);
    return out;
}

static JSValue test_rng_utf8(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_rng_t* r = rng_of(ctx, this_val);
    int64_t lo = 0, hi = 24, ncp, i;
    uint8_t* buf;
    size_t pos = 0;
    JSValue out;
    if (!r)
        return JS_EXCEPTION;
    if (argc >= 1 && !JS_IsUndefined(argv[0]) && JS_ToInt64(ctx, &lo, argv[0]) < 0)
        return JS_EXCEPTION;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (JS_ToInt64(ctx, &hi, argv[1]) < 0)
            return JS_EXCEPTION;
    } else if (argc >= 1) {
        hi = lo;
    }
    if (lo < 0 || hi < lo || hi > (256 << 10))
        return JS_ThrowRangeError(ctx, "TestRng.utf8: invalid length bounds");
    ncp = dyn_test_rng_range(r, lo, hi);
    if (ncp < 0 || ncp > (256 << 10))
        return JS_ThrowRangeError(ctx, "TestRng.utf8: invalid length");
    {
        size_t alloc_sz = ncp > 0 ? ((size_t)ncp << 2) : 1u;
        buf = (uint8_t*)malloc(alloc_sz);
    }
    if (!buf)
        return JS_ThrowOutOfMemory(ctx);
    for (i = 0; i < ncp; i++) {
        uint64_t bucket = dyn_test_rng_next(r) & 7ULL;
        uint32_t cp;
        if (bucket < 5ULL) {
            cp = 32u + (uint32_t)(dyn_test_rng_next(r) % 95ULL);
        } else if (bucket == 5ULL) {
            cp = 0x00A0u + (uint32_t)(dyn_test_rng_next(r) % 0x0300u);
        } else if (bucket == 6ULL) {
            cp = 0x2000u + (uint32_t)(dyn_test_rng_next(r) % 0x2000u);
        } else {
            cp = 0x1F300u + (uint32_t)(dyn_test_rng_next(r) % 0x0400u);
        }
        if (cp < 0x80u) {
            buf[pos++] = (uint8_t)cp;
        } else if (cp < 0x800u) {
            buf[pos++] = (uint8_t)(0xC0u | (cp >> 6));
            buf[pos++] = (uint8_t)(0x80u | (cp & 0x3Fu));
        } else if (cp < 0x10000u) {
            buf[pos++] = (uint8_t)(0xE0u | (cp >> 12));
            buf[pos++] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
            buf[pos++] = (uint8_t)(0x80u | (cp & 0x3Fu));
        } else {
            buf[pos++] = (uint8_t)(0xF0u | (cp >> 18));
            buf[pos++] = (uint8_t)(0x80u | ((cp >> 12) & 0x3Fu));
            buf[pos++] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
            buf[pos++] = (uint8_t)(0x80u | (cp & 0x3Fu));
        }
    }
    out = JS_NewStringLen(ctx, (const char*)buf, pos);
    free(buf);
    return out;
}

static JSValue test_rng_pick(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_rng_t* r = rng_of(ctx, this_val);
    int64_t len = 0;
    if (!r)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsArray(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "TestRng.pick: expected a non-empty array");
    if (dyn_test_array_len(ctx, argv[0], &len) < 0)
        return JS_EXCEPTION;
    if (len <= 0)
        return JS_ThrowRangeError(ctx, "TestRng.pick: array is empty");
    return JS_GetPropertyUint32(ctx, argv[0], (uint32_t)dyn_test_rng_range(r, 0, len - 1));
}

static JSValue test_rng_shuffle(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_rng_t* r = rng_of(ctx, this_val);
    int64_t len = 0, i;
    JSValue* tmp = NULL;
    JSValue out;
    if (!r)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsArray(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "TestRng.shuffle: expected an array");
    if (dyn_test_array_len(ctx, argv[0], &len) < 0)
        return JS_EXCEPTION;
    if (len < 0 || len > (1 << 20))
        return JS_ThrowRangeError(ctx, "TestRng.shuffle: array too large");
    out = JS_NewArray(ctx);
    if (JS_IsException(out))
        return JS_EXCEPTION;
    if (len == 0)
        return out;
    tmp = (JSValue*)malloc((size_t)len * sizeof(JSValue));
    if (!tmp) {
        JS_FreeValue(ctx, out);
        return JS_ThrowOutOfMemory(ctx);
    }
    {
        JSValue* fe = NULL;
        uint32_t fc = 0;
        if (JS_GetFastArray(ctx, argv[0], &fe, &fc) && (int64_t)fc == len) {
            for (i = 0; i < len; i++)
                tmp[i] = JS_DupValue(ctx, fe[i]);
        } else {
            for (i = 0; i < len; i++) {
                tmp[i] = JS_GetPropertyUint32(ctx, argv[0], (uint32_t)i);
                if (JS_IsException(tmp[i])) {
                    int64_t k;
                    for (k = 0; k < i; k++)
                        JS_FreeValue(ctx, tmp[k]);
                    free(tmp);
                    JS_FreeValue(ctx, out);
                    return JS_EXCEPTION;
                }
            }
        }
    }
    for (i = len - 1; i > 0; i--) {
        int64_t j = dyn_test_rng_range(r, 0, i);
        JSValue sw = tmp[i];
        tmp[i] = tmp[j];
        tmp[j] = sw;
    }
    for (i = 0; i < len; i++) {
        if (JS_SetPropertyUint32(ctx, out, (uint32_t)i, tmp[i]) < 0) {
            int64_t k;
            for (k = i + 1; k < len; k++)
                JS_FreeValue(ctx, tmp[k]);
            free(tmp);
            JS_FreeValue(ctx, out);
            return JS_EXCEPTION;
        }
    }
    free(tmp);
    return out;
}

static JSValue test_rng_fork(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_rng_t* r = rng_of(ctx, this_val);
    dyn_test_rng_t* child;
    JSValue obj;
    (void)argc;
    (void)argv;
    if (!r)
        return JS_EXCEPTION;
    child = (dyn_test_rng_t*)malloc(sizeof(*child));
    if (!child)
        return JS_ThrowOutOfMemory(ctx);
    dyn_test_rng_seed(child, dyn_test_rng_next(r));
    obj = JS_NewObjectClass(ctx, (int)dyn_test_rng_class_id);
    if (JS_IsException(obj)) {
        free(child);
        return JS_EXCEPTION;
    }
    JS_SetOpaque(obj, child);
    return obj;
}

static const JSCFunctionListEntry test_rng_proto[] = {
    JS_CGETSET_DEF("seed", test_rng_seed_get, NULL),
    JS_CFUNC_DEF("u32", 0, test_rng_u32),
    JS_CFUNC_DEF("int", 2, test_rng_int),
    JS_CFUNC_DEF("float", 2, test_rng_float),
    JS_CFUNC_DEF("bool", 1, test_rng_bool),
    JS_CFUNC_DEF("bytes", 2, test_rng_bytes),
    JS_CFUNC_DEF("ascii", 2, test_rng_ascii),
    JS_CFUNC_DEF("utf8", 2, test_rng_utf8),
    JS_CFUNC_DEF("pick", 1, test_rng_pick),
    JS_CFUNC_DEF("shuffle", 1, test_rng_shuffle),
    JS_CFUNC_DEF("fork", 0, test_rng_fork),
};

typedef enum {
    GEN_INT = 0,
    GEN_FLOAT,
    GEN_BOOL,
    GEN_ASCII,
    GEN_UTF8,
    GEN_BYTES,
    GEN_ONEOF,
    GEN_ARRAY,
    GEN_RECORD,
    GEN_TUPLE,
    GEN_MAP,
    GEN_FILTER,
    GEN_FREQ,
    GEN_OPTION,
    GEN_DICT,
    GEN_JSON,
    GEN_EDGE_INT,
    GEN_EDGE_FLOAT,
    GEN_EDGE_STRING,
} dyn_gen_kind_t;

typedef struct {
    dyn_gen_kind_t kind;
    int64_t imin, imax;
    double fmin, fmax;
    JSValue sub;
    JSValue extra;
} dyn_test_gen_t;

static void test_gen_finalizer(JSRuntime* rt, JSValue val)
{
    dyn_test_gen_t* g = (dyn_test_gen_t*)JS_GetOpaque(val, dyn_test_gen_class_id);
    if (!g)
        return;
    JS_FreeValueRT(rt, g->sub);
    JS_FreeValueRT(rt, g->extra);
    free(g);
}

static void test_gen_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    dyn_test_gen_t* g = (dyn_test_gen_t*)JS_GetOpaque(val, dyn_test_gen_class_id);
    if (!g)
        return;
    JS_MarkValue(rt, g->sub, mark_func);
    JS_MarkValue(rt, g->extra, mark_func);
}

static const JSClassDef test_gen_class = {
    "TestGenerator",
    .finalizer = test_gen_finalizer,
    .gc_mark = test_gen_gc_mark,
};

static JSValue gen_json_rec(JSContext* ctx, dyn_test_rng_t* r, JSValueConst rng_val, int depth)
{
    uint64_t tag = dyn_test_rng_next(r) % (depth > 0 ? 7ULL : 4ULL);
    if (tag == 0)
        return JS_NULL;
    if (tag == 1)
        return JS_NewBool(ctx, (dyn_test_rng_next(r) & 1ULL) != 0);
    if (tag == 2)
        return JS_NewInt64(ctx, dyn_test_rng_range(r, -10000, 10000));
    if (tag == 3) {
        JSValue a[2] = { JS_NewInt32(ctx, 0), JS_NewInt32(ctx, 16) };
        JSValue s = test_rng_ascii(ctx, rng_val, 2, a);
        JS_FreeValue(ctx, a[0]);
        JS_FreeValue(ctx, a[1]);
        return s;
    }
    if (tag == 4)
        return JS_NewFloat64(ctx, (double)dyn_test_rng_range(r, -1000, 1000) + dyn_test_rng_f64(r));
    if (tag == 5) {
        int64_t len = dyn_test_rng_range(r, 0, 4), i;
        JSValue arr = JS_NewArray(ctx);
        if (JS_IsException(arr))
            return JS_EXCEPTION;
        for (i = 0; i < len; i++) {
            JSValue v = gen_json_rec(ctx, r, rng_val, depth - 1);
            if (JS_IsException(v) || JS_SetPropertyUint32(ctx, arr, (uint32_t)i, v) < 0) {
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
        }
        return arr;
    }
    {
        int64_t len = dyn_test_rng_range(r, 0, 4), i;
        JSValue obj = JS_NewObject(ctx);
        if (JS_IsException(obj))
            return JS_EXCEPTION;
        for (i = 0; i < len; i++) {
            char key[16];
            JSValue v = gen_json_rec(ctx, r, rng_val, depth - 1);
            snprintf(key, sizeof(key), "k%lld", (long long)dyn_test_rng_range(r, 0, 12));
            if (JS_IsException(v) || JS_SetPropertyStr(ctx, obj, key, v) < 0) {
                JS_FreeValue(ctx, obj);
                return JS_EXCEPTION;
            }
        }
        return obj;
    }
}

static JSValue gen_generate_one(JSContext* ctx, dyn_test_gen_t* g, dyn_test_rng_t* r, JSValueConst rng_val)
{
    switch (g->kind) {
    case GEN_INT:
        return JS_NewInt64(ctx, dyn_test_rng_range(r, g->imin, g->imax));
    case GEN_FLOAT:
        return JS_NewFloat64(ctx, g->fmin + dyn_test_rng_f64(r) * (g->fmax - g->fmin));
    case GEN_BOOL:
        return JS_NewBool(ctx, dyn_test_rng_f64(r) < g->fmin);
    case GEN_ASCII: {
        JSValue a[2] = { JS_NewInt64(ctx, g->imin), JS_NewInt64(ctx, g->imax) };
        JSValue out = test_rng_ascii(ctx, rng_val, 2, a);
        JS_FreeValue(ctx, a[0]);
        JS_FreeValue(ctx, a[1]);
        return out;
    }
    case GEN_UTF8: {
        JSValue a[2] = { JS_NewInt64(ctx, g->imin), JS_NewInt64(ctx, g->imax) };
        JSValue out = test_rng_utf8(ctx, rng_val, 2, a);
        JS_FreeValue(ctx, a[0]);
        JS_FreeValue(ctx, a[1]);
        return out;
    }
    case GEN_BYTES: {
        JSValue a[2] = { JS_NewInt64(ctx, g->imin), JS_NewInt64(ctx, g->imax) };
        JSValue out = test_rng_bytes(ctx, rng_val, 2, a);
        JS_FreeValue(ctx, a[0]);
        JS_FreeValue(ctx, a[1]);
        return out;
    }
    case GEN_ONEOF:
        return test_rng_pick(ctx, rng_val, 1, &g->sub);
    case GEN_ARRAY: {
        int64_t len = dyn_test_rng_range(r, g->imin, g->imax), i;
        JSValue arr = JS_NewArray(ctx);
        JSValue gfn;
        if (JS_IsException(arr))
            return JS_EXCEPTION;
        gfn = JS_GetPropertyStr(ctx, g->sub, "generate");
        if (JS_IsException(gfn)) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        for (i = 0; i < len; i++) {
            JSValue el = JS_Call(ctx, gfn, g->sub, 1, &rng_val);
            if (JS_IsException(el) || JS_SetPropertyUint32(ctx, arr, (uint32_t)i, el) < 0) {
                JS_FreeValue(ctx, gfn);
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
        }
        JS_FreeValue(ctx, gfn);
        return arr;
    }
    case GEN_RECORD: {
        JSPropertyEnum* props = NULL;
        uint32_t n = 0, i;
        JSValue out = JS_NewObject(ctx);
        if (JS_IsException(out))
            return JS_EXCEPTION;
        if (JS_GetOwnPropertyNames(ctx, &props, &n, g->sub, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
            JS_FreeValue(ctx, out);
            return JS_EXCEPTION;
        }
        for (i = 0; i < n; i++) {
            JSValue fgen = JS_GetProperty(ctx, g->sub, props[i].atom);
            JSValue gfn, fv;
            if (JS_IsException(fgen)) {
                goto rec_fail;
            }
            gfn = JS_GetPropertyStr(ctx, fgen, "generate");
            if (JS_IsException(gfn)) {
                JS_FreeValue(ctx, fgen);
                goto rec_fail;
            }
            fv = JS_Call(ctx, gfn, fgen, 1, &rng_val);
            JS_FreeValue(ctx, gfn);
            JS_FreeValue(ctx, fgen);
            if (JS_IsException(fv) || JS_SetProperty(ctx, out, props[i].atom, fv) < 0)
                goto rec_fail;
        }
        for (i = 0; i < n; i++)
            JS_FreeAtom(ctx, props[i].atom);
        js_free(ctx, props);
        return out;
    rec_fail:
        for (i = 0; i < n; i++)
            JS_FreeAtom(ctx, props[i].atom);
        js_free(ctx, props);
        JS_FreeValue(ctx, out);
        return JS_EXCEPTION;
    }
    case GEN_TUPLE: {
        int64_t n = 0, i;
        JSValue out;
        if (dyn_test_array_len(ctx, g->sub, &n) < 0)
            return JS_EXCEPTION;
        out = JS_NewArray(ctx);
        if (JS_IsException(out))
            return JS_EXCEPTION;
        for (i = 0; i < n; i++) {
            JSValue* fe = NULL;
            uint32_t fc = 0;
            JSValue eg = (JS_GetFastArray(ctx, g->sub, &fe, &fc) && (uint64_t)i < (uint64_t)fc)
                ? JS_DupValue(ctx, fe[i])
                : JS_GetPropertyUint32(ctx, g->sub, (uint32_t)i);
            JSValue gfn = JS_GetPropertyStr(ctx, eg, "generate");
            JSValue el = JS_Call(ctx, gfn, eg, 1, &rng_val);
            JS_FreeValue(ctx, gfn);
            JS_FreeValue(ctx, eg);
            if (JS_IsException(el) || JS_SetPropertyUint32(ctx, out, (uint32_t)i, el) < 0) {
                JS_FreeValue(ctx, out);
                return JS_EXCEPTION;
            }
        }
        return out;
    }
    case GEN_MAP: {
        JSValue gfn = JS_GetPropertyStr(ctx, g->sub, "generate");
        JSValue base = JS_Call(ctx, gfn, g->sub, 1, &rng_val);
        JSValue out;
        JS_FreeValue(ctx, gfn);
        if (JS_IsException(base))
            return JS_EXCEPTION;
        out = JS_Call(ctx, g->extra, JS_UNDEFINED, 1, (JSValueConst*)&base);
        JS_FreeValue(ctx, base);
        return out;
    }
    case GEN_FILTER: {
        JSValue gfn = JS_GetPropertyStr(ctx, g->sub, "generate");
        int attempt;
        for (attempt = 0; attempt < 256; attempt++) {
            JSValue cand = JS_Call(ctx, gfn, g->sub, 1, &rng_val);
            JSValue okv;
            int ok;
            if (JS_IsException(cand)) {
                JS_FreeValue(ctx, gfn);
                return JS_EXCEPTION;
            }
            okv = JS_Call(ctx, g->extra, JS_UNDEFINED, 1, (JSValueConst*)&cand);
            if (JS_IsException(okv)) {
                JS_FreeValue(ctx, cand);
                JS_FreeValue(ctx, gfn);
                return JS_EXCEPTION;
            }
            ok = JS_ToBool(ctx, okv) > 0;
            JS_FreeValue(ctx, okv);
            if (ok) {
                JS_FreeValue(ctx, gfn);
                return cand;
            }
            JS_FreeValue(ctx, cand);
        }
        JS_FreeValue(ctx, gfn);
        return JS_ThrowRangeError(ctx, "gen.filter: predicate rejected 256 consecutive candidates");
    }
    case GEN_FREQ: {
        int64_t n = 0, i;
        double total = 0.0, pick, acc = 0.0;
        if (dyn_test_array_len(ctx, g->sub, &n) < 0 || n <= 0)
            return JS_ThrowRangeError(ctx, "gen.frequency: empty table");
        for (i = 0; i < n; i++) {
            JSValue pair = JS_GetPropertyUint32(ctx, g->sub, (uint32_t)i);
            JSValue wv = JS_GetPropertyUint32(ctx, pair, 0);
            double w = 0.0;
            if (JS_ToFloat64(ctx, &w, wv) < 0) {
                JS_FreeValue(ctx, wv);
                JS_FreeValue(ctx, pair);
                return JS_EXCEPTION;
            }
            if (isfinite(w) && w > 0.0)
                total += w;
            JS_FreeValue(ctx, wv);
            JS_FreeValue(ctx, pair);
        }
        pick = dyn_test_rng_f64(r) * total;
        for (i = 0; i < n; i++) {
            JSValue pair = JS_GetPropertyUint32(ctx, g->sub, (uint32_t)i);
            JSValue wv = JS_GetPropertyUint32(ctx, pair, 0);
            double w = 0.0;
            if (JS_ToFloat64(ctx, &w, wv) < 0) {
                JS_FreeValue(ctx, wv);
                JS_FreeValue(ctx, pair);
                return JS_EXCEPTION;
            }
            JS_FreeValue(ctx, wv);
            if (isfinite(w) && w > 0.0)
                acc += w;
            if (acc >= pick || i == n - 1) {
                JSValue sub = JS_GetPropertyUint32(ctx, pair, 1);
                JSValue gfn = JS_GetPropertyStr(ctx, sub, "generate");
                JSValue out = JS_Call(ctx, gfn, sub, 1, &rng_val);
                JS_FreeValue(ctx, gfn);
                JS_FreeValue(ctx, sub);
                JS_FreeValue(ctx, pair);
                return out;
            }
            JS_FreeValue(ctx, pair);
        }
        return JS_UNDEFINED;
    }
    case GEN_OPTION:
        if (dyn_test_rng_f64(r) < g->fmin)
            return JS_NULL;
        {
            JSValue gfn = JS_GetPropertyStr(ctx, g->sub, "generate");
            JSValue out = JS_Call(ctx, gfn, g->sub, 1, &rng_val);
            JS_FreeValue(ctx, gfn);
            return out;
        }
    case GEN_DICT: {
        int64_t len = dyn_test_rng_range(r, g->imin, g->imax), i;
        JSValue obj = JS_NewObject(ctx);
        JSValue kfn = JS_GetPropertyStr(ctx, g->sub, "generate");
        JSValue vfn = JS_GetPropertyStr(ctx, g->extra, "generate");
        if (JS_IsException(obj) || JS_IsException(kfn) || JS_IsException(vfn)) {
            JS_FreeValue(ctx, obj);
            JS_FreeValue(ctx, kfn);
            JS_FreeValue(ctx, vfn);
            return JS_EXCEPTION;
        }
        for (i = 0; i < len; i++) {
            JSValue kv = JS_Call(ctx, kfn, g->sub, 1, &rng_val);
            JSValue vv = JS_Call(ctx, vfn, g->extra, 1, &rng_val);
            JSAtom ka;
            if (JS_IsException(kv) || JS_IsException(vv)) {
                JS_FreeValue(ctx, kv);
                JS_FreeValue(ctx, vv);
                JS_FreeValue(ctx, kfn);
                JS_FreeValue(ctx, vfn);
                JS_FreeValue(ctx, obj);
                return JS_EXCEPTION;
            }
            ka = JS_ValueToAtom(ctx, kv);
            JS_FreeValue(ctx, kv);
            if (ka == JS_ATOM_NULL) {
                JS_FreeValue(ctx, vv);
                JS_FreeValue(ctx, kfn);
                JS_FreeValue(ctx, vfn);
                JS_FreeValue(ctx, obj);
                return JS_EXCEPTION;
            }
            if (JS_SetProperty(ctx, obj, ka, vv) < 0) {
                JS_FreeAtom(ctx, ka);
                JS_FreeValue(ctx, kfn);
                JS_FreeValue(ctx, vfn);
                JS_FreeValue(ctx, obj);
                return JS_EXCEPTION;
            }
            JS_FreeAtom(ctx, ka);
        }
        JS_FreeValue(ctx, kfn);
        JS_FreeValue(ctx, vfn);
        return obj;
    }
    case GEN_JSON:
        return gen_json_rec(ctx, r, rng_val, (int)g->imax);
    case GEN_EDGE_INT: {
        static const int64_t edges[] = {
            0, 1, -1, 2, -2, 127, 128, -128, 255, 256, 32767, -32768, 65535, 65536,
            2147483647LL, -2147483648LL, 4294967295LL, 9007199254740991LL, -9007199254740991LL
        };
        if ((dyn_test_rng_next(r) & 3ULL) != 0ULL)
            return JS_NewInt64(ctx, edges[dyn_test_rng_next(r) % countof(edges)]);
        return JS_NewInt64(ctx, dyn_test_rng_range(r, -1000000, 1000000));
    }
    case GEN_EDGE_FLOAT: {
        static const double edges[] = {
            0.0, -0.0, 1.0, -1.0, 0.5, -0.5, 1e-9, -1e-9, 1e-308, 1e308, -1e308, 2.220446049250313e-16
        };
        uint64_t pick = dyn_test_rng_next(r);
        if ((pick & 3ULL) != 0ULL)
            return JS_NewFloat64(ctx, edges[pick % countof(edges)]);
        return JS_NewFloat64(ctx, (dyn_test_rng_f64(r) - 0.5) * 1e6);
    }
    case GEN_EDGE_STRING: {
        static const char* const edges[] = {
            "", " ", "\t", "\r\n", "\n", "0", "-1", "null", "true", "false",
            "\"quoted\"", "a,b,c", "\\/\\n", "héllo", "😀🚀", "__proto__", "constructor"
        };
        uint64_t pick = dyn_test_rng_next(r);
        if ((pick & 7ULL) == 0ULL)
            return JS_NewStringLen(ctx, "a\0b", 3);
        if ((pick & 3ULL) != 0ULL) {
            const char* es = edges[pick % countof(edges)];
            return JS_NewString(ctx, es);
        }
        {
            JSValue a[2] = { JS_NewInt32(ctx, 0), JS_NewInt32(ctx, 32) };
            JSValue s = test_rng_utf8(ctx, rng_val, 2, a);
            JS_FreeValue(ctx, a[0]);
            JS_FreeValue(ctx, a[1]);
            return s;
        }
    }
    }
    return JS_UNDEFINED;
}

static JSValue test_gen_generate(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_gen_t* g = (dyn_test_gen_t*)JS_GetOpaque2(ctx, this_val, dyn_test_gen_class_id);
    dyn_test_rng_t* r;
    if (!g)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "TestGenerator.generate: expected TestRng");
    r = rng_of(ctx, argv[0]);
    if (!r)
        return JS_EXCEPTION;
    return gen_generate_one(ctx, g, r, argv[0]);
}

static int push_cand(JSContext* ctx, JSValue arr, uint32_t* idx, JSValue v)
{
    if (JS_IsException(v))
        return -1;
    if (JS_SetPropertyUint32(ctx, arr, (*idx)++, v) < 0)
        return -1;
    return 0;
}

static JSValue test_gen_shrink(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_gen_t* g = (dyn_test_gen_t*)JS_GetOpaque2(ctx, this_val, dyn_test_gen_class_id);
    JSValue out;
    uint32_t idx = 0;
    if (!g)
        return JS_EXCEPTION;
    out = JS_NewArray(ctx);
    if (JS_IsException(out) || argc < 1)
        return out;
    switch (g->kind) {
    case GEN_INT: {
        int64_t v = 0, target = (g->imin <= 0 && g->imax >= 0) ? 0 : g->imin;
        if (JS_ToInt64(ctx, &v, argv[0]) == 0) {
            if (v != target) {
                uint64_t dist = (v > target) ? ((uint64_t)v - (uint64_t)target) : ((uint64_t)target - (uint64_t)v);
                if (push_cand(ctx, out, &idx, JS_NewInt64(ctx, target)) < 0)
                    goto fail;
                while (dist > 1ULL) {
                    uint64_t step = dist / 2ULL;
                    int64_t cand = (v > target)
                        ? (int64_t)((uint64_t)target + step)
                        : (int64_t)((uint64_t)target - step);
                    if (cand != v && cand != target && cand >= g->imin && cand <= g->imax) {
                        if (push_cand(ctx, out, &idx, JS_NewInt64(ctx, cand)) < 0)
                            goto fail;
                    }
                    dist = step;
                }
            }
        } else if (dyn_test_clear_exc(ctx) < 0) {
            goto fail;
        }
        break;
    }
    case GEN_FLOAT: {
        double v = 0.0, target = (g->fmin <= 0.0 && g->fmax >= 0.0) ? 0.0 : g->fmin;
        if (JS_ToFloat64(ctx, &v, argv[0]) == 0) {
            if (isfinite(v) && v != target) {
                double mid = target + (v - target) * 0.5;
                if (push_cand(ctx, out, &idx, JS_NewFloat64(ctx, target)) < 0)
                    goto fail;
                if (mid != v && mid != target) {
                    if (push_cand(ctx, out, &idx, JS_NewFloat64(ctx, mid)) < 0)
                        goto fail;
                }
            }
        } else if (dyn_test_clear_exc(ctx) < 0) {
            goto fail;
        }
        break;
    }
    case GEN_BOOL: {
        int b = JS_ToBool(ctx, argv[0]);
        if (b > 0) {
            if (push_cand(ctx, out, &idx, JS_NewBool(ctx, 0)) < 0)
                goto fail;
        }
        break;
    }
    case GEN_ASCII:
    case GEN_UTF8: {
        size_t len = 0;
        const char* s = JS_ToCStringLen(ctx, &len, argv[0]);
        if (!s) {
            if (dyn_test_clear_exc(ctx) < 0)
                goto fail;
            break;
        }
        {
            if ((int64_t)len > g->imin) {
                if (g->imin == 0 && push_cand(ctx, out, &idx, JS_NewStringLen(ctx, "", 0)) < 0) {
                    JS_FreeCString(ctx, s);
                    goto fail;
                }
                if (len >= 2 && (int64_t)(len / 2) >= g->imin) {
                    size_t half = len / 2;
                    while (half > 0 && ((uint8_t)s[half] & 0xC0u) == 0x80u)
                        half--;
                    if (half > 0 && half < len && push_cand(ctx, out, &idx, JS_NewStringLen(ctx, s, half)) < 0) {
                        JS_FreeCString(ctx, s);
                        goto fail;
                    }
                    if (half < len && push_cand(ctx, out, &idx, JS_NewStringLen(ctx, s + half, len - half)) < 0) {
                        JS_FreeCString(ctx, s);
                        goto fail;
                    }
                }
                if (len > 1 && (int64_t)(len - 1) >= g->imin) {
                    size_t cut = len - 1;
                    while (cut > 0 && ((uint8_t)s[cut] & 0xC0u) == 0x80u)
                        cut--;
                    if (cut < len && push_cand(ctx, out, &idx, JS_NewStringLen(ctx, s, cut)) < 0) {
                        JS_FreeCString(ctx, s);
                        goto fail;
                    }
                }
            }
            JS_FreeCString(ctx, s);
        }
        break;
    }
    case GEN_BYTES: {
        size_t off = 0, len = 0, bpe = 0, asz = 0;
        JSValue ab = JS_GetArrayBufferView(ctx, argv[0], &off, &len, &bpe);
        if (!JS_IsException(ab)) {
            uint8_t* base = JS_GetArrayBuffer(ctx, &asz, ab);
            if (base && bpe == 1 && off <= asz && len <= asz - off && (int64_t)len > g->imin) {
                uint8_t* p = base + off;
                size_t lens[3] = { (size_t)g->imin, len / 2, len > 0 ? len - 1 : 0 };
                int k;
                for (k = 0; k < 3; k++) {
                    size_t nl = lens[k];
                    JSValue nu8;
                    if (nl >= len || (int64_t)nl < g->imin)
                        continue;
                    nu8 = dyn_nat_u8_copy(ctx, p, nl);
                    if (push_cand(ctx, out, &idx, nu8) < 0) {
                        JS_FreeValue(ctx, ab);
                        goto fail;
                    }
                }
            }
            JS_FreeValue(ctx, ab);
        } else if (dyn_test_clear_exc(ctx) < 0) {
            goto fail;
        }
        break;
    }
    case GEN_ARRAY: {
        int64_t len = 0, i;
        if (JS_IsArray(ctx, argv[0])) {
            if (dyn_test_array_len(ctx, argv[0], &len) < 0) {
                if (dyn_test_clear_exc(ctx) < 0)
                    goto fail;
                break;
            }
            if (len > g->imin) {
            int64_t cuts[3] = { g->imin, len / 2, len - 1 };
            int k;
            for (k = 0; k < 3; k++) {
                int64_t nl = cuts[k];
                JSValue sub;
                if (nl >= len || nl < g->imin)
                    continue;
                sub = JS_NewArray(ctx);
                if (JS_IsException(sub))
                    goto fail;
                for (i = 0; i < nl; i++) {
                    JSValue el = JS_GetPropertyUint32(ctx, argv[0], (uint32_t)i);
                    if (JS_IsException(el) || JS_SetPropertyUint32(ctx, sub, (uint32_t)i, el) < 0) {
                        JS_FreeValue(ctx, sub);
                        goto fail;
                    }
                }
                if (push_cand(ctx, out, &idx, sub) < 0)
                    goto fail;
            }
            if (len > 1 && len - 1 >= g->imin) {
                JSValue tail = JS_NewArray(ctx);
                if (JS_IsException(tail))
                    goto fail;
                for (i = 1; i < len; i++) {
                    JSValue el = JS_GetPropertyUint32(ctx, argv[0], (uint32_t)i);
                    if (JS_IsException(el) || JS_SetPropertyUint32(ctx, tail, (uint32_t)(i - 1), el) < 0) {
                        JS_FreeValue(ctx, tail);
                        goto fail;
                    }
                }
                if (push_cand(ctx, out, &idx, tail) < 0)
                    goto fail;
            }
        }
        }
        break;
    }
    case GEN_ONEOF:
    case GEN_RECORD:
    case GEN_TUPLE:
    case GEN_MAP:
    case GEN_FILTER:
    case GEN_FREQ:
    case GEN_OPTION:
    case GEN_DICT:
    case GEN_JSON:
    case GEN_EDGE_INT:
    case GEN_EDGE_FLOAT:
    case GEN_EDGE_STRING:
        break;
    }
    return out;
fail:
    JS_FreeValue(ctx, out);
    return JS_EXCEPTION;
}

static const JSCFunctionListEntry test_gen_proto[] = {
    JS_CFUNC_DEF("generate", 1, test_gen_generate),
    JS_CFUNC_DEF("shrink", 1, test_gen_shrink),
};

static JSValue make_gen2(JSContext* ctx, dyn_gen_kind_t kind, int64_t imin, int64_t imax,
    double fmin, double fmax, JSValueConst sub, JSValueConst extra)
{
    dyn_test_gen_t* g = (dyn_test_gen_t*)calloc(1, sizeof(*g));
    JSValue obj;
    if (!g)
        return JS_ThrowOutOfMemory(ctx);
    g->kind = kind;
    g->imin = imin;
    g->imax = imax;
    g->fmin = fmin;
    g->fmax = fmax;
    g->sub = JS_DupValue(ctx, sub);
    g->extra = JS_DupValue(ctx, extra);
    obj = JS_NewObjectClass(ctx, (int)dyn_test_gen_class_id);
    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, g->sub);
        JS_FreeValue(ctx, g->extra);
        free(g);
        return JS_EXCEPTION;
    }
    JS_SetOpaque(obj, g);
    return obj;
}

static JSValue make_gen(JSContext* ctx, dyn_gen_kind_t kind, int64_t imin, int64_t imax,
    double fmin, double fmax, JSValueConst sub)
{
    return make_gen2(ctx, kind, imin, imax, fmin, fmax, sub, JS_UNDEFINED);
}

static int read_len_opts(JSContext* ctx, JSValueConst opt, int64_t* lo, int64_t* hi, int64_t max_lim)
{
    static const char* const len_keys[] = { "min", "max" };
    if (!JS_IsObject(opt))
        return 0;
    if (dyn_opts_strict(ctx, opt, len_keys, countof(len_keys)) < 0)
        return -1;
    JSValue v = JS_GetPropertyStr(ctx, opt, "min");
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v)) {
        int rc = JS_ToInt64(ctx, lo, v);
        JS_FreeValue(ctx, v);
        if (rc < 0)
            return -1;
    }
    v = JS_GetPropertyStr(ctx, opt, "max");
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v)) {
        int rc = JS_ToInt64(ctx, hi, v);
        JS_FreeValue(ctx, v);
        if (rc < 0)
            return -1;
    }
    if (*lo < 0 || *hi < *lo || *hi > max_lim) {
        JS_ThrowRangeError(ctx, "gen: invalid length bounds");
        return -1;
    }
    return 0;
}

static JSValue gen_int_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int64_t lo = -1000, hi = 1000;
    (void)this_val;
    if (argc >= 1 && !JS_IsUndefined(argv[0]) && JS_ToInt64(ctx, &lo, argv[0]) < 0)
        return JS_EXCEPTION;
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && JS_ToInt64(ctx, &hi, argv[1]) < 0)
        return JS_EXCEPTION;
    if (lo > hi)
        return JS_ThrowRangeError(ctx, "gen.int: min > max");
    return make_gen(ctx, GEN_INT, lo, hi, 0.0, 0.0, JS_UNDEFINED);
}

static JSValue gen_float_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    double lo = -1000.0, hi = 1000.0;
    (void)this_val;
    if (argc >= 1 && !JS_IsUndefined(argv[0]) && JS_ToFloat64(ctx, &lo, argv[0]) < 0)
        return JS_EXCEPTION;
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && JS_ToFloat64(ctx, &hi, argv[1]) < 0)
        return JS_EXCEPTION;
    if (!isfinite(lo) || !isfinite(hi) || lo > hi)
        return JS_ThrowRangeError(ctx, "gen.float: invalid finite bounds");
    return make_gen(ctx, GEN_FLOAT, 0, 0, lo, hi, JS_UNDEFINED);
}

static JSValue gen_bool_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    double p = 0.5;
    (void)this_val;
    if (argc >= 1 && !JS_IsUndefined(argv[0]) && JS_ToFloat64(ctx, &p, argv[0]) < 0)
        return JS_EXCEPTION;
    if (isnan(p) || p < 0.0 || p > 1.0)
        return JS_ThrowRangeError(ctx, "gen.bool: probability must be in [0, 1]");
    return make_gen(ctx, GEN_BOOL, 0, 0, p, 0.0, JS_UNDEFINED);
}

static JSValue gen_ascii_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int64_t lo = 0, hi = 24;
    (void)this_val;
    if (argc >= 1 && read_len_opts(ctx, argv[0], &lo, &hi, 1 << 16) < 0)
        return JS_EXCEPTION;
    return make_gen(ctx, GEN_ASCII, lo, hi, 0.0, 0.0, JS_UNDEFINED);
}

static JSValue gen_utf8_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int64_t lo = 0, hi = 24;
    (void)this_val;
    if (argc >= 1 && read_len_opts(ctx, argv[0], &lo, &hi, 1 << 16) < 0)
        return JS_EXCEPTION;
    return make_gen(ctx, GEN_UTF8, lo, hi, 0.0, 0.0, JS_UNDEFINED);
}

static JSValue gen_bytes_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int64_t lo = 0, hi = 64;
    (void)this_val;
    if (argc >= 1 && read_len_opts(ctx, argv[0], &lo, &hi, 1 << 20) < 0)
        return JS_EXCEPTION;
    return make_gen(ctx, GEN_BYTES, lo, hi, 0.0, 0.0, JS_UNDEFINED);
}

static JSValue gen_oneof_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int64_t len = 0;
    (void)this_val;
    if (argc < 1 || !JS_IsArray(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "gen.oneOf: expected non-empty array");
    if (dyn_test_array_len(ctx, argv[0], &len) < 0)
        return JS_EXCEPTION;
    if (len <= 0)
        return JS_ThrowRangeError(ctx, "gen.oneOf: array is empty");
    return make_gen(ctx, GEN_ONEOF, 0, len, 0.0, 0.0, argv[0]);
}

static JSValue gen_array_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int64_t lo = 0, hi = 16;
    (void)this_val;
    if (argc < 1 || !JS_IsObject(argv[0]))
        return JS_ThrowTypeError(ctx, "gen.array: expected element generator");
    if (argc >= 2 && read_len_opts(ctx, argv[1], &lo, &hi, 4096) < 0)
        return JS_EXCEPTION;
    return make_gen(ctx, GEN_ARRAY, lo, hi, 0.0, 0.0, argv[0]);
}

static JSValue gen_record_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 1 || !JS_IsObject(argv[0]) || JS_IsArray(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "gen.record: expected shape object");
    return make_gen(ctx, GEN_RECORD, 0, 0, 0.0, 0.0, argv[0]);
}

static JSValue gen_tuple_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue arr;
    int i;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "gen.tuple: expected 1 or more generators");
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return JS_EXCEPTION;
    for (i = 0; i < argc; i++)
        JS_SetPropertyUint32(ctx, arr, (uint32_t)i, JS_DupValue(ctx, argv[i]));
    {
        JSValue out = make_gen(ctx, GEN_TUPLE, 0, argc, 0.0, 0.0, arr);
        JS_FreeValue(ctx, arr);
        return out;
    }
}

static JSValue gen_map_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 2 || !JS_IsObject(argv[0]) || !JS_IsFunction(ctx, argv[1]))
        return JS_ThrowTypeError(ctx, "gen.map: expected (generator, mapFn)");
    return make_gen2(ctx, GEN_MAP, 0, 0, 0.0, 0.0, argv[0], argv[1]);
}

static JSValue gen_filter_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 2 || !JS_IsObject(argv[0]) || !JS_IsFunction(ctx, argv[1]))
        return JS_ThrowTypeError(ctx, "gen.filter: expected (generator, predicate)");
    return make_gen2(ctx, GEN_FILTER, 0, 0, 0.0, 0.0, argv[0], argv[1]);
}

static JSValue gen_freq_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 1 || !JS_IsArray(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "gen.frequency: expected array of [weight, generator] pairs");
    return make_gen(ctx, GEN_FREQ, 0, 0, 0.0, 0.0, argv[0]);
}

static JSValue gen_option_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    double null_p = 0.25;
    (void)this_val;
    if (argc < 1 || !JS_IsObject(argv[0]))
        return JS_ThrowTypeError(ctx, "gen.option: expected generator");
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && JS_ToFloat64(ctx, &null_p, argv[1]) < 0)
        return JS_EXCEPTION;
    if (isnan(null_p) || null_p < 0.0 || null_p > 1.0)
        return JS_ThrowRangeError(ctx, "gen.option: null probability must be in [0, 1]");
    return make_gen(ctx, GEN_OPTION, 0, 0, null_p, 0.0, argv[0]);
}

static JSValue gen_dict_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int64_t lo = 0, hi = 8;
    (void)this_val;
    if (argc < 2 || !JS_IsObject(argv[0]) || !JS_IsObject(argv[1]))
        return JS_ThrowTypeError(ctx, "gen.dict: expected (keyGen, valGen, opts?)");
    if (argc >= 3 && read_len_opts(ctx, argv[2], &lo, &hi, 256) < 0)
        return JS_EXCEPTION;
    return make_gen2(ctx, GEN_DICT, lo, hi, 0.0, 0.0, argv[0], argv[1]);
}

static JSValue gen_json_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int64_t depth = 3;
    (void)this_val;
    if (argc >= 1 && JS_IsObject(argv[0])) {
        static const char* const json_keys[] = { "maxDepth" };
        JSValue dv;
        if (dyn_opts_strict(ctx, argv[0], json_keys, countof(json_keys)) < 0)
            return JS_EXCEPTION;
        dv = JS_GetPropertyStr(ctx, argv[0], "maxDepth");
        if (!JS_IsUndefined(dv) && JS_ToInt64(ctx, &depth, dv) < 0) {
            JS_FreeValue(ctx, dv);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, dv);
    }
    if (depth < 0)
        depth = 0;
    if (depth > 6)
        depth = 6;
    return make_gen(ctx, GEN_JSON, 0, depth, 0.0, 0.0, JS_UNDEFINED);
}

static JSValue gen_edge_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    return make_gen(ctx,
        magic == 0 ? GEN_EDGE_INT : (magic == 1 ? GEN_EDGE_FLOAT : GEN_EDGE_STRING),
        0, 0, 0.0, 0.0, JS_UNDEFINED);
}

static const JSCFunctionListEntry test_gen_ns_funcs[] = {
    JS_CFUNC_DEF("int", 2, gen_int_fn),
    JS_CFUNC_DEF("float", 2, gen_float_fn),
    JS_CFUNC_DEF("bool", 1, gen_bool_fn),
    JS_CFUNC_DEF("ascii", 1, gen_ascii_fn),
    JS_CFUNC_DEF("utf8", 1, gen_utf8_fn),
    JS_CFUNC_DEF("bytes", 1, gen_bytes_fn),
    JS_CFUNC_DEF("oneOf", 1, gen_oneof_fn),
    JS_CFUNC_DEF("array", 2, gen_array_fn),
    JS_CFUNC_DEF("record", 1, gen_record_fn),
    JS_CFUNC_DEF("tuple", 1, gen_tuple_fn),
    JS_CFUNC_DEF("map", 2, gen_map_fn),
    JS_CFUNC_DEF("filter", 2, gen_filter_fn),
    JS_CFUNC_DEF("frequency", 1, gen_freq_fn),
    JS_CFUNC_DEF("option", 2, gen_option_fn),
    JS_CFUNC_DEF("dict", 3, gen_dict_fn),
    JS_CFUNC_DEF("json", 1, gen_json_fn),
    JS_CFUNC_MAGIC_DEF("edgeInt", 0, gen_edge_fn, 0),
    JS_CFUNC_MAGIC_DEF("edgeFloat", 0, gen_edge_fn, 1),
    JS_CFUNC_MAGIC_DEF("edgeString", 0, gen_edge_fn, 2),
};

int dyn_test_init_rng(JSContext* ctx, JSValue* out_ctor, JSValue* out_gen_ns)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSValue proto, ctor, gproto, gns;
    if (!dyn_test_rng_class_id) {
        if (!JS_NewClassID(&dyn_test_rng_class_id))
            return -1;
    }
    if (!JS_IsRegisteredClass(rt, dyn_test_rng_class_id)) {
        if (JS_NewClass(rt, dyn_test_rng_class_id, &test_rng_class) < 0)
            return -1;
    }
    if (!dyn_test_gen_class_id) {
        if (!JS_NewClassID(&dyn_test_gen_class_id))
            return -1;
    }
    if (!JS_IsRegisteredClass(rt, dyn_test_gen_class_id)) {
        if (JS_NewClass(rt, dyn_test_gen_class_id, &test_gen_class) < 0)
            return -1;
    }
    proto = JS_NewObject(ctx);
    if (JS_IsException(proto))
        return -1;
    if (JS_SetPropertyFunctionList(ctx, proto, test_rng_proto, countof(test_rng_proto)) < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    ctor = JS_NewCFunction2(ctx, test_rng_ctor, "TestRng", 1, JS_CFUNC_constructor, 0);
    if (JS_IsException(ctor)) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    JS_SetConstructor(ctx, ctor, proto);
    JS_SetClassProto(ctx, dyn_test_rng_class_id, proto);

    gproto = JS_NewObject(ctx);
    if (JS_IsException(gproto)) {
        JS_FreeValue(ctx, ctor);
        return -1;
    }
    if (JS_SetPropertyFunctionList(ctx, gproto, test_gen_proto, countof(test_gen_proto)) < 0) {
        JS_FreeValue(ctx, gproto);
        JS_FreeValue(ctx, ctor);
        return -1;
    }
    JS_SetClassProto(ctx, dyn_test_gen_class_id, gproto);

    gns = JS_NewObject(ctx);
    if (JS_IsException(gns)) {
        JS_FreeValue(ctx, ctor);
        return -1;
    }
    if (JS_SetPropertyFunctionList(ctx, gns, test_gen_ns_funcs, countof(test_gen_ns_funcs)) < 0) {
        JS_FreeValue(ctx, gns);
        JS_FreeValue(ctx, ctor);
        return -1;
    }
    *out_ctor = ctor;
    *out_gen_ns = gns;
    return 0;
}

#endif
